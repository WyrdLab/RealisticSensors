// ==========================================================================
// RealisticSensors Plugin - Async GPU Texture Readback
// ==========================================================================
//
// PURPOSE:
//   True asynchronous GPU texture readback using FRHIGPUTextureReadback.
//   Enables zero-stall GPU>CPU pixel transfer for camera sensors.
//
// CONTENTS:
//   - FSensorAsyncReadback: Async readback manager class
//
// WHY ASYNC READBACK?
//   Synchronous GPU readback (ReadPixels) causes GPU pipeline stalls:
//   - CPU waits for GPU to finish all pending work
//   - GPU waits for CPU to copy data
//   - Result: 10-50ms stalls per frame at 1080p
//
//   Async readback eliminates stalls:
//   - GPU DMA copies data to staging buffer in background
//   - CPU polls for completion without blocking
//   - Result: <1ms overhead regardless of resolution
//
// PIPELINE (one queue; FReadbackRendezvous pairs a sensor's queues per frame, ADR-0035):
//    Tick N     CaptureScene() renders frame N; EnqueueReadback(RT, TimingInfo) starts the
//               GPU DMA. TimingInfo (with CaptureTransform) travels with the request.
//    Tick N+1.. Snapshot() (every tick, via the rendezvous) sees the DMA done and DISPATCHES
//               the copy: a render command maps the staging buffer and hands the mapping to
//               a worker task, which copies it out; no data yet.
//    later      the copy has landed: Snapshot() reports the entry complete, the rendezvous
//               decides frame N, and the sensor takes it with PollResultForFrame(N) and
//               exports it with frame N's TimingInfo. The staging buffer is unmapped by a
//               later render command, and its readback goes back to the queue's pool.
//
// REQUEST STATES:
//   Enqueued --GPU DMA--> GpuReady --render command--> Mapped --worker task--> Copied --> handed out
//             (IsReady(), game thread)  (Lock)                   (copy)                (PollResultForFrame)
//   then, apart from the frame: --render command (Unlock)--> back in the pool (perf fix 3c)
//
// LATENCY:
//   Measured 3-4 ticks between EnqueueReadback() and the copy landing (S12, 2026-09-25).
//   The render-thread copy cannot be consumed by the call that dispatched it without
//   blocking the game thread on the render thread (which is what this class exists to
//   avoid). The TimingInfo travels with the pixel data, so exported metadata always has the
//   capture-time transform regardless of how many ticks the data took.
//
// STAGING READBACKS ARE REUSED (perf fix 3c):
//   An FRHIGPUTextureReadback creates its staging texture at its first EnqueueCopy and keeps it
//   for later copies of the same size (RHIGPUReadback.cpp, FRHIGPUTextureReadback::EnqueueCopy),
//   so a queue keeps the readbacks it is done with and gives them to the next requests: no
//   staging texture is created once the pool holds the queue's working depth (it was one
//   CreateCommittedResource per frame and queue: ~2 ms of render thread a frame on a six-render
//   rig, 2026-11-13). A readback is done with once its request has left the queue AND its
//   staging buffer is unmapped; one whose copy was never dispatched (dropped while the GPU may
//   still write it) is not reused.
//
// LANDED ARRAYS ARE REUSED (testbed perf 4 step 2):
//   The copy's destination, a whole picture, is taken from the plugin's recycler of whole-picture
//   arrays (Core/RecycledArrays.h), and given back by whoever lets it go last: the frame it moved
//   into (FSensorReadbackFrame's destructor, computed or not), or the request's payload when it
//   left the queue with its bytes (dropped, discarded, Reset, Shutdown). So a copy writes into
//   memory an earlier frame touched, where a new array's first writes cost far more than the copy.
//
// QUEUE MANAGEMENT:
//   - MaxPendingRequests = 8 (see the constant below)
//   - EnqueueReadback drops the oldest request when full; FReadbackRendezvous keeps a
//     sensor's queues below that (it drops a WHOLE frame from every queue instead), so the
//     internal drop is a backstop (DroppedReadbacks counts it)
//
// THREAD SAFETY:
//   - EnqueueReadback(): Call from game thread only
//   - Snapshot() / PollResultForFrame() / PollRawForFrame(): Call from game thread only
//   - ConvertToColor() / ConvertToLinear(): any thread (pure; a frame worker converts PollRawForFrame's bytes)
//   - Internal state protected by FCriticalSection
//   - Render thread access via ENQUEUE_RENDER_COMMAND
//
//   FRHIGPUTextureReadback::Lock() AND ::Unlock() MUST BOTH RUN ON THE RENDER
//   THREAD. Both reach FRHICommandListImmediate::Get(), which is
//   `check(IsInRenderingThread())` as of UE 5.8 (RHICommandList.h:5308).
//   This code called them from the game thread until 2026-08-10 and it worked:
//   through 5.7 the same functions used FRHICommandListExecutor::
//   GetImmediateCommandList(), which ships the identical check COMMENTED OUT
//   under `// @todo - fix remaining use of the immediate command list on other
//   threads`. The calls were never legal; the engine simply stopped tolerating
//   them, and a test level asserted on the first 5.8 run. Two corollaries:
//     - 5.8 removed LockTexture(FRHICommandListImmediate&, ...), so passing a
//       command list in is not an escape hatch. The code must BE on the thread.
//     - IsInRenderingThread() is true from any thread under single-threaded
//       rendering, so a -onethread run will NOT reproduce the assert. A green
//       headless run proves nothing here.
//   Everything else stays legal on the game thread: IsReady() -> FRHIGPUFence::
//   Poll() and RHICreateGPUFence() have no thread check. Only map/unmap moved.
//   READING the mapping is not tied to a thread, and need not finish inside the render command
//   that mapped it (perf fix 3c moved the copy to a worker task: it was ~15 ms of render thread
//   a frame on a six-render rig, 2026-11-13). D3D12: Lock is ID3D12Resource::Map on the
//   readback heap, after the fence (D3D12RenderTarget.cpp, FD3D12DynamicRHI::RHIMapStagingSurface),
//   and the pointer is plain CPU memory until Unmap; Vulkan: the texture's persistent mapping,
//   invalidated at Lock, and Unlock does nothing (VulkanRenderTarget.cpp). The rules kept: the
//   GPU writes the buffer only on an EnqueueCopy, and a readback is enqueued again only after its
//   Unlock has run (the pool's rule above), so nothing writes what a task is reading; and the
//   Unlock is a render command, issued from the game thread once the task has finished.
//   NOTE: IsReady() only once the render thread's EnqueueCopy has returned
//   (FReadbackPayload::bCopyEnqueued): EnqueueCopy clears the fence, and a poll
//   during the clear asserts on D3D12.
//
//   NEVER hold RequestLock across an ENQUEUE_RENDER_COMMAND or a
//   FlushRenderingCommands(). The render-side copy touches request-owned
//   memory; taking the lock on both sides of that boundary deadlocks.
//
// USAGE: a UCameraSensorBase subclass does not poll by itself. It lists its queues
//   (GatherReadbackSlots), enqueues in CapturePasses, and polls in GatherFrame the
//   frame its FReadbackRendezvous decided, with PollRawForFrame(Frame.Frame); the frame's
//   computing converts the bytes on the frame worker (ConvertToColor, ConvertToLinear).
//
// RELATED FILES:
//   - CameraSensorBase.h: Primary consumer of this class
//   - SensorTimingTypes.h: FSensorTimingInfo (travels with pixel data)
//   - RHIGPUReadback.h: Unreal's underlying GPU readback API
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorTimingTypes.h"
#include "RHIGPUReadback.h"

#include <atomic>

class UTextureRenderTarget2D;

/** What a readback queue's render target holds, and so how its pixels come back. */
enum class ESensorReadbackFormat : uint8
{
    /** RGBA8 (FColor): PollResultForFrame. */
    Ldr8,
    /** RGBA16f (FFloat16Color), widened to FLinearColor: PollResultForFrameHDR. */
    Hdr16f,
    /** RGBA32f: the floats as they are (FLinearColor's layout), PollResultForFrameHDR. The DVS render target
     *  (perf fix 2): byte for byte what ReadLinearColorPixels gave it (RCM_MinMax copies a 32f surface raw,
     *  RHISurfaceDataConversion.h ConvertRawR32G32B32A32DataToFLinearColor). */
    Hdr32f,
};

/**
 * One landed readback frame as its copy left it, NOT converted (FSensorAsyncReadback::PollRawForFrame): the staging
 * buffer's rows without their padding, in the queue's format. The copy task has already removed the row padding
 * (FSensorAsyncReadback::DePitchRows, on a worker task, before the frame lands), so the bytes are tightly packed and
 * no row pitch travels with them. Plain values: made on the game thread, read on any thread, either converted
 * (FSensorAsyncReadback::ConvertToColor / ConvertToLinear, what the converting polls run) or read where they landed
 * (an Hdr32f frame through FPixelProcessingUtils::ViewHdr32f; segmentation's Hdr16f passes pixel by pixel).
 *
 * Its bytes are a landed picture's array, taken from the plugin's recycler of whole-picture arrays by the copy that
 * filled it (testbed perf 4 step 2): the frame gives them back when it is destroyed, on whichever thread, computed or
 * not (a cancelled frame, a dropped one, a sensor destroyed with frames in flight), so a later readback's copy writes
 * into memory already touched. A copy of a frame holds its own copy of the bytes and gives that; a moved-from frame
 * holds none and gives nothing. Test: RealisticSensors.Core.RecycledArrays.Owners.*.
 */
struct FSensorReadbackFrame
{
    FSensorReadbackFrame() = default;
    /** A copy of Other: its own copy of the bytes, given back by its own destructor (never the same array twice).
     *  @param Other  The frame copied. */
    FSensorReadbackFrame(const FSensorReadbackFrame& Other) = default;
    /** @param Other  The frame copied, as the copy constructor copies it. @return This frame. */
    FSensorReadbackFrame& operator=(const FSensorReadbackFrame& Other) = default;
    /** Takes Other's bytes; Other is left with none, so it gives nothing.
     *  @param Other  The frame moved from. */
    FSensorReadbackFrame(FSensorReadbackFrame&& Other) = default;
    /** As the move constructor (the bytes this frame held before are freed, not given back).
     *  @param Other  The frame moved from. @return This frame. */
    FSensorReadbackFrame& operator=(FSensorReadbackFrame&& Other) = default;
    /** Gives Bytes back to the recycler (freed when it does not keep them). */
    REALISTICSENSORS_API ~FSensorReadbackFrame();

    /** Width * Height pixels, row-major, tightly packed, FSensorAsyncReadback::GetBytesPerPixel(Format) bytes each. */
    TArray<uint8> Bytes;
    /** What the bytes are: the format of the queue they came from. */
    ESensorReadbackFormat Format = ESensorReadbackFormat::Ldr8;
    /** The raster of the queue they came from. */
    int32 Width = 0;
    int32 Height = 0;

    /** @return true for Hdr16f and Hdr32f bytes (ConvertToLinear's), false for Ldr8 (ConvertToColor's). */
    bool IsHDR() const { return Format != ESensorReadbackFormat::Ldr8; }
};

/** Snapshot of one queued readback: its frame and whether its copy has landed (bFailed implies
 *  bComplete). What PlanSeek and FReadbackRendezvous decide on. */
struct FReadbackEntrySnapshot
{
    int64 Frame = -1;
    bool  bComplete = false;
    bool  bFailed = false;
};

/** What the per-frame rendezvous (Core/ReadbackRendezvous.h, RS ADR-0035) needs from a queue.
 *  FSensorAsyncReadback implements it; the tests implement it with a simulated queue. */
class REALISTICSENSORS_API IReadbackRendezvousQueue
{
public:
    virtual ~IReadbackRendezvousQueue() = default;

    /** Oldest-first entries, readiness refreshed (copies that became due are dispatched).
     *  @param Out  Emptied, then receives one snapshot per queued entry, oldest first. */
    virtual void Snapshot(TArray<FReadbackEntrySnapshot>& Out) = 0;

    /** Remove every entry whose frame is <= Frame, whatever its state; count the landed ones,
     *  the failed ones, and those still in flight.
     *  @param Frame        Entries with a frame <= Frame are removed.
     *  @param OutReady     Set to the number removed whose copy landed and succeeded.
     *  @param OutFailed    Set to the number removed whose copy landed and failed.
     *  @param OutInFlight  Set to the number removed whose copy had not landed. */
    virtual void DiscardThrough(int64 Frame, int32& OutReady, int32& OutFailed, int32& OutInFlight) = 0;
};

/**
 * FSensorAsyncReadback
 * 
 * True async GPU texture readback using FRHIGPUTextureReadback.
 * Provides zero-stall GPU>CPU pixel transfer with automatic queue management.
 * 
 * LIFECYCLE:
 *   1. Initialize(Width, Height, Format)
 *   2. Each frame: EnqueueReadback(); later PollResultForFrame(N) once N has landed
 *   3. Shutdown() to release resources
 *
 * LDR vs HDR (ESensorReadbackFormat):
 *   - Ldr8: RGBA8 format, use PollResultForFrame()
 *   - Hdr16f / Hdr32f: RGBA16f / RGBA32f format, use PollResultForFrameHDR()
 */
class REALISTICSENSORS_API FSensorAsyncReadback final : public IReadbackRendezvousQueue
{
public:
    FSensorAsyncReadback();
    ~FSensorAsyncReadback();

    // Non-copyable (contains GPU resources and locks)
    FSensorAsyncReadback(const FSensorAsyncReadback&) = delete;
    FSensorAsyncReadback& operator=(const FSensorAsyncReadback&) = delete;

    // ========================================================================
    // Lifecycle
    // ========================================================================

    /**
     * Initialize readback system.
     * 
     * Must be called before EnqueueReadback().
     * Can be re-initialized with different dimensions after Shutdown().
     * 
     * @param Width   Image width in pixels
     * @param Height  Image height in pixels
     * @param Format  What the render targets read through this queue hold (RGBA8, RGBA16f or RGBA32f)
     * @return true if initialization succeeded
     */
    bool Initialize(int32 Width, int32 Height, ESensorReadbackFormat Format);

    /**
     * Shutdown and release resources.
     *
     * Flushes pending readbacks before releasing.
     * Safe to call multiple times.
     */
    void Shutdown();

    /**
     * Re-initialize in place: drop the pending queue and re-create internal
     * state with the same dimensions / HDR flag this readback was originally
     * initialized with. Used by sensor lifecycle hooks
     * (``UCameraSensorBase::OnExportPathChanged`` / ``SetFrameCounter``)
     * to ensure captures enqueued under a prior session/path don't complete
     * with stale frame numbers under the new session.
     *
     * No-op if not currently initialized.
     */
    void Reset();

    /** Check if initialized and ready for readback operations.
     *  @return true from a successful Initialize until Shutdown (Reset keeps it true). */
    bool IsInitialized() const { return bIsInitialized; }

    /** Check if using HDR format.
     *  @return true when the last successful Initialize took Hdr16f or Hdr32f; false before the first. */
    bool IsHDR() const { return Format != ESensorReadbackFormat::Ldr8; }

    // ========================================================================
    // Readback Operations
    // ========================================================================

    /**
     * Enqueue a texture readback request.
     * 
     * Schedules async GPU DMA copy. Returns immediately without blocking.
     * The GPU copy happens in background; poll for results later.
     * 
     * @param RenderTarget  Source render target to read from
     * @param TimingInfo    Timing info associated with this capture (travels with data)
     * 
     * IMPORTANT: TimingInfo.CaptureTransform should be set BEFORE calling this,
     * as it will be returned with the pixel data when PollResultForFrame() matches.
     * 
     * QUEUE BEHAVIOR:
     * - If queue has capacity: request is added
     * - If queue is full (MaxPendingRequests): oldest request is dropped
     *
     * @return true if the request was queued. false = REFUSED, the frame never enters this queue:
     *         not initialized, no render target, or a render target without a resource or RHI
     *         texture (logged here; under NullRHI every enqueue). The caller tells its rendezvous
     *         (FReadbackRendezvous::NoteEnqueueRefused), so the frame is a named drop, not unaccounted.
     */
    bool EnqueueReadback(UTextureRenderTarget2D* RenderTarget, const FSensorTimingInfo& TimingInfo);

    /**
     * Flush all pending readbacks - BLOCKING until each is retrievable.
     *
     * FlushRenderingCommands() alone is NOT enough: it drains the render/RHI
     * thread, but the DMA copy that FRHIGPUTextureReadback::IsReady() guards
     * completes asynchronously on the GPU, so IsReady() can be false the instant
     * after a flush. This spins on the readback fence (render thread pumped each
     * round) until every pending request's copy is complete, bounded by a
     * timeout. Use during shutdown or when immediate data is required (the
     * synchronous-capture path relies on it).
     *
     * @param TimeoutSeconds  The bound, in seconds: once a round ends past it, the requests still
     *                        not complete are left so (a Warning). 0 or less gives one round; NaN
     *                        or +Inf never times out. Not initialized, or nothing pending: returns
     *                        at once.
     */
    void FlushPending(float TimeoutSeconds = RequiredFlushTimeoutSeconds);

    /** FlushPending's default bound: a required readback is the frame itself, so it is waited
     *  for as long as a wedged GPU plausibly needs. */
    static constexpr float RequiredFlushTimeoutSeconds = 5.0f;

    // ========================================================================
    // Statistics
    // ========================================================================

    /** The raster this queue was initialized for (0x0 before Initialize).
     *  @return Width and height in pixels of the last successful Initialize; kept after Shutdown. */
    FIntPoint GetImageSize() const { return FIntPoint(ImageWidth, ImageHeight); }

    /** Total readbacks enqueued since initialization.
     *  @return The number of EnqueueReadback calls that returned true since the last successful
     *          Initialize (Reset zeroes it too). */
    int32 GetTotalReadbacks() const { return TotalReadbacks; }

    /** 
     * Readbacks dropped due to queue overflow.
     * 
     * Non-zero indicates capture rate exceeds GPU readback throughput.
     * Consider reducing capture rate or resolution.
     *
     * @return The number of oldest requests EnqueueReadback dropped at MaxPendingRequests since the
     *         last successful Initialize (Reset zeroes it too).
     */
    int32 GetDroppedReadbacks() const { return DroppedReadbacks; }

    /** Staging readbacks this queue created (the pool's account, perf fix 3c): one per request
     *  until the pool holds the queue's working depth, then none.
     *  @return The number created since the last successful Initialize (Reset zeroes it too). */
    int32 GetReadbacksCreated() const { return ReadbacksCreated; }

    /**
     * Get typical pipeline latency in frames.
     * @return 3 (2 frames of GPU DMA + 1 for the copy: mapped by a render command, copied by a worker task)
     */
    int32 GetTypicalLatencyFrames() const { return 3; }

    // ========================================================================
    // Pixel-buffer helper (public for testability; no RHI dependency)
    // ========================================================================

    /**
     * Copy Height rows out of a pitched GPU staging buffer into a tightly
     * packed destination.
     *
     * GPU staging textures pad each row for alignment, so the source stride is
     * >= the destination stride. This is the only part of the copy path that
     * can be wrong in a way no assert catches (a wrong stride yields a sheared
     * but plausible image), so it is a free function with no RHI in its
     * signature and it is unit-tested directly — see SensorAsyncReadbackTests.
     *
     * @param Src             Mapped staging buffer
     * @param SrcPitchBytes   Source row stride in BYTES (>= DstStrideBytes)
     * @param DstStrideBytes  Destination row stride in BYTES (= Width * BPP)
     * @param Height          Number of rows to copy
     * @param Dst             Destination, must hold Height * DstStrideBytes
     * @return false if any argument is degenerate; nothing is written then
     */
    static bool DePitchRows(const uint8* Src, int32 SrcPitchBytes,
                            int32 DstStrideBytes, int32 Height, uint8* Dst);

    // ========================================================================
    // Frame-targeted polling (ADR-0025)
    // ========================================================================

    /** Verdict of a frame-targeted poll (ADR-0025). */
    enum class EFramePollVerdict : uint8
    {
        Matched,   ///< Target frame returned.
        Pending,   ///< Target present but its copy not landed yet, or absent with nothing newer
                   ///< — it may still arrive.
        Missed     ///< Target can never arrive: it is ABSENT and an entry newer than it exists
                   ///< (frames enqueue in nondecreasing order), or its own copy failed.
    };

    using FFrameEntrySnapshot = FReadbackEntrySnapshot;

    /** Output of PlanSeek: which indices to drop, where the match is, and the verdict. */
    struct FSeekPlan
    {
        TArray<int32, TInlineAllocator<8>> DropIndices;  ///< complete entries: stale (<target) or failed
        int32 MatchIndex = INDEX_NONE;
        EFramePollVerdict Verdict = EFramePollVerdict::Pending;
        int32 StaleDropped = 0;   ///< complete+ok entries older than target
        int32 FailedDropped = 0;  ///< complete+failed entries the walk reached (frame <= target)
    };

    /** Pure decision core for frame-targeted polling (ADR-0025). Public static so the tests
     *  can exercise it without RHI — the DePitchRows pattern. Rules:
     *   - incomplete entries are never dropped (their render-thread copy may be in flight);
     *   - complete+failed entries the walk reaches are dropped (frame <= Target, Target's own
     *     included); one after the point where the walk stops stays, for a later seek;
     *   - complete+ok entries older than Target are dropped as stale;
     *   - the first entry equal to Target (complete+ok) is the match;
     *   - Target present but not complete → Pending: its copy is merely late
     *     (this used to fall through to the next rule and read a one-tick-late companion as
     *     Missed, which is how thermal frame 0 lost its material-id mask);
     *   - an entry with Frame > Target while Target is ABSENT proves Target unreachable →
     *     Missed, and that entry is NOT dropped;
     *   - otherwise Pending.
     *  @param Entries      The queue's entries, oldest first.
     *  @param TargetFrame  The frame sought.
     *  @return The plan: DropIndices ascending, MatchIndex (INDEX_NONE unless Matched), the verdict,
     *          and the stale and failed counts. The walk stops at the match, at the first entry
     *          newer than TargetFrame, or at TargetFrame's own entry when it is incomplete or failed:
     *          entries after that point are not dropped, failed ones included. */
    static FSeekPlan PlanSeek(const TArray<FFrameEntrySnapshot>& Entries, int64 TargetFrame);

    /** Frame-targeted destructive poll: seeks to TargetFrame, dropping stale/failed
     *  completed entries on the way (counted into OutStaleDropped if given). On Matched
     *  the payload+timing are returned and removed. On Pending/Missed NOTHING newer is
     *  consumed. LDR variant.
     *  @param TargetFrame      The frame sought (FSensorTimingInfo::FrameNumber of its enqueue).
     *  @param OutPixels        On Matched, the frame's ImageWidth * ImageHeight pixels; emptied when
     *                          the matched payload's size is not that raster's (always so on an HDR
     *                          queue); otherwise left as it was.
     *  @param OutTimingInfo    On a match, the timing the frame was enqueued with (written also when
     *                          the payload's size then fails); otherwise left as it was.
     *  @param OutStaleDropped  When not null, set to the number of landed entries older than
     *                          TargetFrame dropped as stale (failed copies are not counted here).
     *  @return Matched when OutPixels holds the frame; Pending; or Missed — also for a matched
     *          payload of the wrong size, which is consumed with a Warning. */
    EFramePollVerdict PollResultForFrame(int64 TargetFrame, TArray<FColor>& OutPixels,
        FSensorTimingInfo& OutTimingInfo, int32* OutStaleDropped = nullptr);

    /** HDR variant of PollResultForFrame.
     *  @param TargetFrame      The frame sought (FSensorTimingInfo::FrameNumber of its enqueue).
     *  @param OutPixels        On Matched, the frame's ImageWidth * ImageHeight pixels, widened from
     *                          RGBA16f (copied from RGBA32f); emptied when the matched payload's size is not that raster's
     *                          (always so on an LDR queue); otherwise left as it was.
     *  @param OutTimingInfo    As PollResultForFrame's.
     *  @param OutStaleDropped  As PollResultForFrame's.
     *  @return As PollResultForFrame's. */
    EFramePollVerdict PollResultForFrameHDR(int64 TargetFrame, TArray<FLinearColor>& OutPixels,
        FSensorTimingInfo& OutTimingInfo, int32* OutStaleDropped = nullptr);

    /** The poll of a sensor whose frames are computed on a frame worker (perf 3d): PollResultForFrame's seek and
     *  dequeue on the game thread, and the landed bytes handed over AS THEY ARE, moved out of the copy's buffer (no
     *  pixel is copied or converted here). The worker converts them (ConvertToColor / ConvertToLinear): the
     *  converting polls are this poll followed by that conversion, so the pixels are the same bytes.
     *  Test: RealisticSensors.AsyncReadback.RawPoll.*.
     *  @param TargetFrame      The frame sought (FSensorTimingInfo::FrameNumber of its enqueue).
     *  @param OutFrame         On Matched, the frame's bytes with the queue's format and raster; otherwise left as it
     *                          was.
     *  @param OutTimingInfo    On a match, the timing the frame was enqueued with (written also when the payload's
     *                          size then fails); otherwise left as it was.
     *  @param OutStaleDropped  As PollResultForFrame's.
     *  @return Matched when OutFrame holds the frame; Pending; or Missed, also for a matched payload whose byte
     *          count is not the queue's raster in its format (consumed with a Warning; OutFrame left as it was). */
    EFramePollVerdict PollRawForFrame(int64 TargetFrame, FSensorReadbackFrame& OutFrame,
        FSensorTimingInfo& OutTimingInfo, int32* OutStaleDropped = nullptr);

    /** An Ldr8 frame's pixels as FColor (the bytes copied as they are). Pure and thread-safe: a worker calls it.
     *  @param Frame      The frame (PollRawForFrame's).
     *  @param OutPixels  Receives Width * Height pixels; emptied when Frame is not Ldr8 or not that many bytes.
     *  @return false when Frame is not an Ldr8 frame of Width * Height pixels. */
    static bool ConvertToColor(const FSensorReadbackFrame& Frame, TArray<FColor>& OutPixels);

    /** An HDR frame's pixels as FLinearColor: Hdr16f widened half to float (in parallel chunks, each pixel its own,
     *  so the serial loop's result byte for byte), Hdr32f copied as it is. Pure and thread-safe: a worker calls it
     *  (the loop is RS::ForEachPixelParallel: inside a frame's compute on a frame worker its chunks run on RS's loop
     *  pool and the calling thread, anywhere else on the engine's task workers and the calling thread).
     *  @param Frame      The frame (PollRawForFrame's).
     *  @param OutPixels  Receives Width * Height pixels; emptied when Frame is not HDR or not that many bytes.
     *  @return false when Frame is not an HDR frame of Width * Height pixels. */
    static bool ConvertToLinear(const FSensorReadbackFrame& Frame, TArray<FLinearColor>& OutPixels);

    /** The bytes one pixel of Format takes.
     *  @param InFormat  The format.
     *  @return 4 (FColor) for Ldr8, 8 (FFloat16Color) for Hdr16f, 16 (FLinearColor) for Hdr32f. */
    static int32 GetBytesPerPixel(ESensorReadbackFormat InFormat);

    /** Test seam: append a request whose copy has landed with Bytes (tightly packed, as the copy task leaves a
     *  payload), stamped TimingInfo, as a real readback lands one. Under -nullrhi no enqueue reaches the GPU, so a
     *  poll test lands its frames here. It has no GPU readback: nothing is unmapped or pooled for it. Never called by
     *  RS itself.
     *  @param TimingInfo  The frame's timing (its FrameNumber is the frame a poll seeks).
     *  @param Bytes       The landed bytes, moved in. */
    void AddLandedFrameForTest(const FSensorTimingInfo& TimingInfo, TArray<uint8>&& Bytes);

    // ========================================================================
    // Frame rendezvous support (FReadbackRendezvous)
    // ========================================================================

    /**
     * Maximum in-flight requests. EnqueueReadback drops the OLDEST past it, which loses a
     * captured frame — FReadbackRendezvous keeps a sensor's queues below it (it exports ready
     * frames first, and drops a whole frame from every queue when nothing is ready), so the
     * internal drop is a backstop that should never fire.
     *
     * NOTE: 8 since 2026-09-25. A frame now waits in the queue for its
     * companion (up to FReadbackRendezvous::CompanionTimeoutTicks after its required parts
     * land), so steady depth is latency (3-4) + that wait (2) = 5-6: at 6 a companion that never
     * arrives left no room for even a one-tick GPU hitch before whole frames were dropped. 8
     * gives 2-3 ticks of hitch headroom on top, at 2 more payloads (one image each) per queue.
     * History: 4 -> 6 on 2026-08-10 with the render-thread copy (one more pipeline stage).
     */
    static constexpr int32 MaxPendingRequests = 8;

    // IReadbackRendezvousQueue
    virtual void Snapshot(TArray<FReadbackEntrySnapshot>& Out) override;
    virtual void DiscardThrough(int64 Frame, int32& OutReady, int32& OutFailed, int32& OutInFlight) override;

    /**
     * Marks this queue as a companion channel: a pass paired to another queue's frames, whose
     * loss costs a channel, not the frame. FlushPending callers give it the short
     * CompanionFlushTimeoutSeconds bound (UCameraSensorBase::FlushManagedReadbacks), and the
     * test instruments read it (rs.Debug.Readback.StallCompanion delays companion queues,
     * HoldPrimary holds the others).
     *
     * @param bInCompanion  true marks the queue a companion; false (the default role) a required one.
     */
    void SetCompanionRole(bool bInCompanion) { bCompanionRole = bInCompanion; }
    /** Whether SetCompanionRole marked this queue a companion.
     *  @return The last SetCompanionRole value; false when it was never called. */
    bool IsCompanion() const { return bCompanionRole; }

    /**
     * NOTE: FlushPending's bound for a COMPANION queue. A synchronous (Manual) capture and the
     * session-end drain flush every queue; a companion copy that never completes would spin the
     * full RequiredFlushTimeoutSeconds (5 s) on EVERY Manual capture. Measured on S12 (Manual,
     * 33 captures, 2026-09-25; `FlushPending ... took` at Verbose):
     * companion flushes p50 0.65 ms, max 2.7 ms (required: p50 3.0 ms, max 7.6 ms). 0.25 s is ~90x
     * the worst companion flush — room for a heavier scene or a slower GPU — and short enough that
     * a stuck companion costs its channel (counted), not a stalled capture.
     */
    static constexpr float CompanionFlushTimeoutSeconds = 0.25f;

private:
    // ========================================================================
    // Internal Types
    // ========================================================================

    /**
     * Destination for one render-thread copy.
     *
     * Held by TSharedPtr and captured BY VALUE into the render command, so it
     * outlives its queue slot. A request can be dropped by queue overflow, by
     * Reset() (export-path change / SetFrameCounter) or by Shutdown() while its
     * copy command is still in flight; the render thread must never write into
     * memory owned by the request array. This is the lifetime rule the whole
     * design rests on — do not "simplify" the payload into the request.
     */
    struct FReadbackPayload
    {
        /** Gives Bytes back to the plugin's recycler when they are still here: a request that left the queue with its
         *  bytes (dropped, discarded, or let go at Reset or Shutdown) gives them when its last holder (the queue, a
         *  render command, the copy task, the retiring list) lets go. A polled request's bytes were moved out. */
        ~FReadbackPayload();

        /** Tightly packed pixels: ImageWidth * ImageHeight * BytesPerPixel. Taken from the recycler by IssueCopy. */
        TArray<uint8> Bytes;

        /** Set once the copy has finished, either way: by the worker task after a copy (perf fix 3c), or by the
         *  render thread when Lock gave nothing or the staging surface was too short (no task then). */
        std::atomic<bool> bCopyComplete{false};

        /** NOTE: set by the render thread once EnqueueCopy has RETURNED. Until then the request's readback must not be
         *  polled: EnqueueCopy clears its fence first (FRHIGPUTextureReadback::EnqueueCopy → Fence->Clear()), and
         *  D3D12's Clear empties the fence's per-GPU sync-point list before refilling it, so a game-thread
         *  IsReady() in that window indexes an empty array and asserts (a staircase crash, S03, 2026-11-06:
         *  FD3D12GPUFence::Poll ← IsReady ← RefreshReadyStates_AssumesLocked; D3D12DirectCommandListManager.cpp
         *  Clear and Poll). A render command that returns before EnqueueCopy (an invalid texture) never sets it,
         *  and the request stays pending as it did before (an unwritten fence polls false). */
        std::atomic<bool> bCopyEnqueued{false};

        /** Set before bCopyComplete when the copy could not be performed. */
        std::atomic<bool> bCopyFailed{false};

        /** Set by the render thread when Lock mapped the staging buffer for the copy task: an Unlock
         *  is then owed (FRetiringReadback). Set before the task is launched, so before bCopyComplete. */
        std::atomic<bool> bMapped{false};

        /** Set by the render thread once the Unlock it owed has run. */
        std::atomic<bool> bUnlocked{false};
    };

    using FPayloadRef = TSharedPtr<FReadbackPayload, ESPMode::ThreadSafe>;

    /** Single readback request in the pipeline. */
    struct FReadbackRequest
    {
        /** Timing info from capture time (travels with pixel data). */
        FSensorTimingInfo TimingInfo;

        /** Unreal's GPU readback object (handles async DMA). */
        TSharedPtr<FRHIGPUTextureReadback> Readback;

        /** Destination for the render-thread copy. */
        FPayloadRef Payload;

        /** True when the GPU DMA has completed (staging texture is readable). */
        bool bIsReady = false;

        /** True once the render-thread copy command has been dispatched. */
        bool bCopyIssued = false;

        /** GFrameCounter when the GPU DMA was first seen done (test instruments only). */
        uint64 DmaDoneFrame = 0;
        bool bDmaSeen = false;
    };

    /** Whether a test instrument (rs.Debug.Readback.*) is holding this request's copy back.
     *  Always false unless one of those console variables is set. */
    bool IsHeldByTestInstrument(const FReadbackRequest& Req) const;

    /** One copy to dispatch after RequestLock has been released. */
    struct FPendingCopy
    {
        TSharedPtr<FRHIGPUTextureReadback> Readback;
        FPayloadRef Payload;
    };

    /** A request that left the queue after its copy was dispatched: its readback goes back to the
     *  pool once its copy has finished and its staging buffer is unmapped (perf fix 3c). */
    struct FRetiringReadback
    {
        TSharedPtr<FRHIGPUTextureReadback> Readback;
        FPayloadRef Payload;
        bool bUnlockIssued = false;
        /** False once Initialize has run since: the readback's staging texture may be another size or
         *  format than the queue's now (FRHIGPUTextureReadback::EnqueueCopy reuses it as it is), so it
         *  is unmapped and let go, never pooled. */
        bool bToPool = true;
    };

    /** The render work RefreshReadyStates_AssumesLocked found due: dispatched after RequestLock is released. */
    struct FDueRenderWork
    {
        TArray<FPendingCopy> Copies;
        TArray<FPendingCopy> Unlocks;
    };

    // ========================================================================
    // State
    // ========================================================================

    int32 ImageWidth = 0;
    int32 ImageHeight = 0;
    ESensorReadbackFormat Format = ESensorReadbackFormat::Ldr8;
    bool bIsInitialized = false;

    /**
     * Source bytes per pixel on the GPU: FColor (4) for Ldr8, FFloat16Color (8)
     * for Hdr16f, FLinearColor (16) for Hdr32f. Fixed at Initialize() so the render-thread copy is
     * format-agnostic — it moves bytes and nothing else. The HDR widening to
     * FLinearColor stays off the render thread deliberately (ConvertToLinear, in
     * parallel chunks: on the game thread for a converting poll, on a frame worker
     * after PollRawForFrame); a 2M-element float conversion on the render thread
     * would trade an assert for a stall.
     */
    int32 BytesPerPixel = 0;

    /** Queue of pending readback requests (oldest first). */
    TArray<FReadbackRequest> PendingRequests;

    /** Requests out of the queue whose readback is not yet back in the pool (FRetiringReadback). */
    TArray<FRetiringReadback> Retiring;

    /** Readbacks done with, given to the next requests (the pool; at most MaxPooledReadbacks). */
    TArray<TSharedPtr<FRHIGPUTextureReadback>> FreeReadbacks;

    /** The pool's bound: the queue's depth plus the few still being unmapped. */
    static constexpr int32 MaxPooledReadbacks = MaxPendingRequests + 4;

    /** Readbacks this queue created since Initialize (the pool's account, logged at Shutdown). */
    int32 ReadbacksCreated = 0;

    /** See SetCompanionRole (test instruments only). */
    bool bCompanionRole = false;

    /** Statistics. */
    int32 TotalReadbacks = 0;
    int32 DroppedReadbacks = 0;

    /** Lock for thread-safe access to PendingRequests. */
    mutable FCriticalSection RequestLock;

    // ========================================================================
    // Internal Methods
    // ========================================================================

    /**
     * Update ready states of all pending requests, and collect the copies that
     * should now be dispatched.
     *
     * Calls IsReady() on each FRHIGPUTextureReadback whose copy the render
     * thread has enqueued (FReadbackPayload::bCopyEnqueued; non-blocking, legal
     * on the game thread); one not yet enqueued counts as still pending. CALLER
     * MUST HOLD RequestLock, and must dispatch the collected copies only after
     * releasing it.
     *
     * Also advances the retiring readbacks: an Unlock is due for each whose copy has finished,
     * and one whose Unlock has run goes back to the pool.
     *
     * @param OutDue  Appended: the copies of requests that became GPU-ready, and the Unlocks due
     */
    void RefreshReadyStates_AssumesLocked(FDueRenderWork& OutDue);

    /**
     * Dispatch one copy: a render command maps the staging buffer and launches a worker task that
     * copies it into the payload (row pitch aware) and publishes it; the Unlock comes later
     * (IssueUnlock), from the game thread.
     *
     * MUST be called with RequestLock released. Takes the destination (from the recycler of whole-picture arrays)
     * on the game thread so neither thread allocates.
     */
    void IssueCopy(const FPendingCopy& Copy);

    /** Dispatch the render command that unmaps a retiring readback's staging buffer and marks it
     *  unlocked. MUST be called with RequestLock released. */
    static void IssueUnlock(const FPendingCopy& Unlock);

    /** Dispatch everything in Due (copies, then Unlocks). MUST be called with RequestLock released. */
    void IssueDue(const FDueRenderWork& Due);

    /** A readback for a new request: the pool's newest, else a new one. AssumesLocked. */
    TSharedPtr<FRHIGPUTextureReadback> AcquireReadback_AssumesLocked();

    /** A request leaves the queue: its readback retires when its copy was dispatched (it may be
     *  mapped, or about to be), else it is let go -- the GPU may still write it, so it is not reused.
     *  AssumesLocked. */
    void RetireRequest_AssumesLocked(FReadbackRequest& Req);

    /** Wait (bounded) until every retiring readback has been unmapped, then empty the queue, the
     *  retiring list and the pool. Shutdown's last step: no task may read a mapping after it. */
    void DrainRetiring();

    /**
     * Shared core of the ForFrame polls: snapshot under lock, PlanSeek, apply drops,
     * extract the match. Refreshes ready states (dispatching copies outside the lock).
     */
    EFramePollVerdict DequeueCopiedPayloadForFrame(int64 TargetFrame, FPayloadRef& OutPayload,
        FSensorTimingInfo& OutTimingInfo, int32* OutStaleDropped);

    /** Snapshot the queue's (frame, complete, failed) triples. AssumesLocked. */
    void SnapshotEntries_AssumesLocked(TArray<FFrameEntrySnapshot>& Out) const;

    /** The seek and dequeue every poll shares (DequeueCopiedPayloadForFrame), the match's bytes MOVED into OutFrame
     *  (the payload is the request's own and is read by nothing after it leaves the queue) with the queue's format
     *  and raster. No size check: each poll checks what it needs. */
    EFramePollVerdict DequeueRawForFrame(int64 TargetFrame, FSensorReadbackFrame& OutFrame,
        FSensorTimingInfo& OutTimingInfo, int32* OutStaleDropped);
};
