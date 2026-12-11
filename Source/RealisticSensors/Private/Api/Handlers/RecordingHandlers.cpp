// RecordingHandlers.cpp
//
// The recording methods: get_recording_status, start_recording, capture and stop_recording.
// RsApiHandlers::RegisterAll (Api/SensorApiHandlers.cpp) registers them.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends

#include "Components/SceneComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/LandscapeGrassControl.h"
#include "Core/RsNameLedger.h"   // the replies' actor_names (FRsNameReport)
#include "Core/SensorBase.h"
#include "Core/SensorInterfaceUtils.h"   // FSensorFolderRefusal — start_recording's refused_sensors[]
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/Paths.h"

namespace RsApiHandlers
{
namespace
{
    // What the export queue did in a session's span (RS ADR-0041), as every reply that carries a
    // session writes it — always, zeros included: `exports_skipped` (files it refused: captured,
    // NOT on disk), `export_waits` / `export_wait_ms` (the game thread waiting for a slot instead
    // of losing a file: what that cost).
    void SetExportAccountFields(const TSharedPtr<FJsonObject>& Out, const FRecordingSession* Session)
    {
        Out->SetNumberField(TEXT("exports_skipped"), Session ? static_cast<double>(Session->TotalExportsSkipped) : 0.0);
        Out->SetNumberField(TEXT("export_waits"), Session ? static_cast<double>(Session->TotalExportWaits) : 0.0);
        Out->SetNumberField(TEXT("export_wait_ms"), Session ? Session->TotalExportWaitMs : 0.0);
        // Beside them, what the session's backlog policy dropped (testbed perf 3d step 7): whole frames, asked for, not
        // lost (rs_client raises on exports_skipped, never on this). 0 under "wait" and with no session.
        Out->SetNumberField(TEXT("frames_dropped_by_policy"), Session ? static_cast<double>(Session->TotalFramesDroppedByPolicy) : 0.0);
    }

    /** `not_initialized_sensors`: the sensor_ids of the sensors the running session drives and took in but could not
     *  start (FSensorCaptureDriver::GetNotInitializedMembers: not initialized, whatever the reason -- a sensor refused
     *  for another data asset or tag prefix than its world's, RS ADR-0051, or a shutdown). Always written; [] with no running session. Such a
     *  sensor is not captured: a caller that reads only refused_sensors would measure a rig without it.
     *  Test: RealisticSensors.Api.StartRecording.NotInitializedSensorsListed. */
    void SetNotInitializedField(const TSharedPtr<FJsonObject>& Result, const USensorWorldSubsystem* WS)
    {
        TArray<TSharedPtr<FJsonValue>> Ids;
        if (WS && WS->IsRecording())
        {
            for (const UObject* Sensor : WS->GetCaptureDriver().GetNotInitializedMembers())
            {
                const USceneComponent* Comp = Cast<USceneComponent>(Sensor);
                Ids.Add(MakeShared<FJsonValueString>((Comp && Comp->GetOwner()) ? MakeSensorId(Comp->GetOwner(), Comp) : GetPathNameSafe(Sensor)));
            }
        }
        Result->SetArrayField(TEXT("not_initialized_sensors"), Ids);
    }

    /** The world's actor-name report (FRsNameReport; schema `actor_names_report`) as the reply's ONE
     *  field `actor_names`: what every output wrote from the begin of the session the reply is about
     *  (SessionKey: start_recording the new session, stop_recording the one just ended,
     *  get_recording_status the running one, else the last) — that session's writes, and any other
     *  owner's the ledger recorded in the same span (`since_seq`, against each entry's LastSeq). NOTE:
     *  not every write records again — a controller session's sensor host is recorded once, at its
     *  join — so an owner whose write was recorded before that begin is absent from the reply while
     *  it keeps writing; the end-of-render report (since_seq 0) lists every write. Always written:
     *  with no subsystem, an empty report.
     *  NOTE: the cost — Build walks the world's actors for the Warnings that need them (choice 6 of
     *  the name registry), on every call, get_recording_status included: one silent tag read per
     *  actor. A status poll of a level of many thousand actors pays it each time.
     *  Test: RealisticSensors.Names.Report.RepliesAreAboutTheSession. */
    void SetActorNamesField(const TSharedPtr<FJsonObject>& Result, const USensorWorldSubsystem* WS, uint64 SessionKey)
    {
        static const FRsNameLedger NoLedger;
        const FRsNameLedger& Ledger = WS ? WS->GetNameLedger() : NoLedger;
        Result->SetObjectField(TEXT("actor_names"),
            FRsNameReport::Build(Ledger, WS ? WS->GetWorld() : nullptr, Ledger.GetSessionBeganSeq(SessionKey)));
    }
}

    // ---- get_recording_status ----
    USensorApiSubsystem::FRpcHandler MakeGetRecordingStatus(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& /*Params*/)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>();
            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            if (!WS || !WS->IsRecording())
            {
                Result->SetBoolField(TEXT("is_recording"), false);
                // Uniform shape whether or not a session is active (Task 4.1):
                // a client polling the frame count can read frames_captured unconditionally.
                Result->SetNumberField(TEXT("frames_captured"), 0.0);
                Result->SetNumberField(TEXT("timesteps_skipped"), 0.0);
                SetExportAccountFields(Result, nullptr);
                Result->SetArrayField(TEXT("refused_sensors"), TArray<TSharedPtr<FJsonValue>>());
                SetNotInitializedField(Result, WS);   // []: no running session
                // From the last session's begin: complete since its stop, and what was written since.
                SetActorNamesField(Result, WS, WS ? WS->GetCaptureDriver().GetLastSessionKey() : 0);
                return Result;
            }
            const FRecordingSession Sess = WS->GetCurrentSession();
            const ERSRecordingMode Mode = WS->GetRecordingMode();
            Result->SetBoolField(TEXT("is_recording"), true);
            Result->SetStringField(TEXT("session_id"), Sess.SessionId);
            Result->SetStringField(TEXT("session_name"), FPaths::GetCleanFilename(Sess.OutputPath));
            Result->SetStringField(TEXT("output_root"), WS->GetBaseOutputPath());
            Result->SetStringField(TEXT("output_path"), Sess.OutputPath);
            Result->SetNumberField(TEXT("frames_captured"), static_cast<double>(Sess.TotalFramesCaptured));
            Result->SetStringField(TEXT("mode"),
                Mode == ERSRecordingMode::EveryFrame ? TEXT("EveryFrame") :
                Mode == ERSRecordingMode::Manual     ? TEXT("Manual") :
                                                     TEXT("FixedTimestep"));
            Result->SetNumberField(TEXT("timestep_seconds"), Sess.FixedTimestep);
            Result->SetStringField(TEXT("backlog_policy"), RS::BacklogPolicyName(Sess.BacklogPolicy));
            // FixedTimestep captures at most once per tick and carries at most one step
            // owed; this counts the steps dropped beyond that (0 in the other modes).
            Result->SetNumberField(TEXT("timesteps_skipped"), static_cast<double>(Sess.TotalTimestepsSkipped));
            // So far in this session; the stop_recording reply carries the final numbers.
            SetExportAccountFields(Result, &Sess);
            // Every sensor this session has refused so far — at start AND on a mid-session
            // registration (an attach, a spawned actor's BeginPlay), which no other reply reports.
            TArray<TSharedPtr<FJsonValue>> Refused;
            for (const FSensorFolderRefusal& R : WS->GetSessionFolderRefusals())
            {
                Refused.Add(MakeShared<FJsonValueObject>(FolderRefusalToJson(R)));
            }
            Result->SetArrayField(TEXT("refused_sensors"), Refused);
            // ...and every one it drives but could not start, so far (a mid-session join included).
            SetNotInitializedField(Result, WS);
            // What the outputs wrote since the session began — so far: an actor written after the
            // start (a late spawn, a sensor attached to a second host) is in no start_recording reply.
            SetActorNamesField(Result, WS, WS->GetCaptureDriver().GetSessionKey());
            return Result;
        };
    }

    // ---- start_recording ----
    USensorApiSubsystem::FRpcHandler MakeStartRecording(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>();
            if (!WS) { return Fail(RsErr_InternalError, TEXT("USensorWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            // Default values per schema.
            FString ModeStr = TEXT("FixedTimestep");
            float Timestep = 0.033f;
            FString SessionName, OutputPath;
            bool bForce = false;
            bool bFresh = false;
            // RS ADR-0036. Absent = the server's default (cvar rs.Capture.LandscapeGrass).
            ERSLandscapeGrassMode GrassMode = FRSLandscapeGrassControl::DefaultMode();
            // One of the schema's enum, any case: the params check refused any other value, and
            // ParseMode reads every one it accepts (ADR-0044).
            FString GrassWire;
            if (Params->TryGetStringField(TEXT("landscape_grass"), GrassWire))
            {
                FRSLandscapeGrassControl::ParseMode(GrassWire, GrassMode);
            }
            // Testbed perf 3d decision 4: "wait" (absent) or "drop", any case; the params check refused any other value
            // (the schema's enum, ADR-0044) before this ran, so a value ParseBacklogPolicy does not read cannot arrive.
            ESensorBacklogPolicy BacklogPolicy = ESensorBacklogPolicy::Wait;
            FString BacklogWire;
            if (Params->TryGetStringField(TEXT("backlog_policy"), BacklogWire))
            {
                RS::ParseBacklogPolicy(BacklogWire, BacklogPolicy);
            }
            Params->TryGetStringField(TEXT("mode"), ModeStr);
            // The float StartRecording receives: 1e39 is refused here, not run as inf.
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("timestep_seconds"), Timestep)) { return MoveTemp(*E); }
            Params->TryGetStringField(TEXT("session_name"), SessionName);
            Params->TryGetStringField(TEXT("output_path"), OutputPath);
            Params->TryGetBoolField(TEXT("force"), bForce);
            Params->TryGetBoolField(TEXT("fresh"), bFresh);

            // One of the schema's enum (any case): the params check refused any other mode before this
            // ran — an unknown one used to record as FixedTimestep (testbed 2.1d B2).
            ERSRecordingMode Mode = ERSRecordingMode::FixedTimestep;
            if (ModeStr.Equals(TEXT("EveryFrame"), ESearchCase::IgnoreCase))    Mode = ERSRecordingMode::EveryFrame;
            else if (ModeStr.Equals(TEXT("Manual"), ESearchCase::IgnoreCase))   Mode = ERSRecordingMode::Manual;

            // Validate BEFORE a takeover, so a refused start never stops the running
            // session. Judged on the float StartRecording receives (ReadFloatParam above).
            if (Mode == ERSRecordingMode::FixedTimestep && !(Timestep >= USensorWorldSubsystem::MinFixedTimestep))
            {
                return Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("timestep_seconds %g is invalid for FixedTimestep: must be >= %g (schema minimum)"),
                        Timestep, USensorWorldSubsystem::MinFixedTimestep), RsReason::ParamInvalid, TEXT("timestep_seconds"));
            }

            // session_name is ONE plain folder on every start, not only a fresh one (testbed 2.3; 1.5 review
            // F11 (a)): a plain start used it raw, so "a/b" nested, ".." marked the root's parent a session
            // folder, and a later fresh start could delete it. Empty = the server names the session (a
            // timestamp), except for fresh, which must name the folder it deletes.
            // Test: RealisticSensors.Api.StartRecording.SessionNameCheckedEveryStart.
            if ((bFresh || !SessionName.IsEmpty()) && !USensorWorldSubsystem::IsPlainSessionFolderName(SessionName))
            {
                return Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("session_name must be one plain folder name (FSensorExportUtils::IsSafePathName: "
                                         "no separators, spaces, trailing '.', or device names)%s, got '%s'"),
                        bFresh ? TEXT("; fresh=true needs one: it names the folder that is deleted") : TEXT(""),
                        *SessionName), RsReason::ParamInvalid, TEXT("session_name"));
            }

            // output_path is confined to the output roots (testbed 2.3, owner's decision 1; 1.5 review F11 (c)):
            // relative resolves under the first, absolute must be inside one, UNC and device paths are refused.
            // The session gets the resolved absolute folder. Test: RealisticSensors.Api.OutputRoots.RpcRefusals.
            FString EffectiveOutput;
            {
                FString Why;
                if (!USensorApiSubsystem::ResolveRpcOutputPath(OutputPath.IsEmpty() ? FString(TEXT("RealisticSensors")) : OutputPath,
                                                               Sub->OutputRoots, EffectiveOutput, Why))
                {
                    return Fail(RsErr_InvalidParams, FString::Printf(TEXT("output_path refused: %s"), *Why),
                        RsReason::OutputPathRefused, TEXT("output_path"));
                }
            }

            // fresh deletes the session folder first. Every folder decision of a start (the fences of the delete, the
            // refusal of a folder RS did not make, the queue drain, deleting before or after the running session is
            // stopped) is the world recorder's, for every route: USensorWorldSubsystem::StartRecordingSession. The RPC's
            // own rules are above: session_name is one plain folder, output_path is inside the output roots.
            if (WS->IsRecording() && !bForce)
            {
                return Fail(RsErr_RecordingSessionConflict,
                    TEXT("Recording already active; pass force=true to take over"), RsReason::RecordingActive);
            }
            // Deterministic landscape grass holds four grass cvars: one set above SetByCode would refuse
            // the write, and only one world per process may hold them. Refused HERE, before the
            // takeover, so a refused start never stops the running session. ADR-0036.
            if (GrassMode == ERSLandscapeGrassMode::Deterministic)
            {
                FString Why;
                if (!FRSLandscapeGrassControl::CanBegin(World, Why))
                {
                    return Fail(RsErr_InvalidParams,
                        FString::Printf(TEXT("landscape_grass=deterministic refused: %s"), *Why), RsReason::LandscapeGrassRefused, TEXT("landscape_grass"));
                }
            }

            FRSStartRecordingRequest Request;
            Request.Mode = Mode;
            Request.Timestep = Timestep;
            Request.SessionName = SessionName;
            Request.OutputPath = EffectiveOutput;
            Request.LandscapeGrass = GrassMode;
            Request.BacklogPolicy = BacklogPolicy;
            Request.bFresh = bFresh;
            // A running session is taken over only with force=true (refused above without it): asked for, so the
            // recorder does not warn of it (no "stopping first" Warning, as before the one start).
            Request.bWarnOnTakeOver = false;
            const FRSStartRecordingResult Started = WS->StartRecordingSession(Request);
            if (!Started.bStarted)
            {
                switch (Started.Refusal)
                {
                case ERSStartRefusal::FreshClear:
                    // A folder held open is the server's trouble (-32603); any other folder fresh may not delete is the caller's.
                    return Fail(Started.FolderClear == ERSSessionFolderClear::Locked ? RsErr_InternalError : RsErr_InvalidParams,
                        Started.Message, RsReason::FreshRefused, TEXT("fresh"));
                case ERSStartRefusal::ExportDrainTimeout:
                    return Fail(RsErr_InternalError, Started.Message, RsReason::ExportDrainTimeout);
                case ERSStartRefusal::SessionFolderInUse:
                    // The caller's choice decides: ask for fresh, or another session_name (the message names both).
                    // Test: RealisticSensors.Api.StartRecording.Recorder.UsedFolderRefusedOnEveryDoor.
                    return Fail(RsErr_InvalidParams, Started.Message, RsReason::SessionFolderInUse, TEXT("session_name"));
                default:
                    return Fail(RsErr_InvalidParams,
                        FString::Printf(TEXT("StartRecording refused: %s"), *Started.Message), RsReason::StartRefused);
                }
            }

            // A session that was taken over is returned to the caller, as it was before its stop. Useful for an
            // explicit restart pattern: client calls get_recording_status, takes over, then can re-StartRecording
            // with the previous params at the end.
            TSharedPtr<FJsonObject> PreviousInfo;
            if (Started.Stopped.IsSet())
            {
                const FRSStoppedSession& Old = Started.Stopped.GetValue();
                // session_name is the leaf folder of CurrentSession.OutputPath (the
                // string passed in as SessionName at StartRecording time, or the
                // SessionId timestamp if SessionName was empty). output_root is
                // BaseOutputPath: for a session start_recording started, the resolved
                // absolute folder (ResolveRpcOutputPath); for a Blueprint / C++ start,
                // the caller's string, e.g. "RealisticSensors". Both are needed so the
                // client can round-trip an explicit restart without having
                // start_recording double-nest the path.
                PreviousInfo = MakeShared<FJsonObject>();
                PreviousInfo->SetStringField(TEXT("session_id"), Old.Before.SessionId);
                PreviousInfo->SetStringField(TEXT("session_name"), FPaths::GetCleanFilename(Old.Before.OutputPath));
                PreviousInfo->SetStringField(TEXT("output_root"), Old.OutputRoot);
                PreviousInfo->SetStringField(TEXT("output_path"), Old.Before.OutputPath);
                PreviousInfo->SetNumberField(TEXT("frames_captured"), static_cast<double>(Old.Before.TotalFramesCaptured));
                PreviousInfo->SetStringField(TEXT("mode"),
                    Old.Mode == ERSRecordingMode::EveryFrame ? TEXT("EveryFrame") :
                    Old.Mode == ERSRecordingMode::Manual     ? TEXT("Manual") :
                                                             TEXT("FixedTimestep"));
                PreviousInfo->SetNumberField(TEXT("timestep_seconds"), Old.Before.FixedTimestep);
                PreviousInfo->SetNumberField(TEXT("timesteps_skipped"), static_cast<double>(Old.Before.TotalTimestepsSkipped));
                PreviousInfo->SetStringField(TEXT("landscape_grass"), Old.LandscapeGrass);
                PreviousInfo->SetStringField(TEXT("backlog_policy"), RS::BacklogPolicyName(Old.Before.BacklogPolicy));
                PreviousInfo->SetBoolField(TEXT("exports_flushed"), Old.bExportsFlushed);
                // Read AFTER the stop: the session-end drain can be refused, or wait, too.
                SetExportAccountFields(PreviousInfo, &Old.After);
            }

            const FRecordingSession Session = WS->GetCurrentSession();
            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("session_id"),
                SessionName.IsEmpty() ? Session.SessionId : SessionName);
            Result->SetStringField(TEXT("output_path"), Session.OutputPath);
            Result->SetBoolField(TEXT("cleared_existing"), Started.bClearedExisting);
            // The session's record (ADR-0036): "engine" | "deterministic" | "none" (no landscape grass).
            Result->SetStringField(TEXT("landscape_grass"), WS->GetLandscapeGrassRecord());
            // Sensors this session refused because their folder was taken (never omitted).
            TArray<TSharedPtr<FJsonValue>> Refused;
            for (const FSensorFolderRefusal& R : WS->GetSessionFolderRefusals())
            {
                Refused.Add(MakeShared<FJsonValueObject>(FolderRefusalToJson(R)));
            }
            Result->SetArrayField(TEXT("refused_sensors"), Refused);
            // Sensors it took in but could not start (never omitted): not captured either.
            SetNotInitializedField(Result, WS);
            // What the outputs wrote as the session started (never omitted; marked level or not).
            // Nothing is refused for it: they are written, under the names the report gives.
            SetActorNamesField(Result, WS, WS->GetCaptureDriver().GetSessionKey());
            if (PreviousInfo.IsValid())
            {
                Result->SetObjectField(TEXT("previous_session"), PreviousInfo);
            }
            return Result;
        };
    }

    // ---- capture ----
    //
    // One global capture across every World-mode sensor, synchronous end to end:
    // the reply is sent only after each sensor's frame has come off the GPU, been
    // processed, and had its bytes written. N calls therefore produce exactly N
    // frames per sensor, all carrying the SAME frame number — that co-registration
    // is the whole point, and it is why the frame number is returned rather than
    // inferred by the client.
    USensorApiSubsystem::FRpcHandler MakeCapture(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& /*Params*/)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>();
            if (!WS) { return Fail(RsErr_InternalError, TEXT("USensorWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            int64 Frame = 0;
            TArray<FSensorCaptureReport> Report;
            bool bFlushed = false;
            double FlushMs = 0.0;
            FString Err;
            if (!WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Err))
            {
                return Fail(RsErr_RecordingSessionConflict, Err, RsReason::CaptureRefused);
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("frame"), static_cast<double>(Frame));
            Result->SetStringField(TEXT("session_id"), WS->GetCurrentSession().SessionId);
            Result->SetBoolField(TEXT("exports_flushed"), bFlushed);

            // Cost reporting: the same numbers this capture wrote into
            // <session>/FrameCosts/NNNNNN.json. GetLastCaptureSolveMs re-reads what
            // the capture's in-session consume took (AfterSensorsCapture; the accumulator is
            // read-and-reset there; CaptureManual guarantees a session, so the value
            // is always this capture's own).
            Result->SetNumberField(TEXT("solve_ms"), WS->GetLastCaptureSolveMs());
            Result->SetNumberField(TEXT("flush_ms"), FlushMs);

            TArray<TSharedPtr<FJsonValue>> SensorArr;
            for (const FSensorCaptureReport& Entry : Report)
            {
                UObject* Obj = Entry.SensorObject.Get();
                USceneComponent* Comp = Cast<USceneComponent>(Obj);
                ISensorInterface* Sensor = Cast<ISensorInterface>(Obj);
                if (!Comp || !Sensor) { continue; }

                AActor* Owner = Comp->GetOwner();
                if (!Owner) { continue; }

                TSharedPtr<FJsonObject> Item = MakeShared<FJsonObject>();
                Item->SetStringField(TEXT("sensor_id"), MakeSensorId(Owner, Comp));
                Item->SetStringField(TEXT("type_name"), Comp->GetClass()->GetName());
                Item->SetBoolField(TEXT("captured"), Entry.bCaptured);
                Item->SetNumberField(TEXT("capture_cost_ms"), Entry.CostMs);
                Item->SetStringField(TEXT("host_actor_id"), Owner->GetName());

                // Pose read AFTER the capture: with step-and-shoot the actor has not
                // moved since set_actor_transform, so this is the capture pose.
                const FVector  Loc = Owner->GetActorLocation();
                const FRotator Rot = Owner->GetActorRotation();
                {
                    TArray<TSharedPtr<FJsonValue>> LocArr;
                    LocArr.Add(MakeShared<FJsonValueNumber>(Loc.X));
                    LocArr.Add(MakeShared<FJsonValueNumber>(Loc.Y));
                    LocArr.Add(MakeShared<FJsonValueNumber>(Loc.Z));
                    Item->SetArrayField(TEXT("location"), LocArr);

                    TArray<TSharedPtr<FJsonValue>> RotArr; // pitch, yaw, roll
                    RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Pitch));
                    RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Yaw));
                    RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Roll));
                    Item->SetArrayField(TEXT("rotation_pyr"), RotArr);
                }

                Item->SetStringField(TEXT("export_path"), Sensor->GetExportBasePath());

                // GetExportBasePath is absolute in every branch (an absolute
                // OutputPath is passed through; a relative one goes through
                // ResolveOutputPath's ConvertRelativePathToFull), so FileExists is
                // meaningful. Evaluated here, AFTER CaptureManual's export flush:
                // captured=true with on_disk=false means the sensor took the frame
                // but did not export it.
                const FString MetadataPath =
                    Sensor->GetExportPath(Sensor->GetCommonSettings().MetadataSubfolder, Frame, TEXT("json"));
                Item->SetStringField(TEXT("metadata_path"), MetadataPath);
                Item->SetBoolField(TEXT("on_disk"), FPaths::FileExists(MetadataPath));

                SensorArr.Add(MakeShared<FJsonValueObject>(Item));
            }
            Result->SetArrayField(TEXT("sensors"), SensorArr);
            return Result;
        };
    }

    // ---- stop_recording ----
    USensorApiSubsystem::FRpcHandler MakeStopRecording(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>();
            if (!WS) { return Fail(RsErr_InternalError, TEXT("USensorWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            FString RequestedSession;
            if (Params->TryGetStringField(TEXT("session_id"), RequestedSession)
                && !RequestedSession.IsEmpty()
                && WS->IsRecording())
            {
                const FRecordingSession Cur = WS->GetCurrentSession();
                // start_recording's result session_id is SessionName when one was
                // supplied, else the generated SessionId; the session_name is also
                // the leaf of OutputPath. Accept any of those spellings.
                const FString LeafName = FPaths::GetCleanFilename(Cur.OutputPath);
                if (!RequestedSession.Equals(Cur.SessionId)
                    && !RequestedSession.Equals(LeafName))
                {
                    return Fail(RsErr_RecordingSessionConflict,
                        FString::Printf(TEXT("session_id '%s' is not the active session ('%s' / '%s'); recording NOT stopped"),
                            *RequestedSession, *Cur.SessionId, *LeafName), RsReason::SessionMismatch, TEXT("session_id"));
                }
            }

            int64 Frames = 0;
            int64 Skipped = 0;
            FRecordingSession Stopped;   // zeros: no session stopped
            FString OutPath;
            bool bFlushed = true;   // no session stopped: nothing was owed
            if (WS->IsRecording())
            {
                const FRecordingSession Sess = WS->GetCurrentSession();
                Frames = Sess.TotalFramesCaptured;
                Skipped = Sess.TotalTimestepsSkipped;
                OutPath = Sess.OutputPath;
                WS->StopRecording();
                bFlushed = WS->GetLastStopExportsFlushed();
                // Read AFTER the stop: the session-end drain can be refused, or wait, too.
                Stopped = WS->GetCurrentSession();
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("frames_captured"), static_cast<double>(Frames));
            Result->SetNumberField(TEXT("timesteps_skipped"), static_cast<double>(Skipped));
            Result->SetStringField(TEXT("output_path"), OutPath);
            // As `capture` does: false means the session's files (its drained tail included) were
            // not all on disk when the flush timed out — do not kill the process on this reply.
            Result->SetBoolField(TEXT("exports_flushed"), bFlushed);
            // exports_skipped: captured, counted in the sensors' frames_exported, and NOT on disk.
            // Zeros when no session was active.
            SetExportAccountFields(Result, &Stopped);
            // What the ledger recorded since the session began: complete for this session's writes, as in no earlier
            // reply (a write recorded once before it — a controller's host, at its join — is not in it).
            // With no session active: since the last session's begin.
            SetActorNamesField(Result, WS, WS ? WS->GetCaptureDriver().GetLastSessionKey() : 0);
            return Result;
        };
    }
}
