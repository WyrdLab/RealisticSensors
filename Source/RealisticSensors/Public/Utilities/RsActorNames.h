// ==========================================================================
// RealisticSensors Plugin - Actor names: the audit, the stamp, the level mark
// ==========================================================================
//
// PURPOSE:
//   An actor's name in every output (RS ADR-0024's writers table) is
//   FRsNameRegistry::NameForWriting's: its RS_Name tag value, else its internal FName — never the
//   editor label, which does not exist outside an editor build (RS ADR-0024). So a hand-built level whose actors carry no RS_Name exports as
//   `StaticMeshActor_4`. The cure the ADR designed is a tag stamped at AUTHORING time and saved
//   with the level: `RS_Name:<label>`. This file is the per-level utility the ADR named: it says
//   which actors of a level are not named that way (the audit), stamps them (the plan, applied in
//   the editor), and lets a level DECLARE that it is named that way (the level mark), which the
//   world recorder then checks by itself at every session start.
//
//   ONE rules code. The console commands (rs.ActorNames.Check / .Preview / .Tag / .Unmark), the
//   Blueprint and Python functions (URsActorNameLibrary), the session-start audit
//   (USensorWorldSubsystem::StartRecording) and the command line (`-run=RsActorNames`,
//   Utilities/RsActorNamesCommandlet.h: preview and check only) all call
//   FRsActorNames::AuditActors / TagWorld / UnmarkWorld / SetRsName / GetRsName. AuditWorld hands
//   AuditActors the actors a world has LOADED; the command line hands it a level as it is on disk,
//   whole. FRsActorNames::JudgeActor is the audit's rules for a row, asked of one actor alone (what
//   the world's name ledger records of an actor it is written under).
//   An audit judges the actors that EXIST when it is asked, in the world it is asked in. The
//   actors a level creates while it plays are in no audit made before play, and a placed actor
//   can be named in the editor world and not in the play world (the child actor of a placed
//   parent: FindUnnameableReason). What the outputs WROTE is the world's ledger and its report
//   (Core/RsNameLedger.h: FRsNameReport — the recording replies' `actor_names`, and every ended
//   world's report through FRsNameReports for a caller that outlives the world).
//   There is ONE tagging function, TagWorld, on an editor world. Tagging WITHOUT the editor
//   window is an editor Python script that calls the library in a headless editor and saves
//   through the editor's own save: Content/Python/tag_actor_names.py.
//
//   The audit changes nothing and logs nothing. Here the label is read only in an editor build,
//   to propose or verify a tag value. It reaches no output file or record; the RPC fields it
//   reaches are this tool's own report and find_actors' `label` (a result field, and the `label` /
//   `label_contains` filters, refused outside the editor) — an editor-only lookup aid, outside
//   the registry of writers (owner, 2026-10-19, S11).
//
// THE JSON (FRsActorNameAudit::ToJson — what AuditActorNames / TagActorNames return):
//   {
//     "verdict":           "clean" | "problems" | "incomplete" | "refused". incomplete: no row
//                          carries a problem, but part of the level is not loaded (not_loaded).
//                          A row that is `play_world_only`, `play_time_only_route` or
//                          `shared_with_unexported` is not a problem (below): a level whose only
//                          rows are such is "clean"
//     "error":             why the audit was refused (unknown scope, a class no actor has, no
//                          world, ...); "" otherwise
//     "scope":             "exported" | "all" | "selection" | "class:<ClassName>". On a refused
//                          audit: the scope argument as it was given ("" when none was)
//     "scope_source":      "argument" | "level_mark" | "default"
//     "level_mark":        the value of the level's RS_ActorNames tag as written; "" when the
//                          level carries none
//     "restamp":           bool, as asked
//     "stale_allowed":     bool, as asked: `stale` alone does not make the verdict "problems"
//     "labels":            bool: this is an editor build, so rows carry label / wanted and `stale`
//                          is judged
//     "planned":           bool: a plan was computed — an editor build and not a game world, the
//                          one place a plan can be applied. false: every row's plan is "none"
//     "game_world":        bool: the audited world is a game world (PIE, a game, a packaged build)
//     "actors_in_world":   every actor of the world: the set names are compared across
//     "actors_spawned":    game world only: actors of the world that were spawned at runtime
//     "actors_in_scope":   rows.length
//     "not_loaded":        not_loaded_sublevels + not_loaded_actors + dropped_sublevels.length.
//                          Above 0 the verdict is never "clean" and a Tag is refused: a name
//                          cannot be compared against an actor that is not in memory. Counted in
//                          an EDITOR session only; always 0 in a game world (not counted there)
//                          and in the command line's audit (which loads everything, and ends
//                          with exit 2 on a dropped sublevel)
//     "not_loaded_sublevels": streaming sublevels of the world that have no loaded level
//     "not_loaded_actors": a partitioned (World Partition) level: actors that are on disk, that
//                          the editor would load for a user who loads everything, and that are
//                          not loaded in this editor session — outside the loaded regions, or in
//                          a data layer that is not loaded in the editor. Not counted: runtime-
//                          only actors (built HLOD actors)
//     "dropped_sublevels": package names of the streaming sublevels the level — or one of its
//                          loaded sublevels — lists whose map file was not on disk when the
//                          level was opened: the editor dropped them at load, and a save would
//                          write the level without them
//     "levels":            an EDITOR session only: [ { "package", "file", "built_data" } ], the
//                          maps whose files hold the actors that were compared — the persistent
//                          level and every loaded streaming sublevel, hidden ones included; not
//                          the levels of level instances. `file` is absolute; "" for a map never
//                          saved. `built_data`: the package the map's built data lives in when
//                          that is a package of its own; "" otherwise
//     "judged_at_end":     always "sensors that exist only during play are judged at the end of the
//                          render": the audit sees the level's sensors, not what play adds (S6)
//     "counts":            { "untagged", "refused", "multi", "shared", "unnameable", "stale",
//                          "play_world_only", "shared_with_unexported" } rows carrying each (a row
//                          can carry several). `unnameable` is information: it is not a problem by
//                          itself; `play_world_only` and `shared_with_unexported` count the rows
//                          that are. NOTE: `untagged` counts a play_world_only row too (its problem
//                          is untagged, it is just not the level's), and a play_time_only_route row
//                          (not counted here: rows[].play_time_only_route), so a "clean" verdict can
//                          show untagged > 0
//     "plan_counts":       { "stamp", "blocked", "none" }   — they sum to actors_in_scope
//     "rows": [ {
//         "path":            object path name (tells two sublevels' actors apart)
//         "name":            internal FName
//         "class":           GetClass()->GetName()
//         "export_name":     the name every output uses: exactly FRsNameRegistry::NameForLookup
//         "rs_names":        the value of each tag that carries the RS_Name key, in tag order
//                            ("" for one that does not parse or parses empty)
//         "spawned":         bool, game world only: spawned at runtime, not placed in a level.
//                            Never planned, never `stale`, never `unnameable`. A spawned actor
//                            is a row only when a writer might write it, whatever the scope
//         "label":           editor builds only: the Outliner label ("" on a spawned row)
//         "wanted":          editor builds only: the label, path-sanitized — what a stamp writes
//         "problems":        any of "untagged", "refused", "multi", "shared", "stale". NOT
//                            `shared_with_unexported`: that one is not a problem. `shared`: its
//                            actor and another under its name are WILL-written in one namespace by
//                            writers that clash (FRsActorNameRow::bShared)
//         "unnameable":      bool: no saved tag can name it; never planned, `stale` not judged
//         "unnameable_reason": why; "" otherwise
//         "play_world_only": bool: a child actor, not in a game world, not `shared` or `stale`,
//                            whose only problems are untagged / refused / multi — named in the
//                            play world or not at all, whatever sensors the level holds: every
//                            output is judged at the end of the render (S6), not by this audit; it
//                            does not make the verdict "problems" (FRsActorNameRow::IsPlayWorldOnly)
//         "play_time_only_route": bool: a writer MIGHT write it (it is in the `exported` scope, and
//                            the tagger stamps a nameable one) but no writer of the audited level
//                            WILL — an actor-alone route, a level sensor whose settings write
//                            nothing, the host of a Group sensor whose controller the level does not
//                            hold, an RS_Track actor while the recorder's bExportActorMetadata is
//                            off: only what play adds writes it, and the end of the render judges
//                            that. Not a problem; counts toward no `shared`
//                            (FRsActorNameRow::bPlayTimeOnlyRoute)
//         "shared_with_unexported": bool: its export name is another actor's too, and no two
//                            actors under it are written in one namespace by writers that clash
//                            (bShared's test): the records of one namespace carry the name once,
//                            so the data is correct, but a by-name lookup is ambiguous. Not a
//                            problem (FRsActorNameRow::bSharedWithUnexported)
//         "shared_with":     the first 16 other actors of the WORLD exported under this name (and
//                            one of another name a name-addressed sink spells alike, `shared`)
//                            (any actor: a property tracker named like an actor shares with it),
//                            for a `shared` row and a `shared_with_unexported` one alike
//         "shared_with_count": how many there are
//         "plan":            "stamp" | "blocked" | "none"
//         "stamp_value":     plan stamp: the value (== wanted)
//         "blocked_reason":  plan blocked: why
//     } ]
//   }
//   TagActorNames adds:
//     "refused":           why nothing was applied ("" when the plan was applied)
//     "tagged":            actors whose tags were rewritten
//     "mark_written":      bool: THIS call wrote the level mark (scope "exported" only, and only
//                          when the level did not carry exactly that mark already)
//     "packages_touched":  the packages to SAVE: the level's, and each actor file's
//     "built_data":        [ { "map", "package" } ]: for each touched MAP whose level keeps its
//                          built data in a package of its own, that package. The editor's map
//                          save writes it with the map whether it changed or not. Empty when no
//                          touched map has one. (UnmarkLevel's JSON carries it too.)
//
// RELATED FILES:
//   - Core/RsNameRegistry.h: the naming rule's two doors (NameForWriting, NameForLookup)
//   - Core/SensorExportUtils.h: the tag reads it decides by (ReadRsNameTags, ParseRsTag)
//   - Utilities/RsActorNameLibrary.h: the Blueprint / Python surface
//   - Core/RsNameLedger.h: what the outputs wrote (the ledger, the report)
//   - Control/SensorWorldSubsystem.h: the live Warnings and the session-start audit
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtrTemplates.h"

class AActor;
class FJsonObject;
class UWorld;
class USensorWorldSubsystem;
struct FRsNameLedgerEntry;

/** Which actors of a world an audit is about. */
enum class ERsActorNameScopeKind : uint8
{
    /** The actors a writer MIGHT write (FRsNameRegistry::MightAnyWrite, owner's decision
     *  2026-10-19, Q-B): a sensor's host, an RS_Track actor, a property tracker, an actor a
     *  segmentation sensor labels (a tag of its world's label prefix, RS ADR-0051), and an actor with a mesh that carries
     *  a thermal tag (the default RS_Thermal prefix whatever the world holds, or the ThermalTagPrefix
     *  of a Stencil-mode thermal sensor of the audited world: sensor_config.json
     *  stencil_allocations). The actor-alone half is MightAnyWrite(Actor, FRsWorldSensors()); the
     *  prefixes only a sensor names are asked of the audited world's sensors, so a sensor that
     *  exists only at play time is not seen (owner's decision 2026-10-14, RS ADR-0024 sixth
     *  addition). The default, and the one scope a level mark declares. */
    Exported,
    /** The actors the Outliner lists (the engine's FActorEditorUtils::IsActorDisplayable, whatever
     *  the visibility of their level): not the WorldSettings, the builder brush or the landscape
     *  gizmo. Editor builds only. */
    All,
    /** The actors selected in the editor (UObject::IsSelected). Editor builds only. */
    Selection,
    /** The actors whose class name is exactly ClassName (GetClass()->GetName()). */
    Class,
};

/** A scope as text: "exported" | "all" | "selection" | "class:<ClassName>". */
struct REALISTICSENSORS_API FRsActorNameScope
{
    ERsActorNameScopeKind Kind = ERsActorNameScopeKind::Exported;

    /** Kind Class only. Compared exactly, case included. */
    FString ClassName;

    /** The text form above: what the JSON's `scope` says.
     *  @return "exported" | "all" | "selection" | "class:<ClassName>" (ClassName as stored); any
     *          other Kind reads "exported". */
    FString ToString() const;

    /** Text -> scope. The keyword is matched without case; a class name is kept as written.
     *  False for anything else — an unknown scope is refused, never guessed.
     *  @param Text      The scope text, trimmed first; `class:` is matched without case too, and
     *                   the class name after it is trimmed.
     *  @param OutScope  Receives the scope on true; untouched on false.
     *  @return true for a keyword or a `class:` with a non-empty name; false otherwise. */
    static bool Parse(const FString& Text, FRsActorNameScope& OutScope);
};

/** Where an audit's scope came from. */
enum class ERsActorNameScopeSource : uint8
{
    /** The caller named it. */
    Argument,
    /** The level's mark (RS_ActorNames=exported on its WorldSettings). */
    LevelMark,
    /** Neither: "exported". */
    Default,
};

/** What a Tag would do to one actor. */
enum class ERsActorNamePlan : uint8
{
    None,
    /** Its tags are rebuilt to exactly one `RS_Name:<StampValue>`. */
    Stamp,
    /** It would be stamped, but must not be: the value would then name two actors, or would not
     *  read back as written. Left as it is. */
    Blocked,
};

/** One in-scope actor of an audit. The problems are independent: an actor can carry several. */
struct REALISTICSENSORS_API FRsActorNameRow
{
    TWeakObjectPtr<AActor> Actor;
    FString Path;
    FString Name;
    FString ClassName;

    /** Exactly FRsNameRegistry::NameForLookup. */
    FString ExportName;

    /** FRsNameTags::Values: one entry per tag that carries the RS_Name key, in tag order. */
    TArray<FString> RsNames;

    /** Game world only: spawned at runtime, not placed in a level. No level's saved tags name it
     *  and no level declared its name: never planned, never `stale`, never `unnameable`. */
    bool bSpawned = false;

    /** PROBLEM: no tag carries the RS_Name key. */
    bool bUntagged = false;
    /** PROBLEM: a tag is there and the plugin does not use it (unsafe value, or it does not parse). */
    bool bRefused = false;
    /** PROBLEM: more than one tag carries the key; the first decides, so tag order chooses the name. */
    bool bMulti = false;
    /** PROBLEM: its export name, ignoring case, is also another actor's — ANY actor of the world,
     *  a property tracker included — AND a writer of the audited level WILL write this actor and
     *  another under that name in ONE namespace, the two writers clashing (owner's decisions
     *  2026-10-19: Q-B, what a writer of the level WILL write — FRsNameRegistry::WillWrite, the same
     *  writers the `exported` scope asks what they MIGHT write; Q-C, the namespace each write lands
     *  in — FRsNameRegistry::PredictNamespaces, the end of the render's rule for what the level
     *  holds; Q-A, FRsNameLedger::WritersClash — trackers clash with trackers, all else with all
     *  else). NOT counted: a sharer only a play-time route reaches, an actor whose name only keys a
     *  thermal level (S8: a key is no write), a sharer written only in another namespace (copies
     *  whose Group sensors write under their own controller roots), and a property tracker beside
     *  an actor — each makes bSharedWithUnexported instead. In every scope. Never set with
     *  bSharedWithUnexported. */
    bool bShared = false;
    /** INFORMATION, not a problem (owner's decision 2026-10-14): its export name is also another
     *  actor's, and bShared's test does not hold — the records of one namespace carry the name once,
     *  so the data is correct; but a by-name lookup (find_sensor host_name, find_actors rs_name) cannot
     *  tell them apart. The recorder says the same pair as a Warning (its not-held sharer) when a
     *  running session holds the one that is written — both ask the writers (FRsNameRegistry: the
     *  audit what they WILL write, the recorder what the ledger says they wrote). Listed and warned,
     *  never `problems`, never the command line's exit 1, and it does not keep a child from
     *  IsPlayWorldOnly. NOTE: "written" is predicted from the world being audited (a thermal member
     *  level and what play time adds are not seen; the end of the render judges what was written).
     *  Tests: RealisticSensors.ActorNames.SharedWithUnexported.IsNotAProblem, .SharedWithUnexported.DoesNotKeepAChildFromTheEnd,
     *  .SharedWithUnexported.MarkedLevelWarningSaysIt, .SharedWithUnexported.WorldRoutesCountAsExported. */
    bool bSharedWithUnexported = false;
    /** PROBLEM (editor builds; a placed, nameable row only): it carries a valid name that is not
     *  its sanitized label. */
    bool bStale = false;

    /** INFORMATION, not a problem by itself: no saved tag can name it (UnnameableReason) — a child
     *  actor validly named by its class defaults is clean. Never planned; `stale` is not judged. */
    bool bUnnameable = false;
    FString UnnameableReason;

    /** The first MaxSharedWithListed other actors under its export name, by path — and, `shared`
     *  with it, an actor of another name that a name-addressed sink both are written to spells
     *  alike ("Drone-1", "Drone_1" as one topic token: FRsNameLedger::EntriesClash's rule). */
    TArray<FString> SharedWith;
    /** How many there are. */
    int32 SharedWithCount = 0;

    /** Editor builds only (FRsActorNameAudit::bLabels), placed rows: the label, and the label
     *  path-sanitized. */
    FString Label;
    FString Wanted;

    ERsActorNamePlan Plan = ERsActorNamePlan::None;
    /** Plan Stamp: the value. */
    FString StampValue;
    /** Plan Blocked: why. */
    FString BlockedReason;

    /** Does the row carry a problem? bAllowStale: `stale` alone is not one. Never for a row that
     *  IsPlayWorldOnly or bPlayTimeOnlyRoute.
     *  @param bAllowStale  Whether `stale` alone is allowed.
     *  @return true when bUntagged, bRefused, bMulti, bShared, or bStale (unless bAllowStale) is
     *          set; false whenever IsPlayWorldOnly or bPlayTimeOnlyRoute. bUnnameable and
     *          bSharedWithUnexported never count. */
    bool HasProblem(bool bAllowStale) const;

    /**
     * A CHILD ACTOR (the only unnameable kind that is: a level instance's actor can be named by a
     * saved tag in the instance's own level; a transient or editor-preview actor never reaches a
     * play world) whose ONLY problems are untagged, refused or multi, audited in a world that is
     * NOT a game world: named in the play world or not at all. A child actor of a placed parent is
     * named by Set RS Name from its parent's BeginPlay, which no audit of the level before play can
     * see, and the Construction Script's tag on it was not in a saved level a consuming project
     * read. So it is not a problem of the level (HasProblem false: the verdict, the command line's
     * exit code) and is listed as a kind of its own; the end of the render judges it on what was
     * written, whatever sensors the level holds — every output is judged there (owner, 2026-10-15
     * (b); S6), so no output keeps it a problem any more.
     * NOT for `shared` nor `stale` — a name shared only with actors nothing writes beside it
     * (bSharedWithUnexported) does not keep a child out; NOT in a GAME world (PIE, a packaged
     * build): there the play world is the one audited, and an unnamed child is a problem of it, as
     * for any actor. render_api reads this from the audit's `play_world_only`.
     * Tests: RealisticSensors.ActorNames.PlayWorldOnly.KindIsNotAProblem, .PlayWorldOnly.GroupOrManualSensorDoesNotKeepItAProblem,
     * .PlayWorldOnly.NotInAGameWorld, .PlayWorldOnly.ThermalStencilAllocationDoesNotKeepItAProblem,
     * .PlayWorldOnly.CustomSegmentationPrefixDoesNotKeepItAProblem, .PlayWorldOnly.AnyLabellingRouteDoesNotKeepItAProblem,
     * .PlayWorldOnly.ManualSegmentationSensorDoesNotKeepItAProblem, .Unnameable, .ExportedScope.ThermalTagOnAMeshChildIsPlayWorldOnly.
     *
     * @return bPlayWorldOnly, as the audit set it.
     */
    bool IsPlayWorldOnly() const { return bPlayWorldOnly; }

    /** See IsPlayWorldOnly; set by the audit (FRsActorNames::Audit). */
    bool bPlayWorldOnly = false;

    /** INFORMATION, not a problem (owner's decision 2026-10-19, Q-B): a writer MIGHT write it — it is in
     *  the `exported` scope, and the tagger stamps a nameable one — but no writer of the audited level
     *  WILL (FRsNameRegistry::MightAnyWrite && !WillAnyWrite): only an actor-alone route reaches it —
     *  the RS_Seg / labelled-mesh default, the default thermal tag on a mesh, a property tracker
     *  excluded from capture —, a level sensor whose own settings write nothing (instance output off,
     *  no sensor_config.json), a sensor that is not driven (a Group sensor whose controller the level
     *  does not hold: it is the host's only sensor, or the one that would label or allocate for it),
     *  or RS_Track while the recorder's bExportActorMetadata is off (in a game world the world's
     *  recorder, in an editor world its class default). What play adds writes it, and the end of the
     *  render judges that: HasProblem is false for it, and it counts toward no `shared`.
     *  Tests: RealisticSensors.Names.Audit.PlayTimeOnlyRouteIsListedNotAProblem, .Predict.AuditScopeIsMightWrite. */
    bool bPlayTimeOnlyRoute = false;
};

/**
 * One actor judged ALONE, by the rules an audit judges a row by (FRsActorNames::JudgeActor): what
 * its own tags and its own making decide. Not here: `shared` (that needs the world's other actors),
 * `stale` (that needs a label), and whether a writer might write it — the audit's SCOPE (its
 * actor-alone half: FRsNameRegistry::MightAnyWrite(Actor, FRsWorldSensors())), a walk of its
 * components, asked beside this by whoever needs it. The recorder does not: it asks this of an actor it holds, whose name it is
 * writing.
 */
struct REALISTICSENSORS_API FRsActorNameStanding
{
    /** Exactly FRsNameRegistry::NameForLookup. */
    FString ExportName;

    /** Game world only: created at runtime, not placed in a level (FRsActorNameRow::bSpawned). */
    bool bSpawned = false;

    /** FRsActorNameRow's problems of the same names. */
    bool bUntagged = false;
    bool bRefused = false;
    bool bMulti = false;

    /** ONE usable RS_Name tag does not name it: untagged, a refused tag, or several tags. Such an
     *  actor is written under its internal name (untagged, refused) or under the first of its tags
     *  (multi). Of an actor an output writes: what puts it in the name report's `unnamed`
     *  (FRsNameLedgerEntry::bUnnamed, FRsNameReport).
     *  @return bUntagged || bRefused || bMulti. */
    bool IsUnnamed() const { return bUntagged || bRefused || bMulti; }

    /** The problems it carries, as an audit names them (FRsActorNames::TagProblemsText).
     *  @return TagProblemsText(bUntagged, bRefused, bMulti); empty when it carries none. */
    FString ProblemsText() const;
};

/** A map of the audited level, its file ("" when it was never saved), and the package its
 *  built data lives in when that is a package of its own ("" otherwise). */
struct REALISTICSENSORS_API FRsActorNameLevel
{
    FString Package;
    FString File;
    FString BuiltData;
};

/** An audit of one world's actor names: one row per in-scope actor, and the counts. */
struct REALISTICSENSORS_API FRsActorNameAudit
{
    /** Why nothing was audited (an unknown scope, an unknown level mark, a class no actor has, no
     *  world). Empty: audited. */
    FString Error;

    /** The scope argument as it was given, trimmed; empty when none was. */
    FString AskedScope;

    /** The scope audited. Meaningless when Error is set. */
    FRsActorNameScope Scope;
    ERsActorNameScopeSource ScopeSource = ERsActorNameScopeSource::Default;

    /** The level mark's value as written; empty when the level carries none. */
    FString LevelMark;

    bool bRestamp = false;
    bool bAllowStale = false;
    /** An editor build: rows carry Label / Wanted and `stale` is judged. */
    bool bLabels = false;
    /** A plan was computed: an editor build and not a game world. */
    bool bPlanned = false;
    bool bGameWorld = false;

    int32 ActorsInWorld = 0;
    /** Game world only: actors of the world that were spawned at runtime, in scope or not. */
    int32 ActorsSpawned = 0;

    TArray<FRsActorNameRow> Rows;

    // Rows per problem, per fact and per plan.
    int32 NumUntagged = 0;
    int32 NumRefused = 0;
    int32 NumMulti = 0;
    int32 NumShared = 0;
    int32 NumStale = 0;
    int32 NumUnnameable = 0;
    /** Rows that are FRsActorNameRow::IsPlayWorldOnly. */
    int32 NumPlayWorldOnly = 0;
    /** Rows that are FRsActorNameRow::bSharedWithUnexported. */
    int32 NumSharedWithUnexported = 0;
    int32 NumStamp = 0;
    int32 NumBlocked = 0;

    /** An EDITOR session only (FRsActorNames::CountNotLoaded): streaming sublevels with no loaded
     *  level, and actors of a partitioned level that are on disk, that the editor would load for
     *  a user who loads everything, and that are not loaded. Their names are not in the
     *  comparison, so above 0 the audit is not of the whole level. */
    int32 NotLoadedSublevels = 0;
    int32 NotLoadedActors = 0;
    /** An EDITOR session only (FRsActorNames::FindDroppedSublevels): the streaming sublevels the
     *  level lists whose map file is not on disk, by package name. The editor dropped them when
     *  it loaded the level; a save now would write the level without them. */
    TArray<FString> DroppedSublevels;

    /** An EDITOR session only (FRsActorNames::CollectSavedLevels): the maps whose files hold the
     *  actors that were compared. */
    TArray<FRsActorNameLevel> Levels;

    /** How much of the level an editor audit could not compare: the JSON's `not_loaded`.
     *  @return NotLoadedSublevels + NotLoadedActors + DroppedSublevels.Num(). */
    int32 NumNotLoaded() const { return NotLoadedSublevels + NotLoadedActors + DroppedSublevels.Num(); }

    /** No row carries a problem (bAllowStale: `stale` aside) AND nothing of the level is not
     *  loaded. False when Error is set.
     *  @return true when Error is empty, NumNotLoaded() is 0 and no row HasProblem(bAllowStale). */
    bool IsClean() const;

    /** "clean" | "problems" (a row carries one) | "incomplete" (none does, but part of the level
     *  is not loaded) | "refused" (Error is set).
     *  @return "refused" when Error is set; else "problems" when a row HasProblem(bAllowStale),
     *          whatever is not loaded; else "incomplete" when NumNotLoaded() > 0; else "clean". */
    const TCHAR* GetVerdict() const;

    /** The whole result as JSON; the field list is at the top of this file.
     *  @return The JSON, condensed (one line). */
    FString ToJson() const;

    /** The same, as an object: for a report that embeds an audit (the command line's).
     *  @return A new object holding the same fields. */
    TSharedRef<FJsonObject> ToJsonObject() const;
};

/** A touched map and the separate package its level's built data lives in. */
struct REALISTICSENSORS_API FRsActorNameBuiltData
{
    FString Map;
    FString Package;
};

/** What FRsActorNames::TagWorld did. */
struct REALISTICSENSORS_API FRsActorNameTagResult
{
    /** The audit whose plan was applied, as it stood BEFORE the stamps. */
    FRsActorNameAudit Audit;

    /** Why nothing was applied (not an editor build, a game world, part of the level not loaded,
     *  the audit's Error). Empty: applied. */
    FString Refusal;

    /** Actors whose tags were rewritten. */
    int32 NumTagged = 0;

    /** THIS call wrote the level mark. */
    bool bMarkWritten = false;

    /** The packages to save, by name: an actor stored in its own file dirties that file, not the level's. */
    TArray<FString> PackagesTouched;

    /** For each touched map that has one: its separate built-data package, which the editor's
     *  map save writes with the map. */
    TArray<FRsActorNameBuiltData> BuiltData;

    /** Audit.ToJson() plus `refused`, `tagged`, `mark_written`, `packages_touched`, `built_data`.
     *  @return The JSON, condensed (one line). */
    FString ToJson() const;
};

/** What FRsActorNames::UnmarkWorld did. */
struct REALISTICSENSORS_API FRsActorNameUnmarkResult
{
    /** Why nothing was done (not an editor build, a game world, no world, a level that lists a
     *  sublevel whose file was missing when it was opened). Empty otherwise. */
    FString Refusal;

    /** The level carried a mark and it is removed. False with no Refusal: there was none. */
    bool bRemoved = false;

    /** The package to save, by name; empty when nothing changed. */
    TArray<FString> PackagesTouched;

    /** The touched map's separate built-data package, if it has one (as FRsActorNameTagResult). */
    TArray<FRsActorNameBuiltData> BuiltData;

    /** { "refused", "removed": bool, "packages_touched": [], "built_data": [] } — what
     *  UnmarkLevel returns.
     *  @return The JSON, condensed (one line). */
    FString ToJson() const;
};

/**
 * FRsActorNames
 *
 * The rules, in one place. Game thread (everything here reads AActor::Tags).
 */
class REALISTICSENSORS_API FRsActorNames
{
public:
    /** The level mark: ONE tag `RS_ActorNames=exported` on the persistent level's AWorldSettings
     *  declares "every exported actor of this level carries its label as its RS_Name". It has ONE
     *  valid value; any other value found there is an unknown mark, said and not guessed.
     *  NOTE: the key must not begin with "RS_Name" — the RS_Name reader would call such a tag
     *  malformed (FSensorExportUtils::IsMalformedRsTag) and warn about the WorldSettings.
     *  Test: RealisticSensors.ActorNames.LevelMark. */
    static const TCHAR* const LevelMarkKey;

    /** How many of a shared name's other actors a row names (FRsActorNameRow::SharedWith). */
    static constexpr int32 MaxSharedWithListed = 16;

    /** Every actor of World that is LOADED: the list an audit compares names across. A game
     *  world: the actors the world iterates. An editor world: the persistent level's and every
     *  loaded sublevel's, hidden ones included (a hidden sublevel is loaded and saved, and its
     *  actors hold names). What is not loaded is counted, not listed (CountNotLoaded).
     *  @param World      The world; null adds nothing.
     *  @param OutActors  Appended to, not reset. A game world: every actor TActorIterator gives
     *                    (its active levels, actors pending destruction skipped). An editor world:
     *                    every valid actor of the persistent level, the world's levels and each
     *                    streaming level's loaded level, each level once. */
    static void CollectWorldActors(const UWorld* World, TArray<AActor*>& OutActors);

    /** The level's mark, read through FSensorExportUtils::ParseRsTag (either separator). False
     *  when the level carries none. OutValue is the value as written: not validated here.
     *  @param World     The world whose own WorldSettings is read; null gives false.
     *  @param OutValue  The first tag of the key (matched without case): its value as ParseRsTag
     *                   reads it, trimmed and possibly empty. Untouched on false.
     *  @return true when a tag of the key is there. */
    static bool ReadLevelMark(const UWorld* World, FString& OutValue);

    /** Would `RS_Name:<Name>` read back as Name? The tag reader trims its value
     *  (FSensorExportUtils::ParseRsTag), so a name that begins or ends with whitespace by that same
     *  trim would be written as one name and read as another. SetRsName refuses such a name and a
     *  plan blocks such a stamp value. (Whitespace SanitizePathName does not replace: anything
     *  but the ASCII space and the control characters.)
     *  @param Name  The name to test.
     *  @return true when Name equals its own TrimStartAndEnd, case included (an empty name is
     *          true). */
    static bool ReadsBackAsWritten(const FString& Name);

    /**
     * Was the actor created at runtime — spawned in a game world, not placed in a level? The rule
     * behind FRsActorNameRow::bSpawned, by itself: cheap (two flags of the actor, no walk of its
     * components), so a caller that judges many actors asks this first. Always false outside a
     * game world and for a null actor. Its three known exceptions are listed at the definition.
     * Tests: RealisticSensors.ActorNames.SpawnedRowsAreListedNotPlanned, .JudgeActorIsTheAuditsRule.
     *
     * @param Actor  The actor.
     * @return true when the actor's world is a game world and the actor is not a net startup actor
     *         (AActor::IsNetStartupActor) or is transient (RF_Transient); false for a null actor,
     *         an actor with no world, and outside a game world.
     */
    static bool IsSpawnedAtRuntime(const AActor* Actor);

    /**
     * Why no SAVED tag can name Actor — a child actor (its parent's component creates it again;
     * a tag set in the editor world is not in the play world), an actor of a level instance, a
     * transient actor, an editor preview actor — in a reason that says where to name it instead.
     * False, and OutReason untouched, when a saved tag can (rs.ActorNames.Tag names such an actor).
     * The audit's FRsActorNameRow::UnnameableReason, and the name report's placed `unnamed` entry's
     * `reason` (FRsNameLedgerObject::UnnameableReason, asked once per placed object). Changes nothing,
     * logs nothing.
     * Tests: RealisticSensors.ActorNames.Unnameable, RealisticSensors.Names.Report.ChildOfPlacedParentIsUnnamedWithItsReason.
     *
     * @param Actor      The actor; null gives false.
     * @param OutReason  Receives the reason on true.
     * @return true, judged in this order, for a child actor, an actor of a level instance, a
     *         transient actor (its own flag, its level's, or the transient package) and an editor
     *         preview actor; false otherwise.
     */
    static bool FindUnnameableReason(const AActor* Actor, FString& OutReason);

    /** The problems an actor's own tags decide, as text, in an audit's words and order:
     *  "untagged", "refused, multi". Empty when none is set — so it is also the test for "does it
     *  carry one?". ONE text for a row (the session-start Warning) and for a standing.
     *  Test: RealisticSensors.ActorNames.JudgeActorIsTheAuditsRule.
     *  @param bUntagged  Adds "untagged".
     *  @param bRefused   Adds "refused".
     *  @param bMulti     Adds "multi".
     *  @return The names of the set flags in that order, joined with ", "; empty when none is. */
    static FString TagProblemsText(bool bUntagged, bool bRefused, bool bMulti);

    /**
     * One actor by the audit's rules, asked of it alone: its export name, whether it was created
     * at runtime (a game world only), and the problems its own tags decide. The SAME code Audit
     * builds a row from: the standing the ledger records with each new entry (FRsNameLedger::Note —
     * the arrival Warning and the report's `unnamed` read it) cannot disagree with a row of the
     * session-start audit. NOT whether a writer might write it (the audit's scope;
     * FRsNameRegistry::MightAnyWrite): cheap — a read of its tags and two flags, no walk of
     * its components.
     * Changes nothing, logs nothing. A null actor: nothing set.
     * Test: RealisticSensors.ActorNames.JudgeActorIsTheAuditsRule.
     *
     * @param Actor  The actor; null or pending destruction gives the defaults (empty ExportName,
     *               every flag false).
     * @return Its standing: ExportName (the path-sanitized usable RS_Name, else the sanitized
     *         internal name), bSpawned (IsSpawnedAtRuntime) and bUntagged / bRefused / bMulti from
     *         a read of all its tags.
     */
    static FRsActorNameStanding JudgeActor(const AActor* Actor);

    /**
     * The name every output uses for Actor right now: its usable RS_Name, else its internal name —
     * exactly FRsNameRegistry::NameForLookup, read without the resolver's log lines.
     * bOutHasRsName: that name comes from a usable RS_Name tag (false for an untagged actor and
     * for one whose tag the plugin refuses, which is exported under its internal name; TRUE for
     * an actor with several RS_Name tags, whose first decides — JudgeActor's bMulti is the place
     * that says so). A null actor: empty, false. Changes nothing, logs nothing.
     * Test: RealisticSensors.ActorNames.GetRsName.
     *
     * @param Actor          The actor; null or pending destruction gives empty and false.
     * @param bOutHasRsName  Set false first; true when the first non-empty RS_Name value is a safe
     *                       folder name (FSensorExportUtils::ReadRsNameTags reads Valid).
     * @return The export name: that RS_Name, else the actor's internal name path-sanitized.
     */
    static FString GetRsName(const AActor* Actor, bool& bOutHasRsName);

    /**
     * Why Actor cannot be renamed while Held — the entry a running World or Controller session wrote
     * for it (FRsNameLedger::FindHeldEntry) — and where such an actor CAN be named: the name written,
     * the writer and who wrote it, and the advice by what made the actor (created at runtime, the
     * child actor of a placed parent, a placed actor no saved tag can name, a placed actor). ONE
     * sentence for both routes that change RS_Name — SetRsName and the `set_actor_tags` RPC — so
     * the two cannot drift. Changes nothing, logs nothing.
     * Tests: RealisticSensors.Names.Lock.SetRsNameRefusedWhileHeld, .SetActorTagsRefusedWhileHeld,
     * RealisticSensors.ActorNames.SetRsName.HeldRefusalSaysWhereToName.
     *
     * @param Actor  The actor; must not be null (it is read without a check).
     * @param Held   The held entry: its Name, Writer and By are quoted.
     * @return "the plugin already writes actor '<name>''s records under '<held name>' (<writer>,
     *         by <who>; ...)" followed by the advice for what made the actor.
     */
    static FString DescribeHeldRename(const AActor* Actor, const FRsNameLedgerEntry& Held);

    /**
     * The audit over an explicit list. One row per IN-SCOPE actor of WorldActors; names are
     * compared across ALL of WorldActors (a name is level-wide: selection and thermal levels
     * address by it). Changes nothing, logs nothing.
     *
     * In a GAME world an in-scope actor spawned at runtime is a row too (bSpawned), when a writer
     * might write it (the `exported` scope's test) — whatever the scope: the game mode, the player
     * controller and the HUD are spawned, untagged and nobody's to name. Its problems count — an
     * untagged spawned sensor host exports under an FName whose number depends on spawn order —
     * but it is never planned, never `stale` and never `unnameable`.
     *
     * The plan, computed only where it can be applied (an editor build, not a game world): a row
     * is a stamp candidate when it is nameable and `untagged` — with bRestamp also `stale`,
     * `multi` or `refused`. A candidate is BLOCKED when its value would not read back as written,
     * or when, after every stamp landed, the value (ignoring case) would name two or more actors
     * of the world. A candidate that is ALREADY the one actor exported under its value keeps it:
     * the others that want the value are blocked, it is not. A blocked candidate keeps its
     * current name, which can block another, so that is iterated until it settles.
     *
     * Refused (Error) for Scope Class when no actor of the list has that class.
     *
     * @param WorldActors  Every actor names are compared across; null and invalid entries are
     *                     skipped, and rows follow its order.
     * @param Scope        Which actors become rows.
     * @param bRestamp     Also plan a stamp for a `stale`, `multi` or `refused` row.
     * @param bAllowStale  `stale` alone is not a problem: stored on the result for IsClean and
     *                     GetVerdict.
     * @return The audit. AskedScope, ScopeSource and LevelMark are left unset (AuditActors sets
     *         them), and the not-loaded counts, DroppedSublevels and Levels empty (AuditWorld fills
     *         them). A refused one carries Error and no rows.
     */
    static FRsActorNameAudit Audit(const TArray<AActor*>& WorldActors, const FRsActorNameScope& Scope,
        bool bRestamp, bool bAllowStale = false);

    /**
     * The audit of a LEVEL given as its actors: Actors is every actor names are compared across,
     * and TopWorld is the world whose WorldSettings carries the level's mark — for a level made
     * of several maps (sublevels, each its own world when loaded from disk) the TOP map's. The
     * scope is ScopeArg if it is not empty; else "exported" when the level carries the mark; else
     * "exported" by default — and the result says which (ScopeSource). Refused (Error) rather
     * than guessed: an unknown scope; a mark with any value but "exported" when no scope is
     * named; scope "all" or "selection" outside an editor build; no TopWorld.
     *
     * @param TopWorld     The world whose own WorldSettings carries the mark; null refuses.
     * @param Actors       As Audit's WorldActors.
     * @param ScopeArg     The scope text, trimmed; empty for none.
     * @param bRestamp     As Audit's.
     * @param bAllowStale  As Audit's.
     * @return Audit's result with AskedScope (the trimmed argument), ScopeSource, LevelMark and
     *         bGameWorld (TopWorld's) set; or a refused audit (Error, no rows) for any case above,
     *         or for a Class scope no actor has (Audit).
     */
    static FRsActorNameAudit AuditActors(const UWorld* TopWorld, const TArray<AActor*>& Actors,
        const FString& ScopeArg, bool bRestamp, bool bAllowStale = false);

    /** AuditActors over what World has loaded (CollectWorldActors), with what it has NOT loaded
     *  counted (CountNotLoaded): above 0 the verdict is not "clean".
     *  @param World        The world; null gives a refused audit.
     *  @param ScopeArg     As AuditActors'.
     *  @param bRestamp     As Audit's.
     *  @param bAllowStale  As Audit's.
     *  @return AuditActors' result plus NotLoadedSublevels / NotLoadedActors (CountNotLoaded),
     *          DroppedSublevels (FindDroppedSublevels) and Levels (CollectSavedLevels), which are
     *          filled on a refused audit too. */
    static FRsActorNameAudit AuditWorld(const UWorld* World, const FString& ScopeArg, bool bRestamp,
        bool bAllowStale = false);

    /** What an EDITOR session of World has not loaded: streaming sublevels with no loaded level,
     *  and — a partitioned level whose World Partition is initialized — actors that exist on disk,
     *  that the editor would load for a user who loads everything (editor-relevant: not a
     *  runtime-only actor such as a built HLOD), and that are not loaded: outside the loaded
     *  regions, or in a data layer not loaded in the editor. Both 0 in a game world and outside
     *  an editor build: not counted there.
     *  Ref: FWorldPartitionHelpers::ForEachActorDescInstance, FWorldPartitionActorDescInstance::IsLoaded
     *  / ::IsEditorRelevant.
     *  @param World         The world; null counts nothing.
     *  @param OutSublevels  Set to 0, then the streaming levels of World with no loaded level.
     *  @param OutActors     Set to 0, then the editor-relevant actor descriptors that are not
     *                       loaded, counted only when World's World Partition is initialized. */
    static void CountNotLoaded(const UWorld* World, int32& OutSublevels, int32& OutActors);

    /** The streaming sublevels World lists whose map file is not on disk, by package name,
     *  sorted. The engine removes such an entry from the world's list when the world loads
     *  (UWorld::RepairStreamingLevels) and leaves the streaming object in memory, outered to the
     *  world, until a garbage collection: found there, in the worlds of World's loaded sublevels
     *  (a sublevel's own dropped sublevel), or in what was remembered of the world as it was
     *  initialized and as its sublevels joined it. A remembered one is forgotten only when the
     *  world lists the sublevel again — NOT when the file is back on disk: the open world still
     *  lacks the entry, and a save would still write the level without it.
     *  Editor builds, not a game world; nothing otherwise.
     *  @param World        The world; null finds nothing.
     *  @param OutPackages  Each package name found is added once, then the whole array is sorted
     *                      (compared ignoring case); not reset first. */
    static void FindDroppedSublevels(const UWorld* World, TArray<FString>& OutPackages);

    /** The maps whose files hold what an editor audit of World compared: the persistent level
     *  and every loaded streaming sublevel (hidden ones included), each with its file. Not the
     *  levels of level instances. Editor builds, not a game world; nothing otherwise.
     *  @param World      The world; null adds nothing.
     *  @param OutLevels  Appended to, one entry per package not already in it: the package, its
     *                    file as an absolute path ("" when there is none), and its built-data
     *                    package when that is a package of its own. */
    static void CollectSavedLevels(const UWorld* World, TArray<FRsActorNameLevel>& OutLevels);

    /** Look for World's dropped sublevels now and remember them for FindDroppedSublevels. Called
     *  for every world as it is initialized (StartupEditorHooks): the editor's map load ends with
     *  a garbage collection that takes the dropped streaming objects, the only trace there is.
     *  @param World  The world whose own and loaded sublevels' dropped streaming objects are
     *                remembered (memory of worlds since destroyed is dropped first); a null or game
     *                world, or a build without the editor, does nothing. */
    static void NoteDroppedSublevels(const UWorld* World);

    /** The module's startup and shutdown, editor builds: the world-initialization hook above. */
    static void StartupEditorHooks();
    /** Remove the hooks StartupEditorHooks added and forget every remembered dropped sublevel.
     *  Editor builds; nothing otherwise. */
    static void ShutdownEditorHooks();

    /**
     * Apply the plan of AuditWorld(World, ScopeArg, bRestamp) to World: stamp every `stamp` row,
     * and — for scope "exported" only — write the level mark on World's WorldSettings. ONE
     * transaction, so one undo takes it all back. Nothing is SAVED: the caller saves the packages
     * in PackagesTouched (and expects the packages in BuiltData to be written with their maps).
     * REFUSED (Refusal; nothing changes): outside an editor build (there is no label); in a game
     * world (a PIE world's tags are not saved); when the audit is refused; when something of the
     * level is not loaded (CountNotLoaded: a stamp value cannot be proved unique against an actor
     * that is not in memory); and when a sublevel the level lists was dropped at load
     * (FindDroppedSublevels: the save that follows a tag would write the level without it).
     *
     * @param World     The editor world.
     * @param ScopeArg  As AuditActors'.
     * @param bRestamp  As Audit's.
     * @return The result: the audit as it stood before the stamps, the Refusal (empty when
     *         applied), NumTagged (the stamps that landed), bMarkWritten, PackagesTouched and
     *         BuiltData.
     */
    static FRsActorNameTagResult TagWorld(UWorld* World, const FString& ScopeArg, bool bRestamp);

    /** Remove the level mark (every tag of the key, well-formed or not) from World's
     *  WorldSettings, in one transaction. Nothing is saved. Refused outside an editor build, in
     *  a game world, and on a level that lists a sublevel whose file was missing when it was
     *  opened (the save that follows would write the level without it).
     *  @param World  The editor world; null is refused too ("no world").
     *  @return The result: Refusal; or bRemoved with the WorldSettings' package in PackagesTouched
     *          and its BuiltData; or neither, when the level carried no mark. */
    static FRsActorNameUnmarkResult UnmarkWorld(UWorld* World);

    /**
     * Give one actor its RS_Name: every tag that carries the RS_Name key is removed and
     * `RS_Name:<Name>` is added (rebuild, never append). Any build.
     *
     * WHERE TO CALL IT. Before the actor begins play — its construction script, or between a
     * deferred spawn and FinishSpawning — is the reliable place: the actor's own sensors and
     * thermal components have not registered yet. It is still refused there if a RUNNING session
     * has ALREADY written the actor (a session that a recorder started in its own BeginPlay has
     * discovered the placed actors whose turn to begin play has not come; an actor whose deferred
     * spawn is held while a session starts, or while a running session's sensors rescan the world,
     * is written then), or if the name is unsafe or taken. After the actor has begun play:
     *  - an actor that hosts no sensor can still be named right after it is spawned, until the
     *    recorder reads its tags one tick later (USensorWorldSubsystem::HandleActorSpawned);
     *  - a host of World sensors spawned while a session records must have been named before it
     *    began play: its sensors register, and get their folder, in their own BeginPlay — before
     *    the Blueprint BeginPlay event and before SpawnActor returns;
     *  - a sensor's host can be renamed BETWEEN sessions: the next session start gives its
     *    sensors their folder from the name it has then;
     *  - a Manual sensor's host can be renamed at any time: no session holds a Manual sensor, and
     *    each of its records reads the name its host has then.
     *
     * OutAssignedName is the name the actor carries when the call returns true: Name, or — with
     * bMakeUnique, when Name is another actor's — a numbered one, `Name_<N>` with N from 2 (no
     * `_1`). Empty on a refusal.
     *
     * MAKE UNIQUE, when Name is another actor's. An actor that ALREADY carries a numbered form of
     * Name — its usable RS_Name is `Name_<N>`, N a decimal number from 2 with no leading zero,
     * compared without case as names are, and no other actor is exported under it — KEEPS that
     * name: nothing changes. Any other actor gets the first of `Name_2`, `Name_3`, ... that no
     * other actor is exported under. So calling it again on the same actor with the same
     * arguments gives the same name and changes nothing for as long as Name is still another
     * actor's: an actor that was given `Unit_3` keeps `Unit_3` after the holder of `Unit_2` is
     * destroyed (taking the freed `Unit_2` would rename an actor whose records are being written).
     * When Name is FREE the switch does nothing: an actor named `Drone_3` that asks for a free
     * `Drone` gets `Drone`. That holds for a repeat call too: once the holder of `Unit` itself is
     * gone, the actor that carries `Unit_3` is asking for `Unit` — a rename, refused like any
     * other for an actor the plugin already writes.
     * The number follows the ORDER of the calls: the first actor that asks for a taken `Drone`
     * gets `Drone_2`, the next `Drone_3`. So it is the same from run to run only if the Blueprint
     * creates its actors in the same order. For a child actor a name built from its parent's
     * (GetRsName of the parent plus a suffix) does not depend on order, and is the better choice.
     *
     * The order, and what is REFUSED — the tags untouched, false, an Error log, the reason in
     * OutError:
     *  1. a null actor, or a class default object / archetype (AActor::IsTemplate); a name that is
     *     empty, not FSensorExportUtils::IsSafePathName (never renamed in silence), or would not
     *     read back as written (ReadsBackAsWritten);
     *  2. a name another live actor of the actor's world is already exported under, ignoring
     *     case — any actor, a property tracker included: a name is a level-wide address, and the
     *     by-name lookups are class-blind. Whatever the actor's own tags say: an actor that
     *     already carries `RS_Name:<Name>` beside another actor of that name is refused too.
     *     With bMakeUnique it is not refused: the name to assign becomes the numbered form of
     *     Name the actor already carries, if it carries one nobody shares (above), else the first
     *     of `Name_2`, `Name_3`, ... that no other actor is exported under, each judged by the
     *     rules of 1 as a name asked for outright (refused if one of them is not a name that can
     *     be given);
     *  3. in a game world — whether or not the actor has begun play — an actor
     *      (i)   a RUNNING World or Controller session has written under another name than the one
     *            to assign (the world's ledger of names, FRsNameLedger::FindHeldEntry: S9 of the name
     *            registry — a name is locked while a session holds it, by every route that changes
     *            RS_Name), compared exactly (a change of case is a change in the files) with the HELD
     *            name, not the tags': after a direct tag edit away from it, the edited name is refused
     *            and the held name is given back, as by `set_actor_tags`. The refusal names who holds
     *            the name and as which writer, and says where such an actor CAN be named
     *            (DescribeHeldRename). A Manual sensor's host is not locked: no session holds it; or
     *      (ii)  that has a thermal level under another key (the level does not follow a rename:
     *            a new one would start cold and the old one stay registered) — unless the name to
     *            assign IS the actor's export name exactly (a respelling of its tag, not a rename).
     *  4. Then: an actor whose tags already say exactly `RS_Name:<the name to assign>` is left
     *     untouched (true; nothing is dirtied). Otherwise the tags are rebuilt — and when the name
     *     written is a numbered one, one Log line says which name was asked, who holds it and the
     *     name given.
     *
     * In a game world, on an actor that has begun play, a stamp is followed by
     * USensorWorldSubsystem::NotifyActorMutated, as the `set_actor_tags` RPC does. In an editor
     * world the actor is Modify()'d first, so the next save keeps the tag.
     *
     * NOTE: one call walks the actors of the world (the uniqueness check): to the first that has
     * the name without bMakeUnique, all of them with it (their names are what a number is free
     * against).
     *
     * @param Actor            The actor to name.
     * @param Name             The name asked for.
     * @param bMakeUnique      When Name is another actor's, assign a numbered form (above) instead
     *                         of refusing.
     * @param OutAssignedName  Reset first; on true, the name the actor carries.
     * @param OutError         Reset first; on false, the reason (also logged as an Error).
     * @return true when the actor carries `RS_Name:<the assigned name>` on return, already or by
     *         this call; false on any refusal above. The tag is an FName: in a packaged build,
     *         whose FNames do not preserve case, it reads back in the case that tag name was
     *         first registered with, which can differ from the assigned name's.
     */
    static bool SetRsName(AActor* Actor, const FString& Name, bool bMakeUnique, FString& OutAssignedName, FString& OutError);

    /** The audit as console lines: the counts, what is not loaded if anything is, then up to
     *  MaxRows rows that carry a problem or a plan, then "N more".
     *  @param Audit    The audit; a refused one prints one Error line and nothing else.
     *  @param Ar       Where the lines go.
     *  @param MaxRows  The most row lines printed. A row is listed when it carries a problem
     *                  (`stale` counted whatever bAllowStale says), is play-world-only, is a
     *                  play-time route with a naming problem, shares its name with no clash, or
     *                  has a plan. */
    static void PrintAudit(const FRsActorNameAudit& Audit, FOutputDevice& Ar, int32 MaxRows = 40);
};
