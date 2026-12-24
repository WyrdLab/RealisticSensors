// A DVS sensor that captures under -nullrhi through its real capture, frame worker and delivery (testbed perf 3d
// step 6), for RealisticSensors.DVS.OnWorker.*: it renders nothing (CapturePasses), its source RGB readback is queued
// without a render target texture (QueueSourceRgbReadback) and landed by the test (LandRgb, into the sensor's real
// readback queue), its event generator is a fake the test installs, and one frame step's computing can be held by a
// gate (SubmitFrameStep). Also a generator with a fixed latency that the tests share.
#pragma once

#include "CoreMinimal.h"
#include <atomic>
#include "CameraSensors/DVS/DVSSensor.h"
#include "TestCameraSensor.h"
#include "TestDvsGeneratorFakes.h"
#include "TestFrameWorkerOwner.h"
#include "TestWorkerDvsSensor.generated.h"

namespace RealisticSensorsTests
{
    /**
     * A generator whose frame's batch can be POLLED once Latency later frames were submitted (0: at once);
     * FlushAllPending hands over everything. A frame with a non-empty window has two events: a positive one at
     * pixel (Frame % Width, 1) and a negative one at (2, Frame % Height), inside the window.
     */
    class FWorkerDvsGenerator : public FTestDvsGeneratorBase
    {
    public:
        explicit FWorkerDvsGenerator(int32 InLatency, int32 InWidth, int32 InHeight)
            : Latency(InLatency), Width(InWidth), Height(InHeight) {}

        int32 Latency;
        /** The wall time a wait at a full queue (bHasRoom false) is counted as. */
        double SimulatedWaitSeconds = 0.004;
        int32 Width;
        int32 Height;
        TArray<FDVSEventBatch> InFlight;   // oldest first
        int64 LastSubmitted = INDEX_NONE;
        /** Every frame ProcessFrame took, in order. */
        TArray<int64> Taken;
        /** The most InFlight ever held. */
        int32 MaxInFlight = 0;
        /** When above 0, HasRoomForFrame answers as a real generator does: room while fewer than this many frames are
         *  NOT yet ready (submitted fewer than Latency frames ago); READY batches are not counted, as neither real
         *  generator counts them (GPU: readbacks in flight, 4; CPU: frames not yet computed, 7). */
        int32 NotReadyLimit = 0;
        /** When 0 or more, a frame's batch is ready once Clock (the test's capture count) reaches its frame number plus
         *  Latency, as a real generator's readback is ready after TIME passes, whether or not frames are taken; below 0,
         *  once Latency later frames were submitted. */
        int64 Clock = INDEX_NONE;
        bool IsReady(int64 FrameNumber) const { return FrameNumber + Latency <= (Clock >= 0 ? Clock : LastSubmitted); }

        virtual bool HasRoomForFrame(UTextureRenderTarget2D*, int64, int64, bool) override
        {
            if (NotReadyLimit <= 0)
            {
                return bHasRoom;
            }
            int32 NotReady = 0;
            for (const FDVSEventBatch& B : InFlight) { NotReady += IsReady(B.FrameNumber) ? 0 : 1; }
            return NotReady < NotReadyLimit;
        }

        virtual bool ProcessFrame(UTextureRenderTarget2D*, int64 FrameNumber, int64 CaptureStartNs, int64 CaptureEndNs,
            const FTransform& CaptureTransform, bool bBlockingReadback) override
        {
            if (!bHasRoom && !bBlockingReadback)
            {
                // A full queue: the frame is taken after a wait, as the real generators' WaitForRoom counts one.
                ++RoomWaits.Waits;
                RoomWaits.WaitSeconds += SimulatedWaitSeconds;
            }
            LastSubmitted = FrameNumber;
            Taken.Add(FrameNumber);
            FDVSEventBatch& B = AddBatch(InFlight, FrameNumber, CaptureStartNs, CaptureEndNs, CaptureTransform, Width, Height);
            if (CaptureEndNs > CaptureStartNs)
            {
                B.Add(static_cast<uint16>(FrameNumber % Width), 1, CaptureStartNs + 1, DVSPolarity::Positive);
                B.Add(2, static_cast<uint16>(FrameNumber % Height), CaptureStartNs + 2, DVSPolarity::Negative);
            }
            MaxInFlight = FMath::Max(MaxInFlight, InFlight.Num());
            return true;
        }
        virtual bool PollResults(FDVSEventBatch& OutBatch) override
        {
            if (InFlight.IsEmpty() || !IsReady(InFlight[0].FrameNumber)) { return false; }
            OutBatch = InFlight[0];
            InFlight.RemoveAt(0);
            return true;
        }
        virtual bool HasPendingResults() const override
        {
            return !InFlight.IsEmpty() && IsReady(InFlight[0].FrameNumber);
        }
        virtual int32 GetPendingCount() const override { return InFlight.Num(); }
        virtual int64 GetOldestPendingFrame() const override { return OldestFrameOf(InFlight); }
        virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) override
        {
            OutBatches = MoveTemp(InFlight);
            InFlight.Reset();
        }
        virtual void Reset() override { InFlight.Reset(); LastSubmitted = INDEX_NONE; }
        virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::CPU; }
        virtual int32 GetTypicalLatencyFrames() const override { return Latency; }
        virtual int32 GetMaxRequestsInFlight() const override { return 0; }
    };
}

/** UDVSSensor's fence for the worker DVS tests (its friend). */
struct FRSDVSWorkerTestAccess
{
    /** Open Dvs's diagnostic table at its export folder, as its first diagnostic row would (none is read under
     *  -nullrhi). */
    static void OpenDiagnosticTable(UDVSSensor* Dvs) { Dvs->OpenDiagnosticTable(); }

    /** UDVSSensor::ComputeSourceRgb, the source RGB step's computing, on a landed frame (Landed not null) or on
     *  pixels read in the capture (Read) (RealisticSensors.DVS.SourceRgb.ReadInPlaceMatchesCopy). */
    static FSensorFrameOutput ComputeSourceRgb(const FSensorTimingInfo& Timing, const FSensorReadbackFrame* Landed,
        const TArray<FLinearColor>& Read, const TArray<FDVSOutputConfig>& Outputs, FIntPoint Raster)
    {
        UDVSSensor::FSourceRgbPixels Pixels;
        if (Landed)
        {
            Pixels.Landed = *Landed;
            Pixels.bLanded = true;
        }
        else
        {
            Pixels.Read = Read;
        }
        return UDVSSensor::ComputeSourceRgb(Timing, MoveTemp(Pixels), Outputs, Raster);
    }

    /** UDVSSensor::ComputeBatch painting Batch's visualization at Raster with the colours given, no outputs
     *  (RealisticSensors.DVS.OnWorker.VisualizationUnderPoisonedRecycler).
     *  @return The painted visualization's payload; null when none was painted. */
    static TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> PaintVisualization(const FDVSEventBatch& Batch, FIntPoint Raster,
        FColor Background, FColor Positive, FColor Negative)
    {
        UDVSSensor::FBatchJob Job;
        Job.Batch = MakeShared<const FDVSEventBatch, ESPMode::ThreadSafe>(Batch);
        Job.Timing.FrameNumber = Batch.FrameNumber;
        Job.BackgroundColor = Background;
        Job.PositiveColor = Positive;
        Job.NegativeColor = Negative;
        Job.PaintRaster = Raster;
        Job.RecordRaster = Raster;
        Job.bPaint = true;
        Job.State = MakeShared<FDVSComputeState, ESPMode::ThreadSafe>();
        const TSharedPtr<FDVSComputeState, ESPMode::ThreadSafe> State = Job.State;
        UDVSSensor::ComputeBatch(MoveTemp(Job));
        return State->LastVisualization;
    }
};

UCLASS()
class UTestWorkerDvsSensor : public UDVSSensor
{
    GENERATED_BODY()

public:
    /** The timing each asynchronous capture queued its source RGB with, by frame (QueueSourceRgbReadback). */
    TMap<int64, FSensorTimingInfo> QueuedRgb;
    /** The frame steps handed to the frame worker, in order: "rgb 0", "batch 0". */
    TArray<FString> Submitted;
    /** The step whose computing is held: its frame (INDEX_NONE: none) and kind. */
    int64 HoldFrame = INDEX_NONE;
    FDVSFrameStep::EKind HoldKind = FDVSFrameStep::EKind::Batch;
    FRSFrameWorkerGateRef HoldStarted = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    FRSFrameWorkerGateRef HoldRelease = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    FRSFrameWorkerGateRef HoldFinished = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    /** The live-view payloads its deliveries uploaded, in order. */
    TArray<FSensorPayloadRef> Uploaded;
    /** Before each step is handed over, wait until every step in flight has finished computing: a cap wait then
     *  delivers every step ahead of it (Collect delivers every finished one), the same way every run. */
    bool bSettleBeforeSubmit = false;
    /** Metered steps: step n (in hand-over order, from 0) computes only once StepsAllowed exceeds n; StepsFinished
     *  counts the metered steps that have. A test lets the worker free one slot per capture this way. */
    bool bMeterSteps = false;
    TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> StepsAllowed = MakeShared<std::atomic<int32>, ESPMode::ThreadSafe>(0);
    TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> StepsFinished = MakeShared<std::atomic<int32>, ESPMode::ThreadSafe>(0);
    int32 NextMeteredStep = 0;

    /** @return The frames taken and not yet handed over (UDVSSensor::CountFramesTakenAhead). */
    int32 TakenAhead() const { return CountFramesTakenAhead(); }

    /** Replace the generator InitializeSensor made with Gen (taken), as a new generator leaves the sensor. */
    void InstallGenerator(IDVSEventGenerator* Gen)
    {
        if (Generator)
        {
            Generator->Shutdown();
        }
        Generator = TUniquePtr<IDVSEventGenerator>(Gen);
        PreviousRenderNs = INDEX_NONE;
    }

    /** Frame's source RGB readback lands with Pixels (ImageWidth x ImageHeight), in the sensor's own queue.
     *  @return false when the frame never queued one. */
    bool LandRgb(int64 Frame, const TArray<FLinearColor>& Pixels)
    {
        const FSensorTimingInfo* Timing = QueuedRgb.Find(Frame);
        if (!Timing || !SourceRgbReadback)
        {
            return false;
        }
        FSensorReadbackFrame Landed = RealisticSensorsTests::MakeHdr32ReadbackFrame(Pixels, ImageWidth, ImageHeight);
        SourceRgbReadback->AddLandedFrameForTest(*Timing, MoveTemp(Landed.Bytes));
        return true;
    }

    /** @return The batches held for their source RGB. */
    int32 NumHeldBatches() const { return BatchesAwaitingSourceRgb.Num(); }
    /** @return The source RGB readbacks in flight. */
    int32 NumRgbInFlight() const { return SourceRgbInFlight.Num(); }
    /** Make the event visualization's buffer another size (as one sized at an earlier init would be). */
    void SetVisualizationBufferNum(int32 Num) { VisualizationBufferNum = Num; }
    /** One capture's DVS step as PerformCapture runs it, WITHOUT the delivery a capture's start makes: the account's
     *  tick, the base's per-frame copy, then ProcessCapturedData (as the GPU output-pin tests drive it). */
    void CaptureWithoutDelivery(const FSensorTimingInfo& Timing)
    {
        Pipeline.GetRendezvous().BeginTick();
        Pipeline.RecordFrame(Timing.FrameNumber);
        ProcessCapturedData(Timing);
    }
    /** @return The session's account (session_stats). */
    TSharedRef<FJsonObject> SessionStats() const { return SessionStatsToJson(/*bFinal*/ true); }

protected:
    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override {}
    virtual bool QueueSourceRgbReadback(const FSensorTimingInfo& TimingInfo) override
    {
        QueuedRgb.Add(TimingInfo.FrameNumber, TimingInfo);
        return true;
    }
    virtual bool SubmitFrameStep(int64 Frame, FDVSFrameStep::EKind Kind, FSensorFrameSettings&& Settings,
        FSensorFrameCompute&& Compute) override
    {
        if (bSettleBeforeSubmit && Pipeline.GetFrameWorkerForTest())
        {
            FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Pipeline.GetFrameWorkerForTest(), 10.0);
        }
        Submitted.Add(FString::Printf(TEXT("%s %lld"), Kind == FDVSFrameStep::EKind::SourceRgb ? TEXT("rgb") : TEXT("batch"), Frame));
        if (bMeterSteps)
        {
            Compute = [Inner = MoveTemp(Compute), Seq = NextMeteredStep++, Allowed = StepsAllowed, Finished = StepsFinished]() mutable
            {
                while (Allowed->load() <= Seq)
                {
                    FPlatformProcess::Sleep(0.0002f);   // polls the test's meter; the meter is the mechanism
                }
                FSensorFrameOutput Output = Inner();
                ++*Finished;
                return Output;
            };
        }
        if (Frame == HoldFrame && Kind == HoldKind)
        {
            Compute = [Inner = MoveTemp(Compute), Started = HoldStarted, Release = HoldRelease, Finished = HoldFinished]() mutable
            {
                Started->Open();
                Release->WaitUnbounded();
                FSensorFrameOutput Output = Inner();
                Finished->Open();
                return Output;
            };
        }
        return Super::SubmitFrameStep(Frame, Kind, MoveTemp(Settings), MoveTemp(Compute));
    }
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels) override
    {
        Uploaded.Add(Pixels);
        Super::UploadVisualizationPayload(Pixels);
    }
};
