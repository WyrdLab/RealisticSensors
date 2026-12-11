#include "Core/ReadbackRendezvous.h"
#include "Core/LogCategories.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

using FEntry = FReadbackEntrySnapshot;

namespace
{
    const FEntry* FindFrame(const TArray<FEntry>& Entries, int64 Frame)
    {
        return Entries.FindByPredicate([Frame](const FEntry& E) { return E.Frame == Frame; });
    }

    bool HasNewerThan(const TArray<FEntry>& Entries, int64 Frame)
    {
        return Entries.ContainsByPredicate([Frame](const FEntry& E) { return E.Frame > Frame; });
    }
}

// ============================================================================
// Pure decision core
// ============================================================================

FReadbackRendezvous::FDecision FReadbackRendezvous::Decide(
    TArrayView<const TArray<FEntry>> Snapshots, TArrayView<const bool> Required,
    int32 TicksWaited, bool bFlushed, bool bReleasePending, TArrayView<const bool> PartOfCandidate)
{
    FDecision D;
    const int32 N = Snapshots.Num();
    D.PerQueue.Init(ECompanion::Pending, N);
    // A queue the candidate was captured without is not part of it: not waited for, not a reason to drop.
    auto IsPart = [PartOfCandidate](int32 i) { return PartOfCandidate.Num() == 0 || PartOfCandidate[i]; };

    // In order: the candidate is the oldest entry of the required queues.
    bool bAny = false;
    int64 K = TNumericLimits<int64>::Max();
    for (int32 i = 0; i < N; ++i)
    {
        if (Required[i] && Snapshots[i].Num() > 0)
        {
            K = FMath::Min(K, Snapshots[i][0].Frame);
            bAny = true;
        }
    }
    if (!bAny)
    {
        return D;   // Wait: nothing captured
    }
    D.Frame = K;

    for (int32 i = 0; i < N; ++i)
    {
        if (!IsPart(i))
        {
            D.PerQueue[i] = ECompanion::NotPart;
            continue;
        }
        if (!Required[i])
        {
            continue;
        }
        const FEntry* E = FindFrame(Snapshots[i], K);
        if (!E)
        {
            // Every pass of a frame enqueues in the same capture, so a required queue without
            // K never enqueued it (an invalid render target): K can never be whole.
            D.Action = EAction::DropFrame;
            D.DropReason = EDropReason::RequiredMissing;
            return D;
        }
        if (E->bFailed)
        {
            D.Action = EAction::DropFrame;
            D.DropReason = EDropReason::RequiredFailed;
            return D;
        }
        if (!E->bComplete)
        {
            if (bFlushed)
            {
                D.Action = EAction::DropFrame;   // the flush timed out on it
                D.DropReason = EDropReason::RequiredInFlight;
            }
            return D;   // Wait: ordinary readback latency
        }
        D.PerQueue[i] = ECompanion::Matched;
    }

    bool bAnyPending = false;
    for (int32 i = 0; i < N; ++i)
    {
        if (Required[i] || D.PerQueue[i] == ECompanion::NotPart)
        {
            continue;
        }
        const TArray<FEntry>& Q = Snapshots[i];
        if (const FEntry* E = FindFrame(Q, K))
        {
            D.PerQueue[i] = E->bComplete ? (E->bFailed ? ECompanion::CopyFailed : ECompanion::Matched)
                                         : (bFlushed ? ECompanion::TimedOut : ECompanion::Pending);
        }
        else
        {
            // Absent: a newer entry proves it was never enqueued; nothing newer means it may
            // still come — unless the queues were flushed, when it never will.
            D.PerQueue[i] = (HasNewerThan(Q, K) || bFlushed) ? ECompanion::Missed : ECompanion::Pending;
        }
        bAnyPending |= (D.PerQueue[i] == ECompanion::Pending);
    }

    if (bAnyPending)
    {
        if (!bReleasePending && TicksWaited < CompanionTimeoutTicks)
        {
            D.bWaitingOnCompanion = true;
            return D;   // Wait for the companion
        }
        for (ECompanion& C : D.PerQueue)
        {
            if (C == ECompanion::Pending) { C = ECompanion::TimedOut; }
        }
    }
    D.Action = EAction::Export;
    return D;
}

// ============================================================================
// Stateful loop
// ============================================================================

void FReadbackRendezvous::ResetSession(TArrayView<const FReadbackQueueSlot> Slots)
{
    Stats = FStats();
    Tick = 0;
    ExportedThisTick = 0;
    HandledThisTick = 0;
    RequiredLandedAtTick.Reset();
    Refused.Reset();
    bInSessionEndDrain = false;
    EnsureSlots(Slots);
}

void FReadbackRendezvous::EnsureSlots(TArrayView<const FReadbackQueueSlot> Slots)
{
    for (const FReadbackQueueSlot& S : Slots)
    {
        Stats.Queues.FindOrAdd(S.Name);
        if (!S.bRequired)
        {
            Stats.Channels.FindOrAdd(S.Name);
        }
    }
}

void FReadbackRendezvous::OnQueuesReset()
{
    // Deadlines and refusals are keyed by frame NUMBER; the entries they were noted for are gone.
    RequiredLandedAtTick.Reset();
    Refused.Reset();
}

void FReadbackRendezvous::NoteEnqueueRefused(int64 Frame, const FString& QueueName, bool bRequired)
{
    // Kept until no queue can hold the frame any more (PruneRefusals, DiscardEverywhere).
    LastRefusedFrame = Frame;
    FRefusal& R = Refused.FindOrAdd(Frame);
    if (!bRequired)
    {
        R.Companions.AddUnique(QueueName);
        return;
    }
    if (R.bDropCounted)
    {
        return;   // another required part of this frame was refused first: one frame, one drop
    }
    // NOTE: no Warning per frame: the readback's own Warning names the cause, and the session's
    // summary line (SummaryLine) the count.
    R.bDropCounted = true;
    ++Stats.FramesDroppedIncomplete;
    ++Stats.FramesRefusedAtEnqueue;
}

void FReadbackRendezvous::PruneRefusals(TArrayView<const TArray<FEntry>> Snaps)
{
    if (Refused.Num() == 0)
    {
        return;
    }
    // A refusal matters while its frame may still meet an entry: keep down to the oldest frame any
    // queue holds — with every queue empty, down to the frame noted last. By frame NUMBER, never by
    // count: a refused capture enters no queue, so any number of them may follow a frame whose other
    // parts are still in flight (RealisticSensors.ReadbackRendezvous.RefusalKeptWhileItsFrameIsQueued).
    int64 Keep = LastRefusedFrame;
    for (const TArray<FEntry>& Q : Snaps)
    {
        for (const FEntry& E : Q) { Keep = FMath::Min(Keep, E.Frame); }
    }
    for (auto It = Refused.CreateIterator(); It; ++It)
    {
        if (It.Key() < Keep) { It.RemoveCurrent(); }
    }
}

void FReadbackRendezvous::BeginTick()
{
    ++Tick;
    ++Stats.FramesCaptured;
    ExportedThisTick = 0;
    HandledThisTick = 0;
}

void FReadbackRendezvous::SnapshotAll(TArrayView<const FReadbackQueueSlot> Slots, TArray<TArray<FEntry>>& Out)
{
    Out.SetNum(Slots.Num());
    for (int32 i = 0; i < Slots.Num(); ++i)
    {
        Slots[i].Queue->Snapshot(Out[i]);
        FQueueStats& Q = Stats.Queues.FindOrAdd(Slots[i].Name);
        Q.MaxDepth = FMath::Max(Q.MaxDepth, Out[i].Num());
    }
}

void FReadbackRendezvous::NoteRequiredLanded(TArrayView<const FReadbackQueueSlot> Slots, TArrayView<const TArray<FEntry>> Snaps,
                                             TArrayView<const bool> Required)
{
    const int32 First = Required.IndexOfByKey(true);
    if (First == INDEX_NONE)
    {
        return;
    }
    for (const FEntry& E : Snaps[First])
    {
        if (!E.bComplete || E.bFailed || RequiredLandedAtTick.Contains(E.Frame))
        {
            continue;
        }
        bool bAll = true;
        for (int32 i = 0; i < Snaps.Num() && bAll; ++i)
        {
            if (!Required[i] || !IsPart(Slots, i, E.Frame)) { continue; }
            const FEntry* R = FindFrame(Snaps[i], E.Frame);
            bAll = R && R->bComplete && !R->bFailed;
        }
        if (bAll)
        {
            RequiredLandedAtTick.Add(E.Frame, Tick);
        }
    }
}

int32 FReadbackRendezvous::CountRequiredReady(TArrayView<const FReadbackQueueSlot> Slots, TArrayView<const TArray<FEntry>> Snaps,
                                              TArrayView<const bool> Required)
{
    const int32 First = Required.IndexOfByKey(true);
    if (First == INDEX_NONE)
    {
        return 0;
    }
    int32 N = 0;
    for (const FEntry& E : Snaps[First])
    {
        bool bAll = true;
        for (int32 i = 0; i < Snaps.Num() && bAll; ++i)
        {
            if (!Required[i] || !IsPart(Slots, i, E.Frame)) { continue; }
            const FEntry* R = FindFrame(Snaps[i], E.Frame);
            bAll = R && R->bComplete && !R->bFailed;
        }
        N += bAll ? 1 : 0;
    }
    return N;
}

void FReadbackRendezvous::DiscardEverywhere(TArrayView<const FReadbackQueueSlot> Slots, int64 Frame,
                                            bool bCountAsDropped)
{
    for (const FReadbackQueueSlot& S : Slots)
    {
        FQueueStats& Q = Stats.Queues.FindOrAdd(S.Name);
        int32 Ready = 0, Failed = 0, InFlight = 0;
        if (!bCountAsDropped)
        {
            // Entries OLDER than the exported frame never had a frame of theirs exported:
            // orphans (a companion whose primary never enqueued, a leftover). Count them.
            S.Queue->DiscardThrough(Frame - 1, Ready, Failed, InFlight);
            Q.OrphansDiscarded += Ready + Failed + InFlight;
        }
        S.Queue->DiscardThrough(Frame, Ready, Failed, InFlight);
        if (bCountAsDropped)
        {
            Q.DroppedReady += Ready;
            Q.DroppedFailed += Failed;
            Q.DroppedInFlight += InFlight;
        }
    }
    for (auto It = RequiredLandedAtTick.CreateIterator(); It; ++It)
    {
        if (It.Key() <= Frame) { It.RemoveCurrent(); }
    }
    for (auto It = Refused.CreateIterator(); It; ++It)
    {
        if (It.Key() <= Frame) { It.RemoveCurrent(); }
    }
}

int32 FReadbackRendezvous::Run(TArrayView<const FReadbackQueueSlot> Slots, FExportFn Export, bool bFlushed,
                               bool bForceRelease, bool bUnlimited)
{
    const int32 N = Slots.Num();
    if (N == 0)
    {
        return 0;
    }
    EnsureSlots(Slots);

    TArray<bool, TInlineAllocator<8>> Required;
    for (const FReadbackQueueSlot& S : Slots) { Required.Add(S.bRequired); }

    TArray<TArray<FEntry>> Snaps;
    SnapshotAll(Slots, Snaps);
    PruneRefusals(Snaps);
    NoteRequiredLanded(Slots, Snaps, Required);

    auto AnyDepthAtLeast = [&Snaps](int32 Depth)
    {
        return Snaps.ContainsByPredicate([Depth](const TArray<FEntry>& Q) { return Q.Num() >= Depth; });
    };

    // The per-tick budget, shared by MakeRoomForEnqueue and ExportReady: one frame, two when a
    // backlog is ready, everything one slot from full (see CatchUpFramesPerTick).
    const bool bNoLimit = bUnlimited || bFlushed || AnyDepthAtLeast(QueueCapacity - 1);
    const int32 Budget = CountRequiredReady(Slots, Snaps, Required) >= BacklogReadyFrames ? CatchUpFramesPerTick : 1;
    const int32 Limit = bNoLimit ? MAX_int32 : FMath::Max(0, Budget - HandledThisTick);

    int32 Exported = 0;
    int32 Handled = 0;
    // Each iteration exports or drops one frame, i.e. removes at least one entry, so the loop
    // is bounded by the entries present; the guard is belt-and-braces against a queue that
    // does not remove what DiscardThrough is asked to.
    for (int32 Guard = 0; Guard < N * QueueCapacity + 8 && Handled < Limit; ++Guard)
    {
        int64 Candidate = INDEX_NONE;
        for (int32 i = 0; i < N; ++i)
        {
            if (Required[i] && Snaps[i].Num() > 0)
            {
                Candidate = Candidate == INDEX_NONE ? Snaps[i][0].Frame : FMath::Min(Candidate, Snaps[i][0].Frame);
            }
        }
        const int64* LandedAt = Candidate != INDEX_NONE ? RequiredLandedAtTick.Find(Candidate) : nullptr;
        const int32 Waited = LandedAt ? static_cast<int32>(Tick - *LandedAt) : 0;
        const bool bRelease = bForceRelease || AnyDepthAtLeast(QueueCapacity);
        // Which queues the candidate was captured with (RS ADR-0052: a segmentation frame drawn once has no second
        // picture, whatever its sensor's queues are now): one that it was not is neither waited for nor counted.
        TArray<bool, TInlineAllocator<8>> PartOf;
        for (int32 i = 0; i < N; ++i) { PartOf.Add(Candidate == INDEX_NONE || IsPart(Slots, i, Candidate)); }

        FDecision D = Decide(Snaps, Required, Waited, bFlushed, bRelease, PartOf);

        // A companion refused at enqueue (NoteEnqueueRefused) can never arrive: the frame does not
        // wait for it, and it is named missed, not timed out.
        if (const FRefusal* Ref = Refused.Find(D.Frame); Ref && Ref->Companions.Num() > 0)
        {
            auto IsRefused = [&](int32 i) { return !Required[i] && Ref->Companions.Contains(Slots[i].Name); };
            if (D.Action == EAction::Wait && D.bWaitingOnCompanion)
            {
                bool bWaitsOnlyOnRefused = true;
                for (int32 i = 0; i < N; ++i)
                {
                    bWaitsOnlyOnRefused &= (D.PerQueue[i] != ECompanion::Pending) || IsRefused(i);
                }
                if (bWaitsOnlyOnRefused)
                {
                    D = Decide(Snaps, Required, Waited, bFlushed, /*bReleasePending*/ true, PartOf);
                }
            }
            if (D.Action == EAction::Export)
            {
                for (int32 i = 0; i < N; ++i)
                {
                    if (D.PerQueue[i] == ECompanion::TimedOut && IsRefused(i)) { D.PerQueue[i] = ECompanion::Missed; }
                }
            }
        }

        if (D.Action == EAction::Wait)
        {
            break;
        }

        if (D.Action == EAction::DropFrame)
        {
            // A frame whose required part was refused at enqueue was counted then.
            const bool bCounted = DropAlreadyCounted(D.Frame);
            DiscardEverywhere(Slots, D.Frame, /*bCountAsDropped*/ true);
            if (!bCounted)
            {
                ++Stats.FramesDroppedIncomplete;
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("ReadbackRendezvous: frame %lld dropped whole - a required part %s"), D.Frame,
                    D.DropReason == EDropReason::RequiredFailed ? TEXT("failed its copy") :
                    D.DropReason == EDropReason::RequiredInFlight ? TEXT("never landed (flush timed out)") :
                                                                    TEXT("was never enqueued"));
            }
            SnapshotAll(Slots, Snaps);
            continue;
        }

        // A frame its export refused (no capture-time settings; or, on the frame worker, a gather the sensor does not
        // override or a submit refused, both programming errors) is not exported: not counted here, so it
        // is frames_unaccounted, a loss the session-end line names. Its channels are not counted either:
        // nothing of it went out. A frame the session's Drop policy dropped whole is counted as that, and nothing else.
        const EExportResult Result = Export(D.Frame, D.PerQueue);
        const bool bExported = Result == EExportResult::Exported;
        if (bExported)
        {
            ++Stats.FramesExported;
            bool bComplete = true;
            for (int32 i = 0; i < N; ++i)
            {
                // A pass the frame was captured without is no part of it: the frame is complete without it, and no
                // channel counts it (a frame drawn once in flight when its world switched to two draws, RS ADR-0052).
                if (Required[i] || D.PerQueue[i] == ECompanion::Matched || D.PerQueue[i] == ECompanion::NotPart)
                {
                    continue;
                }
                bComplete = false;
                FChannelStats& C = Stats.Channels.FindOrAdd(Slots[i].Name);
                ++C.ExportedWithout;
                switch (D.PerQueue[i])
                {
                    case ECompanion::Missed:     ++C.Missed; break;
                    case ECompanion::CopyFailed: ++C.CopyFailed; break;
                    default:                     ++C.TimedOut; break;
                }
            }
            Stats.FramesComplete += bComplete ? 1 : 0;
        }
        else if (Result == EExportResult::DroppedByPolicy)
        {
            ++Stats.FramesDroppedByPolicy;
        }
        else
        {
            ++Stats.FramesRefusedAtExport;
        }

        // What the export did not consume — a companion that did not make it, orphans — goes
        // now, so no queue keeps a frame the sensor has moved past.
        DiscardEverywhere(Slots, D.Frame, /*bCountAsDropped*/ false);
        Exported += bExported ? 1 : 0;
        ++Handled;
        SnapshotAll(Slots, Snaps);
    }

    if (bInSessionEndDrain)
    {
        Stats.FramesExportedAtSessionEnd += Exported;
    }
    else
    {
        ExportedThisTick += Exported;
        HandledThisTick += Handled;
        Stats.MaxFramesExportedInOneTick = FMath::Max(Stats.MaxFramesExportedInOneTick, ExportedThisTick);
    }
    return Exported;
}

void FReadbackRendezvous::MakeRoomForEnqueue(TArrayView<const FReadbackQueueSlot> Slots, FExportFn Export)
{
    TArray<TArray<FEntry>> Snaps;
    SnapshotAll(Slots, Snaps);
    auto FullQueue = [&Snaps]() -> int32
    {
        return Snaps.IndexOfByPredicate([](const TArray<FEntry>& Q) { return Q.Num() >= QueueCapacity; });
    };
    if (FullQueue() == INDEX_NONE)
    {
        return;
    }

    // Whatever is ready goes first, companions released: a slower tick beats a lost frame.
    Run(Slots, Export, /*bFlushed*/ false, /*bForceRelease*/ true, /*bUnlimited*/ true);
    SnapshotAll(Slots, Snaps);

    // Still full: nothing is ready (the GPU is behind). The enqueue would drop this queue's
    // oldest frame from THIS queue only, leaving the frame half-present in the others. Drop
    // it from every queue instead: a frame is whole or absent, and coverage sees absence.
    for (int32 Full = FullQueue(); Full != INDEX_NONE; Full = FullQueue())
    {
        const int64 Frame = Snaps[Full][0].Frame;
        const bool bCounted = DropAlreadyCounted(Frame);   // a required part refused at enqueue
        DiscardEverywhere(Slots, Frame, /*bCountAsDropped*/ true);
        if (!bCounted)
        {
            ++Stats.FramesDroppedOverflow;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("ReadbackRendezvous: queue '%s' full (%d) with nothing ready - frame %lld dropped whole"),
                *Slots[Full].Name, QueueCapacity, Frame);
        }
        SnapshotAll(Slots, Snaps);
    }
}

int32 FReadbackRendezvous::ExportReady(TArrayView<const FReadbackQueueSlot> Slots, bool bFlushed, FExportFn Export)
{
    return Run(Slots, Export, bFlushed, /*bForceRelease*/ false, /*bUnlimited*/ false);
}

int32 FReadbackRendezvous::DrainAtSessionEnd(TArrayView<const FReadbackQueueSlot> Slots, FExportFn Export)
{
    TArray<TArray<FEntry>> Snaps;
    SnapshotAll(Slots, Snaps);
    for (int32 i = 0; i < Slots.Num(); ++i)
    {
        Stats.Queues.FindOrAdd(Slots[i].Name).DepthAtSessionEnd = Snaps[i].Num();
    }
    bInSessionEndDrain = true;
    const int32 Exported = Run(Slots, Export, /*bFlushed*/ true, /*bForceRelease*/ false, /*bUnlimited*/ true);
    bInSessionEndDrain = false;

    // Nothing may outlive the session: a leftover (a companion whose frame was never exported)
    // would otherwise pair with the NEXT session's frame of the same number — numbering
    // restarts at 0, and a restart into the same folder does not Reset the queues.
    SnapshotAll(Slots, Snaps);
    TSet<int64> Frames;
    for (int32 i = 0; i < Slots.Num(); ++i)
    {
        if (Slots[i].bRequired)
        {
            for (const FEntry& E : Snaps[i]) { Frames.Add(E.Frame); }
        }
        int32 Ready = 0, Failed = 0, InFlight = 0;
        Slots[i].Queue->DiscardThrough(TNumericLimits<int64>::Max(), Ready, Failed, InFlight);
        Stats.Queues.FindOrAdd(Slots[i].Name).DiscardedAtSessionEnd += Ready + Failed + InFlight;
    }
    for (const TPair<int64, FRefusal>& R : Refused)
    {
        if (R.Value.bDropCounted) { Frames.Remove(R.Key); }   // counted as dropped already
    }
    Stats.FramesDiscardedAtSessionEnd += Frames.Num();
    RequiredLandedAtTick.Reset();
    Refused.Reset();
    return Exported;
}

void FReadbackRendezvous::NoteExportedWithoutQueues(int32 Count, bool bAtSessionEnd)
{
    Stats.FramesExported += Count;
    Stats.FramesComplete += Count;
    if (bAtSessionEnd)
    {
        Stats.FramesExportedAtSessionEnd += Count;
        return;
    }
    ExportedThisTick += Count;
    HandledThisTick += Count;
    Stats.MaxFramesExportedInOneTick = FMath::Max(Stats.MaxFramesExportedInOneTick, ExportedThisTick);
}

void FReadbackRendezvous::NoteLostWithoutQueues(int32 Count)
{
    Stats.FramesLostWithoutQueues += Count;
}

void FReadbackRendezvous::NoteExportedWithoutChannel(const FString& Channel, ECompanion Reason)
{
    FChannelStats& C = Stats.Channels.FindOrAdd(Channel);
    ++C.ExportedWithout;
    switch (Reason)
    {
        case ECompanion::Missed:     ++C.Missed; break;
        case ECompanion::TimedOut:   ++C.TimedOut; break;
        case ECompanion::CopyFailed: ++C.CopyFailed; break;
        default: break;
    }
}

// ============================================================================
// Reporting
// ============================================================================

int64 FReadbackRendezvous::FramesUnaccounted() const
{
    return Stats.FramesCaptured - Stats.FramesExported - Stats.FramesDroppedOverflow -
           Stats.FramesDroppedIncomplete - Stats.FramesLostWithoutQueues - Stats.FramesDroppedByPolicy -
           Stats.FramesDiscardedAtSessionEnd;
}

bool FReadbackRendezvous::LostAnything() const
{
    if (Stats.FramesDroppedOverflow > 0 || Stats.FramesDroppedIncomplete > 0 || Stats.FramesLostWithoutQueues > 0 ||
        Stats.FramesDiscardedAtSessionEnd > 0 || FramesUnaccounted() != 0 || Stats.Exports.FilesSkipped > 0)
    {
        return true;
    }
    for (const TPair<FString, FChannelStats>& C : Stats.Channels)
    {
        if (C.Value.ExportedWithout > 0) { return true; }
    }
    return false;
}

TSharedRef<FJsonObject> FReadbackRendezvous::StatsToJson(bool bFinal) const
{
    auto Int = [](int64 V) { return MakeShared<FJsonValueNumber>(static_cast<double>(V)); };

    TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetBoolField(TEXT("final"), bFinal);
    Root->SetField(TEXT("queue_capacity"), Int(QueueCapacity));
    Root->SetField(TEXT("frames_captured"), Int(Stats.FramesCaptured));
    Root->SetField(TEXT("frames_exported"), Int(Stats.FramesExported));
    Root->SetField(TEXT("frames_complete"), Int(Stats.FramesComplete));
    Root->SetField(TEXT("frames_exported_at_session_end"), Int(Stats.FramesExportedAtSessionEnd));
    Root->SetField(TEXT("frames_dropped_overflow"), Int(Stats.FramesDroppedOverflow));
    Root->SetField(TEXT("frames_dropped_incomplete"), Int(Stats.FramesDroppedIncomplete));
    Root->SetField(TEXT("frames_discarded_at_session_end"), Int(Stats.FramesDiscardedAtSessionEnd));
    Root->SetField(TEXT("frames_unaccounted"), Int(FramesUnaccounted()));
    Root->SetField(TEXT("max_frames_exported_in_one_tick"), Int(Stats.MaxFramesExportedInOneTick));
    Root->SetField(TEXT("files_skipped"), Int(Stats.Exports.FilesSkipped));
    Root->SetField(TEXT("export_waits"), Int(Stats.Exports.Waits));
    Root->SetNumberField(TEXT("export_wait_ms"), Stats.Exports.WaitMs);

    TSharedRef<FJsonObject> Channels = MakeShared<FJsonObject>();
    for (const TPair<FString, FChannelStats>& C : Stats.Channels)
    {
        TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
        O->SetField(TEXT("exported_without"), Int(C.Value.ExportedWithout));
        O->SetField(TEXT("missed"), Int(C.Value.Missed));
        O->SetField(TEXT("timed_out"), Int(C.Value.TimedOut));
        O->SetField(TEXT("copy_failed"), Int(C.Value.CopyFailed));
        Channels->SetObjectField(C.Key, O);
    }
    Root->SetObjectField(TEXT("channels"), Channels);

    TSharedRef<FJsonObject> Queues = MakeShared<FJsonObject>();
    for (const TPair<FString, FQueueStats>& Q : Stats.Queues)
    {
        TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
        O->SetField(TEXT("dropped_ready"), Int(Q.Value.DroppedReady));
        O->SetField(TEXT("dropped_failed"), Int(Q.Value.DroppedFailed));
        O->SetField(TEXT("dropped_in_flight"), Int(Q.Value.DroppedInFlight));
        O->SetField(TEXT("orphans_discarded"), Int(Q.Value.OrphansDiscarded));
        O->SetField(TEXT("discarded_at_session_end"), Int(Q.Value.DiscardedAtSessionEnd));
        O->SetField(TEXT("max_depth"), Int(Q.Value.MaxDepth));
        O->SetField(TEXT("depth_at_session_end"), Int(Q.Value.DepthAtSessionEnd));
        Queues->SetObjectField(Q.Key, O);
    }
    Root->SetObjectField(TEXT("queues"), Queues);
    return Root;
}

FString FReadbackRendezvous::SummaryLine() const
{
    FString Line = FString::Printf(
        TEXT("captured %lld, exported %lld (complete %lld, at session end %lld), dropped %lld (overflow %lld, incomplete %lld), ")
        TEXT("discarded at end %lld, UNACCOUNTED %lld, max %d/tick, files skipped by the export queue %lld ")
        TEXT("(waited for it %lld time(s), %.0f ms)"),
        Stats.FramesCaptured, Stats.FramesExported, Stats.FramesComplete, Stats.FramesExportedAtSessionEnd,
        Stats.FramesDroppedOverflow + Stats.FramesDroppedIncomplete, Stats.FramesDroppedOverflow,
        Stats.FramesDroppedIncomplete, Stats.FramesDiscardedAtSessionEnd, FramesUnaccounted(),
        Stats.MaxFramesExportedInOneTick, Stats.Exports.FilesSkipped, Stats.Exports.Waits, Stats.Exports.WaitMs);
    if (Stats.FramesLostWithoutQueues > 0)
    {
        Line += FString::Printf(TEXT("; lost outside the readback queues (the sensor's own pipeline) %lld"), Stats.FramesLostWithoutQueues);
    }
    if (Stats.FramesDroppedByPolicy > 0)
    {
        Line += FString::Printf(TEXT("; dropped whole by the session's backlog policy \"drop\" %lld"), Stats.FramesDroppedByPolicy);
    }
    if (Stats.FramesRefusedAtEnqueue > 0)
    {
        Line += FString::Printf(TEXT("; of the incomplete, a required part refused at enqueue %lld"), Stats.FramesRefusedAtEnqueue);
    }
    if (Stats.FramesRefusedAtExport > 0)
    {
        Line += FString::Printf(TEXT("; of the unaccounted, refused at export (no capture-time settings, or not computed: the Error at the refusal says which) %lld"),
            Stats.FramesRefusedAtExport);
    }
    for (const TPair<FString, FChannelStats>& C : Stats.Channels)
    {
        Line += FString::Printf(TEXT("; %s: without %lld (missed %lld, timed out %lld, copy failed %lld)"),
            *C.Key, C.Value.ExportedWithout, C.Value.Missed, C.Value.TimedOut, C.Value.CopyFailed);
    }
    for (const TPair<FString, FQueueStats>& Q : Stats.Queues)
    {
        Line += FString::Printf(TEXT("; queue %s: max depth %d, at end %d, dropped %lld ready / %lld failed / %lld in flight, ")
            TEXT("orphans %lld, discarded at end %lld"),
            *Q.Key, Q.Value.MaxDepth, Q.Value.DepthAtSessionEnd, Q.Value.DroppedReady, Q.Value.DroppedFailed,
            Q.Value.DroppedInFlight, Q.Value.OrphansDiscarded, Q.Value.DiscardedAtSessionEnd);
    }
    return Line;
}
