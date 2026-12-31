// MaterialThermalLibrary.cpp
#include "Thermal/MaterialThermalLibrary.h"
#include "Thermal/SlotKeyResolve.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"

void FMaterialTypeEntry::ApplyThermalPreset(EThermalMaterialPreset Preset)
{
    if (Preset == EThermalMaterialPreset::Custom) { return; }
    Thermal = GetThermalPresetProperties(Preset);
}

FMaterialThermal UMaterialThermalLibrary::ThermalForPreset(EThermalMaterialPreset Preset)
{
    return GetThermalPresetProperties(Preset);
}

void UMaterialThermalLibrary::PostLoad()
{
    Super::PostLoad();
    for (FMaterialTypeEntry& Entry : Types) { FillWaterHoldFromPreset(Entry.Thermal, Entry.ThermalPreset); }
}

void UMaterialThermalLibrary::BuildReverseMap(
    TMap<const UMaterialInterface*, FName>& OutMap) const
{
    OutMap.Reset();
    // ADR-0022: the reverse-map is built from the global material bindings (rung 3),
    // lifted off the (now pure-value) type.
    for (const FMaterialBinding& Binding : MaterialBindings)
    {
        if (Binding.TypeName.IsNone()) { continue; }
        // Only materials loaded NOW enter the map, and nothing here loads one: a library may bind
        // materials of scenes that are not loaded, and a cooked build may not contain them. A
        // bound material that loads later (with an actor spawned mid-run) is in the next build —
        // the thermal sensor rebuilds at every capture.
        if (const UMaterialInterface* Mat = Binding.Material.Get())
        {
            OutMap.Add(Mat, Binding.TypeName);
        }
    }
}

FName UMaterialThermalLibrary::ResolveMeshSlotType(
    const UObject* MeshAsset, const TArray<FName>& SlotNames, int32 SlotIndex) const
{
    if (!MeshAsset) { return NAME_None; }
    for (const FMeshThermalBinding& MB : MeshBindings)
    {
        if (MB.Mesh.Get() != MeshAsset) { continue; }   // exact mesh asset only
        for (const FMeshSlotBinding& SB : MB.Slots)
        {
            // Name = group (every slot with that MaterialSlotName), else single index.
            const TArray<int32> Targets =
                ResolveOverrideSlotIndices(SlotNames, SB.SlotName, SB.SlotIndex);
            if (Targets.Contains(SlotIndex)) { return SB.TypeName; }
        }
        return NAME_None;   // mesh matched, no slot binding for this index
    }
    return NAME_None;       // no binding for this mesh asset
}

const FMaterialTypeEntry* UMaterialThermalLibrary::FindType(FName TypeName) const
{
    for (const FMaterialTypeEntry& Entry : Types)
    {
        if (Entry.TypeName == TypeName) { return &Entry; }
    }
    return nullptr;
}

FMaterialThermal UMaterialThermalLibrary::ResolveSlotThermal(
    FName OverrideType, FName LibraryType, const FMaterialThermal& ActorDefault) const
{
    if (!OverrideType.IsNone())
    {
        if (const FMaterialTypeEntry* E = FindType(OverrideType)) { return E->Thermal; }
    }
    if (!LibraryType.IsNone())
    {
        if (const FMaterialTypeEntry* E = FindType(LibraryType)) { return E->Thermal; }
    }
    return ActorDefault;
}

bool MaterialNameMatchesRule(const FString& AssetName, const FMaterialMatchRule& Rule)
{
    if (Rule.Pattern.IsEmpty()) { return false; }
    switch (Rule.Mode)
    {
        case EMaterialMatchMode::Wildcard:
            return AssetName.MatchesWildcard(Rule.Pattern, ESearchCase::IgnoreCase);
        case EMaterialMatchMode::Substring:
        default:
            return AssetName.Contains(Rule.Pattern, ESearchCase::IgnoreCase);
    }
}

FName MatchScanRule(const FString& Name, EMatchField QueryField, const TArray<FScanRule>& Rules)
{
    // First matching rule wins (rule order = precedence). Only rules targeting the
    // queried field and naming a real type are considered. (ADR-0022.)
    for (const FScanRule& R : Rules)
    {
        if (R.Field != QueryField || R.TypeName.IsNone()) { continue; }
        FMaterialMatchRule MR; MR.Pattern = R.Pattern; MR.Mode = R.Mode;
        if (MaterialNameMatchesRule(Name, MR)) { return R.TypeName; }
    }
    return NAME_None;
}

bool ScanRuleAppliesToMesh(const FScanRule& Rule, const UObject* MeshAsset)
{
    // Empty filter = applies to every ScanTargetMesh. Else keyed by asset ref (NOT
    // index — the position trap ADR-0022 eliminates): IncludeOnly = only the listed
    // refs; Exclude (default) = everything but them.
    if (Rule.MeshFilter.Num() == 0) { return true; }
    bool bListed = false;
    for (const TSoftObjectPtr<UObject>& M : Rule.MeshFilter)
    {
        if (M.Get() == MeshAsset) { bListed = true; break; }
    }
    return Rule.MeshFilterMode == EMeshFilterMode::IncludeOnly ? bListed : !bListed;
}

FName ResolveTypeForMaterial(
    const UMaterialInterface* SlotMaterial,
    const TMap<const UMaterialInterface*, FName>& ReverseMap)
{
    // Walk the instance Parent chain: the slot material itself, then each ancestor,
    // matching at the FIRST registered level (handles SourceMaterials being either a
    // base UMaterial or a Material Instance, and runtime MIDs parented to either).
    const UMaterialInterface* M = SlotMaterial;
    while (M)
    {
        if (const FName* Found = ReverseMap.Find(M)) { return *Found; }
        const UMaterialInstance* MI = Cast<UMaterialInstance>(M);
        M = MI ? MI->Parent : nullptr;
    }
    return NAME_None;
}

namespace RS::Thermal
{
    /** Does this recorded preset stamp no detail while the entry's values have some? Read off the presets themselves. */
    static bool HasMisleadingDetail(const EThermalMaterialPreset Preset, const FMaterialThermal& Thermal)
    {
        return Thermal.AbsorptionDetail != 0.0f && GetThermalPresetProperties(Preset).AbsorptionDetail == 0.0f;
    }

    TArray<FString> TypesWithMisleadingDetail(const TConstArrayView<FMaterialTypeEntry> Types)
    {
        TArray<FString> Names;
        for (const FMaterialTypeEntry& E : Types)
        {
            if (!E.TypeName.IsNone() && HasMisleadingDetail(E.ThermalPreset, E.Thermal)) { Names.Add(E.TypeName.ToString()); }
        }
        return Names;
    }

    TArray<FString> TypesWithMisleadingDetail(const TConstArrayView<FSemanticClassEntry> Classes)
    {
        TArray<FString> Names;
        for (const FSemanticClassEntry& E : Classes)
        {
            if (!E.ClassName.IsEmpty() && HasMisleadingDetail(E.ThermalPreset, E.Thermal)) { Names.Add(E.ClassName); }
        }
        return Names;
    }
}
