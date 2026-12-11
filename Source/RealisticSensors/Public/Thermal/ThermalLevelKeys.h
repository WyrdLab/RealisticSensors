// ThermalLevelKeys.h — THE thermal level-key vocabulary, as free functions.
//
// Every `FThermalLevelKey` (Thermal/ThermalLevelRegistry.h) the thermal sensor and the world
// subsystem register, pin or read a level under is spelled here, and so is the ADR-0024
// addressable name an actor-scoped key carries. (The RPC layer also builds a key from what a
// client sends: ParseThermalLevelKey, Api/Handlers/ThermalHandlers.cpp.) None of them reads SENSOR state —
// FindActorByKeyName walks the world it is given, and MakeActorKeyName logs an unusable RS_Name
// once per actor — which is why they live outside `UThermalSensor`: the registry's owner,
// `UThermalWorldSubsystem`, names keys too, and a world subsystem must not depend on a sensor to
// do it (testbed 2.1f A).
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalLevelRegistry.h"   // FThermalLevelKey

class AActor;
class UWorld;

namespace RS::Thermal
{
    /** Key for one palette class's shared fallback MID.
     *  @param ClassID  The class's stencil id.
     *  @return A Class-scope key with that ClassId; Name and Actor are NAME_None. */
    REALISTICSENSORS_API FThermalLevelKey MakeClassKey(uint8 ClassID);
    /** Key for the ambient fallback MID.
     *  NOTE: this is the Class scope at ClassID 0, the stencil-0 "unlabeled" slot. A palette
     *  may carry a ClassID-0 entry (the default palette does), and in StencilClass mode the
     *  class fallback then owns this key's level material (UThermalSensor::FindAmbientKeyClassEntry).
     *  @return MakeClassKey(0). */
    REALISTICSENSORS_API FThermalLevelKey MakeAmbientKey();
    /** Key for one inline per-slot override MID, from its content hash (ADR-0022).
     *  @param ContentHash  The inline override's content hash.
     *  @return A Type-scope key (MakeTypeKey) named `inline_` plus the hash as 8 lowercase hex
     *          digits. It shares the Type scope with library types, so a library type of that
     *          name (ignoring case) would share its key. */
    REALISTICSENSORS_API FThermalLevelKey MakeInlineKey(uint32 ContentHash);

    /** Key for one material-library type's shared MID (ADR-0020).
     *
     *  A PURE KEY FACTORY — no sensor state, no world, just the scope + name a type level is
     *  registered under — and a `type` level is one a client already names on the wire
     *  (`get_thermal_inputs(scope="type", name=...)`). Three automation tests
     *  (AirCoupling.TypeLevelGround, Ground.PresetTable, Sky.DeepSeed) register a type level with
     *  it and need nothing else; when it was still a private member of `UThermalSensor`, each of
     *  them was a `friend` of that whole class for this one call.
     *  @param TypeName  The library type's name.
     *  @return A Type-scope key with Name = TypeName; ClassId 0, Actor NAME_None. */
    REALISTICSENSORS_API FThermalLevelKey MakeTypeKey(FName TypeName);

    /** The ADR-0024 ADDRESSABLE NAME of an actor: its `RS_Name:` tag value, else the cook-stable
     *  FName. The ONE spelling of that rule — `MakeActorOverrideKey` and `MakeMemberKey` both go
     *  through it, so an ActorOverride level and a member level of the same actor cannot disagree
     *  about what the actor is called.
     *
     *  NOT the export name (FRsNameRegistry::NameForLookup): that is the same rule SANITIZED for a
     *  path, and this key must equal the RS_Name value a client pins by. In the editor builds,
     *  where FNames preserve case, it equals it character for character. In a packaged build
     *  FName is not case-preserving (NameTypes.h: WITH_CASE_PRESERVING_NAME =
     *  WITH_EDITORONLY_DATA), so the key's string carries whichever spelling of the name was
     *  registered first, which can differ from the RS_Name value in case. Lookups by the key
     *  ignore case on purpose, as names do throughout the plugin, so only the spelling a reader
     *  of the key sees differs.
     *
     *  @param Actor  The actor; null gives NAME_None.
     *  @return The first non-empty `RS_Name:` tag value when it is a safe folder name; else the
     *          actor's FName. An unsafe value logs an Error, and an RS_Name tag that does not
     *          parse (when no value decides) a Warning, once per actor
     *          (FSensorExportUtils::GetRsActorName). */
    REALISTICSENSORS_API FName MakeActorKeyName(const AActor* Actor);

    /** MakeActorKeyName read SILENTLY: the same decision (a usable RS_Name, else the FName), with no
     *  Error for an unsafe RS_Name and no Warning for a malformed one — for a reader that judges
     *  OTHER actors' names and must not spend their once-per-actor line (the actor-name report's
     *  `thermal_key` Warning, FRsNameReport::Build).
     *  @param Actor  The actor; null gives NAME_None.
     *  @return The same name MakeActorKeyName returns, with nothing logged. */
    REALISTICSENSORS_API FName MakeActorKeyNameSilent(const AActor* Actor);

    /** Key for one per-actor override binding.
     *
     *  `actor_override` is the scope a CLIENT names on the wire (pin_thermal_level /
     *  release_thermal_level), so the RPC layer has to resolve a key name back to its actor to
     *  answer for it. That is why H8d made it public on `UThermalSensor` while its sibling key
     *  helpers were still private. See FindActorByKeyName.
     *  @param Actor  The bound actor; null gives a key whose Name is NAME_None.
     *  @return An ActorOverride-scope key with Name = MakeActorKeyName(Actor); ClassId 0, Actor
     *          NAME_None. */
    REALISTICSENSORS_API FThermalLevelKey MakeActorOverrideKey(const AActor* Actor);

    /** Key for ONE MEMBER of a pooled class/type key (ADR-0027 2b): the pooled key with
     *  `Actor` set to the actor's addressable name. `PooledKey` must be the Class or Type key the
     *  actor's slot resolved to; the member key carries the SAME scope/name/class id, so a reader
     *  can still see which type the member is of.
     *
     *  A client names this scope on the wire too, as it names MakeActorOverrideKey's: it pins a
     *  member level by scope + name/class_id + actor.
     *  @param PooledKey  The pooled Class or Type key; copied as is, its scope not checked.
     *  @param Actor      The member actor. Null sets Actor to NAME_None, which gives back the
     *                    pooled key itself.
     *  @return PooledKey with Actor = MakeActorKeyName(Actor). */
    REALISTICSENSORS_API FThermalLevelKey MakeMemberKey(const FThermalLevelKey& PooledKey, const AActor* Actor);

    /** The INVERSE of MakeActorKeyName: the world actor an addressable name denotes, or null.
     *  Shared by the ActorOverride scope (`Key.Name`) and by member keys (`Key.Actor`) — one
     *  lookup so the two scopes cannot resolve the same name to different actors. O(actors);
     *  callers that repeat it cache the result (see FLevelShapeCache::ResolvedActor).
     *  @param World    The world whose actors are searched (TActorIterator: its active levels,
     *                  actors pending destruction skipped).
     *  @param KeyName  The addressable name, compared with each actor's MakeActorKeyName as an
     *                  FName, so ignoring case.
     *  @return The first actor in iteration order whose name matches; null when none does, or
     *          World is null, or KeyName is NAME_None. */
    REALISTICSENSORS_API AActor* FindActorByKeyName(const UWorld* World, FName KeyName);

    /** The one landscape key.
     *  @return A Landscape-scope key; Name and Actor NAME_None, ClassId 0. */
    REALISTICSENSORS_API FThermalLevelKey MakeLandscapeKey();
}
