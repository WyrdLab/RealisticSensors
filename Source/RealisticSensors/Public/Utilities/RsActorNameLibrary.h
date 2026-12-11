#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "RsActorNameLibrary.generated.h"

class AActor;

/**
 * Actor names for Blueprint and Python (RS ADR-0024): name one actor, read the name one is exported
 * under, audit a level's names, read which runtime-created actors the last recording session
 * exported unnamed, and — in the editor — stamp names. The rules are FRsActorNames (Utilities/RsActorNames.h), the same code
 * the `rs.ActorNames.*` console commands and the recorder's session-start audit run; the JSON these
 * return is documented field by field at the top of that header.
 */
UCLASS()
class REALISTICSENSORS_API URsActorNameLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:

	/**
	 * Give an actor its RS_Name: the name every output uses for it (its sensor folder, TrackedActors
	 * `name`, segmentation `actor_name`). Any existing RS_Name tag is replaced. Works in any build.
	 * In Python: `success, assigned_name, error = unreal.RsActorNameLibrary.set_rs_name(actor, name)`,
	 * or `set_rs_name(actor, name, make_unique=True)`.
	 *
	 * AssignedName is the name the actor carries when bSuccess is true: Name itself, or a numbered
	 * one (below). It is empty when bSuccess is false.
	 *
	 * MAKE UNIQUE (off by default). Off: a Name another actor is already exported under is refused.
	 * On: the actor then gets a numbered name — the first of Name_2, Name_3, ... that no other
	 * actor has (there is no _1: the actor that has the bare Name is the first) — and a Log line
	 * says so. An actor that already carries such a numbered name keeps it: calling the node again
	 * on the same actor with the same inputs returns the same AssignedName and changes nothing,
	 * even after another numbered actor was destroyed and its number is free. With Make Unique on
	 * and a Name nobody has, the actor gets Name itself.
	 * The number follows the ORDER of the calls — the first actor to ask for a taken name gets _2,
	 * the next _3 — so it is the same from run to run only if the Blueprint creates its actors in
	 * the same order. For a child actor, a name built from its parent's (Get RS Name of the parent,
	 * plus a suffix) does not depend on order and is the better choice.
	 *
	 * WHERE TO CALL IT. Before the actor begins play — in its construction script, or between a
	 * deferred spawn and Finish Spawning — is the reliable place: its own sensors and thermal
	 * components have not registered yet. It is still refused there if the plugin has already
	 * read the actor (a recording that a placed recorder started in its own BeginPlay has found
	 * the placed actors that have not begun play yet; an actor whose deferred spawn is held while
	 * a recording starts is read then). After it has begun play: an actor that hosts no sensor can still
	 * be named right after it is spawned, until the plugin reads its tags one tick later; a host
	 * of World sensors spawned while a session records must have been named before it began play
	 * (its sensors get their folder in their own BeginPlay, before the BeginPlay event and before
	 * Spawn Actor returns); a sensor's host can be renamed between two sessions, and a Manual
	 * sensor's host at any time (no session holds a Manual sensor).
	 *
	 * bSuccess is false, nothing changes and an Error is logged (the reason is in Error) when:
	 * Actor is null or a class default object; Name is empty, is not a safe folder name (a space,
	 * a slash, a colon, one of * ? < > | or a quote, a trailing dot, a Windows device name such as
	 * CON, AUX, NUL, COM1, LPT1) or begins or ends with whitespace — it is refused, never
	 * adjusted; another actor of the world — any actor, a property tracker included — is already
	 * exported under Name (ignoring case) and Make Unique is off; or, in a game, the actor's name
	 * is locked — a RUNNING recording session (the world recorder's or a Sensor Controller's) has
	 * written it under another name than the one it would get (as a tracked actor, a sensor's host,
	 * a segmentation instance, a thermal stencil or a property tracker; the reason names who holds
	 * it and where such an actor can be named) — or it has a thermal level keyed by its name. A
	 * Manual sensor's host is not locked. Setting the name a running session holds (in either tag
	 * spelling) is never refused for the lock; setting the name the actor already has is never
	 * refused for the thermal level.
	 *
	 * Cost: one walk of the world's actors per call. With Make Unique on the walk never ends
	 * early and collects every actor's name in a map (a number is free only against all of them).
	 *
	 * @param Actor         The actor to name.
	 * @param Name          The name to give it.
	 * @param bSuccess      Set true when the actor carries the name; false when refused.
	 * @param AssignedName  Set to the name the actor now carries; empty when refused.
	 * @param Error         Set to why it was refused; empty on success.
	 * @param bMakeUnique   When Name is taken, give a numbered name (Name_2, ...) instead of refusing.
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Actor Names", meta = (DisplayName = "Set RS Name"))
	static void SetRsName(AActor* Actor, const FString& Name, bool& bSuccess, FString& AssignedName, FString& Error, bool bMakeUnique = false);

	/**
	 * The name every output uses for an actor right now (its sensor folder, TrackedActors `name`,
	 * segmentation `actor_name`): its RS_Name if it carries a usable one, else its internal name
	 * (`BP_Drone_C_1`). bHasRsName is true only when the name comes from a usable RS_Name tag:
	 * false for an actor with no RS_Name tag and for one whose tag the plugin refuses (an unsafe
	 * or empty value), which is exported under its internal name. TRUE for an actor with several
	 * RS_Name tags: the first decides the name — though an audit and the session Warnings count
	 * that actor (`multi`) as not named by ONE tag. A null Actor: an empty name, false. Changes
	 * nothing. Works in any build.
	 * In Python: `name, has_rs_name = unreal.RsActorNameLibrary.get_rs_name(actor)`.
	 *
	 * Its use with Set RS Name: a child actor named from its parent — Get RS Name of the parent,
	 * append a suffix, Set RS Name on the child — has a name that does not depend on the order
	 * actors are created in.
	 *
	 * @param Actor       The actor; null gives an empty name.
	 * @param bHasRsName  Set true when the name comes from a usable RS_Name tag.
	 * @return The actor's exported name; empty for a null Actor.
	 */
	UFUNCTION(BlueprintPure, Category = "RealisticSensors|Actor Names", meta = (DisplayName = "Get RS Name"))
	static FString GetRsName(const AActor* Actor, bool& bHasRsName);

	/**
	 * How many game worlds have begun in this process (a world's actor-name ledger began: its
	 * USensorWorldSubsystem initialized), and how many have ended and handed their actor-name report
	 * off. Both only grow. Needs no world; changes nothing. Read both before a render and again after
	 * it: more worlds started than ended during it means a play world is still up and its report is
	 * not in yet. In Python: `unreal.RsActorNameLibrary.get_worlds_started()` / `get_worlds_ended()`.
	 * @return The number of game worlds begun in this process.
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Actor Names")
	static int32 GetWorldsStarted();

	/**
	 * How many game worlds have ended and handed their actor-name report off (see GetWorldsStarted).
	 * @return The number of game worlds ended in this process.
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Actor Names")
	static int32 GetWorldsEnded();

	/**
	 * The actor-name reports of the game worlds that ended after the Since-th, as JSON — for a caller
	 * that outlives the worlds (a script that waits for a Movie Render Queue render: the play world is
	 * gone when the render reports that it finished). Needs no world. Changes nothing. An exec node in
	 * Blueprint (BlueprintCallable, not pure), with no world pin. In Python:
	 * `json.loads(unreal.RsActorNameLibrary.get_ended_world_actor_names(since))`.
	 *
	 *   { "worlds_started": S, "worlds_ended": N, "since": Since, "dropped": D,
	 *     "reports": [ <one actor_names_report per world, oldest first> ] }
	 *
	 * Each report is the world's whole ledger (FRsNameReport, schema `actor_names_report`): what every
	 * output wrote under names one usable RS_Name tag did not give (`unnamed`), names two live objects
	 * were written under in one namespace (`shared`), and the Warnings. The last 16 reports are kept:
	 * D of those after Since are no longer kept, and a reader must not call that clean. Any thread.
	 *
	 * @param Since  The count of ended worlds already read (0 for all); clamped to 0..worlds_ended.
	 * @return The JSON object above.
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Actor Names")
	static FString GetEndedWorldActorNames(int32 Since);

	/**
	 * Audit the actor names of WorldContextObject's world and return the result as JSON. Changes
	 * nothing. Scope: "exported" (actors whose name reaches an output), "all" (the actors the
	 * Outliner lists; editor), "selection" (editor) or "class:<ClassName>"; empty = "exported".
	 * bRestamp: plan a stamp for stale, refused and multi-tagged names too, not only for untagged
	 * actors. Any build. In a game world actors spawned at runtime are listed too, and nothing is
	 * planned; outside the editor there is no label, so `stale` is not judged.
	 *
	 * @param WorldContextObject  Any object in the world to audit.
	 * @param Scope               Which actors to audit, as above; empty = "exported".
	 * @param bRestamp            Also plan stamps for stale, refused and multi-tagged names.
	 * @return The audit as JSON. Its `error` is set, and nothing is audited, when there is no world;
	 *         Scope is unknown; Scope is empty and the level carries a mark other than "exported";
	 *         Scope is "all" or "selection" outside the editor; or no actor has the class of
	 *         "class:<ClassName>".
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Actor Names", meta = (WorldContext = "WorldContextObject"))
	static FString AuditActorNames(const UObject* WorldContextObject, const FString& Scope, bool bRestamp);

	/**
	 * Apply AuditActorNames' plan — what the console command rs.ActorNames.Tag does: stamp
	 * RS_Name:<label, path-sanitized> on every actor the plan lists as "stamp" and, for scope
	 * "exported", mark the level. One undo step. Returns the audit's JSON (the plan as it stood
	 * before the stamps) plus `refused`, `tagged`, `mark_written`, `packages_touched` and
	 * `built_data` (the separate built-data package of each map it touched, which the editor's
	 * map save writes with the map). It does NOT save: save the packages it names. Refused — nothing changes, `refused` says why —
	 * outside an editor build, in a game world (PIE), when part of the level is not loaded in
	 * this editor session (a streaming sublevel, or actors of a partitioned level: a name cannot
	 * be compared against an actor that is not in memory), and when the level lists a sublevel
	 * whose map file was missing when the level was opened (a save would write the level
	 * without it).
	 *
	 * @param WorldContextObject  Any object in the editor world to stamp.
	 * @param Scope               Which actors to stamp, as AuditActorNames.
	 * @param bRestamp            Also restamp stale, refused and multi-tagged names.
	 * @return The audit's JSON plus the fields above; `refused` is set when the call was refused
	 *         (nothing changed).
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Actor Names", meta = (WorldContext = "WorldContextObject"))
	static FString TagActorNames(const UObject* WorldContextObject, const FString& Scope, bool bRestamp);

	/**
	 * Remove the level's mark (the RS_ActorNames tag on its WorldSettings, whatever its value) —
	 * what the console command rs.ActorNames.Unmark does. One undo step. Returns JSON:
	 * `refused` (why nothing was done: not an editor build, a game world, a level that lists a
	 * sublevel whose map file was missing when it was opened), `removed` (bool: the level
	 * carried a mark and it is gone), `packages_touched` (the package to save) and `built_data`
	 * (as TagActorNames). It does NOT save.
	 *
	 * @param WorldContextObject  Any object in the editor world whose level to unmark.
	 * @return The JSON above; `refused` is set when the call was refused ("no world" among the
	 *         reasons) and nothing changed.
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Actor Names", meta = (WorldContext = "WorldContextObject"))
	static FString UnmarkLevel(const UObject* WorldContextObject);
};
