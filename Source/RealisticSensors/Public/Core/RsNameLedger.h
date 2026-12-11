// ==========================================================================
// RealisticSensors Plugin - The ledger of actor names written (one per game world)
// ==========================================================================
// PURPOSE:
//   What every writer (FRsNameRegistry::NameForWriting) wrote, per object: by whom, in which session,
//   under which name, into which namespace. It lives as long as the world (owner, 2026-10-19). An object
//   is its PATH NAME (an actor of a streamed level that leaves and returns is the same object); "existed
//   at the same time" is [first write under a name, destroyed) on the ledger's sequence numbers; two
//   writes clash only in one namespace (owner, 2026-10-19, Q-C).
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "UObject/ObjectKey.h"
#include "Core/RsNameRegistry.h"

class AActor;
class FJsonObject;
class UWorld;

/** One (writer, owner, session, namespace, name) an object was written under. */
struct REALISTICSENSORS_API FRsNameLedgerEntry
{
    FString Name;
    ERsNameWriter Writer = ERsNameWriter::SensorHost;
    ERsNameOwner Owner = ERsNameOwner::Manual;
    uint64 SessionKey = 0;
    /** FRsNameWrite::Namespace, or "sink|<sink>" for a name-addressed sink's world-wide namespace. */
    FString Namespace;
    /** In a "sink|<sink>" namespace: how that sink spells the host (FRsNameSinkSpelling::SpelledHost),
     *  read at the entry's first write. Empty in any other namespace. */
    FString SpelledName;
    /** Who wrote it, for the texts: ISensorCaptureDriverOwner::GetCaptureDriverLogName ("SensorWorldSubsystem",
     *  "SensorController on <actor>"), or "a sensor no session holds". Read on the entry's first write. */
    FString By;
    /** The ledger's sequence number at this entry's first and latest write. */
    uint64 FirstSeq = 0;
    uint64 LastSeq = 0;
    /** FRsActorNameStanding::IsUnnamed / ProblemsText of the actor when this entry was created: was
     *  this name written while ONE usable RS_Name tag did not name the actor? Per entry, and kept:
     *  what was written under an internal name is in the data whatever the actor is named later. A
     *  repeat write does not re-read the tags (a name change makes a new entry, which does); a tag
     *  edit that leaves the written name as it was but takes away its one usable name (a second
     *  RS_Name) is marked by MarkUnnamedInSession. An entry made while the actor is still valid —
     *  its EndPlay's final records included — is judged afresh; one made after Destroy() marked it
     *  garbage takes the object's previous entry's standing (false for its first entry: nothing is
     *  judged off a garbage actor). */
    bool bUnnamed = false;
    FString Problems;
};

/** One object the ledger holds. */
struct REALISTICSENSORS_API FRsNameLedgerObject
{
    /** AActor::GetPathName at the first write: the object's identity. */
    FString Path;
    /** FRsActorNames::IsSpawnedAtRuntime at the first write. */
    bool bSpawned = false;
    /** Placed objects only: FRsActorNames::FindUnnameableReason, when it gives one. */
    FString UnnameableReason;
    /** Destroyed (the world's actor-destroyed handler, or first written while being destroyed):
     *  MAX_uint64 while it exists. A level's removal is not a destruction. A write to the destroyed
     *  actor's own key never clears it; a NEW key at the same path (a streamed level's return) does. */
    uint64 GoneSeq = MAX_uint64;
    TArray<FRsNameLedgerEntry> Entries;
};

class REALISTICSENSORS_API FRsNameLedger
{
public:
    /** A write, into Write.Namespace and into "sink|<sink>" for each of Write.AddressSinks. Fast path: a
     *  known FObjectKey and an existing entry — one map lookup and a short scan, no string built. A NEW
     *  entry runs OnNewEntry, then logs ONE Error the first time a name (case ignored) gets a second
     *  object whose entry clashes with it (EntriesClash: one name or spelling, one namespace, the
     *  objects' times overlap — other than a tracker beside a non-tracker, Q-A).
     *  @param Actor  The actor written; null does nothing (no entry, no sequence number).
     *  @param Name   The name written, recorded with its case.
     *  @param Write  The write: writer, owner, session key, namespace and name-addressed sinks. */
    void Note(const AActor* Actor, const FString& Name, const FRsNameWrite& Write);
    /** The actor was destroyed: its object is gone from now. Its FObjectKey STAYS mapped — its EndPlay,
     *  and its sensors' final records, run after the world's broadcast (choice 3).
     *  @param Actor  The actor; one the ledger holds no write of does nothing. */
    void NoteDestroyed(const AActor* Actor);
    /** FSensorCaptureDriver::BeginSession / EndSession (and its destructor, for a session still running)
     *  call these: one place, for every owner. NoteSessionEnded is the one call that may come from another
     *  thread (SessionsLock).
     *  @param SessionKey  The session's key (FSensorCaptureDriver::GetSessionKey); 0 does nothing. */
    void NoteSessionBegan(uint64 SessionKey);
    /** The session stopped running; its GetSessionBeganSeq is kept.
     *  @param SessionKey  The session's key; one not running does nothing. */
    void NoteSessionEnded(uint64 SessionKey);
    /** Is any session running in this ledger's world (begun and not ended), whichever owner's? A capture driver asks it
     *  before it notes its own session's begin: none running is half of a quiet start (RS ADR-0052 decision 12).
     *  @return true when at least one session is running. */
    bool HasRunningSession() const;

    /** The entry a RUNNING World or Controller session wrote LAST for the actor (the largest LastSeq:
     *  a name written again after another wins again), or null (S9).
     *  @param Actor  The actor; null gives null.
     *  @return The entry, a pointer into the ledger (good until the ledger next changes); null when
     *          no running World or Controller session holds an entry of the actor's object. */
    const FRsNameLedgerEntry* FindHeldEntry(const AActor* Actor) const;
    /** FindHeldEntry != null. OutName: the name it wrote.
     *  @param Actor    The actor; null gives false.
     *  @param OutName  When not null and true is returned, receives that entry's name (with its case);
     *                  otherwise left as it was.
     *  @return true when FindHeldEntry finds an entry. */
    bool IsHeldByRunningSession(const AActor* Actor, FString* OutName = nullptr) const;
    /** The LIVE actors (their FObjectKey resolves, valid, not being destroyed) whose object has an entry
     *  under Name (case ignored) written by a RUNNING session — PropertyTracker entries when bTrackers,
     *  every other writer's otherwise (WritersClash's two groups, Q-A). Walks ByObject: called when a
     *  not-held Warning is judged, never per capture.
     *  @param Name       The name, compared ignoring case.
     *  @param bTrackers  true for PropertyTracker entries; false for every other writer's.
     *  @param Out        Receives each such actor once; not emptied first, and an actor already in it
     *                    is not added again. */
    void FindHeldActors(const FString& Name, bool bTrackers, TArray<AActor*>& Out) const;
    /** Does the actor's object hold an entry with this session's key, by one of Writers?
     *  (NotifyActorMutated: "the world session's TrackedActors writes it" — Writers = TrackedActor,
     *  PropertyTracker.)
     *  @param Actor       The actor; null gives false.
     *  @param SessionKey  The session's key; 0 gives false. The session need not be running still.
     *  @param Writers     The writers looked for.
     *  @return true when an entry of the actor's object has SessionKey and one of Writers. */
    bool HoldsInSession(const AActor* Actor, uint64 SessionKey, TConstArrayView<ERsNameWriter> Writers) const;
    /** A tag edit took away the actor's ONE usable name while it keeps writing the name it wrote (a
     *  second RS_Name: the first still decides — a repeat write, no new entry): mark its entries of
     *  this session by Writers under Name (with case) as written unnamed, with Problems
     *  (USensorWorldSubsystem::NotifyActorMutated). An entry under another name (one the edit moved it
     *  away from) was written named and stays so. The report reads them from then on; nothing is logged.
     *  @param Actor       The actor; null, or one the ledger holds no write of, does nothing.
     *  @param SessionKey  The session's key; 0 does nothing.
     *  @param Writers     The writers whose entries are marked.
     *  @param Name        The name, compared with case.
     *  @param Problems    The text each marked entry's Problems is set to. */
    void MarkUnnamedInSession(const AActor* Actor, uint64 SessionKey, TConstArrayView<ERsNameWriter> Writers, const FString& Name,
        const FString& Problems);
    /** The names (lower case) written by a RUNNING session — PropertyTracker entries when bTrackers, every
     *  other writer's otherwise. Walks the objects once: the world session's start judges each of them
     *  for the actors that carry it and are not held (USensorWorldSubsystem::ReportNotHeldAtStart).
     *  @param bTrackers          true for PropertyTracker entries; false for every other writer's.
     *  @param OutLowerCaseNames  Receives the names, lower case; not emptied first. Entries of an object
     *                            the ledger has marked destroyed are skipped. */
    void CollectHeldNames(bool bTrackers, TSet<FString>& OutLowerCaseNames) const;

    /** Names under which two objects were written in one namespace while both existed (S7, Q-A, Q-C):
     *  one per namespace and name (case ignored) — or, in a name-addressed sink's namespace, per
     *  spelling. The report's `shared_count` (FRsNameReport::Build with no world, since 0).
     *  @return The number of groups — one per namespace and name, or spelling (the name or spelling
     *          lower-cased) — that hold at least one pair of clashing entries (EntriesClash), over
     *          the whole ledger. */
    int32 CountSharedNames() const;
    /** Has Note logged the clash Error for Name (case ignored) after the ledger's sequence number Seq?
     *  A marked level's session-start Warning leaves such a name to it when the Error was logged in
     *  its own session (USensorWorldSubsystem::AuditMarkedLevelActorNames, Seq = the session's
     *  GetSessionBeganSeq). The Error itself is once per name for the world's life.
     *  @param Name      The name, compared ignoring case.
     *  @param SinceSeq  The sequence number the Error must come after.
     *  @return true when Name's clash Error was logged at a sequence number above SinceSeq. */
    bool IsClashSaidSince(const FString& Name, uint64 SinceSeq) const
    {
        const uint64* Logged = ClashLogged.Find(Name.ToLower());
        return Logged && *Logged > SinceSeq;
    }

    /** Called on every NEW entry, after it is added, with the object and the entry. The world subsystem
     *  sets it (USensorWorldSubsystem::HandleNewNameEntry: the arrival and not-held Warnings, choice 9)
     *  and clears it before the ledger is reset. It must not write a name (no NameForWriting): the
     *  references it is given are into the ledger's arrays. */
    TFunction<void(const AActor*, const FRsNameLedgerObject&, const FRsNameLedgerEntry&)> OnNewEntry;

    /** The ledger's sequence number: one more for each Note of a non-null actor and each NoteDestroyed
     *  of an actor the ledger holds; 0 after Reset.
     *  @return The current sequence number. */
    uint64 GetSeq() const { return Seq; }
    /** The sequence number when SessionKey began (kept after it ends): its writes are the ones after it,
     *  so a session's replies report from it (Step 5). 0 if unknown — or if nothing was written before it
     *  began; "since 0" is the whole ledger, which is right in both cases.
     *  @param SessionKey  The session's key.
     *  @return The sequence number at its NoteSessionBegan; 0 when unknown. */
    uint64 GetSessionBeganSeq(uint64 SessionKey) const;
    /** Every object the ledger holds, in the order of their first write.
     *  @return The objects, a reference into the ledger. */
    const TArray<FRsNameLedgerObject>& GetObjects() const { return Objects; }
    /** How many writes built a path string (a new object, or a new FObjectKey of a returning one).
     *  @return That count, since the ledger was made or last Reset. */
    int32 GetSlowPathCount() const { return SlowPathCount; }
    /** Empty the ledger: its objects, sequence number, logged clashes and sessions (running or not).
     *  OnNewEntry is kept. */
    void Reset();

    /** Do two writers' names clash when two objects carry them? Trackers clash with trackers, all else
     *  with all else (owner's decision 2026-10-19, Q-A; the recorder's rule since 2026-10-13).
     *  @param A  One writer.
     *  @param B  The other.
     *  @return true when both or neither are PropertyTracker. */
    static bool WritersClash(ERsNameWriter A, ERsNameWriter B);
    /** Do two entries of two objects clash: one name (case ignored) — or, in a name-addressed sink's
     *  namespace, one spelling of the host by that sink (with case) —, clashing writers, one namespace,
     *  and the objects' times overlap (S7)?
     *  @param A   The first entry's object.
     *  @param EA  An entry of A.
     *  @param B   The second entry's object; that it is not A is the caller's to ensure.
     *  @param EB  An entry of B.
     *  @return true when the writers clash (WritersClash); the names are equal ignoring case, or the
     *          spellings are non-empty and equal with case; the namespaces are equal with case; and
     *          each entry was first written before the other's object was marked destroyed. */
    static bool EntriesClash(const FRsNameLedgerObject& A, const FRsNameLedgerEntry& EA,
                             const FRsNameLedgerObject& B, const FRsNameLedgerEntry& EB);

private:
    int32 FindOrAddObject(const AActor* Actor);
    void NoteIn(int32 Index, const AActor* Actor, const FString& Name, const FRsNameWrite& Write, const FString& Namespace,
        const FString& SpelledName);

    uint64 Seq = 0;
    TArray<FRsNameLedgerObject> Objects;
    TMap<FString, int32> ByPath;
    /** Every key ever written, a destroyed actor's included (choice 3). */
    TMap<FObjectKey, int32> ByObject;
    /** Names (lower case) whose clash Error was logged — once each — and the sequence number it was
     *  logged at. In a name-addressed sink's namespace the sink's spelling is a key too, as
     *  "sink|<sink>|<spelling, lower case>", so one spelling group logs one Error and a spelling is
     *  never taken for another sink's or for a name. */
    TMap<FString, uint64> ClashLogged;
    /** Guards RunningSessions only: NoteSessionEnded may come from a capture driver's destructor, which
     *  may run on the garbage collector's thread. Everything else is game thread only. */
    mutable FCriticalSection SessionsLock;
    TSet<uint64> RunningSessions;
    TMap<uint64, uint64> SessionBeganSeq;
    int32 SlowPathCount = 0;
};

/** A world's actor-name report (S7, S8, S10): built from its ledger, once per call. ONE shape for the
 *  RPC replies and the hand-off at the world's end (FRsNameReports). */
struct REALISTICSENSORS_API FRsNameReport
{
    /** How many entries each list holds (every count is the full count). */
    static constexpr int32 MaxListed = 64;
    /** How many actors one entry of `shared` or `shared_with_unwritten` names (its count is full). */
    static constexpr int32 MaxActorsListed = 16;

    /** SinceSeq: only objects with an entry written after it are reported (`objects`, `unnamed`,
     *  the Warnings that need the world); a session's replies pass GetSessionBeganSeq of that
     *  session, the world-end hand-off passes 0. Clashes (`shared`, `tracker_and_actor`) pair every
     *  entry written after it against ALL entries of other objects, whenever written — an object
     *  written before SinceSeq is in `shared[].actors` once a later entry clashes with it, as the
     *  live Error said it then — and `renamed` says an object with an entry after it under a name
     *  another of its entries (any time) differs from. World: the live world,
     *  for the Warnings that need its other actors and thermal levels; null skips them (and says so:
     *  `thermal_keys_judged` false). Logs nothing: other actors' names are read silently
     *  (FRsActorNames::GetRsName). Game thread.
     *  @param Ledger    The ledger reported.
     *  @param World     The live world, or null (see above).
     *  @param SinceSeq  The ledger sequence number reported from; 0 reports the whole ledger.
     *  @return The report: `schema`, `world` (its path name; empty with no world), `since_seq`,
     *          `objects` (how many objects are reported), `unnamed_count`, `unnamed`, `shared_count`,
     *          `shared`, `warning_count`, `warning_counts`, `warnings` and `thermal_keys_judged`. */
    static TSharedRef<FJsonObject> Build(const FRsNameLedger& Ledger, const UWorld* World, uint64 SinceSeq);
};

/** Reports of worlds that ended in this process (render_api reads them after the play world is gone).
 *  Process-wide; written on the game thread, read from any thread (one lock). */
class REALISTICSENSORS_API FRsNameReports
{
public:
    static constexpr int32 MaxKept = 16;
    /** A game world's name ledger began (USensorWorldSubsystem::Initialize). */
    static void NoteWorldStarted();
    /** A game world's report was handed off: kept as the newest; past MaxKept the oldest is dropped.
     *  @param Report  The world's report (FRsNameReport::Build); kept by reference, not copied. */
    static void NoteWorldEnded(const TSharedRef<FJsonObject>& Report);
    /** How many game worlds have begun / handed a report off in this process. Only grow.
     *  @return The number of NoteWorldStarted calls in this process. */
    static int32 GetWorldsStarted();
    /** As GetWorldsStarted, for the reports handed off.
     *  @return The number of NoteWorldEnded calls in this process. */
    static int32 GetWorldsEnded();
    /** {"worlds_started": S, "worlds_ended": N, "since": Since, "dropped": D, "reports": [ … ]}: the
     *  reports of the worlds that ended after the Since-th; D of them are no longer kept (a reader must
     *  not call that clean).
     *  @param Since  How many ended worlds the reader has seen already (an earlier `worlds_ended`);
     *                clamped to 0..worlds_ended to choose the reports, and written to `since` as given.
     *  @return That object as condensed JSON text, its `reports` oldest first. */
    static FString EndedSince(int32 Since);
};
