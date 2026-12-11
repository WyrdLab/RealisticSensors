#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/DVS/DVSTypes.h"

class UTextureRenderTarget2D;

/** The full-queue waits a generator's ProcessFrame made (its WaitForRoom): how often a frame found the queue at its
 *  limit and waited for room, and the wall time those waits took. Counted from Initialize; Reset does not zero it, so a
 *  reader takes differences (UDVSSensor: session_stats `generator_waits` / `generator_wait_ms`). Game thread. */
struct FDVSRoomWaitStats
{
    /** ProcessFrame calls that waited for room. */
    int64 Waits = 0;
    /** The wall time of those waits, in seconds. */
    double WaitSeconds = 0.0;
};

/**
 * IDVSEventGenerator
 * 
 * Interface for DVS event generation backends.
 * 
 * TIMING MODEL:
 * ProcessFrame() accepts capture-time metadata (the event window, Transform) which is
 * stored with the processing request and propagated through the async pipeline.
 * When PollResults() returns a batch, all timing fields reflect the original
 * capture moment, NOT the poll time. This is critical for:
 * - Multi-sensor synchronization in ML datasets
 * - Accurate pose estimation for moving sensors
 * - CARLA-compatible timestamp semantics
 */
class REALISTICSENSORS_API IDVSEventGenerator
{
public:
    virtual ~IDVSEventGenerator() = default;

    /** Size the per-pixel state, take a validated copy of the config (FDVSConfig::Validate), seed
     *  the threshold-mismatch and timestamp streams, build the traversal order and reset the
     *  statistics (FDVSPipelineStats::Reset); the next frame is a first frame (it sets the
     *  reference, no events).
     *  @param Width   Image width, pixels; must be > 0.
     *  @param Height  Image height, pixels; must be > 0.
     *  @param Config  The DVS config; the generator keeps its own copy.
     *  @return false, with an Error, when Width or Height is <= 0, or (GPU) when compute shaders
     *          are not available (IsAvailable); true otherwise. */
    virtual bool Initialize(int32 Width, int32 Height, const FDVSConfig& Config) = 0;
    /** Flush what is pending (FlushAllPending), discard it, and release the per-pixel state;
     *  nothing when not initialized. The implementations' destructors call it. */
    virtual void Shutdown() = 0;
    /** Whether Initialize succeeded and Shutdown has not run since.
     *  @return true while initialized. */
    virtual bool IsInitialized() const = 0;
    /** Whether this backend can run in this process.
     *  @return CPU: always true. GPU: true when the RHI supports compute shaders
     *          (FDVSComputeShaderUtils::IsComputeShaderSupported). */
    virtual bool IsAvailable() const = 0;

    /**
     * Process a frame and generate DVS events.
     * 
     * @param RenderTarget      Source image render target
     * @param FrameNumber       Frame number for this capture
     * @param CaptureStartNs    Event window start: the PREVIOUS render's world time (ns),
     *                          the reference the brightness change is measured from
     *                          (ADR-0034 decision A). == CaptureEndNs on the first frame.
     * @param CaptureEndNs      Event window end: THIS render's world time (ns)
     * @param CaptureTransform  Sensor world transform at capture time
     * @param bBlockingReadback The caller collects this frame's batch before its capture returns
     *                          (a synchronous capture: FlushAllPending right after this call).
     *                          The GPU generator then reads THIS frame back on its blocking path,
     *                          whatever Config.ReadbackMode says, so the batch is ready when it is
     *                          collected. The CPU generator then reads and computes this frame in
     *                          the call, after every frame it still has queued.
     * 
     * Events are placed inside [CaptureStartNs, CaptureEndNs] — where the change they
     * encode happened. All timing parameters are propagated unchanged to the resulting
     * FDVSEventBatch when polled. An EMPTY window (CaptureEndNs <= CaptureStartNs after the
     * first frame: a paused world, two captures in one tick) yields an empty batch and leaves
     * the brightness reference untouched — the change is reported in the next non-empty window.
     *
     * @return true when the frame was CONSUMED (a batch for it will be polled); false when it
     *         was not (not initialized, no render target / resource, a failed pixel copy) — the
     *         caller must then not treat this render as the next window's start.
     */
    virtual bool ProcessFrame(
        UTextureRenderTarget2D* RenderTarget,
        int64 FrameNumber,
        int64 CaptureStartNs,
        int64 CaptureEndNs,
        const FTransform& CaptureTransform,
        bool bBlockingReadback) = 0;

    /** Take the oldest-submitted finished batch the generator holds. The GPU generator first
     *  checks its in-flight readbacks; a ready one whose readback cannot be locked is dropped
     *  (counted in FDVSPipelineStats::FailedBatches, with a Warning) and the next ready one taken.
     *  @param OutBatch  Receives the batch; unchanged when this returns false.
     *  @return true when a batch was taken; false when none is finished. */
    virtual bool PollResults(FDVSEventBatch& OutBatch) = 0;
    /** Whether a finished batch is held, without taking it.
     *  @return CPU: true when it holds a computed batch (a frame still being read back is not one). GPU: true when
     *          it holds an empty-window request (ready from the moment ProcessFrame makes it) or a
     *          readback already found finished at its last check (each ProcessFrame, PollResults
     *          and FlushAllPending): a readback that finished since then reads false until the
     *          next one. */
    virtual bool HasPendingResults() const = 0;
    /** How many frames the generator holds.
     *  @return CPU: the computed batches not yet taken and the frames still being read back. GPU: every
     *          request held, finished or still in flight, empty windows included. */
    virtual int32 GetPendingCount() const = 0;
    /** The lowest frame number among the frames the generator still HOLDS — submitted and not
     *  yet handed back by PollResults / FlushAllPending, ready or not — or INDEX_NONE when it
     *  holds none. Results do NOT come back in frame order (an empty-window request is ready at
     *  once and overtakes a readback still in flight), so "frame N came back" says nothing about
     *  N - 1: the sensor keeps what it stored for a frame until this passes it.
     *  Test: RealisticSensors.DVS.FrameState.LateFrameKeepsItsState.
     *  @return The lowest frame number held; INDEX_NONE when none is held. */
    virtual int64 GetOldestPendingFrame() const = 0;

    /** Collect every batch the generator can finish now. The CPU generator waits for the frames it
     *  is still reading back (up to 5 s; one still not landed is given up, FailedBatches), computes
     *  them in order and hands over all it holds. The GPU generator flushes the render commands, waits up to 5 s for its requests'
     *  GPU work, then takes every finished one as PollResults does; a request still not
     *  GPU-complete after 5 s is left held, with a Warning.
     *  @param OutBatches  Emptied, then receives the batches, in submission order. */
    virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) = 0;

    /** Replace the config with a validated copy of NewConfig, keeping the reference image and the
     *  held batches. Rebuilds the traversal order when the pattern or its seed changed (or, for
     *  Custom, the custom string or file path, compared ignoring case), regenerates the threshold
     *  mismatch when ThresholdMismatchSeed changed, and restarts the timestamp stream when
     *  TimestampSeed changed. The GPU generator also takes its blocking mode from ReadbackMode.
     *  ProcessingMode is not applied: the backend is fixed.
     *  @param NewConfig  The new config. */
    virtual void UpdateConfig(const FDVSConfig& NewConfig) = 0;
    /** Start again as if just initialized: discard the held batches, drop the per-pixel reference
     *  (the next frame is a first frame, which sets it again), zero the last-event times, restart
     *  the timestamp stream and reset the statistics. The GPU generator flushes (FlushAllPending),
     *  discards what it gets, and drops every request the flush gave up on (not GPU-complete after
     *  5 s), so none is handed back later with its old frame number among the frames submitted
     *  after the reset. Test: RealisticSensors.DVS.GpuFlush.ResetDropsAbandonedReadbacks. */
    virtual void Reset() = 0;

    /** The backend this generator is.
     *  @return EDVSProcessingMode::CPU or ::GPU, never Auto. */
    virtual EDVSProcessingMode GetProcessingMode() const = 0;
    /** The nominal delay between ProcessFrame and the frame's batch being ready (a constant, not
     *  measured).
     *  @return Frames: 0 with Blocking readback; with Async, CPU 3 (its input's readback queue) and
     *          GPU 3 (the buffer readback, then the copy out of it). */
    virtual int32 GetTypicalLatencyFrames() const = 0;
    /** The most frames this generator holds in flight: a frame past it first waits (up to 5 s) —
     *  the GPU generator for its oldest readback, the CPU one for every queued frame; one still not
     *  landed then is given up, FDVSPipelineStats::FailedBatches (until perf fix 2 the oldest was
     *  dropped at once); 0 = no such limit (it computes each frame in its
     *  ProcessFrame). Written as session_stats `generator_request_limit`.
     *  @return CPU: 0 with Blocking readback (every frame computed in its call), 7 with Async (frames
     *          read back, not yet computed); GPU 4. */
    virtual int32 GetMaxRequestsInFlight() const = 0;
    /** The generator's running statistics, reset by Initialize and Reset.
     *  @return A copy of them. */
    virtual FDVSPipelineStats GetStats() const = 0;

    /** Whether ProcessFrame, called now with these arguments, would NOT wait for room at the generator's in-flight
     *  limit (GetMaxRequestsInFlight): the same test its wait makes, so a sensor whose session drops frames rather than
     *  wait (ESensorBacklogPolicy::Drop) can leave the frame out before the generator takes it. The GPU generator polls
     *  its readbacks first, as ProcessFrame does.
     *  @param RenderTarget       The target ProcessFrame would be given.
     *  @param CaptureStartNs     The frame's window start, as ProcessFrame would be given it.
     *  @param CaptureEndNs       The frame's window end.
     *  @param bBlockingReadback  As ProcessFrame's.
     *  @return true when the frame would be taken without a wait: below the limit, an empty window that does not
     *          queue behind it (GPU), Blocking readback or a blocking frame (CPU), or no limit at all. */
    virtual bool HasRoomForFrame(UTextureRenderTarget2D* RenderTarget, int64 CaptureStartNs, int64 CaptureEndNs,
        bool bBlockingReadback) = 0;

    /** The full-queue waits ProcessFrame made since Initialize (FDVSRoomWaitStats).
     *  @return The waits and their wall time. */
    virtual FDVSRoomWaitStats GetRoomWaitStats() const = 0;
};

/**
 * FDVSGeneratorFactory
 * 
 * Factory for creating DVS event generators.
 */
class REALISTICSENSORS_API FDVSGeneratorFactory
{
public:
    /** Make a generator for a processing mode, not yet initialized. Its readback mode is the
     *  config's ReadbackMode, which Initialize takes.
     *  @param Mode  CPU makes a CPU generator. GPU and Auto make a GPU generator when
     *               IsGPUAvailable, else a CPU one (GPU with a Warning).
     *  @return The generator; never null. */
    static TUniquePtr<IDVSEventGenerator> Create(EDVSProcessingMode Mode);

    /** Whether a GPU generator can run in this process.
     *  @return FDVSComputeShaderUtils::IsComputeShaderSupported(). */
    static bool IsGPUAvailable();
};
