// RS::ForEachPixelParallel and RS's loop pool (Core/PixelParallel.h; testbed perf 4 step 1; RS ADR-0049 decision 5,
// amended 2026-11-15): inside a frame's compute on the frame worker pool, a per-pixel loop runs its ranges on RS's
// loop pool (RsPixelLoopPool) and the calling thread, never on the engine's task workers; anywhere else it is the
// engine's ParallelFor, as before.
//
// PURPOSE
//   Core.PixelLoop.EachIndexOnce                 for Num 0, 1, a range less one, a range, a range plus one and a large
//                                                non-multiple, inside a frame's compute and on the game thread: every
//                                                index visited exactly once, the output the serial loop's; inside a
//                                                compute every pixel ran on an RS pool thread (a frame worker's or the
//                                                loop pool's), never on an engine thread
//   Core.PixelLoop.CallersLoopAtOnce             two, then four, frames of different owners looping at the same time
//                                                through one loop pool of two threads: every loop complete and correct,
//                                                on RS threads only
//   Core.PixelLoop.BusyPoolCallersRunOwnRanges   both loop pool threads held busy inside one frame's loop: two, then
//                                                four, other frames' loops still finish, every one of their ranges run
//                                                by their own calling thread (a loop never waits for a range no thread
//                                                has started); a watchdog frees the held threads if they do not
//   Core.PixelLoop.EnginePathOutsideCompute      a loop on the game thread and on a plain thread takes the engine's
//                                                path; the same loop inside a frame's compute takes RS's
//   Core.PixelLoop.InlineComputeTakesEnginePath  a frame computed inline (the pool shut down: a never-started frame
//                                                computed by the shutdown, and a frame submitted after it) takes the
//                                                engine's path; after StartupPool a frame takes RS's again
//   Core.PixelLoop.PoolRecreatedWithLoopsRun     the loop pool is made with the frame worker pool, sized by
//                                                rs.PixelLoop.Threads (a later change is ignored with a Warning),
//                                                destroyed with it, and made again, of the new size, after loops ran
//   Core.PixelLoop.LoopFinishesAfterOwnerDestroyed
//                                                a frame's owner destroyed while its loop holds a loop pool thread: no
//                                                wait; the loop finishes once let go, every index once, and the
//                                                frame's result is freed on the frame worker thread that ran it
//   Core.PixelLoop.AutomaticThreadCounts         the sizing table, core count -> (frame threads, loop threads), for 0,
//                                                1, 2, 4, 8, 15, 16, 32, 64, 127, 128 and 256 cores: each tier and
//                                                both sides of its edges
//
// NOTE: as in the frame worker tests (SensorFrameWorkerTests.cpp), a time bound never decides a correct pool's
// verdict: a held range waits for its gate without a bound, and SafetySeconds bounds only what a broken pool would make
// wait for ever (OpenIfCallHangs) or what a correct one does at once.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Core.PixelLoop;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestFrameWorkerOwner.h"
#include "Async/Async.h"
#include "Core/PixelParallel.h"
#include "Core/SensorFrameWorker.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTLS.h"
#include "HAL/ThreadManager.h"
#include "Misc/ScopeExit.h"
#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr double SafetySeconds = 10.0;
    constexpr int32 R = RS::PixelLoop::PixelsPerRange;

    using RS::PixelLoop::EPath;
    using FWorker = TSensorFrameWorker<int64>;

    FRSFrameWorkerGateRef MakeGate() { return MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>(); }

    const TCHAR* PathName(EPath Path)
    {
        switch (Path)
        {
            case EPath::Engine: return TEXT("Engine");
            case EPath::PluginThreads: return TEXT("PluginThreads");
            default: return TEXT("None");
        }
    }

    FString ThreadName(uint32 ThreadId) { return FThreadManager::GetThreadName(ThreadId); }

    bool IsLoopPoolThread() { return ThreadName(FPlatformTLS::GetCurrentThreadId()).StartsWith(TEXT("RsPixelLoopPool")); }

    /** Polls Condition (the condition is the mechanism) for at most Seconds. @return true when it held in time. */
    template <typename ConditionType>
    bool WaitFor(ConditionType Condition, double Seconds)
    {
        const double GiveUp = FPlatformTime::Seconds() + Seconds;
        while (!Condition())
        {
            if (FPlatformTime::Seconds() >= GiveUp) { return false; }
            FPlatformProcess::Sleep(0.001f);
        }
        return true;
    }

    /** One loop's record: its input, its output, how often each index was visited, which thread ran each pixel,
     *  the thread that called the loop and the path it took. Shared by reference with the compute that runs it. */
    struct FLoopRecord
    {
        explicit FLoopRecord(int32 InNum)
            : Num(InNum)
            , Visits(MakeUnique<std::atomic<int32>[]>(FMath::Max(1, InNum)))
        {
            Input.SetNumUninitialized(Num);
            Output.SetNumZeroed(Num);
            ThreadOf.SetNumZeroed(Num);
            for (int32 i = 0; i < Num; ++i)
            {
                Input[i] = static_cast<uint32>(i) * 2654435761u + 12345u;
                Visits[i].store(0);
            }
        }

        static uint32 Mix(uint32 X) { return (X ^ (X >> 13)) * 0x5bd1e995u; }

        const int32 Num;
        TArray<uint32> Input;
        TArray<uint32> Output;
        TArray<uint32> ThreadOf;
        TUniquePtr<std::atomic<int32>[]> Visits;
        uint32 CallerThread = 0;
        EPath Path = EPath::None;
        std::atomic<bool> bDone{false};

        /** The visit of one pixel (any thread). */
        void Visit(int32 i)
        {
            Visits[i].fetch_add(1);
            Output[i] = Mix(Input[i]);
            ThreadOf[i] = FPlatformTLS::GetCurrentThreadId();
        }

        /** Run the loop through ForEachPixelParallel on this thread. */
        void Run()
        {
            CallerThread = FPlatformTLS::GetCurrentThreadId();
            RS::ForEachPixelParallel(Num, [this](int32 i) { Visit(i); });
            Path = RS::PixelLoop::GetLastPathOnThisThread();
            bDone = true;
        }

        /** @return Indices not visited exactly once. */
        int32 WrongVisits() const
        {
            int32 Wrong = 0;
            for (int32 i = 0; i < Num; ++i) { Wrong += Visits[i].load() != 1 ? 1 : 0; }
            return Wrong;
        }

        /** @return Indices whose output is not the serial loop's. */
        int32 WrongOutputs() const
        {
            int32 Wrong = 0;
            for (int32 i = 0; i < Num; ++i) { Wrong += Output[i] != Mix(Input[i]) ? 1 : 0; }
            return Wrong;
        }

        /** @return The names of the threads that ran a pixel and are NOT one of RS's pools' ("" when none). */
        FString NonRsThreads() const
        {
            TSet<uint32> Ids;
            for (int32 i = 0; i < Num; ++i) { Ids.Add(ThreadOf[i]); }
            TArray<FString> Bad;
            for (uint32 Id : Ids)
            {
                const FString Name = ThreadName(Id);
                if (!Name.StartsWith(TEXT("RsPixelLoopPool")) && !Name.StartsWith(TEXT("RsFrameWorkerPool")))
                {
                    Bad.Add(FString::Printf(TEXT("'%s' (%u)"), *Name, Id));
                }
            }
            return FString::Join(Bad, TEXT(", "));
        }

        /** @return Pixels run by a thread other than the loop's caller. */
        int32 PixelsOffCaller() const
        {
            int32 Off = 0;
            for (int32 i = 0; i < Num; ++i) { Off += ThreadOf[i] != CallerThread ? 1 : 0; }
            return Off;
        }
    };
    using FLoopRecordRef = TSharedRef<FLoopRecord, ESPMode::ThreadSafe>;
    FLoopRecordRef MakeRecord(int32 Num) { return MakeShared<FLoopRecord, ESPMode::ThreadSafe>(Num); }

    /** Submit Record's loop as one frame of Worker. */
    void SubmitLoop(FWorker& Worker, int64 Key, const FLoopRecordRef& Record)
    {
        Worker.Submit(Key, [Record, Key]() { Record->Run(); return Key; });
    }

    /** One integer console variable, set by code and put back as found (value and set-by priority). */
    struct FScopedIntCVar
    {
        IConsoleVariable* const Var;
        const int32 SavedValue;
        const EConsoleVariableFlags SavedSetBy;

        explicit FScopedIntCVar(const TCHAR* Name)
            : Var(IConsoleManager::Get().FindConsoleVariable(Name))
            , SavedValue(Var ? Var->GetInt() : 0)
            , SavedSetBy(Var ? static_cast<EConsoleVariableFlags>(Var->GetFlags() & ECVF_SetByMask) : ECVF_SetByConstructor)
        {
        }

        void Set(int32 Value) { if (Var) { Var->Set(Value, ECVF_SetByCode); } }

        void Restore()
        {
            if (!Var) { return; }
            Var->Unset(ECVF_SetByCode);
            if (Var->GetInt() != SavedValue)
            {
                Var->Set(SavedValue, ECVF_SetByCode);
            }
            Var->ClearFlags(ECVF_SetByMask);
            Var->SetFlags(SavedSetBy);
        }
    };

    /** Sets rs.FrameWorker.Threads and rs.PixelLoop.Threads with no pool alive (the next submit creates both pools
     *  of those sizes), and puts the variables and the pools back as found. */
    struct FScopedPoolThreads
    {
        FScopedIntCVar Frame{TEXT("rs.FrameWorker.Threads")};
        FScopedIntCVar Loop{TEXT("rs.PixelLoop.Threads")};

        FScopedPoolThreads(int32 FrameThreads, int32 LoopThreads)
        {
            FRSFrameWorkerTestAccess::RecreatePool();   // no pool: setting the variables is silent
            Frame.Set(FrameThreads);
            Loop.Set(LoopThreads);
        }

        bool IsRegistered() const { return Frame.Var && Loop.Var; }

        ~FScopedPoolThreads()
        {
            FRSFrameWorkerTestAccess::RecreatePool();   // also re-arms a pool a test shut down
            Frame.Restore();
            Loop.Restore();
        }
    };

    /** As SensorFrameWorkerTests.cpp's: once Entered opens, waits SafetySeconds for Returned and opens Gate only if the
     *  call has not returned by then. Get() is true when it did NOT have to open Gate. */
    TFuture<bool> OpenIfCallHangs(const FRSFrameWorkerGateRef& Gate, const FRSFrameWorkerGateRef& Entered,
        const FRSFrameWorkerGateRef& Returned)
    {
        return Async(EAsyncExecution::Thread, [Gate, Entered, Returned]()
        {
            Entered->WaitUnbounded();
            const bool bReturned = Returned->Wait(SafetySeconds);
            if (!bReturned)
            {
                Gate->Open();
            }
            return bReturned;
        });
    }

    /** Holds loop pool threads inside a loop: a range a loop pool thread starts counts itself Held and waits for
     *  Release; the loop's caller, before its own first range, waits (at most SafetySeconds) until Wanted are held. */
    struct FPoolHold
    {
        FRSFrameWorkerGateRef Release = MakeGate();
        std::atomic<int32> Held{0};
        int32 Wanted = 1;
    };
    using FPoolHoldRef = TSharedRef<FPoolHold, ESPMode::ThreadSafe>;

    /** Record's loop, run through RunRanges with Hold's rule. Runs on the calling (frame worker) thread. */
    void RunHeldLoop(const FLoopRecordRef& Record, const FPoolHoldRef& Hold)
    {
        Record->CallerThread = FPlatformTLS::GetCurrentThreadId();
        bool bCallerFirst = true;   // touched by the caller's thread only
        RS::PixelLoop::RunRanges(Record->Num, [&Record, &Hold, &bCallerFirst](int32 Begin, int32 End)
        {
            if (IsLoopPoolThread())
            {
                ++Hold->Held;
                Hold->Release->WaitUnbounded();
            }
            else if (bCallerFirst)
            {
                bCallerFirst = false;
                WaitFor([&Hold]() { return Hold->Held.load() >= Hold->Wanted; }, SafetySeconds);
            }
            for (int32 i = Begin; i < End; ++i) { Record->Visit(i); }
        });
        Record->Path = RS::PixelLoop::GetLastPathOnThisThread();
        Record->bDone = true;
    }
}

// ----------------------------------------------------------------------------
// Every index once, the serial loop's output, on RS threads only
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopEachIndexOnceTest,
    "RealisticSensors.Core.PixelLoop.EachIndexOnce", TestFlags)

bool FRSPixelLoopEachIndexOnceTest::RunTest(const FString& Parameters)
{
    FScopedPoolThreads Pools(1, 4);
    if (!Pools.IsRegistered()) { AddError(TEXT("rs.FrameWorker.Threads or rs.PixelLoop.Threads is not registered")); return false; }

    for (const int32 Num : { 0, 1, R - 1, R, R + 1, 7 * R + 12345 })
    {
        // Inside a frame's compute.
        FLoopRecordRef InCompute = MakeRecord(Num);
        FWorker Worker;
        SubmitLoop(Worker, 1, InCompute);
        Worker.Flush([](int64, int64&&) {});
        TestTrue(FString::Printf(TEXT("[compute, Num %d] the loop returned"), Num), InCompute->bDone.load());
        TestEqual(FString::Printf(TEXT("[compute, Num %d] indices not visited exactly once"), Num), InCompute->WrongVisits(), 0);
        TestEqual(FString::Printf(TEXT("[compute, Num %d] outputs unlike the serial loop's"), Num), InCompute->WrongOutputs(), 0);
        TestEqual(FString::Printf(TEXT("[compute, Num %d] the path"), Num), FString(PathName(InCompute->Path)), FString(PathName(EPath::PluginThreads)));
        TestEqual(FString::Printf(TEXT("[compute, Num %d] threads that are not RS's"), Num), InCompute->NonRsThreads(), FString());

        // On the game thread: the engine's path, the same bytes.
        FLoopRecordRef OnGame = MakeRecord(Num);
        OnGame->Run();
        TestEqual(FString::Printf(TEXT("[game thread, Num %d] indices not visited exactly once"), Num), OnGame->WrongVisits(), 0);
        TestEqual(FString::Printf(TEXT("[game thread, Num %d] outputs unlike the serial loop's"), Num), OnGame->WrongOutputs(), 0);
        TestEqual(FString::Printf(TEXT("[game thread, Num %d] the path"), Num), FString(PathName(OnGame->Path)), FString(PathName(EPath::Engine)));
    }
    return true;
}

// ----------------------------------------------------------------------------
// Several frames loop at once through one loop pool
// ----------------------------------------------------------------------------
//
// N owners' frames each open a gate when they start and wait (at most SafetySeconds) until all N have started, so
// their loops overlap, then each runs a loop of 64 ranges. The loop pool has two threads: with four callers it has
// fewer threads than there are callers.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopCallersAtOnceTest,
    "RealisticSensors.Core.PixelLoop.CallersLoopAtOnce", TestFlags)

bool FRSPixelLoopCallersAtOnceTest::RunTest(const FString& Parameters)
{
    for (const int32 Callers : { 2, 4 })
    {
        FScopedPoolThreads Pools(Callers, 2);
        if (!Pools.IsRegistered()) { AddError(TEXT("rs.FrameWorker.Threads or rs.PixelLoop.Threads is not registered")); return false; }

        TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> Started = MakeShared<std::atomic<int32>, ESPMode::ThreadSafe>(0);
        TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> Together = MakeShared<std::atomic<int32>, ESPMode::ThreadSafe>(0);
        TArray<TUniquePtr<FWorker>> Workers;
        TArray<FLoopRecordRef> Records;
        for (int32 Index = 0; Index < Callers; ++Index)
        {
            FLoopRecordRef Record = Records.Add_GetRef(MakeRecord(64 * R));
            FWorker& Worker = *Workers.Add_GetRef(MakeUnique<FWorker>());
            Worker.Submit(Index, [Record, Started, Together, Callers, Index]()
            {
                ++*Started;
                if (WaitFor([&Started, Callers]() { return Started->load() >= Callers; }, SafetySeconds)) { ++*Together; }
                Record->Run();
                return int64(Index);
            });
        }
        for (TUniquePtr<FWorker>& Worker : Workers) { Worker->Flush([](int64, int64&&) {}); }

        TestEqual(FString::Printf(TEXT("[%d callers] every frame started before any looped"), Callers), Together->load(), Callers);
        TestEqual(FString::Printf(TEXT("[%d callers] the loop pool's threads"), Callers), RS::PixelLoop::GetLoopPoolThreadCount(), 2);
        for (int32 Index = 0; Index < Callers; ++Index)
        {
            const FLoopRecordRef& Record = Records[Index];
            TestTrue(FString::Printf(TEXT("[%d callers] loop %d returned"), Callers, Index), Record->bDone.load());
            TestEqual(FString::Printf(TEXT("[%d callers] loop %d: indices not visited exactly once"), Callers, Index), Record->WrongVisits(), 0);
            TestEqual(FString::Printf(TEXT("[%d callers] loop %d: outputs unlike the serial loop's"), Callers, Index), Record->WrongOutputs(), 0);
            TestEqual(FString::Printf(TEXT("[%d callers] loop %d: the path"), Callers, Index), FString(PathName(Record->Path)), FString(PathName(EPath::PluginThreads)));
            TestEqual(FString::Printf(TEXT("[%d callers] loop %d: threads that are not RS's"), Callers, Index), Record->NonRsThreads(), FString());
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// A busy loop pool slows a loop but never stops it
// ----------------------------------------------------------------------------
//
// Frame H's loop holds both loop pool threads (each waits, without a bound, in a range of H's). Then two, and four,
// other owners' frames loop while H holds them: their ranges handed to the pool cannot start, so each caller must run
// all of its own ranges. A pool whose caller waited for a range no thread had started would hang their Flush: the
// watchdog then lets H's ranges go after SafetySeconds and the test fails instead of hanging.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopBusyPoolTest,
    "RealisticSensors.Core.PixelLoop.BusyPoolCallersRunOwnRanges", TestFlags)

bool FRSPixelLoopBusyPoolTest::RunTest(const FString& Parameters)
{
    constexpr int32 LoopThreads = 2;
    for (const int32 Callers : { 2, 4 })
    {
        FScopedPoolThreads Pools(Callers + 1, LoopThreads);
        if (!Pools.IsRegistered()) { AddError(TEXT("rs.FrameWorker.Threads or rs.PixelLoop.Threads is not registered")); return false; }

        FPoolHoldRef Hold = MakeShared<FPoolHold, ESPMode::ThreadSafe>();
        Hold->Wanted = LoopThreads;
        FRSFrameWorkerGateRef InFlush = MakeGate();
        FRSFrameWorkerGateRef FlushReturned = MakeGate();
        TFuture<bool> Unhang = OpenIfCallHangs(Hold->Release, InFlush, FlushReturned);
        ON_SCOPE_EXIT { FlushReturned->Open(); InFlush->Open(); Hold->Release->Open(); Unhang.Get(); };

        FWorker HolderWorker;
        FLoopRecordRef Held = MakeRecord(64 * R);
        HolderWorker.Submit(0, [Held, Hold]() { RunHeldLoop(Held, Hold); return int64(0); });
        if (!TestTrue(FString::Printf(TEXT("[%d callers] precondition: both loop pool threads are held in H's loop"), Callers),
            WaitFor([&Hold]() { return Hold->Held.load() >= LoopThreads; }, SafetySeconds)))
        {
            return false;
        }

        TArray<TUniquePtr<FWorker>> Workers;
        TArray<FLoopRecordRef> Records;
        for (int32 Index = 0; Index < Callers; ++Index)
        {
            FLoopRecordRef Record = Records.Add_GetRef(MakeRecord(16 * R + 7));
            SubmitLoop(*Workers.Add_GetRef(MakeUnique<FWorker>()), Index + 1, Record);
        }
        InFlush->Open();
        for (TUniquePtr<FWorker>& Worker : Workers) { Worker->Flush([](int64, int64&&) {}); }
        FlushReturned->Open();
        TestTrue(FString::Printf(TEXT("[%d callers] their loops finished by themselves (the watchdog did not let H's ranges go)"), Callers), Unhang.Get());
        TestFalse(FString::Printf(TEXT("[%d callers] while H's loop was still held"), Callers), Held->bDone.load());
        for (int32 Index = 0; Index < Callers; ++Index)
        {
            const FLoopRecordRef& Record = Records[Index];
            TestEqual(FString::Printf(TEXT("[%d callers] loop %d: indices not visited exactly once"), Callers, Index), Record->WrongVisits(), 0);
            TestEqual(FString::Printf(TEXT("[%d callers] loop %d: outputs unlike the serial loop's"), Callers, Index), Record->WrongOutputs(), 0);
            TestEqual(FString::Printf(TEXT("[%d callers] loop %d: pixels run by a thread other than its caller"), Callers, Index), Record->PixelsOffCaller(), 0);
        }

        Hold->Release->Open();
        HolderWorker.Flush([](int64, int64&&) {});
        TestTrue(FString::Printf(TEXT("[%d callers] H's loop finished once let go"), Callers), Held->bDone.load());
        TestEqual(FString::Printf(TEXT("[%d callers] H's loop: indices not visited exactly once"), Callers), Held->WrongVisits(), 0);
        TestEqual(FString::Printf(TEXT("[%d callers] H's loop: threads that are not RS's"), Callers), Held->NonRsThreads(), FString());
    }
    return true;
}

// ----------------------------------------------------------------------------
// Outside a frame's compute: the engine's path
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopEnginePathTest,
    "RealisticSensors.Core.PixelLoop.EnginePathOutsideCompute", TestFlags)

bool FRSPixelLoopEnginePathTest::RunTest(const FString& Parameters)
{
    FScopedPoolThreads Pools(1, 2);
    if (!Pools.IsRegistered()) { AddError(TEXT("rs.FrameWorker.Threads or rs.PixelLoop.Threads is not registered")); return false; }

    // Inside a compute first, so the pools exist while the other loops run.
    FLoopRecordRef InCompute = MakeRecord(8 * R);
    FWorker Worker;
    SubmitLoop(Worker, 1, InCompute);
    Worker.Flush([](int64, int64&&) {});
    TestEqual(TEXT("inside a frame's compute: RS's path"), FString(PathName(InCompute->Path)), FString(PathName(EPath::PluginThreads)));

    FLoopRecordRef OnGame = MakeRecord(8 * R);
    OnGame->Run();
    TestEqual(TEXT("on the game thread: the engine's path"), FString(PathName(OnGame->Path)), FString(PathName(EPath::Engine)));
    TestEqual(TEXT("on the game thread: every index once"), OnGame->WrongVisits(), 0);

    FLoopRecordRef OnThread = MakeRecord(8 * R);
    Async(EAsyncExecution::Thread, [OnThread]() { OnThread->Run(); }).Get();
    TestEqual(TEXT("on a plain thread: the engine's path"), FString(PathName(OnThread->Path)), FString(PathName(EPath::Engine)));
    TestEqual(TEXT("on a plain thread: every index once"), OnThread->WrongVisits(), 0);
    return true;
}

// ----------------------------------------------------------------------------
// A frame computed inline takes the engine's path
// ----------------------------------------------------------------------------
//
// A one-thread frame worker pool: owner A's frame holds the thread, owner B's frame (a loop) is pool work never
// started. The shutdown computes B on the game thread (FRunNext::Abandon): not inside a frame's compute on the pool, so
// B's loop takes the engine's path. A frame submitted after the shutdown is computed inline by its submitter: the
// engine's path. After StartupPool a frame takes RS's path again.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopInlineComputeTest,
    "RealisticSensors.Core.PixelLoop.InlineComputeTakesEnginePath", TestFlags)

bool FRSPixelLoopInlineComputeTest::RunTest(const FString& Parameters)
{
    FScopedPoolThreads Pools(1, 2);
    if (!Pools.IsRegistered()) { AddError(TEXT("rs.FrameWorker.Threads or rs.PixelLoop.Threads is not registered")); return false; }

    FWorker A;
    FWorker B;
    FRSFrameWorkerGateRef AStarted = MakeGate();
    FRSFrameWorkerGateRef ARelease = MakeGate();
    ON_SCOPE_EXIT { ARelease->Open(); };
    A.Submit(1, [AStarted, ARelease]() { AStarted->Open(); ARelease->WaitUnbounded(); return int64(1); });
    if (!TestTrue(TEXT("A's frame holds the pool's one thread"), AStarted->Wait(SafetySeconds))) { return false; }
    TestEqual(TEXT("precondition: the loop pool exists"), RS::PixelLoop::GetLoopPoolThreadCount(), 2);

    FLoopRecordRef Abandoned = MakeRecord(8 * R);
    SubmitLoop(B, 1, Abandoned);
    TFuture<bool> Releaser = Async(EAsyncExecution::Thread, [Abandoned, ARelease]()
    {
        const bool bRan = WaitFor([&Abandoned]() { return Abandoned->bDone.load(); }, SafetySeconds);
        ARelease->Open();
        return bRan;
    });
    const uint32 GameThread = FPlatformTLS::GetCurrentThreadId();
    FSensorFrameWorker::ShutdownPool();
    TestTrue(TEXT("the shutdown computed B's never-started frame"), Releaser.Get());
    TestEqual(TEXT("on the game thread"), Abandoned->CallerThread, GameThread);
    TestEqual(TEXT("a frame the shutdown computes: the engine's path"), FString(PathName(Abandoned->Path)), FString(PathName(EPath::Engine)));
    TestEqual(TEXT("its indices each once"), Abandoned->WrongVisits(), 0);
    TestEqual(TEXT("both pools are gone"), RS::PixelLoop::GetLoopPoolThreadCount() + FSensorFrameWorker::GetPoolThreadCount(), 0);
    A.Flush([](int64, int64&&) {});
    B.Flush([](int64, int64&&) {});

    FLoopRecordRef Inline = MakeRecord(8 * R);
    SubmitLoop(A, 2, Inline);
    TestTrue(TEXT("after the shutdown a frame is computed before Submit returns"), Inline->bDone.load());
    TestEqual(TEXT("by its submitter"), Inline->CallerThread, GameThread);
    TestEqual(TEXT("an inline compute: the engine's path"), FString(PathName(Inline->Path)), FString(PathName(EPath::Engine)));
    TestEqual(TEXT("its indices each once"), Inline->WrongVisits(), 0);
    A.Flush([](int64, int64&&) {});

    FSensorFrameWorker::StartupPool();
    FLoopRecordRef Again = MakeRecord(8 * R);
    SubmitLoop(A, 3, Again);
    A.Flush([](int64, int64&&) {});
    TestEqual(TEXT("after StartupPool: RS's path again"), FString(PathName(Again->Path)), FString(PathName(EPath::PluginThreads)));
    TestEqual(TEXT("its indices each once"), Again->WrongVisits(), 0);
    return true;
}

// ----------------------------------------------------------------------------
// The loop pool is made, destroyed and made again with the frame worker pool
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopPoolLifetimeTest,
    "RealisticSensors.Core.PixelLoop.PoolRecreatedWithLoopsRun", TestFlags)

bool FRSPixelLoopPoolLifetimeTest::RunTest(const FString& Parameters)
{
    FScopedPoolThreads Pools(2, 3);
    if (!Pools.IsRegistered()) { AddError(TEXT("rs.FrameWorker.Threads or rs.PixelLoop.Threads is not registered")); return false; }
    TestEqual(TEXT("no loop pool before the first frame"), RS::PixelLoop::GetLoopPoolThreadCount(), 0);

    FWorker Worker;
    FLoopRecordRef First = MakeRecord(8 * R);
    SubmitLoop(Worker, 1, First);
    Worker.Flush([](int64, int64&&) {});
    TestEqual(TEXT("made with the frame worker pool"), FSensorFrameWorker::GetPoolThreadCount(), 2);
    TestEqual(TEXT("sized by rs.PixelLoop.Threads"), RS::PixelLoop::GetLoopPoolThreadCount(), 3);
    TestEqual(TEXT("the first loop: RS's path"), FString(PathName(First->Path)), FString(PathName(EPath::PluginThreads)));
    TestEqual(TEXT("the first loop: every index once"), First->WrongVisits(), 0);

    AddExpectedMessagePlain(TEXT("AFTER the loop pool was created"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    Pools.Loop.Set(6);
    TestEqual(TEXT("a later change is ignored"), RS::PixelLoop::GetLoopPoolThreadCount(), 3);

    FRSFrameWorkerTestAccess::RecreatePool();
    TestEqual(TEXT("destroyed with the frame worker pool"), RS::PixelLoop::GetLoopPoolThreadCount(), 0);
    Pools.Loop.Set(5);   // no pool: silent
    FLoopRecordRef Second = MakeRecord(8 * R);
    SubmitLoop(Worker, 2, Second);
    Worker.Flush([](int64, int64&&) {});
    TestEqual(TEXT("made again with the new size"), RS::PixelLoop::GetLoopPoolThreadCount(), 5);
    TestEqual(TEXT("the second loop: RS's path"), FString(PathName(Second->Path)), FString(PathName(EPath::PluginThreads)));
    TestEqual(TEXT("the second loop: every index once"), Second->WrongVisits(), 0);
    TestEqual(TEXT("the second loop: threads that are not RS's"), Second->NonRsThreads(), FString());

    FSensorFrameWorker::ShutdownPool();
    TestEqual(TEXT("the module's shutdown destroys it"), RS::PixelLoop::GetLoopPoolThreadCount(), 0);
    FSensorFrameWorker::StartupPool();
    FLoopRecordRef Third = MakeRecord(8 * R);
    SubmitLoop(Worker, 3, Third);
    Worker.Flush([](int64, int64&&) {});
    TestEqual(TEXT("startup: made again"), RS::PixelLoop::GetLoopPoolThreadCount(), 5);
    TestEqual(TEXT("the third loop: every index once"), Third->WrongVisits(), 0);
    TestEqual(TEXT("the third loop: outputs unlike the serial loop's"), Third->WrongOutputs(), 0);
    return true;
}

// ----------------------------------------------------------------------------
// The owner destroyed while its frame's loop runs
// ----------------------------------------------------------------------------
//
// A frame's loop holds a loop pool thread (one of its ranges waits for a gate, without a bound). Its worker is
// destroyed, as a sensor's is with its owner: the destruction does not wait (a watchdog lets the range go if it has not
// returned SafetySeconds after it began, and the test fails); the loop finishes once let go, every index once, and the
// frame's result, which no one can take, is freed on the frame worker thread that computed it.

namespace
{
    /** A frame's result that records the thread it was freed on, then opens Freed. */
    struct FThreadFreedProbe
    {
        struct FWhere
        {
            FRSFrameWorkerGateRef Freed = MakeGate();
            std::atomic<uint32> ThreadId{0};
        };

        FThreadFreedProbe() = default;
        explicit FThreadFreedProbe(const TSharedRef<FWhere, ESPMode::ThreadSafe>& InWhere) : Where(InWhere) {}
        FThreadFreedProbe(FThreadFreedProbe&&) = default;
        FThreadFreedProbe& operator=(FThreadFreedProbe&&) = default;
        FThreadFreedProbe(const FThreadFreedProbe&) = delete;
        FThreadFreedProbe& operator=(const FThreadFreedProbe&) = delete;

        ~FThreadFreedProbe()
        {
            if (Where.IsValid())
            {
                Where->ThreadId = FPlatformTLS::GetCurrentThreadId();
                Where->Freed->Open();
            }
        }

        TSharedPtr<FWhere, ESPMode::ThreadSafe> Where;
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopOwnerDestroyedTest,
    "RealisticSensors.Core.PixelLoop.LoopFinishesAfterOwnerDestroyed", TestFlags)

bool FRSPixelLoopOwnerDestroyedTest::RunTest(const FString& Parameters)
{
    FScopedPoolThreads Pools(2, 2);
    if (!Pools.IsRegistered()) { AddError(TEXT("rs.FrameWorker.Threads or rs.PixelLoop.Threads is not registered")); return false; }

    FPoolHoldRef Hold = MakeShared<FPoolHold, ESPMode::ThreadSafe>();
    Hold->Wanted = 1;
    FRSFrameWorkerGateRef InDestroy = MakeGate();
    FRSFrameWorkerGateRef DestroyReturned = MakeGate();
    TFuture<bool> Unhang = OpenIfCallHangs(Hold->Release, InDestroy, DestroyReturned);
    ON_SCOPE_EXIT { DestroyReturned->Open(); InDestroy->Open(); Hold->Release->Open(); Unhang.Get(); };

    TSharedRef<FThreadFreedProbe::FWhere, ESPMode::ThreadSafe> Where = MakeShared<FThreadFreedProbe::FWhere, ESPMode::ThreadSafe>();
    TSharedRef<std::atomic<uint32>, ESPMode::ThreadSafe> ComputedOn = MakeShared<std::atomic<uint32>, ESPMode::ThreadSafe>(0);
    FLoopRecordRef Record = MakeRecord(64 * R);
    TUniquePtr<TSensorFrameWorker<FThreadFreedProbe>> Worker = MakeUnique<TSensorFrameWorker<FThreadFreedProbe>>();
    Worker->Submit(1, [Record, Hold, Where, ComputedOn]()
    {
        *ComputedOn = FPlatformTLS::GetCurrentThreadId();
        RunHeldLoop(Record, Hold);
        return FThreadFreedProbe(Where);
    });
    if (!TestTrue(TEXT("precondition: a loop pool thread is held in the frame's loop"),
        WaitFor([&Hold]() { return Hold->Held.load() >= 1; }, SafetySeconds)))
    {
        return false;
    }

    InDestroy->Open();
    Worker.Reset();
    DestroyReturned->Open();
    TestTrue(TEXT("the destruction returned by itself (the watchdog did not let the range go)"), Unhang.Get());
    TestFalse(TEXT("it did not wait for the loop"), Record->bDone.load());
    TestFalse(TEXT("the result is not freed yet"), Where->Freed->IsOpen());

    Hold->Release->Open();
    TestTrue(TEXT("the frame finished and its result was freed"), Where->Freed->Wait(SafetySeconds));
    TestTrue(TEXT("the loop ran to its end"), Record->bDone.load());
    TestEqual(TEXT("every index once"), Record->WrongVisits(), 0);
    TestEqual(TEXT("outputs the serial loop's"), Record->WrongOutputs(), 0);
    TestEqual(TEXT("freed on the frame worker thread that computed it"), Where->ThreadId.load(), ComputedOn->load());
    TestTrue(FString::Printf(TEXT("a frame worker pool thread (ran on '%s')"), *ThreadName(ComputedOn->load())),
        ThreadName(ComputedOn->load()).StartsWith(TEXT("RsFrameWorkerPool")));
    return true;
}

// ----------------------------------------------------------------------------
// The sizing table
// ----------------------------------------------------------------------------
//
// rs.FrameWorker.Threads 0 and rs.PixelLoop.Threads 0 size both pools by AutomaticThreadCounts, from the logical core
// count only (Core.FrameWorker.DefaultIsAutomatic checks the pools this machine makes). A table changed without this
// test failing is a rule changed without its runs.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPixelLoopAutomaticCountsTest,
    "RealisticSensors.Core.PixelLoop.AutomaticThreadCounts", TestFlags)

bool FRSPixelLoopAutomaticCountsTest::RunTest(const FString& Parameters)
{
    struct FRow { int32 Cores; int32 Frame; int32 Loop; };
    const FRow Table[] = {
        {0, 1, 2}, {1, 1, 2}, {2, 1, 2}, {4, 1, 2}, {8, 1, 2}, {15, 1, 2},
        {16, 2, 4}, {32, 2, 4}, {64, 2, 4}, {127, 2, 4},
        {128, 4, 8}, {256, 4, 8},
    };
    for (const FRow& Row : Table)
    {
        const RS::PixelLoop::FThreadCounts Got = RS::PixelLoop::AutomaticThreadCounts(Row.Cores);
        TestEqual(FString::Printf(TEXT("%d cores: frame worker threads"), Row.Cores), Got.FrameThreads, Row.Frame);
        TestEqual(FString::Printf(TEXT("%d cores: loop pool threads"), Row.Cores), Got.LoopThreads, Row.Loop);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
