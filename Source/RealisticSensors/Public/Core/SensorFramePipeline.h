// ==========================================================================
// RealisticSensors Plugin - Sensor Frame Pipeline
// ==========================================================================
//
// PURPOSE:
//   The one way a sensor's frame goes from its capture to the sinks (RS ADR-0049), whatever the sensor's base class.
//   A sensor OWNS one FSensorFramePipeline (a member, made with `*this`) and tells it what only the sensor knows
//   through ISensorFrameSource. The pipeline does the rest:
//
//     at the capture   the sensor's settings are COPIED under the frame's number (RecordFrame)
//     when it landed   the frame's readbacks are paired (FReadbackRendezvous), and the frame is GATHERED on the game
//                      thread: its copy taken out, the sensor's own gather (ISensorFrameSource::GatherFrame)
//     off the thread   its computing runs on the frame worker (TSensorFrameWorker)
//     a capture later  it is DELIVERED on the game thread: its records to the sinks, its live view, its metadata
//
//   A frame that no readback queue holds (the DVS's, whose frames come back from its event generator; the LiDAR's,
//   whose rays are cast inside its capture) skips the pairing: the sensor gathers it itself and hands its computing
//   over (TakeFrameSettings, SubmitFrameCompute). The delivery, the order and the flush points are the same.
//
//   The class is no UObject and nothing of it is reflected. Everything runs on the game thread but a frame's
//   computing, which obeys the frame worker's rule (SensorFrameWorker.h).
//
// ONE CAPTURE, as a sensor with readback queues runs it (UCameraSensorBase::PerformCapture):
//
//     FScopedExportAccount Scope(Pipeline.GetRendezvous().GetExportAccount());
//     Pipeline.CollectFinishedFrames();       // what finished since the last capture goes out first
//     Pipeline.MakeRoomForCapture(Timing);    // a full queue exports what is ready, or drops a whole frame
//     Pipeline.RecordFrame(Timing.FrameNumber);
//     ... render, enqueue the readbacks (NoteEnqueueRefused for a refused one) ...
//     ... synchronous: flush the readback queues ...
//     Pipeline.ExportReady(Timing);           // gathers the frames that have landed
//     if (Timing.bSynchronous) { Pipeline.FlushFrameWorker(); }
//
// NOTE: the trace scopes keep the names they had in the camera base (RS_Camera_*), for every sensor on the pipeline:
//   ADR-0049's figures are given under them.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "Core/CapturedFrameStore.h"
#include "Core/ReadbackRendezvous.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorCoreTypes.h"
#include "Core/SensorFrameWorker.h"
#include "Core/SensorOutput.h"
#include "Core/SensorOutputTypes.h"
#include "Core/SensorSink.h"
#include "Core/SensorTimingTypes.h"

class FJsonObject;
class FSensorMetadataBuilder;
class ISensorInterface;

/** A frame the readback rendezvous decided to export. */
struct FReadbackFrame
{
    /** The frame to export — every required queue has it landed. */
    int64 Frame = INDEX_NONE;
    /** This tick's capture timing: a fallback only; the export uses the readback's own. */
    FSensorTimingInfo TimingInfo;
    /** Per slot, in ISensorFrameSource::GatherReadbackSlots order: its name and its state. */
    TArray<FString, TInlineAllocator<8>> SlotNames;
    TArray<FReadbackRendezvous::ECompanion, TInlineAllocator<8>> PerSlot;

    /** The named slot's entry for Frame landed and can be polled (required slots always).
     *  @param SlotName  The slot's name (FReadbackQueueSlot::Name), matched ignoring case
     *                   (FString's == with a TCHAR*).
     *  @return true when SlotNames holds the name and its PerSlot state is Matched; false for a
     *          name it does not hold, and for a slot that Missed, failed its copy or timed out. */
    bool Has(const TCHAR* SlotName) const
    {
        const int32 i = SlotNames.IndexOfByKey(SlotName);
        return i != INDEX_NONE && PerSlot.IsValidIndex(i) && PerSlot[i] == FReadbackRendezvous::ECompanion::Matched;
    }
};

/** What a frame's export reads of its sensor besides its pixels and its timing, copied when the
 *  frame is captured (FSensorFramePipeline::RecordFrame) and taken out by its export, ticks later: a
 *  setting changed while the frame is in flight applies from the frame captured after the change
 *  (testbed perf 3d, decision 3). Plain values, no pointer into the sensor or the world. The pose and
 *  the camera travel in the frame's FSensorTimingInfo instead. */
struct FSensorFrameSettings
{
    /** The identity the frame's records carry (FSensorOutput::ResolveIdentity). */
    FSensorRecordIdentity Identity;
    /** The sink list the frame's records go to (FSensorOutput::ResolveEmitTarget). */
    FSensorEmitTarget Target;
    /** The raster the sensor captured at: a camera sensor's ImageWidth x ImageHeight. */
    FIntPoint Raster = FIntPoint::ZeroValue;
    /** Which of the readback's formats the frame's pixels are: a camera sensor's bIsHDR. */
    bool bIsHDR = false;
    /** CommonSettings.bExportFrameMetadata. */
    bool bExportFrameMetadata = false;
    /** CommonSettings.MetadataSubfolder. */
    FString MetadataSubfolder;

    /** Sensor's settings now, but for the two only a picture has (Raster, bIsHDR: left at their defaults).
     *  @param Sensor  The sensor.
     *  @return Its identity, sink list and frame-metadata settings. Game thread. */
    static REALISTICSENSORS_API FSensorFrameSettings FromSensor(ISensorInterface& Sensor);
};

/** One record a frame emits, built by the frame's computing on the frame worker and handed to the sinks when
 *  the frame is delivered: an image (FSensorOutput::EmitFrameImage) or, with a DataEncoding, a data file
 *  (FSensorOutput::EmitFrameData: the DVS's event files, the LiDAR's point files). Every field of that call but the
 *  record identity and the sink list, which are the frame's capture-time settings (FSensorFrameOutput::Settings).
 *  Plain values and a thread-safe payload: made on any thread, emitted on the game thread. */
struct FSensorFrameRecord
{
    explicit FSensorFrameRecord(FSensorPayloadRef InPayload) : Payload(MoveTemp(InPayload)) {}

    /** The channel (the file sink's subfolder). */
    FString Channel;
    /** The file extension, without the dot. */
    FString Extension;
    /** An image: the pixels, an LdrImage or HdrImage payload. A data record: its Binary or Text bytes (may be
     *  deferred, FSensorPayload::MakeDeferredBinary / MakeDeferredText). */
    FSensorPayloadRef Payload;
    /** None: an image, and the fields below say how. Anything else: a data record of that encoding, and the fields
     *  below are not read, but for bAllowEmpty. */
    ESensorDataEncoding DataEncoding = ESensorDataEncoding::None;
    /** A data record: no bytes IS its data (FSensorOutput::EmitFrameData's bAllowEmpty: a LiDAR frame with no point is
     *  an empty .bin and .label file). false: a record with no bytes is refused. An image ignores it. */
    bool bAllowEmpty = false;
    /** What the pixels mean; of Payload's kind. */
    ESensorPixelEncoding Encoding = ESensorPixelEncoding::None;
    /** The file sink's encoding. */
    EImageExportFormat Format = EImageExportFormat::PNG;
    /** JPG quality. */
    int32 Quality = 90;
    /** The raster the frame was captured at (a camera sensor: UCameraSensorBase::GetFrameRaster at its gather). */
    FIntPoint Raster = FIntPoint::ZeroValue;
    /** The camera at capture (FSensorTimingInfo::CameraIntrinsics); unset for none. */
    TOptional<FSensorCameraIntrinsics> Camera;
};

/** A sensor's own part of a frame computed on the frame worker: what the frame's computing found that only that
 *  sensor's delivery reads (ISensorFrameSource::DeliverFrameMetadata). A sensor derives its own; plain values, safe to
 *  make and destroy on any thread. */
struct FSensorFrameExtension
{
    virtual ~FSensorFrameExtension() = default;
};

/** One frame computed on its sensor's frame worker: what the game thread hands to the sinks, the live view and the
 *  frame metadata when the frame is delivered. Safe to make and destroy on any thread (the frame worker's rule): no
 *  UObject, no pointer into the sensor. */
struct FSensorFrameOutput
{
    /** The frame's own timing: its readback's, as its capture stamped it. */
    FSensorTimingInfo Timing;
    /** The frame's capture-time settings, taken out of the store at its gather (the pipeline fills it). */
    FSensorFrameSettings Settings;
    /** The records to emit, in the order they are emitted. */
    TArray<FSensorFrameRecord, TInlineAllocator<2>> Records;
    /** The live view's pixels (an LdrImage payload at the frame's raster), when the live view was on at the gather;
     *  may be one of Records' payloads, shared. */
    TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> Visualization;
    /** The sensor's own part (FSensorFrameExtension), for its DeliverFrameMetadata; null for none. */
    TSharedPtr<const FSensorFrameExtension, ESPMode::ThreadSafe> Extension;
};

/** A frame's computing (TSensorFrameWorker's FCompute): runs on a pool thread, obeys the frame worker's rule
 *  (SensorFrameWorker.h), and returns the frame's finished output. */
using FSensorFrameCompute = TUniqueFunction<FSensorFrameOutput()>;

/**
 * What a sensor supplies to its FSensorFramePipeline: what only the sensor knows. Every function is called on the game
 * thread, by the sensor's own pipeline. UCameraSensorBase implements it for every camera sensor, USceneCaptureCubeSensor
 * and ULiDARSensor each for itself.
 */
class ISensorFrameSource
{
public:
    virtual ~ISensorFrameSource() = default;

    /** The sensor's class as its log lines name it.
     *  @return A name that outlives the call ("CameraSensorBase"). */
    virtual const TCHAR* GetFrameSourceClass() const = 0;

    /** The sensor's name for a log line.
     *  @return Its export name (ISensorInterface::GetSensorName). */
    virtual FString GetFrameSourceName() const = 0;

    /**
     * The queues one frame of this sensor is made of, primary first; the list must match what its capture enqueues this
     * tick. None for a sensor whose frames come from elsewhere (it hands them over itself: SubmitFrameCompute).
     * @param Out  Receives the slots; one with a null queue is left out.
     */
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const = 0;

    /** The sensor's settings now, as one frame's export reads them: the copy RecordFrame keeps for every sensor.
     *  @return The settings. */
    virtual FSensorFrameSettings MakeFrameSettings() = 0;

    /**
     * Copy what this frame's gather will read of the sensor beyond FSensorFrameSettings into a store of the sensor's own
     * (a TCapturedFrameStore), keyed by Frame. Called by RecordFrame after the pipeline's copy is made.
     * @param Frame  The captured frame's number.
     */
    virtual void RecordFrameSettings(int64 Frame) {}

    /**
     * Release the sensor's own copies of Frame, for a frame dropped by the session's Drop policy (ReleaseFrame).
     * @param Frame  The dropped frame.
     */
    virtual void ReleaseFrameSettings(int64 Frame) {}

    /**
     * Gather ONE frame the rendezvous decided on, inside the frame's settings (FSensorFramePipeline::GetFrameSettings):
     * poll each slot the frame Has() for exactly Frame.Frame (a poll issues render commands: it stays here), take the
     * sensor's own capture-time copies out of its stores, and hand back the frame's computing, which owns everything it
     * reads by value (the polled pixels, the copies) and touches nothing of the sensor. The pipeline adds the frame's
     * FSensorFrameSettings to its output. Whatever the gather leaves in a queue for that frame is discarded after it
     * returns.
     * @param Frame       The decided frame: its number, a fallback timing, and each slot's state.
     * @param OutCompute  Receives the computing; left unset when the poll found no data (nothing is submitted, and
     *                    the frame counts as exported, as an export that found none always did).
     * @return false when the frame is REFUSED (a capture-time copy of the sensor's own missing; an Error logged):
     *         it is not exported and counts as lost.
     */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) = 0;

    /**
     * Show a delivered frame's live-view pixels, after its records went out. A sensor with no live view does nothing.
     * @param Pixels  The frame's FSensorFrameOutput::Visualization.
     */
    virtual void ShowLiveView(const FSensorPayloadRef& Pixels) {}

    /**
     * The metadata step of a delivered frame, after its records and its live view went out, inside its settings.
     * @param Output       The delivered frame.
     * @param OutputFiles  The output_files entries of its records the file sink took, in emit order.
     */
    virtual void DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles) = 0;

    /**
     * One frame was delivered: its records, its live view and its metadata are out. In frame order, inside its settings.
     * Must not flush or collect the frame worker (it is handing frames out: a nested delivery is refused).
     * @param Output  The delivered frame (its records already handed to the sinks).
     */
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) {}
};

/**
 * A sensor's frames from capture to delivery (see the file comment). It owns the readback rendezvous, the capture-time
 * settings, the frame worker, the session's backlog policy and the account of what was dropped, waited for and lost.
 */
class REALISTICSENSORS_API FSensorFramePipeline
{
public:
    /** @param InSource  The sensor that owns this pipeline; it outlives it. Not called from here. */
    explicit FSensorFramePipeline(ISensorFrameSource& InSource);

    /** Never waits: a frame still in the frame worker is cancelled (one mid-run finishes and is dropped), the one place a
     *  gathered frame is not delivered. */
    ~FSensorFramePipeline();

    FSensorFramePipeline(const FSensorFramePipeline&) = delete;
    FSensorFramePipeline& operator=(const FSensorFramePipeline&) = delete;

    // ========================================================================
    // One capture
    // ========================================================================

    /** Deliver the frames the worker has finished, in frame order, without waiting (a capture's start), under this
     *  sensor's export account (FScopedExportAccount). */
    void CollectFinishedFrames();

    /**
     * Begin the capture's tick and make room for its frame in every queue: a full queue exports what is ready, then
     * loses a WHOLE frame rather than let the enqueue drop one part of it.
     * @param TimingInfo  This capture's timing.
     */
    void MakeRoomForCapture(const FSensorTimingInfo& TimingInfo);

    /**
     * Copy what Frame's export will read of the sensor: the settings every sensor has (MakeFrameSettings), then the
     * sensor's own (ISensorFrameSource::RecordFrameSettings). Once per capture, after the room-making export and before
     * the frame is rendered.
     * @param Frame  The captured frame's number (FSensorTimingInfo::FrameNumber), the key its export takes the copies by.
     */
    void RecordFrame(int64 Frame);

    /**
     * A readback was refused at its enqueue (FSensorAsyncReadback::EnqueueReadback false: no render-target resource): told
     * to the rendezvous under that slot's name and role (FReadbackRendezvous::NoteEnqueueRefused), so the frame is a named
     * drop (a required part) or exports without the channel as `missed` (a companion) — never `frames_unaccounted`. A
     * queue that is not one of the sensor's slots is not in the rendezvous's frame set: nothing is counted.
     * @param Queue  The queue that refused.
     * @param Frame  The frame it refused.
     */
    void NoteEnqueueRefused(const IReadbackRendezvousQueue& Queue, int64 Frame);

    /**
     * Export the readback frames that are ready: up to FReadbackRendezvous::CatchUpFramesPerTick, every frame under
     * pressure, and everything when TimingInfo.bSynchronous (the caller flushed the queues). Each is gathered for the
     * frame worker, or dropped whole by the session's Drop policy.
     * @param TimingInfo  This tick's capture timing; each exported frame gets it as FReadbackFrame::TimingInfo.
     * @return The frames exported.
     */
    int32 ExportReady(const FSensorTimingInfo& TimingInfo);

    /** Wait for and deliver every frame in the frame worker, in frame order, under this sensor's export account
     *  (FScopedExportAccount): a sensor's flush points (a synchronous capture, a session start or end, a path change,
     *  SetFrameCounter, teardown), and before it emits something that must follow the frames already gathered
     *  (segmentation's instance_map.json). Nothing in flight: does nothing. Never from inside a delivery
     *  (OnFrameDelivered): refused there, with an Error.
     *  @param bRoomPerFrame  Empty the export queue before each frame, as the session-end drain does. */
    void FlushFrameWorker(bool bRoomPerFrame = false);

    // ========================================================================
    // A frame no readback queue holds: the sensor gathers it and hands it over
    // ========================================================================

    /** Frame's capture-time settings out of the store: taken, or with bKeepSettings copied and left there. A frame with
     *  none: one Error naming the sensor and the frame.
     *  @param Frame          The frame.
     *  @param Out            Receives the settings; untouched when there are none.
     *  @param bKeepSettings  false: taken out (the frame's last step). true: copied and left, for a later step.
     *  @return false when no capture-time settings were held for Frame. */
    bool TakeFrameSettings(int64 Frame, FSensorFrameSettings& Out, bool bKeepSettings);

    /**
     * Hand one computing to the frame worker: the rendezvous's gathered frames go through it, and so does a sensor that
     * gathers its own (the DVS, the LiDAR). At the worker's cap it first waits for the oldest frame and delivers it ("wait",
     * testbed perf 3d decision 4: nothing is lost; counted, GetFrameWorkerWaitStats). The computing runs after every one submitted
     * before it, and its output is delivered in that order, with Settings as its capture-time settings.
     * @param Frame     The frame's number: the worker's key.
     * @param Settings  The frame's capture-time settings, taken (TakeFrameSettings) or copied: what its delivery emits with.
     * @param Compute   The frame's computing; obeys the frame worker's rule (SensorFrameWorker.h).
     * @return false (an Error) when the worker refused it.
     */
    bool SubmitFrameCompute(int64 Frame, FSensorFrameSettings&& Settings, FSensorFrameCompute&& Compute);

    /** For a session's Drop backlog policy: whether the frame worker can take Computings more without a cap wait, once
     *  the frames that have FINISHED computing are delivered (CollectFinishedFrames, when it reads fuller; it never waits).
     *  So "drop" drops only where "wait" would have blocked. Never called under Wait.
     *  @param Computings  The computings about to be handed over (the DVS: two for a frame with a source RGB output).
     *  @return true when that many fit. */
    bool MakeFrameWorkerRoom(int32 Computings);

    /** Release Frame's capture-time copies, the pipeline's and the sensor's own, for a frame the session's Drop policy
     *  dropped. A dropped frame's copy then never pushes a frame still in flight out of a store of fixed capacity.
     *  @param Frame  The dropped frame. */
    void ReleaseFrame(int64 Frame);

    // ========================================================================
    // Session
    // ========================================================================

    /** A new session's account begins (an init, a session start, a reroute): every count zero against this session's
     *  slots. The frame worker is made here, at the sensor's first. */
    void ResetSession();

    /** The sensor emptied its readback queues (a frame counter set, a path change, teardown): forget the emptied frames'
     *  companion deadlines and settings. Numbering may restart, so a frame number comes round again. */
    void OnQueuesReset();

    /**
     * Export every frame still in a readback queue at session end, with room made in the export queue before each. The
     * caller flushed the queues first, so nothing pending will still arrive, and flushes the frame worker after
     * (FlushFrameWorker with bRoomPerFrame).
     * @param LastTimingInfo  The timing of the sensor's last capture: each frame's fallback.
     */
    void DrainReadbacks(const FSensorTimingInfo& LastTimingInfo);

    /** The session's account in the log: its summary, a Warning when it lost data, and one more when its backlog policy
     *  dropped frames. */
    void LogSessionEnd() const;

    /** The `session_stats` object written to sensor_config.json: the rendezvous's account
     *  (FReadbackRendezvous::StatsToJson) and the frame worker's: `frame_worker_waits`, `frame_worker_wait_ms` (wall
     *  time) and `frames_dropped_by_policy`.
     *  @param bFinal  Whether the session has ended (the object's `final`).
     *  @return The object, new. */
    TSharedRef<FJsonObject> SessionStatsToJson(bool bFinal) const;

    /** Give the pipeline the session's backlog policy (ISensorInterface::SetSessionBacklogPolicy).
     *  @param Policy  The policy; Wait outside a session. */
    void SetBacklogPolicy(ESensorBacklogPolicy Policy) { SessionBacklogPolicy = Policy; }

    /** The session's backlog policy.
     *  @return What SetBacklogPolicy last gave; Wait before that. */
    ESensorBacklogPolicy GetBacklogPolicy() const { return SessionBacklogPolicy; }

    /** The frames dropped whole under the session's Drop policy (FReadbackRendezvous::FStats::FramesDroppedByPolicy).
     *  @return That count, this session's. */
    int64 GetFramesDroppedByPolicy() const { return Rendezvous.GetStats().FramesDroppedByPolicy; }

    // ========================================================================
    // The frame being exported
    // ========================================================================

    /** Whether a frame is being gathered or delivered now: GetFrameSettings has its settings.
     *  @return true inside a gather or a delivery. */
    bool IsInFrameExport() const { return ExportFrameSettings.IsSet(); }

    /**
     * The settings of the frame being gathered or delivered: the copy its capture made. Every per-frame emit reads them.
     * Outside such an export there are none, nothing may be emitted, and one Error says so.
     * @return The frame's copy; null (Error logged) outside a frame export.
     */
    const FSensorFrameSettings* GetFrameSettings() const;

    /**
     * Emit the metadata record of the frame being delivered, with the identity, sinks, folder and switch its capture
     * copied; nothing when that switch was off, or outside a frame export.
     * @param TimingInfo   The frame's own timing.
     * @param OutputFiles  Its output_files entries.
     * @param Populate     Fills the description before the files are added (the sensor's PopulateFrameMetadata).
     */
    void EmitFrameMetadata(const FSensorTimingInfo& TimingInfo, const TArray<FString>& OutputFiles,
        TFunctionRef<void(FSensorMetadataBuilder&)> Populate);

    // ========================================================================
    // State
    // ========================================================================

    /** Does the sensor hold a frame captured and not yet delivered? Such a frame is in one of two places: an entry in a
     *  readback queue the sensor lists now (landed or not; the rendezvous removes it when it exports, drops or
     *  loses the frame), or a frame the frame worker took and has not delivered. A session's end lands its own tail,
     *  so after it only a capture outside a session, or a session whose driver was destroyed before it ended, can leave
     *  one (this check covers both). The world asks its instance readers at a session
     *  start (USensorWorldSubsystem::NumberInstancesAgainAtSessionStart, RS ADR-0052 decision 12).
     *  NOTE: not const: a queue's snapshot refreshes its entries' readiness, as each tick's rendezvous does.
     *  @return true when either holds a frame. */
    bool HoldsUndeliveredFrame();

    /** The per-session rendezvous state and account: a sensor whose frames are in no queue counts them here
     *  (the DVS, the LiDAR).
     *  @return The rendezvous. */
    FReadbackRendezvous& GetRendezvous() { return Rendezvous; }

    /** The per-session rendezvous state and account, read only.
     *  @return The rendezvous. */
    const FReadbackRendezvous& GetRendezvous() const { return Rendezvous; }

    /** The cap waits of the frame worker since the session began (FSensorFrameWorkerWaitStats: a hand-over that found the
     *  worker full waited for its oldest frame), written as session_stats `frame_worker_waits` / `frame_worker_wait_ms`.
     *  @return The waits and their time. */
    FSensorFrameWorkerWaitStats GetFrameWorkerWaitStats() const
    {
        return FrameWorker ? FrameWorker->GetWaitStats() : FSensorFrameWorkerWaitStats();
    }

    // ========================================================================
    // Tests
    // ========================================================================

    /** Gather Frame and hand its computing to the frame worker: its capture-time settings taken, the sensor's
     *  GatherFrame, then the computing submitted under the frame's number (after waiting for room when the worker is
     *  full: the oldest frame is delivered, nothing is lost). Outside this class only a test calls it, for a frame it
     *  decides itself (under -nullrhi no readback lands).
     *  @param Frame  The decided frame: its number, a fallback timing, and each slot's state.
     *  @return false when the frame was refused (an Error logged). */
    bool GatherAndSubmitFrame(const FReadbackFrame& Frame);

    /** Test seam: deliver Output as the frame worker's delivery does, with Frame's capture-time settings taken out of
     *  the store into it (what the gather takes), for a test that drives a sensor's computing itself.
     *  @param Frame   The frame being delivered.
     *  @param Output  Its computed output; its Settings are replaced.
     *  @return false (an Error logged, nothing emitted) when no capture-time settings were held for Frame. */
    bool DeliverCapturedFrameForTest(int64 Frame, FSensorFrameOutput&& Output);

    /** Test seam: whether the pipeline holds Frame's capture-time settings.
     *  @param Frame  The frame.
     *  @return true when its copy is held. */
    bool HoldsFrameSettingsForTest(int64 Frame) const { return CapturedFrameSettings.Contains(Frame); }

    /** Test seam: the frame worker, to see whether its frames have finished computing (FRSFrameWorkerTestAccess).
     *  @return The worker; null before the sensor's first init or hand-over. */
    const FSensorFrameWorker* GetFrameWorkerForTest() const { return FrameWorker.Get(); }

private:
    /** The rendezvous's slots this tick: the sensor's, without a null queue. Noted in CurrentSlotNames. */
    TArray<FReadbackQueueSlot> TakeReadbackSlots();

    /** The rendezvous export callback: the frame's gather. Returns Refused when the frame
     *  was refused (no capture-time settings, or the gather refused it): the rendezvous counts
     *  it as lost, not exported; DroppedByPolicy when the session's backlog policy is Drop, the capture is not
     *  synchronous and the frame worker has no room: the frame is dropped whole, before its gather. */
    FReadbackRendezvous::EExportResult ExportDecidedFrame(int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot,
        const FSensorTimingInfo& TimingInfo);

    /** Run Export as a frame's export: Settings are the frame's capture-time settings (GetFrameSettings) for the
     *  length of the call, moved in and moved back out after, unchanged; whatever was set before (an outer
     *  frame's) is put back after. */
    void ExportWithFrameSettings(FSensorFrameSettings& Settings, TFunctionRef<void()> Export);

    /** Make FrameWorker when there is none yet. */
    void EnsureFrameWorker();

    /** One finished frame on the game thread, inside its own settings: its records emitted in order, the live view, its
     *  frame metadata with the files the emits returned. */
    void DeliverFrame(FSensorFrameOutput&& Output);

    /** Emit one record of a delivered frame (an image, or a data file), with the frame's capture-time identity and
     *  sinks (GetFrameSettings). Returns its output_files entry when the file sink took it, else empty. */
    FString EmitFrameRecord(const FSensorTimingInfo& TimingInfo, const FSensorFrameRecord& Record);

    ISensorFrameSource& Source;

    /** Per-session rendezvous state and stats (sensor_config.json `session_stats`). */
    FReadbackRendezvous Rendezvous;

    /** The backlog policy of the session that records the sensor (SetBacklogPolicy, from its capture driver);
     *  Wait outside a session. */
    ESensorBacklogPolicy SessionBacklogPolicy = ESensorBacklogPolicy::Wait;

    /** Each frame captured and not yet exported, with its settings (MakeFrameSettings), oldest first: the
     *  readback queues hold at most FSensorAsyncReadback::MaxPendingRequests frames, and twice that leaves
     *  room for frames that were dropped and never exported (as segmentation's tables). Emptied wherever
     *  the queues are reset: teardown, a path change, a frame counter set (OnQueuesReset). */
    TCapturedFrameStore<FSensorFrameSettings> CapturedFrameSettings{2 * FSensorAsyncReadback::MaxPendingRequests};

    /** The settings of the frame being gathered or delivered (GetFrameSettings); unset outside it. */
    TOptional<FSensorFrameSettings> ExportFrameSettings;

    /** Made at the sensor's first init (or its first submitted computing) with the readback queues' depth as its cap
     *  (EnsureFrameWorker says why). Destroyed with the pipeline. */
    TUniquePtr<TSensorFrameWorker<FSensorFrameOutput>> FrameWorker;

    /** The slot names of the last TakeReadbackSlots, for FReadbackFrame::Has(Name). */
    TArray<FString, TInlineAllocator<8>> CurrentSlotNames;
};
