#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/DVS/DVSEventGenerator.h"
#include "HAL/ThreadSafeBool.h"
#include "Async/Future.h"
#include "Core/SensorAsyncReadback.h"

/**
 * FDVSEventGenerator_CPU
 * 
 * CPU implementation of DVS event generation.
 * 
 * TIMING MODEL:
 * ProcessFrame() accepts capture-time metadata (the event window, Transform) which is
 * stored with the batch.
 *
 * READBACK (perf fix 2): with Config.ReadbackMode Async the input frame is read back through an
 * FSensorAsyncReadback queue (no game-thread wait for the GPU) and its events are computed when it
 * lands, in submission order, a few captures later (GetTypicalLatencyFrames). Blocking, and a
 * frame asked for with bBlockingReadback, read the frame in the call (ReadLinearColorPixels) and
 * compute it there, after every frame still queued. The events are the same either way.
 * 
 * TIMESTAMP INTERPOLATION:
 * Supports Uniform, RateBased, and Stochastic timestamp modes.
 * Stochastic mode uses Inverse Gaussian sampling (CPU only).
 */
class REALISTICSENSORS_API FDVSEventGenerator_CPU : public IDVSEventGenerator
{
public:
    FDVSEventGenerator_CPU();
    virtual ~FDVSEventGenerator_CPU() override;

    virtual bool Initialize(int32 Width, int32 Height, const FDVSConfig& Config) override;
    virtual void Shutdown() override;
    virtual bool IsInitialized() const override { return bIsInitialized; }
    virtual bool IsAvailable() const override { return true; }

    virtual bool ProcessFrame(
        UTextureRenderTarget2D* RenderTarget,
        int64 FrameNumber,
        int64 CaptureStartNs,
        int64 CaptureEndNs,
        const FTransform& CaptureTransform,
        bool bBlockingReadback) override;

    virtual bool PollResults(FDVSEventBatch& OutBatch) override;
    virtual bool HasPendingResults() const override;
    virtual int32 GetPendingCount() const override;
    virtual int64 GetOldestPendingFrame() const override;

    virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) override;

    virtual void UpdateConfig(const FDVSConfig& NewConfig) override;
    virtual void Reset() override;

    virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::CPU; }
    virtual int32 GetTypicalLatencyFrames() const override;
    virtual int32 GetMaxRequestsInFlight() const override;
    virtual FDVSPipelineStats GetStats() const override { return Stats; }
    virtual bool HasRoomForFrame(UTextureRenderTarget2D* RenderTarget, int64 CaptureStartNs, int64 CaptureEndNs,
        bool bBlockingReadback) override;
    virtual FDVSRoomWaitStats GetRoomWaitStats() const override { return RoomWaits; }

private:
    /** Whether ProcessFrame queues a frame for an asynchronous readback (Async mode, not a blocking frame, the input
     *  queue made, an RGBA32f target) rather than computing it in the call. */
    bool QueuesAsync(const UTextureRenderTarget2D* RenderTarget, bool bBlockingReadback) const;
    /** Drives ProcessPixels with synthetic pixels (no render target under -nullrhi); a friend
     *  is the narrower change. */
    friend class FRSCaptureTimeDVSEventsInWindowTest;
    friend class FRSCaptureTimeDVSZeroWindowTest;
    friend struct FRSDVSSensorTestAccess;
    /** Queues a frame whose readback has not landed, then bursts empty windows behind it
     *  (RealisticSensors.DVS.CpuQueue.EmptyWindowBurstWaitsForRoom). */
    friend struct FRSDVSCaptureTimeTestAccess;

    FDVSConfig Config;
    int32 ImageWidth = 0;
    int32 ImageHeight = 0;

    /** A submitted frame not yet computed: its capture-time metadata; its pixels are in InputReadback (none for an
     *  empty window). Oldest first in QueuedFrames. */
    struct FQueuedFrame
    {
        int64 FrameNumber = -1;
        int64 CaptureStartNs = 0;
        int64 CaptureEndNs = 0;
        FTransform CaptureTransform;
        bool bEmptyWindow = false;
        /** The config at capture: the frame is computed with its per-frame settings (thresholds, sigmas, refractory,
         *  event cap, timestamp mode, sigma, seeding), whatever UpdateConfig set since. The traversal order, the
         *  mismatch map and a Global timestamp stream are not per frame (UpdateConfig's NOTE). */
        FDVSConfig Config;
    };

    /** Async readback of the input frames (RGBA32f, the DVS render target's format). */
    TUniquePtr<FSensorAsyncReadback> InputReadback;
    TArray<FQueuedFrame> QueuedFrames;

    /** The most frames queued (read back, not yet computed): a frame past it first waits for them
     *  (ComputeQueuedFrames with bWait). The readback lands 3-4 captures after its enqueue
     *  (FSensorAsyncReadback's LATENCY); 7 is one under the queue's own cap (8), whose backstop
     *  drop then never fires. */
    static constexpr int32 MaxQueuedFrames = 7;

    TArray<float> ReferenceLogLum;
    TArray<int64> LastEventTimestamp;
    TArray<FDVSEventBatch> CompletedBatches;

    /** Precomputed pixel traversal order */
    TArray<int32> TraversalIndices;

    /** Per-pixel threshold mismatch values (N(0,1) samples, fixed at init) */
    TArray<float> ThresholdMismatch;

    FDVSPipelineStats Stats;
    /** The full-queue waits of ProcessFrame (GetRoomWaitStats); zeroed by Initialize only. */
    FDVSRoomWaitStats RoomWaits;
    FRandomStream ThresholdRandomStream;   // For threshold mismatch generation
    FRandomStream TimestampRandomStream;   // For stochastic timestamp jitter

    bool bIsInitialized = false;
    /** The next SUBMITTED frame is the first (it takes the reference): decides an empty window at submission. */
    bool bIsFirstFrame = true;
    /** ReferenceLogLum holds a computed frame's reference. False until the first frame is computed; a first frame
     *  whose readback was lost leaves it false, and the next computed frame takes the reference instead. */
    bool bHasReference = false;
    /** The end (ns) of the last frame computed against the reference; INDEX_NONE before one. A frame whose readback
     *  was lost leaves it behind, and the next frame's events are placed from it (ComputeFrame's NOTE). */
    int64 LastComputedEndNs = INDEX_NONE;

    mutable FCriticalSection CompletedLock;

    void BuildTraversalIndices();
    void GenerateThresholdMismatch();

    bool CopyPixelsFromRenderTarget(UTextureRenderTarget2D* RT, TArray<FLinearColor>& OutPixels);

    /** Compute the queued frames whose pixels have landed, oldest first, stopping at the first still in flight.
     *  bWait: flush the readback queue first (FSensorAsyncReadback::FlushPending) and give up on any frame that still
     *  has not landed (FDVSPipelineStats::FailedBatches), so that nothing queued is left. */
    void ComputeQueuedFrames(bool bWait);
    /** One frame's batch from its pixels: the reference (an empty batch) when there is none yet, else its events. */
    void ComputeFrame(const FQueuedFrame& Frame, const TArray<FLinearColor>& Pixels);
    void AddEmptyBatch(const FQueuedFrame& Frame);
    
    FDVSEventBatch ProcessPixels(
        const TArray<FLinearColor>& Pixels,
        int64 FrameNumber,
        int64 CaptureStartNs,
        int64 CaptureEndNs,
        const FTransform& CaptureTransform);
    
    float ColorToLuminance(const FLinearColor& Color) const;
    float ComputeLogLuminance(float Luminance) const;
    float GetThreshold(bool bPositive, int32 PixelIndex);

    /** Calculate event timestamp based on TimestampMode config */
    int64 CalculateEventTimestamp(
        int32 EventIndex,
        int32 NumEvents,
        int64 EffectiveStart,
        int64 CaptureEndNs,
        int64 TimeSpan,
        float& InOutCumulativeTime);
};
