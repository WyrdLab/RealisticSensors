#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/DVS/DVSEventGenerator.h"
#include "RenderGraphResources.h"
#include <atomic>

class FRHIGPUBufferReadback;
/** A landed readback's copy, filled on the render thread (DVSEventGenerator_GPU.cpp). */
struct FDVSReadbackPayload;

/**
 * FDVSEventGenerator_GPU
 * 
 * GPU compute shader implementation with async readback pipeline.
 * 
 * TIMING MODEL:
 * FReadbackRequest stores all capture-time metadata (the event window, Transform).
 * When events are assembled from GPU readback data, the batch contains
 * the original capture-time values, NOT the current time when polled.
 * 
 * TIMESTAMP INTERPOLATION:
 * Supports all timestamp modes: Uniform, RateBased, and Stochastic.
 * Timestamp calculation occurs during event assembly (CPU-side after readback).
 */
class REALISTICSENSORS_API FDVSEventGenerator_GPU : public IDVSEventGenerator
{
public:
    FDVSEventGenerator_GPU();
    virtual ~FDVSEventGenerator_GPU() override;

    virtual bool Initialize(int32 Width, int32 Height, const FDVSConfig& Config) override;
    virtual void Shutdown() override;
    virtual bool IsInitialized() const override { return bIsInitialized; }
    virtual bool IsAvailable() const override;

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

    virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::GPU; }
    /** NOTE: 3, not 2, since perf fix 2: the copy out of a landed readback is a render command of its own, read
     *  a capture later, where it was a render fence waited on inside the poll. */
    virtual int32 GetTypicalLatencyFrames() const override { return bUseBlockingReadback ? 0 : 3; }
    virtual int32 GetMaxRequestsInFlight() const override { return MaxReadbacksInFlight; }
    virtual FDVSPipelineStats GetStats() const override { return Stats; }
    virtual bool HasRoomForFrame(UTextureRenderTarget2D* RenderTarget, int64 CaptureStartNs, int64 CaptureEndNs,
        bool bBlockingReadback) override;
    virtual FDVSRoomWaitStats GetRoomWaitStats() const override { return RoomWaits; }

    /** The readback mode, as Initialize or UpdateConfig last took it from the config's
     *  ReadbackMode: blocking waits for the GPU inside each frame's dispatch (see DispatchBlocks).
     *  @return true for blocking readback. */
    bool IsBlockingReadback() const { return bUseBlockingReadback; }

    /** Whether one frame's dispatch waits for the GPU (SubmitAndBlockUntilGPUIdle) before its
     *  render command returns: the generator's mode says so (EDVSReadbackMode::Blocking), or the
     *  frame was asked for it (ProcessFrame's bBlockingReadback: a synchronous capture). Pure, so
     *  it is tested without an RHI. Test: RealisticSensors.DVS.Synchronous.FrameCanAskForBlockingReadback.
     *  @param bModeBlocking   The generator is in blocking readback mode (IsBlockingReadback).
     *  @param bFrameBlocking  The frame asked for a blocking readback.
     *  @return true when either is true. */
    static bool DispatchBlocks(bool bModeBlocking, bool bFrameBlocking) { return bModeBlocking || bFrameBlocking; }

private:
    /**
     * FReadbackRequest
     * 
     * Stores all capture-time metadata along with GPU readback state.
     * When readback completes, these values populate the FDVSEventBatch.
     */
    struct FReadbackRequest
    {
        int64 FrameNumber = -1;
        int64 CaptureStartNs = 0;
        int64 CaptureEndNs = 0;
        FTransform CaptureTransform;         // Sensor transform at capture
        double EnqueueTime = 0.0;            // Platform time when enqueued (for latency stats)
        TSharedPtr<FRHIGPUBufferReadback> Readback;
        /** Set on the render thread once the dispatch lambda's graph has run, its copy pass with
         *  it: before that a poll must not touch the readback's fence (PollReadbacks). */
        TSharedPtr<std::atomic<bool>> CopyEnqueued;
        /** Where the render thread copies the landed readback (PollReadbacks issues the copy once
         *  the readback IsReady). Shared and captured by value: it outlives a dropped request. */
        TSharedPtr<FDVSReadbackPayload, ESPMode::ThreadSafe> Payload;
        /** The copy into Payload has been issued (it is issued once, in request order). */
        bool bCopyIssued = false;
        /** The batch can be taken: an empty window, or the copy into Payload has completed. */
        bool bIsReady = false;
        /** The config at dispatch: the batch is assembled with its per-frame settings (UpdateConfig's NOTE says
         *  which of the generator's state is not per frame). */
        FDVSConfig Config;
        /** An empty window: no dispatch, no readback — polled (in order) as an empty batch. */
        bool bEmptyWindow = false;
    };

    FDVSConfig Config;
    int32 ImageWidth = 0;
    int32 ImageHeight = 0;
    int32 TotalPixels = 0;

    TRefCountPtr<FRDGPooledBuffer> ReferenceLumBuffer;
    TRefCountPtr<FRDGPooledBuffer> ThresholdMismatchBuffer;
    TArray<float> ThresholdMismatchData;  // CPU-side data for lazy GPU upload

    TArray<FReadbackRequest> PendingReadbacks;
    TArray<int64> LastEventTimestamp;
    FRandomStream ThresholdRandomStream;   // For threshold mismatch generation
    FRandomStream TimestampRandomStream;   // For stochastic timestamp jitter

    /** Precomputed pixel traversal order for event assembly */
    TArray<int32> TraversalIndices;

    FDVSPipelineStats Stats;
    /** The full-queue waits of ProcessFrame (GetRoomWaitStats); zeroed by Initialize only. */
    FDVSRoomWaitStats RoomWaits;

    bool bIsInitialized = false;
    bool bIsFirstFrame = true;
    bool bUseBlockingReadback = false;
    bool bIsHDR = false;
    bool bNeedsMismatchBufferUpload = false;  // Flag for lazy upload

    /** The most readbacks in flight (dispatched, not yet copied out); a dispatch past it waits for the oldest
     *  (WaitForRoom). */
    static constexpr int32 MaxReadbacksInFlight = 4;

    void BuildTraversalIndices();
    void GenerateThresholdMismatchBuffer();

    /** False when nothing was dispatched (no render target resource). */
    bool DispatchCompute(
        UTextureRenderTarget2D* RenderTarget,
        int64 FrameNumber,
        int64 CaptureStartNs,
        int64 CaptureEndNs,
        const FTransform& CaptureTransform,
        bool bBlockingReadback);

    /** Move the requests on, oldest first, without waiting: a request whose readback IsReady gets
     *  its copy issued (a render command: Lock, copy into its Payload, Unlock), and one whose copy
     *  completed is ready. A copy is issued only once every older request's has been, so copies,
     *  and so batches, complete in submission order (AssembleEvents' state needs it). In blocking
     *  readback mode the issued copies are waited for here (a render fence), as before. */
    void PollReadbacks();

    /** Before a dispatch: while MaxReadbacksInFlight readbacks are in flight, wait for the oldest to land (render
     *  commands flushed, polled), up to 5 s; then drop the oldest still in flight (Stats.FailedBatches, a Warning). */
    void WaitForRoom();
    /** The readbacks dispatched and not yet ready (empty windows excluded): what MaxReadbacksInFlight limits. */
    int32 NumReadbacksInFlight() const;

    /** PollResults' walk: take the OLDEST ready request out of the list and answer with its
     *  batch — an empty one for an empty window, else what ReadBack makes of it. A request whose
     *  ReadBack fails (its readback could not be locked) is counted in Stats.FailedBatches and
     *  the walk goes on to the next. False when no ready request yielded a batch. ReadBack is a
     *  parameter so the walk is tested without an RHI. */
    bool TakeOldestReady(FDVSEventBatch& OutBatch,
        TFunctionRef<bool(const FReadbackRequest&, FDVSEventBatch&)> ReadBack);

    /** Assemble a ready request's events from its copied payload. False when the copy failed
     *  (the readback could not be locked). */
    bool ReadBackAndAssemble(const FReadbackRequest& Req, FDVSEventBatch& OutBatch);

    /** Automation fence (RealisticSensors.DVS.GpuFlush.FailedLockDoesNotSkipTheNextRequest):
     *  queues ready requests and drives TakeOldestReady with a ReadBack of its own. */
    friend struct FRSDVSGpuTestAccess;

    FDVSEventBatch AssembleEvents(
        const TArray<uint32>& RawPixelData,
        int64 FrameNumber,
        int64 CaptureStartNs,
        int64 CaptureEndNs,
        const FTransform& CaptureTransform);

    /** Calculate event timestamp based on TimestampMode config */
    int64 CalculateEventTimestamp(
        int32 EventIndex,
        int32 NumEvents,
        int64 EffectiveStart,
        int64 CaptureEndNs,
        int64 TimeSpan,
        float& InOutCumulativeTime);

    void DetectHDRFormat(UTextureRenderTarget2D* RT);
};
