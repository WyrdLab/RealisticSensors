// TSensorFrameWorker (Core/SensorFrameWorker.h): the stage that computes a sensor's frames off the game
// thread (perf 3d, step 3), tested alone, with no sensor on it.
//
// PURPOSE
// A sensor submits each frame's computing to its worker and collects the finished results on a later
// tick. The worker must keep one owner's frames one at a time and in order, run different owners in
// parallel, hand results back in submission order on the game thread, slow the submitter at its cap
// rather than lose a frame, and survive a cancel or its owner's death with frames in flight. These
// tests force each timing with gates (events) inside the compute functions:
//
//   Core.FrameWorker.CollectsInSubmissionOrder  five frames whose gates open last-first are computed and
//                                               collected first-first, each with its own result
//   Core.FrameWorker.OneOwnerNeverOverlaps      an owner's frame 1 waits for its frame 2 to open a gate:
//                                               frame 2 does not start until frame 1 has finished
//   Core.FrameWorker.OwnersRunInParallel        owner A's frame waits for a gate only owner B's frame
//                                               opens: B runs while A waits
//   Core.FrameWorker.CollectStopsAtUnfinished   Collect delivers the finished front, stops at the frame
//                                               mid-run without waiting for it, and a later Collect resumes
//   Core.FrameWorker.CapWaitsForOldest          at the cap a submit is refused; WaitForOldest blocks the
//                                               game thread until the oldest finishes, delivers it and is
//                                               counted; nothing is lost
//   Core.FrameWorker.FlushDeliversAll           Flush with a slow first frame waits for it and delivers
//                                               every frame in order; it is not a cap wait
//   Core.FrameWorker.CancelDiscardsInFlight     Cancel with a frame mid-run and two queued: the queued ones
//                                               never run, the mid-run result is never delivered, the worker
//                                               takes new frames; a Cancel inside a delivery stops it
//   Core.FrameWorker.OwnerDestroyedMidFlight    the owner (a UObject) garbage-collected with a frame mid-run
//                                               and two queued: no wait, the queued ones are freed unrun,
//                                               the mid-run frame completes and its result is freed
//   Core.FrameWorker.NoStarvationAcrossOwners   five owners on a two-thread pool, one owner's frame held
//                                               mid-run with more queued behind it: the other four keep
//                                               being computed
//   Core.FrameWorker.PoolCreatedOnceFromCVar    one pool for every worker, created by the first submit with
//                                               rs.FrameWorker.Threads threads, its own threads; a later
//                                               change is ignored with a Warning
//   Core.FrameWorker.DefaultIsAutomatic         with rs.FrameWorker.Threads 0 and rs.PixelLoop.Threads 0 (the
//                                               defaults) the frame worker pool and the loop pool have the sizes
//                                               RS::PixelLoop::AutomaticThreadCounts gives this machine's logical
//                                               core count (RS ADR-0049 decision 5, amended 2026-11-15)
//   Core.FrameWorker.PoolShutdownComputesInline the module's pool shutdown computes the frames it never
//                                               started; afterwards a frame is computed by its submitter
//   Core.FrameWorker.NestedDeliveryRefused      a Collect, a WaitForOldest and a Flush made from inside a
//                                               delivery are each refused with an Error and deliver nothing;
//                                               the outer delivery goes on in order
//   Core.FrameWorker.OwnerDestroyedInDelivery   the worker destroyed from inside a delivery of a Collect, of a
//                                               WaitForOldest and of a Flush: no crash, the rest of that call
//                                               is not delivered
//   Core.FrameWorker.SubmitInDelivery           a frame submitted from inside a delivery is taken: a Flush
//                                               delivers it after what was in flight, a Collect leaves it for
//                                               a later call, and after a Cancel in a Flush's delivery the
//                                               Flush stops and the frame stays in flight
//   Core.FrameWorker.StaleWakeIsChecked         with the finished-frame signal left set by a late signal, the
//                                               next WaitForOldest still blocks until its oldest frame has
//                                               really finished
//   Core.FrameWorker.OneAtATimeAcrossCancel     a frame submitted after a Cancel does not start while the
//                                               cancelled frame is still mid-run, and runs once it finishes
//
// NOTE: the time bounds here never decide a correct worker's verdict, whatever the game thread does in
// between (a slow full GC). A frame a verdict depends on HOLDING waits for its gate without a bound; the
// test, or its scope's exit, opens it. SafetySeconds bounds only what a broken worker would make wait for
// ever: OpenIfCallHangs frees a held frame only when ONE call a broken worker would block in (a Collect, a
// garbage collection, a Flush) has not returned SafetySeconds after the game thread entered it, never
// counting the time before that call; OpenWhenGameThreadWaits gives up SafetySeconds after the game thread
// entered the waiting call; and the test thread's own waits for a gate a correct worker opens at once (a
// frame starting) give up after it. NegativeSeconds is how long a gate that must NOT open is watched
// (OneOwnerNeverOverlaps, OneAtATimeAcrossCancel): a correct worker never opens it, so the verdict does not
// depend on the bound either.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Core.FrameWorker;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestFrameWorkerOwner.h"
#include "Async/Async.h"
#include "Core/PixelParallel.h"
#include "Core/SensorFrameWorker.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTLS.h"
#include "HAL/ThreadManager.h"
#include "Misc/ScopeExit.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/Package.h"
#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr double SafetySeconds = 10.0;
    constexpr double NegativeSeconds = 0.25;

    FRSFrameWorkerGateRef MakeGate() { return MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>(); }

    /** A list any thread appends to. */
    struct FLog
    {
        FCriticalSection Lock;
        TArray<int64> Entries;

        void Add(int64 Value) { FScopeLock Guard(&Lock); Entries.Add(Value); }
        TArray<int64> Get() { FScopeLock Guard(&Lock); return Entries; }
    };
    using FLogRef = TSharedRef<FLog, ESPMode::ThreadSafe>;
    FLogRef MakeLog() { return MakeShared<FLog, ESPMode::ThreadSafe>(); }

    using FFlag = TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe>;
    FFlag MakeFlag() { return MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false); }

    using FWorker = TSensorFrameWorker<int64>;

    /** What a worker delivered, in delivery order. */
    struct FDelivered
    {
        TArray<int64> Keys;
        TArray<int64> Values;

        /** The Deliver callback: pass the object itself (a TFunctionRef binds to it). */
        void operator()(int64 Key, int64&& Value) { Keys.Add(Key); Values.Add(Value); }
    };

    /** "1,2,3": an array as the test reports it. */
    FString Str(const TArray<int64>& Values)
    {
        return FString::JoinBy(Values, TEXT(","), [](int64 Value) { return LexToString(Value); });
    }

    /** A frame that opens Started, then waits for Release, without a bound: while it is held, every frame
     *  before it in its owner has finished (one at a time, in order) and none after it has started. The
     *  test opens Release; the barrier opens it too when it goes out of scope, so a test that returns
     *  early never leaves a pool thread waiting. */
    struct FBarrierFrame
    {
        FRSFrameWorkerGateRef Started = MakeGate();
        FRSFrameWorkerGateRef Release = MakeGate();

        ~FBarrierFrame() { Release->Open(); }

        bool Submit(FWorker& Worker, int64 Key)
        {
            return Worker.Submit(Key, [Started = Started, Release = Release, Key]()
            {
                Started->Open();
                Release->WaitUnbounded();
                return Key;
            });
        }
    };

    /** Opens Gate from another thread once the game thread is blocked in Worker. It starts watching when
     *  Entered opens (the test opens it right before the waiting call) and gives up SafetySeconds after
     *  that, opening Gate anyway, so a broken worker that never waits fails instead of hanging. Get() is
     *  true when it saw the wait. */
    TFuture<bool> OpenWhenGameThreadWaits(const FSensorFrameWorker& Worker, const FRSFrameWorkerGateRef& Gate,
        const FRSFrameWorkerGateRef& Entered)
    {
        const FSensorFrameWorker* WorkerPtr = &Worker;
        return Async(EAsyncExecution::Thread, [WorkerPtr, Gate, Entered]()
        {
            Entered->WaitUnbounded();
            const double GiveUp = FPlatformTime::Seconds() + SafetySeconds;
            bool bSaw = false;
            while (!(bSaw = FRSFrameWorkerTestAccess::IsGameThreadWaiting(*WorkerPtr)) && FPlatformTime::Seconds() < GiveUp)
            {
                FPlatformProcess::Sleep(0.001f);   // polls a condition; the condition is the mechanism
            }
            Gate->Open();
            return bSaw;
        });
    }

    /** Frees a frame a BROKEN worker would leave the game thread waiting on for ever: once Entered opens
     *  (the game thread is about to make the one call a broken worker blocks in), it waits SafetySeconds
     *  for Returned (the test opens it when that call returns) and opens Gate only if the call has not
     *  returned by then. The bound runs over that call alone, never over the time before it, so a stall
     *  of the game thread anywhere else cannot open Gate under a correct worker. Get() is true when it did
     *  NOT have to open Gate. The test opens all three at its scope's exit. */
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

    /**
     * Sets rs.FrameWorker.Threads with no pool alive (the next submit creates one of that size), and puts
     * the variable and the pool back as found.
     */
    struct FScopedFrameWorkerThreads
    {
        IConsoleVariable* const Threads = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.FrameWorker.Threads"));
        const int32 SavedValue = Threads ? Threads->GetInt() : 0;
        const EConsoleVariableFlags SavedSetBy =
            Threads ? static_cast<EConsoleVariableFlags>(Threads->GetFlags() & ECVF_SetByMask) : ECVF_SetByConstructor;
        bool bRestored = false;

        explicit FScopedFrameWorkerThreads(int32 Count)
        {
            FRSFrameWorkerTestAccess::RecreatePool();   // no pool: setting the variable is silent
            if (Threads) { Threads->Set(Count, ECVF_SetByCode); }
        }

        void Restore()
        {
            if (bRestored) { return; }
            bRestored = true;
            FRSFrameWorkerTestAccess::RecreatePool();
            if (Threads)
            {
                Threads->Unset(ECVF_SetByCode);
                if (Threads->GetInt() != SavedValue)
                {
                    Threads->Set(SavedValue, ECVF_SetByCode);
                }
                Threads->ClearFlags(ECVF_SetByMask);
                Threads->SetFlags(SavedSetBy);
            }
        }

        bool IsRestored() const
        {
            return Threads && Threads->GetInt() == SavedValue
                && static_cast<EConsoleVariableFlags>(Threads->GetFlags() & ECVF_SetByMask) == SavedSetBy;
        }

        ~FScopedFrameWorkerThreads() { Restore(); }
    };

    FString ThisThreadName()
    {
        return FThreadManager::GetThreadName(FPlatformTLS::GetCurrentThreadId());
    }
}

// ----------------------------------------------------------------------------
// Results come back in submission order
// ----------------------------------------------------------------------------
//
// Frames 1-5 each wait for their own gate; the test opens the gates 5, 4, 3, 2, 1. A worker that ran an
// owner's frames side by side, or picked a later frame first, would finish them last-first; this one
// computes them 1-5 and hands them back 1-5 with their own results. Frame 6 is a barrier: once it has
// started, 1-5 have all finished.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerOrderTest,
    "RealisticSensors.Core.FrameWorker.CollectsInSubmissionOrder", TestFlags)

bool FRSFrameWorkerOrderTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(4);
    FWorker Worker;
    FLogRef RunOrder = MakeLog();
    TArray<FRSFrameWorkerGateRef> Gates;
    for (int64 Key = 1; Key <= 5; ++Key)
    {
        FRSFrameWorkerGateRef Gate = Gates.Add_GetRef(MakeGate());
        TestTrue(TEXT("frame submitted"), Worker.Submit(Key, [Gate, RunOrder, Key]()
        {
            Gate->Wait(SafetySeconds);
            RunOrder->Add(Key);
            return Key * 10;
        }));
    }
    FBarrierFrame Six;
    TestTrue(TEXT("barrier submitted"), Six.Submit(Worker, 6));

    for (int32 Index = Gates.Num() - 1; Index >= 0; --Index)
    {
        Gates[Index]->Open();
    }
    if (!TestTrue(TEXT("frames 1-5 finished (frame 6 started)"), Six.Started->Wait(SafetySeconds))) { Six.Release->Open(); Worker.Flush([](int64, int64&&) {}); return false; }

    FDelivered Got;
    Worker.Collect(Got);
    TestEqual(TEXT("computed in submission order"), Str(RunOrder->Get()), Str(TArray<int64>({1, 2, 3, 4, 5})));
    TestEqual(TEXT("delivered in submission order"), Str(Got.Keys), Str(TArray<int64>({1, 2, 3, 4, 5})));
    TestEqual(TEXT("each with its own result"), Str(Got.Values), Str(TArray<int64>({10, 20, 30, 40, 50})));
    TestEqual(TEXT("the barrier is still in flight"), Worker.NumInFlight(), 1);

    Six.Release->Open();
    FDelivered Rest;
    Worker.Flush(Rest);
    TestEqual(TEXT("then the barrier"), Str(Rest.Keys), Str(TArray<int64>({6})));
    return true;
}

// ----------------------------------------------------------------------------
// One owner's frames never overlap
// ----------------------------------------------------------------------------
//
// Frame 1 waits for a gate that only frame 2 opens. Frame 2 must not start until frame 1 has finished, so
// frame 1's wait runs out (NegativeSeconds) unanswered, and frame 2 starts after it. Frames 3-8 count how
// many of the owner's frames are running at once: never more than one. Four pool threads are idle for a
// broken worker to use.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerNoOverlapTest,
    "RealisticSensors.Core.FrameWorker.OneOwnerNeverOverlaps", TestFlags)

bool FRSFrameWorkerNoOverlapTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(4);
    FWorker Worker;
    FRSFrameWorkerGateRef OpenedByTwo = MakeGate();
    FFlag OneWasAnswered = MakeFlag();
    FFlag TwoStartedWhileOneRan = MakeFlag();
    FFlag OneRunning = MakeFlag();
    TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> Active = MakeShared<std::atomic<int32>, ESPMode::ThreadSafe>(0);
    FFlag Overlapped = MakeFlag();

    Worker.Submit(1, [OpenedByTwo, OneWasAnswered, OneRunning]()
    {
        *OneRunning = true;
        *OneWasAnswered = OpenedByTwo->Wait(NegativeSeconds);
        *OneRunning = false;
        return int64(1);
    });
    Worker.Submit(2, [OpenedByTwo, TwoStartedWhileOneRan, OneRunning]()
    {
        *TwoStartedWhileOneRan = OneRunning->load();
        OpenedByTwo->Open();
        return int64(2);
    });
    for (int64 Key = 3; Key <= 8; ++Key)
    {
        Worker.Submit(Key, [Active, Overlapped, Key]()
        {
            if (++*Active > 1) { *Overlapped = true; }
            int64 Sum = 0;
            for (int32 i = 0; i < 200000; ++i) { Sum += i ^ Key; }   // some work to overlap with
            --*Active;
            return Sum == -1 ? int64(-1) : Key;
        });
    }

    FDelivered Got;
    Worker.Flush(Got);
    TestFalse(TEXT("frame 2 did not start while frame 1 ran (frame 1's wait went unanswered)"), OneWasAnswered->load());
    TestFalse(TEXT("frame 2 saw frame 1 finished"), TwoStartedWhileOneRan->load());
    TestFalse(TEXT("frames 3-8 never ran two at once"), Overlapped->load());
    TestEqual(TEXT("all eight delivered in order"), Str(Got.Keys), Str(TArray<int64>({1, 2, 3, 4, 5, 6, 7, 8})));
    return true;
}

// ----------------------------------------------------------------------------
// Different owners run in parallel
// ----------------------------------------------------------------------------
//
// Owner A's frame starts, then waits for a gate only owner B's frame opens. B's frame is submitted only
// after A's has started, so it can open the gate only by running while A's frame waits. A broken worker that
// ran B's frame only after A's would leave B's Flush waiting for ever: the watchdog frees A's frame then, and
// A's frame sees B never ran.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerParallelTest,
    "RealisticSensors.Core.FrameWorker.OwnersRunInParallel", TestFlags)

bool FRSFrameWorkerParallelTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker A;
    FWorker B;
    FRSFrameWorkerGateRef AStarted = MakeGate();
    FRSFrameWorkerGateRef OpenedByB = MakeGate();
    FFlag BRan = MakeFlag();
    FFlag AWasReleasedByB = MakeFlag();
    FRSFrameWorkerGateRef InFlush = MakeGate();
    FRSFrameWorkerGateRef FlushReturned = MakeGate();
    TFuture<bool> Unhang = OpenIfCallHangs(OpenedByB, InFlush, FlushReturned);
    ON_SCOPE_EXIT { FlushReturned->Open(); InFlush->Open(); OpenedByB->Open(); Unhang.Get(); };

    A.Submit(1, [AStarted, OpenedByB, BRan, AWasReleasedByB]()
    {
        AStarted->Open();
        OpenedByB->WaitUnbounded();
        *AWasReleasedByB = BRan->load();
        return int64(1);
    });
    if (!TestTrue(TEXT("A's frame started"), AStarted->Wait(SafetySeconds))) { return false; }
    B.Submit(1, [OpenedByB, BRan]() { *BRan = true; OpenedByB->Open(); return int64(1); });

    FDelivered GotA, GotB;
    InFlush->Open();
    B.Flush(GotB);
    FlushReturned->Open();
    A.Flush(GotA);
    TestTrue(TEXT("B's Flush returned by itself (the watchdog did not free A's frame)"), Unhang.Get());
    TestTrue(TEXT("B's frame ran while A's waited (it opened A's gate)"), AWasReleasedByB->load());
    TestEqual(TEXT("A's frame delivered"), Str(GotA.Keys), Str(TArray<int64>({1})));
    TestEqual(TEXT("B's frame delivered"), Str(GotB.Keys), Str(TArray<int64>({1})));
    return true;
}

// ----------------------------------------------------------------------------
// Collect stops at the first unfinished frame and resumes later
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerCollectStopsTest,
    "RealisticSensors.Core.FrameWorker.CollectStopsAtUnfinished", TestFlags)

bool FRSFrameWorkerCollectStopsTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker Worker;
    FFlag TwoFinished = MakeFlag();
    FRSFrameWorkerGateRef TwoStarted = MakeGate();
    FRSFrameWorkerGateRef TwoRelease = MakeGate();
    FRSFrameWorkerGateRef InCollect = MakeGate();
    FRSFrameWorkerGateRef CollectReturned = MakeGate();
    TFuture<bool> Unhang = OpenIfCallHangs(TwoRelease, InCollect, CollectReturned);
    ON_SCOPE_EXIT { CollectReturned->Open(); InCollect->Open(); TwoRelease->Open(); Unhang.Get(); };

    Worker.Submit(1, []() { return int64(1); });
    Worker.Submit(2, [TwoStarted, TwoRelease, TwoFinished]()
    {
        TwoStarted->Open();
        TwoRelease->WaitUnbounded();
        *TwoFinished = true;
        return int64(2);
    });
    Worker.Submit(3, []() { return int64(3); });
    FBarrierFrame Four;
    Four.Submit(Worker, 4);
    if (!TestTrue(TEXT("frame 1 finished (frame 2 started)"), TwoStarted->Wait(SafetySeconds))) { return false; }

    FDelivered First;
    InCollect->Open();
    Worker.Collect(First);
    CollectReturned->Open();
    TestTrue(TEXT("the Collect returned by itself (the watchdog did not free frame 2)"), Unhang.Get());
    TestEqual(TEXT("the first Collect delivers the finished front only"), Str(First.Keys), Str(TArray<int64>({1})));
    TestFalse(TEXT("and did not wait for the frame mid-run"), TwoFinished->load());
    TestEqual(TEXT("three frames still in flight"), Worker.NumInFlight(), 3);

    TwoRelease->Open();
    if (!TestTrue(TEXT("frames 2 and 3 finished (frame 4 started)"), Four.Started->Wait(SafetySeconds))) { Four.Release->Open(); Worker.Flush([](int64, int64&&) {}); return false; }
    FDelivered Second;
    Worker.Collect(Second);
    TestEqual(TEXT("a later Collect resumes where the first stopped"), Str(Second.Keys), Str(TArray<int64>({2, 3})));

    Four.Release->Open();
    FDelivered Last;
    Worker.Flush(Last);
    TestEqual(TEXT("then the last"), Str(Last.Keys), Str(TArray<int64>({4})));
    return true;
}

// ----------------------------------------------------------------------------
// At the cap the submitter waits for the oldest frame; nothing is lost
// ----------------------------------------------------------------------------
//
// A worker with a cap of 2 holds frame 1 mid-run and frame 2 queued. A third submit is refused (the owner
// must make room). WaitForOldest blocks the game thread; a helper thread opens frame 1's gate only once it
// sees the game thread blocked inside that call, so the wait is real and counted.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerCapTest,
    "RealisticSensors.Core.FrameWorker.CapWaitsForOldest", TestFlags)

bool FRSFrameWorkerCapTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker Worker(/*InMaxInFlight*/ 2);
    FBarrierFrame One;
    One.Submit(Worker, 1);
    Worker.Submit(2, []() { return int64(2); });
    if (!TestTrue(TEXT("frame 1 is running"), One.Started->Wait(SafetySeconds))) { One.Release->Open(); Worker.Flush([](int64, int64&&) {}); return false; }

    TestFalse(TEXT("no room at the cap"), Worker.HasRoom());
    TestEqual(TEXT("two in flight"), Worker.NumInFlight(), 2);
    FFlag RefusedRan = MakeFlag();
    AddExpectedMessagePlain(TEXT("submitted with 2 frame(s) in flight, the cap"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);
    TestFalse(TEXT("a submit at the cap is refused"), Worker.Submit(3, [RefusedRan]() { *RefusedRan = true; return int64(3); }));

    FRSFrameWorkerGateRef InWait = MakeGate();
    TFuture<bool> Opener = OpenWhenGameThreadWaits(Worker, One.Release, InWait);
    FDelivered Got;
    InWait->Open();
    TestTrue(TEXT("WaitForOldest had a frame to wait for"), Worker.WaitForOldest(Got));
    TestTrue(TEXT("the game thread was blocked until frame 1 finished"), Opener.Get());
    TestTrue(TEXT("frame 1 was delivered by the wait"), Got.Keys.Num() >= 1 && Got.Keys[0] == 1);
    TestTrue(TEXT("room again"), Worker.HasRoom());
    TestEqual(TEXT("one wait counted"), Worker.GetWaitStats().Waits, int64(1));
    TestTrue(TEXT("its time counted"), Worker.GetWaitStats().WaitSeconds > 0.0);

    TestTrue(TEXT("the next submit is taken"), Worker.Submit(3, []() { return int64(3); }));
    Worker.Flush(Got);
    TestEqual(TEXT("nothing lost, in order"), Str(Got.Keys), Str(TArray<int64>({1, 2, 3})));
    TestFalse(TEXT("the refused frame was never computed"), RefusedRan->load());
    TestEqual(TEXT("a flush is not a cap wait"), Worker.GetWaitStats().Waits, int64(1));
    return true;
}

// ----------------------------------------------------------------------------
// Flush waits for a slow frame and delivers everything in order
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerFlushTest,
    "RealisticSensors.Core.FrameWorker.FlushDeliversAll", TestFlags)

bool FRSFrameWorkerFlushTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker Worker;
    FBarrierFrame Slow;
    Slow.Submit(Worker, 1);
    for (int64 Key = 2; Key <= 5; ++Key)
    {
        Worker.Submit(Key, [Key]() { return Key * 10; });
    }
    if (!TestTrue(TEXT("frame 1 is running"), Slow.Started->Wait(SafetySeconds))) { Slow.Release->Open(); Worker.Flush([](int64, int64&&) {}); return false; }

    FRSFrameWorkerGateRef InFlush = MakeGate();
    TFuture<bool> Opener = OpenWhenGameThreadWaits(Worker, Slow.Release, InFlush);
    FDelivered Got;
    InFlush->Open();
    Worker.Flush(Got);
    TestTrue(TEXT("Flush blocked until the slow frame finished"), Opener.Get());
    TestEqual(TEXT("every frame delivered, in order"), Str(Got.Keys), Str(TArray<int64>({1, 2, 3, 4, 5})));
    TestEqual(TEXT("with its result"), Str(Got.Values), Str(TArray<int64>({1, 20, 30, 40, 50})));
    TestEqual(TEXT("nothing in flight"), Worker.NumInFlight(), 0);
    TestEqual(TEXT("a flush is not a cap wait"), Worker.GetWaitStats().Waits, int64(0));
    return true;
}

// ----------------------------------------------------------------------------
// Cancel discards what is in flight; the worker is reusable
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerCancelTest,
    "RealisticSensors.Core.FrameWorker.CancelDiscardsInFlight", TestFlags)

bool FRSFrameWorkerCancelTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker Worker;
    FFlag OneCompleted = MakeFlag();
    FFlag TwoRan = MakeFlag();
    FFlag ThreeRan = MakeFlag();
    FRSFrameWorkerGateRef OneStarted = MakeGate();
    FRSFrameWorkerGateRef OneRelease = MakeGate();
    ON_SCOPE_EXIT { OneRelease->Open(); };   // the hold has no bound: every way out of the test opens it

    Worker.Submit(1, [OneStarted, OneRelease, OneCompleted]()
    {
        OneStarted->Open();
        OneRelease->WaitUnbounded();   // held until the test opens it (a bound could trip on a stalled machine)
        *OneCompleted = true;
        return int64(1);
    });
    Worker.Submit(2, [TwoRan]() { *TwoRan = true; return int64(2); });
    Worker.Submit(3, [ThreeRan]() { *ThreeRan = true; return int64(3); });
    if (!TestTrue(TEXT("frame 1 is running"), OneStarted->Wait(SafetySeconds))) { OneRelease->Open(); Worker.Flush([](int64, int64&&) {}); return false; }

    Worker.Cancel();
    TestEqual(TEXT("after Cancel nothing is in flight"), Worker.NumInFlight(), 0);
    TestTrue(TEXT("and there is room"), Worker.HasRoom());
    FDelivered Got;
    Worker.Collect(Got);
    Worker.Flush(Got);
    TestEqual(TEXT("nothing to deliver"), Got.Keys.Num(), 0);

    // Reusable: frame 4 is computed after the cancelled frame 1 has finished (one at a time still
    // holds), so once 4 is delivered every earlier frame that was going to run has run.
    OneRelease->Open();
    TestTrue(TEXT("a frame is taken after Cancel"), Worker.Submit(4, []() { return int64(4); }));
    Worker.Flush(Got);
    TestEqual(TEXT("only the new frame is delivered: never the cancelled mid-run one"), Str(Got.Keys), Str(TArray<int64>({4})));
    TestTrue(TEXT("the frame mid-run completed"), OneCompleted->load());
    TestFalse(TEXT("queued frame 2 never ran"), TwoRan->load());
    TestFalse(TEXT("queued frame 3 never ran"), ThreeRan->load());

    // A Cancel from inside a delivery (a path change found while handing frames out): the rest of that
    // Collect is not delivered.
    for (int64 Key = 5; Key <= 7; ++Key)
    {
        Worker.Submit(Key, [Key]() { return Key; });
    }
    FBarrierFrame Eight;
    Eight.Submit(Worker, 8);
    if (!TestTrue(TEXT("frames 5-7 finished (frame 8 started)"), Eight.Started->Wait(SafetySeconds))) { Eight.Release->Open(); Worker.Flush([](int64, int64&&) {}); return false; }
    TArray<int64> Delivered;
    Worker.Collect([&Worker, &Delivered](int64 Key, int64&&)
    {
        Delivered.Add(Key);
        Worker.Cancel();
    });
    TestEqual(TEXT("a Cancel inside a delivery stops that Collect"), Str(Delivered), Str(TArray<int64>({5})));
    TestEqual(TEXT("and empties the worker"), Worker.NumInFlight(), 0);
    Eight.Release->Open();
    Got = FDelivered();
    Worker.Submit(9, []() { return int64(9); });
    Worker.Flush(Got);
    TestEqual(TEXT("then the worker goes on"), Str(Got.Keys), Str(TArray<int64>({9})));
    return true;
}

// ----------------------------------------------------------------------------
// The owner destroyed with frames in flight
// ----------------------------------------------------------------------------
//
// The owner is a UObject with the worker as a member, as a sensor will be. It is garbage-collected while
// its frame 1 is mid-run and frames 2 and 3 are queued. The collection must not wait for frame 1 (frame 1
// is held without a bound; a watchdog lets it go if the collection has not returned SafetySeconds after it
// began, and the test then fails); frames 2 and 3 are freed during the collection without running (their
// captures are probes that say when they are freed); frame 1 completes on its own afterwards, and its
// result, with no owner to take it, is freed.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerOwnerDiesTest,
    "RealisticSensors.Core.FrameWorker.OwnerDestroyedMidFlight", TestFlags)

bool FRSFrameWorkerOwnerDiesTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FRSFrameWorkerGateRef OneStarted = MakeGate();
    FRSFrameWorkerGateRef OneRelease = MakeGate();
    FRSFrameWorkerGateRef OneResultFreed = MakeGate();
    FRSFrameWorkerGateRef QueuedFreed[2] = {MakeGate(), MakeGate()};
    FFlag OneCompleted = MakeFlag();
    FFlag QueuedRan = MakeFlag();
    FRSFrameWorkerGateRef InCollection = MakeGate();
    FRSFrameWorkerGateRef CollectionReturned = MakeGate();
    TFuture<bool> Unhang = OpenIfCallHangs(OneRelease, InCollection, CollectionReturned);
    ON_SCOPE_EXIT { CollectionReturned->Open(); InCollection->Open(); OneRelease->Open(); Unhang.Get(); };

    URSFrameWorkerTestOwner* Owner = NewObject<URSFrameWorkerTestOwner>(GetTransientPackage());
    TWeakObjectPtr<URSFrameWorkerTestOwner> WeakOwner(Owner);
    Owner->Worker.Submit(1, [OneStarted, OneRelease, OneCompleted, OneResultFreed]()
    {
        OneStarted->Open();
        OneRelease->WaitUnbounded();
        *OneCompleted = true;
        return FRSFrameWorkerFreedProbe(OneResultFreed);
    });
    for (int32 Index = 0; Index < 2; ++Index)
    {
        Owner->Worker.Submit(2 + Index, [Captured = FRSFrameWorkerFreedProbe(QueuedFreed[Index]), QueuedRan]()
        {
            (void)Captured;
            *QueuedRan = true;
            return FRSFrameWorkerFreedProbe();
        });
    }
    if (!TestTrue(TEXT("frame 1 is running"), OneStarted->Wait(SafetySeconds))) { return false; }

    Owner->MarkAsGarbage();
    Owner = nullptr;
    InCollection->Open();
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/ true);
    CollectionReturned->Open();
    TestTrue(TEXT("the collection returned by itself (the watchdog did not free frame 1)"), Unhang.Get());
    TestFalse(TEXT("the owner was destroyed"), WeakOwner.IsValid());
    TestFalse(TEXT("its destruction did not wait for the frame mid-run"), OneCompleted->load());
    TestTrue(TEXT("queued frame 2 was freed with its owner"), QueuedFreed[0]->IsOpen());
    TestTrue(TEXT("queued frame 3 was freed with its owner"), QueuedFreed[1]->IsOpen());
    TestFalse(TEXT("the result of the frame mid-run is not freed yet"), OneResultFreed->IsOpen());

    OneRelease->Open();
    TestTrue(TEXT("the frame mid-run completed and its result, which no one can take, was freed"),
        OneResultFreed->Wait(SafetySeconds));
    TestTrue(TEXT("it ran to its end"), OneCompleted->load());
    TestFalse(TEXT("the queued frames never ran"), QueuedRan->load());
    return true;
}

// ----------------------------------------------------------------------------
// No owner starves the others
// ----------------------------------------------------------------------------
//
// Five owners share a pool of two threads. Owner A's frame 1 holds one thread, and A has two more frames
// queued behind it. A worker that parked a pool thread waiting for A's frame 1 would leave the other four
// owners nothing to run on; this one computes all of their frames while A's frame 1 is still held. A's frame
// 1 is held without a bound; a watchdog frees it only if the others' rounds of submits and flushes have not
// returned SafetySeconds after they began (a starving worker would leave their Flush waiting for ever).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerStarvationTest,
    "RealisticSensors.Core.FrameWorker.NoStarvationAcrossOwners", TestFlags)

bool FRSFrameWorkerStarvationTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker A;
    FFlag ACompleted = MakeFlag();
    FRSFrameWorkerGateRef AStarted = MakeGate();
    FRSFrameWorkerGateRef ARelease = MakeGate();
    FRSFrameWorkerGateRef InRounds = MakeGate();
    FRSFrameWorkerGateRef RoundsReturned = MakeGate();
    TFuture<bool> Unhang = OpenIfCallHangs(ARelease, InRounds, RoundsReturned);
    ON_SCOPE_EXIT { RoundsReturned->Open(); InRounds->Open(); ARelease->Open(); Unhang.Get(); };

    A.Submit(1, [AStarted, ARelease, ACompleted]()
    {
        AStarted->Open();
        ARelease->WaitUnbounded();
        *ACompleted = true;
        return int64(1);
    });
    if (!TestTrue(TEXT("A's frame 1 is running"), AStarted->Wait(SafetySeconds))) { return false; }
    A.Submit(2, []() { return int64(2); });
    A.Submit(3, []() { return int64(3); });

    constexpr int32 Others = 4;
    constexpr int32 Rounds = 10;
    TArray<TUniquePtr<FWorker>> Owners;
    TArray<FDelivered> Got;
    Got.SetNum(Others);
    for (int32 Index = 0; Index < Others; ++Index)
    {
        Owners.Add(MakeUnique<FWorker>());
    }
    InRounds->Open();
    for (int64 Round = 0; Round < Rounds; ++Round)
    {
        for (int32 Index = 0; Index < Others; ++Index)
        {
            Owners[Index]->Submit(Round, [Round]() { return Round; });
        }
        for (int32 Index = 0; Index < Others; ++Index)
        {
            Owners[Index]->Flush(Got[Index]);
        }
    }
    RoundsReturned->Open();
    TestTrue(TEXT("the rounds returned by themselves (the watchdog did not free A's frame 1)"), Unhang.Get());
    TestFalse(TEXT("all of it while A's frame 1 was still held"), ACompleted->load());
    TArray<int64> Expected;
    for (int64 Round = 0; Round < Rounds; ++Round) { Expected.Add(Round); }
    for (int32 Index = 0; Index < Others; ++Index)
    {
        TestEqual(FString::Printf(TEXT("owner %d's frames all delivered in order"), Index + 1), Str(Got[Index].Keys), Str(Expected));
    }

    ARelease->Open();
    FDelivered GotA;
    A.Flush(GotA);
    TestEqual(TEXT("then A's frames"), Str(GotA.Keys), Str(TArray<int64>({1, 2, 3})));
    return true;
}

// ----------------------------------------------------------------------------
// One pool, created once, sized by rs.FrameWorker.Threads
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerPoolTest,
    "RealisticSensors.Core.FrameWorker.PoolCreatedOnceFromCVar", TestFlags)

bool FRSFrameWorkerPoolTest::RunTest(const FString& Parameters)
{
    {
        FScopedFrameWorkerThreads Three(3);
        if (!Three.Threads) { AddError(TEXT("rs.FrameWorker.Threads is not registered")); return false; }
        TestEqual(TEXT("no pool until a frame is submitted"), FSensorFrameWorker::GetPoolThreadCount(), 0);
        const int32 CreatedBefore = FRSFrameWorkerTestAccess::PoolCreations();

        // Shared, not stack references: the functions run on other threads.
        TSharedRef<FCriticalSection, ESPMode::ThreadSafe> NamesLock = MakeShared<FCriticalSection, ESPMode::ThreadSafe>();
        TSharedRef<TArray<FString>, ESPMode::ThreadSafe> Names = MakeShared<TArray<FString>, ESPMode::ThreadSafe>();
        auto RecordThread = [NamesLock, Names](int64 Key)
        {
            const FString Name = ThisThreadName();
            FScopeLock Guard(&*NamesLock);
            Names->Add(Name);
            return Key;
        };
        FWorker First;
        FWorker Second;
        for (int64 Key = 1; Key <= 4; ++Key)
        {
            First.Submit(Key, [RecordThread, Key]() { return RecordThread(Key); });
            Second.Submit(Key, [RecordThread, Key]() { return RecordThread(Key); });
        }
        First.Flush([](int64, int64&&) {});
        Second.Flush([](int64, int64&&) {});

        TestEqual(TEXT("one pool for every worker and frame"), FRSFrameWorkerTestAccess::PoolCreations() - CreatedBefore, 1);
        TestEqual(TEXT("sized by rs.FrameWorker.Threads"), FSensorFrameWorker::GetPoolThreadCount(), 3);
        TestEqual(TEXT("every frame was computed"), Names->Num(), 8);
        for (const FString& Name : *Names)
        {
            TestTrue(FString::Printf(TEXT("computed on a frame worker pool thread (ran on '%s')"), *Name),
                Name.StartsWith(TEXT("RsFrameWorkerPool")));
        }

        // A change after that does not resize the pool, and says so.
        AddExpectedMessagePlain(TEXT("AFTER the frame worker pool was created"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
        Three.Threads->Set(5, ECVF_SetByCode);
        First.Submit(5, [RecordThread]() { return RecordThread(5); });
        First.Flush([](int64, int64&&) {});
        TestEqual(TEXT("a later change is ignored"), FSensorFrameWorker::GetPoolThreadCount(), 3);
        TestEqual(TEXT("and makes no new pool"), FRSFrameWorkerTestAccess::PoolCreations() - CreatedBefore, 1);

        Three.Restore();
        TestTrue(TEXT("the variable is back as found: its value and its set-by priority"), Three.IsRestored());
    }
    return true;
}

// ----------------------------------------------------------------------------
// The default pools follow the core count
// ----------------------------------------------------------------------------
//
// rs.FrameWorker.Threads 0 and rs.PixelLoop.Threads 0 mean the defaults: both pools sized by
// RS::PixelLoop::AutomaticThreadCounts from this machine's logical core count (RS ADR-0049 decision 5, amended
// 2026-11-15; Core.PixelLoop.AutomaticThreadCounts pins the table itself). A default that ignored the function fails
// here: the old fixed one frame thread on any machine of 16 logical cores or more, a loop pool of another size on any.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerDefaultPoolTest,
    "RealisticSensors.Core.FrameWorker.DefaultIsAutomatic", TestFlags)

bool FRSFrameWorkerDefaultPoolTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Default(0);
    if (!Default.Threads) { AddError(TEXT("rs.FrameWorker.Threads is not registered")); return false; }
    IConsoleVariable* const LoopThreads = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.PixelLoop.Threads"));
    if (!LoopThreads) { AddError(TEXT("rs.PixelLoop.Threads is not registered")); return false; }
    if (!TestEqual(TEXT("precondition: rs.PixelLoop.Threads is at its default, 0"), LoopThreads->GetInt(), 0)) { return false; }
    TestEqual(TEXT("no pool until a frame is submitted"), FSensorFrameWorker::GetPoolThreadCount(), 0);

    FWorker Worker;
    FDelivered Got;
    Worker.Submit(1, []() { return int64(1); });
    Worker.Flush(Got);
    const int32 Cores = FPlatformMisc::NumberOfCoresIncludingHyperthreads();
    const RS::PixelLoop::FThreadCounts Expected = RS::PixelLoop::AutomaticThreadCounts(Cores);
    TestEqual(TEXT("the frame was computed and delivered"), Str(Got.Keys), Str(TArray<int64>({1})));
    TestEqual(FString::Printf(TEXT("%d logical cores: the frame worker pool's threads"), Cores),
        FSensorFrameWorker::GetPoolThreadCount(), Expected.FrameThreads);
    TestEqual(FString::Printf(TEXT("%d logical cores: the loop pool's threads"), Cores),
        RS::PixelLoop::GetLoopPoolThreadCount(), Expected.LoopThreads);
    return true;
}

// ----------------------------------------------------------------------------
// The module's pool shutdown loses nothing; after it, a frame is computed by its submitter
// ----------------------------------------------------------------------------
//
// A one-thread pool: owner A's frame holds the thread, owner B's frame is pool work it never started. The
// shutdown computes B's frame on the game thread (Abandon), then waits for A's; a helper lets A's frame go
// once B's has run. After the shutdown a submit is computed before it returns, on the submitting thread;
// StartupPool re-arms the pool.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerShutdownTest,
    "RealisticSensors.Core.FrameWorker.PoolShutdownComputesInline", TestFlags)

bool FRSFrameWorkerShutdownTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads One(1);
    ON_SCOPE_EXIT { FSensorFrameWorker::StartupPool(); };   // whatever happens, later tests get their pool

    FWorker A;
    FWorker B;
    FBarrierFrame AFrame;
    AFrame.Submit(A, 1);
    if (!TestTrue(TEXT("A's frame holds the pool's one thread"), AFrame.Started->Wait(SafetySeconds))) { AFrame.Release->Open(); A.Flush([](int64, int64&&) {}); return false; }
    TestEqual(TEXT("precondition: one pool thread"), FSensorFrameWorker::GetPoolThreadCount(), 1);

    const uint32 GameThread = FPlatformTLS::GetCurrentThreadId();
    TSharedRef<std::atomic<uint32>, ESPMode::ThreadSafe> BRanOn = MakeShared<std::atomic<uint32>, ESPMode::ThreadSafe>(0);
    FRSFrameWorkerGateRef BRan = MakeGate();
    B.Submit(1, [BRanOn, BRan]()
    {
        *BRanOn = FPlatformTLS::GetCurrentThreadId();
        BRan->Open();
        return int64(1);
    });
    TFuture<bool> Releaser = Async(EAsyncExecution::Thread, [BRan, Release = AFrame.Release]()
    {
        const bool bRan = BRan->Wait(SafetySeconds);
        Release->Open();
        return bRan;
    });

    FSensorFrameWorker::ShutdownPool();
    TestTrue(TEXT("the shutdown computed B's never-started frame"), Releaser.Get());
    TestEqual(TEXT("on the thread that shut the pool down"), BRanOn->load(), GameThread);
    TestEqual(TEXT("the pool is gone"), FSensorFrameWorker::GetPoolThreadCount(), 0);
    FDelivered GotA, GotB;
    A.Collect(GotA);
    B.Collect(GotB);
    TestEqual(TEXT("A's frame finished and is delivered"), Str(GotA.Keys), Str(TArray<int64>({1})));
    TestEqual(TEXT("B's frame is delivered"), Str(GotB.Keys), Str(TArray<int64>({1})));

    // After the shutdown: computed inline, finished when Submit returns, no pool made.
    TSharedRef<std::atomic<uint32>, ESPMode::ThreadSafe> RanOn = MakeShared<std::atomic<uint32>, ESPMode::ThreadSafe>(0);
    A.Submit(2, [RanOn]() { *RanOn = FPlatformTLS::GetCurrentThreadId(); return int64(2); });
    TestEqual(TEXT("after shutdown a frame is computed on the submitting thread"), RanOn->load(), GameThread);
    A.Collect(GotA);
    TestEqual(TEXT("and is finished when Submit returns"), Str(GotA.Keys), Str(TArray<int64>({1, 2})));
    TestEqual(TEXT("no pool was made for it"), FSensorFrameWorker::GetPoolThreadCount(), 0);

    FSensorFrameWorker::StartupPool();
    A.Submit(3, []() { return int64(3); });
    A.Flush(GotA);
    TestTrue(TEXT("startup: the pool is back"), FSensorFrameWorker::GetPoolThreadCount() > 0);
    TestEqual(TEXT("and computes frames"), Str(GotA.Keys), Str(TArray<int64>({1, 2, 3})));
    return true;
}

// ----------------------------------------------------------------------------
// A Collect, WaitForOldest or Flush from inside a delivery is refused
// ----------------------------------------------------------------------------
//
// Frame 1 is delivered by a Collect while frame 2 is held. Inside that delivery the test lets frame 2 finish,
// then calls Collect: a worker that took the nested call would hand frame 2 out from inside frame 1's
// delivery. Then frame 3 finishes and the test calls WaitForOldest (it would hand frame 3 out), then lets
// frame 4 go and calls Flush (it would wait for and hand out frame 4). Each is refused with an Error and
// delivers nothing; the outer Collect goes on, and a later Flush delivers 2, 3 and 4 in order.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerNestedRefusedTest,
    "RealisticSensors.Core.FrameWorker.NestedDeliveryRefused", TestFlags)

bool FRSFrameWorkerNestedRefusedTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker Worker;
    Worker.Submit(1, []() { return int64(1); });
    FBarrierFrame Two;
    FBarrierFrame Three;
    FBarrierFrame Four;
    Two.Submit(Worker, 2);
    Three.Submit(Worker, 3);
    Four.Submit(Worker, 4);
    if (!TestTrue(TEXT("frame 1 finished (frame 2 started)"), Two.Started->Wait(SafetySeconds))) { return false; }

    AddExpectedMessagePlain(TEXT("Collect called from inside a delivery: refused"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("WaitForOldest called from inside a delivery: refused"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("Flush called from inside a delivery: refused"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);

    TArray<int64> Outer;
    TArray<int64> Nested;
    bool bNestedWaitReturned = true;
    bool bTwoFinished = false;
    bool bThreeFinished = false;
    Worker.Collect([&](int64 Key, int64&&)
    {
        Outer.Add(Key);
        if (Key != 1) { return; }
        Two.Release->Open();
        bTwoFinished = Three.Started->Wait(SafetySeconds);
        Worker.Collect([&Nested](int64 K, int64&&) { Nested.Add(K); });
        Three.Release->Open();
        bThreeFinished = Four.Started->Wait(SafetySeconds);
        bNestedWaitReturned = Worker.WaitForOldest([&Nested](int64 K, int64&&) { Nested.Add(K); });
        Four.Release->Open();
        Worker.Flush([&Nested](int64 K, int64&&) { Nested.Add(K); });
    });
    TestTrue(TEXT("precondition: frames 2 and 3 had finished when the nested calls were made"), bTwoFinished && bThreeFinished);
    TestEqual(TEXT("the nested Collect, WaitForOldest and Flush delivered nothing"), Str(Nested), FString());
    TestFalse(TEXT("a WaitForOldest refused as nested returns false"), bNestedWaitReturned);
    TestEqual(TEXT("the outer Collect delivered its own frame"), Str(Outer), Str(TArray<int64>({1})));

    FDelivered Rest;
    Worker.Flush(Rest);
    TestEqual(TEXT("a later Flush delivers the rest, in order"), Str(Rest.Keys), Str(TArray<int64>({2, 3, 4})));
    return true;
}

// ----------------------------------------------------------------------------
// The worker destroyed from inside a delivery
// ----------------------------------------------------------------------------
//
// A sensor's delivery hands records to sinks, and its owner can go away from inside it. For each of the three
// calls that deliver, frames 1-3 have finished and frame 4 is held; the delivery of frame 1 destroys the worker.
// The call returns without touching the dead worker, frames 2 and 3 are not delivered, and the held frame 4
// finishes on its own once released.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerDestroyedInDeliveryTest,
    "RealisticSensors.Core.FrameWorker.OwnerDestroyedInDelivery", TestFlags)

bool FRSFrameWorkerDestroyedInDeliveryTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    for (const TCHAR* Call : { TEXT("Collect"), TEXT("WaitForOldest"), TEXT("Flush") })
    {
        TUniquePtr<FWorker> Worker = MakeUnique<FWorker>();
        for (int64 Key = 1; Key <= 3; ++Key)
        {
            Worker->Submit(Key, [Key]() { return Key; });
        }
        FBarrierFrame Four;
        FRSFrameWorkerGateRef FourDone = MakeGate();
        Worker->Submit(4, [Started = Four.Started, Release = Four.Release, FourDone]()
        {
            Started->Open();
            Release->WaitUnbounded();
            FourDone->Open();
            return int64(4);
        });
        if (!TestTrue(FString::Printf(TEXT("[%s] frames 1-3 finished (frame 4 started)"), Call), Four.Started->Wait(SafetySeconds)))
        {
            return false;
        }

        TArray<int64> Got;
        FWorker* Raw = Worker.Get();
        auto Deliver = [&Got, &Worker](int64 Key, int64&&)
        {
            Got.Add(Key);
            if (Key == 1) { Worker.Reset(); }   // the owner goes, from inside its own delivery
        };
        if (FCString::Strcmp(Call, TEXT("Collect")) == 0) { Raw->Collect(Deliver); }
        else if (FCString::Strcmp(Call, TEXT("WaitForOldest")) == 0) { Raw->WaitForOldest(Deliver); }
        else { Raw->Flush(Deliver); }

        TestFalse(FString::Printf(TEXT("[%s] the worker was destroyed"), Call), Worker.IsValid());
        TestEqual(FString::Printf(TEXT("[%s] only the frame whose delivery destroyed it was delivered"), Call),
            Str(Got), Str(TArray<int64>({1})));
        Four.Release->Open();
        TestTrue(FString::Printf(TEXT("[%s] the held frame finished on its own"), Call), FourDone->Wait(SafetySeconds));
    }
    return true;
}

// ----------------------------------------------------------------------------
// A frame submitted from inside a delivery
// ----------------------------------------------------------------------------
//
// Flush delivers a frame its delivery submits too, after the frames in flight. Collect leaves it for a later
// call. A Cancel inside a Flush's delivery stops that Flush; a frame the delivery submits after the Cancel stays
// in flight, and a later Flush delivers it.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerSubmitInDeliveryTest,
    "RealisticSensors.Core.FrameWorker.SubmitInDelivery", TestFlags)

bool FRSFrameWorkerSubmitInDeliveryTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker Worker;

    // Inside a Flush.
    Worker.Submit(1, []() { return int64(1); });
    Worker.Submit(2, []() { return int64(2); });
    TArray<int64> Flushed;
    bool bTaken = false;
    Worker.Flush([&](int64 Key, int64&&)
    {
        Flushed.Add(Key);
        if (Key == 1) { bTaken = Worker.Submit(10, []() { return int64(10); }); }
    });
    TestTrue(TEXT("a submit from inside a Flush's delivery is taken"), bTaken);
    TestEqual(TEXT("the Flush delivers it too, after what was in flight"), Str(Flushed), Str(TArray<int64>({1, 2, 10})));
    TestEqual(TEXT("nothing left in flight"), Worker.NumInFlight(), 0);

    // Inside a Collect.
    Worker.Submit(3, []() { return int64(3); });
    FBarrierFrame Four;
    Four.Submit(Worker, 4);
    if (!TestTrue(TEXT("frame 3 finished (frame 4 started)"), Four.Started->Wait(SafetySeconds))) { return false; }
    TArray<int64> Collected;
    Worker.Collect([&](int64 Key, int64&&)
    {
        Collected.Add(Key);
        if (Key == 3) { Worker.Submit(20, []() { return int64(20); }); }
    });
    TestEqual(TEXT("the Collect delivers its finished front only"), Str(Collected), Str(TArray<int64>({3})));
    TestEqual(TEXT("the frame it submitted is in flight behind frame 4"), Worker.NumInFlight(), 2);
    Four.Release->Open();
    FDelivered Later;
    Worker.Flush(Later);
    TestEqual(TEXT("a later Flush delivers them in order"), Str(Later.Keys), Str(TArray<int64>({4, 20})));

    // A Cancel, then a submit, inside a Flush's delivery.
    Worker.Submit(5, []() { return int64(5); });
    Worker.Submit(6, []() { return int64(6); });
    TArray<int64> Stopped;
    Worker.Flush([&](int64 Key, int64&&)
    {
        Stopped.Add(Key);
        if (Key == 5)
        {
            Worker.Cancel();
            Worker.Submit(30, []() { return int64(30); });
        }
    });
    TestEqual(TEXT("a Cancel inside a Flush's delivery stops the Flush"), Str(Stopped), Str(TArray<int64>({5})));
    TestEqual(TEXT("the frame submitted after the Cancel stays in flight"), Worker.NumInFlight(), 1);
    FDelivered After;
    Worker.Flush(After);
    TestEqual(TEXT("a later Flush delivers it"), Str(After.Keys), Str(TArray<int64>({30})));
    return true;
}

// ----------------------------------------------------------------------------
// A stale finished-frame signal does not end the next wait early
// ----------------------------------------------------------------------------
//
// The game thread waits on one event per worker, which a pool thread sets when a frame finishes while the game
// thread waits. If frame 2 finishes and signals after the game thread was already woken by frame 1's signal (in
// the moment before it takes the lock and stops waiting), the event stays set with no one waiting on it. That
// moment cannot be forced from outside the worker, so the test leaves the event in that state itself
// (FRSFrameWorkerTestAccess::LeaveStaleWake). The next WaitForOldest must still block until its oldest frame
// has really finished: its wakeup re-checks the frame. A helper thread lets the frame go only once it sees the
// game thread blocked in that call.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerStaleWakeTest,
    "RealisticSensors.Core.FrameWorker.StaleWakeIsChecked", TestFlags)

bool FRSFrameWorkerStaleWakeTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(2);
    FWorker Worker;
    FBarrierFrame One;
    One.Submit(Worker, 1);
    if (!TestTrue(TEXT("frame 1 is running"), One.Started->Wait(SafetySeconds))) { return false; }

    FRSFrameWorkerTestAccess::LeaveStaleWake(Worker);
    FRSFrameWorkerGateRef InWait = MakeGate();
    TFuture<bool> Opener = OpenWhenGameThreadWaits(Worker, One.Release, InWait);
    FDelivered Got;
    InWait->Open();
    TestTrue(TEXT("WaitForOldest had a frame to wait for"), Worker.WaitForOldest(Got));
    TestEqual(TEXT("it returned only once frame 1 had finished, and delivered it"), Str(Got.Keys), Str(TArray<int64>({1})));
    TestTrue(TEXT("the game thread was blocked in the wait until frame 1 was let go"), Opener.Get());
    TestEqual(TEXT("nothing left in flight"), Worker.NumInFlight(), 0);
    Worker.Flush(Got);
    return true;
}

// ----------------------------------------------------------------------------
// One at a time holds across a Cancel
// ----------------------------------------------------------------------------
//
// Frame 1 is held mid-run and cancelled. Frame 4, submitted after the Cancel, must wait for the cancelled
// frame 1 to finish before it starts, though three pool threads are idle: it does not start while frame 1 is
// held (watched NegativeSeconds), and starts once frame 1 is let go, after frame 1 has finished.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameWorkerOneAtATimeAcrossCancelTest,
    "RealisticSensors.Core.FrameWorker.OneAtATimeAcrossCancel", TestFlags)

bool FRSFrameWorkerOneAtATimeAcrossCancelTest::RunTest(const FString& Parameters)
{
    FScopedFrameWorkerThreads Threads(4);
    FWorker Worker;
    FRSFrameWorkerGateRef OneStarted = MakeGate();
    FRSFrameWorkerGateRef OneRelease = MakeGate();
    FFlag OneFinished = MakeFlag();
    ON_SCOPE_EXIT { OneRelease->Open(); };
    Worker.Submit(1, [OneStarted, OneRelease, OneFinished]()
    {
        OneStarted->Open();
        OneRelease->WaitUnbounded();
        *OneFinished = true;
        return int64(1);
    });
    Worker.Submit(2, []() { return int64(2); });
    if (!TestTrue(TEXT("frame 1 is running"), OneStarted->Wait(SafetySeconds))) { return false; }

    Worker.Cancel();
    FRSFrameWorkerGateRef FourStarted = MakeGate();
    FFlag FourSawOneFinished = MakeFlag();
    TestTrue(TEXT("a frame is taken after the Cancel"), Worker.Submit(4, [FourStarted, OneFinished, FourSawOneFinished]()
    {
        *FourSawOneFinished = OneFinished->load();
        FourStarted->Open();
        return int64(4);
    }));
    TestFalse(TEXT("frame 4 does not start while the cancelled frame 1 still runs"), FourStarted->Wait(NegativeSeconds));

    OneRelease->Open();
    TestTrue(TEXT("frame 4 starts once frame 1 is let go"), FourStarted->Wait(SafetySeconds));
    TestTrue(TEXT("...after frame 1 finished"), FourSawOneFinished->load());
    FDelivered Got;
    Worker.Flush(Got);
    TestEqual(TEXT("only frame 4 is delivered"), Str(Got.Keys), Str(TArray<int64>({4})));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
