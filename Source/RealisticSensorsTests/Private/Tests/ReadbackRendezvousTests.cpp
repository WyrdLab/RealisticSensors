// Tests for the per-frame readback rendezvous.
//
// PURPOSE
// A camera sensor's frame can span several readback queues (primary + companion passes, or six
// cube faces). FReadbackRendezvous decides which frame to export, with which companions, and keeps
// every queue below capacity. The owner's hard requirement is that it produces NO partial frame
// and NO continuous channel loss, and that a companion that never finishes cannot stall the frame.
// Both halves run here without an RHI: Decide is a pure static, and the stateful loop runs
// against IReadbackRendezvousQueue, implemented below by a simulated queue whose entries land a
// set number of ticks after they are enqueued (or never).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.ReadbackRendezvous" \
//     -testexit="Automation Test Queue Empty" -ReportOutputPath=<dir>

#include "Misc/AutomationTest.h"
#include "Core/ReadbackRendezvous.h"
#include "Dom/JsonObject.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using FEntry = FReadbackEntrySnapshot;
    using FRz = FReadbackRendezvous;
    using ECompanion = FReadbackRendezvous::ECompanion;
    constexpr int64 Never = TNumericLimits<int64>::Max();

    FEntry E(int64 Frame, bool bComplete, bool bFailed = false)
    {
        FEntry S; S.Frame = Frame; S.bComplete = bComplete; S.bFailed = bFailed; return S;
    }

    FRz::FDecision Decide2(const TArray<FEntry>& Primary, const TArray<FEntry>& Companion,
                           int32 Waited = 0, bool bFlushed = false, bool bRelease = false)
    {
        const TArray<TArray<FEntry>> Snaps = { Primary, Companion };
        const TArray<bool> Required = { true, false };
        return FRz::Decide(Snaps, Required, Waited, bFlushed, bRelease);
    }

    /** A queue whose entries land a fixed number of ticks after they are enqueued. */
    struct FSimQueue final : public IReadbackRendezvousQueue
    {
        struct FItem { int64 Frame; int64 LandsAt; bool bFailed; };
        const int64* Now = nullptr;
        TArray<FItem> Items;
        int32 InternalDrops = 0;   // what FSensorAsyncReadback's own overflow would drop

        void Enqueue(int64 Frame, int64 LandsAt, bool bFailed = false)
        {
            if (Items.Num() >= FRz::QueueCapacity)
            {
                Items.RemoveAt(0);
                ++InternalDrops;
            }
            Items.Add({Frame, LandsAt, bFailed});
        }
        virtual void Snapshot(TArray<FEntry>& Out) override
        {
            Out.Reset();
            for (const FItem& I : Items)
            {
                const bool bLanded = *Now >= I.LandsAt;
                Out.Add(E(I.Frame, bLanded, bLanded && I.bFailed));
            }
        }
        virtual void DiscardThrough(int64 Frame, int32& OutReady, int32& OutFailed, int32& OutInFlight) override
        {
            OutReady = OutFailed = OutInFlight = 0;
            Items.RemoveAll([&](const FItem& I)
            {
                if (I.Frame > Frame) { return false; }
                (*Now < I.LandsAt ? OutInFlight : I.bFailed ? OutFailed : OutReady)++;
                return true;
            });
        }
        TSet<int64> Frames() const
        {
            TSet<int64> S;
            for (const FItem& I : Items) { S.Add(I.Frame); }
            return S;
        }
        int32 Landed() const
        {
            int32 N = 0;
            for (const FItem& I : Items) { N += (*Now >= I.LandsAt) ? 1 : 0; }
            return N;
        }
    };

    /** One sensor: a primary queue and (optionally) one companion, ticked like PerformCapture. */
    struct FSim
    {
        int64 Now = 0;
        int64 NextFrame = 0;
        FSimQueue Primary;
        FSimQueue Companion;
        bool bHasCompanion = true;
        int32 Latency = 3;             // ticks from enqueue to landed (measured 3-4)
        int32 CompanionExtra = 0;      // extra ticks for the companion; < 0 = never lands
        int64 HoldPrimaryUntil = 0;    // primary entries cannot land before this tick
        bool bPairedLanding = false;   // primary entries land only on even ticks (two at a time)
        int64 SkipPrimaryOf = -1;      // this frame's primary never enqueues (its companion does)
        bool bRefusePrimaries = false; // no primary enqueue is accepted (NullRHI: no render-target resource)
        bool bRefuseCompanions = false;// no companion enqueue is accepted
        bool bReportRefusals = false;  // a refused enqueue is told to the rendezvous (NoteEnqueueRefused)
        bool bCompanionRequired = false; // the second queue is a required part (a cube face), not a companion
        TMap<int64, int64> EnqueuedAt; // frame -> tick
        TMap<int64, int64> LandedAt;   // frame -> tick its primary landed
        TMap<int64, int64> ExportedAt; // frame -> tick
        FRz R;

        struct FExport { int64 Frame; ECompanion Companion; };
        TArray<FExport> Exports;
        TArray<int32> ExportsPerTick;
        TArray<int32> PrimaryDepthAfterExport;
        TArray<int32> PrimaryDepthAfterEnqueue;

        FSim()
        {
            Primary.Now = &Now;
            Companion.Now = &Now;
        }

        /** Nothing in the primary lands before Ticks from now (a GPU stall / the backlog
         *  instrument). Copies that already landed stay landed. */
        void HoldPrimary(int32 Ticks)
        {
            HoldPrimaryUntil = Now + Ticks;
            for (FSimQueue::FItem& I : Primary.Items)
            {
                if (I.LandsAt > Now) { I.LandsAt = FMath::Max(I.LandsAt, HoldPrimaryUntil); }
            }
        }

        TArray<FReadbackQueueSlot> Slots()
        {
            TArray<FReadbackQueueSlot> S = { {&Primary, TEXT("image"), true} };
            if (bHasCompanion) { S.Add({&Companion, TEXT("channel"), bCompanionRequired}); }
            return S;
        }

        void Tick()
        {
            ++Now;
            R.BeginTick();
            TArray<FReadbackQueueSlot> S = Slots();
            int32 N = 0;
            auto Export = [this, &N](int64 Frame, TArrayView<const ECompanion> PerQueue)
            {
                Exports.Add({Frame, PerQueue.Num() > 1 ? PerQueue[1] : ECompanion::Matched});
                ExportedAt.Add(Frame, Now);
                ++N;
                return FReadbackRendezvous::EExportResult::Exported;
            };
            R.MakeRoomForEnqueue(S, Export);
            const int64 F = NextFrame++;
            int64 Lands = FMath::Max<int64>(Now + Latency, HoldPrimaryUntil);
            if (bPairedLanding && (Lands % 2) != 0) { ++Lands; }
            if (F != SkipPrimaryOf && !bRefusePrimaries) { Primary.Enqueue(F, Lands); }
            else if (bReportRefusals) { R.NoteEnqueueRefused(F, TEXT("image"), /*bRequired*/ true); }
            EnqueuedAt.Add(F, Now);
            LandedAt.Add(F, Lands);
            if (bHasCompanion && !bRefuseCompanions)
            {
                Companion.Enqueue(F, CompanionExtra < 0 ? Never : Now + Latency + CompanionExtra);
            }
            else if (bHasCompanion && bReportRefusals)
            {
                R.NoteEnqueueRefused(F, TEXT("channel"), bCompanionRequired);
            }
            PrimaryDepthAfterEnqueue.Add(Primary.Items.Num());
            R.ExportReady(S, /*bFlushed*/ false, Export);
            ExportsPerTick.Add(N);
            PrimaryDepthAfterExport.Add(Primary.Items.Num());
        }

        /** The session-end drain: a flush lands every primary entry (a never-landing companion stays). */
        void Drain()
        {
            for (FSimQueue::FItem& I : Primary.Items) { I.LandsAt = FMath::Min(I.LandsAt, Now); }
            for (FSimQueue::FItem& I : Companion.Items) { if (I.LandsAt != Never) { I.LandsAt = FMath::Min(I.LandsAt, Now); } }
            TArray<FReadbackQueueSlot> S = Slots();
            R.DrainAtSessionEnd(S, [this](int64 Frame, TArrayView<const ECompanion> PerQueue)
            {
                Exports.Add({Frame, PerQueue.Num() > 1 ? PerQueue[1] : ECompanion::Matched});
                return FReadbackRendezvous::EExportResult::Exported;
            });
        }

        /** What SetFrameCounter does to a sensor: every queue emptied, numbering restarted at
         *  NewNext, and the rendezvous told (OnQueuesReset). */
        void ResetQueues(int64 NewNext)
        {
            Primary.Items.Reset();
            Companion.Items.Reset();
            NextFrame = NewNext;
            R.OnQueuesReset();
        }

        /** Every frame 0..NextFrame-1 exported exactly once, in order. */
        bool EveryFrameOnceInOrder() const
        {
            if (Exports.Num() != NextFrame) { return false; }
            for (int32 i = 0; i < Exports.Num(); ++i)
            {
                if (Exports[i].Frame != i) { return false; }
            }
            return true;
        }
    };
}

// ---------------------------------------------------------------------------
// Decide — the pure core
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousDecideCompanionTest,
    "RealisticSensors.ReadbackRendezvous.Decide.Companion", TestFlags)

bool FRsRendezvousDecideCompanionTest::RunTest(const FString& Parameters)
{
    // Ready: export complete.
    FRz::FDecision D = Decide2({ E(5, true) }, { E(5, true) });
    TestEqual(TEXT("ready: export"), (int)D.Action, (int)FRz::EAction::Export);
    TestEqual(TEXT("ready: frame"), D.Frame, (int64)5);
    TestEqual(TEXT("ready: matched"), (int)D.PerQueue[1], (int)ECompanion::Matched);

    // Pending (present, copy not landed) — even with a newer entry: wait on the companion.
    D = Decide2({ E(5, true) }, { E(5, false), E(6, false) });
    TestEqual(TEXT("late: wait"), (int)D.Action, (int)FRz::EAction::Wait);
    TestTrue(TEXT("late: waiting on the companion"), D.bWaitingOnCompanion);
    D = Decide2({ E(5, true) }, { });
    TestEqual(TEXT("absent, nothing newer: wait"), (int)D.Action, (int)FRz::EAction::Wait);

    // The bound, and a full queue, release it as TimedOut.
    D = Decide2({ E(5, true) }, { E(5, false) }, FRz::CompanionTimeoutTicks);
    TestEqual(TEXT("bound: export"), (int)D.Action, (int)FRz::EAction::Export);
    TestEqual(TEXT("bound: timed out"), (int)D.PerQueue[1], (int)ECompanion::TimedOut);
    D = Decide2({ E(5, true) }, { E(5, false) }, 0, false, /*bRelease*/ true);
    TestEqual(TEXT("full queue: timed out"), (int)D.PerQueue[1], (int)ECompanion::TimedOut);

    // Missed: absent with a newer entry. CopyFailed: its own copy failed.
    D = Decide2({ E(5, true) }, { E(6, false) });
    TestEqual(TEXT("missed: export"), (int)D.Action, (int)FRz::EAction::Export);
    TestEqual(TEXT("missed"), (int)D.PerQueue[1], (int)ECompanion::Missed);
    D = Decide2({ E(5, true) }, { E(5, true, true) });
    TestEqual(TEXT("copy failed"), (int)D.PerQueue[1], (int)ECompanion::CopyFailed);

    // Flushed: nothing pending will arrive — resolve at once.
    D = Decide2({ E(5, true) }, { E(5, false) }, 0, /*bFlushed*/ true);
    TestEqual(TEXT("flushed, in flight: timed out"), (int)D.PerQueue[1], (int)ECompanion::TimedOut);
    D = Decide2({ E(5, true) }, { }, 0, /*bFlushed*/ true);
    TestEqual(TEXT("flushed, absent: missed"), (int)D.PerQueue[1], (int)ECompanion::Missed);

    // Stale older companion entries do not matter.
    D = Decide2({ E(5, true) }, { E(4, false), E(5, true) });
    TestEqual(TEXT("stale older entry ignored"), (int)D.PerQueue[1], (int)ECompanion::Matched);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousDecideRequiredTest,
    "RealisticSensors.ReadbackRendezvous.Decide.Required", TestFlags)

bool FRsRendezvousDecideRequiredTest::RunTest(const FString& Parameters)
{
    // In order: an older primary entry still in flight holds a newer landed one back.
    FRz::FDecision D = Decide2({ E(5, false), E(6, true) }, { E(5, true), E(6, true) });
    TestEqual(TEXT("in order: wait"), (int)D.Action, (int)FRz::EAction::Wait);
    TestFalse(TEXT("latency, not a companion wait"), D.bWaitingOnCompanion);
    D = Decide2({ E(5, false) }, { E(5, true) }, 0, /*bFlushed*/ true);
    TestEqual(TEXT("flushed, primary in flight: drop the frame"), (int)D.Action, (int)FRz::EAction::DropFrame);
    D = Decide2({ E(5, true, true) }, { E(5, true) });
    TestEqual(TEXT("primary copy failed: drop the frame"), (int)D.Action, (int)FRz::EAction::DropFrame);

    // Six required faces: one without the frame loses it whole.
    TArray<TArray<FEntry>> Faces;
    for (int32 i = 0; i < 6; ++i) { Faces.Add({ E(7, true) }); }
    Faces[3] = { E(8, true) };
    const TArray<bool> Req = { true, true, true, true, true, true };
    D = FRz::Decide(Faces, Req, 0, false, false);
    TestEqual(TEXT("a face missing the frame: drop"), (int)D.Action, (int)FRz::EAction::DropFrame);
    TestEqual(TEXT("the frame is the oldest"), D.Frame, (int64)7);
    Faces[3] = { E(7, true) };
    D = FRz::Decide(Faces, Req, 0, false, false);
    TestEqual(TEXT("all six: export"), (int)D.Action, (int)FRz::EAction::Export);
    return true;
}

// ---------------------------------------------------------------------------
// The stateful loop, simulated tick by tick
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousNeverArrivingCompanionTest,
    "RealisticSensors.ReadbackRendezvous.CompanionNeverArrives", TestFlags)

bool FRsRendezvousNeverArrivingCompanionTest::RunTest(const FString& Parameters)
{
    FSim Sim;
    Sim.CompanionExtra = -1;   // the companion pass never completes
    constexpr int32 Ticks = 60;
    for (int32 t = 0; t < Ticks; ++t)
    {
        Sim.Tick();
        TestTrue(FString::Printf(TEXT("tick %d: primary never full after export"), t),
                 Sim.Primary.Items.Num() < FRz::QueueCapacity);
    }
    // No stall: frames keep exporting at the capture rate.
    const int32 ExportedLive = Sim.Exports.Num();
    TestTrue(TEXT("no stall: all but the in-flight tail exported"),
             ExportedLive >= Ticks - (Sim.Latency + FRz::CompanionTimeoutTicks + 1));
    Sim.Drain();
    TestTrue(TEXT("every frame exported exactly once, in order"), Sim.EveryFrameOnceInOrder());
    int32 Without = 0;
    for (const FSim::FExport& X : Sim.Exports) { Without += (X.Companion != ECompanion::Matched) ? 1 : 0; }
    TestEqual(TEXT("frames exported without the channel == frames"), Without, Ticks);
    const FRz::FStats& St = Sim.R.GetStats();
    TestEqual(TEXT("stats: exported"), St.FramesExported, (int64)Ticks);
    TestEqual(TEXT("stats: without the channel"), St.Channels.FindRef(TEXT("channel")).ExportedWithout, (int64)Ticks);
    TestEqual(TEXT("stats: all timed out"), St.Channels.FindRef(TEXT("channel")).TimedOut, (int64)Ticks);
    TestEqual(TEXT("no whole frame dropped"), St.FramesDroppedOverflow + St.FramesDroppedIncomplete, (int64)0);
    TestEqual(TEXT("the primary never overflowed"), Sim.Primary.InternalDrops, 0);
    TestEqual(TEXT("the companion never overflowed"), Sim.Companion.InternalDrops, 0);
    TestTrue(TEXT("session reports the loss"), Sim.R.LostAnything());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousOneTickLateCompanionTest,
    "RealisticSensors.ReadbackRendezvous.CompanionOneTickLate", TestFlags)

bool FRsRendezvousOneTickLateCompanionTest::RunTest(const FString& Parameters)
{
    // The case segmentation's CPU-side hold existed for: the companion always lands one tick
    // after its primary. Every frame must export COMPLETE, with no hold.
    for (const int32 Latency : { 2, 3 })
    {
        FSim Sim;
        Sim.Latency = Latency;
        Sim.CompanionExtra = 1;
        for (int32 t = 0; t < 40; ++t) { Sim.Tick(); }
        Sim.Drain();
        const FString L = FString::Printf(TEXT("[latency %d] "), Latency);
        TestTrue(L + TEXT("every frame once, in order"), Sim.EveryFrameOnceInOrder());
        const FRz::FStats& St = Sim.R.GetStats();
        TestEqual(L + TEXT("all complete"), St.FramesComplete, St.FramesExported);
        TestEqual(L + TEXT("zero channel misses"), St.Channels.FindRef(TEXT("channel")).ExportedWithout, (int64)0);
        TestEqual(L + TEXT("zero drops"), St.FramesDroppedOverflow + St.FramesDroppedIncomplete, (int64)0);
        TestEqual(L + TEXT("no internal overflow"), Sim.Primary.InternalDrops + Sim.Companion.InternalDrops, 0);
        TestFalse(L + TEXT("nothing lost"), Sim.R.LostAnything());
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousOverflowWholeFrameTest,
    "RealisticSensors.ReadbackRendezvous.OverflowDropsWholeFrames", TestFlags)

bool FRsRendezvousOverflowWholeFrameTest::RunTest(const FString& Parameters)
{
    // The GPU stalls (nothing lands for 12 ticks) while the companion is also pending: the
    // queues must overflow, and every loss must be a WHOLE frame — never one queue's part.
    AddExpectedError(TEXT("dropped whole"), EAutomationExpectedErrorFlags::Contains, 0);   // the losses are the point
    FSim Sim;
    Sim.CompanionExtra = 1;
    for (int32 t = 0; t < 5; ++t) { Sim.Tick(); }
    Sim.HoldPrimary(12);
    for (int32 t = 0; t < 30; ++t)
    {
        Sim.Tick();
        TestTrue(FString::Printf(TEXT("tick %lld: both queues hold the same frames"), Sim.Now),
                 Sim.Primary.Frames().Difference(Sim.Companion.Frames()).Num() == 0 &&
                 Sim.Companion.Frames().Difference(Sim.Primary.Frames()).Num() == 0);
    }
    Sim.Drain();
    const FRz::FStats& St = Sim.R.GetStats();
    TestTrue(TEXT("the stall did drop frames"), St.FramesDroppedOverflow > 0);
    TestEqual(TEXT("never a queue-level (partial) drop"), Sim.Primary.InternalDrops + Sim.Companion.InternalDrops, 0);
    TestEqual(TEXT("exported + dropped == captured"), St.FramesExported + St.FramesDroppedOverflow, Sim.NextFrame);
    // A frame exported without its companion (released by a full queue while recovering) is an
    // ACCOUNTED channel miss, never a silent one.
    int64 Without = 0;
    for (const FSim::FExport& X : Sim.Exports) { Without += (X.Companion != ECompanion::Matched) ? 1 : 0; }
    TestEqual(TEXT("every export without the companion is counted"),
              St.Channels.FindRef(TEXT("channel")).ExportedWithout, Without);
    // In order, no frame twice.
    bool bOrdered = true;
    for (int32 i = 1; i < Sim.Exports.Num(); ++i) { bOrdered &= Sim.Exports[i].Frame > Sim.Exports[i - 1].Frame; }
    TestTrue(TEXT("exports strictly increasing"), bOrdered);
    TestTrue(TEXT("session reports the loss"), Sim.R.LostAnything());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousCatchUpTest,
    "RealisticSensors.ReadbackRendezvous.CatchUp", TestFlags)

bool FRsRendezvousCatchUpTest::RunTest(const FString& Parameters)
{
    // (a) A short hold builds a backlog below "one from full": it drains at most one frame per
    // tick (this tick's frame + one), with no loss.
    {
        FSim Sim;
        Sim.bHasCompanion = false;
        Sim.Latency = 2;
        for (int32 t = 0; t < 8; ++t) { Sim.Tick(); }
        const int32 Baseline = Sim.PrimaryDepthAfterExport.Last();
        Sim.HoldPrimary(3);                       // 3 frames become ready together
        for (int32 t = 0; t < 12; ++t) { Sim.Tick(); }
        int32 Peak = 0;
        for (int32 D : Sim.PrimaryDepthAfterExport) { Peak = FMath::Max(Peak, D); }
        TestTrue(TEXT("(a) the backlog rose"), Peak > Baseline);
        TestTrue(TEXT("(a) stayed below one-from-full"), Peak < FRz::QueueCapacity - 1);
        bool bShrinksByAtMostOne = true;
        bool bAtMostTwo = true;
        for (int32 i = 1; i < Sim.PrimaryDepthAfterExport.Num(); ++i)
        {
            bShrinksByAtMostOne &= (Sim.PrimaryDepthAfterExport[i - 1] - Sim.PrimaryDepthAfterExport[i]) <= 1;
            bAtMostTwo &= Sim.ExportsPerTick[i] <= FRz::CatchUpFramesPerTick;
        }
        TestTrue(TEXT("(a) backlog shrinks by at most one per tick"), bShrinksByAtMostOne);
        TestTrue(TEXT("(a) at most CatchUpFramesPerTick per tick"), bAtMostTwo);
        int32 MaxPerTick = 0;
        for (int32 N : Sim.ExportsPerTick) { MaxPerTick = FMath::Max(MaxPerTick, N); }
        TestEqual(TEXT("(a) catch-up engaged (a two-frame tick)"), MaxPerTick, FRz::CatchUpFramesPerTick);
        // Recovery stops once fewer than BacklogReadyFrames are ready (the smoothing rule), so up
        // to one extra ready frame — one tick of latency, no loss — may stay behind.
        TestTrue(FString::Printf(TEXT("(a) recovered to baseline (+1): %d vs %d"), Sim.PrimaryDepthAfterExport.Last(), Baseline),
                 Sim.PrimaryDepthAfterExport.Last() <= Baseline + 1);
        TestTrue(TEXT("(a) fewer than BacklogReadyFrames left ready"), Sim.Primary.Landed() < FRz::BacklogReadyFrames);
        TestEqual(TEXT("(a) zero drops"), Sim.R.GetStats().FramesDroppedOverflow + Sim.Primary.InternalDrops, (int64)0);
    }
    // (b) A hold that reaches one-from-full exports EVERY ready frame that tick.
    {
        FSim Sim;
        Sim.bHasCompanion = false;
        for (int32 t = 0; t < 8; ++t) { Sim.Tick(); }
        Sim.HoldPrimary(4);                       // backlog reaches QueueCapacity - 1
        int32 MaxPerTick = 0;
        for (int32 t = 0; t < 12; ++t)
        {
            Sim.Tick();
            MaxPerTick = FMath::Max(MaxPerTick, Sim.ExportsPerTick.Last());
        }
        TestTrue(TEXT("(b) the one-from-full tick exported more than the budget"),
                 MaxPerTick > FRz::CatchUpFramesPerTick);
        TestEqual(TEXT("(b) zero drops"), Sim.R.GetStats().FramesDroppedOverflow + Sim.Primary.InternalDrops, (int64)0);
        Sim.Drain();
        TestTrue(TEXT("(b) every frame once, in order"), Sim.EveryFrameOnceInOrder());
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousNeverArrivingWithHitchTest,
    "RealisticSensors.ReadbackRendezvous.CompanionNeverArrivesPlusHitch", TestFlags)

bool FRsRendezvousNeverArrivingWithHitchTest::RunTest(const FString& Parameters)
{
    // The owner's worry: with a companion that never arrives, a
    // per-candidate timer exported ~1 frame per 2 ticks and only the full-queue release kept up,
    // so a short GPU hitch dropped whole frames. Per-frame deadlines + capacity 8 must ride a
    // 3-4 tick hitch with no drop, and depth stays within latency + timeout + hitch.
    for (const int32 Hitch : { 3, 4 })
    {
        FSim Sim;
        Sim.CompanionExtra = -1;
        for (int32 t = 0; t < 20; ++t) { Sim.Tick(); }
        Sim.HoldPrimary(Hitch + 1);               // nothing lands for Hitch ticks
        for (int32 t = 0; t < 30; ++t) { Sim.Tick(); }
        Sim.Drain();
        const FString H = FString::Printf(TEXT("[hitch %d] "), Hitch);
        int32 MaxDepth = 0;
        for (int32 D : Sim.PrimaryDepthAfterEnqueue) { MaxDepth = FMath::Max(MaxDepth, D); }
        const FRz::FStats& St = Sim.R.GetStats();
        TestEqual(H + TEXT("zero whole-frame drops"), St.FramesDroppedOverflow + St.FramesDroppedIncomplete, (int64)0);
        TestEqual(H + TEXT("no queue-level drop"), Sim.Primary.InternalDrops + Sim.Companion.InternalDrops, 0);
        TestTrue(H + FString::Printf(TEXT("depth %d <= latency + timeout + hitch + 1 = %d"), MaxDepth,
                 Sim.Latency + FRz::CompanionTimeoutTicks + Hitch + 1),
                 MaxDepth <= Sim.Latency + FRz::CompanionTimeoutTicks + Hitch + 1);
        TestTrue(H + TEXT("every frame once, in order"), Sim.EveryFrameOnceInOrder());
        // Steady state before the hitch: one frame per tick, not one per two.
        int32 Steady = 0;
        for (int32 t = 10; t < 20; ++t) { Steady += Sim.ExportsPerTick[t]; }
        TestEqual(H + TEXT("steady state exports one frame per tick"), Steady, 10);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousPairedLandingTest,
    "RealisticSensors.ReadbackRendezvous.PairedLandingExportsOnePerTick", TestFlags)

bool FRsRendezvousPairedLandingTest::RunTest(const FString& Parameters)
{
    // Measured on S12: readbacks land two at a time every other tick, and a
    // flat budget of 2 exported 0,2,0,2 — per-tick cost doubled at p99. The smoothed budget
    // exports exactly one per tick, and no frame exports later than the first of its pair did.
    FSim Sim;
    Sim.bHasCompanion = false;
    Sim.bPairedLanding = true;
    for (int32 t = 0; t < 40; ++t) { Sim.Tick(); }
    bool bOnePerTick = true;
    for (int32 t = 10; t < 40; ++t) { bOnePerTick &= Sim.ExportsPerTick[t] == 1; }
    TestTrue(TEXT("exactly one export per tick in steady state"), bOnePerTick);
    int64 WorstLanding = 0, WorstExport = 0;
    for (const TPair<int64, int64>& X : Sim.ExportedAt)
    {
        const int64 E = Sim.EnqueuedAt.FindRef(X.Key);
        WorstLanding = FMath::Max(WorstLanding, Sim.LandedAt.FindRef(X.Key) - E);
        WorstExport = FMath::Max(WorstExport, X.Value - E);
    }
    TestEqual(TEXT("worst export latency == worst landing latency (unchanged)"), WorstExport, WorstLanding);
    TestEqual(TEXT("zero drops"), Sim.R.GetStats().FramesDroppedOverflow, (int64)0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousQueueResetTest,
    "RealisticSensors.ReadbackRendezvous.QueueResetForgetsDeadlines", TestFlags)

bool FRsRendezvousQueueResetTest::RunTest(const FString& Parameters)
{
    // A frame's companion deadline is counted from the tick its required parts were first seen
    // landed. SetFrameCounter (and a reroute) empties the queues WITHOUT a session reset, and
    // numbering restarts: a frame number that comes round again must not inherit the tick an
    // emptied entry landed at, or its companion "times out" the moment its primary lands.
    FSim Sim;
    TArray<FReadbackQueueSlot> S = Sim.Slots();
    Sim.R.ResetSession(S);
    int32 Exported = 0;
    ECompanion LastCompanion = ECompanion::Pending;
    auto Export = [&](int64, TArrayView<const ECompanion> PerQueue)
    {
        ++Exported;
        LastCompanion = PerQueue[1];
        return FReadbackRendezvous::EExportResult::Exported;
    };

    // Frame 3's primary lands at tick 1; its companion is late. The deadline starts at tick 1.
    Sim.Now = 1;
    Sim.R.BeginTick();
    Sim.Primary.Enqueue(3, 1);
    Sim.Companion.Enqueue(3, 100);
    Sim.R.ExportReady(S, /*bFlushed*/ false, Export);
    TestEqual(TEXT("frame 3 waits on its companion"), Exported, 0);

    // SetFrameCounter: every queue emptied, numbering restarted. Ticks pass with nothing in flight.
    Sim.ResetQueues(0);
    for (int64 T = 2; T < 10; ++T)
    {
        Sim.Now = T;
        Sim.R.BeginTick();
        Sim.R.ExportReady(S, /*bFlushed*/ false, Export);
    }

    // A NEW frame 3 lands at tick 10, its companion one tick behind: it must wait for it.
    Sim.Now = 10;
    Sim.R.BeginTick();
    Sim.Primary.Enqueue(3, 10);
    Sim.Companion.Enqueue(3, 11);
    Sim.R.ExportReady(S, /*bFlushed*/ false, Export);
    TestEqual(TEXT("the new frame 3 waits on its companion (no stale deadline from tick 1)"), Exported, 0);

    Sim.Now = 11;
    Sim.R.BeginTick();
    Sim.R.ExportReady(S, /*bFlushed*/ false, Export);
    TestEqual(TEXT("...and exports when it lands"), Exported, 1);
    TestEqual(TEXT("...complete"), (int)LastCompanion, (int)ECompanion::Matched);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousAccountingTest,
    "RealisticSensors.ReadbackRendezvous.EveryLossIsAccounted", TestFlags)

bool FRsRendezvousAccountingTest::RunTest(const FString& Parameters)
{
    // A frame whose primary never enqueued (an invalid render target): its companion entry is an
    // ORPHAN, the frame is neither exported nor dropped by a rule — it must show up as
    // frames_unaccounted, and the orphan as counted. And nothing may outlive the session: a
    // leftover companion would pair with the next session's frame of the same number.
    FSim Sim;
    Sim.CompanionExtra = 0;
    Sim.SkipPrimaryOf = 5;
    for (int32 t = 0; t < 20; ++t) { Sim.Tick(); }
    Sim.Companion.Enqueue(999, 0);   // a stray companion entry with no frame of its own
    Sim.Drain();
    const FRz::FStats& St = Sim.R.GetStats();
    TestEqual(TEXT("captured"), St.FramesCaptured, (int64)20);
    TestEqual(TEXT("exported every frame but the one without a primary"), St.FramesExported, (int64)19);
    TestEqual(TEXT("the missing frame is UNACCOUNTED"), Sim.R.FramesUnaccounted(), (int64)1);
    TestTrue(TEXT("its orphan companion entry was counted"),
             St.Queues.FindRef(TEXT("channel")).OrphansDiscarded >= 1);
    TestTrue(TEXT("the leftover was discarded at session end and counted"),
             St.Queues.FindRef(TEXT("channel")).DiscardedAtSessionEnd >= 1);
    TestEqual(TEXT("no queue keeps anything past the session"), Sim.Companion.Items.Num() + Sim.Primary.Items.Num(), 0);
    TestTrue(TEXT("the session reports a loss"), Sim.R.LostAnything());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousRefusedEnqueueTest,
    "RealisticSensors.ReadbackRendezvous.RefusedEnqueueIsADrop", TestFlags)

bool FRsRendezvousRefusedEnqueueTest::RunTest(const FString& Parameters)
{
    // A refused enqueue (FSensorAsyncReadback::EnqueueReadback false: no render-target resource,
    // every enqueue under NullRHI) told to the rendezvous is a NAMED loss, never "unaccounted"
    // (EveryLossIsAccounted shows what an unreported one is).
    {
        // The NullRHI case: the only required queue refuses every frame.
        FSim Sim;
        Sim.bHasCompanion = false;
        Sim.bRefusePrimaries = true;
        Sim.bReportRefusals = true;
        for (int32 t = 0; t < 20; ++t) { Sim.Tick(); }
        Sim.Drain();
        const FRz::FStats& St = Sim.R.GetStats();
        TestEqual(TEXT("[all refused] captured"), St.FramesCaptured, (int64)20);
        TestEqual(TEXT("[all refused] nothing exported"), St.FramesExported, (int64)0);
        TestEqual(TEXT("[all refused] every frame is a drop: incomplete"), St.FramesDroppedIncomplete, (int64)20);
        TestEqual(TEXT("[all refused] ...refused at enqueue"), St.FramesRefusedAtEnqueue, (int64)20);
        TestEqual(TEXT("[all refused] nothing UNACCOUNTED"), Sim.R.FramesUnaccounted(), (int64)0);
        TestEqual(TEXT("[all refused] nothing discarded at session end"), St.FramesDiscardedAtSessionEnd, (int64)0);
        TestTrue(TEXT("[all refused] the session reports a loss"), Sim.R.LostAnything());
        TestTrue(TEXT("[all refused] the summary names the refusals"),
                 Sim.R.SummaryLine().Contains(TEXT("refused at enqueue 20")));
    }
    {
        // One of two REQUIRED parts refused (a cube face): the frame is dropped once — the rule for a
        // missing required part meets it in the other queue and must not count it again.
        FSim Sim;
        Sim.bCompanionRequired = true;
        Sim.SkipPrimaryOf = 5;
        Sim.bReportRefusals = true;
        for (int32 t = 0; t < 20; ++t) { Sim.Tick(); }
        Sim.Drain();
        const FRz::FStats& St = Sim.R.GetStats();
        TestEqual(TEXT("[one part refused] exported every frame but the one with a refused part"), St.FramesExported, (int64)19);
        TestEqual(TEXT("[one part refused] ONE drop, not two"), St.FramesDroppedIncomplete, (int64)1);
        TestEqual(TEXT("[one part refused] nothing UNACCOUNTED"), Sim.R.FramesUnaccounted(), (int64)0);
        TestFalse(TEXT("[one part refused] the frame is not exported"),
                  Sim.Exports.ContainsByPredicate([](const FSim::FExport& X) { return X.Frame == 5; }));
        TestTrue(TEXT("[one part refused] its other part was discarded with it"),
                 Sim.R.GetStats().Queues.FindRef(TEXT("channel")).DroppedReady + Sim.R.GetStats().Queues.FindRef(TEXT("channel")).DroppedInFlight >= 1);
    }
    {
        // Every companion refused: each frame exports as soon as its primary lands, the channel
        // named MISSED (never enqueued) — not held CompanionTimeoutTicks and then counted timed out.
        FSim Sim;
        Sim.bRefuseCompanions = true;
        Sim.bReportRefusals = true;
        for (int32 t = 0; t < 20; ++t) { Sim.Tick(); }
        Sim.Drain();
        const FRz::FStats& St = Sim.R.GetStats();
        TestTrue(TEXT("[companion refused] every frame once, in order"), Sim.EveryFrameOnceInOrder());
        const FRz::FChannelStats C = St.Channels.FindRef(TEXT("channel"));
        TestEqual(TEXT("[companion refused] every frame without its channel"), C.ExportedWithout, (int64)20);
        TestEqual(TEXT("[companion refused] ...as missed"), C.Missed, (int64)20);
        TestEqual(TEXT("[companion refused] ...none timed out"), C.TimedOut, (int64)0);
        bool bNoWait = true;
        for (const TPair<int64, int64>& X : Sim.ExportedAt)
        {
            bNoWait &= X.Value == Sim.LandedAt.FindRef(X.Key);
        }
        TestTrue(TEXT("[companion refused] each frame exported in the tick its primary landed"), bNoWait);
        TestEqual(TEXT("[companion refused] nothing dropped"), St.FramesDroppedIncomplete + St.FramesDroppedOverflow, (int64)0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousRefusalOutlivesRefusedCapturesTest,
    "RealisticSensors.ReadbackRendezvous.RefusalKeptWhileItsFrameIsQueued", TestFlags)

bool FRsRendezvousRefusalOutlivesRefusedCapturesTest::RunTest(const FString& Parameters)
{
    // The cube's order: frame 0's first face is enqueued (in flight, slow), its second face is
    // REFUSED (counted as a drop then). Then many captures refused on every face: they enter no
    // queue. When frame 0's first face lands, the rule for a missing required part drops frame 0 —
    // which must remember it was already counted, however many refused captures came between.
    FSim Sim;
    Sim.bCompanionRequired = true;
    Sim.bReportRefusals = true;
    Sim.Latency = 15;
    Sim.bRefuseCompanions = true;
    Sim.Tick();                                   // frame 0: face A in flight, face B refused
    Sim.bRefusePrimaries = true;
    for (int32 t = 0; t < 12; ++t) { Sim.Tick(); }   // frames 1-12: every face refused
    TestEqual(TEXT("precondition: frame 0's face A is still in flight"), Sim.Primary.Items.Num(), 1);
    for (int32 t = 0; t < 5; ++t) { Sim.Tick(); }    // frame 0's face A lands (tick 16)
    TestEqual(TEXT("precondition: frame 0 has left the queues"), Sim.Primary.Items.Num(), 0);
    Sim.Drain();
    const FRz::FStats& St = Sim.R.GetStats();
    TestEqual(TEXT("captured"), St.FramesCaptured, (int64)18);
    TestEqual(TEXT("every frame dropped ONCE (frame 0 not counted again when it left the queue)"),
              St.FramesDroppedIncomplete, (int64)18);
    TestEqual(TEXT("nothing UNACCOUNTED (not -1)"), Sim.R.FramesUnaccounted(), (int64)0);

    // A reset forgets the refusals: frame 0 of the next numbering is not the refused one.
    for (const bool bSession : { false, true })
    {
        const FString W = bSession ? TEXT("[ResetSession] ") : TEXT("[OnQueuesReset] ");
        FSim R;
        R.bReportRefusals = true;
        R.CompanionExtra = 1;                     // the companion lands a tick after its primary
        R.bRefuseCompanions = true;
        R.Tick();                                 // frame 0: companion refused (remembered)
        if (bSession)
        {
            R.Primary.Items.Reset();
            R.Companion.Items.Reset();
            R.NextFrame = 0;
            R.Exports.Reset();
            R.R.ResetSession(R.Slots());
        }
        else
        {
            R.ResetQueues(0);
            R.Exports.Reset();
        }
        R.bRefuseCompanions = false;
        for (int32 t = 0; t < 8; ++t) { R.Tick(); }
        const FSim::FExport* Zero = R.Exports.FindByPredicate([](const FSim::FExport& X) { return X.Frame == 0; });
        if (TestNotNull(W + TEXT("the new frame 0 exported"), Zero))
        {
            TestEqual(W + TEXT("...WITH its companion: it waited for it, not released as refused"),
                      (int)Zero->Companion, (int)ECompanion::Matched);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsRendezvousStatsJsonTest,
    "RealisticSensors.ReadbackRendezvous.StatsAlwaysWritten", TestFlags)

bool FRsRendezvousStatsJsonTest::RunTest(const FString& Parameters)
{
    // A writer never omits a field: a fresh session lists every queue and channel with zeros.
    FSim Sim;
    TArray<FReadbackQueueSlot> S = Sim.Slots();
    Sim.R.ResetSession(S);
    const TSharedRef<FJsonObject> J = Sim.R.StatsToJson(/*bFinal*/ false);
    bool bFinal = true;
    TestTrue(TEXT("final written, false at open"), J->TryGetBoolField(TEXT("final"), bFinal) && !bFinal);
    for (const TCHAR* Key : { TEXT("queue_capacity"), TEXT("frames_captured"), TEXT("frames_exported"),
                              TEXT("frames_complete"), TEXT("frames_exported_at_session_end"),
                              TEXT("frames_dropped_overflow"), TEXT("frames_dropped_incomplete"),
                              TEXT("frames_discarded_at_session_end"), TEXT("frames_unaccounted"),
                              TEXT("max_frames_exported_in_one_tick"), TEXT("files_skipped"),
                              TEXT("export_waits"), TEXT("export_wait_ms") })
    {
        TestTrue(FString::Printf(TEXT("has %s"), Key), J->HasTypedField<EJson::Number>(Key));
    }
    const TSharedPtr<FJsonObject>* Channels = nullptr;
    const TSharedPtr<FJsonObject>* Queues = nullptr;
    TestTrue(TEXT("channels object"), J->TryGetObjectField(TEXT("channels"), Channels));
    TestTrue(TEXT("queues object"), J->TryGetObjectField(TEXT("queues"), Queues));
    TestTrue(TEXT("the companion channel is listed at zero"), Channels && (*Channels)->HasField(TEXT("channel")));
    TestTrue(TEXT("both queues are listed"), Queues && (*Queues)->HasField(TEXT("image")) && (*Queues)->HasField(TEXT("channel")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
