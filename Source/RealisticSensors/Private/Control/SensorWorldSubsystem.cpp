// USensorWorldSubsystem's core; the rest is in SensorWorldRecording.cpp, SensorWorldTrackedActors.cpp and SensorWorldExportNames.cpp.

#include "Control/SensorWorldSubsystem.h"
#include "Control/PropertyTrackerActor.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/RecycledArrays.h"
#include "Core/RsNameRegistry.h"
#include "Utilities/RsActorNames.h"
#include "Engine/World.h"
#include "Core/LogCategories.h"

// ============================================================================
// Construction
// ============================================================================

USensorWorldSubsystem::USensorWorldSubsystem()
{
}

// ============================================================================
// USubsystem Interface
// ============================================================================

void USensorWorldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);

    UWorld* World = GetWorld();
    if (World)
    {
        TickDelegateHandle = FWorldDelegates::OnWorldTickStart.AddUObject(
            this, &USensorWorldSubsystem::OnWorldTick);

        // Hook actor-spawned for lifecycle dispatch. Spawn dispatch is deferred
        // one tick so the actor's BeginPlay / construction script have time to
        // run (and set tags) before we read its Tags array.
        ActorSpawnedHandle = World->AddOnActorSpawnedHandler(
            FOnActorSpawned::FDelegate::CreateUObject(this, &USensorWorldSubsystem::HandleActorSpawned));

        // Destroyed actors for the ledger of names written (FRsNameLedger::NoteDestroyed).
        ActorDestroyedForNamesHandle = World->AddOnActorDestroyedHandler(
            FOnActorDestroyed::FDelegate::CreateUObject(this, &USensorWorldSubsystem::HandleActorDestroyedForNames));
        // ...and for the lifecycle dispatch, which is armed at the destroy itself (ArmActorDestroyDispatch says why).
        ActorDestroyedForLifecycleHandle = World->AddOnActorDestroyedHandler(
            FOnActorDestroyed::FDelegate::CreateUObject(this, &USensorWorldSubsystem::ArmActorDestroyDispatch));

        // The ledger's new entries feed the live Warnings (HandleNewNameEntry); its report is handed
        // off when the world ends (OnWorldEndPlay / Deinitialize). A world's start is counted for a
        // caller that judges after it is gone.
        // NOTE: only a Game or PIE world is counted and handed off. render_api reads the two counters
        // PROCESS-wide around a render, and more worlds started than ended reads as a render that left
        // a play world up: a GamePreview or GameRPC world (an asset preview, a remote-procedure world)
        // keeps its ledger and its Warnings, and stays out of both counters.
        // Tests: RealisticSensors.Names.Report.WorldsStartedAreCounted, .PreviewWorldsAreNotCounted.
        bCountsForNameReports = World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE;
        if (bCountsForNameReports)
        {
            FRsNameReports::NoteWorldStarted();
        }
        NameLedger->OnNewEntry = [this](const AActor* A, const FRsNameLedgerObject& O, const FRsNameLedgerEntry& E)
        {
            HandleNewNameEntry(A, O, E);
        };
    }

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorWorldSubsystem: Initialized"));
}

void USensorWorldSubsystem::Deinitialize()
{
    if (Driver.IsSessionActive())
    {
        StopRecording();
    }

    if (UWorld* World = GetWorld())
    {
        World->RemoveOnActorSpawnedHandler(ActorSpawnedHandle);
        World->RemoveOnActorDestroyedHandler(ActorDestroyedForNamesHandle);
        World->RemoveOnActorDestroyedHandler(ActorDestroyedForLifecycleHandle);
    }
    // StopRecording above ends it with a session; here also when none ran.
    EndNameIndex();

    FWorldDelegates::OnWorldTickStart.Remove(TickDelegateHandle);

    Driver.ClearSensors();
    WorldSensors.Empty();
    RegisteredPropertyTrackers.Empty();
    TrackedActors.Empty();
    PendingRescanActors.Empty();
    NotHeldSaid.Empty();
    NotHeldSaidUnder.Empty();
    NotHeldNameWarningsLogged = 0;
    SessionLevelMark.Reset();
    UnnamedArrivalsJudged.Empty();
    UnnamedSpawnedSaidAtStart.Empty();
    UnnamedSpawnedWarningsLogged = 0;
    ReservedNameTrackersSaid.Empty();
    // The context values die with the world's subsystem (RS ADR-0047 decision 5): open_map clears them.
    ContextValues.Empty();
    ContextKeyHolders.Empty();
    ContextBadValueSaid.Empty();
    ContextNotWrittenControllerSessions.Empty();
    // The world's labels go with it, unwritten: every sensor's EndPlay has run (the last reader's leave put the
    // originals back), and the meshes are going.
    LabelReaders.Empty();
    MeshLabels.Empty();
    bLabelling = false;

    // Per-world cache: the malformed-RS_Name warn-once set holds FObjectKeys into a
    // world that is going away. Clearing it here is what makes the next PIE run report
    // an authoring error the previous run already reported.
    FSensorExportUtils::ResetMalformedTagWarnings();

    // The recycler's idle arrays (testbed perf 4 step 2): a session's sizes are of no use once its world is gone,
    // and an editor that ran a play session would hold up to MaxIdleBytes of them until it exits. The world's
    // sensors let their frames go at their EndPlay and StopRecording above flushed the export queue; an array given
    // after this (a cancelled frame that finishes computing later), of a size no Take has asked for since, is freed. NOTE: process-wide, so another game world's idle
    // arrays go too (two play worlds at once): that costs it reuse for a frame, never output.
    // Test: RealisticSensors.Core.RecycledArrays.WorldEndEmpties.
    RS::RecycledArrays::EmptyIdle();

    // Last: everything above may still write names (StopRecording's final records). The report is
    // handed off here when OnWorldEndPlay did not run (UWorld::EndPlay returns early for a world that
    // did not fully begin play). The hook goes before the reset: its lambda captures this, and a
    // capture driver may still hold the shared ledger for a moment.
    // Test: RealisticSensors.Names.Report.HandedOffAtDeinitialize.
    HandOffNameReport();
    NameLedger->OnNewEntry = nullptr;
    NameLedger->Reset();

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorWorldSubsystem: Deinitialized"));

    Super::Deinitialize();
}

void USensorWorldSubsystem::OnWorldEndPlay(UWorld& InWorld)
{
    Super::OnWorldEndPlay(InWorld);
    // NOTE: every actor's EndPlay has run (UWorld::EndPlay, World.cpp:6203-6206): controllers stopped
    // their sessions there. The world session stops here, so its last writes are in the report.
    // Test: RealisticSensors.Names.Report.HandedOffAtWorldEnd.
    if (Driver.IsSessionActive())
    {
        StopRecording();
    }
    HandOffNameReport();
}

void USensorWorldSubsystem::HandOffNameReport()
{
    // NOTE: once: a write after OnWorldEndPlay's hand-off (a late final record from Deinitialize's
    // teardown) is in the ledger but not in the report handed off. Not a world the counters count.
    if (bNameReportHandedOff || !bCountsForNameReports)
    {
        return;
    }
    bNameReportHandedOff = true;
    FRsNameReports::NoteWorldEnded(FRsNameReport::Build(*NameLedger, GetWorld(), 0));
}

bool USensorWorldSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
    if (UWorld* World = Cast<UWorld>(Outer))
    {
        return World->IsGameWorld();
    }
    return false;
}

// ============================================================================
// Sensor Registration
// ============================================================================

void USensorWorldSubsystem::RegisterSensor(TScriptInterface<ISensorInterface> Sensor)
{
    if (!Sensor)
    {
        return;
    }

    // The world recorder only: the world's sensor list (WorldSensors) is joined once, by
    // FSensorInterfaceUtils::RegisterSensorWithControllers, before it calls this.
    // The duplicate check, the "left the session, cannot rejoin" rule and joining a running
    // session are the driver's.
    Driver.AddSensor(*this, Sensor);
}

void USensorWorldSubsystem::UnregisterSensor(TScriptInterface<ISensorInterface> Sensor)
{
    if (!Sensor)
    {
        return;
    }

    // The world recorder only, as RegisterSensor: FSensorInterfaceUtils::UnregisterSensorFromControllers
    // leaves the world's sensor list.
    // Leaving a running session closes it for this sensor first (the driver's).
    Driver.RemoveSensor(*this, Sensor);
}

void USensorWorldSubsystem::LeaveSession(const TScriptInterface<ISensorInterface>& Sensor)
{
    Driver.LeaveSession(Sensor);
}

void USensorWorldSubsystem::JoinWorldSensors(TScriptInterface<ISensorInterface> Sensor)
{
    if (!Sensor)
    {
        return;
    }
    const UObject* Obj = Sensor.GetObject();
    if (!WorldSensors.ContainsByPredicate(
            [Obj](const TWeakInterfacePtr<ISensorInterface>& S) { return S.GetObject() == Obj; }))
    {
        WorldSensors.Add(TWeakInterfacePtr<ISensorInterface>(Sensor.GetInterface()));
    }
}

void USensorWorldSubsystem::LeaveWorldSensors(TScriptInterface<ISensorInterface> Sensor)
{
    // Destroyed entries go with it.
    const UObject* Obj = Sensor.GetObject();
    WorldSensors.RemoveAll(
        [Obj](const TWeakInterfacePtr<ISensorInterface>& S) { return !S.IsValid() || S.GetObject() == Obj; });
}

int32 USensorWorldSubsystem::GetWorldSensorCount() const
{
    int32 Count = 0;
    for (const TWeakInterfacePtr<ISensorInterface>& S : WorldSensors)
    {
        Count += S.IsValid() ? 1 : 0;
    }
    return Count;
}

void USensorWorldSubsystem::ForEachWorldSensor(TFunctionRef<void(ISensorInterface&)> Fn, bool bSubsystemPolicyOnly)
{
    WorldSensors.RemoveAll([](const TWeakInterfacePtr<ISensorInterface>& S) { return !S.IsValid(); });

    // A copy: a sensor's handler may spawn or destroy an actor that carries a sensor, which
    // registers / unregisters here mid-dispatch.
    const TArray<TWeakInterfacePtr<ISensorInterface>, TInlineAllocator<16>> Sensors(WorldSensors);
    for (const TWeakInterfacePtr<ISensorInterface>& Weak : Sensors)
    {
        ISensorInterface* Sensor = Weak.Get();
        if (!Sensor) { continue; }
        if (bSubsystemPolicyOnly && Sensor->GetCommonSettings().RescanPolicy != ERescanPolicy::Subsystem) { continue; }
        Fn(*Sensor);
    }
}

// ============================================================================
// Property Tracker Registration
// ============================================================================

void USensorWorldSubsystem::RegisterPropertyTracker(APropertyTrackerActor* Tracker)
{
    if (!Tracker)
    {
        return;
    }

    // Check if already registered
    for (const auto& Existing : RegisteredPropertyTrackers)
    {
        if (Existing.Get() == Tracker)
        {
            return;
        }
    }

    RegisteredPropertyTrackers.Add(Tracker);

    // A tracker that joins a running session: its name is a key of TrackedActors `properties`
    // from the next capture on. The session commits to writing it here: recorded from take-in,
    // like a late tracked actor, and only while that file is exported. Never for a tracker already
    // being destroyed (as RegisterTrackedActor), nor for one under the plugin's own key `rs` (RS
    // ADR-0047 decision 2: refused before its name is recorded).
    if (Driver.IsSessionActive() && bExportActorMetadata && !Tracker->bExcludeFromCapture)
    {
        if (IsValid(Tracker) && !Tracker->IsActorBeingDestroyed() && !RefuseReservedTrackerName(Tracker))
        {
            FRsNameRegistry::NameForWriting(Tracker, FRsNameRegistry::WriteBy(ERsNameWriter::PropertyTracker, Driver, *this));
        }
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: Registered property tracker '%s' (total: %d)"),
        *FRsNameRegistry::NameForLookup(Tracker), RegisteredPropertyTrackers.Num());
}

void USensorWorldSubsystem::UnregisterPropertyTracker(APropertyTrackerActor* Tracker)
{
    if (!Tracker)
    {
        return;
    }

    int32 RemovedCount = RegisteredPropertyTrackers.RemoveAll([Tracker](const TWeakObjectPtr<APropertyTrackerActor>& T) {
        return T.Get() == Tracker;
    });

    if (RemovedCount > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("SensorWorldSubsystem: Unregistered property tracker '%s' (remaining: %d)"),
            *FRsNameRegistry::NameForLookup(Tracker), RegisteredPropertyTrackers.Num());
    }
}

// ============================================================================
// World Tick
// ============================================================================

void USensorWorldSubsystem::OnWorldTick(UWorld* World, ELevelTick TickType, float /*TickDeltaTime: not the cadence, see the NOTE below*/)
{
    if (World != GetWorld())
    {
        return;
    }

    // Drain deferred-one-tick rescan dispatch first, before per-frame capture
    // logic. This runs regardless of recording state — late-spawn dispatch
    // should fire even when a session is not actively recording (sensors that
    // attach later still benefit from up-to-date world state).
    // The actors spawned during a world session before this tick, taken BEFORE the rescans below:
    // one those rescans spawn is judged next tick, like every spawn. Its own rescan comes before
    // the next capture: this tick's, when this tick captures (FSensorCaptureDriver::Capture
    // dispatches what is pending again), else the next tick start.
    const TArray<TWeakObjectPtr<AActor>> NameArrivals = MoveTemp(PendingNameArrivals);
    PendingNameArrivals.Reset();

    DispatchPendingRescans();

    // ...judged now that their tags are read and the rescans above have taken in what the session
    // holds: against the held names (JudgeNotHeldArrival). One the session came to hold was
    // judged as a holder already.
    for (const TWeakObjectPtr<AActor>& Arrival : NameArrivals)
    {
        JudgeNotHeldArrival(Arrival.Get(), /*bRenamed*/ false);
    }

    // The driver's tick, at tick START (RS ADR-0039 decision 4): the metadata flush — every tick,
    // recording or not, after the rescans above and whatever the previous tick destroyed — then,
    // while a session runs, the cadence, its skip lines and the capture.
    // NOTE: the cadence is given WORLD time, not this delegate's tick delta. A capture here is immediate and renders the
    // world as the PREVIOUS tick left it, stamped World->GetTimeSeconds(), so the time that capture shows advanced by
    // exactly the world-time difference between consecutive tick starts. That difference already includes pause (0),
    // time dilation and whatever drives the world clock: Tempo sets it in AWorldSettings::FixupDeltaSeconds, which runs
    // AFTER this delegate (LevelTick.cpp, UE 5.8.0 source: broadcast ~1522, dilation/Fixup ~1596, TimeSeconds ~1610), so
    // this tick's own DeltaTime cannot say whether the world will advance.
    // The decision itself — never one instant twice (with what was measured when the tick delta drove it),
    // one step carried, extra steps skipped and counted, the paused-world bank — is
    // FSensorCaptureCadence::Tick, shared with USensorController (RS ADR-0039 decision 2); its tests are named there.
    // Manual captures only when `capture` asks (CaptureManual). A tick capture is synchronous only on request
    // (bSynchronousCapture): Manual, which always is, never captures from here.
    // A capture is under way for the whole of the Tick (bCaptureInProgress), as for PerformGlobalCapture: a
    // `capture` asked for from inside it (a sensor's or a sink's callback) is refused.
    const ESensorCadenceMode Mode =
        RecordingMode == ERSRecordingMode::Manual     ? ESensorCadenceMode::Manual :
        RecordingMode == ERSRecordingMode::EveryFrame ? ESensorCadenceMode::EveryInstant :
                                                        ESensorCadenceMode::FixedStep;
    TGuardValue<bool> CaptureInProgress(bCaptureInProgress, true);
    Driver.Tick(*this, World->GetTimeSeconds(), Mode, SessionFixedTimestep, bSynchronousCapture);
}

// ============================================================================
// Lifecycle / Rescan Dispatch
// ============================================================================

void USensorWorldSubsystem::HandleActorSpawned(AActor* Actor)
{
    if (!Actor) { return; }

    // Defer one tick: actor's BeginPlay / construction script may set tags
    // after this delegate fires. Reading Tags here would miss them.
    PendingRescanActors.Add(TWeakObjectPtr<AActor>(Actor));
}

void USensorWorldSubsystem::ArmActorDestroyDispatch(AActor* Actor)
{
    // The world's broadcast that an actor is being destroyed: it binds the lifecycle dispatch (HandleActorDestroyed) to
    // the actor's OWN OnDestroyed, which the same DestroyActor call broadcasts a few lines later, after the actor's
    // EndPlay. AddUnique is a guard only: the engine broadcasts once per destroyed actor (a deferred or a recursive
    // destroy returns before the broadcast), so the binding is never there already unless other code made it.
    // NOTE: armed here, at the destroy, because nothing earlier reaches every actor. An actor PLACED in a level is
    // loaded, not spawned, so no spawn is broadcast for it; and for a map that is loaded, the world subsystems
    // initialize before the persistent level is added to the world, so a walk of the world's actors in Initialize finds
    // none of its actors (read in UWorld::InitWorld; not checked for a play-in-editor world). Bound earlier (at a spawn,
    // or by that walk), a placed actor's destroy reached no sensor and its map period ended "unresolved".
    // Ref: UWorld::InitWorld, Engine/Source/Runtime/Engine/Private/World.cpp:2447 (InitializeSubsystems) against :2513
    //      (the persistent level added to Levels) (UE 5.8).
    // NOTE: bound at the destroy, the dispatch is the LAST binding on the actor's OnDestroyed (bound at the spawn, it
    // used to run among the first): a handler of the host's own bound on that actor runs before the sensors are told,
    // and one that stopped the recording there would close the map without this destroy. None in the plugins does.
    // Tests: RealisticSensors.Lifecycle.Destroy.PlacedActorReachesSensorsAndReaders, .PlacedActorClosesTheMapAtItsFrame.
    if (!Actor)
    {
        return;
    }
    Actor->OnDestroyed.AddUniqueDynamic(this, &USensorWorldSubsystem::HandleActorDestroyed);
}

void USensorWorldSubsystem::HandleActorDestroyed(AActor* DestroyedActor)
{
    if (!DestroyedActor) { return; }

    // NOTE: on the actor's own OnDestroyed, not on the world's broadcast that armed it: by now the actor's EndPlay has
    // run, so its own sensors have left the world's list and their sessions (they are not told of their own host), and a
    // controller on it has ended its session (its Group sensors' records closed without this destroy). Dispatched from
    // the world's broadcast, both would record the destroy, and a spawned host's output would change.
    // Ref: UWorld::DestroyActor, Engine/Source/Runtime/Engine/Private/LevelActor.cpp:923 (OnActorDestroyed.Broadcast)
    //      then :926 (ThisActor->Destroyed()); AActor::Destroyed, Actor.cpp:3313 (RouteEndPlay) then :3316
    //      (OnDestroyed.Broadcast) (UE 5.8). The components are still registered at both moments (unregistered at
    //      LevelActor.cpp:1052).
    // Test: RealisticSensors.Lifecycle.Destroy.HostsOwnSensorsAreNotTold.
    // Dispatch OnActorRemoved synchronously to all Subsystem-policy sensors.
    // The actor pointer is still valid here (delegate fires before destruction
    // completes), but the actor will be gone next frame.
    ForEachWorldSensor([DestroyedActor](ISensorInterface& Sensor) { Sensor.OnActorRemoved(DestroyedActor); });
    // ...and every started label reader the dispatch did not reach (RescanPolicy Manual, or not in the world's list):
    // its records of the actor close now, as a label change reaches it (RS ADR-0051, decision 5).
    // Test: RealisticSensors.Labels.Readers.ManualPolicySensorIsToldOfADestroyedActor.
    TellLabelReaders(DestroyedActor, /*Except*/ nullptr, /*bSkipDispatched*/ true, /*bDestroyed*/ true);
    // ...then the world drops the actor's label records (RS ADR-0051), writing nothing: the actor is going.
    ForgetActorLabels(DestroyedActor);

    // ...and the world session's index of names lets it go (nothing while no session runs). The index's own
    // subscription on the same actor steps aside for this one (HandleNameIndexActorDestroyed).
    ForgetIndexedActor(DestroyedActor, /*bDestroyed*/ true);
}

void USensorWorldSubsystem::DispatchPendingRescans()
{
    // Called before every capture of every owner, and at every world tick start: nothing to do is
    // the common case.
    // The thermal tags first, as in NotifyActorMutated: a sensor's rescan reads the components they make. Of actors that
    // came with a streamed level too, which no spawn announces.
    // Test: RealisticSensors.Thermal.Use.LateActors.
    if (const UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* Thermal = World->GetSubsystem<UThermalWorldSubsystem>()) { Thermal->ReadLateActorTags(); }
    }
    if (PendingRescanActors.Num() == 0)
    {
        return;
    }

    // Drain the queue once per call. New entries added during dispatch (e.g.
    // a sensor's RescanActor spawning more actors) are picked up by the next call,
    // not this one — avoids unbounded recursion.
    TArray<TWeakObjectPtr<AActor>> ToProcess = MoveTemp(PendingRescanActors);
    PendingRescanActors.Reset();

    for (const TWeakObjectPtr<AActor>& Weak : ToProcess)
    {
        AActor* Actor = Weak.Get();
        if (!Actor) { continue; }   // Destroyed between spawn and tick

        DispatchActorRescan(Actor);
    }
}

void USensorWorldSubsystem::DispatchActorRescan(AActor* Actor)
{
    if (!Actor) { return; }

    // Late spawns join actor TRACKING, not just sensor rescans. Sequencer
    // spawnables born mid-recording (series mode: one vehicle per run segment)
    // rendered and moved but exported NO TrackedActors data — found 2026-07-11
    // by the two-segment lifetime probe: RegisterTrackedActor existed for
    // exactly this ("mid-recording") but nothing on the spawn path called it.
    // It dedups, requires the RS_Track tag, and no-ops outside a session.
    RegisterTrackedActor(Actor);

    // The world labels the actor from its tags first (RS ADR-0051: the one writer), so every sensor below reads its new
    // labels; a sensor's own request for it is then spent (DispatchingActor). Nothing while no label reader lives.
    TGuardValue<AActor*> Dispatching(DispatchingActor, Actor);
    RelabelActor(Actor);

    // Every sensor in the world, whichever mode drives its captures: a Group-mode sensor (a
    // USensorController's) and a Manual one read a late spawn's RS_* tags here too.
    ForEachWorldSensor([Actor](ISensorInterface& Sensor) { Sensor.RescanActor(Actor); });

    // ...and every started label reader the dispatch did not reach (RescanPolicy Manual, or not in the world's list):
    // labels are the world's, so a reader follows a label change whatever its policy, or its records would not match
    // what the meshes show (RS ADR-0051, decision 5). Its policy keeps its meaning for its own state.
    // Tests: RealisticSensors.Labels.Readers.ManualPolicySensorFollowsALateSpawn, .ManualPolicySensorFollowsARetag.
    TellLabelReaders(Actor, /*Except*/ nullptr, /*bSkipDispatched*/ true);
}

void USensorWorldSubsystem::NotifyActorMutated(AActor* Actor)
{
    // Synchronous dispatch — caller (set_actor_tags / rescan_actor handler)
    // has just mutated Actor->Tags and the new state is live. No deferral
    // needed.
    //
    // ORDER MATTERS: thermal subsystem first, then sensors. ThermalSensor's
    // RescanActor (Material mode) reads UThermalObjectComponent state to
    // build per-actor MIDs from RS_ThermalSource= / RS_ThermalDynamic=
    // tags. Synthesizing the component must happen first so the sensor
    // sees it. Internal callers that already own the registry update (e.g.,
    // UThermalWorldSubsystem::RegisterThermalObject) use DispatchActorRescan
    // directly to skip this synthesis phase — see ADR-0005.
    if (UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            ThermalSubsys->RescanActorForThermalTags(Actor);
        }
    }

    DispatchActorRescan(Actor);

    // The tags of an actor the running session ALREADY writes were changed. The rescan above takes
    // in an actor that is new to the session and returns at once for one it tracks already — so a
    // tracked actor created at runtime that was named by one usable RS_Name tag when the session
    // took it in, and no longer is, would be written under another name from the next capture on
    // with nothing said. Judged again here, AT ONCE, under the same once-per-actor set and Warning
    // cap as an arrival (NoteUnnamedArrival; choice 9 of the name registry: today's timing).
    // HOW an actor stops being named by ONE usable tag mid-session: a tag edit that adds a second
    // one (`multi`: the first decides), or code that edits AActor::Tags itself and then calls this
    // — removing its RS_Name tag, so that it is written under its internal name. NOT set_actor_tags
    // or Set RS Name for a removal: both refuse a change of the name a running session holds (S9 of
    // the name registry, FRsActorNames::DescribeHeldRename), and Set RS Name cannot take a name away.
    // WHICH outputs switch name mid-session, and so who is judged again:
    //  - TrackedActors reads the name LIVE, every capture: a tracked actor's `name` and a
    //    property tracker's key of `properties` change with the tag. Those two are judged again —
    //    the ledger holds a TrackedActor or PropertyTracker entry of the running world session for
    //    the actor — whatever its tags say now (an edit that takes off RS_Track with the RS_Name
    //    leaves an actor TrackedActors still writes).
    //  - A segmentation instance map's `actor_name` is read when the sensor REGISTERS the actor,
    //    and a sensor's host FOLDER when the session gives the sensor its path: both keep the old
    //    name for the rest of this session. An actor the session writes only that way is NOT
    //    judged again; the next session writes it under the name it has then.
    //  - A sensor's records carry the host name its session admitted it under, for the whole
    //    session (FSensorCaptureDriver::FindHostName), whatever sink reads them.
    // NOTE: a change that does not come through here — code that edits AActor::Tags and tells
    // nobody — is not seen, here or anywhere in the plugin.
    // The common case first and cheaply: an actor one usable tag names (most set_actor_tags calls)
    // costs a read of its tags and two flags here. Only an unnamed one is looked up in the ledger.
    // Tests: RealisticSensors.ActorNames.LateArrival.*.
    if (Driver.IsSessionActive())
    {
        const FRsActorNameStanding Standing = FRsActorNames::JudgeActor(Actor);
        const ERsNameWriter LiveWriters[] = { ERsNameWriter::TrackedActor, ERsNameWriter::PropertyTracker };
        if (Standing.IsUnnamed() && NameLedger->HoldsInSession(Actor, Driver.GetSessionKey(), LiveWriters))
        {
            NoteUnnamedArrival(Actor, /*bUnnamed*/ true, Standing.bSpawned, Standing.ExportName, Standing.ProblemsText());
            // ...and the report says it too. An edit that leaves the written name as it was (a second
            // RS_Name: the first still decides) makes no new entry — the next capture is a repeat
            // write — so the entries under that name are marked here, as of now. (An edit that
            // changes the written name makes a new entry at the next capture, judged then.)
            // Test: RealisticSensors.Names.Report.NameRemovedMidSessionIsUnnamed (the multi-tagged Gate).
            NameLedger->MarkUnnamedInSession(Actor, Driver.GetSessionKey(), LiveWriters, Standing.ExportName, Standing.ProblemsText());
        }
    }

    // ...and the world session's index of names follows the edit: an actor renamed INTO a name a
    // running session holds, and not holding it, is said as a not-held sharer — through set_actor_tags;
    // Set RS Name comes here too, but it refuses a name another live actor is exported under, so
    // it never renames into a held one (FRsActorNames::SetRsName, step 2).
    // A tag edit that tells nobody is not seen (the NOTE above). No session: nothing.
    // Test: RealisticSensors.ActorNames.SharedNotHeld.RenamedIntoAHeldName.
    JudgeNotHeldArrival(Actor, /*bRenamed*/ true);
}

int32 USensorWorldSubsystem::RescanAllSensors()
{
    // Whole-world rescan. Thermal subsystem first (synthesizes / updates
    // UThermalObjectComponents for newly-tagged actors), then sensors
    // (which read the components when building per-actor MIDs).
    if (UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* ThermalSubsys = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            ThermalSubsys->RescanWorldForThermalTags();
        }
    }

    // Every sensor that has begun play, once each, whichever mode drives its captures: the tag
    // pass above changed the registry for the whole world, so a Group or Manual sensor left out
    // here keeps bindings the registry no longer matches. (The world-driven sensors are in the
    // world's sensor list too: RegisterSensorWithControllers enters every mode.) An explicit request, so RescanPolicy —
    // the opt-out of the automatic dispatch — is not consulted, as it never was here.
    // Test: RealisticSensors.Lifecycle.Rescan.WorldReachesEverySensor.
    // The world labels every mesh from its tags first (RS ADR-0051), once: a sensor's own request is then spent. While it
    // numbers instances it numbers them again from 1, once for every sensor that reads them (each sensor's own rescan
    // restarted its numbering before the world numbered), and each sensor's Rescan then reads the new numbers.
    RelabelWorld();
    if (bNumbering)
    {
        RenumberInstances();
    }
    TGuardValue<bool> Rescanning(bRescanningAllSensors, true);
    int32 Count = 0;
    ForEachWorldSensor([&Count](ISensorInterface& Sensor)
    {
        Sensor.Rescan();
        Count++;
    }, /*bSubsystemPolicyOnly*/ false);
    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: Rescanned %d sensors (rescan_world)"), Count);
    return Count;
}
