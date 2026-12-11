#include "CameraSensors/DVS/DVSEventGenerator_CPU.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "CameraSensors/DVS/DVSMath.h"
#include "CameraSensors/DVS/DVSTraversalUtils.h"
#include "Core/MathUtilities.h"
#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"
#include "Async/Async.h"
#include "Core/LogCategories.h"
#include "Core/PixelParallel.h"          // RS::ForEachPixelParallel
#include "Core/SensorAsyncReadback.h"

// ============================================================================
// Construction / Destruction
// ============================================================================

FDVSEventGenerator_CPU::FDVSEventGenerator_CPU()
{
}

FDVSEventGenerator_CPU::~FDVSEventGenerator_CPU()
{
    Shutdown();
}

// ============================================================================
// Lifecycle
// ============================================================================

bool FDVSEventGenerator_CPU::Initialize(int32 Width, int32 Height, const FDVSConfig& InConfig)
{
    if (Width <= 0 || Height <= 0)
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("DVSGenerator_CPU: Invalid dimensions %dx%d"), Width, Height);
        return false;
    }

    ImageWidth = Width;
    ImageHeight = Height;
    Config = InConfig;
    Config.Validate();

    // Initialize random streams with separate seeds for reproducibility
    ThresholdRandomStream.Initialize(Config.ThresholdMismatchSeed);
    TimestampRandomStream.Initialize(Config.TimestampSeed);

    // The input frames' readback queue (Async mode): the DVS render target is RGBA32f.
    InputReadback = MakeUnique<FSensorAsyncReadback>();
    InputReadback->Initialize(Width, Height, ESensorReadbackFormat::Hdr32f);
    QueuedFrames.Empty();

    // Allocate state buffers
    int32 NumPixels = Width * Height;
    ReferenceLogLum.SetNumZeroed(NumPixels);
    LastEventTimestamp.SetNumZeroed(NumPixels);

    // Build traversal indices
    BuildTraversalIndices();

    // Generate threshold mismatch values (fixed per-pixel)
    GenerateThresholdMismatch();

    bIsFirstFrame = true;
    bHasReference = false;
    LastComputedEndNs = INDEX_NONE;
    bIsInitialized = true;
    Stats.Reset();
    RoomWaits = FDVSRoomWaitStats();

    UE_LOG(LogRealisticSensors, Log, TEXT("DVSGenerator_CPU: Initialized %dx%d, Pattern=%d, TimestampMode=%d, ThresholdSeed=%d, TimestampSeed=%d"),
        Width, Height, static_cast<int32>(Config.TraversalPattern), static_cast<int32>(Config.TimestampMode), 
        Config.ThresholdMismatchSeed, Config.TimestampSeed);
    return true;
}

void FDVSEventGenerator_CPU::BuildTraversalIndices()
{
    if (Config.TraversalPattern == EDVSTraversalPattern::Custom)
    {
        if (!FDVSTraversalUtils::BuildCustomTraversalIndices(
            TraversalIndices, Config, ImageWidth, ImageHeight))
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("DVSGenerator_CPU: Invalid custom pattern, falling back to RowMajor"));
            FDVSTraversalUtils::BuildTraversalIndices(
                TraversalIndices, ImageWidth, ImageHeight, EDVSTraversalPattern::RowMajor, 0);
        }
    }
    else
    {
        FDVSTraversalUtils::BuildTraversalIndices(
            TraversalIndices, ImageWidth, ImageHeight, Config.TraversalPattern, Config.PatternSeed);
    }
}

void FDVSEventGenerator_CPU::GenerateThresholdMismatch()
{
    int32 NumPixels = ImageWidth * ImageHeight;
    ThresholdMismatch.SetNumUninitialized(NumPixels);

    for (int32 i = 0; i < NumPixels; i++)
    {
        // Sample from N(0,1) - same distribution as GPU
        ThresholdMismatch[i] = FMathUtilities::SampleGaussian(0.0f, 1.0f, ThresholdRandomStream);
    }

    UE_LOG(LogRealisticSensors, Log, TEXT("DVSGenerator_CPU: Generated threshold mismatch array (%d pixels)"), NumPixels);
}

void FDVSEventGenerator_CPU::Shutdown()
{
    if (!bIsInitialized) return;

    // Wait for any pending work
    TArray<FDVSEventBatch> Remaining;
    FlushAllPending(Remaining);

    ReferenceLogLum.Empty();
    LastEventTimestamp.Empty();
    TraversalIndices.Empty();
    ThresholdMismatch.Empty();
    CompletedBatches.Empty();
    QueuedFrames.Empty();
    InputReadback.Reset();   // its destructor waits out what is in flight (FSensorAsyncReadback::Shutdown)

    bIsInitialized = false;
    UE_LOG(LogRealisticSensors, Log, TEXT("DVSGenerator_CPU: Shutdown"));
}

// ============================================================================
// Processing
// ============================================================================

bool FDVSEventGenerator_CPU::ProcessFrame(
    UTextureRenderTarget2D* RenderTarget,
    int64 FrameNumber,
    int64 CaptureStartNs,
    int64 CaptureEndNs,
    const FTransform& CaptureTransform,
    bool bBlockingReadback)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Cpu_ProcessFrame);
    if (!bIsInitialized || !RenderTarget)
    {
        return false;
    }

    double StartTime = FPlatformTime::Seconds();

    FQueuedFrame Frame;
    Frame.FrameNumber = FrameNumber;
    Frame.CaptureStartNs = CaptureStartNs;
    Frame.CaptureEndNs = CaptureEndNs;
    Frame.CaptureTransform = CaptureTransform;
    Frame.Config = Config;   // the capture's config (FQueuedFrame::Config)

    // NOTE (perf fix 2): in Async mode the input frame is read back without waiting (InputReadback) and computed
    // when it lands, in submission order (the reference, the refractory times and a Global timestamp stream need
    // order). Blocking mode and a frame read back blocking (a synchronous capture) are computed here, after
    // everything still queued. Before, every frame was read with ReadLinearColorPixels (a game-thread flush and, on
    // D3D12, a wait for the whole GPU) inside the capture. Test: RealisticSensors.DVS.GpuReadback.OutputPin.CpuGenerator.
    const bool bAsync = QueuesAsync(RenderTarget, bBlockingReadback);

    // A full queue waits for what is in flight (computes it, up to 5 s; one still not landed is given up), where
    // it would drop the oldest frame (the GPU generator's WaitForRoom says why) — or, for an empty window, grow
    // without limit behind a frame whose readback has not landed: the sensor keeps each queued frame's
    // capture-time copies in stores of 16 (UDVSSensor::CapturedDvsFrameSettings), and a burst past them was
    // refused at export. Every capture waits at the limit, empty window or not; frame order is kept (the wait
    // computes the queue in order, and this frame joins behind it).
    // Test: RealisticSensors.DVS.CpuQueue.EmptyWindowBurstWaitsForRoom.
    // Counted (GetRoomWaitStats: the sensor's session_stats generator_waits / generator_wait_ms). HasRoomForFrame makes
    // the same test, for a session that drops the frame instead.
    auto WaitForRoom = [this]()
    {
        if (QueuedFrames.Num() >= MaxQueuedFrames)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Cpu_WaitForRoom);
            const double WaitStart = FPlatformTime::Seconds();
            ComputeQueuedFrames(/*bWait*/ true);
            ++RoomWaits.Waits;
            RoomWaits.WaitSeconds += FPlatformTime::Seconds() - WaitStart;
        }
    };

    // An empty window after the first frame (a paused world, two captures in one tick): no time
    // passed, so there is nowhere to place events. Answer an empty batch and leave the reference
    // untouched — the change is reported in the next non-empty window (ADR-0034). Queued in order
    // behind the frames still in flight.
    // Test: RealisticSensors.CaptureTime.DVSZeroWindowKeepsReference.
    if (!bIsFirstFrame && CaptureEndNs <= CaptureStartNs)
    {
        if (bAsync)
        {
            WaitForRoom();
        }
        Frame.bEmptyWindow = true;
        QueuedFrames.Add(Frame);
        ComputeQueuedFrames(/*bWait*/ !bAsync);
        return true;
    }

    if (bAsync)
    {
        WaitForRoom();
        FSensorTimingInfo Timing;
        Timing.FrameNumber = FrameNumber;
        if (!InputReadback->EnqueueReadback(RenderTarget, Timing))
        {
            UE_LOG(LogRealisticSensors, Warning, TEXT("DVSGenerator_CPU: Failed to queue the readback of frame %lld"), FrameNumber);
            return false;
        }
        QueuedFrames.Add(Frame);
        bIsFirstFrame = false;
        ComputeQueuedFrames(/*bWait*/ false);
    }
    else
    {
        ComputeQueuedFrames(/*bWait*/ true);   // what is queued comes first: frame order

        // Copy pixels on game thread (required before we can process async)
        TArray<FLinearColor> Pixels;
        if (!CopyPixelsFromRenderTarget(RenderTarget, Pixels))
        {
            UE_LOG(LogRealisticSensors, Warning, TEXT("DVSGenerator_CPU: Failed to copy pixels"));
            return false;
        }
        bIsFirstFrame = false;
        ComputeFrame(Frame, Pixels);
    }

    // Update timing stats
    double ProcessTime = FPlatformTime::Seconds() - StartTime;
    Stats.GameThreadTimeMs = static_cast<float>(ProcessTime * 1000.0);
    // The time spent in this call (Async: the frames that landed and were computed in it)
    Stats.AverageLatencyMs = 0.1f * Stats.GameThreadTimeMs + 0.9f * Stats.AverageLatencyMs;
    Stats.PipelineLatencyFrames = GetTypicalLatencyFrames();
    return true;
}

bool FDVSEventGenerator_CPU::QueuesAsync(const UTextureRenderTarget2D* RenderTarget, bool bBlockingReadback) const
{
    return Config.IsAsyncReadback() && !bBlockingReadback && InputReadback.IsValid() && RenderTarget
        && RenderTarget->RenderTargetFormat == ETextureRenderTargetFormat::RTF_RGBA32f;
}

bool FDVSEventGenerator_CPU::HasRoomForFrame(UTextureRenderTarget2D* RenderTarget, int64 CaptureStartNs,
    int64 CaptureEndNs, bool bBlockingReadback)
{
    // ProcessFrame's wait: an Async frame, an empty window or not, at MaxQueuedFrames queued (its WaitForRoom).
    return !bIsInitialized || !QueuesAsync(RenderTarget, bBlockingReadback) || QueuedFrames.Num() < MaxQueuedFrames;
}

void FDVSEventGenerator_CPU::AddEmptyBatch(const FQueuedFrame& Frame)
{
    FDVSEventBatch EmptyBatch;
    EmptyBatch.FrameNumber = Frame.FrameNumber;
    EmptyBatch.CaptureStartNs = Frame.CaptureStartNs;
    EmptyBatch.CaptureEndNs = Frame.CaptureEndNs;
    EmptyBatch.CaptureTransform = Frame.CaptureTransform;
    EmptyBatch.ImageWidth = ImageWidth;
    EmptyBatch.ImageHeight = ImageHeight;
    FScopeLock Lock(&CompletedLock);
    CompletedBatches.Add(MoveTemp(EmptyBatch));
}

void FDVSEventGenerator_CPU::ComputeFrame(const FQueuedFrame& Frame, const TArray<FLinearColor>& Pixels)
{
    // NOTE (perf fix 2 review): an Async frame is computed 1-4 captures after its capture; a SetThresholds or
    // configure_sensor in between must not reach its per-frame settings (UpdateConfig's NOTE: which are).
    // Test: RealisticSensors.DVS.GpuReadback.OutputPin.ConfigAtCapture.
    TGuardValue<FDVSConfig> CaptureConfig(Config, Frame.Config);

    // First frame: just initialize reference, no events
    if (!bHasReference)
    {
        const FLinearColor* Src = Pixels.GetData();
        float* Ref = ReferenceLogLum.GetData();
        const int32 Num = FMath::Min(Pixels.Num(), ReferenceLogLum.Num());
        RS::ForEachPixelParallel(Num, [this, Src, Ref](int32 i)
        {
            Ref[i] = ComputeLogLuminance(ColorToLuminance(Src[i]));
        });
        bHasReference = true;
        LastComputedEndNs = Frame.CaptureEndNs;

        // Return empty batch for first frame with capture-time metadata
        AddEmptyBatch(Frame);
        return;
    }

    // NOTE (perf fix 2 review): the window starts at the last frame COMPUTED against the reference. When the frame
    // before this one was lost (its readback never landed; counted, generator_frames_dropped_incomplete) the sensor
    // had already moved its window start past it, but the reference is still the frame before that: the change from
    // there is in these events, so they are placed from there (ADR-0034 decision A), not squeezed into this frame's
    // own window. This frame's metadata carries the batch's window; its source RGB record keeps the capture's.
    // Test: RealisticSensors.DVS.CpuQueue.LostFrameWidensTheNextWindow.
    const int64 StartNs = (LastComputedEndNs != INDEX_NONE && LastComputedEndNs < Frame.CaptureStartNs)
        ? LastComputedEndNs : Frame.CaptureStartNs;

    // Process pixels and generate events with capture-time metadata
    FDVSEventBatch Batch = ProcessPixels(
        Pixels,
        Frame.FrameNumber,
        StartNs,
        Frame.CaptureEndNs,
        Frame.CaptureTransform);
    LastComputedEndNs = Frame.CaptureEndNs;

    FScopeLock Lock(&CompletedLock);
    CompletedBatches.Add(MoveTemp(Batch));
}

void FDVSEventGenerator_CPU::ComputeQueuedFrames(bool bWait)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Cpu_ComputeQueued);
    if (QueuedFrames.Num() == 0)
    {
        return;
    }
    if (bWait && InputReadback.IsValid())
    {
        InputReadback->FlushPending();
    }
    while (QueuedFrames.Num() > 0)
    {
        const FQueuedFrame Frame = QueuedFrames[0];
        if (Frame.bEmptyWindow)
        {
            AddEmptyBatch(Frame);
            QueuedFrames.RemoveAt(0);
            continue;
        }
        TArray<FLinearColor> Pixels;
        FSensorTimingInfo Landed;
        const FSensorAsyncReadback::EFramePollVerdict Verdict = InputReadback.IsValid()
            ? InputReadback->PollResultForFrameHDR(Frame.FrameNumber, Pixels, Landed)
            : FSensorAsyncReadback::EFramePollVerdict::Missed;
        if (Verdict == FSensorAsyncReadback::EFramePollVerdict::Matched)
        {
            ComputeFrame(Frame, Pixels);
        }
        else if (Verdict == FSensorAsyncReadback::EFramePollVerdict::Missed || bWait)
        {
            // Never to land (its copy failed or the queue dropped it), or still not landed after a flush: given up,
            // so the frames behind it are computed in order. Its window's change shows in the next frame's events.
            if (InputReadback.IsValid() && Verdict != FSensorAsyncReadback::EFramePollVerdict::Missed)
            {
                int32 Ready = 0, Failed = 0, InFlight = 0;
                InputReadback->DiscardThrough(Frame.FrameNumber, Ready, Failed, InFlight);
            }
            UE_LOG(LogRealisticSensors, Warning, TEXT("DVSGenerator_CPU: frame %lld could not be read back; its events are lost"),
                Frame.FrameNumber);
            Stats.FailedBatches++;
        }
        else
        {
            break;   // still in flight: the frames behind it wait (frame order)
        }
        QueuedFrames.RemoveAt(0);
    }
}

FDVSEventBatch FDVSEventGenerator_CPU::ProcessPixels(
    const TArray<FLinearColor>& Pixels,
    int64 FrameNumber,
    int64 CaptureStartNs,
    int64 CaptureEndNs,
    const FTransform& CaptureTransform)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Cpu_ProcessPixels);
    FDVSEventBatch Batch;
    Batch.FrameNumber = FrameNumber;
    Batch.CaptureStartNs = CaptureStartNs;
    Batch.CaptureEndNs = CaptureEndNs;
    Batch.CaptureTransform = CaptureTransform;       // From capture time
    Batch.ImageWidth = ImageWidth;
    Batch.ImageHeight = ImageHeight;
    Batch.Reserve(Config.HasEventLimit() ? Config.MaxEventsPerFrame / 10 : 1000000);  // Reasonable initial size

    // Apply timestamp seeding based on config
    if (Config.HasTimestampJitter())
    {
        switch (Config.TimestampSeeding)
        {
            case EDVSTimestampSeeding::PerFrame:
                // Reset seed each frame for independent, reproducible frames
                TimestampRandomStream.Initialize(Config.TimestampSeed + static_cast<int32>(FrameNumber));
                break;
            case EDVSTimestampSeeding::Random:
                // True randomness - seed from system time
                TimestampRandomStream.Initialize(static_cast<int32>(FPlatformTime::Cycles64()));
                break;
            case EDVSTimestampSeeding::Global:
            default:
                // Global: don't reset - continue sequence from Initialize()
                break;
        }
    }

    bool bLimitReached = false;

    // Every pixel's log luminance first, in parallel chunks (each is its own pixel's: the values are the serial
    // ones); the traversal below is serial — the event cap, the refractory times and the timestamp stream follow
    // its order.
    TArray<float> LogLum;
    LogLum.SetNumUninitialized(Pixels.Num());
    {
        const FLinearColor* Src = Pixels.GetData();
        float* Dst = LogLum.GetData();
        RS::ForEachPixelParallel(Pixels.Num(), [this, Src, Dst](int32 i) { Dst[i] = ComputeLogLuminance(ColorToLuminance(Src[i])); });
    }

    // Process pixels in traversal order
    for (int32 i = 0; i < TraversalIndices.Num() && !bLimitReached; i++)
    {
        int32 Idx = TraversalIndices[i];
        int32 X = Idx % ImageWidth;
        int32 Y = Idx / ImageWidth;

        // Compute current log luminance
        float CurrentLogLum = LogLum[Idx];

        // Compute delta from reference
        float Delta = CurrentLogLum - ReferenceLogLum[Idx];
        float AbsDelta = FMath::Abs(Delta);

        // Determine polarity and threshold
        bool bPositive = Delta > 0;
        float Threshold = GetThreshold(bPositive, Idx);

        // Skip if below threshold
        if (AbsDelta < Threshold)
        {
            continue;
        }

        // Calculate number of events
        int32 NumEvents = FMath::FloorToInt(AbsDelta / Threshold);
        NumEvents = FMath::Min(NumEvents, 10);  // Cap per-pixel events

        // Update reference
        ReferenceLogLum[Idx] += NumEvents * Threshold * (bPositive ? 1.0f : -1.0f);

        // Apply refractory period
        int64 LastTs = LastEventTimestamp[Idx];
        int64 RefractoryEnd = LastTs + Config.RefractoryPeriodNs;
        int64 EffectiveStart = FMath::Max(CaptureStartNs, RefractoryEnd);

        if (EffectiveStart >= CaptureEndNs)
        {
            continue;
        }

        // Generate events with distributed timestamps
        uint8 Polarity = bPositive ? DVSPolarity::Positive : DVSPolarity::Negative;
        int64 TimeSpan = CaptureEndNs - EffectiveStart;

        // Stochastic mode: track cumulative time for Inverse Gaussian sampling
        float StochasticCumulativeTime = 0.0f;

        for (int32 j = 0; j < NumEvents; j++)
        {
            if (Config.HasEventLimit() && Batch.Num() >= Config.MaxEventsPerFrame)
            {
                bLimitReached = true;
                break;
            }

            // Calculate event timestamp based on mode
            int64 EventTime = CalculateEventTimestamp(
                j, NumEvents, EffectiveStart, CaptureEndNs, TimeSpan, StochasticCumulativeTime);

            // Check refractory
            if (EventTime >= RefractoryEnd)
            {
                Batch.Add(static_cast<uint16>(X), static_cast<uint16>(Y), EventTime, Polarity);
                LastEventTimestamp[Idx] = EventTime;
                RefractoryEnd = EventTime + Config.RefractoryPeriodNs;
            }
        }
    }

    // Update stats
    Stats.UpdateFromBatch(Batch, Config.MaxEventsPerFrame);

    return Batch;
}

int64 FDVSEventGenerator_CPU::CalculateEventTimestamp(
    int32 EventIndex,
    int32 NumEvents,
    int64 EffectiveStart,
    int64 CaptureEndNs,
    int64 TimeSpan,
    float& InOutCumulativeTime)
{
    switch (Config.TimestampMode)
    {
        case EDVSTimestampMode::RateBased:
        {
            // Rate-based: Events at threshold crossing times
            // Places events at 1/(N+1), 2/(N+1), ..., N/(N+1) of interval
            // Events don't touch frame boundaries
            return DVSMath::EventTimeAtFraction(EffectiveStart, TimeSpan, EventIndex + 1, NumEvents + 1);
        }

        case EDVSTimestampMode::Stochastic:
        {
            // Optimization: If sigma is 0, Stochastic collapses to RateBased
            if (Config.SigmaTimestamp <= 0.0f)
            {
                return DVSMath::EventTimeAtFraction(EffectiveStart, TimeSpan, EventIndex + 1, NumEvents + 1);
            }

            // Stochastic: Sample from Inverse Gaussian distribution
            // Models first-passage time of Brownian motion with drift
            float ExpectedSpacing = static_cast<float>(TimeSpan) / (NumEvents + 1);
            float Sigma = Config.SigmaTimestamp * ExpectedSpacing;
            
            // Sample time interval from Inverse Gaussian
            float Tau = FMathUtilities::SampleInverseGaussian(ExpectedSpacing, Sigma, TimestampRandomStream);
            InOutCumulativeTime += Tau;
            
            // Clamp to valid range
            int64 EventTime = EffectiveStart + static_cast<int64>(InOutCumulativeTime);
            return FMath::Clamp(EventTime, EffectiveStart, CaptureEndNs);
        }

        case EDVSTimestampMode::Uniform:
        default:
        {
            // Uniform: Original behavior - events at 0, 1/(N-1), ..., 1 of interval
            if (NumEvents == 1)
            {
                return (EffectiveStart + CaptureEndNs) / 2;
            }
            // Integer ns: the float32 t * TimeSpan put the last event PAST CaptureEndNs.
            // Test: RealisticSensors.CaptureTime.DVSEventsInWindow.
            return DVSMath::EventTimeAtFraction(EffectiveStart, TimeSpan, EventIndex, NumEvents - 1);
        }
    }
}

// ============================================================================
// Result Retrieval
// ============================================================================

bool FDVSEventGenerator_CPU::PollResults(FDVSEventBatch& OutBatch)
{
    ComputeQueuedFrames(/*bWait*/ false);
    FScopeLock Lock(&CompletedLock);

    if (CompletedBatches.Num() > 0)
    {
        OutBatch = MoveTemp(CompletedBatches[0]);
        CompletedBatches.RemoveAt(0);
        return true;
    }

    return false;
}

bool FDVSEventGenerator_CPU::HasPendingResults() const
{
    FScopeLock Lock(&CompletedLock);
    return CompletedBatches.Num() > 0;
}

int32 FDVSEventGenerator_CPU::GetPendingCount() const
{
    FScopeLock Lock(&CompletedLock);
    return CompletedBatches.Num() + QueuedFrames.Num();
}

int32 FDVSEventGenerator_CPU::GetTypicalLatencyFrames() const
{
    return Config.IsAsyncReadback() ? InputReadback.IsValid() ? InputReadback->GetTypicalLatencyFrames() : 3 : 0;
}

int32 FDVSEventGenerator_CPU::GetMaxRequestsInFlight() const
{
    return Config.IsAsyncReadback() ? MaxQueuedFrames : 0;
}

int64 FDVSEventGenerator_CPU::GetOldestPendingFrame() const
{
    FScopeLock Lock(&CompletedLock);
    int64 Oldest = INDEX_NONE;
    for (const FDVSEventBatch& Batch : CompletedBatches)
    {
        Oldest = Oldest == INDEX_NONE ? Batch.FrameNumber : FMath::Min(Oldest, Batch.FrameNumber);
    }
    for (const FQueuedFrame& Frame : QueuedFrames)
    {
        Oldest = Oldest == INDEX_NONE ? Frame.FrameNumber : FMath::Min(Oldest, Frame.FrameNumber);
    }
    return Oldest;
}

void FDVSEventGenerator_CPU::FlushAllPending(TArray<FDVSEventBatch>& OutBatches)
{
    ComputeQueuedFrames(/*bWait*/ true);   // every queued frame lands (or is given up) and is computed, in order
    FScopeLock Lock(&CompletedLock);
    OutBatches = MoveTemp(CompletedBatches);
    CompletedBatches.Empty();
}

// ============================================================================
// Configuration
// ============================================================================

void FDVSEventGenerator_CPU::UpdateConfig(const FDVSConfig& NewConfig)
{
    // NOTE (perf fix 2 review): what reaches frames already captured. A queued frame carries its capture's config
    // (FQueuedFrame::Config), so its per-frame settings — thresholds, sigmas, log epsilon, refractory period, event
    // cap, timestamp mode, sigma, seeding, and the seed of a PerFrame stream — are its capture's. What this call
    // REBUILDS is the generator's own state, one for every frame: the traversal order, the threshold-mismatch map and
    // (Global seeding) the timestamp stream. It applies from this call on, in compute order, so with Async readback it
    // also reaches the up to 7 frames captured before the call and not yet computed. Not snapshotted: the order and
    // the map are 4 B a pixel each (a copy per frame), and a Global stream is ONE sequence — a frame cannot keep an
    // older stream without every later frame continuing it. A seed or pattern change mid-session therefore lands at
    // a compute-order point, not a capture-order one (Blocking: the same point).
    bool bPatternChanged = (Config.TraversalPattern != NewConfig.TraversalPattern) ||
                           (Config.PatternSeed != NewConfig.PatternSeed) ||
                           (Config.TraversalPattern == EDVSTraversalPattern::Custom &&
                            (Config.CustomTraversalString != NewConfig.CustomTraversalString ||
                             Config.CustomTraversalFilePath.FilePath != NewConfig.CustomTraversalFilePath.FilePath));

    bool bThresholdSeedChanged = (Config.ThresholdMismatchSeed != NewConfig.ThresholdMismatchSeed);
    bool bTimestampSeedChanged = (Config.TimestampSeed != NewConfig.TimestampSeed);

    Config = NewConfig;
    Config.Validate();

    if (bPatternChanged)
    {
        BuildTraversalIndices();
    }

    if (bThresholdSeedChanged)
    {
        // Regenerate mismatch values with new seed
        ThresholdRandomStream.Initialize(Config.ThresholdMismatchSeed);
        GenerateThresholdMismatch();
    }

    if (bTimestampSeedChanged)
    {
        // Reset timestamp RNG with new seed
        TimestampRandomStream.Initialize(Config.TimestampSeed);
    }
}

void FDVSEventGenerator_CPU::Reset()
{
    // Clear pending results, and the frames still in flight (the previous session's)
    {
        FScopeLock Lock(&CompletedLock);
        CompletedBatches.Empty();
    }
    QueuedFrames.Empty();
    if (InputReadback.IsValid())
    {
        InputReadback->Reset();
    }

    // Reset state
    for (int32 i = 0; i < ReferenceLogLum.Num(); i++)
    {
        ReferenceLogLum[i] = 0.0f;
        LastEventTimestamp[i] = 0;
    }

    // The timestamp stream starts again too: with TimestampSeeding = Global the stream runs on
    // from frame to frame, and without this a session's event times continued from whatever the
    // sessions before it drew. (PerFrame re-seeds every frame anyway; Random is not repeatable
    // by design.) Test: RealisticSensors.DVS.Synchronous.ResetRestartsTheTimestampStream.
    TimestampRandomStream.Initialize(Config.TimestampSeed);

    bIsFirstFrame = true;
    bHasReference = false;
    LastComputedEndNs = INDEX_NONE;
    Stats.Reset();
}

// ============================================================================
// Helpers
// ============================================================================

bool FDVSEventGenerator_CPU::CopyPixelsFromRenderTarget(UTextureRenderTarget2D* RT, TArray<FLinearColor>& OutPixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Cpu_ReadPixels);
    if (!RT) return false;

    FTextureRenderTargetResource* Resource = RT->GameThread_GetRenderTargetResource();
    if (!Resource) return false;

    FReadSurfaceDataFlags Flags(RCM_MinMax, CubeFace_MAX);
    return Resource->ReadLinearColorPixels(OutPixels, Flags);
}

float FDVSEventGenerator_CPU::ColorToLuminance(const FLinearColor& Color) const
{
    // Rec. 709 coefficients for linear HDR data
    return 0.2126f * Color.R + 0.7152f * Color.G + 0.0722f * Color.B;
}

float FDVSEventGenerator_CPU::ComputeLogLuminance(float Luminance) const
{
    if (Config.bUseLogIntensity)
    {
        return FMath::Loge(Config.LogEpsilon + Luminance);
    }
    return Luminance;
}

float FDVSEventGenerator_CPU::GetThreshold(bool bPositive, int32 PixelIndex)
{
    float Base = bPositive ? Config.PositiveThreshold : Config.NegativeThreshold;
    float Sigma = bPositive ? Config.SigmaPositive : Config.SigmaNegative;

    // Optimization: Skip mismatch lookup when sigma is 0
    if (Sigma <= 0.0f)
    {
        return Base;
    }

    // Use pre-generated per-pixel mismatch (N(0,1) value)
    // Same formula as GPU shader: threshold = base + sigma * mismatch
    float Mismatch = ThresholdMismatch[PixelIndex];
    float Threshold = Base + Sigma * Mismatch;

    return FMath::Max(0.01f, Threshold);
}
