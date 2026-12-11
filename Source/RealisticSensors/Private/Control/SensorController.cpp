#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Core/LogCategories.h"

// ============================================================================
// Construction
// ============================================================================

USensorController::USensorController()
{
    PrimaryComponentTick.bCanEverTick = true;
    PrimaryComponentTick.bStartWithTickEnabled = true;
    PrimaryComponentTick.TickGroup = TG_PrePhysics;
}

// ============================================================================
// UActorComponent Interface
// ============================================================================

void USensorController::BeginPlay()
{
    Super::BeginPlay();

    // Sensors register themselves - no discovery needed
    // Just start capturing if auto-start is enabled
    if (bAutoStart)
    {
        StartCapturing();
    }
}

void USensorController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    StopCapturing();
    Driver.ClearSensors();
    Super::EndPlay(EndPlayReason);
}

void USensorController::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
    Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

    // The driver's tick (the metadata flush every tick, capturing or not; while a session runs the
    // cadence, its skip lines and the capture), called from the component tick — AFTER the engine
    // advanced world time for the tick (RS ADR-0039 decision 4). The cadence follows that WORLD
    // time, not DeltaTime.
    // NOTE: the world subsystem captures at tick start, BEFORE the advance. In one engine tick a
    // controller's stamp is therefore one tick later than a world-driven capture's, and equals the
    // NEXT tick's world capture (RS ADR-0034, "What would make it wrong"; ADR-0039 decision 1).
    // Test: RealisticSensors.DrivenBy.ControllerFrameJoinsNextWorldFrame.
    const UWorld* World = GetWorld();
    CompletedCaptureTiming.Reset();
    Driver.Tick(*this, World ? World->GetTimeSeconds() : 0.0, GetCadenceMode(), CaptureInterval, bSynchronousCapture);
    BroadcastCompletedCapture();
}

// ============================================================================
// Sensor Registration
// ============================================================================

void USensorController::RegisterSensor(TScriptInterface<ISensorInterface> Sensor)
{
    // The duplicate check, the "left the session, cannot rejoin" rule and joining a running
    // session (Capturing or Paused: its folder, then its init) are the driver's.
    Driver.AddSensor(*this, Sensor);
}

void USensorController::UnregisterSensor(TScriptInterface<ISensorInterface> Sensor)
{
    // Leaving a running session closes it for this sensor first (the driver's), as the world
    // subsystem's UnregisterSensor does.
    Driver.RemoveSensor(*this, Sensor);
}

void USensorController::LeaveSession(const TScriptInterface<ISensorInterface>& Sensor)
{
    Driver.LeaveSession(Sensor);
}

// ============================================================================
// Timing Configuration
// ============================================================================

float USensorController::CaptureIntervalForRate(float RateHz)
{
    // Clamped at BOTH ends: the shortest interval is the smallest StartCapturing accepts
    // (USensorWorldSubsystem::MinFixedTimestep), so a rate set through SetCaptureRate can never be
    // refused there — attach_controller sets its capture_rate_hz through it and does not check the start.
    // NOTE: the clamp is on the INTERVAL, not the rate: 1 / MinFixedTimestep is a hair under
    // 1000 in float, so clamping the rate against it called 1000 Hz out of range.
    // Test: RealisticSensors.Controller.Cadence.SetCaptureRateStaysStartable.
    constexpr float MaxInterval = 10.0f;   // 0.1 Hz
    // A positive rate's interval is in [0, +Inf] and Clamp takes both ends (an infinite rate, a
    // rate so small its interval overflows); zero, a negative rate and NaN are the slowest rate.
    return RateHz > 0.0f
        ? FMath::Clamp(1.0f / RateHz, USensorWorldSubsystem::MinFixedTimestep, MaxInterval)
        : MaxInterval;
}

void USensorController::SetCaptureRate(float RateHz)
{
    // Clamped, and said so (CaptureIntervalForRate).
    const float Asked = 1.0f / RateHz;
    const float Interval = CaptureIntervalForRate(RateHz);
    if (!(Interval == Asked))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorController on %s: capture rate %g Hz is outside [0.1, %g] Hz; using %g Hz"),
            *GetNameSafe(GetOwner()), RateHz, 1.0f / USensorWorldSubsystem::MinFixedTimestep, 1.0f / Interval);
    }
    CaptureInterval = Interval;
}

// ============================================================================
// Capture Control
// ============================================================================

void USensorController::StartCapturing()
{
    const ESensorCaptureState StateBefore = GetCaptureState();
    if (StateBefore == ESensorCaptureState::Capturing)
    {
        return;
    }

    // Refused before anything is touched, as StartRecording refuses an invalid FixedTimestep: such
    // an interval would capture nothing and say nothing (FSensorCaptureCadence::ConsumeFixedTimestep
    // returns 0 for a non-positive step). From Paused the controller stays Paused.
    // Test: RealisticSensors.Controller.Cadence.InvalidIntervalRefused.
    if (TickPolicy == ESensorTickPolicy::FixedInterval && !IsCaptureIntervalValid())
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SensorController on %s: StartCapturing refused - CaptureInterval %g s is not a finite value >= %g s"),
            *GetNameSafe(GetOwner()), CaptureInterval, USensorWorldSubsystem::MinFixedTimestep);
        return;
    }

    UpdateTickGroup();

    // From Paused the session StopCapturing has not ended continues: no new frame numbering, no
    // second Started to the sinks (it would leave their notifications unbalanced), no session
    // reopened in the sensors. Test: RealisticSensors.Controller.Driver.StartFromPausedResumes.
    if (StateBefore == ESensorCaptureState::Paused)
    {
        ResumeCapturing();
        return;
    }

    bPaused = false;

    // The driver opens the session: its frame counter, previous capture time (a session's first
    // frame has no interval, ADR-0034) and cadence reset; the sinks are told before any sensor
    // writes (sensor_config.json at init); then every sensor this controller drives is given its
    // folder under the session root, initialized and has the session opened. A sensor still
    // initialized from the previous session numbers this one's files from 000000 (every session does).
    // NOTE: the root is the resolved OutputPath itself — no session level, and no .rs_session
    // marker (RS ADR-0039, owner's decision 4 and the correction under decision 6).
    // The session's backlog policy is the property as it is now, fixed for the session (BacklogPolicy).
    Driver.BeginSession(*this, GetResolvedOutputPath(), FString(),
        GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, Sinks, this, BacklogPolicy);

    OnStateChanged.Broadcast(this, true);

    // The line accounts for every member, by what the session did with it: the count is the
    // sensors it HOLDS (taken in and initialized), and a member outside it is named by its reason
    // — refused (its folder, or its address in a name-addressed sink, is held by another running
    // session), not initialized, or not driven by this controller (DrivesSensor: its control mode
    // names another owner, which may well record it). A line that counted every member said
    // "Started capturing 2 sensors" over a session that wrote no file.
    // A Warning only when this session records NOTHING although it has a sensor of its own to
    // record: members that are all another owner's are not a fault, and neither is no member yet.
    // Tests: RealisticSensors.Controller.Driver.StartLineCountsHeldSensors, .StartLineNamesEveryMember.
    const FSensorCaptureDriver::FSessionMemberCount Count = Driver.CountSessionMembers();
    if (Count.Held == Count.Members)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("%s: Started capturing %d sensors, Policy=%d, Interval=%.4f"),
            *GetCaptureDriverLogName(), Count.Held, static_cast<int32>(TickPolicy), CaptureInterval);
    }
    else
    {
        const FString Others = FString::Printf(TEXT("%d refused, %d not initialized, %d not driven by this controller"),
            Count.Refused, Count.NotInitialized, Count.NotTakenIn);
        if (Count.Held == 0 && Count.Refused + Count.NotInitialized > 0)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("%s: Started capturing, but the session holds NO sensor (of %d: %s): this session records nothing. ")
                TEXT("Policy=%d, Interval=%.4f"),
                *GetCaptureDriverLogName(), Count.Members, *Others, static_cast<int32>(TickPolicy), CaptureInterval);
        }
        else
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("%s: Started capturing %d of %d sensors (%s), Policy=%d, Interval=%.4f"),
                *GetCaptureDriverLogName(), Count.Held, Count.Members, *Others, static_cast<int32>(TickPolicy), CaptureInterval);
        }
    }
}

void USensorController::StopCapturing()
{
    if (!Driver.IsSessionActive())
    {
        return;
    }

    // A controller capture is a session, so it ENDS like one — the driver's stop order, the world
    // recorder's: every sensor the session took in closes it first, while its path and counter are
    // still this session's (the in-flight tail drains and exports, RS ADR-0035; per-session files
    // close), then the queued exports are flushed, then the sinks are told. The sensors are NOT
    // shut down (RS ADR-0039, owner's decision 3): they stay initialized for the next session.
    // Tests: RealisticSensors.Controller.StopCapturing.EndsSessionKeepsSensors,
    // RealisticSensors.Controller.Driver.StopKeepsSensorsInitialized (the tail: at the driver's flush).
    const bool bExportsFlushed = Driver.EndSession(*this, Sinks, this);
    bPaused = false;
    OnStateChanged.Broadcast(this, false);

    // The driver's Warning names this controller when the flush timed out, and its Error when the
    // export queue refused files (a controller has no stop reply to carry the count; RS ADR-0041);
    // the stop line repeats both.
    UE_LOG(LogRealisticSensors, Log,
        TEXT("%s: Stopped after %lld frames (exports flushed: %s; files skipped by the export queue: %lld)"),
        *GetCaptureDriverLogName(), Driver.GetFrameNumber(), bExportsFlushed ? TEXT("yes") : TEXT("NO"),
        Driver.GetExportAccount().FilesSkipped);
}

void USensorController::PauseCapturing()
{
    if (IsCapturing())
    {
        bPaused = true;
        OnStateChanged.Broadcast(this, false);
    }
}

void USensorController::ResumeCapturing()
{
    if (IsPaused())
    {
        // The world time that passed while paused is not owed, and not a skip: each paused tick
        // rebased the cadence (GetCadenceMode: Manual), and so does the resume, for an advance since.
        Driver.RebaseCadence(GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0);
        bPaused = false;
        OnStateChanged.Broadcast(this, true);
    }
}

void USensorController::CaptureNow()
{
    // A capture belongs to a session (its frame number, its folders, who is in it): with none
    // running it is refused, loudly — the world recorder's rule (CaptureManual fails without a
    // session). Paused is a running session: CaptureNow is how a paused controller captures.
    // Test: RealisticSensors.Controller.Driver.CaptureNowNeedsASession.
    if (!Driver.IsSessionActive())
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("%s: CaptureNow refused - no capture session is running (StartCapturing first); nothing was captured"),
            *GetCaptureDriverLogName());
        return;
    }
    // The driver's capture: nothing when only members outside the session are left
    // (CapturesWithoutMembers), the pending rescans, the metadata flush, the timing record — this
    // session's frame number and the MEASURED interval since its previous capture (ADR-0034) —, then
    // the hooks around each driven sensor's PerformCapture, and the frame counter.
    const UWorld* World = GetWorld();
    CompletedCaptureTiming.Reset();
    Driver.Capture(*this, World ? World->GetTimeSeconds() : 0.0, bSynchronousCapture);
    BroadcastCompletedCapture();
}

int32 USensorController::RescanAllSensors()
{
    // The thermal tag pass first, as the world's RescanAllSensors: a thermal sensor's Rescan
    // reads the UThermalObjectComponents the pass synthesises from RS_Thermal* tags, so without
    // it a tag written directly (Blueprint, C++) stayed invisible to this controller's sensors.
    // The registry is the WORLD's: an actor whose component the pass ADDS or REMOVES is dispatched
    // (RescanActor) to every Subsystem-policy sensor in the world, not only to this controller's.
    // A value CHANGED on an existing component dispatches nothing: only this controller's sensors
    // reconcile it here (rescan_world does it for all). Test: RealisticSensors.Lifecycle.Rescan.ControllerRunsThermalTagPass.
    if (UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            ThermalSubsys->RescanWorldForThermalTags();
        }
    }

    int32 Count = 0;
    for (const TScriptInterface<ISensorInterface>& Sensor : Driver.GetSensors())
    {
        if (!Sensor) { continue; }
        Sensor->Rescan();
        Count++;
    }
    UE_LOG(LogRealisticSensors, Log,
        TEXT("%s: Rescanned %d sensors (rescan_controller)"), *GetCaptureDriverLogName(), Count);
    return Count;
}

// ============================================================================
// Internal - Output Path
// ============================================================================

FString USensorController::GetResolvedOutputPath() const
{
    return FSensorInterfaceUtils::ResolveOutputPath(OutputPath);
}

// ============================================================================
// Internal - Capture Logic
// ============================================================================

bool USensorController::IsCaptureIntervalValid() const
{
    return FSensorCaptureDriver::IsValidCadenceStep(CaptureInterval);
}

ESensorCadenceMode USensorController::GetCadenceMode() const
{
    // Paused, and the Manual policy, capture nothing from the tick, and the world time that passes is
    // not owed to a later FixedInterval, nor a skip (the driver's Manual is a Rebase). TickPolicy can
    // be written mid-session. Tests: RealisticSensors.Controller.Cadence.ManualSpanIsNotOwed,
    // .PausedSpanIsNotOwed.
    if (bPaused || TickPolicy == ESensorTickPolicy::Manual)
    {
        return ESensorCadenceMode::Manual;
    }
    // FixedInterval carries its remainder (a nominal 30 Hz at 100 Hz ticks is 30 Hz, not every 4th
    // tick); EveryFrame and PostPhysics capture every new world instant.
    // Tests: RealisticSensors.Controller.Cadence.FixedIntervalCarriesRemainder, .TickNeverRecapturesAnInstant.
    return TickPolicy == ESensorTickPolicy::FixedInterval ? ESensorCadenceMode::FixedStep : ESensorCadenceMode::EveryInstant;
}

void USensorController::BroadcastCompletedCapture()
{
    // Broadcast once the capture is COMPLETE in the driver too — its frame counter has moved on,
    // so GetCurrentFrameNumber() in a handler is the next frame's — not from inside the after-hook:
    // a handler may stop and start the controller, and a session begun inside the hook would have
    // its frame counter moved on by the capture that was still finishing (its first frame: 1).
    // A copy: a handler may capture again. Only when the driver did capture (the after-hook ran): a
    // capture it refused, or a tick that did not capture, leaves nothing to announce.
    // Test: RealisticSensors.Controller.Driver.CaptureCompleteAfterCounter.
    if (CompletedCaptureTiming.IsSet())
    {
        // Reset before the broadcast: a handler's own CaptureNow sets and announces its frame, and
        // the outer tick must not announce that frame a second time.
        const FSensorTimingInfo Completed = CompletedCaptureTiming.GetValue();
        CompletedCaptureTiming.Reset();
        OnCaptureComplete.Broadcast(Completed);
    }
}

void USensorController::BeforeSensorsCapture(FSensorTimingInfo& /*Timing*/)
{
    // RS ADR-0036: deterministic landscape grass covers WORLD recording sessions only. While one owns
    // the grass the engine neither creates nor discards any, and RS builds it around the world
    // session's sensors alone — so what this controller's sensors see depends on where those are.
    // Not refused (the capture itself is valid); said once per world session, loudly.
    if (const UWorld* World = GetWorld())
    {
        if (const USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>())
        {
            if (WS->IsLandscapeGrassOwned() && GrassWarnedSessionId != WS->GetCurrentSession().SessionId)
            {
                GrassWarnedSessionId = WS->GetCurrentSession().SessionId;
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("SensorController on %s: the world session '%s' owns landscape grass "
                         "(landscape_grass=deterministic), which does NOT cover controller (Group) captures: "
                         "the grass these sensors see is built around the world session's sensors, not "
                         "theirs, and the engine does not update it. For deterministic ground cover here use "
                         "placed instanced foliage or static-mesh actors (RS ADR-0036)."),
                    GetOwner() ? *GetOwner()->GetName() : TEXT("?"), *WS->GetCurrentSession().SessionId);
            }
        }
    }
}

void USensorController::AfterSensorsCapture(const FSensorTimingInfo& Timing)
{
    // Kept, not broadcast here: BroadcastCompletedCapture does that after the driver's capture returned.
    CompletedCaptureTiming = Timing;
}

FString USensorController::GetCaptureDriverLogName() const
{
    return FString::Printf(TEXT("SensorController on %s"), *GetNameSafe(GetOwner()));
}

TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> USensorController::FindNameLedger()
{
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* WorldSubsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    return WorldSubsystem ? WorldSubsystem->GetNameLedgerShared().ToSharedPtr() : nullptr;
}

const TCHAR* USensorController::GetCapturePoint() const
{
    // The component tick captures AFTER the engine advanced world time for the tick. Manual
    // captures only when CaptureNow is called — read live, as the tick reads it. Otherwise the
    // tick group IN FORCE, not the policy: UpdateTickGroup runs only in StartCapturing and
    // TickPolicy is writable, so a policy written mid-session does not move the tick.
    // Tests: RealisticSensors.DrivenBy.CapturePointInConfig, .CapturePointFollowsTickGroupInForce.
    if (TickPolicy == ESensorTickPolicy::Manual)
    {
        return TEXT("on_request");
    }
    return PrimaryComponentTick.TickGroup == TG_PostPhysics ? TEXT("tick_post_physics") : TEXT("tick_pre_physics");
}

// ============================================================================
// Internal - Which Sensors
// ============================================================================

bool USensorController::DrivesSensor(ISensorInterface& Sensor) const
{
    // Group sensors only. A World sensor is the world subsystem's, and one registered here is a
    // member for bookkeeping only: initializing a world-driven sensor (then in the WorldPriority
    // mode, which registered with both owners and has since been deleted, RS ADR-0039) on
    // registration with a capturing controller wrote its files to a default path, even when the
    // world session had just refused it a taken folder.
    // Test: RealisticSensors.Controller.WorldSensorNotInitializedByController.
    return Sensor.GetCommonSettings().ControlMode == ESensorControlMode::Group;
}

// ============================================================================
// Internal - Tick Group
// ============================================================================

void USensorController::UpdateTickGroup()
{
    switch (TickPolicy)
    {
        case ESensorTickPolicy::PostPhysics:
            PrimaryComponentTick.TickGroup = TG_PostPhysics;
            break;
        default:
            PrimaryComponentTick.TickGroup = TG_PrePhysics;
            break;
    }
}
