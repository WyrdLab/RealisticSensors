#include "Core/RsNameLedger.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it
#include "Core/LogCategories.h"            // LogRealisticSensors
#include "Thermal/ThermalLevelKeys.h"   // RS::Thermal::MakeActorKeyNameSilent
#include "Control/SensorCaptureDriver.h"   // ISensorCaptureDriverOwner::GetCaptureDriverLogName
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "Utilities/RsActorNames.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/ScopeLock.h"

namespace
{
    /** EntriesClash without the writers: one name (or spelling), one namespace, and the objects' times
     *  overlap. A tracker beside a non-tracker that meets it is the report's tracker_and_actor (Q-A). */
    bool OneNameAtOneTime(const FRsNameLedgerObject& A, const FRsNameLedgerEntry& EA,
                          const FRsNameLedgerObject& B, const FRsNameLedgerEntry& EB)
    {
        // In a name-addressed sink's namespace two names are one when the sink spells the hosts alike
        // ("Drone-1" and "Drone_1": one ROS topic segment) — the spelling, not the whole (host, sensor)
        // address: two hosts of one name with differently named sensors read as one host there too.
        const bool bOneName = EA.Name.Equals(EB.Name, ESearchCase::IgnoreCase)
            || (!EA.SpelledName.IsEmpty() && EA.SpelledName.Equals(EB.SpelledName, ESearchCase::CaseSensitive));
        return bOneName && EA.Namespace.Equals(EB.Namespace, ESearchCase::CaseSensitive)
            && EA.FirstSeq < B.GoneSeq && EB.FirstSeq < A.GoneSeq;
    }
}

bool FRsNameLedger::WritersClash(ERsNameWriter A, ERsNameWriter B)
{
    return (A == ERsNameWriter::PropertyTracker) == (B == ERsNameWriter::PropertyTracker);
}

bool FRsNameLedger::EntriesClash(const FRsNameLedgerObject& A, const FRsNameLedgerEntry& EA,
                                 const FRsNameLedgerObject& B, const FRsNameLedgerEntry& EB)
{
    return WritersClash(EA.Writer, EB.Writer) && OneNameAtOneTime(A, EA, B, EB);
}

int32 FRsNameLedger::FindOrAddObject(const AActor* Actor)
{
    if (const int32* Known = ByObject.Find(FObjectKey(Actor)))
    {
        return *Known;     // a destroyed actor's key too: its last writes do not revive it (choice 3)
    }
    ++SlowPathCount;
    const FString Path = Actor->GetPathName();
    const bool bBeingDestroyed = Actor->IsActorBeingDestroyed();
    int32 Index;
    if (const int32* SamePath = ByPath.Find(Path))
    {
        // A NEW key at a known path: a returning actor of a streamed level (S5) — or one created at a
        // destroyed actor's path, which merges into it (choice 3). It exists again, unless it is itself
        // being destroyed: then it is gone from now (a returning actor first written by its own EndPlay
        // must not read as alive), or stays gone since when it already was.
        Index = *SamePath;
        if (!bBeingDestroyed)
        {
            Objects[Index].GoneSeq = MAX_uint64;
        }
        else if (Objects[Index].GoneSeq == MAX_uint64)
        {
            // NOTE: untested — reaching it needs a streamed level's actor that returns, or a spawn that
            // reuses a destroyed actor's path, first written while being destroyed. It keeps that
            // object from reading as alive (and clashing) after its own final write.
            Objects[Index].GoneSeq = Seq;
        }
    }
    else
    {
        Index = Objects.AddDefaulted();
        FRsNameLedgerObject& O = Objects[Index];
        O.Path = Path;
        O.bSpawned = FRsActorNames::IsSpawnedAtRuntime(Actor);
        if (!O.bSpawned)
        {
            FRsActorNames::FindUnnameableReason(Actor, O.UnnameableReason);
        }
        if (bBeingDestroyed)
        {
            O.GoneSeq = Seq;   // first written by its own final records (its EndPlay): gone already
        }
        ByPath.Add(Path, Index);
    }
    ByObject.Add(FObjectKey(Actor), Index);
    return Index;
}

void FRsNameLedger::Note(const AActor* Actor, const FString& Name, const FRsNameWrite& Write)
{
    if (!Actor) { return; }
    ++Seq;
    const int32 Index = FindOrAddObject(Actor);
    NoteIn(Index, Actor, Name, Write, Write.Namespace, FString());
    for (const FRsNameSinkSpelling& Sink : Write.AddressSinks)   // SensorHost once per joined sensor: not a hot path
    {
        NoteIn(Index, Actor, Name, Write, FString::Printf(TEXT("sink|%s"), *Sink.Sink.ToString().ToLower()), Sink.SpelledHost);
    }
}

void FRsNameLedger::NoteIn(int32 Index, const AActor* Actor, const FString& Name, const FRsNameWrite& Write,
    const FString& Namespace, const FString& SpelledName)
{
    FRsNameLedgerObject& O = Objects[Index];
    for (FRsNameLedgerEntry& E : O.Entries)
    {
        if (E.Writer == Write.Writer && E.Owner == Write.Owner && E.SessionKey == Write.SessionKey
            && E.Name.Equals(Name, ESearchCase::CaseSensitive) && E.Namespace.Equals(Namespace, ESearchCase::CaseSensitive))
        {
            E.LastSeq = Seq;
            return;
        }
    }
    FRsNameLedgerEntry& New = O.Entries.AddDefaulted_GetRef();
    New.Name = Name;
    New.Writer = Write.Writer;
    New.Owner = Write.Owner;
    New.SessionKey = Write.SessionKey;
    New.Namespace = Namespace;
    New.SpelledName = SpelledName;
    New.By = Write.By ? Write.By->GetCaptureDriverLogName() : FString(TEXT("a sensor no session holds"));
    New.FirstSeq = New.LastSeq = Seq;
    // The standing this name was written with, kept per entry (S8: what went out under an internal
    // name is in the data whatever the actor is named later). Judged afresh while the actor is valid
    // (its EndPlay included: Destroy() routes EndPlay before it marks the actor garbage). NOTE: not
    // judged off an actor Destroy() has already marked (a write after it): its previous entry's
    // standing is the one to report. For its FIRST entry there is none, and it stays named — not
    // because the tags are gone (they stay in memory until garbage collection, so a judgement would
    // be sound), but because JudgeActor, the audit's one rule, judges no invalid actor (as GetRsName
    // reads none), and widening that rule for this write is not worth it: a sensor's final records
    // come from EndPlay, before the mark, so such a write is an object's last, never its arrival,
    // and no writer of this plugin is known to make one. Untested.
    if (IsValid(Actor))
    {
        const FRsActorNameStanding Standing = FRsActorNames::JudgeActor(Actor);
        New.bUnnamed = Standing.IsUnnamed();
        New.Problems = Standing.ProblemsText();
    }
    else if (O.Entries.Num() > 1)
    {
        const FRsNameLedgerEntry& Previous = O.Entries[O.Entries.Num() - 2];
        New.bUnnamed = Previous.bUnnamed;
        New.Problems = Previous.Problems;
    }
    if (OnNewEntry)
    {
        OnNewEntry(Actor, O, New);
    }

    // S7: an Error the moment the name gets a second object that exists at the same time, in one
    // namespace — one name, or in a name-addressed sink's namespace one spelling (EntriesClash).
    // Once per name (case ignored) — and, in a sink's namespace, once per spelling too, keyed
    // "sink|<sink>|<spelling>" as the report groups it, so one group logs one Error and a spelling
    // never stands for another sink's, nor for a NAME (a sink may spell a host as a bare token).
    // NOTE: OnNewEntry may not write a name, so O and New are still the ledger's.
    // Test: RealisticSensors.Names.Ledger.SharedOnlyWhileBothExist.
    const FString Key = Name.ToLower();
    const FString SpellingKey = SpelledName.IsEmpty() ? FString() : Namespace + TEXT("|") + SpelledName.ToLower();
    if (ClashLogged.Contains(Key) || (!SpellingKey.IsEmpty() && ClashLogged.Contains(SpellingKey))) { return; }
    for (int32 Other = 0; Other < Objects.Num(); ++Other)
    {
        if (Other == Index) { continue; }
        for (const FRsNameLedgerEntry& E : Objects[Other].Entries)
        {
            if (EntriesClash(Objects[Other], E, O, New))
            {
                ClashLogged.Add(Key, Seq);
                if (!SpellingKey.IsEmpty()) { ClashLogged.Add(SpellingKey, Seq); }
                UE_LOG(LogRealisticSensors, Error,
                    TEXT("Actor names: '%s' and '%s' are both written under the name '%s' (%s by %s, %s by %s; in %s) - "
                         "their data cannot be told apart by name. Give each its own RS_Name. The end of a render "
                         "fails under actor_names \"refuse\"."),
                    *Objects[Other].Path, *O.Path, *Name, FRsNameRegistry::WriterKey(E.Writer), *E.By,
                    FRsNameRegistry::WriterKey(New.Writer), *New.By, *Namespace);
                return;
            }
        }
    }
}

void FRsNameLedger::NoteDestroyed(const AActor* Actor)
{
    if (const int32* Known = ByObject.Find(FObjectKey(Actor)))
    {
        ++Seq;
        Objects[*Known].GoneSeq = Seq;
        // The key STAYS mapped (choice 3): this broadcast runs before the actor's EndPlay, and its
        // sensors' final records still write its name — into this gone object, not a new live one.
    }
}

void FRsNameLedger::NoteSessionBegan(uint64 SessionKey)
{
    if (!SessionKey) { return; }
    {
        FScopeLock Guard(&SessionsLock);
        RunningSessions.Add(SessionKey);
    }
    SessionBeganSeq.Add(SessionKey, Seq);   // its writes are the ones after this
}

void FRsNameLedger::NoteSessionEnded(uint64 SessionKey)
{
    FScopeLock Guard(&SessionsLock);         // may be a driver's destructor, off the game thread
    RunningSessions.Remove(SessionKey);
}

bool FRsNameLedger::HasRunningSession() const
{
    FScopeLock Guard(&SessionsLock);
    return RunningSessions.Num() > 0;
}

uint64 FRsNameLedger::GetSessionBeganSeq(uint64 SessionKey) const
{
    const uint64* Began = SessionBeganSeq.Find(SessionKey);
    return Began ? *Began : 0;
}

const FRsNameLedgerEntry* FRsNameLedger::FindHeldEntry(const AActor* Actor) const
{
    if (!Actor) { return nullptr; }
    const int32* Known = ByObject.Find(FObjectKey(Actor));
    if (!Known) { return nullptr; }
    const FRsNameLedgerObject& O = Objects[*Known];
    FScopeLock Guard(&SessionsLock);
    // The latest write wins: the entry written LAST (its LastSeq), not the one created last — a name
    // written again after another goes back to its old entry. Test: RealisticSensors.Names.Ledger.ARunningSessionHoldsTheName.
    const FRsNameLedgerEntry* Latest = nullptr;
    for (const FRsNameLedgerEntry& E : O.Entries)
    {
        if (E.Owner != ERsNameOwner::Manual && E.SessionKey != 0 && RunningSessions.Contains(E.SessionKey)
            && (!Latest || E.LastSeq > Latest->LastSeq))
        {
            Latest = &E;
        }
    }
    return Latest;
}

bool FRsNameLedger::IsHeldByRunningSession(const AActor* Actor, FString* OutName) const
{
    const FRsNameLedgerEntry* Held = FindHeldEntry(Actor);
    if (Held && OutName) { *OutName = Held->Name; }
    return Held != nullptr;
}

void FRsNameLedger::FindHeldActors(const FString& Name, bool bTrackers, TArray<AActor*>& Out) const
{
    FScopeLock Guard(&SessionsLock);
    for (const TPair<FObjectKey, int32>& Pair : ByObject)
    {
        const FRsNameLedgerObject& O = Objects[Pair.Value];
        const bool bHeld = O.Entries.ContainsByPredicate([&](const FRsNameLedgerEntry& E)
        {
            return (E.Writer == ERsNameWriter::PropertyTracker) == bTrackers && E.SessionKey != 0
                && RunningSessions.Contains(E.SessionKey) && E.Name.Equals(Name, ESearchCase::IgnoreCase);
        });
        if (!bHeld) { continue; }
        // A returning actor's object has several keys: only the one that resolves is the live actor.
        AActor* Actor = Cast<AActor>(Pair.Key.ResolveObjectPtr());
        if (IsValid(Actor) && !Actor->IsActorBeingDestroyed())
        {
            Out.AddUnique(Actor);
        }
    }
}

bool FRsNameLedger::HoldsInSession(const AActor* Actor, uint64 SessionKey, TConstArrayView<ERsNameWriter> Writers) const
{
    if (!Actor || !SessionKey) { return false; }
    const int32* Known = ByObject.Find(FObjectKey(Actor));
    return Known && Objects[*Known].Entries.ContainsByPredicate([&](const FRsNameLedgerEntry& E)
    {
        return E.SessionKey == SessionKey && Writers.Contains(E.Writer);
    });
}

void FRsNameLedger::MarkUnnamedInSession(const AActor* Actor, uint64 SessionKey, TConstArrayView<ERsNameWriter> Writers,
    const FString& Name, const FString& Problems)
{
    if (!Actor || !SessionKey) { return; }
    const int32* Known = ByObject.Find(FObjectKey(Actor));
    if (!Known) { return; }
    for (FRsNameLedgerEntry& E : Objects[*Known].Entries)
    {
        if (E.SessionKey == SessionKey && Writers.Contains(E.Writer) && E.Name.Equals(Name, ESearchCase::CaseSensitive))
        {
            E.bUnnamed = true;
            E.Problems = Problems;
        }
    }
}

void FRsNameLedger::CollectHeldNames(bool bTrackers, TSet<FString>& OutLowerCaseNames) const
{
    FScopeLock Guard(&SessionsLock);
    for (const FRsNameLedgerObject& O : Objects)
    {
        if (O.GoneSeq != MAX_uint64) { continue; }
        for (const FRsNameLedgerEntry& E : O.Entries)
        {
            if ((E.Writer == ERsNameWriter::PropertyTracker) == bTrackers && E.SessionKey != 0 && RunningSessions.Contains(E.SessionKey))
            {
                OutLowerCaseNames.Add(E.Name.ToLower());
            }
        }
    }
}

int32 FRsNameLedger::CountSharedNames() const
{
    int32 Count = 0;
    FRsNameReport::Build(*this, nullptr, 0)->TryGetNumberField(TEXT("shared_count"), Count);
    return Count;
}

void FRsNameLedger::Reset()
{
    Seq = 0; Objects.Reset(); ByPath.Reset(); ByObject.Reset(); ClashLogged.Reset(); SessionBeganSeq.Reset();
    SlowPathCount = 0;
    FScopeLock Guard(&SessionsLock);
    RunningSessions.Reset();
}

// ============================================================================
// The report (S7, S8, S10)
// ============================================================================

namespace
{
    using FJsonValues = TArray<TSharedPtr<FJsonValue>>;

    FJsonValues StringValues(const TArray<FString>& In, int32 Max = MAX_int32)
    {
        FJsonValues Out;
        for (int32 i = 0; i < In.Num() && i < Max; ++i)
        {
            Out.Add(MakeShared<FJsonValueString>(In[i]));
        }
        return Out;
    }

    void AddListed(FJsonValues& List, const TSharedRef<FJsonObject>& Item)
    {
        if (List.Num() < FRsNameReport::MaxListed)
        {
            List.Add(MakeShared<FJsonValueObject>(Item));
        }
    }

    /** The writers' (or owners') keys of the given entries of O, each once, in entry order. */
    FJsonValues KeysOf(const FRsNameLedgerObject& O, const TArray<int32>& Entries, bool bOwners)
    {
        TArray<FString> Keys;
        for (const int32 e : Entries)
        {
            const FRsNameLedgerEntry& E = O.Entries[e];
            Keys.AddUnique(bOwners ? FRsNameRegistry::OwnerKey(E.Owner) : FRsNameRegistry::WriterKey(E.Writer));
        }
        return StringValues(Keys);
    }

}

TSharedRef<FJsonObject> FRsNameReport::Build(const FRsNameLedger& Ledger, const UWorld* World, uint64 SinceSeq)
{
    const TArray<FRsNameLedgerObject>& Objects = Ledger.GetObjects();
    auto IsAfter = [SinceSeq](const FRsNameLedgerEntry& E) { return E.LastSeq > SinceSeq; };

    // The objects reported, each with its entries written after SinceSeq (LastSeq > SinceSeq).
    struct FReported
    {
        int32 Object = INDEX_NONE;
        TArray<int32> Entries;
    };
    TArray<FReported> Reported;
    for (int32 o = 0; o < Objects.Num(); ++o)
    {
        FReported R;
        R.Object = o;
        for (int32 e = 0; e < Objects[o].Entries.Num(); ++e)
        {
            if (IsAfter(Objects[o].Entries[e])) { R.Entries.Add(e); }
        }
        if (R.Entries.Num() > 0) { Reported.Add(MoveTemp(R)); }
    }

    // Unnamed: an object with ANY entry after SinceSeq written while one usable RS_Name did not name
    // it — sticky: a later name does not take back what was written under the internal one. Named
    // by the latest such entry; its writers and owners are those entries'.
    FJsonValues Unnamed;
    int32 UnnamedCount = 0;
    for (const FReported& R : Reported)
    {
        const FRsNameLedgerObject& O = Objects[R.Object];
        TArray<int32> UnnamedEntries;
        const FRsNameLedgerEntry* Latest = nullptr;
        for (const int32 e : R.Entries)
        {
            if (!O.Entries[e].bUnnamed) { continue; }
            UnnamedEntries.Add(e);
            if (!Latest || O.Entries[e].LastSeq > Latest->LastSeq) { Latest = &O.Entries[e]; }
        }
        if (!Latest) { continue; }
        ++UnnamedCount;
        const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("actor"), O.Path);
        Item->SetStringField(TEXT("name"), Latest->Name);
        Item->SetArrayField(TEXT("writers"), KeysOf(O, UnnamedEntries, /*bOwners*/ false));
        Item->SetArrayField(TEXT("owners"), KeysOf(O, UnnamedEntries, /*bOwners*/ true));
        Item->SetBoolField(TEXT("spawned"), O.bSpawned);
        Item->SetStringField(TEXT("problems"), Latest->Problems);
        Item->SetStringField(TEXT("reason"), O.UnnameableReason);
        AddListed(Unnamed, Item);
    }

    // Shared, and a tracker beside an actor: EVERY entry grouped by (namespace, name) — in a
    // name-addressed sink's namespace by (namespace, the sink's spelling), which holds both an equal
    // name and an alike spelling — then paired as the ledger's live judge pairs them (EntriesClash).
    // A pair counts when at least ONE of its two entries was written after SinceSeq: a session's
    // reply says the clash its writes made with an object written before it began, as the live
    // Error did when it was made. TMap keeps the order of insertion (nothing is removed): groups
    // come in the order of their first entry.
    struct FRef
    {
        int32 Object;
        int32 Entry;
    };
    TMap<FString, TArray<FRef>> Groups;
    for (int32 o = 0; o < Objects.Num(); ++o)
    {
        for (int32 e = 0; e < Objects[o].Entries.Num(); ++e)
        {
            const FRsNameLedgerEntry& E = Objects[o].Entries[e];
            // NOTE: only a "sink|<sink>" entry carries a spelling (FRsNameLedgerEntry::SpelledName),
            // and one whose spelling is empty groups by its name: a sink that spelled the probe
            // sensor empty but a real sensor not would split one group in two. Not expected of a
            // name-addressed sink (it gives every sensor an address).
            const FString& By = E.SpelledName.IsEmpty() ? E.Name : E.SpelledName;
            Groups.FindOrAdd(E.Namespace + TEXT("\n") + By.ToLower()).Add({ o, e });
        }
    }
    FJsonValues Shared, TrackerAndActor;
    int32 SharedCount = 0, TrackerAndActorCount = 0;
    for (const TPair<FString, TArray<FRef>>& Group : Groups)
    {
        const TArray<FRef>& Refs = Group.Value;
        TArray<int32> Sharers;                   // objects, in the order of their first entry here
        TArray<int32> SharerEntries;             // beside each: its entry in its first clashing pair
        TSet<TPair<int32, int32>> TrackerPairs;  // (tracker, actor) objects said in this group
        for (int32 i = 0; i < Refs.Num(); ++i)
        {
            for (int32 j = i + 1; j < Refs.Num(); ++j)
            {
                if (Refs[i].Object == Refs[j].Object) { continue; }
                const FRsNameLedgerObject& A = Objects[Refs[i].Object];
                const FRsNameLedgerObject& B = Objects[Refs[j].Object];
                const FRsNameLedgerEntry& EA = A.Entries[Refs[i].Entry];
                const FRsNameLedgerEntry& EB = B.Entries[Refs[j].Entry];
                if (!IsAfter(EA) && !IsAfter(EB)) { continue; }
                if (FRsNameLedger::EntriesClash(A, EA, B, EB))
                {
                    for (const FRef& Ref : { Refs[i], Refs[j] })
                    {
                        if (!Sharers.Contains(Ref.Object))
                        {
                            Sharers.Add(Ref.Object);
                            SharerEntries.Add(Ref.Entry);
                        }
                    }
                }
                else if (!FRsNameLedger::WritersClash(EA.Writer, EB.Writer) && OneNameAtOneTime(A, EA, B, EB))
                {
                    const bool bATracks = EA.Writer == ERsNameWriter::PropertyTracker;
                    const TPair<int32, int32> Pair(bATracks ? Refs[i].Object : Refs[j].Object, bATracks ? Refs[j].Object : Refs[i].Object);
                    bool bSaid = false;
                    TrackerPairs.Add(Pair, &bSaid);
                    if (bSaid) { continue; }
                    ++TrackerAndActorCount;
                    const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
                    Item->SetStringField(TEXT("name"), EA.Name);       // the pair's own entry
                    Item->SetStringField(TEXT("namespace"), EA.Namespace);
                    Item->SetStringField(TEXT("tracker"), Objects[Pair.Key].Path);
                    Item->SetStringField(TEXT("actor"), Objects[Pair.Value].Path);
                    AddListed(TrackerAndActor, Item);
                }
            }
        }
        if (Sharers.Num() == 0) { continue; }
        ++SharedCount;
        if (Shared.Num() >= MaxListed) { continue; }
        // Named by the first sharer's entry (an object of the pair, not merely the group's first).
        const FRsNameLedgerEntry& Head = Objects[Sharers[0]].Entries[SharerEntries[0]];
        const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("name"), Head.Name);
        Item->SetStringField(TEXT("namespace"), Head.Namespace);
        if (!Head.SpelledName.IsEmpty())
        {
            Item->SetStringField(TEXT("spelled"), Head.SpelledName);
        }
        Item->SetNumberField(TEXT("actor_count"), Sharers.Num());
        FJsonValues Actors;
        for (int32 s = 0; s < Sharers.Num() && s < MaxActorsListed; ++s)
        {
            const FRsNameLedgerObject& O = Objects[Sharers[s]];
            TArray<int32> Entries;               // its entries in this group
            for (const FRef& Ref : Refs)
            {
                if (Ref.Object == Sharers[s]) { Entries.Add(Ref.Entry); }
            }
            const TSharedRef<FJsonObject> Actor = MakeShared<FJsonObject>();
            Actor->SetStringField(TEXT("actor"), O.Path);
            Actor->SetArrayField(TEXT("writers"), KeysOf(O, Entries, /*bOwners*/ false));
            Actor->SetArrayField(TEXT("owners"), KeysOf(O, Entries, /*bOwners*/ true));
            Actors.Add(MakeShared<FJsonValueObject>(Actor));
        }
        Item->SetArrayField(TEXT("actors"), Actors);
        Shared.Add(MakeShared<FJsonValueObject>(Item));
    }

    // Renamed: an object with an entry written after SinceSeq whose name (with case) differs from
    // another of its entries' (any time): `names` is every name it was written under, in the order
    // first written. During a session when two of them share one non-zero session key (a direct
    // tag edit the lock could not see).
    FJsonValues Renamed;
    int32 RenamedCount = 0;
    for (const FReported& R : Reported)
    {
        const FRsNameLedgerObject& O = Objects[R.Object];
        TArray<FString> Names;
        TMap<uint64, FString> NameOfSession;
        bool bDuringSession = false;
        for (const FRsNameLedgerEntry& E : O.Entries)
        {
            // With case (FString's == ignores it, so not AddUnique).
            if (!Names.ContainsByPredicate([&E](const FString& N) { return N.Equals(E.Name, ESearchCase::CaseSensitive); }))
            {
                Names.Add(E.Name);
            }
            if (E.SessionKey != 0)
            {
                const FString* Other = NameOfSession.Find(E.SessionKey);
                if (!Other) { NameOfSession.Add(E.SessionKey, E.Name); }
                else if (!Other->Equals(E.Name, ESearchCase::CaseSensitive)) { bDuringSession = true; }
            }
        }
        if (Names.Num() < 2) { continue; }
        ++RenamedCount;
        const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("actor"), O.Path);
        Item->SetArrayField(TEXT("names"), StringValues(Names));
        Item->SetBoolField(TEXT("during_session"), bDuringSession);
        AddListed(Renamed, Item);
    }

    // The Warnings that need the live world (choice 6), over the actors it holds now, names read
    // silently (choice 11). NOTE: an unwritten sharer destroyed before this is built is not said.
    FJsonValues SharedWithUnwritten, ThermalKey;
    int32 SharedWithUnwrittenCount = 0, ThermalKeyCount = 0;
    const UThermalWorldSubsystem* Thermal = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (World)
    {
        TArray<AActor*> WorldActors;
        FRsActorNames::CollectWorldActors(World, WorldActors);
        TSet<FString> WrittenPaths;
        for (const FRsNameLedgerObject& O : Objects) { WrittenPaths.Add(O.Path); }

        // The thermal level keys (lower case): an actor's own override level, or its member level of
        // a class / type (ADR-0027 2b) — as FindThermalLevelUnderAnotherKey (RsActorNames.cpp) reads them.
        TSet<FString> LevelKeys;
        if (Thermal)
        {
            TArray<TPair<FThermalLevelKey, FThermalLevel>> Levels;
            Thermal->GetAllLevels(Levels);
            for (const TPair<FThermalLevelKey, FThermalLevel>& Level : Levels)
            {
                if (Level.Key.Scope == EThermalLevelScope::ActorOverride && !Level.Key.Name.IsNone()) { LevelKeys.Add(Level.Key.Name.ToString().ToLower()); }
                if (!Level.Key.Actor.IsNone()) { LevelKeys.Add(Level.Key.Actor.ToString().ToLower()); }
            }
        }

        TMap<FString, TArray<FString>> UnwrittenByName;   // lower-case silent name → paths
        TMap<FString, TArray<FString>> KeyedBy;           // lower-case level key → the live actors it keys
        for (const AActor* Actor : WorldActors)
        {
            if (!IsValid(Actor)) { continue; }
            const FString Path = Actor->GetPathName();
            if (LevelKeys.Num() > 0)
            {
                const FString Key = RS::Thermal::MakeActorKeyNameSilent(Actor).ToString().ToLower();
                if (LevelKeys.Contains(Key)) { KeyedBy.FindOrAdd(Key).Add(Path); }
            }
            if (WrittenPaths.Contains(Path)) { continue; }
            bool bHasRsName = false;
            const FString Name = FRsActorNames::GetRsName(Actor, bHasRsName);
            if (!Name.IsEmpty()) { UnwrittenByName.FindOrAdd(Name.ToLower()).Add(Path); }
        }

        for (const FReported& R : Reported)
        {
            const FRsNameLedgerObject& O = Objects[R.Object];
            TSet<FString> Judged;                // each name of the object once (case ignored)
            for (const int32 e : R.Entries)
            {
                const FString& Name = O.Entries[e].Name;
                const FString Lower = Name.ToLower();
                bool bJudged = false;
                Judged.Add(Lower, &bJudged);
                if (bJudged) { continue; }
                if (const TArray<FString>* Others = UnwrittenByName.Find(Lower))
                {
                    ++SharedWithUnwrittenCount;
                    const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
                    Item->SetStringField(TEXT("name"), Name);
                    Item->SetStringField(TEXT("actor"), O.Path);
                    Item->SetArrayField(TEXT("others"), StringValues(*Others, MaxActorsListed));
                    Item->SetNumberField(TEXT("other_count"), Others->Num());
                    AddListed(SharedWithUnwritten, Item);
                }
                // A level's key names no actor: every live actor whose key it is reads that level
                // (RS::Thermal::MakeActorKeyName's NOTE), so each one other than this object is
                // a thermal actor of the name. By design one pair of actors gives two Warnings, A
                // beside B and B beside A, when both were written.
                // NOTE: known blind spot — a level left keyed by a name after its thermal actor was
                // renamed or destroyed is not said when no other live actor carries that key now.
                if (const TArray<FString>* Keyed = KeyedBy.Find(Lower))
                {
                    for (const FString& ThermalActor : *Keyed)
                    {
                        if (ThermalActor == O.Path) { continue; }
                        ++ThermalKeyCount;
                        const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
                        Item->SetStringField(TEXT("name"), Name);
                        Item->SetStringField(TEXT("actor"), O.Path);
                        Item->SetStringField(TEXT("thermal_actor"), ThermalActor);
                        AddListed(ThermalKey, Item);
                    }
                }
            }
        }
    }

    const TSharedRef<FJsonObject> Warnings = MakeShared<FJsonObject>();
    Warnings->SetArrayField(TEXT("shared_with_unwritten"), SharedWithUnwritten);
    Warnings->SetArrayField(TEXT("tracker_and_actor"), TrackerAndActor);
    Warnings->SetArrayField(TEXT("thermal_key"), ThermalKey);
    Warnings->SetArrayField(TEXT("renamed"), Renamed);

    const TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
    Report->SetStringField(TEXT("schema"), TEXT("2026-10-19.1"));
    Report->SetStringField(TEXT("world"), World ? World->GetPathName() : FString());
    Report->SetNumberField(TEXT("since_seq"), static_cast<double>(SinceSeq));
    Report->SetNumberField(TEXT("objects"), Reported.Num());
    Report->SetNumberField(TEXT("unnamed_count"), UnnamedCount);
    Report->SetArrayField(TEXT("unnamed"), Unnamed);
    Report->SetNumberField(TEXT("shared_count"), SharedCount);
    Report->SetArrayField(TEXT("shared"), Shared);
    Report->SetNumberField(TEXT("warning_count"), SharedWithUnwrittenCount + TrackerAndActorCount + ThermalKeyCount + RenamedCount);
    // Each list's full count (the lists are capped at MaxListed; warning_count is their sum).
    const TSharedRef<FJsonObject> WarningCounts = MakeShared<FJsonObject>();
    WarningCounts->SetNumberField(TEXT("shared_with_unwritten"), SharedWithUnwrittenCount);
    WarningCounts->SetNumberField(TEXT("tracker_and_actor"), TrackerAndActorCount);
    WarningCounts->SetNumberField(TEXT("thermal_key"), ThermalKeyCount);
    WarningCounts->SetNumberField(TEXT("renamed"), RenamedCount);
    Report->SetObjectField(TEXT("warning_counts"), WarningCounts);
    Report->SetObjectField(TEXT("warnings"), Warnings);
    Report->SetBoolField(TEXT("thermal_keys_judged"), Thermal != nullptr);
    return Report;
}

// ============================================================================
// The hand-off (choice 5)
// ============================================================================

namespace
{
    struct FEndedReports
    {
        FCriticalSection Lock;
        int32 Started = 0;
        int32 Ended = 0;
        /** The last MaxKept reports, oldest first: Kept[i] is the (Ended - Kept.Num() + 1 + i)-th. */
        TArray<TSharedRef<FJsonObject>> Kept;
    };

    FEndedReports& EndedReports()
    {
        static FEndedReports Reports;
        return Reports;
    }
}

void FRsNameReports::NoteWorldStarted()
{
    FEndedReports& R = EndedReports();
    FScopeLock Guard(&R.Lock);
    ++R.Started;
}

void FRsNameReports::NoteWorldEnded(const TSharedRef<FJsonObject>& Report)
{
    FEndedReports& R = EndedReports();
    FScopeLock Guard(&R.Lock);
    ++R.Ended;
    R.Kept.Add(Report);
    if (R.Kept.Num() > MaxKept)
    {
        R.Kept.RemoveAt(0);
    }
}

int32 FRsNameReports::GetWorldsStarted()
{
    FEndedReports& R = EndedReports();
    FScopeLock Guard(&R.Lock);
    return R.Started;
}

int32 FRsNameReports::GetWorldsEnded()
{
    FEndedReports& R = EndedReports();
    FScopeLock Guard(&R.Lock);
    return R.Ended;
}

FString FRsNameReports::EndedSince(int32 Since)
{
    int32 Started = 0, Ended = 0, Dropped = 0;
    TArray<TSharedRef<FJsonObject>> After;
    {
        FEndedReports& R = EndedReports();
        FScopeLock Guard(&R.Lock);
        Started = R.Started;
        Ended = R.Ended;
        const int32 From = FMath::Clamp(Since, 0, Ended);
        const int32 FirstKept = Ended - R.Kept.Num() + 1;
        Dropped = FMath::Max(0, FirstKept - 1 - From);
        for (int32 i = 0; i < R.Kept.Num(); ++i)
        {
            if (FirstKept + i > From) { After.Add(R.Kept[i]); }
        }
    }
    // A handed-off report is not changed again: it is read outside the lock.
    FJsonValues Reports;
    for (const TSharedRef<FJsonObject>& Report : After)
    {
        Reports.Add(MakeShared<FJsonValueObject>(Report));
    }
    const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetNumberField(TEXT("worlds_started"), Started);
    Root->SetNumberField(TEXT("worlds_ended"), Ended);
    Root->SetNumberField(TEXT("since"), Since);
    Root->SetNumberField(TEXT("dropped"), Dropped);
    Root->SetArrayField(TEXT("reports"), Reports);
    return RS::Json::Serialize(Root, RS::Json::EStyle::Condensed);
}
