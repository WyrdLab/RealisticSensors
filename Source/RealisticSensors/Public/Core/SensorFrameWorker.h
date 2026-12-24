// ==========================================================================
// RealisticSensors Plugin - Sensor Frame Worker
// ==========================================================================
//
// PURPOSE:
//   Runs a sensor's per-frame computing off the game thread (perf 3d, step 3; RS ADR-0049: the shape, the
//   sensor contract, and how a derived sensor would use it). The game thread
//   SUBMITS one frame at a time: a frame key and a function that returns that frame's finished
//   result. The function runs on a thread of a pool this plugin owns. On a later tick the game
//   thread COLLECTS the finished results, in submission order, and does what must happen on the
//   game thread with them (hand them to the sinks, update the live view, count).
//
//   A sensor owns one worker (its FSensorFramePipeline's). Its frames are computed ONE AT A TIME, in submission
//   order, so state a sensor carries from one frame to the next stays safe; different sensors'
//   frames run in parallel. When one frame finishes, the owner's next queued frame is handed to
//   the pool: no pool thread is ever parked waiting for an owner's previous frame.
//
// THE RULE A COMPUTE FUNCTION MUST OBEY (the worker cannot check it):
//   It captures everything it reads BY VALUE or as shared READ-ONLY buffers (the frame's pixels
//   and a copy of its settings). It touches no UObject, no sink, no export queue and no live
//   sensor member, and it never waits on the game thread. Why: the game thread may be blocked
//   waiting on this very function (WaitForOldest, Flush), so a function that waits on the game
//   thread deadlocks the engine; and the sensor, its sinks and the export queue are game-thread
//   objects that change under a worker without a lock. Its result must be safe to destroy on any
//   thread: a result that is never collected (Cancel, the owner destroyed) is freed where the
//   function finished.
//
// FRAMES IN FLIGHT:
//   A worker holds at most MaxInFlight frames submitted and not yet collected (default 8, the
//   readback queues' depth). At the cap Submit refuses (an Error); the owner first makes room:
//
//       if (!Worker.HasRoom())
//       {
//           Worker.WaitForOldest(Deliver);   // "wait": capture slows, nothing is lost
//       }
//       Worker.Submit(Frame, MoveTemp(Compute));
//
//   The waits are counted (GetWaitStats). The worker itself only waits: a session whose backlog
//   policy is "drop" (ESensorBacklogPolicy) drops a whole frame BEFORE it is taken, where the
//   owner sees HasRoom false (FSensorFramePipeline::ExportDecidedFrame; the DVS at its capture),
//   never a computing at Submit.
//
// THE POOL:
//   One pool for every worker, named RsFrameWorkerPool, created by the first submit with
//   `rs.FrameWorker.Threads` threads (console variable, read ONCE, at creation; 0 = automatic, from
//   the logical core count, RS ADR-0049 decision 5), destroyed at module shutdown. Beside it, made and
//   destroyed with it, the loop pool (RsPixelLoopPool, `rs.PixelLoop.Threads`, the same rules): a
//   compute's per-pixel loops (RS::ForEachPixelParallel) run there and on the frame's own thread, never
//   on the engine's task workers (Private/Core/PixelParallel.h). With no pool (a platform without
//   threads, or after the shutdown) a submitted frame is computed on the submitting thread before
//   Submit returns, and its loops take the engine's ParallelFor.
//
// THREADS: every member function is called on the game thread, the destructor included. A worker
//   is destroyed with its owner, and UE 5.8.4 destroys a UObject on the game thread
//   (FObjectPurge::DestroyObjects, CoreUObject GarbageCollection.cpp; a reading of the engine source,
//   not a run). The reads made without the owner's lock rely on that: HasRoom and NumInFlight read
//   the length of the frame list, and Collect and Flush read the cancel count, which only the game
//   thread changes (Submit, Collect, Cancel, the destructor), so those reads never race a write. A
//   pool thread changes only a frame's status, under the lock. Results are delivered on the game
//   thread only. A Deliver callback may Submit, Cancel or destroy the owner; a Collect,
//   WaitForOldest or Flush from inside one is refused with an Error (it would deliver out of order).
//
// COST PER FRAME (the stage's own, beside the function's): three small heap allocations (the job,
//   the function's captures when they exceed TUniqueFunction's 24 inline bytes, the pool work
//   item) and four uncontended acquisitions of the owner's lock (submit, start, finish, collect),
//   plus the pool lock and the pool's own queue lock once when the frame is handed to the pool.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

/** The cap waits one worker made (WaitForOldest calls that had to block). Game thread. */
struct FSensorFrameWorkerWaitStats
{
    /** WaitForOldest calls that blocked for an unfinished frame. */
    int64 Waits = 0;

    /** The time those calls spent blocked, in seconds. */
    double WaitSeconds = 0.0;
};

/**
 * The non-template core of TSensorFrameWorker: order, cap, wait, flush, cancel and the pool.
 * A sensor holds a TSensorFrameWorker<ResultType>, which adds the typed Submit, Collect,
 * WaitForOldest and Flush.
 */
class REALISTICSENSORS_API FSensorFrameWorker
{
public:
    /** The frames-in-flight cap a worker has unless its owner says otherwise. */
    static constexpr int32 DefaultMaxInFlight = 8;

    /** @param InMaxInFlight  Frames submitted and not yet collected, at most; 1 or more. */
    explicit FSensorFrameWorker(int32 InMaxInFlight = DefaultMaxInFlight);

    /** Cancel() without waiting: a frame mid-run finishes on its own and its result is dropped. On the
     *  game thread, as the owner's destruction is (see THREADS in the file comment). */
    ~FSensorFrameWorker();

    FSensorFrameWorker(const FSensorFrameWorker&) = delete;
    FSensorFrameWorker& operator=(const FSensorFrameWorker&) = delete;

    /** @return true when a frame can be submitted now (fewer than the cap in flight). */
    bool HasRoom() const;

    /** @return Frames submitted and not yet collected (queued, running or finished), cancelled ones excluded. */
    int32 NumInFlight() const;

    /** @return The cap on frames in flight. */
    int32 GetMaxInFlight() const { return MaxInFlight; }

    /**
     * Discard every frame in flight. A frame not yet started is never run. A frame mid-run
     * finishes on its pool thread and its result is dropped; until it has, the owner's next
     * submitted frame waits behind it (one at a time still holds). Does not wait. Afterwards the
     * worker is empty and takes new frames. Called from inside a delivery (of a Collect,
     * WaitForOldest or Flush), it also stops that call: no later result of it is delivered.
     */
    void Cancel();

    /** @return The cap waits this worker made since it was built or ResetWaitStats (its owner's session_stats
     *          `frame_worker_waits` / `frame_worker_wait_ms`). */
    const FSensorFrameWorkerWaitStats& GetWaitStats() const { return WaitStats; }

    /** Start the wait counters over (a session start). */
    void ResetWaitStats() { WaitStats = FSensorFrameWorkerWaitStats(); }

    /** @return Threads in the shared pool; 0 while there is none (nothing submitted yet, no threads, or shut down). */
    static int32 GetPoolThreadCount();

    /** Module startup: a submit may create the pool (again, after a ShutdownPool). */
    static void StartupPool();

    /**
     * Module shutdown: destroy the pool. A frame the pool had not started is computed on the
     * calling thread first (nothing is lost); a frame mid-run finishes. Afterwards a submitted
     * frame is computed on the submitting thread, until StartupPool.
     */
    static void ShutdownPool();

protected:
    /** One submitted frame. TSensorFrameWorker's job type adds the function and the result. */
    struct FJob
    {
        virtual ~FJob() = default;

        /** Compute the frame's result (pool thread). */
        virtual void Run() = 0;

        int64 Key = 0;

        /** Queued, Running and Finished are written under the owner state's lock. */
        enum class EStatus : uint8 { Queued, Running, Finished };
        EStatus Status = EStatus::Queued;
    };

    /** Hands a finished job to TSensorFrameWorker's typed callback. */
    using FDeliverJob = TFunctionRef<void(FJob& Job)>;

    /** Queue Job and start it if the owner is idle. False (an Error) at the cap. */
    bool SubmitJob(TUniquePtr<FJob>&& Job);

    /** Deliver the finished jobs at the front, in order; stop at the first unfinished one. */
    void CollectJobs(FDeliverJob Deliver);

    /** Block until the oldest job has finished (counted when it blocked), then CollectJobs. False with nothing in
     *  flight, or refused as nested. */
    bool WaitForOldestJob(FDeliverJob Deliver);

    /** Wait for and deliver every job in flight, in order. */
    void FlushJobs(FDeliverJob Deliver);

private:
    struct FState;
    friend struct FRSFrameWorkerTestAccess;

    /** Block until the oldest job has finished. True when it had to block. */
    bool WaitOldestFinished();

    /** True (an Error) when called from inside a Deliver callback: a nested delivery would break the order. */
    bool RefuseNestedDelivery(const TCHAR* What) const;

    /** Tests: is the game thread blocked in WaitForOldest or Flush right now (any thread may ask)? */
    bool IsGameThreadWaiting() const;

    /** Tests: has every frame in flight finished computing, none queued or running (any thread may ask)? */
    bool AreAllFinished() const;

    /** Tests: set the frame-finished signal with no frame finishing, as a pool thread's late signal leaves it. */
    void SignalFrameFinishedForTest() const;

    /** Destroy the pool; with bAllowRecreate the next submit makes a new one (tests). */
    static void DestroyPool(bool bAllowRecreate);

    /** Tests: pools created in this process. */
    static int32 GetPoolCreationCount();

    TSharedRef<FState, ESPMode::ThreadSafe> State;
    int32 MaxInFlight;
    FSensorFrameWorkerWaitStats WaitStats;
};

/**
 * A sensor's frame worker, with results of type ResultType (see the file comment for the
 * rule its compute functions obey). ResultType must be movable and safe to destroy on any thread.
 */
template <typename ResultType>
class TSensorFrameWorker : public FSensorFrameWorker
{
public:
    /** A frame's computing: runs on a pool thread and returns the frame's finished result. */
    using FCompute = TUniqueFunction<ResultType()>;

    /** Takes one finished frame on the game thread: its key and its result (moved). */
    using FDeliver = TFunctionRef<void(int64 FrameKey, ResultType&& Result)>;

    /** @param InMaxInFlight  Frames submitted and not yet collected, at most; 1 or more. */
    explicit TSensorFrameWorker(int32 InMaxInFlight = DefaultMaxInFlight)
        : FSensorFrameWorker(InMaxInFlight)
    {
    }

    /**
     * Submit one frame: it is computed after every frame submitted before it, never beside one.
     * @param FrameKey  The frame's key, handed back with its result (a frame number).
     * @param Compute   The frame's computing; obeys the rule in the file comment.
     * @return false, with an Error, when the worker is at its cap: Compute is not run, and it is
     *         destroyed, with what it captured (the frame's buffers), before Submit returns. Make
     *         room first (HasRoom, WaitForOldest).
     */
    bool Submit(int64 FrameKey, FCompute&& Compute)
    {
        return SubmitJob(MakeUnique<FTypedJob>(FrameKey, MoveTemp(Compute)));
    }

    /**
     * Hand the finished frames to Deliver, in submission order, stopping at the first frame not
     * finished yet (it and everything after it wait for a later Collect). Never blocks.
     * @param Deliver  Called once per delivered frame, on this (the game) thread.
     */
    void Collect(FDeliver Deliver)
    {
        CollectJobs([&Deliver](FJob& Job) { DeliverTyped(Job, Deliver); });
    }

    /**
     * Make room at the cap: block until the oldest frame in flight has finished, then Collect.
     * A call that blocked is counted (GetWaitStats).
     * @param Deliver  As Collect's.
     * @return false when nothing was in flight (nothing to wait for), and when refused because it
     *         was called from inside a delivery (an Error; nothing waited for or delivered).
     */
    bool WaitForOldest(FDeliver Deliver)
    {
        return WaitForOldestJob([&Deliver](FJob& Job) { DeliverTyped(Job, Deliver); });
    }

    /**
     * Wait for every frame in flight and deliver them all, in submission order (a synchronous
     * capture, a session end). Bounded by the frames' own work: no timeout, nothing dropped. Not
     * counted as a cap wait. A frame Deliver submits is in flight too, and is flushed as well, unless
     * Deliver also Cancels: a Cancel inside a Flush's Deliver stops that Flush (as it stops a
     * Collect), and a frame Deliver submits after it stays in flight for a later call.
     * @param Deliver  As Collect's.
     */
    void Flush(FDeliver Deliver)
    {
        FlushJobs([&Deliver](FJob& Job) { DeliverTyped(Job, Deliver); });
    }

private:
    struct FTypedJob final : FJob
    {
        FTypedJob(int64 InKey, FCompute&& InCompute) : Compute(MoveTemp(InCompute)) { Key = InKey; }

        virtual void Run() override
        {
            // The two scopes split RS_FrameWorker_Compute's own time (testbed perf 4 step 1): the function, and the
            // release of what it captured.
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(RS_FrameWorker_Function);
                Result.Emplace(Compute());
            }
            TRACE_CPUPROFILER_EVENT_SCOPE(RS_FrameWorker_ReleaseInputs);
            Compute.Reset();   // what it captured (the frame's buffers) is released as soon as it is done
        }

        FCompute Compute;
        TOptional<ResultType> Result;
    };

    static void DeliverTyped(FJob& Job, FDeliver& Deliver)
    {
        FTypedJob& Typed = static_cast<FTypedJob&>(Job);
        Deliver(Typed.Key, MoveTemp(Typed.Result.GetValue()));
    }
};
