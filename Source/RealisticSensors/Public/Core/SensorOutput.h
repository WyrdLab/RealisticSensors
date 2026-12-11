// ==========================================================================
// RealisticSensors Plugin - Sensor Output (the one emit path)
// ==========================================================================
//
// PURPOSE:
//   FSensorOutput::Emit is where a sensor's record meets the sinks. It resolves the sink
//   list for the sensor along the existing ESensorControlMode ladder and hands the record
//   to each sink in order:
//
//     Mode            List read
//     World           USensorWorldSubsystem::Sinks
//     Group           USensorController::Sinks (the sensor's target controller)
//     Manual          FSensorCommonSettings::Sinks
//
//   An owner that is missing up the ladder (no controller on a Group sensor) falls back to
//   the sensor's own list. Session-level records (FrameCosts, TrackedActors) belong to the
//   world subsystem and go through EmitSession.
//
//   The Make* builders fill a record's identity and capture time from the sensor and the
//   frame's timing — one place, so every record of a frame carries the same CaptureEndNs (the
//   join key) and frame number (ADR-0034). EmitFrameImage is the one way a sensor emits an
//   image, whichever base class it has (RS ADR-0040).
//
//   Emit is the ONLY way a sensor's output leaves it (RS ADR-0040, carried out): no sensor
//   writes a file. Whatever reaches a disk was written by the "files" sink from a record, and a
//   sink list without "files" writes nothing (the testbed's stages/scripts/verify_sink_routing.py).
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorSink.h"
#include "Core/SensorTimingTypes.h"
#include "UObject/ObjectKey.h"

class FSensorMetadataBuilder;
class ISensorInterface;
class USensorWorldSubsystem;

/** What happened to one emitted record. */
struct REALISTICSENSORS_API FSensorEmitResult
{
    /** Resolved, registered sinks that accepted the record (Consume returned true). */
    TArray<FName, TInlineAllocator<4>> Accepted;
    /** Resolved, registered sinks that dropped it or failed (Consume returned false).
     *  Unknown names are a configuration error reported at resolution, not listed here. */
    TArray<FName, TInlineAllocator<4>> Refused;

    /** The sink was asked and accepted.
     *  @param Sink  The sink's name; an FName, so compared ignoring case.
     *  @return true when Sink is in Accepted. */
    bool WasAcceptedBy(FName Sink) const { return Accepted.Contains(Sink); }
    /** The sink was asked and refused. False when it was not in the resolved list at all —
     *  the case a caller must not report as that sink's failure.
     *  @param Sink  The sink's name; an FName, so compared ignoring case.
     *  @return true when Sink is in Refused. */
    bool WasRefusedBy(FName Sink) const { return Refused.Contains(Sink); }
    /** Every sink that was asked took it (vacuously true for an empty list).
     *  @return true when Refused is empty (also when no listed sink is registered). */
    bool AllAccepted() const { return Refused.Num() == 0; }

    /** A Rows record: the account of its table from each sink that keeps the table as a file
     *  (ISensorSink::GetTableAccount) — the file sink, when it is in the list. */
    TArray<TPair<FName, FSensorTableAccount>, TInlineAllocator<1>> TableAccounts;
    /** One sink's entry of TableAccounts.
     *  @param Sink  The sink's name; an FName, so compared ignoring case.
     *  @return Its account, a pointer into TableAccounts; null when that sink gave none. */
    const FSensorTableAccount* FindTableAccount(FName Sink) const
    {
        const TPair<FName, FSensorTableAccount>* Found = TableAccounts.FindByPredicate(
            [Sink](const TPair<FName, FSensorTableAccount>& Entry) { return Entry.Key == Sink; });
        return Found ? &Found->Value : nullptr;
    }
};

/** Who a sensor's records say they are from: the identity every record builder stamps
 *  (FSensorOutput::ResolveIdentity). Plain values, so it can be taken when a frame is captured and
 *  stamped on that frame's records when it is exported. */
struct REALISTICSENSORS_API FSensorRecordIdentity
{
    /** FSensorOutputRecord::HostName: the running session's host name for the sensor, else asked
     *  of the host actor; "Unknown" with no host. */
    FString HostName;
    /** FSensorOutputRecord::SensorName (ISensorInterface::GetSensorName). */
    FString SensorName;
    /** FSensorOutputRecord::ExportBasePath (ISensorInterface::GetExportBasePath). */
    FString ExportBasePath;
    /** FSensorOutputRecord::SessionKey: the running session that holds the sensor; 0 for none. */
    uint64 SessionKey = 0;
};

/** Where a sensor's records go: its resolved sink list and the list's owner
 *  (FSensorOutput::ResolveEmitTarget). Plain values, like FSensorRecordIdentity. */
struct REALISTICSENSORS_API FSensorEmitTarget
{
    /** The sink names, in list order (FSensorOutput::ResolveSinks). Inline for up to four: a copy
     *  of a usual list allocates nothing. */
    TArray<FName, TInlineAllocator<4>> Sinks;
    /** The list's owner (ResolveSinks' OutOwner), by key: what the once-per-owner diagnostics are
     *  keyed on. Resolved to the object only to name it in a log line, on the game thread. */
    FObjectKey OwnerKey;
};

struct REALISTICSENSORS_API FSensorOutput
{
    // ---- emit --------------------------------------------------------------------------

    /** Hand a sensor's record to every sink resolved for that sensor. Game thread.
     *  @param Sensor  The emitting sensor; its list is ResolveSinks'.
     *  @param Record  The record; one with no payload is a programming error (a check, first, for a
     *                 Rows record too). A record of a running session (a non-zero SessionKey) is
     *                 counted for the session-end log.
     *  @return Which sinks of the list, in list order, accepted and refused it; a listed name no
     *          module registered is in neither (an Error once per name), and an empty list leaves
     *          both empty (a Warning once per owner per session). */
    static FSensorEmitResult Emit(ISensorInterface& Sensor, const FSensorOutputRecord& Record);

    /** Emit with a sink list resolved earlier (ResolveEmitTarget): a frame's records go to the
     *  list the frame was captured under. Game thread.
     *  @param Target  The sink list and its owner.
     *  @param Record  As Emit's.
     *  @return As Emit's. */
    static FSensorEmitResult Emit(const FSensorEmitTarget& Target, const FSensorOutputRecord& Record);

    /** Hand a session-level record to the world subsystem's sinks. Game thread.
     *  @param World   The world subsystem; its Sinks are the list.
     *  @param Record  The record; one with no payload is a programming error (check).
     *  @return As Emit's. The record is not counted for the session-end log. */
    static FSensorEmitResult EmitSession(const USensorWorldSubsystem& World, const FSensorOutputRecord& Record);

    /**
     * Build ONE per-frame image record of Sensor (MakeFrameImageRecord) and hand it to the
     * sensor's sinks: the one way a sensor emits an image, for both sensor bases —
     * UCameraSensorBase::EmitImageChannel / EmitHdrChannel call it, and so does a USensorBase
     * sensor that produces images (USceneCaptureCubeSensor's faces). The caller moves its pixels
     * into Payload (FSensorPayload::MakeLdr / MakeHdr); one payload may be emitted under several
     * channels without a copy. Camera is the camera the image was taken with AT CAPTURE, unset
     * for an image that is not one camera's view (FSensorOutputRecord::CameraIntrinsics).
     * Returns the record's file relative to the export folder when the FILE sink took it — the
     * frame's output_files entry, a file-mode notion — else empty. Game thread.
     * Tests: RealisticSensors.Sink.RecordsFromCubeFrame, .RecordsFromDVSFrame, .RecordsFromDepthFrame.
     *
     * @param Sensor     The emitting sensor.
     * @param Timing     The frame's timing: the record takes its FrameNumber, CaptureStartNs and
     *                   CaptureEndNs.
     * @param Channel    The channel (the file sink's subfolder).
     * @param Extension  The file extension, without the dot.
     * @param Payload    The pixels, an LdrImage or HdrImage payload.
     * @param Width      Image width in pixels; not checked against the payload.
     * @param Height     Image height in pixels; not checked against the payload.
     * @param Encoding   What the pixels mean; one not of Payload's kind is a programming error
     *                   (checkf).
     * @param Camera     The camera at capture, copied into the record; unset for no camera.
     * @param Format     The file sink's encoding of an LdrImage.
     * @param Quality    JPG quality, passed on as given.
     * @return The record's GetRelativeFilePath when the "files" sink accepted it; empty otherwise.
     */
    static FString EmitFrameImage(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        int32 Width, int32 Height, ESensorPixelEncoding Encoding, const TOptional<FSensorCameraIntrinsics>& Camera,
        EImageExportFormat Format = EImageExportFormat::PNG, int32 Quality = 90);

    /**
     * EmitFrameImage with the identity and the sink list resolved earlier (ResolveIdentity,
     * ResolveEmitTarget), not read from the sensor now: what a frame exported ticks after its
     * capture uses, so its records say what was true at the capture. Game thread.
     *
     * @param Identity   The record identity, copied into the record.
     * @param Target     The sink list the record is handed to.
     * @param Timing     As EmitFrameImage's.
     * @param Channel    As EmitFrameImage's.
     * @param Extension  As EmitFrameImage's.
     * @param Payload    As EmitFrameImage's.
     * @param Width      As EmitFrameImage's.
     * @param Height     As EmitFrameImage's.
     * @param Encoding   As EmitFrameImage's.
     * @param Camera     As EmitFrameImage's.
     * @param Format     As EmitFrameImage's.
     * @param Quality    As EmitFrameImage's.
     * @return As EmitFrameImage's.
     */
    static FString EmitFrameImage(const FSensorRecordIdentity& Identity, const FSensorEmitTarget& Target,
        const FSensorTimingInfo& Timing, const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        int32 Width, int32 Height, ESensorPixelEncoding Encoding, const TOptional<FSensorCameraIntrinsics>& Camera,
        EImageExportFormat Format = EImageExportFormat::PNG, int32 Quality = 90);

    /**
     * EmitFrameImage's twin for a per-frame DATA file — a point cloud, a label file, a .flo, an
     * event file (RS ADR-0040 step 4): build ONE Text / Binary record of Sensor tagged with what
     * its bytes are (MakeFrameDataRecord) and hand it to the sensor's sinks. For both sensor
     * bases, like EmitFrameImage. The payload is the encoded file, moved in by the caller — or a
     * deferred one (FSensorPayload::MakeDeferred*) when the encode must not run on the game
     * thread. bAllowEmpty: no bytes IS the data (FSensorOutputRecord::bAllowEmpty). Returns the
     * frame's output_files entry when the FILE sink took the record, else empty. Game thread.
     * Tests: RealisticSensors.Sink.RecordsFromLiDARFrame, .RecordsFromFlowFrame, .RecordsFromDVSFrame.
     *
     * @param Sensor       The emitting sensor.
     * @param Timing       The frame's timing: the record takes its FrameNumber, CaptureStartNs and
     *                     CaptureEndNs.
     * @param Channel      The channel (the file sink's subfolder).
     * @param Extension    The file extension, without the dot.
     * @param Payload      The bytes, a Text or Binary payload (deferred or not).
     * @param Encoding     What the bytes are; None, or a tag not of Payload's kind, is a programming
     *                     error (checkf).
     * @param bAllowEmpty  Set as the record's bAllowEmpty.
     * @return The record's GetRelativeFilePath when the "files" sink accepted it; empty otherwise.
     */
    static FString EmitFrameData(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        ESensorDataEncoding Encoding, bool bAllowEmpty = false);

    /**
     * EmitFrameData with the identity and the sink list resolved earlier (ResolveIdentity,
     * ResolveEmitTarget), as the EmitFrameImage overload that takes them: what a frame exported ticks
     * after its capture uses. Game thread.
     *
     * @param Identity     The record identity, copied into the record.
     * @param Target       The sink list the record is handed to.
     * @param Timing       As EmitFrameData's.
     * @param Channel      As EmitFrameData's.
     * @param Extension    As EmitFrameData's.
     * @param Payload      As EmitFrameData's.
     * @param Encoding     As EmitFrameData's.
     * @param bAllowEmpty  As EmitFrameData's.
     * @return As EmitFrameData's.
     */
    static FString EmitFrameData(const FSensorRecordIdentity& Identity, const FSensorEmitTarget& Target,
        const FSensorTimingInfo& Timing, const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        ESensorDataEncoding Encoding, bool bAllowEmpty = false);

    /**
     * The sink list that applies to Sensor (see the ladder above). OutOwner is the object the
     * list belongs to, for once-per-owner diagnostics. The reference is valid for the call.
     *
     * @param Sensor    The sensor.
     * @param OutOwner  Receives the list's owner: the world subsystem, the target controller, or
     *                  the sensor's own object.
     * @return That owner's Sinks: by the sensor's mode alone (FSensorInterfaceUtils::FindOwnerByMode),
     *         not by the session that holds it.
     */
    static const TArray<FName>& ResolveSinks(ISensorInterface& Sensor, const UObject*& OutOwner);

    /** A copy of the sink list that applies to Sensor now, and its owner (ResolveSinks), to emit
     *  with later (Emit with a target).
     *  @param Sensor  The sensor.
     *  @return The list and its owner's key. */
    static FSensorEmitTarget ResolveEmitTarget(ISensorInterface& Sensor);

    /** The identity Sensor's records carry now (what every Make*Record of the sensor stamps), to
     *  stamp on records built later (MakeFrameRecord with an identity). Outside a running session
     *  the host name is asked of the host actor, and recorded in the name ledger, per call.
     *  @param Sensor  The sensor.
     *  @return Its host name, sensor name, export folder and running session's key. */
    static FSensorRecordIdentity ResolveIdentity(ISensorInterface& Sensor);

    /**
     * Tell each sink in Owner's list a session opened / closed. Also scopes Owner's
     * once-per-session diagnostics (empty list, a non-file sink's refusals): Started re-arms
     * them, Ended reports the refusal counts.
     *
     * @param Sinks    Owner's sink list; each registered sink in it is told, in list order (a name
     *                 no module registered is skipped, with an Error once per name).
     * @param Owner    The list's owner, whose diagnostics are re-armed.
     * @param Session  The session, passed to each sink's OnSessionStarted.
     */
    static void NotifySessionStarted(const TArray<FName>& Sinks, const UObject* Owner, const FSensorSinkSession& Session);
    /** NotifySessionStarted's closing half. Before the sinks are told, it logs Owner's refusal
     *  counts, one line per sensor of the session with what it emitted (keyed by
     *  Session.SessionKey), and drops the session's pinned game viewport state (AddProvenance).
     *  @param Sinks    Owner's sink list; each registered sink in it is told, in list order.
     *  @param Owner    The list's owner, whose refusal counts are logged and cleared.
     *  @param Session  The session, passed to each sink's OnSessionEnded. */
    static void NotifySessionEnded(const TArray<FName>& Sinks, const UObject* Owner, const FSensorSinkSession& Session);

    /**
     * The provenance every sensor_config.json carries, beside the sensor's own fields:
     *   sinks       { "<name>": ISensorSink::DescribeSession, ... } for the sensor's resolved list;
     *               { "registered": false } for a listed name no module registered
     *   time_owner  who owns the thermal time of day in the sensor's world: an IThermalTimeSource's name
     *               (e.g. "Tempo"), or "RS" (UThermalWorldSubsystem::SetTimeSource, RS ADR-0037)
     *   owner_physics_clock  what thermal physics advances by under an outside owner: "follow_owner" (default)
     *               or "world_seconds" (UThermalWorldSubsystem::SetOwnerPhysicsClock); recorded
     *               even when time_owner is "RS", where it has no effect. It is the value when the config was
     *               WRITTEN (session open): a mid-session switch is not here — it logs a Warning, and a thermal
     *               sensor's per-frame `thermal_stats.owner_physics_clock` carries the value each frame ran under
     *   capture_point  where in the engine tick the sensor's captures are made (RS ADR-0039 owner's decision 1),
     *               from the owner of the driver that drives it (FSensorInterfaceUtils::FindCaptureDriver,
     *               ISensorCaptureDriverOwner::GetCapturePoint): "tick_start" (world recorder, EveryFrame /
     *               FixedTimestep: before the engine advances world time), "tick_pre_physics" / "tick_post_physics"
     *               (a controller's component tick, after the engine advanced world time), "on_request" (the world's
     *               Manual `capture`, a controller's Manual CaptureNow), or "caller" (nothing drives the sensor: a
     *               sensor in Manual mode, or Group with no controller). It is the owner's configuration when THIS
     *               config was written, and a config is written more than once: at init and session start by every
     *               sensor; at session end, segmentation and cube restate it from the configuration then in force,
     *               other cameras repeat the opening value. A controller reports the tick group IN FORCE, which a
     *               TickPolicy written mid-session does not move. A CaptureNow made during a ticking
     *               controller session is labelled by the session's configuration, not "on_request"
     *   backlog_policy  "wait" or "drop": the backlog policy of the session that records the sensor
     *               (ISensorInterface::GetSessionBacklogPolicy, handed over by its capture driver as the session
     *               began; ESensorBacklogPolicy), for every sensor type; "wait" outside a session
     *   game_viewport  { "width", "height" } of the sensor's own world's game viewport, or null in a world with
     *               none (test worlds, commandlets, editor worlds): the window size changes what a sensor renders
     *               (cause unknown). In a running session, the value read at the session's first config, for
     *               every config of the session (the engine clears the viewport before a PIE stop ends it)
     *   main_viewport_rendered  false when the sensor's own world's game viewport skips the world render (its
     *               bDisableWorldRendering: rs.MainViewport.Render 0, FRsMainViewportSwitch, or other code; it changes
     *               the cube sensor's images), true otherwise; written always (a config without it is older and
     *               rendered). Pinned with
     *               game_viewport: in a running session, the state at the session's first config, for every config
     *               of the session (a switch flipped mid-session reaches none of them)
     *
     * @param Sensor   The sensor whose config is being written.
     * @param Builder  Receives the fields above as custom fields.
     */
    static void AddProvenance(ISensorInterface& Sensor, FSensorMetadataBuilder& Builder);

    /** Whether a running session has written its first sensor_config.json (its game viewport state is
     *  pinned, AddProvenance): a change to the main viewport switch now reaches none of its configs
     *  (FRsMainViewportSwitch::NoteSwitchValue). Game thread.
     *  @return true while such a session runs. */
    static bool HasRunningSessionConfigs();

    /** TEST HOOK: while set, AddProvenance's fresh read of a world's game viewport returns Size
     *  (unset: the world has none) instead of the world's own — test worlds have no game viewport.
     *  A running session's pinned value is not touched. Game thread; clear it before the test returns.
     *  @param Size  The size every fresh read returns; unset reads as no game viewport. */
    static void SetGameViewportOverrideForTest(TOptional<FIntPoint> Size);
    /** TEST HOOK: end SetGameViewportOverrideForTest; fresh reads see the world's own viewport
     *  again. */
    static void ClearGameViewportOverrideForTest();

    // ---- record builders ---------------------------------------------------------------

    /** A per-frame record of Sensor: identity from the sensor, frame + capture time from Timing.
     *  @param Sensor     The sensor: HostName, SensorName, ExportBasePath and SessionKey. With no
     *                    host the HostName is "Unknown"; outside a running session it is read, and
     *                    recorded in the name ledger, per record.
     *  @param Timing     FrameNumber, CaptureStartNs and CaptureEndNs.
     *  @param Channel    The channel.
     *  @param Extension  The file extension, without the dot.
     *  @param Payload    The payload.
     *  @return The record; every other field at its default. */
    static FSensorOutputRecord MakeFrameRecord(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload);

    /** MakeFrameRecord with an identity resolved earlier (ResolveIdentity).
     *  @param Identity   HostName, SensorName, ExportBasePath and SessionKey, moved into the record.
     *  @param Timing     FrameNumber, CaptureStartNs and CaptureEndNs.
     *  @param Channel    The channel.
     *  @param Extension  The file extension, without the dot.
     *  @param Payload    The payload.
     *  @return The record; every other field at its default. */
    static FSensorOutputRecord MakeFrameRecord(FSensorRecordIdentity Identity, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload);

    /** A per-frame image record: MakeFrameRecord plus dimensions, what the pixels mean (an
     *  Encoding of the payload's kind — checked) and the file encoding.
     *  @param Sensor     As MakeFrameRecord's.
     *  @param Timing     As MakeFrameRecord's.
     *  @param Channel    The channel.
     *  @param Extension  The file extension, without the dot.
     *  @param Payload    The pixels, an LdrImage or HdrImage payload.
     *  @param Width      Image width in pixels; not checked against the payload.
     *  @param Height     Image height in pixels; not checked against the payload.
     *  @param Encoding   What the pixels mean; one not of Payload's kind fails a checkf.
     *  @param Format     The file sink's encoding of an LdrImage.
     *  @param Quality    JPG quality, set as given.
     *  @return The record, with no CameraIntrinsics. */
    static FSensorOutputRecord MakeFrameImageRecord(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        int32 Width, int32 Height, ESensorPixelEncoding Encoding,
        EImageExportFormat Format = EImageExportFormat::PNG, int32 Quality = 90);

    /** MakeFrameImageRecord with an identity resolved earlier (ResolveIdentity).
     *  @param Identity   As MakeFrameRecord's.
     *  @param Timing     As MakeFrameRecord's.
     *  @param Channel    The channel.
     *  @param Extension  The file extension, without the dot.
     *  @param Payload    The pixels, an LdrImage or HdrImage payload.
     *  @param Width      Image width in pixels; not checked against the payload.
     *  @param Height     Image height in pixels; not checked against the payload.
     *  @param Encoding   What the pixels mean; one not of Payload's kind fails a checkf.
     *  @param Format     The file sink's encoding of an LdrImage.
     *  @param Quality    JPG quality, set as given.
     *  @return The record, with no CameraIntrinsics. */
    static FSensorOutputRecord MakeFrameImageRecord(FSensorRecordIdentity Identity, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        int32 Width, int32 Height, ESensorPixelEncoding Encoding,
        EImageExportFormat Format = EImageExportFormat::PNG, int32 Quality = 90);

    /** A per-frame data-file record: MakeFrameRecord plus what the bytes are (an Encoding of the
     *  payload's kind — checked; not None: untagged text is MakeFrameRecord's) and whether an
     *  empty payload is data.
     *  @param Sensor       As MakeFrameRecord's.
     *  @param Timing       As MakeFrameRecord's.
     *  @param Channel      The channel.
     *  @param Extension    The file extension, without the dot.
     *  @param Payload      The bytes, a Text or Binary payload.
     *  @param Encoding     What the bytes are; None, or a tag not of Payload's kind, fails a checkf.
     *  @param bAllowEmpty  Set as the record's bAllowEmpty.
     *  @return The record. */
    static FSensorOutputRecord MakeFrameDataRecord(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        ESensorDataEncoding Encoding, bool bAllowEmpty = false);

    /** MakeFrameDataRecord with an identity resolved earlier (ResolveIdentity).
     *  @param Identity     As MakeFrameRecord's.
     *  @param Timing       As MakeFrameRecord's.
     *  @param Channel      The channel.
     *  @param Extension    The file extension, without the dot.
     *  @param Payload      The bytes, a Text or Binary payload.
     *  @param Encoding     What the bytes are; None, or a tag not of Payload's kind, fails a checkf.
     *  @param bAllowEmpty  Set as the record's bAllowEmpty.
     *  @return The record. */
    static FSensorOutputRecord MakeFrameDataRecord(FSensorRecordIdentity Identity, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
        ESensorDataEncoding Encoding, bool bAllowEmpty = false);

    /**
     * A Rows record of Sensor (RS ADR-0040 step 5): rows for the table Table, which in file
     * terms is "<ExportBasePath>/<FileStem>.csv". Identity from the sensor; frame and capture
     * time from Timing — those of the rows — or none when Timing is null (a record that only
     * closes the table). The caller sets what is the table's own: TableFile (how its file is
     * kept), bSynchronous (write through now), bClosesTable, and ExportBasePath when its open
     * table is not at the sensor's export folder of the moment.
     *
     * @param Sensor    As MakeFrameRecord's.
     * @param Timing    The rows' timing, or null for none (FrameNumber INDEX_NONE, times 0).
     * @param Table     The table; None fails a checkf.
     * @param FileStem  The table's file name without extension; the extension is "csv".
     * @param Rows      The rows, moved in; FSensorPayload::MakeRows checks their shape.
     * @return The record.
     */
    static FSensorOutputRecord MakeRowsRecord(ISensorInterface& Sensor, const FSensorTimingInfo* Timing,
        ESensorRowTable Table, const FString& FileStem, FSensorRows&& Rows);

    /** A sidecar of Sensor (no frame): "<ExportBasePath>/<FileStem>.<Extension>" in file terms.
     *  @param Sensor     As MakeFrameRecord's.
     *  @param FileStem   The file name without extension.
     *  @param Extension  The file extension, without the dot.
     *  @param Payload    The payload.
     *  @return The record: FrameNumber INDEX_NONE, capture times 0. */
    static FSensorOutputRecord MakeSidecarRecord(ISensorInterface& Sensor,
        const FString& FileStem, const FString& Extension, FSensorPayloadRef Payload);

    /** A per-frame record of the recording session itself, rooted at SessionPath.
     *  @param SessionPath  The session root, set as ExportBasePath.
     *  @param Timing       FrameNumber, CaptureStartNs and CaptureEndNs.
     *  @param Channel      The channel ("FrameCosts", "TrackedActors").
     *  @param Extension    The file extension, without the dot.
     *  @param Payload      The payload.
     *  @return The record, with no identity: HostName and SensorName empty, SessionKey 0. */
    static FSensorOutputRecord MakeSessionFrameRecord(const FString& SessionPath, const FSensorTimingInfo& Timing,
        const FString& Channel, const FString& Extension, FSensorPayloadRef Payload);

private:
    static FSensorEmitResult FanOut(TConstArrayView<FName> Sinks, FObjectKey OwnerKey, const FSensorOutputRecord& Record);
    /** Emit Record; its output_files entry when the file sink took it, else empty (EmitFrameImage / EmitFrameData). */
    static FString EmitForManifest(ISensorInterface& Sensor, const FSensorOutputRecord& Record);
    static FString EmitForManifest(const FSensorEmitTarget& Target, const FSensorOutputRecord& Record);
};
