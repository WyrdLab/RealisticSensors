// ==========================================================================
// RealisticSensors Plugin - The registry of actor-name WRITERS (RS ADR-0024, the writers table)
// ==========================================================================
//
// PURPOSE:
//   An actor's name reaches a recording's data through ONE call, NameForWriting, which returns the
//   export name AND records "writer W of owner O wrote actor A under name N, in namespace S" in the
//   world's ledger (FRsNameLedger, Core/RsNameLedger.h). Anything that only needs the name to FIND an
//   actor, or to log it, asks NameForLookup, which records nothing (or, to judge OTHER actors' names
//   without spending their bad-tag Error, the silent FRsActorNames::GetRsName — the same rule). Their
//   callers are listed, each with a reason, in the test RealisticSensors.Names.Guard.LookupCallersAreListed
//   — a new caller fails it until it is added on purpose.
//
//   "Data" is what a recording outputs: files, ROS messages, anything through the output sinks.
//   Script (RPC) replies are lookups, not data: the RPC's actor_id / sensor_id and get_thermal_inputs'
//   rs_name are outside this registry, and so are thermal level keys (RS::Thermal::MakeActorKeyName),
//   which still count for the shared-name Warnings.
//
//   The writers are ERsNameWriter: ONE list. ADR-0024's writers table and the wire schema's
//   actor_names_report unnamed[].writers enum (Schema/rs_api.schema.json) name the same set, and the
//   test RealisticSensors.Names.Guard.AdrTableNamesEveryWriter fails if either does not.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"

class AActor;
class UObject;
class UWorld;
class ISensorCaptureDriverOwner;
struct FSensorCaptureDriver;
class FRsNameLedger;
class USemanticSegmentationSensor;
class UThermalSensor;

/** Every output that writes an actor's name into a recording's data. Keep ADR-0024's table and the schema's writers enum in step. */
enum class ERsNameWriter : uint8
{
    /** A sensor's host folder (`<session>/<host>/<sensor>/`) and every record's HostName, which a
     *  name-addressed sink uses (ROS topic `/rs/<host>/<sensor>/…`, frame_id). One writer: the record
     *  takes the name the folder was written under (the capture driver's cache). */
    SensorHost,
    /** TrackedActors `actors[].name`. */
    TrackedActor,
    /** TrackedActors `properties.<key>`: a property tracker's name. */
    PropertyTracker,
    /** instance_map.json `actors[].actor_name`. */
    SegmentationInstance,
    /** sensor_config.json `stencil_allocations[].actor_name` (a Stencil-mode thermal sensor). */
    ThermalStencil,
    Count
};

/** Who wrote: a world recording session, a Sensor Controller's (Group) session, or a Manual sensor. */
enum class ERsNameOwner : uint8
{
    World,
    Controller,
    Manual,
};

/** A name-addressed sink a SensorHost write reaches, and how that sink spells the host. */
struct REALISTICSENSORS_API FRsNameSinkSpelling
{
    FName Sink;
    /** ISensorSink::GetExportNameAddress of the host with one fixed sensor name: two hosts the sink
     *  spells alike ("Drone-1", "Drone_1" as one topic token) give one spelling. Compared with case,
     *  as FSensorExportClaims::AddressKey compares addresses. */
    FString SpelledHost;
};

/** One write: which writer, whose, in which session, and where the name lands. */
struct REALISTICSENSORS_API FRsNameWrite
{
    ERsNameWriter Writer = ERsNameWriter::SensorHost;
    ERsNameOwner Owner = ERsNameOwner::Manual;
    /** FSensorCaptureDriver::GetSessionKey of the writing session: process-unique; 0 when no session
     *  holds the writer (a Manual sensor; a World or Group sensor between sessions). A RUNNING
     *  session's key locks the actor's name (FRsNameLedger::IsHeldByRunningSession). */
    uint64 SessionKey = 0;
    /** Where the name lands (owner's decision 2026-10-19, Q-C): FSensorExportClaims::FolderKey of the
     *  writing session's root (World, Controller: FSensorCaptureDriver::GetNameNamespace) or of a
     *  sensor's own export base path (a write no running session holds). Two writes clash only in
     *  one namespace. */
    FString Namespace;
    /** SensorHost writes of a session only: the name-addressed sinks in the sensor's list (a non-empty
     *  ISensorSink::GetExportNameAddress), each a world-wide namespace "sink|<sink>" of its own — the
     *  line FSensorExportClaims draws (ADR-0039). In such a namespace names are compared as the sink
     *  spells them (FRsNameLedger::EntriesClash). */
    TArray<FRsNameSinkSpelling, TInlineAllocator<2>> AddressSinks;
    /** The driver's owner, for the ledger's texts (GetCaptureDriverLogName, read on a NEW entry only):
     *  set by WriteBy (an idle driver's too); null for a WriteBySensor write no running session
     *  holds. Never stored. */
    const ISensorCaptureDriverOwner* By = nullptr;
};

/** The sensors of a level, as the writers' predictions read them (the audit gathers them once). */
struct REALISTICSENSORS_API FRsWorldSensors
{
    TArray<const USemanticSegmentationSensor*> Segmentation;
    TArray<const UThermalSensor*> Thermal;

    /** Every segmentation and thermal sensor component of the given actors.
     *  @param WorldActors  The actors to search; null and invalid (IsValid) ones are skipped.
     *  @return Their segmentation sensors and their thermal sensors, grouped by actor in the order of
     *          WorldActors. */
    static FRsWorldSensors Gather(const TArray<AActor*>& WorldActors);
};

/** Where one predicted write lands (FRsNameRegistry::PredictNamespaces, per writer). */
struct REALISTICSENSORS_API FRsPredictedNamespace
{
    /** As FRsNameWrite::Namespace, or "sink|<sink>", or FRsNameRegistry::WorldSessionNamespace. */
    FString Namespace;
    /** In a "sink|<sink>" namespace: how that sink spells the host (FRsNameSinkSpelling::SpelledHost,
     *  read with FRsNameRegistry::HostSpellingProbeSensor); empty elsewhere. */
    FString SpelledHost;
};

class REALISTICSENSORS_API FRsNameRegistry
{
public:
    /** The name Write.Writer writes Actor under, recorded in Actor's world's ledger (none outside a
     *  game world). Its usable RS_Name, else its internal FName, path-sanitized (owner's decision
     *  2026-09-25). A null actor: "Unknown", nothing recorded — callers with a null host do not call
     *  it. Game thread only.
     *  @param Actor  The actor whose name is written; null gives "Unknown".
     *  @param Write  Who writes it, whose, in which session and namespace: what the ledger records.
     *  @return The export name (NameForLookup's). */
    static FString NameForWriting(const AActor* Actor, const FRsNameWrite& Write);

    /** The same name, recorded nowhere: to find, match, claim or log. It logs a refused tag: an
     *  unsafe RS_Name logs ONE Error per actor, a malformed one ONE Warning
     *  (FSensorExportUtils::GetRsActorName). Callers are listed in
     *  RealisticSensors.Names.Guard.LookupCallersAreListed. Game thread only.
     *  @param Actor  The actor; null gives "Unknown".
     *  @return Its usable RS_Name, else its internal FName, path-sanitized. */
    static FString NameForLookup(const AActor* Actor);

    /** A write by a driver's session: the kind from Owner (ISensorCaptureDriverOwner::GetNameOwner),
     *  key and namespace from Driver (0 and its last root when no session runs).
     *  @param Writer  The writer.
     *  @param Driver  The capture driver: its GetSessionKey (0 when no session runs) and its
     *                 GetNameNamespace (the current or last session root's key; empty before the first).
     *  @param Owner   The driver's owner: the write's Owner kind, and its By.
     *  @return The write, with no AddressSinks. */
    static FRsNameWrite WriteBy(ERsNameWriter Writer, const FSensorCaptureDriver& Driver,
        const ISensorCaptureDriverOwner& Owner);

    /** A write by a sensor: WriteBy its driver when a RUNNING session of that driver holds it
     *  (FSensorInterfaceUtils::FindCaptureDriver and its OutOwner; HoldsInRunningSession); otherwise
     *  key 0 in the sensor's own namespace (its export base path), the kind of the owner its mode
     *  names, Manual when there is none. A null sensor: Manual, key 0, no namespace.
     *  @param Writer        The writer.
     *  @param SensorObject  The sensor; one without the native ISensorInterface is taken as a null one.
     *  @return The write, with no AddressSinks; its By is set only when a running session holds the
     *          sensor. */
    static FRsNameWrite WriteBySensor(ERsNameWriter Writer, const UObject* SensorObject);

    /** The writer's and the owner's names in JSON and in ADR-0024's table: "sensor_host",
     *  "tracked_actor", "property_tracker", "segmentation_instance", "thermal_stencil"; "world",
     *  "controller", "manual".
     *  @param Writer  The writer.
     *  @return Its key; "unknown" for a value that is none of the five writers. */
    static const TCHAR* WriterKey(ERsNameWriter Writer);
    /** The owner's key, as WriterKey says.
     *  @param Owner  The owner.
     *  @return "world", "controller", or "manual" (also for a value that is none of the three). */
    static const TCHAR* OwnerKey(ERsNameOwner Owner);

    /** The world's ledger; null outside a game world.
     *  @param World  The world.
     *  @return Its USensorWorldSubsystem's ledger; null for a null or non-game world, or one without
     *          that subsystem. */
    static FRsNameLedger* LedgerOf(const UWorld* World);

    /** MIGHT Writer write Actor's name (owner's decision 2026-10-19, Q-B: the audit's SCOPE — what the
     *  tagger stamps)? A sensor of the level by its own settings, OR the actor-alone default routes,
     *  because sensors are often added at play: RS_Track; a property tracker, excluded or not; a sensor
     *  component; a tag of the world's label prefix; the default thermal prefix on a mesh.
     *  Asked in the editor world by the audit; never by a writer.
     *  Tests: RealisticSensors.Names.Predict.EachWriter, .AuditScopeIsMightWrite.
     *  @param Writer   The writer.
     *  @param Actor    The actor; null gives false.
     *  @param Sensors  The level's segmentation and thermal sensors (FRsWorldSensors::Gather).
     *  @return true when Writer might write Actor's name; false for a value that is none of the five
     *          writers. */
    static bool MightWrite(ERsNameWriter Writer, const AActor* Actor, const FRsWorldSensors& Sensors);
    /** WILL Writer write Actor's name (Q-B: the audit's REFUSAL — a row's problems, the `shared`
     *  count)? Only by what the level holds, with its own settings, and only a DRIVEN sensor writes
     *  (World, Manual, or Group with a controller the level holds — section 0: "not driven: no
     *  predicted write"): a driven sensor component (SensorHost); RS_Track with the recorder's
     *  bExportActorMetadata; a tracker not excluded from capture; a driven level segmentation sensor
     *  with bEnableInstanceOutput that labels it; a driven level Stencil-mode thermal sensor with
     *  bExportConfigMetadata that allocates a stencil for it. The recorder: in a GAME world the
     *  world's USensorWorldSubsystem (a session-start audit, a packaged Check), in an editor world
     *  its class default. For every writer, WillWrite holds exactly when PredictNamespaces (per
     *  writer) gives a namespace.
     *  Tests: RealisticSensors.Names.Predict.EachWriter, .AuditScopeIsMightWrite.
     *  @param Writer   The writer.
     *  @param Actor    The actor; null gives false.
     *  @param Sensors  The level's segmentation and thermal sensors (FRsWorldSensors::Gather).
     *  @return true when Writer will write Actor's name; false for a value that is none of the five
     *          writers. */
    static bool WillWrite(ERsNameWriter Writer, const AActor* Actor, const FRsWorldSensors& Sensors);
    /** Any writer. MightAnyWrite: the audit's `exported` scope. WillAnyWrite: what it refuses.
     *  @param Actor    The actor; null gives false.
     *  @param Sensors  The level's segmentation and thermal sensors (FRsWorldSensors::Gather).
     *  @return true when MightWrite holds for at least one writer. */
    static bool MightAnyWrite(const AActor* Actor, const FRsWorldSensors& Sensors);
    /** WillWrite of any writer: what the audit refuses.
     *  @param Actor    The actor; null gives false.
     *  @param Sensors  The level's segmentation and thermal sensors (FRsWorldSensors::Gather).
     *  @return true when WillWrite holds for at least one writer. */
    static bool WillAnyWrite(const AActor* Actor, const FRsWorldSensors& Sensors);

    /** The namespaces Actor's WILL-writes land in, as the level shows them (Q-C, both judges — the end
     *  of the render records each write in the namespace of the sensor or session that writes it, and
     *  this predicts exactly that). A write by a level SENSOR goes in THAT sensor's namespace:
     *   - SensorHost, one per sensor component of Actor; SegmentationInstance / ThermalStencil, one per
     *     level sensor of Sensors that would write Actor (WillWrite's test, sensor by sensor);
     *   - that sensor in World mode → WorldSessionNamespace, plus, for a SensorHost write, "sink|<sink>"
     *     for each sink of the recorder's Sinks (in a game world the world's USensorWorldSubsystem, in
     *     an editor world its class default) that gives the sensor a non-empty
     *     ISensorSink::GetExportNameAddress (as the join write records the world session's
     *     name-addressed sinks);
     *   - in Group mode → FSensorExportClaims::FolderKey of its target controller's resolved OutputPath
     *     (FSensorInterfaceUtils::GetTargetController — the controller it would register with — then
     *     ResolveOutputPath(Controller->OutputPath): the key that controller's driver computes from the
     *     same root at BeginSession), plus, for a SensorHost write, "sink|<sink>" for each sink of that
     *     controller's Sinks that gives the sensor a non-empty ISensorSink::GetExportNameAddress;
     *   - in Manual mode → FolderKey of its own GetExportBasePath.
     *  RULE: a Group sensor whose controller the level does not hold is not driven — it writes nothing,
     *  and adds no predicted write and no namespace.
     *  Everything else — RS_Track, a property tracker (both the world session's TrackedActors) — →
     *  WorldSessionNamespace. A route only MIGHT write (an actor-alone route, a sensor whose settings
     *  write nothing, an undriven sensor) gives NO namespace: it is not refused (Q-B). Unique, sorted.
     *  NOTE: where the two judges can still differ — only by what the level does not show before play: the
     *  world session's sink list set at play (start_recording's `sinks`) instead of the recorder's; a controller's OutputPath or Sinks changed at play; the world session's ROOT, which
     *  the audit names WorldSessionNamespace while the end of the render records each session's own root
     *  (sequential sessions: Finding B, with the owner); and sensors added at play (might-only, not
     *  refused). For what the level holds, the audit predicts the namespace the end records.
     *  Test: RealisticSensors.Names.Audit.GroupCopiesUnderOwnRootsAreNotShared.
     *  @param Actor    The actor; null gives none.
     *  @param Sensors  The level's segmentation and thermal sensors (FRsWorldSensors::Gather).
     *  @param Out      Emptied, then receives the namespaces of every writer's will-writes, each once,
     *                  in ascending order. */
    static void PredictNamespaces(const AActor* Actor, const FRsWorldSensors& Sensors, TArray<FString>& Out);
    /** The same, of ONE writer's will-writes, each with the host as a name-addressed sink spells it:
     *  what the audit's `shared` count pairs by FRsNameLedger::WritersClash (trackers with trackers,
     *  all else with all else) — in a sink's namespace by name OR by that spelling, as the ledger
     *  (FRsNameLedger::EntriesClash). Unique by namespace, sorted; empty when Writer WILL not write
     *  Actor. Test: RealisticSensors.Names.Audit.SinkSpellingIsOneName.
     *  @param Writer   The writer.
     *  @param Actor    The actor; null gives none.
     *  @param Sensors  The level's segmentation and thermal sensors (FRsWorldSensors::Gather).
     *  @param Out      Emptied, then receives one entry per namespace (the spelling of the first write
     *                  found in it), in ascending order of namespace. */
    static void PredictNamespaces(ERsNameWriter Writer, const AActor* Actor, const FRsWorldSensors& Sensors,
        TArray<FRsPredictedNamespace>& Out);
    /** The world session's namespace as the audit names it: its root is not known before play.
     *  @return "world-session". */
    static const TCHAR* WorldSessionNamespace() { return TEXT("world-session"); }
    /** The ONE sensor name a name-addressed sink is asked to address a host with when only the host's
     *  spelling matters (FRsNameSinkSpelling::SpelledHost): the capture driver's join write and the
     *  audit's prediction read it here, so the two judges compare one spelling.
     *  @return "Sensor". */
    static const TCHAR* HostSpellingProbeSensor() { return TEXT("Sensor"); }

private:
    /** The same write, of a name the writer already read through NameForLookup and keeps: Name is
     *  recorded as written, no tag is read again. Returns Name. The one caller: a session's host
     *  write at the join (FSensorCaptureDriver::NoteHostWritten), of the name the session admitted the
     *  sensor under (FindHostName) — the name its folder and every record of the session carry. */
    static FString NameForWriting(const AActor* Actor, const FRsNameWrite& Write, const FString& Name);
    friend struct FSensorCaptureDriver;
};
