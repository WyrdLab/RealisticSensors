// USensorWorldSubsystem's shared export names: FActorExportNameIndex, the session's name index, the
// not-held judgement, AuditMarkedLevelActorNames and NoteUnnamedArrival.

#include "Control/SensorWorldSubsystem.h"
#include "Control/SensorController.h"
#include "Control/PropertyTrackerActor.h"
#include "Core/RsNameRegistry.h"
#include "Utilities/RsActorNames.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "EngineUtils.h"
#include "Core/LogCategories.h"

// ============================================================================
// Shared export names
// ============================================================================

namespace
{
    /** An actor's export name read SILENTLY (FRsActorNames::GetRsName: exactly the export rule):
     *  the index reads every actor of the world, and must not spend the resolver's once-per-actor
     *  Error on a refused tag of an actor nothing exports. */
    FString IndexedNameOf(const AActor* Actor)
    {
        bool bHasRsName = false;
        return FRsActorNames::GetRsName(Actor, bHasRsName);
    }
}

void FActorExportNameIndex::Build(const UWorld* World)
{
    // ONE walk. NOTE: the cost, once per world session start, on any level: per actor of the world
    // a read of its tags (its export name, a string) and two inserts (its bucket, and the map back
    // from it to the name). Measured on 10,000 plain actors: RSPerf.ActorNames.SharedNotHeld.
    // IndexBuildCost logs it.
    Reset();
    if (!World)
    {
        return;
    }
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (IsValid(Actor))
        {
            const FString Name = IndexedNameOf(Actor);
            (Actor->IsA<APropertyTrackerActor>() ? Trackers : Actors).FindOrAdd(Name).Add(Actor);
            IndexedAs.Add(Actor, Name);
        }
    }
}

FString FActorExportNameIndex::Add(AActor* Actor)
{
    if (!IsValid(Actor))
    {
        return FString();
    }
    // Under the name it has NOW, once: an actor indexed under another name before (a tag edit, a
    // spawn whose tags were set after Spawn Actor returned) leaves that bucket.
    const FString Name = IndexedNameOf(Actor);
    const FString* Before = IndexedAs.Find(Actor);
    if (Before && Before->Equals(Name, ESearchCase::CaseSensitive))
    {
        return Name;
    }
    if (Before)
    {
        Remove(Actor);
    }
    (Actor->IsA<APropertyTrackerActor>() ? Trackers : Actors).FindOrAdd(Name).Add(Actor);
    IndexedAs.Add(Actor, Name);
    return Name;
}

FString FActorExportNameIndex::Remove(const AActor* Actor)
{
    FString Name;
    const TWeakObjectPtr<AActor> Key(const_cast<AActor*>(Actor));
    if (!IndexedAs.RemoveAndCopyValue(Key, Name))
    {
        return FString();
    }
    for (TMap<FString, TArray<TWeakObjectPtr<AActor>>>* Map : { &Actors, &Trackers })
    {
        if (TArray<TWeakObjectPtr<AActor>>* Bucket = Map->Find(Name))
        {
            Bucket->RemoveSingleSwap(Key);
            if (Bucket->IsEmpty())
            {
                Map->Remove(Name);
            }
        }
    }
    return Name;
}

void FActorExportNameIndex::FindOthers(const FString& Name, bool bTrackers, const TSet<TWeakObjectPtr<AActor>>& Holders,
    const AActor* Except, TArray<AActor*>& Out)
{
    TArray<TWeakObjectPtr<AActor>>* Bucket = (bTrackers ? Trackers : Actors).Find(Name);
    if (!Bucket)
    {
        return;
    }
    // Checked here too: an actor destroyed without the subsystem being told (another world's
    // DestroyActor took one the index does not watch, a spawn of this session) and an
    // actor that no longer carries the name (a tag edit nobody was told of) leave the bucket as it
    // is looked up. A pointer test and, for a live one, a read of its tags; a bucket is the few
    // actors of one name.
    // Test: RealisticSensors.ActorNames.SharedNotHeld.DestroyedOtherIsNotReported.
    for (int32 i = Bucket->Num() - 1; i >= 0; --i)
    {
        AActor* Actor = (*Bucket)[i].Get();
        if (!IsValid(Actor) || !IndexedNameOf(Actor).Equals(Name, ESearchCase::IgnoreCase))
        {
            // Its map entry only if it still says this bucket (an Add since moved it elsewhere).
            const FString* As = IndexedAs.Find((*Bucket)[i]);
            if (As && As->Equals(Name, ESearchCase::IgnoreCase))
            {
                IndexedAs.Remove((*Bucket)[i]);
            }
            Bucket->RemoveAtSwap(i);
            continue;
        }
        if (Actor != Except && !Holders.Contains(Actor))
        {
            Out.Add(Actor);
        }
    }
}

void FActorExportNameIndex::ForEachIndexed(TFunctionRef<void(AActor*)> Fn) const
{
    for (const TPair<TWeakObjectPtr<AActor>, FString>& Pair : IndexedAs)
    {
        if (AActor* Actor = Pair.Key.Get())
        {
            Fn(Actor);
        }
    }
}

void FActorExportNameIndex::Reset()
{
    Actors.Reset();
    Trackers.Reset();
    IndexedAs.Reset();
}

int32 FActorExportNameIndex::Num() const
{
    int32 Count = 0;
    for (const TMap<FString, TArray<TWeakObjectPtr<AActor>>>* Map : { &Actors, &Trackers })
    {
        for (const TPair<FString, TArray<TWeakObjectPtr<AActor>>>& Pair : *Map)
        {
            Count += Pair.Value.Num();
        }
    }
    return Count;
}

void USensorWorldSubsystem::BeginNameIndex()
{
    // Owner's decision 2026-10-14: a world recording says every export name an actor it holds
    // shares with ANOTHER live actor of the world, held or not — a not-held one writes nothing of
    // this session's under the name, so the data is correct, but every by-name lookup cannot tell
    // the two apart. Before, only the session-start Warning of a MARKED level said it, for a placed
    // actor, at the start only. One walk here; afterwards one lookup per arrival.
    // Tests: RealisticSensors.ActorNames.SharedNotHeld.*.
    EndNameIndex();
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }
    NameIndex.Build(World);
    // Every indexed actor is watched for destruction by the index's own subscription, so a destroyed
    // one leaves the index whatever brought it into the world and whichever world destroyed it. This
    // world's destroys reach HandleActorDestroyed too (bound at the destroy, ArmActorDestroyDispatch),
    // and the index's handler then steps aside for it (HandleNameIndexActorDestroyed); another world's
    // DestroyActor reaches only the actor's own OnDestroyed, so only this subscription sees that one. A
    // set lookup and a bind per indexed actor.
    // Test: RealisticSensors.ActorNames.SharedNotHeld.LevelLoadedBeforeTheSessionLeavesTheIndex.
    NameIndex.ForEachIndexed([this](AActor* Actor)
    {
        const TWeakObjectPtr<AActor> Key(Actor);
        if (!NameIndexDestroySubscribed.Contains(Key))
        {
            Actor->OnDestroyed.AddDynamic(this, &USensorWorldSubsystem::HandleNameIndexActorDestroyed);
            NameIndexDestroySubscribed.Add(Key);
        }
    });
    // Kept true without another walk:
    //  - a spawn: the engine broadcasts it once the actor has finished spawning — its construction
    //    script and, in a world that plays, its BeginPlay have run (World.cpp
    //    UWorld::OnActorFinishedSpawning, Actor.cpp FinishSpawning, UE 5.8 source);
    //  - a level added to the world — a streaming sublevel, a World Partition cell: its actors are
    //    LOADED, not spawned, so no spawn is broadcast for them. FWorldDelegates::LevelAddedToWorld
    //    is broadcast at the end of UWorld::AddToWorld (World.cpp:4039), LevelRemovedFromWorld when
    //    UWorld::RemoveFromWorld has taken the level out (World.cpp:4321), for every world: filtered
    //    to this one in the handlers;
    //  - a tag edit the plugin is told of: NotifyActorMutated;
    //  - a destroyed actor: HandleActorDestroyed (this world's destroy) or HandleNameIndexActorDestroyed
    //    (the index's own subscription, for another world's destroy), and the lookup's own check.
    // Removed together in EndNameIndex.
    SessionActorSpawnedHandle = World->AddOnActorSpawnedHandler(
        FOnActorSpawned::FDelegate::CreateUObject(this, &USensorWorldSubsystem::HandleSessionActorSpawned));
    LevelAddedForNamesHandle = FWorldDelegates::LevelAddedToWorld.AddUObject(this, &USensorWorldSubsystem::HandleLevelAddedForNames);
    LevelRemovedForNamesHandle = FWorldDelegates::LevelRemovedFromWorld.AddUObject(this, &USensorWorldSubsystem::HandleLevelRemovedForNames);
    bNameIndexLive = true;
}

void USensorWorldSubsystem::EndNameIndex()
{
    if (SessionActorSpawnedHandle.IsValid())
    {
        if (UWorld* World = GetWorld())
        {
            World->RemoveOnActorSpawnedHandler(SessionActorSpawnedHandle);
        }
        SessionActorSpawnedHandle.Reset();
    }
    if (LevelAddedForNamesHandle.IsValid())
    {
        FWorldDelegates::LevelAddedToWorld.Remove(LevelAddedForNamesHandle);
        LevelAddedForNamesHandle.Reset();
    }
    if (LevelRemovedForNamesHandle.IsValid())
    {
        FWorldDelegates::LevelRemovedFromWorld.Remove(LevelRemovedForNamesHandle);
        LevelRemovedForNamesHandle.Reset();
    }
    for (const TWeakObjectPtr<AActor>& Watched : NameIndexDestroySubscribed)
    {
        if (AActor* Actor = Watched.Get())
        {
            Actor->OnDestroyed.RemoveDynamic(this, &USensorWorldSubsystem::HandleNameIndexActorDestroyed);
        }
    }
    NameIndexDestroySubscribed.Reset();
    NameIndex.Reset();
    PendingNameArrivals.Reset();
    bNameIndexLive = false;
}

void USensorWorldSubsystem::HandleSessionActorSpawned(AActor* Actor)
{
    // NOTE: the cost per spawn while a world session runs: one Add (a read of its tags, two
    // inserts) and a weak pointer queued here; one tick later (JudgeNotHeldArrival) one more Add
    // (a read of its tags; inserts only if its name changed) and one lookup among the HELD names.
    // Its tags can still change before the next tick (a caller that tags it after Spawn Actor
    // returns), so it is judged then, after the tick's rescans have taken in what the session
    // tracks (OnWorldTick): one that the session comes to hold is judged as a holder
    // (HandleNewNameEntry), not as a not-held actor and then again.
    if (!bNameIndexLive || !IsValid(Actor))
    {
        return;
    }
    NameIndex.Add(Actor);
    PendingNameArrivals.Add(Actor);
}

void USensorWorldSubsystem::HandleLevelAddedForNames(ULevel* Level, UWorld* World)
{
    // A level's actors arriving with it (BeginNameIndex): indexed, judged now — they are loaded
    // with their tags — and subscribed for their destruction by the name index's OWN subscription
    // (HandleNameIndexActorDestroyed: another world's DestroyActor reaches only that one; BeginNameIndex
    // says why). NOTE: the cost, on the game thread, in the frame the level is added: per actor a
    // set lookup, a delegate bind and the judgement of an arrival (an Add, one lookup among the held
    // names). Measured: RSPerf.ActorNames.SharedNotHeld.IndexBuildCost logs it.
    // Tests: RealisticSensors.ActorNames.SharedNotHeld.StreamedLevel, .StreamedLevelSubscriptions.
    // DEBT: the test broadcasts the engine's delegate with a level of a second test world
    // (RealisticSensors.ActorNames.SharedNotHeld.StreamedLevel): no automation fixture here
    // streams a level into a game world through UWorld::AddToWorld. The proper version is a test
    // over a saved map with a streaming sublevel, loaded in a game world.
    if (!bNameIndexLive || !Level || World != GetWorld())
    {
        return;
    }
    for (AActor* Actor : Level->Actors)
    {
        if (!IsValid(Actor))
        {
            continue;
        }
        const TWeakObjectPtr<AActor> Key(Actor);
        if (!NameIndexDestroySubscribed.Contains(Key))
        {
            Actor->OnDestroyed.AddDynamic(this, &USensorWorldSubsystem::HandleNameIndexActorDestroyed);
            NameIndexDestroySubscribed.Add(Key);
        }
        JudgeNotHeldArrival(Actor, /*bRenamed*/ false);
    }
}

void USensorWorldSubsystem::HandleLevelRemovedForNames(ULevel* Level, UWorld* World)
{
    if (!bNameIndexLive || !Level || World != GetWorld())
    {
        return;
    }
    for (AActor* Actor : Level->Actors)
    {
        if (!Actor)
        {
            continue;
        }
        if (NameIndexDestroySubscribed.Remove(TWeakObjectPtr<AActor>(Actor)) > 0)
        {
            Actor->OnDestroyed.RemoveDynamic(this, &USensorWorldSubsystem::HandleNameIndexActorDestroyed);
        }
        // Out of the index; still said, if it was: once per session (S3 below).
        ForgetIndexedActor(Actor, /*bDestroyed*/ false);
    }
}

void USensorWorldSubsystem::HandleNameIndexActorDestroyed(AActor* DestroyedActor)
{
    NameIndexDestroySubscribed.Remove(TWeakObjectPtr<AActor>(DestroyedActor));
    // Steps aside for the lifecycle dispatch. When THIS world destroys the actor, its broadcast bound the lifecycle
    // dispatch to the same OnDestroyed before this broadcast began (ArmActorDestroyDispatch; the bindings stay for the
    // whole broadcast), and HandleActorDestroyed forgets it AFTER the sensors are told, as it always did. This handler
    // is usually bound first (at the session's start) and so runs first: forgetting here would take the actor out of the
    // index while the sensors are still being told of it. Only another world's DestroyActor leaves that binding off:
    // then this subscription is the one that forgets. (A second forget would do nothing: the order is what this keeps.)
    // Test: RealisticSensors.Lifecycle.Destroy.IndexedActorIsForgottenOnce (the index still holds the actor while a
    // sensor is told).
    if (DestroyedActor && DestroyedActor->OnDestroyed.IsAlreadyBound(this, &USensorWorldSubsystem::HandleActorDestroyed))
    {
        return;
    }
    ForgetIndexedActor(DestroyedActor, /*bDestroyed*/ true);
}

void USensorWorldSubsystem::MarkSaidAsNotHeld(const FString& Name, bool bTrackers, const FString& Path)
{
    NotHeldSaid.FindOrAdd(NotHeldSaidKey(Name, bTrackers)).Add(Path);
    NotHeldSaidUnder.FindOrAdd(Path).AddUnique(TPair<bool, FString>(bTrackers, Name.ToLower()));
}

void USensorWorldSubsystem::UnmarkSaidAsNotHeld(const FString& Name, bool bTrackers, const FString& Path)
{
    const FString Key = NotHeldSaidKey(Name, bTrackers);
    TSet<FString>* Said = NotHeldSaid.Find(Key);
    if (!Said || Said->Remove(Path) == 0)
    {
        return;
    }
    if (Said->IsEmpty())
    {
        NotHeldSaid.Remove(Key);
    }
    if (TArray<TPair<bool, FString>>* Under = NotHeldSaidUnder.Find(Path))
    {
        Under->RemoveAll([&](const TPair<bool, FString>& P) { return P.Key == bTrackers && P.Value.Equals(Name, ESearchCase::IgnoreCase); });
        if (Under->IsEmpty())
        {
            NotHeldSaidUnder.Remove(Path);
        }
    }
}

void USensorWorldSubsystem::ForgetSaidAsNotHeld(const FString& Path)
{
    // Every name it was said under — also an OLD name a rename moved it away from — so nothing
    // stale is kept for a destroyed actor.
    // Test: RealisticSensors.ActorNames.SharedNotHeld.RenamedThenDestroyedLeavesNoMark.
    TArray<TPair<bool, FString>> Under;
    if (!NotHeldSaidUnder.RemoveAndCopyValue(Path, Under))
    {
        return;
    }
    for (const TPair<bool, FString>& Where : Under)
    {
        const FString Key = NotHeldSaidKey(Where.Value, Where.Key);
        if (TSet<FString>* Said = NotHeldSaid.Find(Key))
        {
            Said->Remove(Path);
            if (Said->IsEmpty())
            {
                NotHeldSaid.Remove(Key);
            }
        }
    }
}

void USensorWorldSubsystem::ForgetIndexedActor(const AActor* Actor, bool bDestroyed)
{
    // The index entry goes with the actor, and — destroyed — its said-as-not-held marks under every
    // name: neither grows with what spawns and is destroyed during a session. A level that only
    // LEAVES the world keeps its actors said: within one session an actor is said once, also when
    // its level is hidden and shown again or reloaded (the marks are paths).
    // Tests: RealisticSensors.ActorNames.SharedNotHeld.DestroyedActorsLeaveTheIndex, .LevelBackIsNotSaidAgain.
    if (!bNameIndexLive || !Actor)
    {
        return;
    }
    NameIndex.Remove(Actor);
    if (bDestroyed)
    {
        ForgetSaidAsNotHeld(Actor->GetPathName());
    }
}

bool USensorWorldSubsystem::IsHostOfARefusedSensor(const AActor* Actor) const
{
    // A sensor of it that a running session REFUSED for a folder or sink-address collision: that
    // refusal's Error already says that two actors resolve to one export name.
    // Test: RealisticSensors.Export.FolderCollisionRefused (no not-held Warning beside the refusal).
    // NOTE: only a session that RUNS now: a stopped controller keeps its refusals until its next
    // BeginSession, and they say nothing of this collision. NOTE: only a refusal made BEFORE the
    // judgement: when the world session starts first, the host is said (the not-held Warning) and
    // refused afterwards, as the controller starts. NOTE: the controller ON THE HOST ITSELF; a Group
    // sensor's TargetController on another actor is not asked.
    // Test: RealisticSensors.Controller.ExportName.StoppedControllerRefusalIsNotTrusted.
    const USensorController* Controller = Actor->FindComponentByClass<USensorController>();
    const bool bControllerRuns = Controller && Controller->GetCaptureState() != ESensorCaptureState::Stopped;
    for (const UActorComponent* Component : Actor->GetComponents())
    {
        if (Component && Component->GetClass()->ImplementsInterface(USensorInterface::StaticClass())
            && ((Driver.IsSessionActive() && Driver.FindFolderRefusal(Component))
                || (bControllerRuns && Controller->FindFolderRefusal(Component))))
        {
            return true;
        }
    }
    return false;
}

void USensorWorldSubsystem::FindNotHeldSharers(const FString& Name, bool bTrackers, const AActor* Except, TArray<AActor*>& Out,
    const TArray<AActor*>* KnownHolders)
{
    if (!bNameIndexLive || Name.IsEmpty())
    {
        return;
    }
    // "Held": written under the name by a RUNNING session of any owner — the ledger's one rule (S9 of
    // the name registry), so a name a controller session holds counts as held here too. A caller that
    // found the holders already passes them: one walk of the ledger, not two.
    TArray<AActor*> Found;
    if (!KnownHolders)
    {
        NameLedger->FindHeldActors(Name, bTrackers, Found);
    }
    const TArray<AActor*>& Held = KnownHolders ? *KnownHolders : Found;
    TSet<TWeakObjectPtr<AActor>> Holders;
    for (AActor* Holder : Held) { Holders.Add(Holder); }
    TArray<AActor*> Others;
    NameIndex.FindOthers(Name, bTrackers, Holders, Except, Others);
    const TSet<FString>* Said = NotHeldSaid.Find(NotHeldSaidKey(Name, bTrackers));
    for (AActor* Other : Others)
    {
        // Not one said already; not one a running session holds under ANOTHER name (a tag edit
        // renamed it into this one: its records keep the name the session holds, S9); not the host
        // of a sensor refused for this collision (its refusal says it).
        const FRsNameLedgerEntry* HeldAs = NameLedger->FindHeldEntry(Other);
        if ((!Said || !Said->Contains(Other->GetPathName()))
            && !(HeldAs && !HeldAs->Name.Equals(Name, ESearchCase::IgnoreCase))
            && !IsHostOfARefusedSensor(Other))
        {
            Out.Add(Other);
        }
    }
}

void USensorWorldSubsystem::JudgeNotHeldArrival(AActor* Actor, bool bRenamed)
{
    if (!bNameIndexLive || !IsValid(Actor))
    {
        return;
    }
    // Under the name it has NOW: a spawn's tags are read one tick after it, a renamed actor's
    // after the edit, a streamed level's actor as it arrives.
    const FString Name = NameIndex.Add(Actor);
    const bool bTracker = Actor->IsA<APropertyTrackerActor>();
    TArray<AActor*> Holders;
    NameLedger->FindHeldActors(Name, bTracker, Holders);
    const TSet<FString>* Said = NotHeldSaid.Find(NotHeldSaidKey(Name, bTracker));
    if (Holders.Contains(Actor) || (Said && Said->Contains(Actor->GetPathName())))
    {
        return;   // it holds the name (its write was judged as a holder joining); said already
    }
    // NOTE: an actor a running session holds under ANOTHER name, which a tag edit renamed into this
    // one, is not said here: its records keep the name that session holds (S9), and a rename it
    // could not see is the report's `renamed`. Nor the host of a sensor refused for the collision
    // (IsHostOfARefusedSensor).
    if ((bRenamed && NameLedger->FindHeldEntry(Actor)) || IsHostOfARefusedSensor(Actor))
    {
        return;
    }
    if (Holders.IsEmpty())
    {
        return;   // nobody holds the name, or its holders are gone
    }
    // Tests: RealisticSensors.ActorNames.SharedNotHeld.SpawnTakesAHeldName, .RenamedIntoAHeldName,
    // .StreamedLevel.
    MarkSaidAsNotHeld(Name, bTracker, Actor->GetPathName());
    LogNotHeldName(Name, bTracker, Holders, { Actor }, Actor);
}

void USensorWorldSubsystem::HandleNewNameEntry(const AActor* InActor, const FRsNameLedgerObject& Object, const FRsNameLedgerEntry& Entry)
{
    AActor* Actor = const_cast<AActor*>(InActor);
    // A Manual write, or a write after Destroy() marked the actor garbage: nothing to say.
    if (!IsValid(Actor) || Entry.SessionKey == 0)
    {
        return;
    }

    // A holder JOINING (an entry of a running session of any owner): the live actors that carry the
    // name and are not held are said beside it, once each — at any time but the world session's
    // start, which says each held name once when its take-in is done (ReportNotHeldAtStart). Judged
    // only while the world session's name index is live (BeginNameIndex: from the end of that
    // take-in to its stop). One said as not held that comes to hold the name leaves its marks.
    // An actor being destroyed is no holder joining: IsValid holds through Destroy()'s EndPlay, where a
    // host's sensors write their final records; the ledger has it gone from that write
    // (FRsNameLedger::FindOrAddObject) and FindHeldActors does not list it. Its own name is still
    // judged below — an unnamed final write is in the data.
    // Tests: RealisticSensors.ActorNames.SharedNotHeld.ArrivalUnderANotHeldName, .NotHeldThatComesToHoldMoves,
    // .FinalWriteWhileDestroyedSaysNothing; RealisticSensors.ActorNames.LateArrival.UnnamedFinalWriteWarns.
    if (bNameIndexLive && !Actor->IsActorBeingDestroyed())
    {
        const bool bTrackers = Entry.Writer == ERsNameWriter::PropertyTracker;
        UnmarkSaidAsNotHeld(Entry.Name, bTrackers, Object.Path);
        TArray<AActor*> Holders;
        NameLedger->FindHeldActors(Entry.Name, bTrackers, Holders);
        TArray<AActor*> NotHeld;
        FindNotHeldSharers(Entry.Name, bTrackers, Actor, NotHeld, &Holders);
        if (NotHeld.Num() > 0)
        {
            for (const AActor* Other : NotHeld) { MarkSaidAsNotHeld(Entry.Name, bTrackers, Other->GetPathName()); }
            LogNotHeldName(Entry.Name, bTrackers, Holders, NotHeld, Actor);
        }
    }

    // The actor's FIRST write in the running world session is where it is judged for its own name
    // (choice 9 of the name registry: today's timing — a late tracked actor is recorded at take-in,
    // one tick after its spawn). A later write of the session is never judged again here.
    // Test: RealisticSensors.ActorNames.LateArrival.UnnamedSpawnedActorWarnsOnce.
    if (Entry.Owner == ERsNameOwner::World && Entry.SessionKey == Driver.GetSessionKey()
        && !Object.Entries.ContainsByPredicate([&Entry](const FRsNameLedgerEntry& E) { return &E != &Entry && E.SessionKey == Entry.SessionKey; }))
    {
        NoteUnnamedArrival(Actor, Entry.bUnnamed, Object.bSpawned, Entry.Name, Entry.Problems);
    }
}

void USensorWorldSubsystem::LogNotHeldName(const FString& Name, bool bTrackers, const TArray<AActor*>& Holders,
    const TArray<AActor*>& NotHeld, const AActor* Arrival)
{
    // The cap: MaxNotHeldNameWarningsLogged Warnings since the session started, then ONE line.
    // Tests: RealisticSensors.ActorNames.SharedNotHeld.WarningsAreCapped, .ArrivalsAreCapped.
    if (NotHeldNameWarningsLogged > MaxNotHeldNameWarningsLogged)
    {
        return;
    }
    if (NotHeldNameWarningsLogged == MaxNotHeldNameWarningsLogged)
    {
        ++NotHeldNameWarningsLogged;
        // A session start (no Arrival) is still judging names: it says it once its loop is done.
        if (Arrival)
        {
            LogNotHeldNameCapReached();
        }
        return;
    }
    ++NotHeldNameWarningsLogged;

    // The first FRsNameReport::MaxActorsListed of each list by path name; "(the latest: ...)" goes on
    // the list the arrival is in when it is not among the first ones.
    // Test: RealisticSensors.ActorNames.SharedNotHeld.LatestIsOnTheArrivalsList.
    auto Join = [Arrival](const TArray<AActor*>& Actors)
    {
        FString Out;
        bool bArrivalHere = false;
        for (int32 i = 0; i < Actors.Num(); ++i)
        {
            if (i >= FRsNameReport::MaxActorsListed)
            {
                bArrivalHere |= Actors[i] == Arrival;   // named only when it is past the listed ones
                continue;
            }
            if (!Out.IsEmpty()) { Out += TEXT(", "); }
            Out += FString::Printf(TEXT("'%s'"), *Actors[i]->GetPathName());
        }
        if (Actors.Num() > FRsNameReport::MaxActorsListed)
        {
            Out += FString::Printf(TEXT(" and %d more"), Actors.Num() - FRsNameReport::MaxActorsListed);
            if (bArrivalHere)
            {
                Out += FString::Printf(TEXT(" (the latest: '%s')"), *Arrival->GetPathName());
            }
        }
        return Out;
    };
    // The name as the holders write it (the not-held actors carry it in their own spelling).
    const FRsNameLedgerEntry* Written = Holders.Num() > 0 ? NameLedger->FindHeldEntry(Holders[0]) : nullptr;
    const FString& Spelled = Written && Written->Name.Equals(Name, ESearchCase::IgnoreCase) ? Written->Name : Name;
    const TCHAR* const Kind = bTrackers ? TEXT("property tracker") : TEXT("actor");
    const FString OtherKind = bTrackers ? TEXT("other property tracker(s)") : TEXT("other actor(s)");
    const FString HolderPaths = Join(Holders);
    const FString NotHeldPaths = Join(NotHeld);

    // An ambiguous ADDRESS, and a WARNING (owner's decision 2026-10-14): only the written ones'
    // records carry the name, and a by-name lookup is what it puts at risk. With SEVERAL holders the
    // data under the name may not be correct — two holders written in one namespace collide, which
    // is the ledger's Error to say — so the text does not call it correct: it says what the not-held
    // ones add, an ambiguous lookup only.
    // Test: RealisticSensors.ActorNames.SharedNotHeld.NotHeldArrivalBesideACollisionIsAWarning.
    if (Holders.Num() > 1)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorWorldSubsystem: the %d %ss whose name the plugin writes as '%s' (%s) - whose records collide "
                 "where two of them are written in one namespace (the 'both written under the name' Error, once per name) "
                 "- share ONE name with %d %s whose name it does not write: %s. These "
                 "write nothing under the name and add only to the by-name lookups' ambiguity: find_sensor host_name, "
                 "find_actors rs_name and the plugin's own cannot tell any of them apart. Nothing is refused. Give each "
                 "its own RS_Name, then start a new session"),
            Holders.Num(), Kind, *Spelled, *HolderPaths, NotHeld.Num(), *OtherKind, *NotHeldPaths);
        return;
    }
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SensorWorldSubsystem: the %s whose name the plugin writes as '%s' (%s) shares ONE name with %d %s whose "
             "name it does not write: %s. Only the written one's records carry the name, so the data is correct; but "
             "every by-name lookup (find_sensor host_name, find_actors rs_name, the plugin's own) cannot tell them "
             "apart. Nothing is refused. Give each its own RS_Name (the usual cause: an actor carrying an RS_Name tag "
             "was duplicated, or one Blueprint's class-default name). Names are read when an actor joins or is "
             "spawned: after retagging, start a new session"),
        Kind, *Spelled, *HolderPaths, NotHeld.Num(), *OtherKind, *NotHeldPaths);
}

void USensorWorldSubsystem::LogNotHeldNameCapReached()
{
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SensorWorldSubsystem: more export names are shared with actors whose name the plugin does not write than "
             "the %d Warnings above say. Further such names are NOT logged one by one in this session: rs.ActorNames.Check "
             "lists every name actors of the level share, and the recording replies' `actor_names` report names the "
             "written names that actors nothing wrote carry (warnings.shared_with_unwritten)"),
        MaxNotHeldNameWarningsLogged);
}

void USensorWorldSubsystem::ReportNotHeldAtStart()
{
    // Once per NAME a running session holds — the actors' names, then the property trackers', each
    // among its own (Q-A) — with the live actors of the world under it that are not held: one lookup
    // per held name (BeginNameIndex built the index just before). The collisions among holders are
    // the ledger's Error, logged when the second object was recorded.
    // Tests: RealisticSensors.ActorNames.SharedNotHeld.SaidAtStart, .HeldPairIsUnchanged.
    for (const bool bTrackers : { false, true })
    {
        TSet<FString> Names;
        NameLedger->CollectHeldNames(bTrackers, Names);
        for (const FString& Name : Names)
        {
            TArray<AActor*> Holders;
            NameLedger->FindHeldActors(Name, bTrackers, Holders);
            if (Holders.IsEmpty())
            {
                continue;
            }
            TArray<AActor*> NotHeld;
            FindNotHeldSharers(Name, bTrackers, nullptr, NotHeld, &Holders);
            if (NotHeld.IsEmpty())
            {
                continue;
            }
            for (const AActor* Other : NotHeld) { MarkSaidAsNotHeld(Name, bTrackers, Other->GetPathName()); }
            LogNotHeldName(Name, bTrackers, Holders, NotHeld, nullptr);
        }
    }
    // The line that follows the capped Warnings, AFTER the loop.
    if (NotHeldNameWarningsLogged > MaxNotHeldNameWarningsLogged)
    {
        LogNotHeldNameCapReached();
    }
}

void USensorWorldSubsystem::NotePropertyTrackers()
{
    // A tracker's export name is the key its values are written under in TrackedActors
    // `properties`: two trackers under one name write one key, and the second overwrites the
    // first (ExportActorMetadata) — the ledger's clash among trackers (Q-A). The session commits
    // to writing each one here: recorded from take-in. A tracker under the plugin's own key `rs` is
    // refused first, so its name is never recorded as written (RS ADR-0047 decision 2).
    for (const TWeakObjectPtr<APropertyTrackerActor>& Weak : RegisteredPropertyTrackers)
    {
        APropertyTrackerActor* Tracker = Weak.Get();
        if (Tracker && !Tracker->bExcludeFromCapture && !RefuseReservedTrackerName(Tracker))
        {
            FRsNameRegistry::NameForWriting(Tracker, FRsNameRegistry::WriteBy(ERsNameWriter::PropertyTracker, Driver, *this));
        }
    }
}

bool USensorWorldSubsystem::IsReservedPropertiesKey(const FString& Name)
{
    // Ignoring case: FJsonObject keys do (ADR-0044 decision 6), so `RS` would replace `rs`.
    return Name.Equals(ReservedPropertiesKey, ESearchCase::IgnoreCase);
}

bool USensorWorldSubsystem::RefuseReservedTrackerName(const APropertyTrackerActor* Tracker)
{
    // The name the tracker WOULD be written under, read without recording it: a refused name must
    // never reach the ledger as written. Asked at every commit to write a tracker (NotePropertyTrackers,
    // RegisterPropertyTracker's late join) and at every build (ExportActorMetadata), where a tracker
    // excluded at take-in and included later is recorded. `RS_Name:rs` is a safe name, so a tracker
    // gets it easily. Tests: RealisticSensors.Context.Tracker.ReservedNameRefused.
    if (!Tracker)
    {
        return false;
    }
    const FString Name = FRsNameRegistry::NameForLookup(Tracker);
    if (!IsReservedPropertiesKey(Name))
    {
        return false;
    }
    if (!ReservedNameTrackersSaid.Contains(Tracker))
    {
        ReservedNameTrackersSaid.Add(Tracker);
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SensorWorldSubsystem: the property tracker '%s' would be written under '%s', the plugin's own key in TrackedActors "
                 "`properties` (`%s`, compared ignoring case: RS ADR-0047 decision 2); it is refused for this session and its values "
                 "are not written - give it another RS_Name"), *Tracker->GetPathName(), *Name, ReservedPropertiesKey);
    }
    return true;
}

namespace
{
    /** What to do about an actor created at runtime that no usable RS_Name names: ONE sentence,
     *  the session-start Warning's and an arrival's. NOTE: never rs.ActorNames.Tag — it stamps
     *  what a level SAVES, and no level saved such an actor.
     *  NOTE: three moments, each one FRsActorNames::SetRsName accepts a name at — not "before it
     *  begins play" alone, which a caller cannot reach for a host it does not spawn itself
     *  (the attach_sensor RPC gives a sensor to an actor that is playing):
     *   - before it begins play: nothing of the plugin has read it (unless a session started
     *     while its deferred spawn was held);
     *   - before a sensor is attached to it: an actor that hosts no sensor has no folder under
     *     its name, so it can be named while no running session holds it;
     *   - between two sessions: a session's holdings of tracked actors and sensor hosts end
     *     with the session, and the next session start gives sensors their folder from the name
     *     the host has then.
     *  Where one of them does not hold for an actor (a RUNNING World or Controller session has
     *  written it under its name — a segmentation sensor of one registered it while its instance
     *  map's records were open, say — or it has a
     *  thermal level; a Manual sensor's host is never locked) Set RS Name refuses and says which:
     *  the sentence sends the reader there for that.
     *  Tests: RealisticSensors.ActorNames.SessionStart.SpawnedUnnamedActorIsSaid, .LateArrival.UnnamedSpawnedActorWarnsOnce,
     *  .LateArrival.NamedBeforeItIsReadIsQuiet (each moment). */
    const TCHAR* const UnnamedSpawnedRemedy =
        TEXT("name it with Set RS Name before the plugin writes it under the name it has: before it begins play (in the "
             "Blueprint that creates it; a child actor: from its parent), before a sensor is attached to it, or between "
             "two sessions - Set RS Name says why when it refuses");
}

void USensorWorldSubsystem::AuditMarkedLevelActorNames()
{
    // The level DECLARED its naming — rs.ActorNames.Tag wrote the mark: every exported actor of
    // it carries its label as its RS_Name. An actor added to the level since, or renamed in the
    // Outliner, breaks that with nothing said: it exports under its FName, or its old name. Said
    // here, once per session start, by the same rules code the console commands run — whose scope
    // and refusal ask the writers (FRsNameRegistry::MightWrite / WillWrite). No mark: nothing was
    // declared, so nothing is audited and nothing is said.
    // An actor created at RUNTIME is in it too, as a kind of its own (owner's decision,
    // 2026-10-13, which reversed "one spawned at runtime is nothing the level declared"): no
    // level tagger reaches it, so in a level whose every other name is declared it is the one
    // actor exported under an internal name whose number follows spawn order, and nothing said so.
    // Tests: RealisticSensors.ActorNames.SessionStart.*.
    const UWorld* World = GetWorld();
    FString Mark;
    if (!FRsActorNames::ReadLevelMark(World, Mark))
    {
        return;
    }
    // NOTE: it audits what is LOADED at this moment. A level streamed in later in the session (a
    // sublevel, a World Partition cell) is not audited when it arrives, and one that is not loaded
    // yet is not in the comparison. The complete check of a level is the command line
    // (`-run=RsActorNames -Mode=check`, Utilities/RsActorNamesCommandlet.h): it loads all of it.
    // NOTE: the cost, once per session start and in a marked level only. Per actor of the world:
    // a read of its tags, its export name (a string) and a map insert; a walk of its components
    // that collects the world's segmentation and thermal sensors; and a scope test, which walks its
    // components again (does it host a sensor?), scans its tags for one of the world's label prefix
    // (collecting its mesh components and scanning their tags when the actor's own do not carry one)
    // and for the default thermal tag (collecting its mesh components when it has one), and — for an
    // actor that leaves out — runs one tag test per Stencil-mode thermal sensor of the world (its own
    // prefix; a mesh collection when the tag is there). Per in-scope actor, a row — its path, the reason no saved tag can
    // name it if there is one, a will-write test, and in an editor build its label; and, for a name
    // two or more actors carry, a FRsNameRegistry::PredictNamespaces per writer of each actor under
    // it, once per actor (a component walk and the sensors' tag tests). No plan is computed: this is
    // a game world.
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(World, FString(), /*bRestamp*/ false);
    if (!Audit.Error.IsEmpty())
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorWorldSubsystem: the level's actor names are NOT audited - %s"), *Audit.Error);
        return;
    }
    // The mark is the one mark and the audit ran: later arrivals of this session are judged.
    SessionLevelMark = Audit.LevelMark;

    /** One kind of drift: how many rows, and the first few by name. */
    struct FKind
    {
        const TCHAR* Name = TEXT("");
        int32 Count = 0;
        FString Named;
    };
    constexpr int32 MaxNamed = 3;
    auto Add = [](FKind& Kind, const FString& Text)
    {
        if (Kind.Count < MaxNamed)
        {
            if (!Kind.Named.IsEmpty()) { Kind.Named += TEXT(", "); }
            Kind.Named += Text;
        }
        ++Kind.Count;
    };
    // The actor by the name it is exported under, and — editor builds — its label as it is, and
    // what that label is as a name when the two differ. A log line, not an output.
    auto ByLabel = [&Audit](const FRsActorNameRow& Row)
    {
        FString Text = FString::Printf(TEXT("'%s'"), *Row.ExportName);
        if (Audit.bLabels)
        {
            Text += Row.Label.Equals(Row.Wanted, ESearchCase::CaseSensitive)
                ? FString::Printf(TEXT(" (label '%s')"), *Row.Label)
                : FString::Printf(TEXT(" (label '%s', as a name '%s')"), *Row.Label, *Row.Wanted);
        }
        return Text;
    };

    FKind Untagged{ TEXT("untagged") }, Stale{ TEXT("stale") }, Refused{ TEXT("refused") }, Multi{ TEXT("multi") };
    FKind Unnameable{ TEXT("no saved tag can name") }, Shared{ TEXT("shared") };
    FKind Created{ TEXT("created at runtime") };
    int32 NumActors = 0;
    int32 NumPlaced = 0;
    int32 NumCreated = 0;
    for (const FRsActorNameRow& Row : Audit.Rows)
    {
        // An actor created at runtime: a kind of its own, with a remedy of its own — no label, no
        // saved tag and no Tag reaches it. Only what its own tags decide: `stale` and
        // `unnameable` are never set on such a row, and a name it SHARES is the ledger's clash Error
        // and the not-held Warning's to say (when a running session holds it, or holds an actor of
        // its kind under that name), not said a second time here.
        // NOTE: so one that no running session holds, sharing a name only with actors none holds
        // either — or only across the two kinds, an actor and a property tracker — is said nowhere
        // at the start; rs.ActorNames.Check lists it.
        // Test: RealisticSensors.ActorNames.SessionStart.SpawnedUnnamedActorIsSaid.
        if (Row.bSpawned)
        {
            ++NumCreated;
            // Its own tags' problems, in the audit's words; empty when it carries none (the one
            // text an arrival's Warning uses too: FRsActorNameStanding::ProblemsText).
            const FString RowProblems = FRsActorNames::TagProblemsText(Row.bUntagged, Row.bRefused, Row.bMulti);
            if (!RowProblems.IsEmpty())
            {
                Add(Created, FString::Printf(TEXT("'%s' (%s)"), *Row.ExportName, *RowProblems));
                // Said: its arrival in another output later in this session is not said again.
                // NOTE: said, not WRITTEN. A row is every in-scope actor of the level; the report
                // (FRsNameReport `unnamed`) is what the outputs wrote. A row nothing writes — an
                // actor a segmentation sensor WOULD label, in a session with no such sensor — is in
                // the report when, and only if, an output writes it.
                // Test: RealisticSensors.ActorNames.LateArrival.EachActorIsSaidOncePerSession.
                UnnamedSpawnedSaidAtStart.Add(Row.Actor);
            }
            continue;
        }
        ++NumPlaced;
        const bool bNaming = Row.bUntagged || Row.bRefused || Row.bMulti || Row.bStale;
        // A shared name already said FOR THIS ACTOR is not said again here: as a holder — the
        // ledger's clash Error for its name, or the not-held Warning beside it (ReportNotHeldAtStart)
        // — or as an actor that carries a held name and is not held (a Manual sensor's host, an actor
        // nothing exports). What neither says is said here: a property tracker and the actor it is
        // named like (each kind is judged among its own, Q-A: they collide in no output) are still one
        // address to every by-name lookup, and so are two actors no running session holds.
        // NOTE: asked of the ledger's holdings (who was written, and by which writer), not of the
        // actor's class: the live lines and this one then cannot disagree about what a tracker is.
        // Tests: RealisticSensors.ActorNames.SessionStart.SharedNameIsSaidOnce,
        // RealisticSensors.ActorNames.TrackerAndActorUnderOneName.
        // Asked only of a row that shares its name (nothing else is said here as shared), and of the
        // row actor's OWN ledger object: one lookup, no walk of the ledger. The clash Error counts as
        // said only when it was logged in THIS session (the Error itself is once per world).
        // Test: RealisticSensors.ActorNames.SessionStart.SharedNameIsSaidOnce.
        bool bReported = false;
        const AActor* RowActor = Row.Actor.Get();
        if (RowActor && (Row.bShared || Row.bSharedWithUnexported))
        {
            for (const bool bTrackers : { false, true })
            {
                const TSet<FString>* Said = NotHeldSaid.Find(NotHeldSaidKey(Row.ExportName, bTrackers));
                bReported |= Said && Said->Contains(Row.Path);    // said as not held
            }
            const FRsNameLedgerEntry* Held = NameLedger->FindHeldEntry(RowActor);
            if (!bReported && Held && Held->Name.Equals(Row.ExportName, ESearchCase::IgnoreCase))
            {
                const TSet<FString>* Said = NotHeldSaid.Find(NotHeldSaidKey(Row.ExportName, Held->Writer == ERsNameWriter::PropertyTracker));
                bReported = (Said && Said->Num() > 0)              // said as a holder, beside the not-held
                    || NameLedger->IsClashSaidSince(Row.ExportName, NameLedger->GetSessionBeganSeq(Driver.GetSessionKey()));
            }
        }
        // Either kind of share: a name two exported actors carry (`shared`) and one only actors
        // nothing exports carry beside it (`shared_with_unexported`, not a problem of the audit) are
        // both one address to every by-name lookup, and this Warning says the pairs the report does
        // not — a tracker and an actor nothing exports among them.
        // Test: RealisticSensors.ActorNames.SharedWithUnexported.MarkedLevelWarningSaysIt.
        const bool bSharedUnsaid = (Row.bShared || Row.bSharedWithUnexported) && !bReported;
        if (!bNaming && !bSharedUnsaid)
        {
            continue;
        }
        ++NumActors;
        if (bNaming && Row.bUnnameable)
        {
            // rs.ActorNames.Tag cannot fix this one: its remedy is its reason's.
            Add(Unnameable, FString::Printf(TEXT("'%s' [%s]"), *Row.ExportName, *Row.UnnameableReason));
        }
        else if (bNaming)
        {
            if (Row.bUntagged) { Add(Untagged, ByLabel(Row)); }
            if (Row.bStale)    { Add(Stale, ByLabel(Row)); }
            if (Row.bRefused)  { Add(Refused, ByLabel(Row)); }
            if (Row.bMulti)    { Add(Multi, ByLabel(Row)); }
        }
        if (bSharedUnsaid)
        {
            Add(Shared, FString::Printf(TEXT("'%s' (with '%s')"), *Row.ExportName, *Row.SharedWith[0]));
        }
    }
    if (NumActors + Created.Count == 0)
    {
        return;
    }

    FString Problems;
    for (FKind* Kind : { &Untagged, &Stale, &Refused, &Multi, &Unnameable, &Shared, &Created })
    {
        if (Kind->Count == 0)
        {
            continue;
        }
        if (Kind->Count > MaxNamed)
        {
            Kind->Named += FString::Printf(TEXT(" and %d more"), Kind->Count - MaxNamed);
        }
        if (!Problems.IsEmpty()) { Problems += TEXT("; "); }
        Problems += FString::Printf(TEXT("%s %d: %s"), Kind->Name, Kind->Count, *Kind->Named);
    }

    // The remedy of each kind that is there, and of no other: "run Tag and save" names only the
    // untagged ones — a stale, refused or multi-tagged name needs `restamp`.
    // Test: RealisticSensors.ActorNames.SessionStart.RemedyPerProblem.
    FString Remedy;
    if (Untagged.Count > 0)
    {
        Remedy += TEXT(" Untagged: run rs.ActorNames.Tag in the editor and save the level.");
    }
    if (Stale.Count + Refused.Count + Multi.Count > 0)
    {
        Remedy += TEXT(" Stale, refused, multi: rs.ActorNames.Tag exported restamp rewrites the tag from the label, or "
                       "correct the tag by hand; save the level.");
    }
    if (Unnameable.Count > 0)
    {
        Remedy += TEXT(" An actor no saved tag can name: its reason says how to name it.");
    }
    if (Shared.Count > 0)
    {
        // NOTE: worded per LISTED actor. The same name can be in the shared-name Error for OTHER
        // actors (two tracked actors and a tracker under one name: the actors are the Error's,
        // the tracker is listed here), so "nothing collides under this name" would be untrue.
        Remedy += TEXT(" Shared: an actor listed here is not carried by the shared-name Error, because its own output does "
                       "not collide with that of the actor it is listed with (the two are not written in one namespace - "
                       "only another namespace or only a play-time route reaches one, or it only keys a thermal level - or "
                       "one of the two is a property tracker, whose name is a key of `properties`) - but a by-name lookup "
                       "(find_sensor host_name, find_actors rs_name) cannot tell the two apart. Give one of the two another "
                       "name.");
    }
    if (Created.Count > 0)
    {
        // NOTE: never the Tag: it stamps what a level SAVES, and no level saved this actor.
        Remedy += FString::Printf(TEXT(" Created at runtime: %s."), UnnamedSpawnedRemedy);
    }

    // Who: the placed actors against the mark, the runtime-created ones against a name of their
    // own — each clause only when it has someone.
    FString Who;
    if (NumActors > 0)
    {
        Who = FString::Printf(TEXT("%d placed actor(s) of %d in scope do not hold to that"), NumActors, NumPlaced);
    }
    if (Created.Count > 0)
    {
        if (!Who.IsEmpty()) { Who += TEXT(", and "); }
        Who += FString::Printf(TEXT("%d of %d actor(s) created at runtime in scope are not named by one usable RS_Name tag"),
            Created.Count, NumCreated);
    }

    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SensorWorldSubsystem: this level is marked %s=%s - every exported actor of it carries its label as its "
             "RS_Name - and %s: %s. They are exported under the names given here.%s rs.ActorNames.Check lists every "
             "one.%s"),
        FRsActorNames::LevelMarkKey, *Audit.LevelMark, *Who, *Problems, *Remedy,
        Audit.bLabels ? TEXT("") : TEXT(" This is not an editor build: an actor has no label here, so a stale name is not judged."));
}

void USensorWorldSubsystem::NoteUnnamedArrival(AActor* Actor, bool bUnnamed, bool bSpawned, const FString& ExportName, const FString& Problems)
{
    // No world session: an arrival is nobody's to say (a segmentation sensor registers actors with
    // none running; the next start writes them).
    // Test: RealisticSensors.ActorNames.LateArrival.UnnamedSpawnedActorWarnsOnce (its last part).
    if (!Driver.IsSessionActive() || !bUnnamed || !IsValid(Actor))
    {
        return;
    }
    // Once per session: an actor judged unnamed before — at its first write, or a tag edit — was
    // said then, or deliberately not said. A named one is not remembered, so a tracked actor whose
    // usable name is taken away mid-session is still said at that edit (NotifyActorMutated).
    // Test: RealisticSensors.ActorNames.LateArrival.EachActorIsSaidOncePerSession.
    bool bJudgedBefore = false;
    UnnamedArrivalsJudged.Add(TWeakObjectPtr<AActor>(Actor), &bJudgedBefore);
    if (bJudgedBefore)
    {
        return;
    }
    // NOTE: a PLACED actor is NOT said. On a marked level the session-start Warning already names
    // the placed actors the audit sees as not holding to the mark; a placed actor written unnamed
    // after the start (a tag edit mid-session) is in the report's `unnamed` (FRsNameReport), not in
    // the log. An unmarked level's log does not change.
    if (!bSpawned)
    {
        return;
    }
    // The WARNING is a marked level's. Its mark declared the names, and the session-start Warning
    // said which actors do not hold to that — of the actors there were. One created at runtime
    // AFTERWARDS joins the outputs under a name nobody chose (its internal name, or the first of
    // several tags), and nothing else in the log says so: said here, where the session first writes it.
    // No mark (or a mark that is not the one mark): nothing — an unmarked level's log does not
    // change. The report has the actor all the same (FRsNameReport `unnamed`).
    // Tests: RealisticSensors.ActorNames.LateArrival.*, .SessionStart.NoMarkIsQuiet, .UnknownMarkSaysSo.
    if (SessionLevelMark.IsEmpty())
    {
        return;
    }
    // The session-start Warning named it (an in-scope actor the session did not write then): once.
    // Test: RealisticSensors.ActorNames.LateArrival.EachActorIsSaidOncePerSession.
    if (UnnamedSpawnedSaidAtStart.Contains(TWeakObjectPtr<AActor>(Actor)))
    {
        return;
    }

    // Capped: a spawner that makes a thousand unnamed actors is MaxUnnamedSpawnedWarningsLogged
    // Warnings and one line, not a thousand. The report is not capped by this: it counts every one.
    // Test: RealisticSensors.ActorNames.LateArrival.WarningsAreCapped.
    if (UnnamedSpawnedWarningsLogged > MaxUnnamedSpawnedWarningsLogged)
    {
        return;
    }
    if (UnnamedSpawnedWarningsLogged == MaxUnnamedSpawnedWarningsLogged)
    {
        ++UnnamedSpawnedWarningsLogged;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorWorldSubsystem: more actors created at runtime are exported without one usable RS_Name than the "
                 "%d Warnings above say. Further ones are NOT logged one by one in this session: every one is counted in "
                 "`actor_names.unnamed_count` and the first %d are named in `actor_names.unnamed` (the start_recording, "
                 "get_recording_status and stop_recording replies; FRsNameReport), and rs.ActorNames.Check lists every "
                 "one that is in the world when it is run"),
            MaxUnnamedSpawnedWarningsLogged, FRsNameReport::MaxListed);
        return;
    }
    ++UnnamedSpawnedWarningsLogged;
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SensorWorldSubsystem: actor '%s' was created at runtime and is exported under '%s' (%s). This level "
             "carries the mark %s=%s, and no level tagger reaches an actor created at runtime: it is not named by ONE "
             "usable RS_Name tag (an internal name's number follows the order actors are created in; of several "
             "tags the first decides). To give it a name of its own: %s"),
        *Actor->GetPathName(), *ExportName, *Problems, FRsActorNames::LevelMarkKey,
        *SessionLevelMark, UnnamedSpawnedRemedy);
}
