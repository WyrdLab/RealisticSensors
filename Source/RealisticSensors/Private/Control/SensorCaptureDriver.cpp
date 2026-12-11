#include "Control/SensorCaptureDriver.h"
#include <atomic>
#include "Control/SensorWorldSubsystem.h"   // the world's FSensorExportClaims
#include "Core/RsNameLedger.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorOutput.h"
#include "Core/LogCategories.h"
#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"   // FPlatformTime::Seconds — per-sensor capture cost
#include "Engine/World.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_Capture_<type>: one Insights scope per sensor capture

// ============================================================================
// Export claims across drivers
// ============================================================================

FString FSensorExportClaims::FolderKey(const FString& Folder)
{
    FString Key = FPaths::ConvertRelativePathToFull(Folder);
    FPaths::NormalizeDirectoryName(Key);
    return TEXT("folder|") + Key.ToLower();
}

FString FSensorExportClaims::AddressKey(FName Sink, const FString& Address)
{
    // The sink's name is an FName — one sink whatever case a list spells it in ("ros", "ROS") —
    // so it is folded here; the address after it keeps its case (the keys compare with case).
    // Test: RealisticSensors.Controller.ExportName.SinkNameCaseIsOneSink.
    return FString::Printf(TEXT("sink|%s|%s"), *Sink.ToString().ToLower(), *Address);
}

TArray<FString> FSensorExportClaims::GetKeysHeldBy(const UObject* Sensor) const
{
    FScopeLock Guard(&Lock);
    TArray<FString> Keys;
    for (const TPair<FString, FClaim>& Pair : Claims)
    {
        if (Pair.Value.Sensor.Get() == Sensor) { Keys.Add(Pair.Key); }
    }
    Keys.Sort();
    return Keys;
}

bool FSensorExportClaims::Claim(const FString& Key, UObject* Sensor, const FSensorCaptureDriver* Driver,
    const FString& OwnerLogName, FClaim& OutHeldBy)
{
    FScopeLock Guard(&Lock);
    FClaim& Held = Claims.FindOrAdd(Key);
    if (Held.Sensor.IsValid() && Held.Sensor.Get() != Sensor)
    {
        OutHeldBy = Held;
        return false;
    }
    Held.Sensor = Sensor;
    Held.Driver = Driver;
    Held.Owner = OwnerLogName;
    return true;
}

void FSensorExportClaims::ReleaseSensor(const UObject* Sensor, const FSensorCaptureDriver* Driver)
{
    FScopeLock Guard(&Lock);
    // A destroyed holder's claim goes with it: it holds nothing (Claim) and would only grow the map.
    for (auto It = Claims.CreateIterator(); It; ++It)
    {
        const FClaim& Held = It.Value();
        if (!Held.Sensor.IsValid() || (Held.Sensor.Get() == Sensor && Held.Driver == Driver))
        {
            It.RemoveCurrent();
        }
    }
}

void FSensorExportClaims::ReleaseDriver(const FSensorCaptureDriver* Driver)
{
    // NOTE: by the driver's identity alone, no sensor looked at — this is what a driver's destructor
    // calls, possibly off the game thread, when the sensors may be half destroyed.
    FScopeLock Guard(&Lock);
    for (auto It = Claims.CreateIterator(); It; ++It)
    {
        if (It.Value().Driver == Driver)
        {
            It.RemoveCurrent();
        }
    }
}

int32 FSensorExportClaims::Num() const
{
    FScopeLock Guard(&Lock);
    int32 Live = 0;
    for (const TPair<FString, FClaim>& Pair : Claims)
    {
        Live += Pair.Value.Sensor.IsValid() ? 1 : 0;
    }
    return Live;
}

namespace
{
    /** The claims of the sensor's world: its USensorWorldSubsystem holds them. Null where there is
     *  none — a sensor outside any world, or a world that is not a game world — and no driver
     *  sees another's destinations there.
     *  Test: RealisticSensors.Controller.ExportName.NoWorldSubsystemNoClaims. */
    TSharedPtr<FSensorExportClaims, ESPMode::ThreadSafe> FindExportClaims(const UObject* SensorObj)
    {
        const UWorld* World = SensorObj ? SensorObj->GetWorld() : nullptr;
        const USensorWorldSubsystem* WorldSubsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        return WorldSubsystem ? WorldSubsystem->GetExportClaims().ToSharedPtr() : nullptr;
    }

#if CPUPROFILERTRACE_ENABLED
    /** The Insights scope name of one sensor's capture, by its type (static strings: no per-capture
     *  formatting), so a trace says which sensor a frame's game-thread time went to. */
    const TCHAR* CaptureScopeName(ESensorType Type)
    {
        switch (Type)
        {
            case ESensorType::DVSCamera:         return TEXT("RS_Capture_DVS");
            case ESensorType::RGBCamera:         return TEXT("RS_Capture_RGB");
            case ESensorType::RGBCubeCamera:     return TEXT("RS_Capture_Cube");
            case ESensorType::DepthCamera:       return TEXT("RS_Capture_Depth");
            case ESensorType::SemanticCamera:    return TEXT("RS_Capture_Segmentation");
            case ESensorType::OpticalFlowCamera: return TEXT("RS_Capture_OpticalFlow");
            case ESensorType::ThermalCamera:     return TEXT("RS_Capture_Thermal");
            case ESensorType::LiDAR:             return TEXT("RS_Capture_LiDAR");
            case ESensorType::IMU:               return TEXT("RS_Capture_IMU");
            case ESensorType::Custom:            return TEXT("RS_Capture_Custom");
            case ESensorType::None:              break;
        }
        return TEXT("RS_Capture_None");
    }
#endif
}

uint64 FSensorCaptureDriver::NewKey()
{
    static std::atomic<uint64> Next{1};   // 0 means "none"
    return Next.fetch_add(1);
}

FSensorCaptureDriver::~FSensorCaptureDriver()
{
    if (const TSharedPtr<FSensorExportClaims, ESPMode::ThreadSafe> Claims = ClaimedIn.Pin())
    {
        Claims->ReleaseDriver(this);
    }
    // A session still running would otherwise stay "running" in the ledger for the rest of the
    // world, and the names it wrote locked. Through the pointer taken at BeginSession: there is no
    // owner to ask here. If the world's subsystem died first, the ledger died with it: nothing to end.
    if (bSessionActive)
    {
        if (const TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> Ledger = NamesNotedIn.Pin())
        {
            Ledger->NoteSessionEnded(SessionKey);
        }
    }
    // DEBT: the session's sensors are NOT given their backlog policy back here (EndSession gives each one Wait): this
    // destructor touches no UObject, because it may run on the garbage collector's thread. A sensor that outlives a
    // driver destroyed mid-session keeps the session's policy until the next session hands it one (BeginSession and
    // AddSensor always do, before its folder and its init); until then a sensor_config.json it writes outside any
    // session (an init, a folder change) states the old policy, and under "drop" a capture made outside any session
    // (a caller driving the sensor directly) can drop a frame where it would otherwise have waited, counted in
    // frames_dropped_by_policy. The proper version, if that case ever matters: the owner gives the policy back in its
    // own teardown on the game thread (BeginDestroy), before the driver goes.
}

// ============================================================================
// Members
// ============================================================================

bool FSensorCaptureDriver::AddSensor(ISensorCaptureDriverOwner& Owner, const TScriptInterface<ISensorInterface>& Sensor)
{
    if (!Sensor)
    {
        return false;
    }

    // Check if already registered
    for (const auto& Existing : Sensors)
    {
        if (Existing.GetInterface() == Sensor.GetInterface())
        {
            return false;
        }
    }

    Sensors.Add(Sensor);

    // A sensor that LEFT this session cannot rejoin it: the session was CLOSED for it when it
    // left (OnRecordingSessionEnded, or its own shutdown) — its per-session records
    // (instance_map.json) and files are final, and reopening them would rewrite a finished
    // account. (Often it also missed destroy / rescan dispatch while it was away — after an
    // EndPlay; not after a direct unregister from either owner, which leaves the world's sensor
    // list alone — but the rule does not rest on that.) It becomes a member all the same
    // — one outside the running session (not in SessionSensors: no folder, no init, no session
    // opened, no capture, no session end) — so the NEXT BeginSession takes it like any member.
    // Nothing else would register it again: its own BeginPlay, which is what registers a sensor,
    // has already run. Reachable through RegisterSensor / UnregisterSensor (BlueprintCallable on
    // both owners) and a sensor's EndPlay + BeginPlay pair under a session that keeps running
    // (its level hidden and shown again while its controller sits on another actor);
    // SetControlMode is refused while recording, and detach destroys the component.
    // Tests: RealisticSensors.Controller.Driver.LeftSensorDoesNotRejoin,
    // RealisticSensors.WorldSubsystem.Takeover.LeftSensorCannotRejoinSession.
    if (bSessionActive && SensorsLeftSession.Contains(TWeakObjectPtr<UObject>(Sensor.GetObject())))
    {
        // Said here, so Capture's "is NOT captured" Warning does not say it a second time.
        SensorsWarnedNotCaptured.Add(TWeakObjectPtr<UObject>(Sensor.GetObject()));
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("%s: '%s' left the running recording session and cannot rejoin it: "
                 "it is registered but NOT recorded in this session, and will be recorded from the next session"),
            *Owner.GetCaptureDriverLogName(), *Sensor->GetSensorName());
        return true;
    }

    // Gap B: when a sensor is registered AFTER the session began, it would otherwise
    // miss the per-sensor init loop that runs at session start (BeginSession) and
    // silently stay uninitialized. Mirror that loop's two steps —
    // assign export path, then initialize — for sensors arriving mid-session, so host
    // adapters can attach sensors to actors mid-game without restarting the session.
    // Only applies to sensors the owner drives (DrivesSensor);
    // others got registered for bookkeeping only.
    // Test: RealisticSensors.Controller.GapB.PostStartRegister.AutoInitializes.
    bool bRefusedForSession = false;
    if (bSessionActive)
    {
        if (Owner.DrivesSensor(*Sensor))
        {
            // The session's backlog policy first: every config the join writes (a reroute's, the init's, the session
            // start's) states it. Taken back where the sensor is refused.
            Sensor->SetSessionBacklogPolicy(BacklogPolicy);
            if (!AssignSensorExportPath(Owner, Sensor.GetInterface(), Sensor.GetObject()))
            {
                // Its folder is taken in this session: refused, not recorded (the attach reply
                // names it). It stays registered, so the next session considers it again.
                bRefusedForSession = true;
                Sensor->SetSessionBacklogPolicy(ESensorBacklogPolicy::Wait);
            }
            else if (!Sensor->IsInitialized())
            {
                Sensor->InitializeSensor();
                if (!Sensor->IsInitialized())
                {
                    ReleaseClaimsOfUnstarted(Sensor.GetObject());
                }
            }
            else
            {
                // Already initialized (attached mid-session): InitializeSensor will not run,
                // so the session has to be opened for it here — the same call BeginSession
                // makes for its sensors.
                Sensor->OnRecordingSessionStarted();
            }
            // It joined: its host's name recorded as written — here, not at admission (BeginSession
            // does the same for the sensors a session begins with). Not for a refused sensor, nor for
            // one that did not initialize.
            // Tests: RealisticSensors.Names.Report.SensorHostJoinsMidSession,
            // .HostOfASensorThatFailedToInitializeIsNotWritten.
            if (!bRefusedForSession && IsSessionSensor(Sensor))
            {
                NoteHostWritten(Owner, Sensor);
            }
        }
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("%s: Registered sensor '%s' (total: %d)%s"),
        *Owner.GetCaptureDriverLogName(), *Sensor->GetSensorName(), Sensors.Num(),
        bRefusedForSession ? TEXT(" - REFUSED for the running session, its folder or export name is taken") : TEXT(""));
    return true;
}

void FSensorCaptureDriver::ReleaseClaimsOfUnstarted(const UObject* Sensor)
{
    // A sensor taken in whose InitializeSensor did not take (a sensor refused for another data asset or tag prefix than
    // its world's, RS ADR-0051) writes nothing: its folder and sink addresses go back, for another owner's sensor. It
    // stays taken in and is listed as not initialized (GetNotInitializedMembers). Test:
    // RealisticSensors.Labels.Lifetime.RefusedSessionSensorHoldsNoFolder.
    if (const TSharedPtr<FSensorExportClaims, ESPMode::ThreadSafe> Claims = ClaimedIn.Pin())
    {
        Claims->ReleaseSensor(Sensor, this);
    }
}

void FSensorCaptureDriver::LeaveSession(const TScriptInterface<ISensorInterface>& Sensor)
{
    if (!Sensor)
    {
        return;
    }

    // Leaving an active session (an unregister: EndPlay, detach_sensor, a direct call; a
    // ShutdownSensor while the session holds the sensor) closes it for this sensor exactly as
    // EndSession would, so a sensor that leaves mid-session still drains and exports its
    // in-flight tail into this session and writes its final session_stats. Decided by the set
    // the session took in (SessionSensors), not the CURRENT ControlMode: detach_sensor sets Manual
    // before it destroys the component. A refused sensor, and a member the owner does not drive,
    // were never in the session. SetControlMode itself is refused while recording.
    // Tests: RealisticSensors.Controller.UnregisterMidCaptureDrainsTail, .DetachModeSwitchKeepsTail,
    // RealisticSensors.Lifecycle.ShutdownMidSessionDrainsTail.Controller, .World.
    // NOTE: the sensor is marked left AFTER it closed the session, not before: what it
    // writes while closing (segmentation's lifetime end frames) asks for the driver that drives
    // it, and that is this one for as long as the session holds it (HoldsInRunningSession) — its
    // mode may already say Manual. Test: RealisticSensors.DrivenBy.HeldWhileLeavingSession.
    // NOTE: "left the session" is the RECORDED fact — the session held the sensor — not its
    // initialized state at this moment: only the close needs it initialized. A held sensor whose
    // InitializeSensor failed leaves too, and must not rejoin the session when it registers again.
    // (A held sensor is shut down only through ISensorInterface::ShutdownSensor, which leaves
    // first, so a shut-down sensor has always left by then.)
    // Tests: RealisticSensors.CaptureDriver.UninitializedSensorThatLeftDoesNotRejoin,
    // .ShutDownSensorThatLeftDoesNotRejoin.
    // NOTE: a sensor that left stays in SessionSensors until it is removed — it is still a member
    // the session took in, so a capture's Warning names it as shut down (WarnIfDrivenButNotCaptured)
    // — but it is not HELD (IsHeldInSession): not captured, closed, flushed or holding its folder.
    // Test: RealisticSensors.Controller.Driver.CaptureDoesNotInitialize.
    // NOTE: a sensor already being closed (SensorsClosing) is not closed again: one that shuts
    // itself down inside its own OnRecordingSessionEnded comes back here through ShutdownSensor
    // while it is still held (it is marked left only after the close, above), and would recurse
    // until the stack overflowed. That nested ShutdownSensor only tears down.
    // Test: RealisticSensors.Lifecycle.ShutdownInsideSessionEndDoesNotRecurse.
    if (!HoldsInRunningSession(Sensor.GetObject()) || SensorsClosing.Contains(TWeakObjectPtr<UObject>(Sensor.GetObject())))
    {
        return;
    }
    if (Sensor->IsInitialized())
    {
        CloseSessionFor(Sensor);
    }
    else
    {
        // Not closed (nothing to close), but it leaves the session's policy behind all the same.
        Sensor->SetSessionBacklogPolicy(ESensorBacklogPolicy::Wait);
    }
    SensorsLeftSession.Add(TWeakObjectPtr<UObject>(Sensor.GetObject()));
    HostNames.Remove(Sensor.GetObject());
    // It left the session: what it held is free for another driver's sensor, as its folder is
    // for another sensor of this one.
    if (const TSharedPtr<FSensorExportClaims, ESPMode::ThreadSafe> Claims = ClaimedIn.Pin())
    {
        Claims->ReleaseSensor(Sensor.GetObject(), this);
    }
}

void FSensorCaptureDriver::CloseSessionFor(const TScriptInterface<ISensorInterface>& Sensor)
{
    // Marked while it closes, so a ShutdownSensor it calls from inside its close does not close it
    // again (LeaveSession's NOTE).
    const TWeakObjectPtr<UObject> Key(Sensor.GetObject());
    SensorsClosing.Add(Key);
    Sensor->OnRecordingSessionEnded();
    SensorsClosing.Remove(Key);
    // The session is over for it: its drops by the policy go into the session's total, and outside a session it waits.
    if (!SensorsClosedThisSession.Contains(Key))
    {
        SensorsClosedThisSession.Add(Key);
        FramesDroppedByPolicyOfClosed += Sensor->GetFramesDroppedByBacklogPolicy();
    }
    Sensor->SetSessionBacklogPolicy(ESensorBacklogPolicy::Wait);
}

int64 FSensorCaptureDriver::GetFramesDroppedByBacklogPolicy() const
{
    int64 Total = FramesDroppedByPolicyOfClosed;
    if (bSessionActive)
    {
        for (const TScriptInterface<ISensorInterface>& Sensor : Sensors)
        {
            const TWeakObjectPtr<UObject> Key(Sensor.GetObject());
            if (IsSessionSensor(Sensor) && !SensorsClosing.Contains(Key) && !SensorsClosedThisSession.Contains(Key))
            {
                Total += Sensor->GetFramesDroppedByBacklogPolicy();
            }
        }
    }
    return Total;
}

void FSensorCaptureDriver::RemoveSensor(ISensorCaptureDriverOwner& Owner, const TScriptInterface<ISensorInterface>& Sensor)
{
    if (!Sensor)
    {
        return;
    }

    // A sensor the session holds leaves it BEFORE removal (LeaveSession); then the session's
    // record of it goes with its membership.
    LeaveSession(Sensor);
    SessionSensors.Remove(TWeakObjectPtr<UObject>(Sensor.GetObject()));
    HostNames.Remove(Sensor.GetObject());

    // A refusal describes a registered sensor: one that leaves is no longer reported (and its
    // weak pointer would otherwise go stale in get_recording_status).
    FolderRefusals.RemoveAll([&Sensor](const FSensorFolderRefusal& R) { return R.Sensor.Get() == Sensor.GetObject(); });

    int32 RemovedCount = Sensors.RemoveAll([&Sensor](const TScriptInterface<ISensorInterface>& S) {
        return S.GetInterface() == Sensor.GetInterface();
    });

    if (RemovedCount > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("%s: Unregistered sensor '%s' (remaining: %d)"),
            *Owner.GetCaptureDriverLogName(), *Sensor->GetSensorName(), Sensors.Num());
    }
}

void FSensorCaptureDriver::CleanupInvalidSensors()
{
    Sensors.RemoveAll([](const TScriptInterface<ISensorInterface>& S) {
        return !S;
    });
}

const FSensorFolderRefusal* FSensorCaptureDriver::FindFolderRefusal(const UObject* Sensor) const
{
    return Sensor ? FolderRefusals.FindByPredicate(
        [Sensor](const FSensorFolderRefusal& R) { return R.Sensor.Get() == Sensor; }) : nullptr;
}

bool FSensorCaptureDriver::IsSessionSensor(const TScriptInterface<ISensorInterface>& Sensor) const
{
    return Sensor && Sensor->IsInitialized() && IsHeldInSession(Sensor.GetObject());
}

bool FSensorCaptureDriver::IsHeldInSession(const UObject* Sensor) const
{
    const TWeakObjectPtr<UObject> Key(const_cast<UObject*>(Sensor));
    return SessionSensors.Contains(Key) && !SensorsLeftSession.Contains(Key);
}

FSensorCaptureDriver::EMemberStanding FSensorCaptureDriver::StandingOf(const TScriptInterface<ISensorInterface>& Sensor) const
{
    if (FindFolderRefusal(Sensor.GetObject()))
    {
        return EMemberStanding::Refused;
    }
    if (!SessionSensors.Contains(TWeakObjectPtr<UObject>(Sensor.GetObject())))
    {
        return EMemberStanding::NotTakenIn;
    }
    return Sensor->IsInitialized() ? EMemberStanding::Held : EMemberStanding::NotInitialized;
}

FSensorCaptureDriver::FSessionMemberCount FSensorCaptureDriver::CountSessionMembers() const
{
    FSessionMemberCount Count;
    for (const TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        if (!Sensor)
        {
            continue;
        }
        ++Count.Members;
        switch (StandingOf(Sensor))
        {
            case EMemberStanding::Refused:        ++Count.Refused; break;
            case EMemberStanding::NotTakenIn:     ++Count.NotTakenIn; break;
            case EMemberStanding::Held:           ++Count.Held; break;
            case EMemberStanding::NotInitialized: ++Count.NotInitialized; break;
        }
    }
    return Count;
}

TArray<const UObject*> FSensorCaptureDriver::GetNotInitializedMembers() const
{
    TArray<const UObject*> Out;
    for (const TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        if (Sensor && StandingOf(Sensor) == EMemberStanding::NotInitialized)
        {
            Out.Add(Sensor.GetObject());
        }
    }
    return Out;
}

bool FSensorCaptureDriver::HasMembersToCapture() const
{
    for (const TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        // Left and registered again: left, and no longer in the taken-in set (RemoveSensor took it
        // out). One shut down under the session left it too, but is still a member it took in.
        const TWeakObjectPtr<UObject> Key(Sensor.GetObject());
        if (Sensor && !(bSessionActive && SensorsLeftSession.Contains(Key) && !SessionSensors.Contains(Key)))
        {
            return true;
        }
    }
    return false;
}

bool FSensorCaptureDriver::HoldsInRunningSession(const UObject* Sensor) const
{
    return bSessionActive && IsHeldInSession(Sensor);
}

const FString* FSensorCaptureDriver::FindHostName(const UObject* Sensor) const
{
    return bSessionActive ? HostNames.Find(Sensor) : nullptr;
}

void FSensorCaptureDriver::WarnIfDrivenButNotCaptured(ISensorCaptureDriverOwner& Owner,
    const TScriptInterface<ISensorInterface>& Sensor)
{
    UObject* SensorObj = Sensor.GetObject();
    // Not this owner's to capture, or refused for its folder (said when it was refused).
    if (!Owner.DrivesSensor(*Sensor) || FindFolderRefusal(SensorObj))
    {
        return;
    }
    bool bAlreadyWarned = false;
    SensorsWarnedNotCaptured.Add(TWeakObjectPtr<UObject>(SensorObj), &bAlreadyWarned);
    if (bAlreadyWarned)
    {
        return;
    }
    // A refusal must be loud: such a sensor produces no frames and nothing else says so.
    const TCHAR* Why = SessionSensors.Contains(TWeakObjectPtr<UObject>(SensorObj))
        ? TEXT("it is not initialized (it was shut down, or its InitializeSensor failed) and a capture does not initialize a sensor")
        : TEXT("the running session did not take it in (it was not driven by this owner when the session began or when it registered); "
               "unregister and register it, or start a new session");
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("%s: '%s' is NOT captured in this session: %s. Said once per sensor per session."),
        *Owner.GetCaptureDriverLogName(), *Sensor->GetSensorName(), Why);
}

// ============================================================================
// Path Assignment
// ============================================================================

bool FSensorCaptureDriver::HoldsFrameFiles(const FString& Folder)
{
    IFileManager& Files = IFileManager::Get();
    if (Folder.IsEmpty() || !Files.DirectoryExists(*Folder))
    {
        return false;
    }
    bool bFound = false;
    Files.IterateDirectoryRecursively(*Folder, [&bFound](const TCHAR* Name, bool bIsDirectory)
    {
        if (bIsDirectory)
        {
            return true;
        }
        const FString Base = FPaths::GetBaseFilename(Name);
        bFound = Base.Len() >= 6;
        for (int32 i = 0; bFound && i < Base.Len(); ++i)
        {
            bFound = FChar::IsDigit(Base[i]);
        }
        return !bFound;   // stop at the first frame file
    });
    return bFound;
}

namespace
{
    /** One name-addressed sink in a sensor's list: the address it gives the sensor's records, and
     *  how it spells the host alone (FRsNameSinkSpelling::SpelledHost). */
    struct FExportNameAddress
    {
        FName Sink;
        FString Address;
        FString SpelledHost;
    };

    /** The address each name-addressed sink in Sensor's list gives its records under HostName
     *  (a non-empty ISensorSink::GetExportNameAddress; the file sink has none), by sink: ONE
     *  reading for the claims and for the host write the session records. */
    TArray<FExportNameAddress, TInlineAllocator<2>> ExportNameAddresses(ISensorInterface& Sensor, const FString& HostName)
    {
        TArray<FExportNameAddress, TInlineAllocator<2>> Addresses;
        const FString SensorName = Sensor.GetSensorName();
        const UObject* SinkOwner = nullptr;
        for (const FName& SinkName : FSensorOutput::ResolveSinks(Sensor, SinkOwner))
        {
            // A name no module registered receives nothing (reported where records are emitted).
            const FSensorSinkPtr Sink = FSensorSinkRegistry::Get().Find(SinkName);
            const FString Address = Sink.IsValid() ? Sink->GetExportNameAddress(HostName, SensorName) : FString();
            if (!Address.IsEmpty())
            {
                Addresses.Add({ SinkName, Address, Sink->GetExportNameAddress(HostName, FRsNameRegistry::HostSpellingProbeSensor()) });
            }
        }
        return Addresses;
    }
}

bool FSensorCaptureDriver::AssignSensorExportPath(ISensorCaptureDriverOwner& Owner, ISensorInterface* Sensor, UObject* SensorObj)
{
    // The host its records name (FSensorOutput's FillSensorIdentity asks the same function), and
    // its name, read ONCE for the folder, the claims and — once admitted — every record of the
    // session (HostNames): a LOOKUP. The write is recorded when the sensor joins the session
    // (NoteHostWritten): a refused sensor writes nothing. Empty for no host: no host segment in the
    // folder.
    AActor* OwningActor = FSensorInterfaceUtils::GetSensorHostActor(SensorObj);
    const FString HostName = OwningActor ? FRsNameRegistry::NameForLookup(OwningActor) : FString();

    FString Path = FSensorInterfaceUtils::BuildSensorExportPath(
        SessionRoot,
        HostName,
        Sensor->GetSensorName());

    // Folders never collide (owner's rule): a sensor whose
    // folder a sensor of THIS session already holds is refused for the session — not initialized,
    // captured or closed by it — and start_recording / attach_sensor name it. Only this session's
    // assignments count: another sensor's OutputPath may still be a previous session's folder.
    // Its own OutputPath is left alone (it writes nothing this session).
    // Tests: RealisticSensors.Export.FolderCollisionRefused, .ReusedSessionNameNoFalseCollision,
    // RealisticSensors.Controller.FolderCollisionRefused, .Driver.FoldersJudgedPerSession.
    if (UObject* Holder = FSensorInterfaceUtils::FindExportPathHolder(Sensors, SensorObj, Path,
            *Owner.GetCaptureDriverLogName(),
            [this](const UObject* Other) { return IsHeldInSession(Other); }))
    {
        FSensorFolderRefusal& Refusal = FolderRefusals.AddDefaulted_GetRef();
        Refusal.Sensor = SensorObj;
        Refusal.TakenBy = Holder;
        Refusal.Folder = Path;
        return false;
    }

    // Destinations never collide ACROSS drivers either. The check above sees this driver's session
    // only; each USensorController runs its own driver, and the world recorder another. What a
    // RUNNING session of any driver in this world holds — this one's included: a sink's address
    // collides WITHIN a session too ("Cam-1" and "Cam_1" on one host are two folders and, in the
    // ros sink, one topic; the second is refused whole, files included) — is refused to the
    // second claimant exactly as a taken folder is — the same refusal record, the same RPC
    // fields, ONE Error naming both:
    //   - the resolved FOLDER, always (two drivers on one folder overwrite each other's files);
    //   - the ADDRESS each name-addressed sink in the sensor's list gives it
    //     (ISensorSink::GetExportNameAddress; the file sink has none). The ros sink's topic prefix
    //     is the same for two same-named actors whatever root each writes under.
    // So spawned copies of one Blueprint (one class-default RS_Name), each with its own controller
    // and output root and files only, all record; with a name-addressed sink listed, or under one
    // root, the second is refused. The claims live in the world's USensorWorldSubsystem
    // (FSensorExportClaims).
    // NOTE: judged HERE — at session begin and when a sensor joins. An RS_Name or a sink list
    // changed afterwards is not looked at again by the running session, and the Error says so.
    // Tests: RealisticSensors.Controller.ExportName.*.
    if (const TSharedPtr<FSensorExportClaims, ESPMode::ThreadSafe> Claims = FindExportClaims(SensorObj))
    {
        // The identity the sensor's records carry (FSensorOutput's FillSensorIdentity): "Unknown" for
        // no host.
        const FString ClaimHostName = OwningActor ? HostName : FString(TEXT("Unknown"));

        struct FWanted { FString Key; FString What; FString Fix; };
        TArray<FWanted, TInlineAllocator<4>> Wanted;
        Wanted.Add({ FSensorExportClaims::FolderKey(Path), FString::Printf(TEXT("its folder %s"), *Path),
            TEXT("give each actor its own RS_Name tag, or each owner its own output root") });
        for (const FExportNameAddress& Address : ExportNameAddresses(*Sensor, ClaimHostName))
        {
            Wanted.Add({ FSensorExportClaims::AddressKey(Address.Sink, Address.Address),
                FString::Printf(TEXT("'%s', the address the sink '%s' gives its records by export name"), *Address.Address, *Address.Sink.ToString()),
                TEXT("give each actor its own RS_Name tag") });
        }

        ClaimedIn = Claims;
        for (const FWanted& Want : Wanted)
        {
            FSensorExportClaims::FClaim HeldBy;
            if (Claims->Claim(Want.Key, SensorObj, this, Owner.GetCaptureDriverLogName(), HeldBy))
            {
                continue;
            }
            // Nothing of a refused sensor stays held: what it claimed before this one goes back.
            // Test: RealisticSensors.Controller.ExportName.RefusedSensorHoldsNothing.
            Claims->ReleaseSensor(SensorObj, this);

            UObject* Holder = HeldBy.Sensor.Get();
            UE_LOG(LogRealisticSensors, Error,
                TEXT("%s: '%s' on actor '%s' is REFUSED for this session (not recorded): %s is held by '%s' on actor '%s' "
                     "in the running session of %s. Two actors resolve to one export name (the same RS_Name tag: spawned "
                     "copies of one Blueprint share its class default; or one FName in two sublevels): %s. Names are read "
                     "when a session begins and when a sensor registers with its owner: a tag changed now does nothing "
                     "for the running session — start a new one, or unregister and register this sensor"),
                *Owner.GetCaptureDriverLogName(), *GetPathNameSafe(SensorObj), *GetNameSafe(OwningActor), *Want.What,
                *GetPathNameSafe(Holder), *GetNameSafe(FSensorInterfaceUtils::GetSensorHostActor(Holder)), *HeldBy.Owner, *Want.Fix);
            FSensorFolderRefusal& Refusal = FolderRefusals.AddDefaulted_GetRef();
            Refusal.Sensor = SensorObj;
            Refusal.TakenBy = Holder;
            Refusal.Folder = Path;
            return false;
        }
    }
    // Given its folder and its addresses: the session has taken it in, under THIS name for every
    // record it makes in the session — from the sensor_config.json its InitializeSensor writes on
    // (S13 of the name registry): a direct tag edit does not move its records. No host: not cached
    // (its records say "Unknown"). A refused sensor never gets here.
    // Test: RealisticSensors.Names.Lock.HostNameIsTheFolders.
    SessionSensors.Add(SensorObj);
    if (OwningActor)
    {
        HostNames.Add(SensorObj, HostName);
    }

    const bool bPathChanged = Sensor->GetCommonSettings().OutputPath != Path;
    Sensor->GetCommonSettings().OutputPath = Path;

    if (bPathChanged)
    {
        Sensor->OnExportPathChanged();
    }

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("%s: Assigned path '%s' to sensor '%s'"),
        *Owner.GetCaptureDriverLogName(), *Path, *Sensor->GetSensorName());
    return true;
}

void FSensorCaptureDriver::NoteHostWritten(const ISensorCaptureDriverOwner& Owner, const TScriptInterface<ISensorInterface>& Sensor)
{
    // Recorded where the sensor JOINS the session (IsSessionSensor: taken in and initialized), not
    // where AssignSensorExportPath admits it: a sensor that failed to initialize writes nothing, and
    // its host is not held.
    // Test: RealisticSensors.Names.Report.HostOfASensorThatFailedToInitializeIsNotWritten.
    // The name the session admitted it under (HostNames), not the tags read again: the ledger records
    // exactly the name its folder and records carry, even when the tags changed while it initialized.
    // Test: RealisticSensors.Names.Lock.HostNameIsTheFolders.
    // No host: no folder segment, "Unknown" in its records, nothing cached, nothing recorded.
    // A copy, not a pointer into HostNames: the ledger's write can run hooks that reach this driver.
    const AActor* Host = FSensorInterfaceUtils::GetSensorHostActor(Sensor.GetObject());
    const FString* Cached = FindHostName(Sensor.GetObject());
    if (!Host || !Cached)
    {
        return;
    }
    const FString HostName = *Cached;
    FRsNameWrite Write = FRsNameRegistry::WriteBy(ERsNameWriter::SensorHost, *this, Owner);
    for (const FExportNameAddress& Address : ExportNameAddresses(*Sensor, HostName))
    {
        Write.AddressSinks.Add({ Address.Sink, Address.SpelledHost });
    }
    FRsNameRegistry::NameForWriting(Host, Write, HostName);
}

// ============================================================================
// Session
// ============================================================================

int32 FSensorCaptureDriver::BeginSession(ISensorCaptureDriverOwner& Owner, const FString& InSessionRoot,
    const FString& InSessionId, double WorldNow, const TArray<FName>& Sinks,
    const UObject* SinkOwner, ESensorBacklogPolicy InBacklogPolicy)
{
    // A QUIET start numbers the world's instances again from 1 (RS ADR-0052 decision 12): first of all, before this
    // session is running in the ledger, before any sensor is given its folder or initialized, and before the session
    // opens in its sensors, so a sensor started below reads the new numbers and the map each segmentation sensor writes
    // as the session opens (RebaseRecordsToSession, ExportInstanceMap) holds what its first frame draws. The world
    // judges quiet (its ledger of names, in which every owner notes its session, and its instance readers). One place
    // for every owner; a driver with no ledger (a test owner, no game world) notes its session nowhere the world can see
    // it, and keeps the numbers.
    // Tests: RealisticSensors.Labels.Numbers.QuietSessionStartNumbersAgain, .SessionStartBesideALiveSessionKeepsNumbers.
    if (Owner.FindNameLedger())
    {
        UWorld* World = Owner.GetDriverWorld();
        if (USensorWorldSubsystem* WorldSubsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr)
        {
            // Which readers this session takes in: the members its owner drives (one refused for its folder below
            // is counted too; its records then stay open, and the next start's line says so).
            WorldSubsystem->NumberInstancesAgainAtSessionStart(Owner.GetCaptureDriverLogName(),
                [this, &Owner](const UObject* Reader)
                {
                    for (const TScriptInterface<ISensorInterface>& Member : Sensors)
                    {
                        if (Member.GetObject() == Reader)
                        {
                            ISensorInterface* Sensor = Member.GetInterface();
                            return Sensor && Owner.DrivesSensor(*Sensor);
                        }
                    }
                    return false;
                });
        }
    }

    SessionRoot = InSessionRoot;
    BacklogPolicy = InBacklogPolicy;
    FramesDroppedByPolicyOfClosed = 0;
    SensorsClosedThisSession.Empty();
    NameNamespace = FSensorExportClaims::FolderKey(InSessionRoot);
    SessionId = InSessionId;
    SessionKey = NewKey();
    FrameNumber = 0;
    bSessionActive = true;

    // The session is running in the world's ledger of names before any of its writes (the host
    // writes below, an owner's take-in writes after this returns).
    NamesNotedIn = Owner.FindNameLedger();
    if (const TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> Ledger = NamesNotedIn.Pin())
    {
        Ledger->NoteSessionBegan(SessionKey);
    }

    // Sensors that left the previous session may join this one.
    SensorsLeftSession.Empty();
    SensorsWarnedNotCaptured.Empty();
    bInvalidStepLogged = false;
    // Folders are this session's: collisions are judged against it alone, and a sensor
    // refused last session is considered again.
    SessionSensors.Empty();
    HostNames.Empty();
    FolderRefusals.Empty();

    Cadence.Reset(WorldNow);

    // An export pool that could not be created is tried, and reported, again in this session.
    FSensorExportUtils::RetryExportPool();

    // What the export queue does is counted from here (GetExportAccount).
    ExportStatsAtBegin = FSensorExportUtils::GetQueueStats();
    ExportAccountAtEnd = FExportAccount();

    // The session's first capture has no interval (ADR-0034): the previous capture belongs to
    // another session, and a takeover (reattach) must produce what a fresh session (direct) does.
    PreviousCaptureNs = INDEX_NONE;

    // The session's sinks open before any sensor writes into it (sensor_config.json at init).
    FSensorOutput::NotifySessionStarted(Sinks, SinkOwner, { SessionRoot, SessionId, SessionKey, DriverKey });

    // Cleanup invalid sensors before processing
    CleanupInvalidSensors();

    // Assign paths and initialize the sensors the owner drives
    int32 InitializedCount = 0;
    // The folders of this session that already hold frames of an earlier recording (RS ADR-0052, decision 12's line of
    // 2026-11-19): a recording starts at frame 0, so it writes over frame numbers whose files may stay beside its own, and
    // those carry the earlier recording's instance numbers. Looked at here, where each folder is given, before any
    // FRAME of this session is written into it (this session's sensor_config.json may already be there, written when
    // the folder changed: it is no frame file). One Warning for the session, after the loop.
    // NOTE: a controller (its folder is shared on purpose and unmarked) meets it at every start into a used folder. The
    // world's recorder refuses such a start before it gets here (USensorWorldSubsystem::StartRecordingSession asks the
    // same HoldsFrameFiles once for the session folder, which holds every folder looked at here), so for it this
    // Warning is left only for a frame that lands AFTER that check: a plain restart into the running session's own
    // folder, when no frame of that session was on disk at the check -- each capture writes its FrameCosts file at once,
    // so only when that write failed and no sensor frame had landed yet -- and its tail lands as the start stops it.
    // Kept for that, not refused on.
    // Tests: RealisticSensors.CaptureDriver.UsedFolder.*.
    TArray<FString> FoldersWithOlderFrames;

    for (TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        if (!Sensor)
        {
            continue;
        }

        // Only handle the sensors the owner drives
        if (!Owner.DrivesSensor(*Sensor))
        {
            continue;
        }

        // The session's backlog policy (testbed perf 3d decision 4) BEFORE its folder, its init and the session's
        // opening: every config the sensor writes for this session states it (sensor_config.json `backlog_policy`).
        // A sensor never reads it from its world. Taken back where the sensor is refused.
        // Test: RealisticSensors.BacklogPolicy.ReachesEverySessionSensor.
        Sensor->SetSessionBacklogPolicy(BacklogPolicy);

        // Assign export path — or refuse the sensor for this session: its folder is taken.
        if (!AssignSensorExportPath(Owner, Sensor.GetInterface(), Sensor.GetObject()))
        {
            Sensor->SetSessionBacklogPolicy(ESensorBacklogPolicy::Wait);
            continue;
        }
        if (HoldsFrameFiles(Sensor->GetCommonSettings().OutputPath))
        {
            FoldersWithOlderFrames.Add(Sensor->GetCommonSettings().OutputPath);
        }

        // Initialize if needed (its counter starts at 0 there); a sensor already initialized, by an earlier session or
        // by hand, has its counter set back to 0: every session numbers its frames from 0.
        if (!Sensor->IsInitialized())
        {
            Sensor->InitializeSensor();
        }
        else
        {
            Sensor->SetFrameCounter(0);
        }
        if (Sensor->IsInitialized())
        {
            InitializedCount++;
        }
        else
        {
            ReleaseClaimsOfUnstarted(Sensor.GetObject());
        }
    }

    TArray<FString> OwnFolders;
    Owner.GetOwnFrameFolders(SessionRoot, OwnFolders);
    for (const FString& Folder : OwnFolders)
    {
        if (HoldsFrameFiles(Folder))
        {
            FoldersWithOlderFrames.Add(Folder);
        }
    }
    if (FoldersWithOlderFrames.Num() > 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("%s: this recording starts at frame 0 in %d folder(s) that already hold frames of an earlier recording "
                 "(the first: %s). The older frames stay on disk and belong to the earlier recording: their instance ids "
                 "are the earlier recording's instance_map.json, not this one's. Record into a new session folder to keep "
                 "one recording per folder"),
            *Owner.GetCaptureDriverLogName(), FoldersWithOlderFrames.Num(), *FoldersWithOlderFrames[0]);
    }

    // Every sensor now points at this session with its counter set: open the session.
    // After the path loop, not inside it, so a sensor's session start never runs against
    // a half-rerouted set of siblings.
    for (TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        if (IsSessionSensor(Sensor))
        {
            // Its host's name recorded as written — here, at join, not at admission (AddSensor does
            // the same for one that joins later): a sensor that failed to initialize writes nothing.
            // Tests: RealisticSensors.Names.Report.SensorHostAndTrackedActor,
            // .HostOfASensorThatFailedToInitializeIsNotWritten.
            NoteHostWritten(Owner, Sensor);
            Sensor->OnRecordingSessionStarted();
        }
    }

    return InitializedCount;
}

bool FSensorCaptureDriver::EndSession(ISensorCaptureDriverOwner& Owner, const TArray<FName>& Sinks, const UObject* SinkOwner)
{
    if (!ensureMsgf(bSessionActive, TEXT("FSensorCaptureDriver::EndSession: no session is running")))
    {
        return true;
    }

    // Close the session in every sensor FIRST, while each export path still points at
    // this session and the frame counter still holds its final count. A takeover's
    // BeginSession reroutes every sensor right after the stop returns; anything a sensor
    // still owed this session has to be written before then or it lands in the next one.
    // The sensors the session took in, not the ones the owner drives by now (SessionSensors).
    for (TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        if (IsSessionSensor(Sensor))
        {
            CloseSessionFor(Sensor);
        }
    }
    // Every sensor the session took in gives its policy back, the ones not closed above included (a sensor whose
    // InitializeSensor failed was handed the policy before its init): outside a session a sensor waits. Not one that
    // left (it gave it back then), nor a member this session did not take in (another owner may record it).
    // Test: RealisticSensors.BacklogPolicy.WaitBackForUninitializedSensors.
    for (TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        const TWeakObjectPtr<UObject> Key(Sensor.GetObject());
        if (Sensor && SessionSensors.Contains(Key) && !SensorsLeftSession.Contains(Key))
        {
            Sensor->SetSessionBacklogPolicy(ESensorBacklogPolicy::Wait);
        }
    }

    // The session-end drain QUEUED the in-flight tail; put it on disk before stop
    // returns, as the Manual `capture` reply does. A caller may kill the process right after
    // stop_recording (the demo taskkills UE), and a queued export dies with it.
    // (Shutting the sensors down before this drain discarded a controller session's ~3-frame
    // tail. Test: RealisticSensors.Controller.StopCapturing.DrainsTail.)
    const bool bExportsFlushed = FSensorExportUtils::FlushPendingExports(5.0f);
    if (!bExportsFlushed)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("%s: session '%s' stopped with its exports NOT flushed within 5 s; "
                 "some of its files may not be on disk yet%s"),
            *Owner.GetCaptureDriverLogName(), *FPaths::GetCleanFilename(SessionRoot), Owner.GetUnflushedStopNote());
    }

    // A file the export queue refused is not on disk and never will be: say so ONCE, with the
    // count, where the session ends (RS ADR-0041). Every sensor's `frames_exported` counts frames
    // HANDED to export, so without this a session that lost files reads as complete.
    // After the sensors' drain, which can itself be refused. Each file was named in its own line.
    // Test: RealisticSensors.Export.Queue.SkippedFileIsCounted.
    ExportAccountAtEnd = ExportAccountSinceBegin();
    if (ExportAccountAtEnd.FilesSkipped > 0)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("%s: session '%s' LOST %lld file(s): the export queue was full (MaxPendingExports=%d) and "
                 "refused them. Each is named in an 'Export skipped' line; a sensor's own count is "
                 "its sensor_config.json session_stats.files_skipped%s"),
            *Owner.GetCaptureDriverLogName(), *FPaths::GetCleanFilename(SessionRoot), ExportAccountAtEnd.FilesSkipped,
            FSensorExportUtils::MaxPendingExports, Owner.GetSkippedExportsStopNote());
    }
    // Backpressure that lost nothing still cost game-thread time: say how much, so a slow
    // session is not a mystery (the stalled ticks themselves show as skipped timesteps).
    if (ExportAccountAtEnd.Waits > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("%s: session '%s': the game thread waited for the export queue %lld time(s), %.0f ms in total "
                 "(MaxPendingExports=%d, %d export thread(s)) - capture ran faster than files reach disk"),
            *Owner.GetCaptureDriverLogName(), *FPaths::GetCleanFilename(SessionRoot), ExportAccountAtEnd.Waits,
            ExportAccountAtEnd.WaitMs, FSensorExportUtils::MaxPendingExports, FSensorExportUtils::GetExportThreadCount());
    }

    // After the sensors' final writes, so a sink closing its session has seen all of them.
    FSensorOutput::NotifySessionEnded(Sinks, SinkOwner, { SessionRoot, SessionId, SessionKey, DriverKey });

    // The owner's own teardown, while the session still reads as active.
    Owner.BeforeSessionStops();

    // After every sensor's final write: its names are no longer held. The member key —
    // GetSessionKey() reads 0 once the session is inactive.
    if (const TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> Ledger = NamesNotedIn.Pin())
    {
        Ledger->NoteSessionEnded(SessionKey);
    }
    bSessionActive = false;
    // The session holds nothing any more: another driver's session may take its folders and addresses.
    // Test: RealisticSensors.Controller.ExportName.FirstSessionEndFreesName.
    if (const TSharedPtr<FSensorExportClaims, ESPMode::ThreadSafe> Claims = ClaimedIn.Pin())
    {
        Claims->ReleaseDriver(this);
    }
    // Its records are made: the names they carried are no longer the session's (FindHostName).
    HostNames.Empty();
    return bExportsFlushed;
}

FExportAccount FSensorCaptureDriver::ExportAccountSinceBegin() const
{
    const FExportQueueStats Now = FSensorExportUtils::GetQueueStats();
    FExportAccount Account;
    Account.FilesSkipped = Now.TotalExportsSkipped - ExportStatsAtBegin.TotalExportsSkipped;
    Account.Waits = Now.TotalExportWaits - ExportStatsAtBegin.TotalExportWaits;
    Account.WaitMs = Now.TotalExportWaitMs - ExportStatsAtBegin.TotalExportWaitMs;
    return Account;
}

FExportAccount FSensorCaptureDriver::GetExportAccount() const
{
    return bSessionActive ? ExportAccountSinceBegin() : ExportAccountAtEnd;
}

// ============================================================================
// Cadence and capture
// ============================================================================

bool FSensorCaptureDriver::IsValidCadenceStep(float Step)
{
    return FMath::IsFinite(Step) && Step >= USensorWorldSubsystem::MinFixedTimestep;
}

void FSensorCaptureDriver::Tick(ISensorCaptureDriverOwner& Owner, double WorldNow, ESensorCadenceMode Mode, float Step,
    bool bSynchronous)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Driver_Tick);
    // Metadata a lifecycle event marked stale is written once per tick, capturing or not: one write
    // per sensor for any burst of lifecycle events.
    FlushSensorMetadata();

    if (!bSessionActive)
    {
        return;
    }

    const ISensorCaptureDriverOwner::FCadenceWords Words = Owner.GetCadenceWords();

    // A step can be written mid-session (a controller's CaptureInterval; its StartCapturing refuses
    // an invalid one, as StartRecording refuses an invalid FixedTimestep): said once per session,
    // nothing captured; the span is not owed once it is valid again.
    // Test: RealisticSensors.Controller.Cadence.InvalidIntervalRefused.
    if (Mode == ESensorCadenceMode::FixedStep && !IsValidCadenceStep(Step))
    {
        if (!bInvalidStepLogged)
        {
            bInvalidStepLogged = true;
            UE_LOG(LogRealisticSensors, Error,
                TEXT("%s: %s %g s is not a finite value >= %g s; "
                     "nothing is captured by the tick until it is (said once per capture session)"),
                *Owner.GetCaptureDriverLogName(), Words.Setting, Step, USensorWorldSubsystem::MinFixedTimestep);
        }
        Cadence.Rebase(WorldNow);
        return;
    }

    // ONE cadence for both owners (FSensorCaptureCadence, RS ADR-0039 decision 2): it follows WORLD
    // time, so FixedStep carries its remainder, and a tick at an instant this session already
    // captured — by a tick or on request — captures nothing. Manual is a Rebase: world time that
    // passes under it is not owed to a later FixedStep, and not a skip.
    // Tests: RealisticSensors.Controller.Cadence.FixedIntervalCarriesRemainder,
    // .TickNeverRecapturesAnInstant, .ManualSpanIsNotOwed; RealisticSensors.WorldSubsystem.FixedTimestep.*.
    const FSensorCadenceDecision Decision = Cadence.Tick(WorldNow, Mode, Step, PreviousCaptureNs);
    if (Decision.Skipped > 0)
    {
        // GetTimestepsSkipped() already includes this tick's.
        if (GetTimestepsSkipped() == Decision.Skipped)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("%s: %s %.4f s but the world advanced %.4f s since the last tick; skipped %d %s(s). "
                     "The capture rate is tick-bound (at most one capture per tick, one %s carried); "
                     "skipped %ss are counted in %s. Further skips log at Verbose."),
                *Owner.GetCaptureDriverLogName(), Words.Setting, Step, Decision.WorldDelta, Decision.Skipped, Words.Step,
                Words.Step, Words.Step, Words.SkipCount);
        }
        else
        {
            UE_LOG(LogRealisticSensors, Verbose,
                TEXT("%s: skipped %d %s(s) (world advance %.4f s, %s %.4f s)"),
                *Owner.GetCaptureDriverLogName(), Decision.Skipped, Words.Step, Decision.WorldDelta, Words.Setting, Step);
        }
    }
    if (Decision.bCapture)
    {
        Capture(Owner, WorldNow, bSynchronous);
    }
}

void FSensorCaptureDriver::FlushSensorMetadata()
{
    for (TScriptInterface<ISensorInterface>& Sensor : Sensors)
    {
        // Not a sensor that left the running session: its files there are final.
        // Test: RealisticSensors.Lifecycle.LeftSensorMetadataNotFlushed.
        if (Sensor && Sensor->IsInitialized() && !FindFolderRefusal(Sensor.GetObject())
            && !(bSessionActive && SensorsLeftSession.Contains(TWeakObjectPtr<UObject>(Sensor.GetObject()))))
        {
            Sensor->FlushDeferredMetadata();
        }
    }
}

void FSensorCaptureDriver::Capture(ISensorCaptureDriverOwner& Owner, double WorldNow, bool bSynchronous)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Driver_Capture);
    // A capture belongs to a session: its frame number, its interval and who is captured are the
    // session's. The owners refuse a capture with no session themselves (the world's `capture`
    // reply, a controller's CaptureNow Warning).
    if (!ensureMsgf(bSessionActive, TEXT("FSensorCaptureDriver::Capture: no session is running")))
    {
        return;
    }

    // Nothing to capture — no member, or only members that left this session and registered again
    // (the next session's) — and an owner that counts no frame for that.
    // Test: RealisticSensors.Controller.Driver.LeftMemberAloneIsNoCapture.
    if (!Owner.CapturesWithoutMembers() && !HasMembersToCapture())
    {
        return;
    }

    // Late-spawn rescans still pending are dispatched first (rescans, metadata flush, capture): the
    // world tick dispatches them at its start, so an actor spawned since — before a controller's
    // capture later in the tick, or a `capture` RPC between ticks — would be captured unlabelled.
    // Tests: RealisticSensors.Controller.Driver.PendingRescansBeforeCapture,
    // RealisticSensors.WorldSubsystem.CaptureManual.PendingRescansBeforeCapture.
    if (const UWorld* World = Owner.GetDriverWorld())
    {
        if (USensorWorldSubsystem* WorldSubsystem = World->GetSubsystem<USensorWorldSubsystem>())
        {
            WorldSubsystem->DispatchPendingRescans();
            // A controller session writes no TrackedActors: context values held now reach none of
            // its frames unless a world session writes them (RS ADR-0047 decision 8, its Warning).
            if (Owner.GetNameOwner() == ERsNameOwner::Controller)
            {
                WorldSubsystem->NoteControllerCapture(GetSessionKey(), Owner.GetCaptureDriverLogName());
            }
        }
    }

    // A manual `capture` RPC (or a controller's CaptureNow) can land between ticks, after an
    // event the tick flush has not seen yet; the metadata a frame is decoded against must be on
    // disk with it. Test: RealisticSensors.Controller.Driver.MetadataFlushedBeforeCapture.
    FlushSensorMetadata();

    // An instant at this world time (ADR-0034: capture_start_ns == capture_end_ns), with the
    // MEASURED interval since this session's previous capture — after skipped timesteps it is
    // the whole gap, not one FixedTimestep, so velocities stay true across a skip.
    // Test: RealisticSensors.CaptureTime.MeasuredIntervalAfterSkip.
    FSensorTimingInfo TimingInfo = FSensorTimingInfo::AtCapture(FrameNumber, WorldNow, PreviousCaptureNs);
    PreviousCaptureNs = TimingInfo.CaptureEndNs;
    TimingInfo.bSynchronous = bSynchronous;

    Owner.BeforeSensorsCapture(TimingInfo);

    // Iterate backwards to allow removal during iteration
    for (int32 i = Sensors.Num() - 1; i >= 0; --i)
    {
        TScriptInterface<ISensorInterface>& Sensor = Sensors[i];

        // Remove invalid sensors
        if (!Sensor)
        {
            Sensors.RemoveAtSwap(i);
            continue;
        }

        // Only the session's sensors: the ones it took in (driven, folder free — a sensor
        // refused for this session is not captured, even when it is initialized from an earlier
        // session) that are initialized. Not "driven by the owner NOW": the session is opened,
        // captured and closed on ONE set (IsSessionSensor). An uninitialized member is skipped,
        // never initialized here: that is the session's begin and the join (AddSensor).
        // A member the owner drives that falls outside the set is named once, not skipped in
        // silence. Tests: RealisticSensors.Controller.Driver.CaptureDoesNotInitialize,
        // RealisticSensors.CaptureDriver.CaptureFollowsRecordedSession.
        if (!IsSessionSensor(Sensor))
        {
            WarnIfDrivenButNotCaptured(Owner, Sensor);
            continue;
        }

        const double CaptureStart_s = FPlatformTime::Seconds();
        bool bCaptured = false;
        {
            TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(CaptureScopeName(Sensor->GetSensorType()));
            bCaptured = Sensor->PerformCapture(TimingInfo);
        }
        const double CostMs = (FPlatformTime::Seconds() - CaptureStart_s) * 1000.0;

        Owner.AfterSensorCaptured(*Sensor, Sensor.GetObject(), bCaptured, CostMs);
    }

    Owner.AfterSensorsCapture(TimingInfo);

    FrameNumber++;
}
