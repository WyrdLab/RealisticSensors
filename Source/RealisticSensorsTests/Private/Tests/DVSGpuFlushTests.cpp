// FDVSEventGenerator_GPU's walk over its requests (PollResults, FlushAllPending), and Reset.
//
//   DVS.GpuFlush.FailedLockDoesNotSkipTheNextRequest    a ready request whose readback cannot be
//                                                       locked is counted and the NEXT ready one
//                                                       is delivered in the same poll. Driven on
//                                                       the generator's real walk
//                                                       (TakeOldestReady) with requests queued by
//                                                       hand and a stand-in for the lock: the GPU
//                                                       readback itself cannot run under -nullrhi
//   DVS.GpuFlush.ResetDropsAbandonedReadbacks           a request still not ready when Reset's flush
//                                                       is done (the flush gave up on it) is
//                                                       dropped with the rest: nothing is held, and
//                                                       when its readback lands later no poll hands
//                                                       it back with its old frame number among
//                                                       the frames after the reset (testbed 2.1i)
//   DVS.GpuFlush.PendingCountIncludesReadyRequests      GetPendingCount counts every request it holds, ready or
//                                                       not, while its own limit (NumReadbacksInFlight against
//                                                       GetMaxRequestsInFlight) counts the not-ready ones only: a
//                                                       "drop" session's bound on the frames a DVS took and has
//                                                       not handed over (UDVSSensor::MaxFramesTakenAhead) reads
//                                                       GetPendingCount. Requests queued by hand: runs under
//                                                       -nullrhi (the readback itself cannot)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.GpuFlush; Quit"

#include "Misc/AutomationTest.h"
#include "CameraSensors/DVS/DVSEventGenerator_GPU.h"

#if WITH_DEV_AUTOMATION_TESTS

/** FDVSEventGenerator_GPU's automation fence (its friend). */
struct FRSDVSGpuTestAccess
{
    /** Queue a ready (landed) request for Frame, as PollReadbacks leaves one. */
    static void AddReadyRequest(FDVSEventGenerator_GPU& Gen, int64 Frame)
    {
        FDVSEventGenerator_GPU::FReadbackRequest Req;
        Req.FrameNumber = Frame;
        Req.bIsReady = true;
        Gen.PendingReadbacks.Add(Req);
    }

    /** Queue a request for Frame that is not ready, as one the flush gave up on is left. */
    static void AddPendingRequest(FDVSEventGenerator_GPU& Gen, int64 Frame)
    {
        FDVSEventGenerator_GPU::FReadbackRequest Req;
        Req.FrameNumber = Frame;
        Gen.PendingReadbacks.Add(Req);
    }

    /** Mark every held request ready, as its readback landing would. */
    static void MarkAllReady(FDVSEventGenerator_GPU& Gen)
    {
        for (FDVSEventGenerator_GPU::FReadbackRequest& Req : Gen.PendingReadbacks) { Req.bIsReady = true; }
    }

    /** @return The requests its own limit counts (NumReadbacksInFlight: dispatched, not ready). */
    static int32 CountedByLimit(const FDVSEventGenerator_GPU& Gen) { return Gen.NumReadbacksInFlight(); }

    /** A dispatch's wait for room (WaitForRoom), as DispatchCompute runs it. */
    static void WaitForRoom(FDVSEventGenerator_GPU& Gen) { Gen.WaitForRoom(); }

    /** The generator's walk with a stand-in for the lock-and-copy: FailFrame's cannot be locked,
     *  any other answers a batch carrying its frame number. */
    static bool Take(FDVSEventGenerator_GPU& Gen, FDVSEventBatch& OutBatch, int64 FailFrame)
    {
        return Gen.TakeOldestReady(OutBatch,
            [FailFrame](const FDVSEventGenerator_GPU::FReadbackRequest& Req, FDVSEventBatch& Out)
            {
                if (Req.FrameNumber == FailFrame) { return false; }
                Out = FDVSEventBatch();
                Out.FrameNumber = Req.FrameNumber;
                return true;
            });
    }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

// A `for (...; i++)` around the RemoveAt of a failed request skipped the request that moved into
// its place: with [frame 5 fails its lock, frame 6 ready] the poll answered "nothing", and a
// synchronous capture of frame 6 returned without its own frame.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuFailedLockWalkTest,
    "RealisticSensors.DVS.GpuFlush.FailedLockDoesNotSkipTheNextRequest", TestFlags)

bool FRSDVSGpuFailedLockWalkTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("Failed to lock readback"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

    FDVSEventGenerator_GPU Gen;      // never initialized: the walk needs no RHI
    FRSDVSGpuTestAccess::AddReadyRequest(Gen, 5);
    FRSDVSGpuTestAccess::AddReadyRequest(Gen, 6);

    FDVSEventBatch Batch;
    TestTrue(TEXT("one poll: frame 5 fails its lock, frame 6 is delivered"), FRSDVSGpuTestAccess::Take(Gen, Batch, /*FailFrame*/ 5));
    TestEqual(TEXT("...the batch is frame 6's"), Batch.FrameNumber, (int64)6);
    TestEqual(TEXT("...nothing is left pending"), Gen.GetPendingCount(), 0);
    TestEqual(TEXT("...and the failed frame is counted"), Gen.GetStats().FailedBatches, 1);

    // A failing request with nothing behind it: no batch, and it does not stay pending.
    FRSDVSGpuTestAccess::AddReadyRequest(Gen, 7);
    TestFalse(TEXT("a lone failing request yields nothing"), FRSDVSGpuTestAccess::Take(Gen, Batch, /*FailFrame*/ 7));
    TestEqual(TEXT("...it is not left pending"), Gen.GetPendingCount(), 0);
    TestEqual(TEXT("...and is counted: two failed frames in all"), Gen.GetStats().FailedBatches, 2);
    return true;
}


// Reset's flush waits 5 s for in-flight readbacks and then gives up on the rest; those stayed
// held, so a later poll handed one back with its old frame number and window, among the frames
// submitted after the reset (a session start resets the generator).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuResetDropsAbandonedTest,
    "RealisticSensors.DVS.GpuFlush.ResetDropsAbandonedReadbacks", TestFlags)

bool FRSDVSGpuResetDropsAbandonedTest::RunTest(const FString& Parameters)
{
    FDVSEventGenerator_GPU Gen;      // never initialized: Reset and the walk need no RHI
    // Not ready and with no readback: the flush neither waits on it nor takes it, so it is
    // exactly what the flush leaves behind when it gives up on a request.
    FRSDVSGpuTestAccess::AddPendingRequest(Gen, 41);
    FRSDVSGpuTestAccess::AddPendingRequest(Gen, 42);
    TestEqual(TEXT("precondition: two requests are held"), Gen.GetPendingCount(), 2);

    Gen.Reset();
    TestEqual(TEXT("after Reset nothing is held"), Gen.GetPendingCount(), 0);

    // Their readbacks land later: nothing comes back.
    FRSDVSGpuTestAccess::MarkAllReady(Gen);
    FDVSEventBatch Batch;
    TestFalse(TEXT("no old frame is handed back after the reset"), FRSDVSGpuTestAccess::Take(Gen, Batch, /*FailFrame*/ INDEX_NONE));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuPendingCountTest,
    "RealisticSensors.DVS.GpuFlush.PendingCountIncludesReadyRequests", TestFlags)

bool FRSDVSGpuPendingCountTest::RunTest(const FString& Parameters)
{
    FDVSEventGenerator_GPU Gen;      // never initialized: the counts need no RHI
    const int32 Limit = Gen.GetMaxRequestsInFlight();
    if (!TestTrue(TEXT("precondition: a limit of 2 or more"), Limit >= 2)) { return false; }
    // The limit's worth of READY requests, then one not ready.
    for (int32 F = 0; F < Limit; ++F)
    {
        FRSDVSGpuTestAccess::AddReadyRequest(Gen, 10 + F);
    }
    FRSDVSGpuTestAccess::AddPendingRequest(Gen, 10 + Limit);
    TestEqual(TEXT("pending: every request, the ready ones included"), Gen.GetPendingCount(), Limit + 1);
    TestEqual(TEXT("the oldest pending is the oldest ready request"), Gen.GetOldestPendingFrame(), int64(10));
    TestEqual(TEXT("its own limit counts the not-ready request only"), FRSDVSGpuTestAccess::CountedByLimit(Gen), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuFullQueueGivesUpTest,
    "RealisticSensors.DVS.GpuFlush.FullQueueGivesUpAsIncomplete", TestFlags)

bool FRSDVSGpuFullQueueGivesUpTest::RunTest(const FString& Parameters)
{
    // A dispatch with the limit's worth of readbacks in flight waits for the oldest (perf fix 2 review), and gives up
    // on it only after 5 s — counted as the CPU generator counts the same give-up: FailedBatches
    // (generator_frames_dropped_incomplete). These requests have no readback, so they
    // never land: the bound is what ends the wait. Takes ~5 s.
    AddExpectedMessagePlain(TEXT("Dropping oldest readback (not landed after 5 s, queue full)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    FDVSEventGenerator_GPU Gen;      // never initialized: the wait needs no RHI
    const int32 Limit = Gen.GetMaxRequestsInFlight();
    for (int32 F = 0; F < Limit; ++F)
    {
        FRSDVSGpuTestAccess::AddPendingRequest(Gen, 100 + F);
    }
    const double Start = FPlatformTime::Seconds();
    FRSDVSGpuTestAccess::WaitForRoom(Gen);
    const double Waited = FPlatformTime::Seconds() - Start;
    TestTrue(FString::Printf(TEXT("it waited the bound (%.2f s) before giving up"), Waited), Waited >= 4.9);
    TestEqual(TEXT("one request was given up: room for the next"), Gen.GetPendingCount(), Limit - 1);
    TestEqual(TEXT("...the oldest"), Gen.GetOldestPendingFrame(), (int64)101);
    TestEqual(TEXT("...counted as incomplete"), Gen.GetStats().FailedBatches, 1);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
