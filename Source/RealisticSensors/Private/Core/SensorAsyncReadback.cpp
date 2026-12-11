// ==========================================================================
// RealisticSensors Plugin - Async GPU Texture Readback Implementation
// ==========================================================================
//
// See SensorAsyncReadback.h for class documentation.
//
// IMPLEMENTATION NOTES:
//
// GPU READBACK FLOW:
//   1. EnqueueReadback() captures render target reference on game thread
//   2. ENQUEUE_RENDER_COMMAND dispatches to render thread
//   3. Render thread calls FRHIGPUTextureReadback::EnqueueCopy()
//   4. GPU DMA controller copies texture to staging buffer (async)
//   5. Snapshot() (or a poll) checks IsReady() - true when DMA complete - and
//      DISPATCHES a second render command for that request
//   6. On the render thread: Lock() maps the staging buffer and a worker task is
//      launched; on the worker the rows are de-pitched into the request's payload
//      and the payload is published (bCopyComplete)
//   7. A later PollResultForFrame() sees the payload's completion flag and widens
//      the bytes into FColor / FLinearColor on the game thread; PollRawForFrame() hands
//      the bytes over unconverted instead, for a frame worker to convert (perf 3d)
//   8. Once the request has left the queue and its copy has finished, the game thread
//      enqueues the Unlock; once that has run, the readback (and its staging
//      texture) goes back to the queue's pool for the next request
//
// ROW PITCH HANDLING:
//   GPU textures may have row padding for alignment.
//   Lock() returns actual row pitch in pixels.
//   DePitchRows() copies row-by-row to strip it; a pitch equal to the width
//   collapses to a single memcpy inside that helper.
//
// HDR FORMAT:
//   HDR render targets use RGBA16f (FFloat16Color), or RGBA32f (the DVS: Hdr32f, copied as it is).
//   We convert to FLinearColor (32-bit float) for easier CPU processing.
//   This doubles memory but provides full precision for tone mapping.
//   The conversion runs after the copy task: on the GAME thread in a converting poll, on a
//   frame worker for a sensor that polls raw (ConvertToLinear, either way).
//
// THREAD SAFETY:
//   - PendingRequests is protected by RequestLock (FCriticalSection)
//   - FRHIGPUTextureReadback's IsReady() may be polled from the game thread, but ONLY once the render thread's
//     EnqueueCopy has returned (FReadbackPayload::bCopyEnqueued): on D3D12 a poll during it can assert
//   - Lock()/Unlock() MUST run on the RENDER thread (each in a render command). See the fence in
//     SensorAsyncReadback.h for why this silently worked through UE 5.7 and asserts on 5.8, and
//     why the mapping may be read on a worker between the two.
//   - RequestLock is never held across ENQUEUE_RENDER_COMMAND or a flush
//
// DEBUG LOGGING:
//   RefreshReadyStates_AssumesLocked() logs queue status every ~60 frames.
//   Verbose logging available for detailed debugging.
//
// ==========================================================================
#include "Core/SensorAsyncReadback.h"
#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"
#include "RenderingThread.h"
#include "RenderCommandFence.h"
#include "RHI.h"
#include "DynamicRHI.h"   // RHIGetInterfaceType
#include "Core/LogCategories.h"
#include "HAL/IConsoleManager.h"
#include "CoreGlobals.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_Readback_* Insights scopes
#include "Core/PixelParallel.h"   // RS::ForEachPixelParallel — the HDR widen
#include "Core/RecycledArrays.h"   // RS::RecycledArrays — the landed pictures' arrays (testbed perf 4 step 2)
#include "Tasks/Task.h"           // UE::Tasks::Launch — the staging copy (perf fix 3c)

// ============================================================================
// Test instruments
// ============================================================================
//
// NOTE: TEST INSTRUMENTS, not features. They exist so the live smoke can prove the frame
// rendezvous survives the two faults it is designed for — a companion pass that never (or
// late) completes, and a primary backlog — which a healthy GPU never produces on demand. Both
// default to 0 (off); nothing in the plugin sets them. They only delay the moment a finished
// GPU DMA is treated as ready, so the data that is eventually exported is untouched.

static TAutoConsoleVariable<int32> CVarReadbackStallCompanion(
    TEXT("rs.Debug.Readback.StallCompanion"), 0,
    TEXT("TEST INSTRUMENT. Companion readbacks (the thermal material-id pass; segmentation's second draw is a ")
    TEXT("required part, held by HoldPrimary) complete this many engine frames late; < 0 = never. 0 = off."),
    ECVF_Cheat);

static TAutoConsoleVariable<int32> CVarReadbackStallBlocksFlush(
    TEXT("rs.Debug.Readback.StallCompanionBlocksFlush"), 0,
    TEXT("TEST INSTRUMENT. 1: FlushPending WAITS for companion readbacks StallCompanion holds, as it ")
    TEXT("would for a real copy that never completes (reproduces the Manual-capture flush stall; the ")
    TEXT("companion flush bound then applies). 0 = the held copies are not waited for."),
    ECVF_Cheat);

static TAutoConsoleVariable<int32> CVarReadbackHoldPrimary(
    TEXT("rs.Debug.Readback.HoldPrimary"), 0,
    TEXT("TEST INSTRUMENT. One-shot: every non-companion readback that finishes during the next ")
    TEXT("N engine frames is held until they pass, building a backlog. Resets itself to 0."),
    ECVF_Cheat);

namespace
{
    /** GFrameCounter until which non-companion readbacks are held (HoldPrimary). */
    uint64 GHoldPrimaryUntilFrame = 0;

    void ConsumeHoldPrimaryRequest()
    {
        const int32 Ticks = CVarReadbackHoldPrimary.GetValueOnGameThread();
        if (Ticks > 0)
        {
            GHoldPrimaryUntilFrame = GFrameCounter + static_cast<uint64>(Ticks);
            // At the console's own priority: a lower one (SetByCode) is ignored after a console
            // set, which re-armed the hold every tick (seen: a 3-tick hold held to session end).
            CVarReadbackHoldPrimary->Set(0, ECVF_SetByConsole);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SensorAsyncReadback: TEST INSTRUMENT rs.Debug.Readback.HoldPrimary holding primary ")
                TEXT("readbacks for %d tick(s)"), Ticks);
        }
    }
}

// ============================================================================
// Construction / Destruction
// ============================================================================

FSensorAsyncReadback::FSensorAsyncReadback()
{
}

FSensorAsyncReadback::~FSensorAsyncReadback()
{
    Shutdown();
}

FSensorAsyncReadback::FReadbackPayload::~FReadbackPayload()
{
    // Bytes still here: the request left the queue unpolled (a poll moved them out). Its copy task, if it ran, has
    // finished: it holds the payload, so this runs after it.
    RS::RecycledArrays::Give(MoveTemp(Bytes));
}

FSensorReadbackFrame::~FSensorReadbackFrame()
{
    RS::RecycledArrays::Give(MoveTemp(Bytes));
}

// ============================================================================
// Lifecycle
// ============================================================================

bool FSensorAsyncReadback::Initialize(int32 Width, int32 Height, ESensorReadbackFormat InFormat)
{
    if (Width <= 0 || Height <= 0)
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("SensorAsyncReadback: Invalid dimensions %dx%d"), Width, Height);
        return false;
    }

    ImageWidth = Width;
    ImageHeight = Height;
    Format = InFormat;
    BytesPerPixel = GetBytesPerPixel(Format);
    bIsInitialized = true;

    // Reset statistics
    TotalReadbacks = 0;
    DroppedReadbacks = 0;
    ReadbacksCreated = 0;

    // Clear any existing requests. Their readbacks, and those still retiring, are unmapped in due course
    // but never pooled: a pooled readback must have this queue's size and format.
    {
        FScopeLock Lock(&RequestLock);
        for (FReadbackRequest& Req : PendingRequests)
        {
            RetireRequest_AssumesLocked(Req);
        }
        PendingRequests.Empty();
        for (FRetiringReadback& R : Retiring)
        {
            R.bToPool = false;
        }
        FreeReadbacks.Empty();
    }

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorAsyncReadback: Initialized %dx%d, %s"),
        Width, Height, Format == ESensorReadbackFormat::Hdr32f ? TEXT("RGBA32f") : Format == ESensorReadbackFormat::Hdr16f ? TEXT("RGBA16f") : TEXT("RGBA8"));

    return true;
}

void FSensorAsyncReadback::Shutdown()
{
    if (!bIsInitialized)
    {
        return;
    }

    // Flush any pending readbacks to ensure clean shutdown
    FlushPending();

    // Unmap every staging buffer a copy task may still be reading, then let go of the queue, the
    // retiring readbacks and the pool.
    DrainRetiring();

    bIsInitialized = false;

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorAsyncReadback: Shutdown (total=%d, dropped=%d, staging readbacks created=%d)"),
        TotalReadbacks, DroppedReadbacks, ReadbacksCreated);
}

void FSensorAsyncReadback::Reset()
{
    if (!bIsInitialized)
    {
        return;
    }
    const int32 W = ImageWidth;
    const int32 H = ImageHeight;
    const ESensorReadbackFormat F = Format;
    Shutdown();
    Initialize(W, H, F);
}

// ============================================================================
// Readback Operations
// ============================================================================

bool FSensorAsyncReadback::EnqueueReadback(UTextureRenderTarget2D* RenderTarget, const FSensorTimingInfo& TimingInfo)
{
    if (!bIsInitialized || !RenderTarget)
    {
        return false;
    }

    // Get render target resource (game thread only)
    FTextureRenderTargetResource* RTResource = RenderTarget->GameThread_GetRenderTargetResource();
    if (!RTResource)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("SensorAsyncReadback: No render target resource"));
        return false;
    }

    // =========================================================================
    // Queue capacity check - drop oldest if full
    // =========================================================================
    {
        FScopeLock Lock(&RequestLock);
        
        if (PendingRequests.Num() >= MaxPendingRequests)
        {
            // Drop oldest request (index 0) to make room
            RetireRequest_AssumesLocked(PendingRequests[0]);
            PendingRequests.RemoveAt(0);
            DroppedReadbacks++;
            UE_LOG(LogRealisticSensors, Warning, 
                TEXT("SensorAsyncReadback: Queue full (%d), dropping oldest readback (total dropped: %d)"),
                MaxPendingRequests, DroppedReadbacks);
        }
    }

    // =========================================================================
    // Create readback request
    // =========================================================================
    FReadbackRequest Request;
    Request.TimingInfo = TimingInfo;
    Request.Payload = MakeShared<FReadbackPayload, ESPMode::ThreadSafe>();
    Request.bIsReady = false;

    // Capture data needed for render thread lambda
    FTextureRHIRef TextureRHI = RTResource->GetRenderTargetTexture();
    FPayloadRef PayloadPtr = Request.Payload;   // outlives the request (FReadbackPayload's lifetime rule)
    int64 FrameNum = TimingInfo.FrameNumber;
    int32 Width = ImageWidth;
    int32 Height = ImageHeight;

    if (!TextureRHI.IsValid())
    {
        // NOTE(pairing): this early return SKIPS THE ENQUEUE — the frame never enters this
        // queue. For a lone sensor that is one dropped frame. For a sensor pairing several
        // queues it is a permanent one-frame offset, which is what broke the cube (ADR-0025).
        //
        // The counter-intuitive part, measured across 19 Showcase runs on 2026-08-13: the
        // damage depends on HOW MANY peers miss, not how many warnings appear. All six cube
        // faces missing frame 0 (six warnings) is HARMLESS — the queues stay aligned. One or
        // four missing (fewer warnings) desynchronises the set. So do not read a bigger count
        // here as a worse problem, and do not "fix" these warnings expecting the pairing bug
        // to be what changes: since ADR-0025 the rendezvous RECOVERS from any mix of misses.
        // Preventing the miss (deferring the first capture until every RT has a valid RHI
        // texture) is a separate, still-open improvement.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorAsyncReadback: TextureRHI is invalid for frame %lld"), FrameNum);
        return false;
    }

    // A pooled readback only once the request will be queued: the refusal above takes none out of the pool.
    {
        FScopeLock Lock(&RequestLock);
        Request.Readback = AcquireReadback_AssumesLocked();
    }
    TSharedPtr<FRHIGPUTextureReadback> ReadbackPtr = Request.Readback;

    // Add to pending list BEFORE enqueuing render command
    // (ensures request exists when render thread completes)
    {
        FScopeLock Lock(&RequestLock);
        PendingRequests.Add(MoveTemp(Request));
    }

    // =========================================================================
    // Enqueue GPU copy on render thread
    // This is non-blocking - returns immediately
    // =========================================================================
    ENQUEUE_RENDER_COMMAND(SensorAsyncReadbackEnqueue)(
        [TextureRHI, ReadbackPtr, PayloadPtr, FrameNum, Width, Height](FRHICommandListImmediate& RHICmdList)
        {
            // Validate pointers on render thread
            if (!TextureRHI.IsValid())
            {
                UE_LOG(LogRealisticSensors, Warning, 
                    TEXT("SensorAsyncReadback: TextureRHI became invalid on render thread, frame %lld"), FrameNum);
                return;
            }
            
            if (!ReadbackPtr.IsValid())
            {
                UE_LOG(LogRealisticSensors, Warning, 
                    TEXT("SensorAsyncReadback: ReadbackPtr invalid on render thread, frame %lld"), FrameNum);
                return;
            }

            FRHITexture* SourceTexture = TextureRHI.GetReference();
            
            UE_LOG(LogRealisticSensors, Verbose, 
                TEXT("SensorAsyncReadback: Calling EnqueueCopy for frame %lld, texture=%p, size=%dx%d"), 
                FrameNum, SourceTexture, Width, Height);
            
            // EnqueueCopy schedules async DMA from GPU texture to staging buffer
            ReadbackPtr->EnqueueCopy(RHICmdList, SourceTexture, FResolveRect(0, 0, Width, Height));
            PayloadPtr->bCopyEnqueued.store(true, std::memory_order_release);   // only now may IsReady() be asked
            
            UE_LOG(LogRealisticSensors, Verbose, 
                TEXT("SensorAsyncReadback: EnqueueCopy completed for frame %lld"), FrameNum);
        });

    TotalReadbacks++;
    return true;
}

void FSensorAsyncReadback::FlushPending(float TimeoutSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Readback_FlushPending);
    if (!bIsInitialized)
    {
        return;
    }

    // NOTE: FlushRenderingCommands() is called with RequestLock RELEASED. It
    // was previously called inside the FScopeLock scope, which was safe only
    // because no render command touched this object's state. One does now.
    {
        FScopeLock Lock(&RequestLock);
        if (PendingRequests.Num() == 0)
        {
            return;
        }
    }

    // Submit the scene + EnqueueCopy commands to the GPU. This drains the
    // render/RHI thread, NOT the GPU: the DMA behind IsReady() finishes
    // asynchronously, so a single RefreshReadyStates pass here would skip any
    // request whose fence had not yet signalled and return with its payload
    // never copied. Measured as synchronous capture frame 0 arriving with
    // captured=true but on_disk=false for every sensor — the old
    // "Round 1 drains the GPU DMA" comment was a claim the fence disproves.
    FlushRenderingCommands();

    // Spin on the readback fence until every pending request is copy-complete.
    // Each round: dispatch copies for whatever became GPU-ready, execute them,
    // then re-check. RefreshReadyStates re-polls IsReady() for the not-yet-ready
    // ones, so this converges as the GPU advances; bounded by a timeout so a
    // wedged readback cannot hang the game thread.
    const double Start = FPlatformTime::Seconds();
    const double Deadline = Start + TimeoutSeconds;
    for (;;)
    {
        FDueRenderWork Due;
        {
            FScopeLock Lock(&RequestLock);
            RefreshReadyStates_AssumesLocked(Due);
        }

        IssueDue(Due);

        // NOTE: the flush runs the Lock commands; the copies then land on worker tasks, which the
        // completion check below waits for round by round (the sleep at the bottom).
        if (Due.Copies.Num() > 0 || Due.Unlocks.Num() > 0)
        {
            FlushRenderingCommands();
        }

        int32 NotComplete = 0;
        {
            FScopeLock Lock(&RequestLock);
            for (const FReadbackRequest& Req : PendingRequests)
            {
                const bool bDone = Req.Payload.IsValid() && Req.Payload->bCopyComplete.load();
                // A request a test instrument holds back is not waited for (it is the fault
                // being simulated) — unless rs.Debug.Readback.StallCompanionBlocksFlush asks
                // for the real case: a companion copy that never completes, waited on.
                if (!bDone && (!IsHeldByTestInstrument(Req) ||
                                (bCompanionRole && CVarReadbackStallBlocksFlush.GetValueOnAnyThread() != 0)))
                {
                    ++NotComplete;
                }
            }
        }

        if (NotComplete == 0)
        {
            UE_LOG(LogRealisticSensors, Verbose,
                TEXT("SensorAsyncReadback: FlushPending (%s) took %.2f ms"),
                bCompanionRole ? TEXT("companion") : TEXT("required"),
                (FPlatformTime::Seconds() - Start) * 1000.0);
            return;
        }

        if (FPlatformTime::Seconds() > Deadline)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SensorAsyncReadback::FlushPending (%s) timed out after %.2fs with %d request(s) ")
                TEXT("not GPU-complete; they will be exported without / dropped"),
                bCompanionRole ? TEXT("companion") : TEXT("required"), TimeoutSeconds, NotComplete);
            return;
        }

        // NOTE: on Vulkan, flush every round, or the fence may never be seen to land. Vulkan marks
        // finished GPU work done from its interrupt thread when it has one; without it (the cvar
        // r.Vulkan.Submission.UseInterruptThread=0, or a machine where VulkanSubmission.cpp's
        // InitializeSubmissionPipe declines to start one: among its conditions, timeline semaphores and
        // more than 6 task workers) only when the RHI processes its interrupt queue, which it does at a frame's end and on
        // a submit. This spin keeps the frame from ending and submits nothing, so IsReady() never turned
        // true and every synchronous capture timed out (a consumer's Linux build; reproduced on Windows
        // with -vulkan and both submission cvars at 0: 2 timeouts, 2 frames dropped whole). With this
        // flush: 0 of 72 flushes timed out, mean 0.43 ms (2026-11-06). The timeout above still bounds
        // the wait. Rejected: SubmitAndBlockUntilGPUIdle (waits for the whole GPU) and
        // FRHIGPUMemoryReadback::Wait (worked, but has no timeout, so a fence that never lands would
        // hang the game thread). D3D12 never runs this, so its capture is exactly as before.
        if (RHIGetInterfaceType() == ERHIInterfaceType::Vulkan)
        {
            FlushRenderingCommands();
        }

        // Yield the game thread briefly so the GPU can advance the readback fence.
        FPlatformProcess::Sleep(0.0005f);
    }
}

// ============================================================================
// Internal Methods
// ============================================================================

bool FSensorAsyncReadback::IsHeldByTestInstrument(const FReadbackRequest& Req) const
{
    if (!Req.bDmaSeen)
    {
        return false;
    }
    if (bCompanionRole)
    {
        const int32 Late = CVarReadbackStallCompanion.GetValueOnAnyThread();
        return Late < 0 || (Late > 0 && GFrameCounter < Req.DmaDoneFrame + static_cast<uint64>(Late));
    }
    return GFrameCounter < GHoldPrimaryUntilFrame;
}

void FSensorAsyncReadback::RefreshReadyStates_AssumesLocked(FDueRenderWork& OutDue)
{
    TArray<FPendingCopy>& OutCopiesToIssue = OutDue.Copies;

    // The retiring readbacks: an Unlock is due once the copy task is done with the mapping; after
    // it has run, the readback is the pool's.
    for (int32 i = Retiring.Num() - 1; i >= 0; --i)
    {
        FRetiringReadback& R = Retiring[i];
        if (!R.Payload->bCopyComplete.load(std::memory_order_acquire))
        {
            continue;
        }
        if (!R.Payload->bMapped.load(std::memory_order_acquire))
        {
            // Lock gave nothing, or the copy was refused and unmapped at once: nothing owed, and a
            // readback that could not be read is not reused.
            Retiring.RemoveAtSwap(i);
            continue;
        }
        if (!R.bUnlockIssued)
        {
            R.bUnlockIssued = true;
            OutDue.Unlocks.Add(FPendingCopy{R.Readback, R.Payload});
            continue;
        }
        if (R.Payload->bUnlocked.load(std::memory_order_acquire))
        {
            if (R.bToPool && FreeReadbacks.Num() < MaxPooledReadbacks)
            {
                FreeReadbacks.Add(MoveTemp(R.Readback));
            }
            Retiring.RemoveAtSwap(i);
        }
    }

    int32 NewlyReady = 0;
    int32 StillPending = 0;

    if (IsInGameThread())
    {
        ConsumeHoldPrimaryRequest();
    }

    for (FReadbackRequest& Req : PendingRequests)
    {
        if (!Req.Readback.IsValid())
        {
            continue;
        }

        if (!Req.bIsReady)
        {
            // Not before the render thread has enqueued the copy: EnqueueCopy clears the fence first, and a poll
            // during that clear asserts on D3D12 (FReadbackPayload::bCopyEnqueued says why).
            if (!Req.Payload.IsValid() || !Req.Payload->bCopyEnqueued.load(std::memory_order_acquire))
            {
                StillPending++;
                continue;
            }
            // IsReady() polls the GPU fence. No RHI command list is involved,
            // so this stays legal on the game thread under 5.8.
            if (Req.Readback->IsReady())
            {
                if (!Req.bDmaSeen)
                {
                    Req.bDmaSeen = true;
                    Req.DmaDoneFrame = GFrameCounter;
                }
                if (IsHeldByTestInstrument(Req))
                {
                    StillPending++;
                    continue;
                }
                Req.bIsReady = true;
                NewlyReady++;
                UE_LOG(LogRealisticSensors, Verbose,
                    TEXT("SensorAsyncReadback: Frame %lld DMA complete"),
                    Req.TimingInfo.FrameNumber);
            }
            else
            {
                StillPending++;
                continue;
            }
        }

        // Dispatch the copy only once the DMA is done. MapStagingSurface waits
        // on the readback's fence, so issuing it earlier would park that wait
        // on the RHI thread instead of returning immediately.
        if (!Req.bCopyIssued && Req.Payload.IsValid())
        {
            Req.bCopyIssued = true;
            OutCopiesToIssue.Add(FPendingCopy{Req.Readback, Req.Payload});
        }
    }

    // Periodic debug logging (~every second at 60 fps)
    static int32 DebugCounter = 0;
    if (++DebugCounter % 60 == 0)
    {
        int32 RetrievableCount = 0;
        int32 CopyingCount = 0;
        int32 PendingCount = 0;
        for (const FReadbackRequest& Req : PendingRequests)
        {
            if (Req.Payload.IsValid() && Req.Payload->bCopyComplete.load()) RetrievableCount++;
            else if (Req.bCopyIssued) CopyingCount++;
            else PendingCount++;
        }
        UE_LOG(LogRealisticSensors, Verbose,
            TEXT("SensorAsyncReadback: Queue status - Retrievable=%d, Copying=%d, AwaitingDMA=%d, ")
            TEXT("NewlyReady=%d, Total=%d, HDR=%s, Dropped=%d"),
            RetrievableCount, CopyingCount, PendingCount, NewlyReady,
            PendingRequests.Num(), IsHDR() ? TEXT("true") : TEXT("false"), DroppedReadbacks);
    }
}

void FSensorAsyncReadback::IssueCopy(const FPendingCopy& Copy)
{
    if (!Copy.Readback.IsValid() || !Copy.Payload.IsValid())
    {
        return;
    }

    const int32 Width = ImageWidth;
    const int32 Height = ImageHeight;
    const int32 Bpp = BytesPerPixel;
    const int32 DstStrideBytes = Width * Bpp;

    // Taken on the game thread so neither the render thread (it only maps) nor the copy task allocates, from the
    // recycler of whole-picture arrays (testbed perf 4 step 2): an earlier frame's array, already touched.
    // NOTE: its contents are uninitialized (that frame's bytes), and that is sound: the copy task writes every byte
    // (DePitchRows: Height rows of DstStrideBytes, the whole array) before bCopyComplete publishes it, and a copy that
    // did not happen (Lock gave nothing, a staging surface too short, DePitchRows refused) sets bCopyFailed first, so
    // its bytes are never read (PlanSeek drops a failed copy; DiscardThrough counts it failed).
    RS::RecycledArrays::TakeInto(Copy.Payload->Bytes, DstStrideBytes * Height);

    // Both Readback and Payload are captured BY VALUE as shared pointers: the
    // queue slot they came from may be gone (overflow drop, Reset, Shutdown)
    // before this command runs.
    TSharedPtr<FRHIGPUTextureReadback> Readback = Copy.Readback;
    FPayloadRef Payload = Copy.Payload;

    ENQUEUE_RENDER_COMMAND(SensorAsyncReadbackLock)(
        [Readback, Payload, Width, Height, Bpp, DstStrideBytes](FRHICommandListImmediate&)
        {
            // Lock on the render thread (5.8 asserts elsewhere); the bytes are read on a worker
            // (the header's fence says why that is sound), and the Unlock comes back to this
            // thread later (IssueUnlock), once the worker is done.
            int32 RowPitchInPixels = 0;
            int32 BufferHeight = 0;
            const void* MappedData = Readback->Lock(RowPitchInPixels, &BufferHeight);

            if (!MappedData)
            {
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("SensorAsyncReadback: Lock() returned null (RowPitch=%d)"),
                    RowPitchInPixels);
                // Order matters: the failure flag must be visible before the
                // completion flag that publishes it.
                Payload->bCopyFailed.store(true);
                Payload->bCopyComplete.store(true, std::memory_order_release);
                return;
            }

            // A staging surface shorter than the image would make the row
            // loop read past the mapping. The old code discarded this
            // out-param entirely and copied Height rows regardless.
            if (BufferHeight > 0 && BufferHeight < Height)
            {
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("SensorAsyncReadback: Staging surface is %d rows, image is %d - ")
                    TEXT("refusing the copy"), BufferHeight, Height);
                Readback->Unlock();
                Payload->bCopyFailed.store(true);
                Payload->bCopyComplete.store(true, std::memory_order_release);
                return;
            }

            const int32 SrcPitchBytes = (RowPitchInPixels > 0 ? RowPitchInPixels : Width) * Bpp;
            Payload->bMapped.store(true, std::memory_order_release);

            // The task holds the readback too: its staging texture (and so the mapping) lives at least
            // as long as the task, whatever happens to the queue meanwhile.
            UE::Tasks::Launch(UE_SOURCE_LOCATION,
                [Readback, Payload, MappedData, SrcPitchBytes, DstStrideBytes, Height]()
                {
                    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Readback_CopyTask);
                    const bool bCopied = DePitchRows(static_cast<const uint8*>(MappedData), SrcPitchBytes,
                                                     DstStrideBytes, Height, Payload->Bytes.GetData());
                    // Order matters: the failure flag must be visible before the
                    // completion flag that publishes it.
                    Payload->bCopyFailed.store(!bCopied);
                    Payload->bCopyComplete.store(true, std::memory_order_release);
                },
                UE::Tasks::ETaskPriority::High);
        });
}

void FSensorAsyncReadback::IssueUnlock(const FPendingCopy& Unlock)
{
    TSharedPtr<FRHIGPUTextureReadback> Readback = Unlock.Readback;
    FPayloadRef Payload = Unlock.Payload;
    ENQUEUE_RENDER_COMMAND(SensorAsyncReadbackUnlock)(
        [Readback, Payload](FRHICommandListImmediate&)
        {
            Readback->Unlock();
            Payload->bUnlocked.store(true, std::memory_order_release);
        });
}

void FSensorAsyncReadback::IssueDue(const FDueRenderWork& Due)
{
    for (const FPendingCopy& Copy : Due.Copies)
    {
        IssueCopy(Copy);
    }
    for (const FPendingCopy& Unlock : Due.Unlocks)
    {
        IssueUnlock(Unlock);
    }
}

TSharedPtr<FRHIGPUTextureReadback> FSensorAsyncReadback::AcquireReadback_AssumesLocked()
{
    if (FreeReadbacks.Num() > 0)
    {
        return FreeReadbacks.Pop(EAllowShrinking::No);
    }
    ++ReadbacksCreated;
    return MakeShared<FRHIGPUTextureReadback>(TEXT("SensorTextureReadback"));
}

void FSensorAsyncReadback::RetireRequest_AssumesLocked(FReadbackRequest& Req)
{
    if (Req.bCopyIssued && Req.Readback.IsValid() && Req.Payload.IsValid())
    {
        Retiring.Add(FRetiringReadback{MoveTemp(Req.Readback), Req.Payload, false, true});
    }
}

void FSensorAsyncReadback::DrainRetiring()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Readback_DrainRetiring);
    {
        FScopeLock Lock(&RequestLock);
        for (FReadbackRequest& Req : PendingRequests)
        {
            RetireRequest_AssumesLocked(Req);
        }
        PendingRequests.Empty();
    }
    const double Deadline = FPlatformTime::Seconds() + RequiredFlushTimeoutSeconds;
    for (;;)
    {
        FDueRenderWork Due;
        int32 Left = 0;
        {
            FScopeLock Lock(&RequestLock);
            RefreshReadyStates_AssumesLocked(Due);
            Left = Retiring.Num();
        }
        IssueDue(Due);
        if (Left == 0)
        {
            break;
        }
        // The Unlocks just issued run here; the next round sees them done.
        FlushRenderingCommands();
        if (FPlatformTime::Seconds() > Deadline)
        {
            // A copy task that never finished keeps its own readback alive (the task holds it), so
            // letting go here frees nothing it reads.
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SensorAsyncReadback: %d staging readback(s) still mapped after %.1f s at shutdown; let go"),
                Left, RequiredFlushTimeoutSeconds);
            break;
        }
        FPlatformProcess::Sleep(0.0005f);
    }
    FScopeLock Lock(&RequestLock);
    Retiring.Empty();
    FreeReadbacks.Empty();
}

bool FSensorAsyncReadback::DePitchRows(const uint8* Src, int32 SrcPitchBytes,
                                       int32 DstStrideBytes, int32 Height, uint8* Dst)
{
    if (!Src || !Dst || Height <= 0 || DstStrideBytes <= 0 || SrcPitchBytes < DstStrideBytes)
    {
        return false;
    }

    if (SrcPitchBytes == DstStrideBytes)
    {
        // No padding - one memcpy for the whole image.
        FMemory::Memcpy(Dst, Src, static_cast<SIZE_T>(DstStrideBytes) * Height);
        return true;
    }

    for (int32 Y = 0; Y < Height; Y++)
    {
        FMemory::Memcpy(Dst + static_cast<SIZE_T>(Y) * DstStrideBytes,
                        Src + static_cast<SIZE_T>(Y) * SrcPitchBytes,
                        DstStrideBytes);
    }
    return true;
}

// ============================================================================
// Frame-targeted polling (ADR-0025)
// ============================================================================

FSensorAsyncReadback::FSeekPlan FSensorAsyncReadback::PlanSeek(
    const TArray<FFrameEntrySnapshot>& Entries, int64 TargetFrame)
{
    FSeekPlan Plan;
    for (int32 i = 0; i < Entries.Num(); ++i)
    {
        const FFrameEntrySnapshot& En = Entries[i];

        if (En.Frame > TargetFrame)
        {
            // Frames enqueue in nondecreasing order, so the target can never arrive.
            // The newer entry is NOT dropped — it is a future caller's match.
            Plan.Verdict = EFramePollVerdict::Missed;
            return Plan;
        }

        if (!En.bComplete)
        {
            if (En.Frame == TargetFrame)
            {
                return Plan;   // Pending: the target's copy is late, not lost.
            }
            continue;   // D3: a copy may be in flight into this payload; never drop.
        }

        if (En.bFailed)
        {
            Plan.DropIndices.Add(i);
            Plan.FailedDropped++;
            if (En.Frame == TargetFrame)
            {
                // D2: the target itself failed — it can never become readable.
                Plan.Verdict = EFramePollVerdict::Missed;
                return Plan;
            }
            continue;
        }

        if (En.Frame == TargetFrame)
        {
            Plan.MatchIndex = i;
            Plan.Verdict = EFramePollVerdict::Matched;
            return Plan;
        }

        // Complete, ok, and older than the target: stale.
        Plan.DropIndices.Add(i);
        Plan.StaleDropped++;
    }
    return Plan;   // Pending
}

void FSensorAsyncReadback::SnapshotEntries_AssumesLocked(TArray<FFrameEntrySnapshot>& Out) const
{
    Out.Reset(PendingRequests.Num());
    for (const FReadbackRequest& Req : PendingRequests)
    {
        FFrameEntrySnapshot S;
        S.Frame = Req.TimingInfo.FrameNumber;
        S.bComplete = Req.Payload.IsValid() && Req.Payload->bCopyComplete.load();
        S.bFailed = S.bComplete && Req.Payload->bCopyFailed.load();
        Out.Add(S);
    }
}

FSensorAsyncReadback::EFramePollVerdict FSensorAsyncReadback::DequeueCopiedPayloadForFrame(
    int64 TargetFrame, FPayloadRef& OutPayload, FSensorTimingInfo& OutTimingInfo,
    int32* OutStaleDropped)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Readback_Dequeue);
    FDueRenderWork Due;
    FSeekPlan Plan;
    {
        FScopeLock Lock(&RequestLock);
        RefreshReadyStates_AssumesLocked(Due);

        TArray<FFrameEntrySnapshot> Snap;
        SnapshotEntries_AssumesLocked(Snap);
        Plan = PlanSeek(Snap, TargetFrame);

        if (Plan.MatchIndex != INDEX_NONE)
        {
            OutPayload = PendingRequests[Plan.MatchIndex].Payload;
            OutTimingInfo = PendingRequests[Plan.MatchIndex].TimingInfo;
        }

        // Remove match + drops from the back so earlier indices stay valid.
        TArray<int32, TInlineAllocator<8>> ToRemove = Plan.DropIndices;
        if (Plan.MatchIndex != INDEX_NONE) { ToRemove.Add(Plan.MatchIndex); }
        ToRemove.Sort();
        for (int32 i = ToRemove.Num() - 1; i >= 0; --i)
        {
            RetireRequest_AssumesLocked(PendingRequests[ToRemove[i]]);
            PendingRequests.RemoveAt(ToRemove[i]);
        }
    }

    // Dispatch outside the lock - see the fence in the header.
    IssueDue(Due);

    if (OutStaleDropped) { *OutStaleDropped = Plan.StaleDropped; }
    if (Plan.FailedDropped > 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorAsyncReadback: dropped %d failed cop%s seeking frame %lld"),
            Plan.FailedDropped, Plan.FailedDropped == 1 ? TEXT("y") : TEXT("ies"), TargetFrame);
    }
    return Plan.Verdict;
}

FSensorAsyncReadback::EFramePollVerdict FSensorAsyncReadback::DequeueRawForFrame(
    int64 TargetFrame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo, int32* OutStaleDropped)
{
    FPayloadRef Payload;
    const EFramePollVerdict V = DequeueCopiedPayloadForFrame(TargetFrame, Payload, OutTimingInfo, OutStaleDropped);
    if (V == EFramePollVerdict::Matched)
    {
        // NOTE: moved, not copied. The payload is this request's alone (EnqueueReadback makes one per request), its
        // copy task finished writing it before bCopyComplete was published (the match needs it), and nothing reads
        // its bytes after the request leaves the queue: a retiring readback reads only the payload's flags.
        OutFrame.Bytes = MoveTemp(Payload->Bytes);
        OutFrame.Format = Format;
        OutFrame.Width = ImageWidth;
        OutFrame.Height = ImageHeight;
    }
    return V;
}

FSensorAsyncReadback::EFramePollVerdict FSensorAsyncReadback::PollResultForFrame(
    int64 TargetFrame, TArray<FColor>& OutPixels, FSensorTimingInfo& OutTimingInfo,
    int32* OutStaleDropped)
{
    FSensorReadbackFrame Raw;
    const EFramePollVerdict V = DequeueRawForFrame(TargetFrame, Raw, OutTimingInfo, OutStaleDropped);
    if (V == EFramePollVerdict::Matched && !ConvertToColor(Raw, OutPixels))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorAsyncReadback: LDR payload for frame %lld had %d bytes, expected %d - not delivered"),
            TargetFrame, Raw.Bytes.Num(), ImageWidth * ImageHeight * BytesPerPixel);
        return EFramePollVerdict::Missed;
    }
    return V;
}

FSensorAsyncReadback::EFramePollVerdict FSensorAsyncReadback::PollResultForFrameHDR(
    int64 TargetFrame, TArray<FLinearColor>& OutPixels, FSensorTimingInfo& OutTimingInfo,
    int32* OutStaleDropped)
{
    FSensorReadbackFrame Raw;
    const EFramePollVerdict V = DequeueRawForFrame(TargetFrame, Raw, OutTimingInfo, OutStaleDropped);
    if (V == EFramePollVerdict::Matched && !ConvertToLinear(Raw, OutPixels))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorAsyncReadback: HDR payload for frame %lld had %d bytes, expected %d - not delivered"),
            TargetFrame, Raw.Bytes.Num(), ImageWidth * ImageHeight * BytesPerPixel);
        return EFramePollVerdict::Missed;
    }
    return V;
}

FSensorAsyncReadback::EFramePollVerdict FSensorAsyncReadback::PollRawForFrame(
    int64 TargetFrame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo,
    int32* OutStaleDropped)
{
    FSensorReadbackFrame Raw;
    const EFramePollVerdict V = DequeueRawForFrame(TargetFrame, Raw, OutTimingInfo, OutStaleDropped);
    if (V != EFramePollVerdict::Matched)
    {
        return V;
    }
    // The size check the conversion would make, made here: a frame handed over is one the worker can convert, so a
    // payload the converting poll would refuse is refused at the same point (Missed, consumed, a Warning).
    const int32 Expected = ImageWidth * ImageHeight * BytesPerPixel;
    if (Raw.Bytes.Num() != Expected)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorAsyncReadback: payload for frame %lld had %d bytes, expected %d - not delivered"),
            TargetFrame, Raw.Bytes.Num(), Expected);
        return EFramePollVerdict::Missed;
    }
    OutFrame = MoveTemp(Raw);
    return V;
}

void FSensorAsyncReadback::AddLandedFrameForTest(const FSensorTimingInfo& TimingInfo, TArray<uint8>&& Bytes)
{
    FReadbackRequest Request;
    Request.TimingInfo = TimingInfo;
    Request.Payload = MakeShared<FReadbackPayload, ESPMode::ThreadSafe>();
    Request.Payload->Bytes = MoveTemp(Bytes);
    Request.Payload->bCopyEnqueued.store(true);
    Request.Payload->bCopyComplete.store(true, std::memory_order_release);
    // No Readback: RefreshReadyStates skips the request and RetireRequest lets it go (nothing to unmap or pool).
    FScopeLock Lock(&RequestLock);
    PendingRequests.Add(MoveTemp(Request));
}

void FSensorAsyncReadback::Snapshot(TArray<FReadbackEntrySnapshot>& Out)
{
    FDueRenderWork Due;
    {
        FScopeLock Lock(&RequestLock);
        RefreshReadyStates_AssumesLocked(Due);
        SnapshotEntries_AssumesLocked(Out);
    }
    // Dispatch outside the lock - see the fence in the header.
    IssueDue(Due);
}

void FSensorAsyncReadback::DiscardThrough(int64 Frame, int32& OutReady, int32& OutFailed, int32& OutInFlight)
{
    OutReady = 0;
    OutFailed = 0;
    OutInFlight = 0;
    FScopeLock Lock(&RequestLock);
    PendingRequests.RemoveAll([this, Frame, &OutReady, &OutFailed, &OutInFlight](FReadbackRequest& Req)
    {
        if (Req.TimingInfo.FrameNumber > Frame)
        {
            return false;
        }
        const bool bComplete = Req.Payload.IsValid() && Req.Payload->bCopyComplete.load();
        (!bComplete ? OutInFlight : Req.Payload->bCopyFailed.load() ? OutFailed : OutReady)++;
        RetireRequest_AssumesLocked(Req);
        return true;
    });
}

int32 FSensorAsyncReadback::GetBytesPerPixel(ESensorReadbackFormat InFormat)
{
    return static_cast<int32>(InFormat == ESensorReadbackFormat::Hdr32f ? sizeof(FLinearColor)
        : InFormat == ESensorReadbackFormat::Hdr16f ? sizeof(FFloat16Color) : sizeof(FColor));
}

bool FSensorAsyncReadback::ConvertToColor(const FSensorReadbackFrame& Frame, TArray<FColor>& OutPixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Readback_WidenToColor);
    const int32 NumPixels = Frame.Width * Frame.Height;
    if (Frame.Format != ESensorReadbackFormat::Ldr8 || Frame.Bytes.Num() != NumPixels * static_cast<int32>(sizeof(FColor)))
    {
        OutPixels.Empty();
        return false;
    }

    // From the recycler of whole-picture arrays (testbed perf 4 step 2): the memcpy writes every element.
    RS::RecycledArrays::TakeInto(OutPixels, NumPixels);
    FMemory::Memcpy(OutPixels.GetData(), Frame.Bytes.GetData(), Frame.Bytes.Num());
    return true;
}

bool FSensorAsyncReadback::ConvertToLinear(const FSensorReadbackFrame& Frame, TArray<FLinearColor>& OutPixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Readback_WidenToLinear);
    const int32 NumPixels = Frame.Width * Frame.Height;
    if (Frame.Format == ESensorReadbackFormat::Hdr32f)
    {
        // RGBA32f staging data IS FLinearColor (R, G, B, A floats): copied as it is, as ReadLinearColorPixels with
        // RCM_MinMax copies it (UE 5.8 RHISurfaceDataConversion.h, ConvertRawR32G32B32A32DataToFLinearColor).
        if (Frame.Bytes.Num() != NumPixels * static_cast<int32>(sizeof(FLinearColor)))
        {
            OutPixels.Empty();
            return false;
        }
        RS::RecycledArrays::TakeInto(OutPixels, NumPixels);   // the recycler's (see ConvertToColor); all written
        FMemory::Memcpy(OutPixels.GetData(), Frame.Bytes.GetData(), Frame.Bytes.Num());
        return true;
    }
    if (Frame.Format != ESensorReadbackFormat::Hdr16f || Frame.Bytes.Num() != NumPixels * static_cast<int32>(sizeof(FFloat16Color)))
    {
        OutPixels.Empty();
        return false;
    }

    // HDR staging data is RGBA16f; widen to FLinearColor for CPU processing.
    // Deliberately off the render thread - see BytesPerPixel's comment. The caller waits for the chunks: each pixel's
    // half-to-float conversion is exact and its own, so the result is the serial loop's, byte for byte, on any thread.
    const FFloat16Color* SrcData = reinterpret_cast<const FFloat16Color*>(Frame.Bytes.GetData());
    RS::RecycledArrays::TakeInto(OutPixels, NumPixels);   // the recycler's (see ConvertToColor); every pixel written
    FLinearColor* Dst = OutPixels.GetData();
    RS::ForEachPixelParallel(NumPixels, [SrcData, Dst](int32 i) { Dst[i] = FLinearColor(SrcData[i]); });
    return true;
}
