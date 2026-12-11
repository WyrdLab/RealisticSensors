// USensorWorldSubsystem's recording and capture: starting and stopping a session, the world capture
// (PerformGlobalCapture) and the manual one, the capture driver's before and after hooks, and the
// session id, paths and session-folder clearing.

#include "Control/SensorWorldSubsystem.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it
#include "Control/ThermalWorldSubsystem.h"
#include "Control/LandscapeGrassControl.h"
#include "CameraSensors/CameraSensorBase.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorExportUtils.h"
#include "Engine/World.h"
#include "Misc/Paths.h"
#include "Misc/DateTime.h"
#include "HAL/PlatformTime.h"   // FPlatformTime::Seconds — CaptureManual's export-flush wait
#include "Core/SensorOutput.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Core/LogCategories.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include "Windows/WindowsHWrapper.h"
#include "Windows/HideWindowsPlatformTypes.h"
#elif PLATFORM_UNIX || PLATFORM_MAC
#include <sys/stat.h>
#endif

// ============================================================================
// Recording Control
// ============================================================================

bool USensorWorldSubsystem::StartRecording(
    ERSRecordingMode Mode,
    float Timestep,
    const FString& SessionName,
    const FString& OutputPath,
    ERSLandscapeGrassMode LandscapeGrass,
    ESensorBacklogPolicy BacklogPolicy,
    bool bFresh)
{
    FRSStartRecordingRequest Request;
    Request.Mode = Mode;
    Request.Timestep = Timestep;
    Request.SessionName = SessionName;
    Request.OutputPath = OutputPath;
    Request.LandscapeGrass = LandscapeGrass;
    Request.BacklogPolicy = BacklogPolicy;
    Request.bFresh = bFresh;
    const FRSStartRecordingResult Result = StartRecordingSession(Request);
    // A Blueprint seldom reads the return value: a refusal the one start leaves unlogged (the fresh refusals the RPC
    // only replies) is logged here, once. Never on the C++ door the RPC calls: its Error lines are as they were.
    // Test: RealisticSensors.Api.StartRecording.Recorder.BlueprintDoorLogsAFreshRefusal.
    if (!Result.bStarted && !Result.bRefusalLogged)
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: StartRecording refused - %s"), *Result.Message);
    }
    return Result.bStarted;
}

FRSStartRecordingResult USensorWorldSubsystem::StartRecordingSession(const FRSStartRecordingRequest& Request)
{
    const ERSRecordingMode Mode = Request.Mode;
    const float Timestep = Request.Timestep;
    const FString& SessionName = Request.SessionName;
    const FString& OutputPath = Request.OutputPath;

    FRSStartRecordingResult Result;
    LastStartRefusal.Reset();
    auto Refuse = [this, &Result](ERSStartRefusal Kind, const FString& Why)
    {
        Result.Refusal = Kind;
        Result.Message = Why;
        LastStartRefusal = Why;
        return Result;
    };
    auto RunningNote = [this]() { return Driver.IsSessionActive() ? TEXT("; the running session was not stopped") : TEXT(""); };

    // Refuse LOUDLY, before an active session is touched: a zero, negative or NaN
    // step would record nothing and say nothing (FSensorCaptureCadence::ConsumeFixedTimestep returns 0 for it).
    if (Mode == ERSRecordingMode::FixedTimestep && !(FMath::IsFinite(Timestep) && Timestep >= MinFixedTimestep))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorWorldSubsystem: StartRecording refused - FixedTimestep %g s is not a finite value >= %g s; "
                 "no session started%s"),
            Timestep, MinFixedTimestep, Driver.IsSessionActive() ? TEXT(", the active session is untouched") : TEXT(""));
        Result.bRefusalLogged = true;
        return Refuse(ERSStartRefusal::Timestep,
            FString::Printf(TEXT("FixedTimestep %g s is not a finite value >= %g s"), Timestep, MinFixedTimestep));
    }

    // A fresh start deletes <output path>/<session name>, so the name is ONE plain folder: a name that climbs out,
    // names the output path itself or means another folder on Windows is refused before anything is looked at. The
    // start_recording RPC refuses it first, as a parameter (with the output roots, its rule about what a remote caller
    // may name). An EMPTY name is no refusal here: it names a new folder by the time, so there is nothing to delete.
    // Test: RealisticSensors.Api.StartRecording.Recorder.FreshNameRule.
    if (Request.bFresh && !SessionName.IsEmpty() && !IsPlainSessionFolderName(SessionName))
    {
        const FString Why = FString::Printf(TEXT("a fresh start deletes the folder its session name names, so the name must "
            "be one plain folder name (FSensorExportUtils::IsSafePathName: no separators, spaces, trailing '.', or device "
            "names), got '%s'"), *SessionName);
        UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: StartRecording refused - %s%s"), *Why, RunningNote());
        Result.bRefusalLogged = true;
        return Refuse(ERSStartRefusal::SessionName, Why);
    }

    const FString SessionId = GenerateSessionId();
    const FString EffectiveSessionName = SessionName.IsEmpty() ? SessionId : SessionName;
    const bool bDeleteFirst = Request.bFresh && !SessionName.IsEmpty();

    // A fresh start begins in an EMPTY folder. Frames are named by number and numbering restarts per
    // session, so a folder left by an earlier run of the same name holds a file for every number this
    // session will write -- and a reader waiting for frame N finds the OLD N before the new one lands,
    // identity check and all. The delete is the world recorder's, for every route, because only it
    // applies the path rule (ResolveSessionOutputPath).
    //
    // What may be deleted is fenced: the name is one plain folder (above); the folder is a SESSION folder
    // (IsSessionFolder: the marker SetupSessionPaths writes, and writes only into a folder that was absent or
    // already a session's: CanMarkSessionFolder); and it holds no link (a recursive delete follows a junction
    // into its target). The start_recording RPC adds a fence of its own before it calls here: its output_path
    // is inside the output roots (USensorApiSubsystem::ResolveRpcOutputPath); a Blueprint or C++ caller's is not
    // confined. All are checked, and the export queue drained, BEFORE a running session is stopped, so a
    // refused start leaves it untouched -- except when the running session writes into (or under, or over)
    // that folder: it is stopped first.
    // Tests: the groups RealisticSensors.Api.StartRecording.Fresh and RealisticSensors.Api.StartRecording.Recorder.
    FString FreshDir;
    ERSSessionFolderClear Dry = ERSSessionFolderClear::NothingToClear;
    auto RefuseClear = [&](ERSSessionFolderClear R, const FString& Detail, const TCHAR* State)
    {
        Result.FolderClear = R;
        return Refuse(ERSStartRefusal::FreshClear,
            FString::Printf(TEXT("fresh=true refused to clear %s: %s (%s); %s"), *FreshDir,
                R == ERSSessionFolderClear::NotASessionFolder ? TEXT("not a recording-session folder")
                : R == ERSSessionFolderClear::ContainsLink ? TEXT("it is or holds a link/junction")
                : TEXT("could not delete it"),
                *Detail, State));
    };
    if (!bDeleteFirst)
    {
        // A start never marks a folder RS did not make (testbed 2.3; 1.5 review F11 (b)): the marker is what lets a
        // later fresh start delete it, so planting it was the first half of a two-call delete.
        // Tests: RealisticSensors.Api.StartRecording.ForeignFolderNotMarked, .TwoCallDeleteChainRefused.
        const FString Dir = ResolveSessionOutputPath(OutputPath, EffectiveSessionName);
        FString Why;
        if (!CanMarkSessionFolder(Dir, Why))
        {
            UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: StartRecording refused - %s%s"), *Why, RunningNote());
            Result.bRefusalLogged = true;
            return Refuse(ERSStartRefusal::FolderNotMarkable, Why);
        }
        // One folder, one recording (RS ADR-0054 decisions 1 and 9): a start that deletes nothing is refused for a
        // session folder that holds a frame file -- of an earlier recording, or of the running session when it records
        // there -- because every start numbers its frames from 0 and would mix its frames with the
        // older ones. A folder with only the marker or a sensor_config.json holds no recording and is taken. The plugin
        // never picks another folder: a reader looks only where it asked. Refused here, with the refusals before the
        // stop: nothing is stopped, flushed, deleted or marked. The words fit every door. The placed
        // BP_SensorWorldSubsystem asks for fresh, so a map's own recording replaces its folder instead.
        // Tests: RealisticSensors.Api.StartRecording.Recorder.PlainStartRefusesAUsedFolder, .UsedFolderRefusedOnEveryDoor,
        // .PlainRestartIntoTheRunningFolder, .TimeNamedFolderInUse.
        if (FSensorCaptureDriver::HoldsFrameFiles(Dir))
        {
            // "Recorded frames": an earlier recording's, or the running session's own when it records there. With no
            // session name, fresh deletes nothing (and the RPC refuses fresh without one), so that message names only
            // what helps: a start a moment later, or a session name.
            const FString FullDir = FPaths::ConvertRelativePathToFull(Dir);
            const FString InUse = SessionName.IsEmpty()
                ? FString::Printf(TEXT("%s, the folder named by the time for this start (no session name was given), already "
                    "holds recorded frames: the name is the time to the second, so a start in the same second (or with the "
                    "clock set back) names the same folder, and one folder holds one recording. Start again a moment later, "
                    "or give a session name"), *FullDir)
                : FString::Printf(TEXT("%s already holds recorded frames, and a start that does not ask for a fresh start "
                    "does not record into it (one folder, one recording). Ask for a fresh start, which deletes those frames "
                    "first (fresh=true over the RPC, bFresh in C++ and Blueprint); or use another session name; or give no "
                    "session name and get a new folder named by the time"), *FullDir);
            UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: StartRecording refused - %s%s"), *InUse, RunningNote());
            Result.bRefusalLogged = true;
            return Refuse(ERSStartRefusal::SessionFolderInUse, InUse);
        }
    }
    else
    {
        FreshDir = FPaths::ConvertRelativePathToFull(ResolveSessionOutputPath(OutputPath, EffectiveSessionName));
        FString Detail;
        Dry = ClearSessionFolder(FreshDir, /*bDryRun*/ true, &Detail);
        // NOTE: not logged here, as the start_recording RPC never logged it (it replies it); the Blueprint door logs it
        // (StartRecording), a C++ caller reads the result.
        if (Dry != ERSSessionFolderClear::Cleared && Dry != ERSSessionFolderClear::NothingToClear)
        {
            return RefuseClear(Dry, Detail, TEXT("nothing was touched"));
        }
        // An empty folder that is not a session's is not deleted, and not marked either (2.3 step 1 fix round: it used
        // to be reused). Test: RealisticSensors.Api.StartRecording.Fresh.RefusesAFolderThatIsNotASession.
        if (Dry == ERSSessionFolderClear::NothingToClear && !CanMarkSessionFolder(FreshDir, Detail))
        {
            UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: StartRecording refused - %s%s"), *Detail, RunningNote());
            Result.bRefusalLogged = true;
            return RefuseClear(ERSSessionFolderClear::NotASessionFolder, Detail, TEXT("nothing was touched"));
        }
    }

    // A landscape-grass hold that CanBegin refuses (a higher priority holds a cvar, another world holds them) is
    // refused here, before anything is deleted; BeginSession, below, asks again. ADR-0036.
    if (Request.LandscapeGrass == ERSLandscapeGrassMode::Deterministic)
    {
        FString Why;
        if (!FRSLandscapeGrassControl::CanBegin(GetWorld(), Why))
        {
            UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: StartRecording refused - %s%s"), *Why, RunningNote());
            Result.bRefusalLogged = true;
            return Refuse(ERSStartRefusal::LandscapeGrass, Why);
        }
    }

    // NOTE: chosen, not measured -- the stop path's own flush bound; a queue that has not
    // drained in 5 s is stuck, not slow.
    constexpr float FreshFlushTimeoutS = 5.0f;
    bool bClearAfterStop = false;
    if (bDeleteFirst && Dry == ERSSessionFolderClear::Cleared)
    {
        // A queued export into this folder that lands AFTER the delete would put an old
        // frame back. Drain the queue first, or refuse.
        if (!FSensorExportUtils::FlushPendingExports(FreshFlushTimeoutS))
        {
            return Refuse(ERSStartRefusal::ExportDrainTimeout,
                FString::Printf(TEXT("fresh=true: the export queue did not drain within %.0fs, so %s "
                                     "cannot be cleared safely; nothing was touched"), FreshFlushTimeoutS, *FreshDir));
        }
        if (Driver.IsSessionActive())
        {
            const FString Cur = FPaths::ConvertRelativePathToFull(GetCurrentSession().OutputPath);
            bClearAfterStop = FPaths::IsUnderDirectory(Cur, FreshDir) || FPaths::IsUnderDirectory(FreshDir, Cur);
        }
        if (!bClearAfterStop)
        {
            FString Detail;
            const ERSSessionFolderClear R = ClearSessionFolder(FreshDir, false, &Detail);
            if (R != ERSSessionFolderClear::Cleared)
            {
                return RefuseClear(R, Detail, TEXT("no session was started and the running one is untouched"));
            }
            Result.bClearedExisting = true;   // set once the delete is done (after the stop: below)
        }
    }

    // The running session as it is before anything below touches it: what the result reports of a session this
    // start stops (the start_recording RPC's previous_session).
    TOptional<FRSStoppedSession> Running;
    if (Driver.IsSessionActive())
    {
        FRSStoppedSession& R = Running.Emplace();
        R.Before = GetCurrentSession();
        R.Mode = RecordingMode;
        R.OutputRoot = BaseOutputPath;
        R.LandscapeGrass = GetLandscapeGrassRecord();
    }

    // Landscape grass (ADR-0036) is settled BEFORE a running session is stopped, and before any
    // sensor initialises (every camera sensor's sensor_config.json records it). Every refusal comes
    // first, so a refused start leaves a running session untouched: one of them — a held cvar whose
    // write does not land — is known only by WRITING it, so the next session's grass is begun on a
    // control of its own while the running session still runs. A running deterministic hold is
    // handed over unbroken (BeginSession's Running), so the running session's stop restores only
    // what the next session does not hold (testbed 2.1i).
    // NOTE: on the two refusals after the stop (a fresh start into the folder the running session writes into, below),
    // a deterministic request has by then begun its hold here -- written the four grass cvars, or taken the running
    // session's hold over -- and its EndSession restores them (two Log lines: held, then "session ended"). The
    // start_recording handler used to stop the session first and never begin grass on those refusals; the end state is
    // the same (nothing held, the cvars as they were before the stopped session held them).
    // NOTE: after a fresh start's delete before the stop (above): a hold refused here leaves the folder deleted and
    // the running session untouched. Begun before the delete, a delete that then failed would have to give a hold it
    // took over back to the running session, which the grass control has no call for.
    // Tests: RealisticSensors.LandscapeGrass.RefusedHoldKeepsRunningSession, .RestartHandsHoldOver,
    // .RpcRefusedHoldKeepsRunningSession.
    const TSharedPtr<FRSLandscapeGrassControl> NextGrass = MakeShared<FRSLandscapeGrassControl>();
    FString GrassError;
    if (!NextGrass->BeginSession(GetWorld(), Request.LandscapeGrass, GrassError, GrassControl.Get()))
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: StartRecording refused - %s%s"), *GrassError, RunningNote());
        Result.bRefusalLogged = true;
        return Refuse(ERSStartRefusal::LandscapeGrass, GrassError);
    }

    if (Running.IsSet())
    {
        if (Request.bWarnOnTakeOver)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SensorWorldSubsystem: Recording already active, stopping first"));
        }
        StopRecording();   // the running session's grass control ends its own session here
        Running->bExportsFlushed = bLastStopExportsFlushed;
        // Read AFTER the stop: the session-end drain can be refused, or wait, too.
        Running->After = GetCurrentSession();
        Result.Stopped = Running;
    }

    if (bClearAfterStop)
    {
        // The stopped session's tail must be on disk before its folder goes (StopRecording
        // flushed with its own bound; a queue still not empty is refused, not raced). The next session's grass
        // ends with the refusal: the stopped session's stop gave back nothing it handed over.
        if (!FSensorExportUtils::FlushPendingExports(FreshFlushTimeoutS))
        {
            NextGrass->EndSession();
            return Refuse(ERSStartRefusal::ExportDrainTimeout,
                FString::Printf(TEXT("fresh=true: the export queue did not drain within %.0fs after the "
                                     "session writing into %s stopped; the folder was NOT cleared, that "
                                     "session WAS stopped and none was started"), FreshFlushTimeoutS, *FreshDir));
        }
        FString Detail;
        const ERSSessionFolderClear R = ClearSessionFolder(FreshDir, false, &Detail);
        if (R != ERSSessionFolderClear::Cleared && R != ERSSessionFolderClear::NothingToClear)
        {
            NextGrass->EndSession();
            return RefuseClear(R, Detail, TEXT("the session that was writing there WAS stopped and none was started"));
        }
        // NothingToClear too: the dry run found the folder to delete and it is gone, as the RPC's cleared_existing has
        // always said.
        Result.bClearedExisting = true;
    }
    if (Result.bClearedExisting)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("SensorWorldSubsystem: fresh start removed the existing folder %s before the session started"), *FreshDir);
    }
    GrassControl = NextGrass;

    BaseOutputPath = OutputPath;

    SessionStartGameTime = GetWorld()->GetTimeSeconds();
    SessionStartRealTime = FDateTime::Now();
    SessionFixedTimestep = Timestep;

    // Frame spans are in the session's numbering, which restarts here — a span carried
    // over would stamp the previous session's frames into this session's instance map.
    TrackedFrameRanges.Empty();

    // Component emit history is per session too: TrackedActors emits a component only
    // when it moves, so a history carried over would leave a component that has not moved
    // since the previous session with NO pose anywhere in this session's stream. It lives
    // in each FTrackedActor (WrittenParts), which this start builds anew (DiscoverTaggedActors
    // below; the last stop emptied them). Nothing that left before this start is listed in
    // its `removed`: the notes of why a part left start empty too.
    PartLeaveReasons.Empty();

    RecordingMode = Mode;

    const FString SessionRoot = SetupSessionPaths(EffectiveSessionName);

    // What this session SAYS about actor names starts over (the clash Error is the ledger's, once per
    // name for the world's life): the not-held Warnings' said marks and cap, the arrival Warning's
    // judged set and cap, who the start's Warning named, and whether the level is marked
    // (AuditMarkedLevelActorNames, below). NOTE: here, after every refusal above — a refused start
    // leaves a running session's as it is.
    // NOTE: until everything this session writes as it starts has been recorded (BeginNameIndex,
    // below), a holder joining says nothing: no name index is live (a running session's ended with
    // its StopRecording above), and HandleNewNameEntry judges only while one is. Each held name is
    // judged once at the end (ReportNotHeldAtStart).
    // Tests: RealisticSensors.ActorNames.LateArrival.WarningsAreCapped, .SharedNotHeld.SaidAtStart.
    NotHeldSaid.Empty();
    NotHeldSaidUnder.Empty();
    NotHeldNameWarningsLogged = 0;
    SessionLevelMark.Reset();
    UnnamedArrivalsJudged.Empty();
    UnnamedSpawnedSaidAtStart.Empty();
    UnnamedSpawnedWarningsLogged = 0;
    // ...and what it says about context (RS ADR-0047): a tracker refused for the reserved name, the
    // Warning for values no TrackedActors carries, and whether this session built a TrackedActors
    // frame. The values themselves stay (decision 5).
    ReservedNameTrackersSaid.Empty();
    bContextNotWrittenSaid = false;
    bTrackedActorsFrameBuilt = false;
    // ...and the volumes the environment entry left out for a shared name (RS ADR-0048 decision 11).
    EnvLeftOutVolumesSaid.Empty();

    // The driver opens the session: its per-session sets, frame counter, previous capture time and
    // cadence reset; the sinks are told; then every World sensor is given its folder,
    // initialized and has the session opened
    // (must run BEFORE DiscoverTaggedActors so sensors can tag actors at init)
    const int32 InitializedCount = Driver.BeginSession(*this, SessionRoot, SessionId,
        GetWorld()->GetTimeSeconds(), Sinks, this, Request.BacklogPolicy);

    // Discover tagged actors for tracking
    // (runs AFTER sensor init so semantic sensor can tag instance actors)
    if (bExportActorMetadata)
    {
        DiscoverTaggedActors();
        NotePropertyTrackers();
    }

    // Everything the session writes as it starts is recorded — its sensors' hosts as they joined, the
    // instance maps' actors as each segmentation sensor opened the session (RebaseRecordsToSession),
    // the tracked actors and trackers just now: say each held name once beside the live actors of
    // the world that carry it unwritten (the index, built here, after everything the start creates
    // or initializes, and kept for the session).
    BeginNameIndex();
    ReportNotHeldAtStart();

    // ...and, for a level that declared how its actors are named, which of them are not. From
    // here an arrival created at runtime is judged for its own name as the session first writes it
    // (NoteUnnamedArrival): on such a level, said.
    AuditMarkedLevelActorNames();

    // Values held as a session that writes no TrackedActors starts (decision 8).
    WarnContextNotWritten();

    OnRecordingStateChanged.Broadcast(RecordingMode, Driver.GetSessionRoot());

    // Frame 0's FrameCosts solve_ms is frame 0's own solve. Thermal wall time spent before this
    // point — a spin-up or steady-state solve run before start_recording, or during the sensors'
    // session start above — is setup, not a frame's cost: it was booked to frame 0 (M1 rehearsal:
    // 10.6 s of a 24 h spin-up). Consumed here, logged, not booked.
    // Test: RealisticSensors.WorldSubsystem.FrameCosts.PreSessionSolveIsNotFrame0s.
    if (UThermalWorldSubsystem* Thermal = GetWorld()->GetSubsystem<UThermalWorldSubsystem>())
    {
        const double PreSessionSolveMs = Thermal->ConsumeSolveWallMs();
        if (PreSessionSolveMs > 0.0)
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("SensorWorldSubsystem: %.1f ms of thermal solve before the session's first capture "
                     "(spin-up / steady-state / session start) is not booked to frame 0's solve_ms"),
                PreSessionSolveMs);
        }
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: Started recording - Mode=%d, Timestep=%.4f, Synchronous=%s, BacklogPolicy=%s, Path=%s, Sensors=%d, TrackedActors=%d, PropertyTrackers=%d"),
        static_cast<int32>(Mode), Timestep,
        (Mode == ERSRecordingMode::Manual || bSynchronousCapture) ? TEXT("yes") : TEXT("no"),
        RS::BacklogPolicyName(Request.BacklogPolicy),
        *Driver.GetSessionRoot(), InitializedCount, TrackedActors.Num(), RegisteredPropertyTrackers.Num());
    Result.bStarted = true;
    return Result;
}

FString USensorWorldSubsystem::GetLandscapeGrassRecord() const
{
    return (Driver.IsSessionActive() && GrassControl.IsValid()) ? FString(GrassControl->GetEffectiveName())
                                                                : FString(TEXT("engine"));
}

bool USensorWorldSubsystem::IsLandscapeGrassOwned() const
{
    return Driver.IsSessionActive() && GrassControl.IsValid() && GrassControl->IsOwning();
}

FString USensorWorldSubsystem::GetLandscapeGrassRecordFor(bool bWorldSessionSensor) const
{
    if (!FRSLandscapeGrassControl::WorldHasLandscapeGrass(GetWorld())) { return TEXT("none"); }
    if (bWorldSessionSensor) { return GetLandscapeGrassRecord(); }
    // A controller (Group) or Manual sensor is never covered: while a world session owns the grass it
    // sees what was built around THAT session's cameras and gets no per-frame record.
    return IsLandscapeGrassOwned() ? FString(TEXT("uncovered")) : FString(TEXT("engine"));
}

void USensorWorldSubsystem::StopRecording()
{
    if (!Driver.IsSessionActive())
    {
        return;
    }

    // Read before the driver closes the session (the stop broadcasts an empty root).
    const FString EndedSessionRoot = Driver.GetSessionRoot();

    // The driver's stop order: every session sensor closes the session, the queued exports are
    // flushed, the sinks are told, BeforeSessionStops (below) runs, and only then does the session
    // stop reading as running (IsRecording).
    bLastStopExportsFlushed = Driver.EndSession(*this, Sinks, this);

    // The stopped session keeps its frame count until the next one starts.
    const int64 FinalFrameCount = Driver.GetFrameNumber();

    // No world session: nothing is judged against the actors no running session holds, and the
    // index and its spawn handler go.
    EndNameIndex();

    // What left after the last frame is never written (the NOTE at ExportActorMetadata): the written history and the
    // notes go with the recording.
    TrackedActors.Empty();
    PartLeaveReasons.Empty();

    // No session: an actor that arrives now is nobody's to judge for its name (a segmentation
    // sensor that registers one between sessions writes it at the next start, and on a marked level
    // that start audits it).
    SessionLevelMark.Reset();

    OnRecordingStateChanged.Broadcast(RecordingMode, TEXT(""));

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: Stopped recording - %lld frames captured"),
        FinalFrameCount);
}

void USensorWorldSubsystem::BeforeSessionStops()
{
    // Landscape grass goes back to the engine (ADR-0036) once the session's last capture is out.
    if (GrassControl.IsValid())
    {
        GrassControl->EndSession();
    }

    // NOTE: a step still owed at stop (the cadence's carried step) is discarded
    // uncounted; the summary counts only steps a tick dropped.
    if (Driver.GetTimestepsSkipped() > 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorWorldSubsystem: session '%s' skipped %lld timestep(s) of %.4f s (captured %lld frames); "
                 "the world advanced more than the timestep in one tick, so the capture rate was tick-bound."),
            *FPaths::GetCleanFilename(Driver.GetSessionRoot()), Driver.GetTimestepsSkipped(),
            SessionFixedTimestep, Driver.GetFrameNumber());
    }
}

FRecordingSession USensorWorldSubsystem::GetCurrentSession() const
{
    FRecordingSession Session;
    Session.SessionId = Driver.GetSessionId();
    Session.OutputPath = Driver.GetSessionRoot();
    Session.StartGameTime = SessionStartGameTime;
    Session.StartRealTime = SessionStartRealTime;
    Session.TotalFramesCaptured = Driver.GetFrameNumber();
    Session.FixedTimestep = SessionFixedTimestep;
    Session.TotalTimestepsSkipped = Driver.GetTimestepsSkipped();
    const FExportAccount Exports = Driver.GetExportAccount();
    Session.TotalExportsSkipped = Exports.FilesSkipped;
    Session.TotalExportWaits = Exports.Waits;
    Session.TotalExportWaitMs = Exports.WaitMs;
    Session.BacklogPolicy = Driver.GetBacklogPolicy();
    Session.TotalFramesDroppedByPolicy = Driver.GetFramesDroppedByBacklogPolicy();
    Session.bIsActive = Driver.IsSessionActive();
    return Session;
}

bool USensorWorldSubsystem::DrivesSensor(ISensorInterface& Sensor) const
{
    return Sensor.GetCommonSettings().ControlMode == ESensorControlMode::World;
}

const TCHAR* USensorWorldSubsystem::GetCapturePoint() const
{
    // EveryFrame / FixedTimestep capture from OnWorldTickStart, BEFORE the engine advances world
    // time for the tick; Manual captures only when `capture` asks, between ticks.
    // Test: RealisticSensors.DrivenBy.CapturePointInConfig.
    return RecordingMode == ERSRecordingMode::Manual ? TEXT("on_request") : TEXT("tick_start");
}

// ============================================================================
// Capture Control
// ============================================================================

bool USensorWorldSubsystem::CaptureManual(int64& OutFrame, TArray<FSensorCaptureReport>& OutReport,
    bool& OutExportsFlushed, double& OutFlushMs, FString& OutError)
{
    const TCHAR* ModeName =
        RecordingMode == ERSRecordingMode::EveryFrame ? TEXT("EveryFrame") :
        RecordingMode == ERSRecordingMode::Manual     ? TEXT("Manual") :
                                                        TEXT("FixedTimestep");

    if (!Driver.IsSessionActive())
    {
        OutError = TEXT("capture requires an active recording session in Manual mode (current: none)");
        return false;
    }
    if (RecordingMode != ERSRecordingMode::Manual)
    {
        OutError = FString::Printf(
            TEXT("capture requires an active recording session in Manual mode (current: %s)"), ModeName);
        return false;
    }

    // A `capture` asked for from inside a capture (a sensor's or a sink's callback) is refused
    // here, as an error the caller reads — it used to fall through to PerformGlobalCapture's
    // ensure, capture nothing and answer true with the frame BEFORE the one under way
    // (GetFrameNumber() - 1: -1 during frame 0).
    // Test: RealisticSensors.WorldSubsystem.CaptureManual.NestedCaptureRefused.
    if (bCaptureInProgress)
    {
        OutError = TEXT("capture refused: a capture is already in progress (capture was called from inside a capture)");
        return false;
    }
    if (!PerformGlobalCapture(&OutReport))
    {
        OutError = TEXT("capture failed: the recording subsystem has no world");
        return false;
    }

    // PerformGlobalCapture handed out the driver's frame number and then incremented it.
    OutFrame = Driver.GetFrameNumber() - 1;

    // The sensors' data is off the GPU and their exports are queued; block until
    // the writer threads have actually put the bytes on disk, so a `capture` reply
    // means "the files exist".
    const double FlushStart_s = FPlatformTime::Seconds();
    OutExportsFlushed = FSensorExportUtils::FlushPendingExports(5.0f);
    OutFlushMs = (FPlatformTime::Seconds() - FlushStart_s) * 1000.0;

    return true;
}

bool USensorWorldSubsystem::PerformGlobalCapture(TArray<FSensorCaptureReport>* OutReport)
{
    UWorld* World = GetWorld();
    if (!World)
    {
        return false;
    }

    // The capture's costs and report are members for the span of this call (see their NOTE).
    if (!ensureMsgf(!bCaptureInProgress, TEXT("USensorWorldSubsystem::PerformGlobalCapture: a capture is already in progress")))
    {
        return false;
    }
    bCaptureInProgress = true;

    // Manual-mode captures are synchronous: nothing ticks the readback pipeline
    // after this call, so the frame must land now — drained off the GPU, processed
    // and exported before PerformCapture returns — or it is never written at all.
    // (EveryFrame / FixedTimestep captures come from the tick, synchronous on request:
    // bSynchronousCapture in OnWorldTick.) Test: RealisticSensors.WorldSubsystem.SynchronousCapture.*
    const bool bSynchronous = true;

    CaptureReport = OutReport;

    // The driver's capture: the pending rescans, the metadata flush, the timing record, then the
    // hooks below around each session sensor's PerformCapture, and the frame counter.
    Driver.Capture(*this, World->GetTimeSeconds(), bSynchronous);

    CaptureReport = nullptr;
    bCaptureInProgress = false;
    return true;
}

void USensorWorldSubsystem::BeforeSensorsCapture(FSensorTimingInfo& TimingInfo)
{
    UWorld* World = GetWorld();

    // Per-sensor capture cost is measured on EVERY global capture — the tick's (FSensorCaptureDriver::
    // Tick) and `capture`'s (PerformGlobalCapture) —, not only when a caller asked for a report: the
    // FrameCosts artifact (AfterSensorsCapture) is written in all recording modes, and it is the only
    // record of a capture no RPC observed.
    CaptureCosts.Reset();

    // Export actor metadata
    if (bExportActorMetadata)
    {
        ExportActorMetadata(TimingInfo);
    }
    else
    {
        // A frame without TrackedActors carries no context: said once per session (RS ADR-0047
        // decision 8), also for a value an ARsContextKey's Value took since the start.
        WarnContextNotWritten();
    }

    // Landscape grass (ADR-0036): made resident for THIS capture's sensor positions — every session
    // sensor at once, one build — before any sensor renders. Every camera sensor's CaptureScene is
    // immediate, inside PerformCapture (the driver's loop, right after this), so no engine tick runs
    // between the build and the renders.
    // The resident set travels with the frame (FSensorTimingInfo::LandscapeGrass).
    if (GrassControl.IsValid() && Driver.IsSessionActive())
    {
        TArray<FVector> Cameras;
        if (GrassControl->IsOwning())
        {
            for (const TScriptInterface<ISensorInterface>& Sensor : Driver.GetSensors())
            {
                if (!Driver.IsSessionSensor(Sensor)) { continue; }
                // CAMERA sensors only (they render the grass): an IMU, GPS or LiDAR does not see it,
                // and grass built around one would change only the cost and the session's set.
                const USceneComponent* SC = Cast<UCameraSensorBase>(Sensor.GetObject());
                if (!SC) { SC = Cast<USceneCaptureCubeSensor>(Sensor.GetObject()); }
                if (SC)
                {
                    // Rounded to 0.1 cm and de-duplicated: a rig's co-located sensors are one camera.
                    const FVector L = SC->GetComponentLocation();
                    Cameras.AddUnique(FVector(FMath::RoundToDouble(L.X * 10.0) / 10.0,
                                              FMath::RoundToDouble(L.Y * 10.0) / 10.0,
                                              FMath::RoundToDouble(L.Z * 10.0) / 10.0));
                }
            }
        }
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_World_LandscapeGrass);
        TimingInfo.LandscapeGrass = GrassControl->PrepareCapture(World, Cameras);
    }
}

void USensorWorldSubsystem::AfterSensorCaptured(ISensorInterface& Sensor, UObject* SensorObj, bool bCaptured, double CostMs)
{
    FSensorCostEntry& Cost = CaptureCosts.AddDefaulted_GetRef();
    Cost.Name     = Sensor.GetSensorName();
    Cost.TypeName = SensorObj ? SensorObj->GetClass()->GetName() : TEXT("Unknown");
    Cost.CostMs   = CostMs;

    if (CaptureReport)
    {
        FSensorCaptureReport& Entry = CaptureReport->AddDefaulted_GetRef();
        Entry.SensorObject = SensorObj;
        Entry.bCaptured = bCaptured;
        Entry.CostMs = static_cast<float>(CostMs);
    }
}

void USensorWorldSubsystem::AfterSensorsCapture(const FSensorTimingInfo& TimingInfo)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_World_AfterSensorsCapture);
    UWorld* World = GetWorld();

    // <session>/FrameCosts/NNNNNN.json — the per-frame cost artifact. Written
    // synchronously (a few hundred bytes) so it lands even for a capture whose
    // reply nobody reads. Needs a session for its output path — every caller of this
    // function has one (the tick and CaptureManual both require an active session) — and the
    // thermal accumulator is consumed here. StartRecording
    // consumes whatever accumulated before the session (logged, not booked), so
    // frame 0 carries only its own solve.
    if (Driver.IsSessionActive())
    {
        double SolveMs = 0.0;
        if (UThermalWorldSubsystem* Thermal = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            SolveMs = Thermal->ConsumeSolveWallMs();
        }
        LastCaptureSolveMs = SolveMs;

        TSharedPtr<FJsonObject> CostRoot = MakeShared<FJsonObject>();
        CostRoot->SetField(TEXT("frame"), FSensorMetadataBuilder::ExactInteger(TimingInfo.FrameNumber));
        CostRoot->SetNumberField(TEXT("solve_ms"), SolveMs);

        double TotalMs = SolveMs;
        TArray<TSharedPtr<FJsonValue>> CostArr;
        for (const FSensorCostEntry& Cost : CaptureCosts)
        {
            TotalMs += Cost.CostMs;

            TSharedPtr<FJsonObject> Item = MakeShared<FJsonObject>();
            Item->SetStringField(TEXT("name"), Cost.Name);
            Item->SetStringField(TEXT("type"), Cost.TypeName);
            Item->SetNumberField(TEXT("cost_ms"), Cost.CostMs);
            CostArr.Add(MakeShared<FJsonValueObject>(Item));
        }
        if (GrassControl.IsValid() && GrassControl->IsOwning())
        {
            TotalMs += GrassControl->GetLastBuildMs();
        }
        CostRoot->SetNumberField(TEXT("total_ms"), TotalMs);
        CostRoot->SetArrayField(TEXT("sensors"), CostArr);
        if (GrassControl.IsValid() && GrassControl->IsOwning())
        {
            // What owning the grass cost this capture: the synchronous build before the renders. In
            // total_ms, as every other game-thread cost of the capture is. Absent unless owning, so a
            // world without landscape grass writes exactly what it wrote before (ADR-0036).
            CostRoot->SetNumberField(TEXT("landscape_grass_ms"), GrassControl->GetLastBuildMs());
        }

        FString CostString = RS::Json::Serialize(CostRoot.ToSharedRef());

        FSensorOutputRecord CostRecord = FSensorOutput::MakeSessionFrameRecord(
            Driver.GetSessionRoot(), TimingInfo, TEXT("FrameCosts"), TEXT("json"),
            FSensorPayload::MakeText(MoveTemp(CostString)));
        CostRecord.bSynchronous = true;

        // The FILE sink's own result: another sink's refusal is not a missing file.
        if (FSensorOutput::EmitSession(*this, CostRecord).WasRefusedBy(FName(RS::FileSinkName)))
        {
            // A refusal must be loud: a sparse FrameCosts dir with zero
            // diagnostics reads as an old-server artifact, not a disk problem.
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SensorWorldSubsystem: could not write frame-cost artifact %s in %s"),
                *CostRecord.GetRelativeFilePath(), *Driver.GetSessionRoot());
        }
    }
}

// ============================================================================
// Internal Methods
// ============================================================================

FString USensorWorldSubsystem::GenerateSessionId() const
{
    FDateTime Now = FDateTime::Now();
    return FString::Printf(TEXT("%04d%02d%02d_%02d%02d%02d"),
        Now.GetYear(), Now.GetMonth(), Now.GetDay(),
        Now.GetHour(), Now.GetMinute(), Now.GetSecond());
}

FString USensorWorldSubsystem::ResolveSessionOutputPath(const FString& OutputPath, const FString& SessionName)
{
    return FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputPath), SessionName);
}

bool USensorWorldSubsystem::IsPlainSessionFolderName(const FString& SessionName)
{
    // ONE rule for "a name that is one folder everywhere": the export path rule.
    return !SessionName.IsEmpty() && FSensorExportUtils::IsSafePathName(SessionName);
}

bool USensorWorldSubsystem::IsSessionFolder(const FString& Dir)
{
    // The marker only. A FrameCosts/ child counted too, for folders written before the marker existed
    // (2026-09-26); deleted in testbed 2.3 (1.5 review F11 (d)): such a folder is cleared by hand.
    return IFileManager::Get().FileExists(*FPaths::Combine(Dir, SessionMarkerFileName));
}

namespace
{
    /** True when Path is itself a symlink, junction or other reparse point (never followed). */
    bool IsLinkOrReparsePoint(const FString& Path)
    {
#if PLATFORM_WINDOWS
        const DWORD Attr = ::GetFileAttributesW(*FPaths::ConvertRelativePathToFull(Path));
        return Attr != INVALID_FILE_ATTRIBUTES && (Attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#elif PLATFORM_UNIX || PLATFORM_MAC
        struct stat St;
        return lstat(TCHAR_TO_UTF8(*Path), &St) == 0 && S_ISLNK(St.st_mode);
#else
        return false;
#endif
    }

    /** First link / reparse point at or under Dir, descending only into real directories. */
    bool FindLinkUnder(const FString& Dir, FString& OutLink)
    {
        TArray<FString> Subdirs;
        bool bFound = false;
        IFileManager::Get().IterateDirectory(*Dir, [&](const TCHAR* Entry, bool bIsDirectory)
        {
            const FString Path(Entry);
            if (IsLinkOrReparsePoint(Path))
            {
                OutLink = Path;
                bFound = true;
                return false;
            }
            if (bIsDirectory)
            {
                Subdirs.Add(Path);
            }
            return true;
        });
        if (bFound)
        {
            return true;
        }
        for (const FString& Sub : Subdirs)
        {
            if (FindLinkUnder(Sub, OutLink))
            {
                return true;
            }
        }
        return false;
    }

    bool IsEmptyDirectory(const FString& Dir)
    {
        bool bAny = false;
        IFileManager::Get().IterateDirectory(*Dir, [&bAny](const TCHAR*, bool) { bAny = true; return false; });
        return !bAny;
    }
}

bool USensorWorldSubsystem::CanMarkSessionFolder(const FString& Dir, FString& OutWhy)
{
    OutWhy.Reset();
    // Only a folder this start creates, or one already marked. An EMPTY folder RS did not make is refused too (2.3 step
    // 1 fix round): marked, another program could fill it and a later fresh start would delete what it put there.
    if (!IFileManager::Get().DirectoryExists(*Dir) || IsSessionFolder(Dir))
    {
        return true;
    }
    OutWhy = FString::Printf(TEXT("%s already exists and is not a recording-session folder (no %s in it): a session "
                                  "starts only in a folder RS creates for it, or in an earlier session's, because the "
                                  "marker it writes would let start_recording(fresh=true) delete that folder. Remove that "
                                  "folder, or pick another session name or output path"), *Dir, SessionMarkerFileName);
    return false;
}

ERSSessionFolderClear USensorWorldSubsystem::ClearSessionFolder(const FString& Dir, bool bDryRun,
                                                                FString* OutDetail, int32 Attempts,
                                                                float RetrySeconds)
{
    IFileManager& FM = IFileManager::Get();
    FString Scratch;
    FString& Detail = OutDetail ? *OutDetail : Scratch;
    if (!FM.DirectoryExists(*Dir))
    {
        return ERSSessionFolderClear::NothingToClear;
    }
    // Links FIRST, and never followed: UE's recursive delete iterates into a junction and deletes
    // the files it points at (found in review). A session tree RS wrote contains none.
    if (IsLinkOrReparsePoint(Dir))
    {
        Detail = Dir;
        return ERSSessionFolderClear::ContainsLink;
    }
    if (FindLinkUnder(Dir, Detail))
    {
        return ERSSessionFolderClear::ContainsLink;
    }
    if (IsEmptyDirectory(Dir))
    {
        return ERSSessionFolderClear::NothingToClear;
    }
    if (!IsSessionFolder(Dir))
    {
        Detail = FString::Printf(TEXT("no %s in it"), SessionMarkerFileName);
        return ERSSessionFolderClear::NotASessionFolder;
    }
    if (bDryRun)
    {
        return ERSSessionFolderClear::Cleared;
    }
    // Bounded retry: an antivirus or indexer can hold a just-written file for a moment.
    for (int32 i = 0; i < FMath::Max(1, Attempts); ++i)
    {
        FM.DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        if (!FM.DirectoryExists(*Dir))
        {
            return ERSSessionFolderClear::Cleared;
        }
        // A failed tree delete removes what it can, the marker possibly among it. Put the marker
        // back: this WAS a session folder, and a later fresh start must still recognise it.
        FFileHelper::SaveStringToFile(TEXT("RealisticSensors recording-session folder (restored after a partial delete).\n"),
                                      *FPaths::Combine(Dir, SessionMarkerFileName));
        if (i + 1 < Attempts)
        {
            FPlatformProcess::Sleep(RetrySeconds);
        }
    }
    Detail = FString::Printf(TEXT("still present after %d delete attempts %.2fs apart (a file held open?); "
                                  "what could be deleted was, and the folder keeps its session marker"),
                             FMath::Max(1, Attempts), RetrySeconds);
    return ERSSessionFolderClear::Locked;
}

FString USensorWorldSubsystem::SetupSessionPaths(const FString& SessionName)
{
    const FString SessionRoot = ResolveSessionOutputPath(BaseOutputPath, SessionName);
    IFileManager::Get().MakeDirectory(*SessionRoot, true);
    // The mark that makes this folder deletable by a later start_recording(fresh=true) — and the
    // only thing that does (IsSessionFolder). Constant text, so the session tree stays byte-stable.
    FFileHelper::SaveStringToFile(
        TEXT("RealisticSensors recording-session folder (USensorWorldSubsystem::SetupSessionPaths).\n"
             "start_recording(fresh=true) deletes a folder only when it carries this file.\n"),
        *FPaths::Combine(SessionRoot, SessionMarkerFileName));

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorWorldSubsystem: Session output path: %s"),
        *SessionRoot);
    return SessionRoot;
}
