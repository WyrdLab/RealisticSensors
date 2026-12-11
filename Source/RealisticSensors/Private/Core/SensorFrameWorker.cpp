#include "Core/SensorFrameWorker.h"
#include "Core/LogCategories.h"
#include "Core/PixelParallel.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/QueuedThreadPool.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include <atomic>

// ============================================================================
// The pool
// ============================================================================
//
// Frames are computed on a thread pool this plugin OWNS, as the export pool is (RS ADR-0041), and
// not on the engine's task graph or ParallelFor workers: its load beside the game, render and RHI
// threads is then a number RS sets (rs.FrameWorker.Threads), and nothing else's work queues in it.
// A frame's per-pixel loops (RS::ForEachPixelParallel) run on a second pool RS owns, the loop pool
// (RsPixelLoopPool, rs.PixelLoop.Threads), and the frame's own thread: never on the engine's task
// workers either (testbed perf 4 step 1; RS ADR-0049 decision 5, amended 2026-11-15). Both pools are
// created by the first submit and destroyed together at module shutdown (ShutdownPool). With no frame
// worker pool to hand a frame to, the frame is computed on the submitting thread before Submit returns,
// and its loops take the engine's ParallelFor, as any loop outside a pool thread's compute does.

static TAutoConsoleVariable<int32> CVarRsFrameWorkerThreads(
    TEXT("rs.FrameWorker.Threads"),
    0,
    TEXT("Threads in the pool that computes RealisticSensors frames off the game thread: frames computed at once (one\n")
    TEXT("sensor's frames stay one at a time and in order on any count). 0 = automatic, from the logical core count\n")
    TEXT("(RS::PixelLoop::AutomaticThreadCounts; RS ADR-0049 decision 5). At most 64.\n")
    TEXT("READ ONCE, when the first submitted frame creates the pool: set it at STARTUP, in an ini\n")
    TEXT("([ConsoleVariables] rs.FrameWorker.Threads=N in the project's DefaultEngine.ini) or on the command line\n")
    TEXT("(-ini:Engine:[ConsoleVariables]:rs.FrameWorker.Threads=N).\n")
    TEXT("A later change is ignored until the process restarts, and says so."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRsPixelLoopThreads(
    TEXT("rs.PixelLoop.Threads"),
    0,
    TEXT("Threads in the pool that runs the per-pixel loops of RealisticSensors frames computed off the game thread\n")
    TEXT("(RsPixelLoopPool), beside each computing frame's own thread. 0 = automatic, from the logical core count\n")
    TEXT("(RS::PixelLoop::AutomaticThreadCounts; RS ADR-0049 decision 5). At most 64.\n")
    TEXT("READ ONCE, when the first submitted frame creates the pools: set it at STARTUP, in an ini\n")
    TEXT("([ConsoleVariables] rs.PixelLoop.Threads=N) or on the command line (-ini:Engine:[ConsoleVariables]:rs.PixelLoop.Threads=N).\n")
    TEXT("A later change is ignored until the process restarts, and says so."),
    ECVF_Default);

namespace
{
    // NOTE: both pools' automatic sizes are RS::PixelLoop::AutomaticThreadCounts, three tiers by the logical core
    // count (its NOTE says which rows were measured, and how; RS ADR-0049 decision 5, amended 2026-11-15); each
    // variable overrides its own. Until perf 4 the frame worker default was one thread, because each compute
    // spread its loops over the ENGINE's task workers and more pool threads only put more frames' loops onto those
    // same workers, beside the render thread's tasks. With the loops on RS's own loop pool that reason is gone.
    constexpr int32 MaxPoolThreads = 64;

    // NOTE: a frame's computing is per-pixel loops and metadata building; 1 MB is what the export
    // pool's encoders have. FQueuedThreadPool's own default (32 KB) is not known to be enough. Not measured.
    // The loop pool's threads run only the loops' per-pixel functions; they have the same, not measured either.
    constexpr uint32 FrameWorkerStackSize = 1024 * 1024;

    // All guarded by GPoolLock. The loop pool is made and destroyed with the frame worker pool: a frame's
    // compute on GPool's threads uses GLoopPool, and is handed it with its work item (FRunNext), so a loop pool
    // outlives every compute that runs on the frame worker pool it was made with.
    FCriticalSection GPoolLock;
    FQueuedThreadPool* GPool = nullptr;
    FQueuedThreadPool* GLoopPool = nullptr;   // null beside a live GPool only when its creation failed
    bool bPoolShutDown = false;       // module shutdown: frames are computed inline until StartupPool
    bool bPoolCreateFailed = false;   // frames are computed inline; not retried (one Error per process)
    bool bLoopPoolCreateFailed = false;   // loops run on each frame's own thread; not retried (one Error per process)
    bool bThreadsCallbackSet = false;
    int32 GPoolCreations = 0;

    RS::PixelLoop::FThreadCounts AutomaticCounts()
    {
        return RS::PixelLoop::AutomaticThreadCounts(FPlatformMisc::NumberOfCoresIncludingHyperthreads());
    }

    int32 RequestedFrameWorkerThreads()
    {
        const int32 Requested = CVarRsFrameWorkerThreads.GetValueOnAnyThread();
        return FMath::Clamp(Requested > 0 ? Requested : AutomaticCounts().FrameThreads, 1, MaxPoolThreads);
    }

    int32 RequestedLoopThreads()
    {
        const int32 Requested = CVarRsPixelLoopThreads.GetValueOnAnyThread();
        return FMath::Clamp(Requested > 0 ? Requested : AutomaticCounts().LoopThreads, 1, MaxPoolThreads);
    }

    /** The loop pool, made beside a new frame worker pool; null (one Error per process) when it cannot be. GPoolLock held. */
    FQueuedThreadPool* CreateLoopPoolLocked()
    {
        if (bLoopPoolCreateFailed)
        {
            return nullptr;
        }
        const int32 NumThreads = RequestedLoopThreads();
        FQueuedThreadPool* LoopPool = FQueuedThreadPool::Allocate();
        // The frame worker pool's priority: a loop is part of a frame's compute.
        if (!LoopPool->Create(NumThreads, FrameWorkerStackSize, TPri_SlightlyBelowNormal, TEXT("RsPixelLoopPool")))
        {
            delete LoopPool;
            bLoopPoolCreateFailed = true;
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SensorFrameWorker: could not create the loop pool (%d threads); every frame's per-pixel loops "
                     "run on the frame's own thread"), NumThreads);
            return nullptr;
        }
        UE_LOG(LogRealisticSensors, Log,
            TEXT("SensorFrameWorker: loop pool created with %d thread(s) (rs.PixelLoop.Threads=%d; 0 = automatic, %d)"),
            NumThreads, CVarRsPixelLoopThreads.GetValueOnAnyThread(), AutomaticCounts().LoopThreads);
        return LoopPool;
    }

    /** The pool, created on first use; null when frames must be computed inline. GPoolLock held. */
    FQueuedThreadPool* FindOrCreatePoolLocked()
    {
        if (GPool || bPoolShutDown || bPoolCreateFailed)
        {
            return GPool;
        }
        if (!FPlatformProcess::SupportsMultithreading())
        {
            return nullptr;
        }

        const int32 NumThreads = RequestedFrameWorkerThreads();
        FQueuedThreadPool* Pool = FQueuedThreadPool::Allocate();
        // Slightly below normal, as the export pool: a frame never preempts the game or render thread.
        if (!Pool->Create(NumThreads, FrameWorkerStackSize, TPri_SlightlyBelowNormal, TEXT("RsFrameWorkerPool")))
        {
            delete Pool;
            bPoolCreateFailed = true;
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SensorFrameWorker: could not create the frame worker pool (%d threads); every frame is "
                     "computed on the thread that submits it"), NumThreads);
            return nullptr;
        }
        GPool = Pool;
        GLoopPool = CreateLoopPoolLocked();
        ++GPoolCreations;
        UE_LOG(LogRealisticSensors, Log,
            TEXT("SensorFrameWorker: frame worker pool created with %d thread(s) (rs.FrameWorker.Threads=%d; 0 = automatic, %d)"),
            NumThreads, CVarRsFrameWorkerThreads.GetValueOnAnyThread(), AutomaticCounts().FrameThreads);

        // The counts are fixed for the life of the pools; a late change must not look applied.
        if (!bThreadsCallbackSet)
        {
            bThreadsCallbackSet = true;
            CVarRsFrameWorkerThreads.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateLambda(
                [](IConsoleVariable* Var)
                {
                    const int32 Running = FSensorFrameWorker::GetPoolThreadCount();
                    if (Running > 0)
                    {
                        UE_LOG(LogRealisticSensors, Warning,
                            TEXT("SensorFrameWorker: rs.FrameWorker.Threads set to %d AFTER the frame worker pool was "
                                 "created with %d thread(s): ignored. Set it before the first submitted frame."),
                            Var->GetInt(), Running);
                    }
                }));
            CVarRsPixelLoopThreads.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateLambda(
                [](IConsoleVariable* Var)
                {
                    const int32 Running = RS::PixelLoop::GetLoopPoolThreadCount();
                    if (Running > 0)
                    {
                        UE_LOG(LogRealisticSensors, Warning,
                            TEXT("SensorFrameWorker: rs.PixelLoop.Threads set to %d AFTER the loop pool was created "
                                 "with %d thread(s): ignored. Set it before the first submitted frame."),
                            Var->GetInt(), Running);
                    }
                }));
        }
        return GPool;
    }
}

// ============================================================================
// One owner's state
// ============================================================================
//
// Shared between the owner (the worker object a sensor holds) and the pool work that runs its
// frames: the owner can be destroyed with a frame mid-run, and that frame then finishes on its own
// thread, holding this, and its result is freed there; no late result can reach a dead owner,
// because results are only ever handed out by the owner's own Collect.

struct FSensorFrameWorker::FState
{
    FCriticalSection Lock;

    /** The live frames in submission order, the oldest first: Finished*, then at most one Running,
     *  then Queued*. Its LENGTH changes on the game thread only (Submit, Collect, Cancel); a pool
     *  thread changes only a job's Status. Both under Lock. */
    TArray<TUniquePtr<FJob>> Jobs;

    /** A cancelled frame that was mid-run: it finishes, and is freed by the thread that ran it. */
    TUniquePtr<FJob> Detached;

    /** The frame being computed, in Jobs or Detached; null when none. */
    FJob* Running = nullptr;

    /** A frame of this owner is running, or pool work is queued that will run its next one. */
    bool bScheduled = false;

    /** The game thread is blocked until the oldest frame finishes; set under Lock (atomic only
     *  for the tests' reads). */
    std::atomic<bool> bGameThreadWaiting{false};

    /** Set by a pool thread that finished a frame while the game thread waits. Auto-reset. */
    FEvent* FrameFinished = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ false);

    /** Bumped by Cancel (and the owner's destructor): a Collect or Flush that sees it change stops
     *  delivering. Game thread only (the header's THREADS). */
    uint32 Epoch = 0;

    /** A Collect is handing results out (game thread): a nested Collect, WaitForOldest or Flush is refused. */
    bool bDelivering = false;

    ~FState()
    {
        FPlatformProcess::ReturnSynchEventToPool(FrameFinished);
    }

    /** Where RunOne computes: on a frame worker pool thread (its loops on the loop pool), or inline on a thread
     *  that is not one (the submitter with no pool, the pool's destroyer). */
    enum class EWhere : uint8 { PoolThread, Inline };

    /** Pool work that computes this owner's next queued frame. */
    class FRunNext final : public IQueuedWork
    {
    public:
        /** @param InLoopPool  The loop pool made with the frame worker pool this is queued on (null if it failed). */
        FRunNext(const TSharedRef<FState, ESPMode::ThreadSafe>& InState, FQueuedThreadPool* InLoopPool)
            : State(InState), LoopPool(InLoopPool) {}

        virtual void DoThreadedWork() override
        {
            // One frame per work item: when it finishes, the owner's next frame goes to the BACK of
            // the pool's queue, so a busy owner never holds a thread from the others.
            if (RunOne(State, EWhere::PoolThread, LoopPool))
            {
                Schedule(State);
            }
            delete this;
        }

        // The pool is being destroyed before this started (module shutdown): the frames are
        // computed here, on the destroying thread, rather than lost. Not a pool thread's compute: its loops
        // take the engine's path (the loop pool is destroyed after this pool).
        virtual void Abandon() override
        {
            while (RunOne(State, EWhere::Inline, nullptr))
            {
            }
            delete this;
        }

    private:
        TSharedRef<FState, ESPMode::ThreadSafe> State;
        FQueuedThreadPool* LoopPool;
    };

    /** Hand State's next frame to the pool; with no pool, compute every queued frame here. */
    static void Schedule(const TSharedRef<FState, ESPMode::ThreadSafe>& State)
    {
        {
            FScopeLock Guard(&GPoolLock);
            if (FQueuedThreadPool* Pool = FindOrCreatePoolLocked())
            {
                Pool->AddQueuedWork(new FRunNext(State, GLoopPool));
                return;
            }
        }
        while (RunOne(State, EWhere::Inline, nullptr))
        {
        }
    }

    /** Compute State's oldest queued frame. True when another is queued (the caller schedules it).
     *  @param Where     On a frame worker pool thread, or inline.
     *  @param LoopPool  On a pool thread: the loop pool its loops run on (null: its creation failed). */
    static bool RunOne(const TSharedRef<FState, ESPMode::ThreadSafe>& State, EWhere Where, FQueuedThreadPool* LoopPool)
    {
        FJob* Job = nullptr;
        {
            FScopeLock Guard(&State->Lock);
            for (const TUniquePtr<FJob>& Each : State->Jobs)
            {
                if (Each->Status == FJob::EStatus::Queued)
                {
                    Job = Each.Get();
                    break;
                }
            }
            if (!Job)
            {
                State->bScheduled = false;   // cancelled before it started
                return false;
            }
            Job->Status = FJob::EStatus::Running;
            State->Running = Job;
        }

        {
            TRACE_CPUPROFILER_EVENT_SCOPE(RS_FrameWorker_Compute);
            if (Where == EWhere::PoolThread)
            {
                // "Inside a frame's compute": RS::ForEachPixelParallel runs on the loop pool and this thread.
                const RS::PixelLoop::FFrameComputeScope InCompute(LoopPool);
                Job->Run();
            }
            else
            {
                Job->Run();
            }
        }

        TUniquePtr<FJob> Dropped;   // a cancelled frame's job: freed here, off the lock
        bool bMore = false;
        bool bWake = false;
        {
            FScopeLock Guard(&State->Lock);
            State->Running = nullptr;
            if (State->Detached.Get() == Job)
            {
                Dropped = MoveTemp(State->Detached);
            }
            else
            {
                Job->Status = FJob::EStatus::Finished;
            }
            for (const TUniquePtr<FJob>& Each : State->Jobs)
            {
                if (Each->Status == FJob::EStatus::Queued)
                {
                    bMore = true;
                    break;
                }
            }
            if (!bMore)
            {
                State->bScheduled = false;
            }
            bWake = State->bGameThreadWaiting.load();
        }
        if (bWake)
        {
            State->FrameFinished->Trigger();
        }
        return bMore;
    }

    /** Discard every live frame: queued ones unrun, the running one detached. */
    static void CancelAll(FState& State)
    {
        TArray<TUniquePtr<FJob>> Dropped;   // freed after the lock, on this thread
        {
            FScopeLock Guard(&State.Lock);
            for (TUniquePtr<FJob>& Each : State.Jobs)
            {
                if (Each.Get() == State.Running)
                {
                    ensure(!State.Detached);   // one frame at a time: a detached frame is the running one
                    State.Detached = MoveTemp(Each);
                }
                else
                {
                    Dropped.Add(MoveTemp(Each));
                }
            }
            State.Jobs.Reset();
        }
        ++State.Epoch;
    }
};

// ============================================================================
// FSensorFrameWorker
// ============================================================================

FSensorFrameWorker::FSensorFrameWorker(int32 InMaxInFlight)
    : State(MakeShared<FState, ESPMode::ThreadSafe>())
    , MaxInFlight(FMath::Max(1, InMaxInFlight))
{
}

FSensorFrameWorker::~FSensorFrameWorker()
{
    // Never waits: a frame mid-run keeps State alive through its pool work and is freed there.
    FState::CancelAll(*State);
}

bool FSensorFrameWorker::HasRoom() const
{
    return State->Jobs.Num() < MaxInFlight;   // the length changes on the game thread only
}

int32 FSensorFrameWorker::NumInFlight() const
{
    return State->Jobs.Num();
}

void FSensorFrameWorker::Cancel()
{
    check(IsInGameThread());
    FState::CancelAll(*State);
}

bool FSensorFrameWorker::SubmitJob(TUniquePtr<FJob>&& Job)
{
    check(IsInGameThread());
    if (State->Jobs.Num() >= MaxInFlight)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SensorFrameWorker: frame %lld submitted with %d frame(s) in flight, the cap: not computed. "
                 "The owner makes room first (HasRoom, WaitForOldest)."), Job->Key, State->Jobs.Num());
        return false;
    }

    bool bStart = false;
    {
        FScopeLock Guard(&State->Lock);
        State->Jobs.Add(MoveTemp(Job));
        bStart = !State->bScheduled;
        State->bScheduled = true;
    }
    if (bStart)
    {
        FState::Schedule(State);
    }
    return true;
}

void FSensorFrameWorker::CollectJobs(FDeliverJob Deliver)
{
    check(IsInGameThread());
    if (RefuseNestedDelivery(TEXT("Collect")))
    {
        return;
    }

    TArray<TUniquePtr<FJob>, TInlineAllocator<DefaultMaxInFlight>> Ready;
    {
        FScopeLock Guard(&State->Lock);
        int32 NumReady = 0;
        while (NumReady < State->Jobs.Num() && State->Jobs[NumReady]->Status == FJob::EStatus::Finished)
        {
            ++NumReady;
        }
        for (int32 Index = 0; Index < NumReady; ++Index)
        {
            Ready.Add(MoveTemp(State->Jobs[Index]));
        }
        State->Jobs.RemoveAt(0, NumReady, EAllowShrinking::No);
    }

    // Deliver may Cancel (a path change), and may destroy this worker's owner: read through a
    // reference of our own, and deliver nothing after a Cancel.
    const TSharedRef<FState, ESPMode::ThreadSafe> Keep = State;
    const uint32 Epoch = Keep->Epoch;
    Keep->bDelivering = true;
    for (TUniquePtr<FJob>& Job : Ready)
    {
        if (Keep->Epoch != Epoch)
        {
            break;
        }
        Deliver(*Job);
    }
    Keep->bDelivering = false;
}

bool FSensorFrameWorker::WaitOldestFinished()
{
    {
        FScopeLock Guard(&State->Lock);
        if (State->Jobs.Num() == 0 || State->Jobs[0]->Status == FJob::EStatus::Finished)
        {
            return false;
        }
        State->bGameThreadWaiting = true;
    }

    TRACE_CPUPROFILER_EVENT_SCOPE(RS_FrameWorker_GameThreadWait);
    for (;;)
    {
        // NOTE: no timeout. The wait is bounded by the frame's own work: its function never waits
        // on the game thread (the rule in the header), and a frame that finished but was waiting
        // to be collected cannot be lost by giving up here.
        State->FrameFinished->Wait();
        FScopeLock Guard(&State->Lock);
        if (State->Jobs[0]->Status == FJob::EStatus::Finished)
        {
            State->bGameThreadWaiting = false;
            return true;
        }
    }
}

bool FSensorFrameWorker::WaitForOldestJob(FDeliverJob Deliver)
{
    check(IsInGameThread());
    if (RefuseNestedDelivery(TEXT("WaitForOldest")) || State->Jobs.Num() == 0)
    {
        return false;
    }

    const double Start = FPlatformTime::Seconds();
    if (WaitOldestFinished())
    {
        ++WaitStats.Waits;
        WaitStats.WaitSeconds += FPlatformTime::Seconds() - Start;
    }
    CollectJobs(Deliver);
    return true;
}

void FSensorFrameWorker::FlushJobs(FDeliverJob Deliver)
{
    check(IsInGameThread());
    if (RefuseNestedDelivery(TEXT("Flush")))
    {
        return;
    }

    TRACE_CPUPROFILER_EVENT_SCOPE(RS_FrameWorker_Flush);
    const TSharedRef<FState, ESPMode::ThreadSafe> Keep = State;   // Deliver may destroy the owner
    const uint32 Epoch = Keep->Epoch;
    while (Keep->Epoch == Epoch && Keep->Jobs.Num() > 0)
    {
        WaitOldestFinished();
        CollectJobs(Deliver);
    }
}

bool FSensorFrameWorker::RefuseNestedDelivery(const TCHAR* What) const
{
    if (State->bDelivering)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SensorFrameWorker: %s called from inside a delivery: refused (it would deliver out of order)"), What);
        return true;
    }
    return false;
}

bool FSensorFrameWorker::IsGameThreadWaiting() const
{
    return State->bGameThreadWaiting.load();
}

bool FSensorFrameWorker::AreAllFinished() const
{
    FScopeLock Guard(&State->Lock);
    for (const TUniquePtr<FJob>& Each : State->Jobs)
    {
        if (Each->Status != FJob::EStatus::Finished)
        {
            return false;
        }
    }
    return true;
}

void FSensorFrameWorker::SignalFrameFinishedForTest() const
{
    State->FrameFinished->Trigger();
}

// ============================================================================
// The pool's lifetime
// ============================================================================

int32 FSensorFrameWorker::GetPoolThreadCount()
{
    FScopeLock Guard(&GPoolLock);
    return GPool ? GPool->GetNumThreads() : 0;
}

int32 RS::PixelLoop::GetLoopPoolThreadCount()
{
    // Declared in Core/PixelParallel.h; defined here, beside the pool's lifetime.
    FScopeLock Guard(&GPoolLock);
    return GLoopPool ? GLoopPool->GetNumThreads() : 0;
}

int32 FSensorFrameWorker::GetPoolCreationCount()
{
    FScopeLock Guard(&GPoolLock);
    return GPoolCreations;
}

void FSensorFrameWorker::StartupPool()
{
    FScopeLock Guard(&GPoolLock);
    bPoolShutDown = false;
}

void FSensorFrameWorker::DestroyPool(bool bAllowRecreate)
{
    FQueuedThreadPool* Pool = nullptr;
    FQueuedThreadPool* LoopPool = nullptr;
    {
        FScopeLock Guard(&GPoolLock);
        Pool = GPool;
        LoopPool = GLoopPool;
        GPool = nullptr;
        GLoopPool = nullptr;
        bPoolShutDown = !bAllowRecreate;
    }
    // Outside the lock: Destroy computes the frames it never started (FRunNext::Abandon) and waits
    // for the running ones, and a finishing frame schedules its owner's next, which takes the lock
    // (and, with GPool gone, computes it inline).
    if (Pool)
    {
        Pool->Destroy();
        delete Pool;
    }
    // Only now: a running frame's loops use the loop pool until the frame finishes. What is left in its queue
    // is helpers of loops that have finished (FLoopHelper::Abandon).
    if (LoopPool)
    {
        LoopPool->Destroy();
        delete LoopPool;
    }
}

void FSensorFrameWorker::ShutdownPool()
{
    DestroyPool(/*bAllowRecreate*/ false);
}
