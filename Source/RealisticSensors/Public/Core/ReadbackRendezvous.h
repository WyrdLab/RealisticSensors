// ==========================================================================
// RealisticSensors Plugin - Per-frame rendezvous across a sensor's readback queues
// ==========================================================================
//
// PURPOSE
//   A camera sensor can own several readback queues for ONE frame: the primary image, a
//   second required pass (segmentation's second stencil draw, for a frame drawn twice),
//   companion passes (the thermal material-id pass), or six cube faces. This class decides, each tick, which frames to export and with which
//   companions, and keeps every queue below FSensorAsyncReadback::MaxPendingRequests.
//
// THE RULES
//   - Frames export in order. Frame K is the oldest entry of the REQUIRED queues; it exports
//     once every required queue has K landed, and every COMPANION has K landed too — or can
//     never have it (Missed: K is absent and a newer entry exists, or its enqueue was refused —
//     NoteEnqueueRefused; CopyFailed), or K's own
//     deadline passed (CompanionTimeoutTicks capture ticks after all its required parts were
//     first seen landed — per frame, so frames behind it are not held up), or a queue is full
//     (TimedOut). A companion never stalls the frame.
//   - A required part that is missing or failed loses the WHOLE frame (never half a frame). One
//     refused at enqueue (NoteEnqueueRefused) loses it at once: a named drop, not "unaccounted".
//   - A queue a frame was captured WITHOUT (FReadbackQueueSlot::IsPartOfFrame false for it: a
//     segmentation frame drawn once, while its sensor's second-draw queue is listed) is not part of
//     that frame: the frame neither waits for it, nor is dropped for it, nor counts it (NotPart).
//   - Catch-up: one frame per tick, two when 3+ frames are ready (a backlog), ALL ready frames
//     when any queue is one slot from full. Nothing blocks on the GPU mid-session.
//   - Overflow is whole-frame: before a capture enqueues, a queue that is full has its
//     oldest frame dropped from EVERY queue (after exporting whatever is ready), so a frame
//     is either whole or absent, and coverage makes an absent frame loud.
//   - "Flushed" (a synchronous capture, the session-end drain): every queue was flushed, so
//     nothing pending will arrive — companions resolve at once, a required part still in
//     flight loses the frame.
//
// The decision core (Decide) is a pure static, and the stateful loop runs against an
// interface, so the automation tests drive both without an RHI — the PlanSeek pattern.
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorExportUtils.h"   // FExportAccount
#include "Templates/Function.h"

class FJsonObject;

/** One queue of a sensor's frame set. */
struct FReadbackQueueSlot
{
    IReadbackRendezvousQueue* Queue = nullptr;
    /** Stats key and, for a companion, the channel it carries ("material_type", "instance"). */
    FString Name;
    /** true: the frame cannot exist without it. false: a companion channel. */
    bool bRequired = true;
    /** Unset: the queue is part of every frame. Set: whether the frame of that number was captured with this queue's
     *  pass; a frame it says false for neither waits for it, nor is dropped for it, nor counts it (ECompanion::NotPart).
     *  Asked on the game thread, for a frame still queued, before the frame's export. A segmentation frame records at
     *  its capture whether it was drawn twice (RS ADR-0052). */
    TFunction<bool(int64 Frame)> IsPartOfFrame;
};

class REALISTICSENSORS_API FReadbackRendezvous
{
public:
    /** Every queue holds at most this many entries. */
    static constexpr int32 QueueCapacity = FSensorAsyncReadback::MaxPendingRequests;

    /** NOTE: the most frames exported in one tick outside pressure — this tick's frame plus
     *  one from the backlog. The second is spent only when a backlog exists (BacklogReadyFrames
     *  or more frames ready), so paired readback landings (two frames landing together every
     *  other tick, measured on S12) still export one frame per tick: the per-tick cost stays
     *  flat, and no frame exports later than the first of its pair did. After a backlog it
     *  drains until fewer than BacklogReadyFrames are ready, so up to one extra ready frame (a
     *  tick of latency, no loss) may remain for the rest of the session when landings arrive one
     *  per tick (paired landings clear it). A queue one slot from full lifts the limit (a
     *  slower tick beats a lost frame). */
    static constexpr int32 CatchUpFramesPerTick = 2;
    static constexpr int32 BacklogReadyFrames = 3;

    /** NOTE: the capture ticks a frame may wait for a companion, counted PER FRAME from the tick
     *  all of its required parts were first seen landed — so frame K+1 has been waiting while K
     *  did, and a companion that never arrives still lets one frame per tick through (a timer
     *  that restarted at each candidate exported about one frame per two ticks, leaving the
     *  full-queue release to keep up and nothing for a hitch). Measured:
     *  a readback lands 3-4 ticks after it is enqueued and a companion at most one tick
     *  after its primary. 2 covers that tick plus one of jitter; steady depth is then latency
     *  + 2 = 5-6, inside QueueCapacity (8) with 2-3 ticks of hitch headroom. A full queue
     *  releases a waiting companion earlier. */
    static constexpr int32 CompanionTimeoutTicks = 2;

    enum class EAction : uint8
    {
        Wait,       ///< Frame (if any) is not exportable yet.
        Export,     ///< Export Frame; PerQueue says which companions it has.
        DropFrame   ///< Frame can never be whole: discard it from every queue.
    };

    /** How a queue stands for the frame being exported. Required queues are always Matched. */
    enum class ECompanion : uint8
    {
        Matched,     ///< Landed; export it with the frame.
        Missed,      ///< Can never arrive (absent, newer present — or never enqueued, flushed — or refused at enqueue).
        CopyFailed,  ///< Its render-thread copy failed.
        TimedOut,    ///< Still pending: waited CompanionTimeoutTicks, a queue was full, or a
                     ///< flush timed out on it.
        NotPart,     ///< The frame was captured without this queue's pass (FReadbackQueueSlot::IsPartOfFrame):
                     ///< not waited for, not counted, not a loss; required or companion alike.
        Pending      ///< Decide-internal; never handed to an export.
    };

    /** Why a frame was dropped whole. */
    enum class EDropReason : uint8 { None, RequiredMissing, RequiredFailed, RequiredInFlight };

    struct FDecision
    {
        EAction Action = EAction::Wait;
        int64 Frame = INDEX_NONE;
        TArray<ECompanion, TInlineAllocator<8>> PerQueue;
        bool bWaitingOnCompanion = false;
        EDropReason DropReason = EDropReason::None;
    };

    /** The pure decision for the next frame (see THE RULES above).
     *  @param Snapshots        one per queue, oldest first
     *  @param Required         one per queue
     *  @param TicksWaited      ticks the candidate frame has already waited on a companion
     *  @param bFlushed         every queue was flushed: nothing pending will still arrive
     *  @param bReleasePending  a queue is full: export without a pending companion now
     *  @param PartOfCandidate  one per queue: whether the candidate frame (the oldest entry of the required
     *                          queues) was captured with that queue's pass; empty: every queue is part of it.
     *                          A queue that is not is NotPart: neither waited for, nor a reason to drop.
     *  @return The decision. Wait, with Frame INDEX_NONE when no required queue holds an entry, else
     *          with the candidate Frame (bWaitingOnCompanion when a companion holds it); Export, with
     *          PerQueue Matched for every required queue that is part of the frame, NotPart for a queue
     *          that is not, and Matched, Missed, CopyFailed or TimedOut for each other companion; or
     *          DropFrame, with DropReason. A companion refused at enqueue is not known here: the stateful
     *          loop applies NoteEnqueueRefused on top. */
    static FDecision Decide(TArrayView<const TArray<FReadbackEntrySnapshot>> Snapshots,
                            TArrayView<const bool> Required, int32 TicksWaited, bool bFlushed,
                            bool bReleasePending, TArrayView<const bool> PartOfCandidate = TArrayView<const bool>());

    /** What the export of one decided frame did with it (FExportFn). */
    enum class EExportResult : uint8
    {
        /** Exported (counted in FramesExported and FramesComplete, its channels' misses counted). */
        Exported,
        /** REFUSED (UCameraSensorBase: no capture-time settings held for it; or, for a sensor on the frame worker, the
         *  frame not computed: a gather not overridden, a submit refused): not counted as exported
         *  (FStats::FramesRefusedAtExport), so it shows as `frames_unaccounted` and in LostAnything, like any lost
         *  frame. */
        Refused,
        /** Dropped WHOLE by the session's Drop backlog policy before it was computed (ESensorBacklogPolicy: the frame
         *  worker had no room): counted in FStats::FramesDroppedByPolicy, not as exported, not as lost, its channels
         *  not counted. */
        DroppedByPolicy,
    };

    /** Export one decided frame and say what became of it (EExportResult). Whatever the result, its entries leave
     *  the queues: what the export did not consume is discarded as an exported frame's leftovers are. */
    using FExportFn = TFunctionRef<EExportResult(int64 Frame, TArrayView<const ECompanion> PerQueue)>;

    // ---- per-session statistics (written as sensor_config.json `session_stats`) ----

    struct FChannelStats
    {
        int64 ExportedWithout = 0;
        int64 Missed = 0;
        int64 TimedOut = 0;
        int64 CopyFailed = 0;
    };

    struct FQueueStats
    {
        int64 DroppedReady = 0;        ///< entries of whole frames dropped: landed
        int64 DroppedFailed = 0;       ///<   ... copy failed
        int64 DroppedInFlight = 0;     ///<   ... still in flight
        int64 OrphansDiscarded = 0;    ///< entries older than an exported frame (no frame of theirs was exported)
        int64 DiscardedAtSessionEnd = 0;  ///< entries left after the session-end drain
        int32 MaxDepth = 0;
        int32 DepthAtSessionEnd = 0;
    };

    struct FStats
    {
        int64 FramesCaptured = 0;      ///< capture ticks (BeginTick)
        int64 FramesDiscardedAtSessionEnd = 0;
        int64 FramesExported = 0;
        int64 FramesComplete = 0;
        int64 FramesExportedAtSessionEnd = 0;
        int64 FramesDroppedOverflow = 0;
        int64 FramesDroppedIncomplete = 0;
        /** Lost by a pipeline that is not a readback queue (NoteLostWithoutQueues). Not a key of
         *  StatsToJson: the sensor that reports them names them itself. */
        int64 FramesLostWithoutQueues = 0;
        /** Of FramesDroppedIncomplete: frames whose required part was refused at enqueue
         *  (NoteEnqueueRefused). Not a key of StatsToJson; SummaryLine names it. */
        int64 FramesRefusedAtEnqueue = 0;
        /** Frames decided for export whose export refused them (FExportFn returned false): not in
         *  FramesExported, so they are FramesUnaccounted. Not a key of StatsToJson; SummaryLine names it. */
        int64 FramesRefusedAtExport = 0;
        /** Frames dropped whole by the session's Drop backlog policy (ESensorBacklogPolicy) before they were computed:
         *  a frame its export answered DroppedByPolicy, or NoteDroppedByPolicy. Not a readback queue's drop, not a
         *  loss: not in FramesUnaccounted, not in LostAnything. Not a key of StatsToJson: the camera base writes it as
         *  `frames_dropped_by_policy` for a sensor on the frame worker (UCameraSensorBase::SessionStatsToJson). */
        int64 FramesDroppedByPolicy = 0;
        int32 MaxFramesExportedInOneTick = 0;
        /** What the export queue did to the files this sensor submitted (RS ADR-0041): a frame
         *  counted in FramesExported was HANDED to export; a file of it the queue refused is here,
         *  and so is the time the game thread waited for the queue on this sensor's files. */
        FExportAccount Exports;
        TMap<FString, FChannelStats> Channels;   // companions only
        TMap<FString, FQueueStats> Queues;       // every queue
    };

    /** Start a session: zero the stats and list the set's queues and channels, so every
     *  field is written even when it stays zero.
     *  @param Slots  The sensor's queues. Their stats are keyed by FReadbackQueueSlot::Name, a
     *                TMap<FString> key that ignores case: two names differing only in case share
     *                one entry. */
    void ResetSession(TArrayView<const FReadbackQueueSlot> Slots);

    /** The sensor emptied its queues without starting a session (SetFrameCounter): forget every
     *  frame's companion deadline, so a frame NUMBER that comes round again does not inherit the
     *  tick an emptied entry landed at (its companion would "time out" as its primary lands).
     *  Stats are kept: the emptied frames show as unaccounted. A reroute resets the whole
     *  session instead (ResetSession). Test: RealisticSensors.ReadbackRendezvous.QueueResetForgetsDeadlines. */
    void OnQueuesReset();

    /** A capture's enqueue into the queue named QueueName was REFUSED (FSensorAsyncReadback::
     *  EnqueueReadback returned false: no render-target resource or RHI texture; under NullRHI,
     *  every enqueue): Frame never enters that queue. The sensor calls this right after the refusal.
     *  - A REQUIRED part: the frame can never be whole, so it is dropped now — counted under
     *    frames_dropped_incomplete (and FramesRefusedAtEnqueue; no Warning per frame: the readback
     *    logs the cause, SummaryLine the count), once per frame however many of its parts were
     *    refused, and not again when the rule for a missing required part (EDropReason::RequiredMissing)
     *    later meets the frame in another queue — however many refused captures came between.
     *  - A companion: the frame exports without it as `missed` (it was never enqueued) as soon as
     *    its required parts landed, instead of waiting CompanionTimeoutTicks for an entry that
     *    cannot come and then counting it `timed_out`.
     *  Without this call a refused required part leaves its frame `frames_unaccounted`.
     *  Tests: RealisticSensors.ReadbackRendezvous.RefusedEnqueueIsADrop, .RefusalKeptWhileItsFrameIsQueued.
     *  @param Frame      The frame whose enqueue was refused.
     *  @param QueueName  The queue's FReadbackQueueSlot::Name, matched to the slots ignoring case
     *                    (FString ==); not read for a required part.
     *  @param bRequired  true for a required part, false for a companion; taken as given, not checked
     *                    against the slot. */
    void NoteEnqueueRefused(int64 Frame, const FString& QueueName, bool bRequired);

    /** One capture tick begins (companion waits are counted in these). */
    void BeginTick();

    /** Before a capture enqueues: if a queue is full, export what is ready (companions
     *  released), then drop the oldest frame of any still-full queue from every queue.
     *  @param Slots   The sensor's queues.
     *  @param Export  Called once per frame decided for export, oldest first, with the frame and each
     *                 queue's ECompanion (in Slots order); not called when no queue is full. */
    void MakeRoomForEnqueue(TArrayView<const FReadbackQueueSlot> Slots, FExportFn Export);

    /** After a capture enqueued (or at session end with bFlushed): export ready frames under
     *  the catch-up budget. Returns the number exported.
     *  @param Slots     The sensor's queues; none exports nothing.
     *  @param bFlushed  Every queue was flushed (see THE RULES); it also lifts the per-tick budget.
     *  @param Export    Called once per frame decided for export, oldest first, with the frame and each
     *                   queue's ECompanion (in Slots order).
     *  @return The number of frames exported by this call (frames dropped whole, and frames whose export
     *          refused them, are not counted). A refused frame still spends the per-tick budget. */
    int32 ExportReady(TArrayView<const FReadbackQueueSlot> Slots, bool bFlushed, FExportFn Export);

    /** The session-end drain: records each queue's depth, then ExportReady(bFlushed=true).
     *  Then every entry still queued is discarded (counted per queue as discarded_at_session_end,
     *  and its frame, when a required queue held it and its drop was not counted at enqueue, as
     *  frames_discarded_at_session_end), and the deadlines and refusals are forgotten.
     *  @param Slots   The sensor's queues.
     *  @param Export  Called once per frame decided for export, oldest first, with the frame and each
     *                 queue's ECompanion (in Slots order).
     *  @return The number of frames the drain exported (refused ones not counted), with no per-tick budget. */
    int32 DrainAtSessionEnd(TArrayView<const FReadbackQueueSlot> Slots, FExportFn Export);

    /** A sensor that exports without readback queues (DVS: its generator) counts its frames
     *  here, so its session_stats are not all zero.
     *  @param Count          Frames exported, each counted complete; added as given (not checked).
     *  @param bAtSessionEnd  true to count them as exported at session end (and not toward this
     *                        tick's count); false to count them in this tick. */
    void NoteExportedWithoutQueues(int32 Count, bool bAtSessionEnd);

    /** ...and the frames its generator LOST for a reason it knows. Counted, so that
     *  `frames_unaccounted` stays 0 for them and LostAnything sees them — but NOT under
     *  `frames_dropped_overflow` / `frames_dropped_incomplete`: those say a READBACK QUEUE lost
     *  a frame, and this sensor's frames use none. The sensor writes them under keys of its own
     *  (UDVSSensor::SessionStatsToJson: `generator_*`).
     *  Test: RealisticSensors.DVS.Synchronous.GeneratorDropsAreNamed.
     *  @param Count  Frames lost; added as given to FramesLostWithoutQueues (not checked). */
    void NoteLostWithoutQueues(int32 Count);

    /** ...and the frames it dropped whole by the session's Drop backlog policy before they were computed (the DVS:
     *  at its capture, before its generator took the frame). Counted in FramesDroppedByPolicy, so that
     *  `frames_unaccounted` stays 0 for them; not a loss (LostAnything does not see them).
     *  @param Count  Frames dropped; added as given (not checked). */
    void NoteDroppedByPolicy(int32 Count) { Stats.FramesDroppedByPolicy += Count; }

    /** A frame exported without a part that is not one of this rendezvous's queues — the DVS source RGB, read back
     *  through the sensor's own queue. Counted in the channel `Channel` (session_stats `channels`, SummaryLine,
     *  LostAnything) as a companion queue's missing part is, under the reason given.
     *  Test: RealisticSensors.DVS.Synchronous.SourceRgbLossCountedOnceAtExport.
     *  @param Channel  The channel's name, as written under `channels`.
     *  @param Reason   Why the part is missing: Missed, TimedOut or CopyFailed; any other value counts the frame
     *                  under `exported_without` only. */
    void NoteExportedWithoutChannel(const FString& Channel, ECompanion Reason);

    /** Make a channel appear in this session's statistics (all counts 0) before any loss, so that a sensor whose
     *  part may be lost always writes it.
     *  @param Channel  The channel's name, as written under `channels`. */
    void DeclareChannel(const FString& Channel) { Stats.Channels.FindOrAdd(Channel); }

    /** This session's statistics so far.
     *  @return The stats, a reference to this rendezvous's own. */
    const FStats& GetStats() const { return Stats; }

    /** The session's export account, for the sensor's FScopedExportAccount around the code that
     *  exports its frames. ResetSession zeroes it in place.
     *  @return The account, a reference to FStats::Exports. */
    FExportAccount& GetExportAccount() { return Stats.Exports; }

    /** Frames with a companion deadline running (RequiredLandedAtTick). For the automation
     *  test that SetFrameCounter forgets them (RealisticSensors.CameraSensor.SetFrameCounterForgetsDeadlines).
     *  @return The number of frames with a deadline recorded. */
    int32 NumFrameDeadlines() const { return RequiredLandedAtTick.Num(); }

    /** Frames captured and neither exported, dropped, lost outside the queues for a known reason
     *  (NoteLostWithoutQueues), nor discarded at session end: a loss no rule saw (a reroute's
     *  Reset, a resolution change, a required enqueue that never happened and was not reported
     *  through NoteEnqueueRefused), or a frame its export refused (FramesRefusedAtExport).
     *  @return FramesCaptured minus FramesExported, FramesDroppedOverflow, FramesDroppedIncomplete,
     *          FramesLostWithoutQueues, FramesDroppedByPolicy and FramesDiscardedAtSessionEnd; not clamped, so it reads
     *          negative when more frames were counted out than capture ticks began. */
    int64 FramesUnaccounted() const;

    /** Frames dropped, unaccounted or discarded, or exported without a channel, or a file the
     *  export queue refused.
     *  @return true when any is non-zero: FramesDroppedOverflow, FramesDroppedIncomplete,
     *          FramesLostWithoutQueues, FramesDiscardedAtSessionEnd, FramesUnaccounted (negative
     *          included), a channel's ExportedWithout, or Exports.FilesSkipped. */
    bool LostAnything() const;

    /** The `session_stats` object. Every field, always. `final` is false until the session's
     *  end rewrite: until then the numbers are not the session's (readers treat them as unknown).
     *  @param bFinal  Written as `final`.
     *  @return The object: `final`, `queue_capacity`, the `frames_*` counts, `frames_unaccounted`,
     *          `max_frames_exported_in_one_tick`, `files_skipped`, `export_waits`, `export_wait_ms`,
     *          and `channels` (one object per companion) and `queues` (one per queue), keyed by
     *          queue name. */
    TSharedRef<FJsonObject> StatsToJson(bool bFinal) const;

    /** One line for the session-end log.
     *  @return The frame counts and the export queue's; then the frames lost outside the queues, those
     *          refused at enqueue and those refused at export, each only when non-zero; then each
     *          companion's and each queue's. */
    FString SummaryLine() const;

private:
    int32 Run(TArrayView<const FReadbackQueueSlot> Slots, FExportFn Export, bool bFlushed,
              bool bForceRelease, bool bUnlimited);
    void SnapshotAll(TArrayView<const FReadbackQueueSlot> Slots,
                     TArray<TArray<FReadbackEntrySnapshot>>& Out);
    void EnsureSlots(TArrayView<const FReadbackQueueSlot> Slots);
    void DiscardEverywhere(TArrayView<const FReadbackQueueSlot> Slots, int64 Frame, bool bCountAsDropped);
    /** Record, per frame, the tick all its required parts were first seen landed (a part the frame was captured
     *  without, IsPart, is not waited for). */
    void NoteRequiredLanded(TArrayView<const FReadbackQueueSlot> Slots, TArrayView<const TArray<FReadbackEntrySnapshot>> Snaps,
                            TArrayView<const bool> Required);
    /** Frames whose required parts have all landed. */
    static int32 CountRequiredReady(TArrayView<const FReadbackQueueSlot> Slots,
                                    TArrayView<const TArray<FReadbackEntrySnapshot>> Snaps, TArrayView<const bool> Required);
    /** Whether Frame was captured with the pass of Slots[Queue] (FReadbackQueueSlot::IsPartOfFrame; unset: yes). */
    static bool IsPart(TArrayView<const FReadbackQueueSlot> Slots, int32 Queue, int64 Frame)
    {
        return !Slots[Queue].IsPartOfFrame || Slots[Queue].IsPartOfFrame(Frame);
    }

    FStats Stats;
    int64 Tick = 0;
    /** Frames exported this tick (MaxFramesExportedInOneTick). */
    int32 ExportedThisTick = 0;
    /** Frames handed to the export this tick, refused ones included: the per-tick budget counts these, so
     *  a refused frame does not let one more through (the export's timing is the one without refusals). */
    int32 HandledThisTick = 0;
    /** Frame -> tick its required parts were first all seen landed (its companion deadline). */
    TMap<int64, int64> RequiredLandedAtTick;
    bool bInSessionEndDrain = false;

    /** What NoteEnqueueRefused was told about one frame: its drop was counted there (a required
     *  part was refused), and the companions that were refused. */
    struct FRefusal
    {
        bool bDropCounted = false;
        TArray<FString, TInlineAllocator<2>> Companions;
    };
    /** Frame -> its refusals, while a queue may still hold the frame: none older than the oldest
     *  frame queued, or than LastRefusedFrame with every queue empty (PruneRefusals), and none at
     *  or before a dropped or exported frame (DiscardEverywhere). */
    TMap<int64, FRefusal> Refused;
    int64 LastRefusedFrame = 0;
    void PruneRefusals(TArrayView<const TArray<FReadbackEntrySnapshot>> Snaps);
    bool DropAlreadyCounted(int64 Frame) const
    {
        const FRefusal* R = Refused.Find(Frame);
        return R && R->bDropCounted;
    }
};
