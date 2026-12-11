#include "CameraSensors/DVS/DVSEventGenerator_GPU.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "CameraSensors/DVS/DVSMath.h"
#include "CameraSensors/DVS/DVSComputeShader.h"
#include "CameraSensors/DVS/DVSTraversalUtils.h"
#include "Core/MathUtilities.h"
#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIGPUReadback.h"
#include "RenderingThread.h"
#include "RenderCommandFence.h"
#include "HAL/PlatformProcess.h"
#include "Misc/ScopeExit.h"
#include "GlobalShader.h"
#include "Core/LogCategories.h"
#include "Core/RecycledArrays.h"   // RS::RecycledArrays — the readback's array (testbed perf 4 step 2)

/** A landed readback's copy (FReadbackRequest::Payload): the render thread fills Data, then publishes it. */
struct FDVSReadbackPayload
{
    /** Gives Data back to the plugin's recycler of whole-picture arrays when the last holder (the request, the
     *  render command) lets go: assembled, failed, dropped or let go at shutdown. */
    ~FDVSReadbackPayload() { RS::RecycledArrays::Give(MoveTemp(Data)); }

    TArray<uint32> Data;
    /** Set before bCopyComplete when the readback could not be locked. */
    std::atomic<bool> bCopyFailed{false};
    std::atomic<bool> bCopyComplete{false};
};

// ============================================================================
// Construction / Destruction
// ============================================================================

FDVSEventGenerator_GPU::FDVSEventGenerator_GPU()
{
}

FDVSEventGenerator_GPU::~FDVSEventGenerator_GPU()
{
    Shutdown();
}

// ============================================================================
// Lifecycle
// ============================================================================

bool FDVSEventGenerator_GPU::IsAvailable() const
{
    return FDVSComputeShaderUtils::IsComputeShaderSupported();
}

bool FDVSEventGenerator_GPU::Initialize(int32 Width, int32 Height, const FDVSConfig& InConfig)
{
    if (Width <= 0 || Height <= 0)
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("DVSGenerator_GPU: Invalid dimensions %dx%d"), Width, Height);
        return false;
    }

    if (!IsAvailable())
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("DVSGenerator_GPU: GPU compute not available"));
        return false;
    }

    ImageWidth = Width;
    ImageHeight = Height;
    TotalPixels = Width * Height;
    Config = InConfig;
    Config.Validate();

    // Initialize random streams with separate seeds for reproducibility
    ThresholdRandomStream.Initialize(Config.ThresholdMismatchSeed);
    TimestampRandomStream.Initialize(Config.TimestampSeed);

    // Set readback mode from config
    bUseBlockingReadback = (Config.ReadbackMode == EDVSReadbackMode::Blocking);

    // Allocate CPU-side state
    LastEventTimestamp.SetNumZeroed(TotalPixels);

    // Build traversal indices
    BuildTraversalIndices();

    // Generate threshold mismatch buffer (fixed per-pixel values)
    GenerateThresholdMismatchBuffer();

    bIsFirstFrame = true;
    bIsInitialized = true;
    Stats.Reset();
    RoomWaits = FDVSRoomWaitStats();

    UE_LOG(LogRealisticSensors, Log, TEXT("DVSGenerator_GPU: Initialized %dx%d, Blocking=%s, Pattern=%d, TimestampMode=%d, ThresholdSeed=%d, TimestampSeed=%d"),
        Width, Height, bUseBlockingReadback ? TEXT("true") : TEXT("false"),
        static_cast<int32>(Config.TraversalPattern), static_cast<int32>(Config.TimestampMode), 
        Config.ThresholdMismatchSeed, Config.TimestampSeed);

    return true;
}

void FDVSEventGenerator_GPU::BuildTraversalIndices()
{
    if (Config.TraversalPattern == EDVSTraversalPattern::Custom)
    {
        if (!FDVSTraversalUtils::BuildCustomTraversalIndices(
            TraversalIndices, Config, ImageWidth, ImageHeight))
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("DVSGenerator_GPU: Invalid custom pattern, falling back to RowMajor"));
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

void FDVSEventGenerator_GPU::GenerateThresholdMismatchBuffer()
{
    // Generate N(0,1) samples for each pixel on CPU
    // Store in member array - will be uploaded on first DispatchCompute via RDG
    ThresholdMismatchData.SetNumUninitialized(TotalPixels);

    for (int32 i = 0; i < TotalPixels; i++)
    {
        ThresholdMismatchData[i] = FMathUtilities::SampleGaussian(0.0f, 1.0f, ThresholdRandomStream);
    }

    // Buffer will be created lazily in DispatchCompute when RDG is available
    bNeedsMismatchBufferUpload = true;

    UE_LOG(LogRealisticSensors, Log, TEXT("DVSGenerator_GPU: Generated threshold mismatch data (%d pixels, pending upload)"), TotalPixels);
}

void FDVSEventGenerator_GPU::Shutdown()
{
    if (!bIsInitialized) return;

    // Flush pending readbacks
    TArray<FDVSEventBatch> Remaining;
    FlushAllPending(Remaining);

    // Release GPU buffers
    ReferenceLumBuffer.SafeRelease();
    ThresholdMismatchBuffer.SafeRelease();

    // Clear state
    PendingReadbacks.Empty();
    LastEventTimestamp.Empty();
    TraversalIndices.Empty();

    bIsInitialized = false;
    UE_LOG(LogRealisticSensors, Log, TEXT("DVSGenerator_GPU: Shutdown"));
}

// ============================================================================
// Processing
// ============================================================================

bool FDVSEventGenerator_GPU::ProcessFrame(
    UTextureRenderTarget2D* RenderTarget,
    int64 FrameNumber,
    int64 CaptureStartNs,
    int64 CaptureEndNs,
    const FTransform& CaptureTransform,
    bool bBlockingReadback)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Gpu_ProcessFrame);
    if (!bIsInitialized || !RenderTarget)
    {
        return false;
    }

    double StartTime = FPlatformTime::Seconds();

    // Poll for any completed readbacks first
    PollReadbacks();

    bool bConsumed = true;
    if (!bIsFirstFrame && CaptureEndNs <= CaptureStartNs)
    {
        // An empty window (a paused world, two captures in one tick): NO dispatch, so the GPU
        // reference is untouched and the change is reported in the next non-empty window
        // (ADR-0034). Queued in order with the real readbacks; polled as an empty batch.
        FReadbackRequest Empty;
        Empty.FrameNumber = FrameNumber;
        Empty.CaptureStartNs = CaptureStartNs;
        Empty.CaptureEndNs = CaptureEndNs;
        Empty.CaptureTransform = CaptureTransform;
        Empty.EnqueueTime = StartTime;
        Empty.bIsReady = true;
        Empty.bEmptyWindow = true;
        PendingReadbacks.Add(Empty);
    }
    else
    {
        // Detect HDR format
        DetectHDRFormat(RenderTarget);

        // Dispatch compute shader with capture-time metadata (blocking when the mode or this
        // frame asks for it: DispatchBlocks)
        bConsumed = DispatchCompute(RenderTarget, FrameNumber, CaptureStartNs, CaptureEndNs, CaptureTransform,
                                    bBlockingReadback);
    }

    // Update stats
    Stats.GameThreadTimeMs = static_cast<float>((FPlatformTime::Seconds() - StartTime) * 1000.0);
    Stats.BatchesInFlight = PendingReadbacks.Num();
    return bConsumed;
}

bool FDVSEventGenerator_GPU::DispatchCompute(
    UTextureRenderTarget2D* RenderTarget,
    int64 FrameNumber,
    int64 CaptureStartNs,
    int64 CaptureEndNs,
    const FTransform& CaptureTransform,
    bool bBlockingReadback)
{
    FTextureRenderTargetResource* RTResource = RenderTarget->GameThread_GetRenderTargetResource();
    if (!RTResource)
    {
        return false;
    }

    WaitForRoom();

    // Capture state for render thread
    FTextureRHIRef TextureRHI = RTResource->GetRenderTargetTexture();
    int32 Width = ImageWidth;
    int32 Height = ImageHeight;
    int32 NumPixels = TotalPixels;
    float PosThreshold = Config.PositiveThreshold;
    float NegThreshold = Config.NegativeThreshold;
    float SigmaPos = Config.SigmaPositive;
    float SigmaNeg = Config.SigmaNegative;
    float Epsilon = Config.LogEpsilon;
    bool bUseLog = Config.bUseLogIntensity;
    bool bHDR = bIsHDR;
    bool bFirstFrame = bIsFirstFrame;
    bool bBlocking = DispatchBlocks(bUseBlockingReadback, bBlockingReadback);
    bool bUploadMismatch = bNeedsMismatchBufferUpload;
    double EnqueueTime = FPlatformTime::Seconds();
    uint32 BufferSizeBytes = NumPixels * sizeof(uint32);

    // Get pooled buffer references
    TRefCountPtr<FRDGPooledBuffer>* RefLumPooled = &ReferenceLumBuffer;
    TRefCountPtr<FRDGPooledBuffer>* MismatchPooled = &ThresholdMismatchBuffer;
    
    // Copy mismatch data if we need to upload it
    TArray<float> MismatchDataCopy;
    if (bUploadMismatch)
    {
        MismatchDataCopy = ThresholdMismatchData;
        bNeedsMismatchBufferUpload = false;  // Clear flag
    }

    // Create readback request
    // DEBT: the generator's own GPU readback (an FRHIGPUBufferReadback with its own copy, poll, wait for room and
    // event assembly on the game thread, RS_DVS_Gpu_ReadBackAndAssemble), beside the readback queue every other camera
    // readback uses. The proper version reads the event buffer back through the shared FSensorAsyncReadback. Kept as it
    // is by testbed perf 3d (its step 6 moved the DVS's source RGB and batch work to the frame worker, not this).
    TSharedPtr<FRHIGPUBufferReadback> NewReadback = MakeShared<FRHIGPUBufferReadback>(TEXT("DVSPixelReadback"));
    TSharedPtr<std::atomic<bool>> CopyEnqueued = MakeShared<std::atomic<bool>>(false);

    // Add to pending list with ALL capture-time metadata
    FReadbackRequest Request;
    Request.FrameNumber = FrameNumber;
    Request.CaptureStartNs = CaptureStartNs;
    Request.CaptureEndNs = CaptureEndNs;
    Request.CaptureTransform = CaptureTransform;       // Store capture-time transform
    Request.EnqueueTime = EnqueueTime;
    Request.Readback = NewReadback;
    Request.CopyEnqueued = CopyEnqueued;
    Request.bIsReady = false;
    Request.Config = Config;   // the capture's per-frame settings (FReadbackRequest::Config)
    PendingReadbacks.Add(Request);

    ENQUEUE_RENDER_COMMAND(DVSComputeDispatch)(
        [TextureRHI, Width, Height, NumPixels, PosThreshold, NegThreshold, SigmaPos, SigmaNeg, Epsilon,
         bUseLog, bHDR, bFirstFrame, bBlocking, bUploadMismatch, RefLumPooled, MismatchPooled, 
         MismatchDataCopy = MoveTemp(MismatchDataCopy), NewReadback, CopyEnqueued, BufferSizeBytes]
        (FRHICommandListImmediate& RHICmdList)
        {
            FRDGBuilder GraphBuilder(RHICmdList);

            // Register input texture
            FRDGTextureRef InputTexture = GraphBuilder.RegisterExternalTexture(
                CreateRenderTarget(TextureRHI, TEXT("DVSInput")));

            // Create or register reference luminance buffer
            FRDGBufferRef RefLumBuffer;
            if (RefLumPooled->IsValid())
            {
                RefLumBuffer = GraphBuilder.RegisterExternalBuffer(*RefLumPooled, TEXT("DVSRefLum"));
            }
            else
            {
                RefLumBuffer = GraphBuilder.CreateBuffer(
                    FRDGBufferDesc::CreateStructuredDesc(sizeof(float), NumPixels),
                    TEXT("DVSRefLum"));
            }

            // Create or register threshold mismatch buffer
            FRDGBufferRef MismatchBuffer;
            if (bUploadMismatch || !MismatchPooled->IsValid())
            {
                // Create new buffer and upload data
                MismatchBuffer = GraphBuilder.CreateBuffer(
                    FRDGBufferDesc::CreateStructuredDesc(sizeof(float), NumPixels),
                    TEXT("DVSMismatch"));

                // Upload mismatch data
                if (MismatchDataCopy.Num() > 0)
                {
                    GraphBuilder.QueueBufferUpload(MismatchBuffer, MismatchDataCopy.GetData(), NumPixels * sizeof(float));
                }
            }
            else
            {
                MismatchBuffer = GraphBuilder.RegisterExternalBuffer(*MismatchPooled, TEXT("DVSMismatch"));
            }

            // Create pixel output buffer
            FRDGBufferRef PixelOutBuffer = GraphBuilder.CreateBuffer(
                FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), NumPixels),
                TEXT("DVSPixelOut"));

            // Get shader
            TShaderMapRef<FDVSComputeShader> ComputeShader(GetGlobalShaderMap(GMaxRHIFeatureLevel));

            // Setup parameters
            FDVSComputeShaderParameters* Params = GraphBuilder.AllocParameters<FDVSComputeShaderParameters>();
            Params->ImageWidth = Width;
            Params->ImageHeight = Height;
            Params->PositiveThreshold = PosThreshold;
            Params->NegativeThreshold = NegThreshold;
            Params->SigmaPositive = SigmaPos;
            Params->SigmaNegative = SigmaNeg;
            Params->LogEpsilon = Epsilon;
            Params->bUseLogIntensity = bUseLog ? 1 : 0;
            Params->bIsHDR = bHDR ? 1 : 0;
            Params->Padding0 = 0;

            Params->InputTexture = GraphBuilder.CreateSRV(InputTexture);
            Params->ReferenceLuminanceBuffer = GraphBuilder.CreateUAV(RefLumBuffer);
            Params->ThresholdMismatchBuffer = GraphBuilder.CreateSRV(MismatchBuffer);
            Params->PixelOutputBuffer = GraphBuilder.CreateUAV(PixelOutBuffer);

            // Dispatch
            const uint32 GroupSize = 16;
            uint32 GroupsX = FMath::DivideAndRoundUp((uint32)Width, GroupSize);
            uint32 GroupsY = FMath::DivideAndRoundUp((uint32)Height, GroupSize);

            if (bFirstFrame)
            {
                // First frame shader just initializes reference
                TShaderMapRef<FDVSFirstFrameShader> FirstShader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
                GraphBuilder.AddPass(
                    RDG_EVENT_NAME("DVS_FirstFrame"),
                    Params,
                    ERDGPassFlags::Compute,
                    [FirstShader, Params, GroupsX, GroupsY](FRHIComputeCommandList& ComputeCmdList)
                    {
                        FComputeShaderUtils::Dispatch(ComputeCmdList, FirstShader, *Params,
                            FIntVector(GroupsX, GroupsY, 1));
                    });
            }
            else
            {
                GraphBuilder.AddPass(
                    RDG_EVENT_NAME("DVS_Compute"),
                    Params,
                    ERDGPassFlags::Compute,
                    [ComputeShader, Params, GroupsX, GroupsY](FRHIComputeCommandList& ComputeCmdList)
                    {
                        FComputeShaderUtils::Dispatch(ComputeCmdList, ComputeShader, *Params,
                            FIntVector(GroupsX, GroupsY, 1));
                    });
            }

            // Extract pooled buffer for next frame
            GraphBuilder.QueueBufferExtraction(RefLumBuffer, RefLumPooled);

            // Extract mismatch buffer for persistence (only needed on first upload)
            if (bUploadMismatch)
            {
                GraphBuilder.QueueBufferExtraction(MismatchBuffer, MismatchPooled);
            }

            // NOTE: the readback copy is a pass IN the graph, so RDG orders it after the compute pass and
            // moves the buffer to CopySrc first. Measured: when the copy was enqueued on the command list
            // after Execute, from the extracted buffer, a readback could deliver the previous dispatch's
            // events — this sensor's previous frame or another GPU DVS sensor's — or none (a real RHI with
            // several GPU DVS sensors, and the real capture path; right under r.RDG.Debug.FlushGPU 1 and
            // with the copy in the graph). Not every flow showed it: the six_sensors golden, recorded with
            // the GPU generator on that code, read right. The mechanism is UNCONFIRMED; candidates are no
            // ordering of that copy after the compute writes, and the extracted buffer being transient
            // (r.RDG.TransientExtractedResources defaults to 1, RenderGraphPrivate.cpp), so its memory
            // was another graph's by the time the copy ran.
            // Test: RealisticSensors.DVS.GpuReadback.EachSensorItsOwnFrame.*.
            AddEnqueueCopyPass(GraphBuilder, NewReadback.Get(), PixelOutBuffer, BufferSizeBytes);

            // Execute the graph
            GraphBuilder.Execute();

            // The builder has no parallel-execute flag, so every pass ran inline on this thread inside
            // Execute (FRDGBuilder's TaskMode is Inline): the copy is on the command list now, and only
            // now may a poll touch the readback's fence (PollReadbacks' note).
            CopyEnqueued->store(true);

            // If blocking mode, wait for readback immediately.
            // SubmitAndBlockUntilGPUIdle submits outstanding work and idles the RHI
            // thread before blocking; BlockUntilGPUIdle was the same call without the
            // submit step made explicit, and is deprecated for removal in 5.9.
            if (bBlocking)
            {
                RHICmdList.SubmitAndBlockUntilGPUIdle();
            }
        });

    bIsFirstFrame = false;
    return true;
}

void FDVSEventGenerator_GPU::PollReadbacks()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Gpu_PollReadbacks);
    // NOTE (perf fix 2): the copy out of a landed readback is a render command issued here and read when it has
    // completed, a later poll, with no wait. Before, the poll's taker enqueued it and waited on a render fence for
    // it, which waited for everything the render thread had queued (~0.7 ms per batch on the 1024x1024 issue rig,
    // more when the scene's renders were behind). Blocking mode still waits, below: its batches stay in their capture.
    // Test: RealisticSensors.DVS.GpuReadback.OutputPin.GpuGenerator (and .EachSensorItsOwnFrame.*).
    int32 Issued = 0;
    bool bOlderNotIssued = false;
    for (FReadbackRequest& Req : PendingReadbacks)
    {
        if (Req.bEmptyWindow || Req.bIsReady || !Req.Readback.IsValid())
        {
            continue;
        }

        if (!Req.bCopyIssued && !bOlderNotIssued)
        {
            // Not before its render lambda has enqueued the copy: EnqueueCopy clears the fence first, and a poll during
            // that clear asserts on D3D12 (FSensorAsyncReadback's FReadbackPayload::bCopyEnqueued says why). Lock
            // only once IsReady: a D3D12 Lock on an unready readback waits on the RHI thread.
            const bool bCopyEnqueued = Req.CopyEnqueued.IsValid() && Req.CopyEnqueued->load();
            if (bCopyEnqueued && Req.Readback->IsReady())
            {
                // Calculate latency
                double Latency = (FPlatformTime::Seconds() - Req.EnqueueTime) * 1000.0;
                Stats.AverageLatencyMs = 0.1f * static_cast<float>(Latency) + 0.9f * Stats.AverageLatencyMs;

                Req.Payload = MakeShared<FDVSReadbackPayload, ESPMode::ThreadSafe>();
                // Taken here (the render thread only copies), from the recycler of whole-picture arrays: the copy below
                // went from a median 5.94 ms to 0.27 ms per call when its array was reused (the probe in
                // Core/RecycledArrays.h's NOTE). NOTE: the contents are an earlier frame's, and that is sound: the copy
                // writes all Data.Num() * 4 bytes before bCopyComplete; a Lock that gave nothing sets bCopyFailed, and
                // ReadBackAndAssemble refuses that payload.
                Req.Payload->Data = RS::RecycledArrays::Take<uint32>(TotalPixels);
                ENQUEUE_RENDER_COMMAND(DVSReadbackLockCopy)(
                    [Readback = Req.Readback, Payload = Req.Payload](FRHICommandListImmediate&)
                    {
                        // Lock AND Unlock on the render thread (5.8: FRHICommandListImmediate::Get checks it).
                        const uint32 DataSize = Payload->Data.Num() * sizeof(uint32);
                        const void* MappedData = Readback->Lock(DataSize);
                        if (MappedData)
                        {
                            FMemory::Memcpy(Payload->Data.GetData(), MappedData, DataSize);
                            Readback->Unlock();
                        }
                        Payload->bCopyFailed.store(MappedData == nullptr);
                        Payload->bCopyComplete.store(true);
                    });
                Req.bCopyIssued = true;
                ++Issued;
            }
        }
        // An older request's copy not issued yet: none behind it is, so copies complete in submission order.
        bOlderNotIssued |= !Req.bCopyIssued;
    }

    if (Issued > 0 && bUseBlockingReadback)
    {
        FRenderCommandFence Fence;
        Fence.BeginFence();
        Fence.Wait();
    }

    for (FReadbackRequest& Req : PendingReadbacks)
    {
        if (!Req.bIsReady && Req.bCopyIssued && Req.Payload.IsValid() && Req.Payload->bCopyComplete.load())
        {
            Req.bIsReady = true;
        }
    }
}

int32 FDVSEventGenerator_GPU::NumReadbacksInFlight() const
{
    int32 N = 0;
    for (const FReadbackRequest& Req : PendingReadbacks)
    {
        N += (!Req.bEmptyWindow && !Req.bIsReady) ? 1 : 0;
    }
    return N;
}

bool FDVSEventGenerator_GPU::HasRoomForFrame(UTextureRenderTarget2D* RenderTarget, int64 CaptureStartNs,
    int64 CaptureEndNs, bool bBlockingReadback)
{
    // ProcessFrame's wait, as it makes it: an empty window is queued with no dispatch (no wait), a target with no
    // resource is not dispatched, and a dispatch waits (WaitForRoom) at MaxReadbacksInFlight after ProcessFrame's poll.
    if (!bIsInitialized || !RenderTarget || (!bIsFirstFrame && CaptureEndNs <= CaptureStartNs)
        || !RenderTarget->GameThread_GetRenderTargetResource())
    {
        return true;
    }
    PollReadbacks();
    return NumReadbacksInFlight() < MaxReadbacksInFlight;
}

void FDVSEventGenerator_GPU::WaitForRoom()
{
    auto InFlight = [this]() { return NumReadbacksInFlight(); };
    if (InFlight() < MaxReadbacksInFlight)
    {
        return;
    }
    // Counted (GetRoomWaitStats: the sensor's session_stats generator_waits / generator_wait_ms), however it ends.
    const double WaitStart = FPlatformTime::Seconds();
    ON_SCOPE_EXIT
    {
        ++RoomWaits.Waits;
        RoomWaits.WaitSeconds += FPlatformTime::Seconds() - WaitStart;
    };

    // NOTE (perf fix 2): a full queue WAITS for its oldest readback, where it dropped it (and the frame's events).
    // Nothing in a capture waits for the GPU any more, so a readback is taken 2-4 captures after its dispatch, more
    // while the first captures' work is still being done: the 1024x1024 A/B dropped frames 0, 1 and 6 at this limit.
    // Raising the limit instead changed sensor_config.json's generator_request_limit, which the six_sensors golden
    // pins. A frame is given up only when its readback has not landed after 5 s: counted as FailedBatches
    // (generator_frames_dropped_incomplete), as the CPU generator counts the same give-up.
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Gpu_WaitForRoom);
    const double Deadline = FPlatformTime::Seconds() + 5.0;
    for (;;)
    {
        FlushRenderingCommands();   // the dispatches, and the copies PollReadbacks issues, reach the GPU
        PollReadbacks();
        if (InFlight() < MaxReadbacksInFlight)
        {
            return;
        }
        if (FPlatformTime::Seconds() > Deadline)
        {
            break;
        }
        FPlatformProcess::Sleep(0.0005f);
    }
    for (int32 i = 0; i < PendingReadbacks.Num() && InFlight() >= MaxReadbacksInFlight; )
    {
        if (PendingReadbacks[i].bEmptyWindow || PendingReadbacks[i].bIsReady)
        {
            ++i;
            continue;
        }
        UE_LOG(LogRealisticSensors, Warning, TEXT("DVSGenerator_GPU: Dropping oldest readback (not landed after 5 s, queue full)"));
        PendingReadbacks.RemoveAt(i);
        Stats.FailedBatches++;   // a readback that never landed: the CPU generator's give-up counts the same (incomplete)
    }
}

// ============================================================================
// Result Retrieval
// ============================================================================

bool FDVSEventGenerator_GPU::PollResults(FDVSEventBatch& OutBatch)
{
    // Check for newly completed readbacks
    PollReadbacks();

    return TakeOldestReady(OutBatch, [this](const FReadbackRequest& Req, FDVSEventBatch& Out)
    {
        return ReadBackAndAssemble(Req, Out);
    });
}

bool FDVSEventGenerator_GPU::TakeOldestReady(
    FDVSEventBatch& OutBatch,
    TFunctionRef<bool(const FReadbackRequest&, FDVSEventBatch&)> ReadBack)
{
    // NOTE: the index moves on only past a request that STAYS. Every ready request is taken out
    // of the list here, so the next one has already moved into its place: a `for (...; i++)`
    // around a RemoveAt skipped it — with [A fails its lock, B ready] this returned "nothing"
    // while B was ready, and a synchronous capture came back without its own frame.
    // Test: RealisticSensors.DVS.GpuFlush.FailedLockDoesNotSkipTheNextRequest.
    for (int32 i = 0; i < PendingReadbacks.Num(); )
    {
        if (!PendingReadbacks[i].bIsReady)
        {
            ++i;
            continue;
        }
        const FReadbackRequest Req = PendingReadbacks[i];
        PendingReadbacks.RemoveAt(i);

        if (Req.bEmptyWindow)
        {
            OutBatch = FDVSEventBatch();
            OutBatch.FrameNumber = Req.FrameNumber;
            OutBatch.CaptureStartNs = Req.CaptureStartNs;
            OutBatch.CaptureEndNs = Req.CaptureEndNs;
            OutBatch.CaptureTransform = Req.CaptureTransform;
            OutBatch.ImageWidth = ImageWidth;
            OutBatch.ImageHeight = ImageHeight;
            return true;
        }
        if (ReadBack(Req, OutBatch))
        {
            return true;
        }
        UE_LOG(LogRealisticSensors, Warning, TEXT("DVSGenerator_GPU: Failed to lock readback"));
        Stats.FailedBatches++;
    }

    return false;
}

bool FDVSEventGenerator_GPU::ReadBackAndAssemble(const FReadbackRequest& Req, FDVSEventBatch& OutBatch)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Gpu_ReadBackAndAssemble);
    if (!Req.Payload.IsValid() || Req.Payload->bCopyFailed.load() || Req.Payload->Data.Num() != TotalPixels)
    {
        return false;
    }

    // NOTE (perf fix 2 review): assembled 1-4 captures after the dispatch; the frame's per-frame settings (refractory,
    // event cap, timestamp mode, sigma, seeding and seed) are its capture's, not those of a SetConfig since.
    // Test: RealisticSensors.DVS.GpuReadback.OutputPin.ConfigAtCapture.
    TGuardValue<FDVSConfig> CaptureConfig(Config, Req.Config);

    // Assemble events with capture-time metadata from the request
    OutBatch = AssembleEvents(
        Req.Payload->Data,
        Req.FrameNumber,
        Req.CaptureStartNs,
        Req.CaptureEndNs,
        Req.CaptureTransform);
    return true;
}

bool FDVSEventGenerator_GPU::HasPendingResults() const
{
    for (const auto& Req : PendingReadbacks)
    {
        if (Req.bIsReady)
        {
            return true;
        }
    }
    return false;
}

int32 FDVSEventGenerator_GPU::GetPendingCount() const
{
    return PendingReadbacks.Num();
}

int64 FDVSEventGenerator_GPU::GetOldestPendingFrame() const
{
    // Every request it holds, ready or still in flight: TakeOldestReady hands a ready one back
    // past an unready one before it.
    int64 Oldest = INDEX_NONE;
    for (const FReadbackRequest& Request : PendingReadbacks)
    {
        Oldest = Oldest == INDEX_NONE ? Request.FrameNumber : FMath::Min(Oldest, Request.FrameNumber);
    }
    return Oldest;
}

void FDVSEventGenerator_GPU::FlushAllPending(TArray<FDVSEventBatch>& OutBatches)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_Gpu_FlushAllPending);
    OutBatches.Empty();

    // Wait for all readbacks. FlushRenderingCommands() submits the dispatches and their
    // EnqueueCopy, but it drains the render/RHI thread, NOT the GPU: IsReady() can still be
    // false right after it, and the poll loop below would then leave that batch behind — the
    // finding FSensorAsyncReadback::FlushPending records. The session-end
    // drain exports what this returns, so spin on the fences, bounded.
    if (PendingReadbacks.Num() > 0)
    {
        // Every dispatch lambda has run after this, and each one enqueues its copy (an in-graph pass)
        // and sets CopyEnqueued unconditionally, so every request with a readback has a fence that
        // will be written: wait on each one not yet ready. An empty window has no readback.
        FlushRenderingCommands();

        const double Deadline = FPlatformTime::Seconds() + 5.0;
        for (;;)
        {
            PollReadbacks();
            // The copies it issued are render commands: run them (a request is ready once its copy completed).
            FlushRenderingCommands();
            PollReadbacks();
            int32 NotReady = 0;
            for (const FReadbackRequest& Req : PendingReadbacks)
            {
                if (!Req.bIsReady && Req.Readback.IsValid())
                {
                    ++NotReady;
                }
            }
            if (NotReady == 0)
            {
                break;
            }
            if (FPlatformTime::Seconds() > Deadline)
            {
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("DVSGenerator_GPU: FlushAllPending timed out after 5s with %d readback(s) ")
                    TEXT("not GPU-complete or not copied; their batches will be missing"), NotReady);
                // NOTE (perf fix 2 review): given up and COUNTED (FailedBatches: generator_frames_dropped_incomplete),
                // as the CPU generator's flush gives up a frame that has not landed; they were left held, uncounted,
                // and surfaced as frames_unaccounted. A request with no readback (none was made) is not waited for and
                // stays held, as before (Reset drops it).
                PendingReadbacks.RemoveAll([this](const FReadbackRequest& Req)
                {
                    const bool bGiveUp = !Req.bEmptyWindow && !Req.bIsReady && Req.Readback.IsValid();
                    Stats.FailedBatches += bGiveUp ? 1 : 0;
                    return bGiveUp;
                });
                break;
            }
            FPlatformProcess::Sleep(0.0005f);
        }
    }

    // Collect all results
    FDVSEventBatch Batch;
    while (PollResults(Batch))
    {
        OutBatches.Add(MoveTemp(Batch));
    }
}

// ============================================================================
// Event Assembly
// ============================================================================

FDVSEventBatch FDVSEventGenerator_GPU::AssembleEvents(
    const TArray<uint32>& RawPixelData,
    int64 FrameNumber,
    int64 CaptureStartNs,
    int64 CaptureEndNs,
    const FTransform& CaptureTransform)
{
    FDVSEventBatch Batch;
    Batch.FrameNumber = FrameNumber;
    Batch.CaptureStartNs = CaptureStartNs;
    Batch.CaptureEndNs = CaptureEndNs;
    Batch.CaptureTransform = CaptureTransform;       // From capture time, NOT current transform
    Batch.ImageWidth = ImageWidth;
    Batch.ImageHeight = ImageHeight;
    Batch.Reserve(Config.HasEventLimit() ? Config.MaxEventsPerFrame / 10 : 1000000);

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

    // Process pixels in traversal order
    for (int32 i = 0; i < TraversalIndices.Num() && !bLimitReached; i++)
    {
        int32 Idx = TraversalIndices[i];
        int32 X = Idx % ImageWidth;
        int32 Y = Idx / ImageWidth;

        uint32 Packed = RawPixelData[Idx];

        // Unpack: EventCount in lower 8 bits, Polarity in next 8 bits
        uint8 EventCount = Packed & 0xFF;
        uint8 Polarity = (Packed >> 8) & 0xFF;

        if (EventCount == 0 || Polarity == 255)
        {
            continue;
        }

        // Apply refractory period
        int64 LastTs = LastEventTimestamp[Idx];
        int64 RefractoryEnd = LastTs + Config.RefractoryPeriodNs;
        int64 EffectiveStart = FMath::Max(CaptureStartNs, RefractoryEnd);

        if (EffectiveStart >= CaptureEndNs)
        {
            continue;
        }

        int64 TimeSpan = CaptureEndNs - EffectiveStart;
        int32 NumEvents = FMath::Min(static_cast<int32>(EventCount), 10);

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
    Stats.PipelineLatencyFrames = GetTypicalLatencyFrames();

    return Batch;
}

int64 FDVSEventGenerator_GPU::CalculateEventTimestamp(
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
// Configuration
// ============================================================================

void FDVSEventGenerator_GPU::UpdateConfig(const FDVSConfig& NewConfig)
{
    // NOTE (perf fix 2 review): what reaches frames already dispatched. The dispatch takes the thresholds, sigmas,
    // log epsilon and the mismatch map it has uploaded; a request carries the rest of its capture's per-frame
    // settings (FReadbackRequest::Config: refractory period, event cap, timestamp mode, sigma, seeding, a PerFrame
    // seed). A new mismatch seed is uploaded at the NEXT dispatch, so it applies from the next capture. The traversal
    // order and a Global timestamp stream are the generator's own state, used at assembly: rebuilt here, they apply
    // from this call on, in assembly order, so with Async readback also to the up to 4 frames dispatched before it and
    // not yet assembled (the CPU generator's NOTE says why they are not snapshotted).
    bool bPatternChanged = (Config.TraversalPattern != NewConfig.TraversalPattern) ||
                           (Config.PatternSeed != NewConfig.PatternSeed) ||
                           (Config.TraversalPattern == EDVSTraversalPattern::Custom &&
                            (Config.CustomTraversalString != NewConfig.CustomTraversalString ||
                             Config.CustomTraversalFilePath.FilePath != NewConfig.CustomTraversalFilePath.FilePath));

    bool bThresholdSeedChanged = (Config.ThresholdMismatchSeed != NewConfig.ThresholdMismatchSeed);
    bool bTimestampSeedChanged = (Config.TimestampSeed != NewConfig.TimestampSeed);

    Config = NewConfig;
    Config.Validate();
    bUseBlockingReadback = (Config.ReadbackMode == EDVSReadbackMode::Blocking);

    if (bPatternChanged)
    {
        BuildTraversalIndices();
    }

    if (bThresholdSeedChanged)
    {
        // Regenerate mismatch buffer with new seed
        ThresholdRandomStream.Initialize(Config.ThresholdMismatchSeed);
        GenerateThresholdMismatchBuffer();
    }

    if (bTimestampSeedChanged)
    {
        // Reset timestamp RNG with new seed
        TimestampRandomStream.Initialize(Config.TimestampSeed);
    }
}

void FDVSEventGenerator_GPU::Reset()
{
    // Flush pending
    TArray<FDVSEventBatch> Discard;
    FlushAllPending(Discard);
    // ...and drop what the flush gave up on (still not GPU-complete after its 5 s): held, a request
    // came back from a later poll with its old frame number, among the frames after the reset
    // (testbed 2.1i). Its render command has run (the flush's FlushRenderingCommands), and the
    // readback object is reference-counted, so dropping it here is what Shutdown does too.
    PendingReadbacks.Empty();

    // Reset state
    for (int32 i = 0; i < LastEventTimestamp.Num(); i++)
    {
        LastEventTimestamp[i] = 0;
    }

    // Release GPU buffer so it reinitializes
    ReferenceLumBuffer.SafeRelease();

    // The timestamp stream starts again too (the CPU generator's Reset has the reason): a
    // session's event times with TimestampSeeding = Global do not depend on earlier sessions.
    TimestampRandomStream.Initialize(Config.TimestampSeed);

    bIsFirstFrame = true;
    Stats.Reset();
}

// ============================================================================
// Helpers
// ============================================================================

void FDVSEventGenerator_GPU::DetectHDRFormat(UTextureRenderTarget2D* RT)
{
    if (!RT)
    {
        bIsHDR = false;
        return;
    }

    ETextureRenderTargetFormat Format = RT->RenderTargetFormat;
    bIsHDR = (Format == ETextureRenderTargetFormat::RTF_RGBA16f ||
              Format == ETextureRenderTargetFormat::RTF_RGBA32f ||
              Format == ETextureRenderTargetFormat::RTF_R16f ||
              Format == ETextureRenderTargetFormat::RTF_R32f);
}
