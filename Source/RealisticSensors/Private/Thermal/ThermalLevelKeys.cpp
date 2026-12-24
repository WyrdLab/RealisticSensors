// ThermalLevelKeys.cpp — see Public/Thermal/ThermalLevelKeys.h. Pure key factories: no sensor
// state; FindActorByKeyName walks the world it is given and nothing else.
#include "Thermal/ThermalLevelKeys.h"

#include "Core/SensorExportUtils.h"   // GetRsActorName / ReadRsNameTags — the RS_Name tag reads
#include "EngineUtils.h"              // TActorIterator
#include "Engine/World.h"
#include "GameFramework/Actor.h"

FThermalLevelKey RS::Thermal::MakeClassKey(uint8 ClassID)
{
    FThermalLevelKey K;
    K.Scope   = EThermalLevelScope::Class;
    K.ClassId = ClassID;
    return K;
}

FThermalLevelKey RS::Thermal::MakeTypeKey(FName TypeName)
{
    FThermalLevelKey K;
    K.Scope = EThermalLevelScope::Type;
    K.Name  = TypeName;
    return K;
}

FThermalLevelKey RS::Thermal::MakeAmbientKey()
{
    // Class scope, ClassID 0: the stencil-0 "unlabeled" slot. NOTE: a palette may carry a ClassID-0
    // entry (the default palette does); in StencilClass mode that entry's class fallback then owns this
    // key's level material — the NOTE in UThermalSensor::BuildAmbientFallbackMID.
    return MakeClassKey(0);
}

FThermalLevelKey RS::Thermal::MakeInlineKey(uint32 ContentHash)
{
    // Type scope with a synthetic name: an inline override has no library type name,
    // but it IS a per-material-value key exactly like one (ADR-0022).
    return MakeTypeKey(FName(*FString::Printf(TEXT("inline_%08x"), ContentHash)));
}

FName RS::Thermal::MakeActorKeyName(const AActor* Actor)
{
    // ADR-0024: `RS_Name:` is the ADDRESSABLE identity — it is what a client pins a level
    // by, and it survives cooking. Fall back to GetFName().
    //
    // NOT the export name (FRsNameRegistry::NameForLookup / NameForWriting): that is the same rule
    // (RS_Name, else the FName) SANITIZED for a path; this key must equal the RS_Name value a client
    // pins by, character for character.
    //
    // NOTE: an UNTAGGED actor's FName is unique only within its sublevel — two sublevels
    // can each hold a `StaticMeshActor_3`. Tag anything you intend to address (ADR-0024).
    //
    // NOTE: two actors carrying the SAME `RS_Name:` value share ONE name by this rule, so they
    // share whatever that name keys: one ActorOverride level, and since ADR-0027 2b one MEMBER
    // level and one member MID — hence one temperature, and destroying either one takes the level
    // the other is still reading. That is an authoring error, but a copy-paste-a-tagged-actor one,
    // so it is worth knowing the failure mode.
    if (!Actor) { return NAME_None; }
    FString NameValue;
    if (FSensorExportUtils::GetRsActorName(Actor, NameValue))
    {
        return FName(*NameValue);
    }
    return Actor->GetFName();
}

FName RS::Thermal::MakeActorKeyNameSilent(const AActor* Actor)
{
    // DEBT: the decision is written twice, here and in MakeActorKeyName above: GetRsActorName is
    // true exactly when ReadRsNameTags(…, Decision) reads Valid, and adds the once-per-actor
    // Error / Warning (SensorExportUtils.cpp). The proper version splits GetRsActorName's logging
    // from its decision, so that MakeActorKeyName is "log this read" + the one decision this
    // function makes. Change the two together.
    if (!Actor) { return NAME_None; }
    const FRsNameTags Read = FSensorExportUtils::ReadRsNameTags(Actor, ERsNameTagRead::Decision);
    return Read.Status == ERsNameTagStatus::Valid ? FName(*Read.Name) : Actor->GetFName();
}

FThermalLevelKey RS::Thermal::MakeActorOverrideKey(const AActor* Actor)
{
    // NOTE: the removal only happens where UThermalSensor::OnActorRemoved is dispatched, i.e. under
    // `RescanPolicy == Subsystem` (pre-existing) — under any other policy a destroyed
    // actor's level simply persists until the world goes away.
    FThermalLevelKey K;
    K.Scope = EThermalLevelScope::ActorOverride;
    K.Name  = MakeActorKeyName(Actor);
    return K;
}

FThermalLevelKey RS::Thermal::MakeMemberKey(const FThermalLevelKey& PooledKey, const AActor* Actor)
{
    // Ref: ADR-0027 2b. Same scope / name / class id as the pooled key — a reader of `get_levels`
    // can still see WHICH type the member is of — plus the actor's addressable name. The pooled
    // key stays behind as the level of what has no level of its own (ThermalLevelRegistry.h).
    FThermalLevelKey K = PooledKey;
    K.Actor = MakeActorKeyName(Actor);
    return K;
}

AActor* RS::Thermal::FindActorByKeyName(const UWorld* World, FName KeyName)
{
    if (!World || KeyName.IsNone()) { return nullptr; }
    for (TActorIterator<AActor> It(const_cast<UWorld*>(World)); It; ++It)
    {
        // Compare through MakeActorKeyName rather than re-reading the tag here:
        // the identity rule (RS_Name: else the cook-stable FName) has exactly one
        // spelling, and FName comparison is the registry's own case-insensitive one.
        if (MakeActorKeyName(*It) == KeyName) { return *It; }
    }
    return nullptr;
}

FThermalLevelKey RS::Thermal::MakeLandscapeKey()
{
    FThermalLevelKey K;
    K.Scope = EThermalLevelScope::Landscape;
    return K;
}
