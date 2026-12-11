#include "Core/PixelParallel.h"
#include "Async/ParallelFor.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "Misc/IQueuedWork.h"
#include "Misc/QueuedThreadPool.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include <atomic>

// ============================================================================
// Where a loop runs
// ============================================================================
//
// The scope a frame worker pool thread opens around a frame's compute (SensorFrameWorker.cpp). Thread-local, and
// in this module only: ForEachPixelParallel is a template compiled into whichever module calls it, so it reads
// the state through RunRanges, never itself (a thread_local in a header is one copy per DLL on Windows).

namespace
{
    struct FComputeContext
    {
        bool bInCompute = false;
        FQueuedThreadPool* LoopPool = nullptr;
    };

    thread_local FComputeContext GContext;
    thread_local RS::PixelLoop::EPath GLastPath = RS::PixelLoop::EPath::None;

    // ========================================================================
    // One loop on the loop pool
    // ========================================================================
    //
    // The ranges are handed out by one counter: the caller and every helper (a loop pool thread) take the next
    // range until none is left. The caller takes part from the start and waits only for ranges a helper has
    // TAKEN (started), never for one no thread has started: a busy loop pool, whose helpers start late or never,
    // leaves the caller running every range itself. Hence no deadlock: a helper's range waits on nothing, and two
    // callers never wait on each other's ranges (each waits only on its own loop's taken ranges).
    //
    // The state is shared with the helpers (a helper may start after the loop has returned, find nothing left and
    // go). Range points at the caller's function: it is called only for a range taken, and the caller does not
    // return while a taken range is running, so it is never called after the loop returns.

    struct FLoopState
    {
        FLoopState(const TFunctionRef<void(int32, int32)>& InRange, int32 InNum, int32 InNumRanges)
            : Range(&InRange), Num(InNum), NumRanges(InNumRanges)
        {
        }

        ~FLoopState()
        {
            FPlatformProcess::ReturnSynchEventToPool(LastRangeDone);
        }

        const TFunctionRef<void(int32, int32)>* Range;
        const int32 Num;
        const int32 NumRanges;
        std::atomic<int32> NextRange{0};
        std::atomic<int32> RangesDone{0};

        /** Set once, by the HELPER whose range was the last to finish; the caller then waits on it. Auto-reset. */
        FEvent* LastRangeDone = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ false);

        /** Take the next range. @return its index, or INDEX_NONE when none is left. */
        int32 Take()
        {
            const int32 Index = NextRange.fetch_add(1, std::memory_order_relaxed);
            return Index < NumRanges ? Index : INDEX_NONE;
        }

        /** Run range Index. @return true when it was the loop's last range to finish. */
        bool RunRange(int32 Index)
        {
            const int32 Begin = Index * RS::PixelLoop::PixelsPerRange;
            const int32 End = FMath::Min(Num, Begin + RS::PixelLoop::PixelsPerRange);
            (*Range)(Begin, End);
            return RangesDone.fetch_add(1, std::memory_order_acq_rel) + 1 == NumRanges;
        }
    };
    using FLoopStateRef = TSharedRef<FLoopState, ESPMode::ThreadSafe>;

    /** One loop pool thread's part in one loop: take ranges until none is left. */
    class FLoopHelper final : public IQueuedWork
    {
    public:
        explicit FLoopHelper(const FLoopStateRef& InState) : State(InState) {}

        virtual void DoThreadedWork() override
        {
            for (int32 Index = State->Take(); Index != INDEX_NONE; Index = State->Take())
            {
                bool bLast = false;
                {
                    TRACE_CPUPROFILER_EVENT_SCOPE(RS_PixelLoop_Range);
                    bLast = State->RunRange(Index);
                }
                if (bLast)
                {
                    State->LastRangeDone->Trigger();
                }
            }
            delete this;
        }

        // The loop pool destroyed before this started: the loop it belonged to has finished (a frame's compute
        // finishes before its frame worker pool, and so the loop pool, is destroyed), so nothing is left to take.
        virtual void Abandon() override
        {
            delete this;
        }

    private:
        FLoopStateRef State;
    };

    /** The engine path, as RS::ForEachPixelParallel was before this step: ParallelFor over fixed chunks. */
    void RunOnEngine(int32 Num, const TFunctionRef<void(int32, int32)>& Range)
    {
        const int32 NumChunks = FMath::DivideAndRoundUp(Num, RS::PixelLoop::EnginePixelsPerChunk);
        ParallelFor(NumChunks, [&Range, Num](int32 Chunk)
        {
            const int32 Begin = Chunk * RS::PixelLoop::EnginePixelsPerChunk;
            const int32 End = FMath::Min(Num, Begin + RS::PixelLoop::EnginePixelsPerChunk);
            Range(Begin, End);
        });
    }

    /** RS's path: the ranges on LoopPool (if any) and this thread. */
    void RunOnPluginThreads(int32 Num, const TFunctionRef<void(int32, int32)>& Range, FQueuedThreadPool* LoopPool)
    {
        const int32 NumRanges = FMath::DivideAndRoundUp(Num, RS::PixelLoop::PixelsPerRange);
        const int32 NumHelpers = LoopPool ? FMath::Min(NumRanges - 1, LoopPool->GetNumThreads()) : 0;
        if (NumHelpers <= 0)
        {
            // One range, or no loop pool (its creation failed): the calling thread runs them all.
            for (int32 Index = 0; Index < NumRanges; ++Index)
            {
                const int32 Begin = Index * RS::PixelLoop::PixelsPerRange;
                Range(Begin, FMath::Min(Num, Begin + RS::PixelLoop::PixelsPerRange));
            }
            return;
        }

        TRACE_CPUPROFILER_EVENT_SCOPE(RS_PixelLoop);
        const FLoopStateRef State = MakeShared<FLoopState, ESPMode::ThreadSafe>(Range, Num, NumRanges);
        for (int32 Helper = 0; Helper < NumHelpers; ++Helper)
        {
            LoopPool->AddQueuedWork(new FLoopHelper(State));
        }

        bool bCallerFinishedLast = false;
        for (int32 Index = State->Take(); Index != INDEX_NONE; Index = State->Take())
        {
            bCallerFinishedLast = State->RunRange(Index);
        }
        if (!bCallerFinishedLast)
        {
            // A helper's range is the last to finish, or still running: its helper sets the event exactly once.
            TRACE_CPUPROFILER_EVENT_SCOPE(RS_PixelLoop_Wait);
            State->LastRangeDone->Wait();
        }
    }
}

namespace RS::PixelLoop
{
    void RunRanges(int32 Num, TFunctionRef<void(int32 Begin, int32 End)> Range)
    {
        const FComputeContext Context = GContext;
        GLastPath = Context.bInCompute ? EPath::PluginThreads : EPath::Engine;
        if (Num <= 0)
        {
            return;
        }
        if (Context.bInCompute)
        {
            RunOnPluginThreads(Num, Range, Context.LoopPool);
        }
        else
        {
            RunOnEngine(Num, Range);
        }
    }

    EPath GetLastPathOnThisThread()
    {
        return GLastPath;
    }

    FFrameComputeScope::FFrameComputeScope(FQueuedThreadPool* LoopPool)
        : bWasInCompute(GContext.bInCompute)
        , PreviousLoopPool(GContext.LoopPool)
    {
        GContext.bInCompute = true;
        GContext.LoopPool = LoopPool;
    }

    FFrameComputeScope::~FFrameComputeScope()
    {
        GContext.bInCompute = bWasInCompute;
        GContext.LoopPool = PreviousLoopPool;
    }
}
