// MaterialThermalLibraryEditor.cpp — editor-only "Scan & Assign" utility (ADR-0022).
// Fuzzy name matching lives HERE, author-time only: the scan writes EXACT bindings
// (material / mesh-slot) which remain the runtime source of truth. No pattern matching
// ever runs at capture time.
#include "Thermal/MaterialThermalLibrary.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Materials/MaterialInterface.h"
#include "Engine/StaticMesh.h"
#include "Engine/SkeletalMesh.h"

namespace
{
    // Pull (slotName, slotMaterial) per slot from a static or skeletal mesh asset.
    // Returns false if the asset is neither (the caller logs + skips).
    bool GatherMeshSlots(const UObject* Asset,
                         TArray<FName>& OutSlotNames,
                         TArray<UMaterialInterface*>& OutSlotMaterials)
    {
        if (const UStaticMesh* SM = Cast<UStaticMesh>(Asset))
        {
            for (const FStaticMaterial& M : SM->GetStaticMaterials())
            {
                OutSlotNames.Add(M.MaterialSlotName);
                OutSlotMaterials.Add(M.MaterialInterface);
            }
            return true;
        }
        if (const USkeletalMesh* SK = Cast<USkeletalMesh>(Asset))
        {
            for (const FSkeletalMaterial& M : SK->GetMaterials())
            {
                OutSlotNames.Add(M.MaterialSlotName);
                OutSlotMaterials.Add(M.MaterialInterface);
            }
            return true;
        }
        return false;
    }
}

void UMaterialThermalLibrary::ScanAndAssign()
{
    // ADR-0022: fuzzy matching is author-time ONLY. Iterate ScanTargetMeshes; for each
    // slot, a SlotName-field rule hit writes a per-mesh FMeshSlotBinding (rung 2) and a
    // MaterialName-field rule hit writes a global FMaterialBinding (rung 3). Patterns
    // never reach runtime — only the EXACT bindings we write here do. Idempotent: a
    // re-scan adds nothing already present.
    int32 MeshesScanned   = 0;
    int32 MatBindingsAdded = 0;
    int32 SlotBindingsAdded = 0;

    for (const TSoftObjectPtr<UObject>& TargetSoft : ScanTargetMeshes)
    {
        UObject* Asset = TargetSoft.LoadSynchronous();
        if (!Asset) { continue; }

        TArray<FName> SlotNames;
        TArray<UMaterialInterface*> SlotMaterials;
        if (!GatherMeshSlots(Asset, SlotNames, SlotMaterials))
        {
            UE_LOG(LogTemp, Warning,
                TEXT("ScanAndAssign: '%s' is not a Static/Skeletal mesh — skipped."),
                *Asset->GetName());
            continue;
        }
        ++MeshesScanned;

        // ADR-0022 (2026-06-30): a rule may scope to specific meshes. Build the subset
        // that applies to THIS mesh, so the per-slot matcher stays pure (mesh-unaware).
        TArray<FScanRule> ApplicableRules;
        ApplicableRules.Reserve(ScanRules.Num());
        for (const FScanRule& R : ScanRules)
        {
            if (ScanRuleAppliesToMesh(R, Asset)) { ApplicableRules.Add(R); }
        }

        // Find-or-create this mesh's binding entry (rung 2 home).
        FMeshThermalBinding* MeshBinding = nullptr;
        for (FMeshThermalBinding& MB : MeshBindings)
        {
            if (MB.Mesh.Get() == Asset) { MeshBinding = &MB; break; }
        }

        for (int32 i = 0; i < SlotNames.Num(); ++i)
        {
            const FName SlotName = SlotNames[i];
            UMaterialInterface* SlotMat = SlotMaterials[i];

            // --- SlotName-field rule → per-mesh slot binding (rung 2). ---
            const FName SlotType = MatchScanRule(SlotName.ToString(), EMatchField::SlotName, ApplicableRules);
            if (!SlotType.IsNone())
            {
                if (!MeshBinding)
                {
                    FMeshThermalBinding NewMB; NewMB.Mesh = Asset;
                    const int32 Idx = MeshBindings.Add(NewMB);
                    MeshBinding = &MeshBindings[Idx];
                }
                bool bExists = false;
                for (const FMeshSlotBinding& SB : MeshBinding->Slots)
                {
                    if (SB.SlotName == SlotName && SB.TypeName == SlotType) { bExists = true; break; }
                }
                if (!bExists)
                {
                    FMeshSlotBinding SB; SB.SlotName = SlotName; SB.TypeName = SlotType;
                    MeshBinding->Slots.Add(SB);
                    ++SlotBindingsAdded;
                }
            }

            // --- MaterialName-field rule → global material binding (rung 3). ---
            if (SlotMat)
            {
                const FName MatType = MatchScanRule(SlotMat->GetName(), EMatchField::MaterialName, ApplicableRules);
                if (!MatType.IsNone())
                {
                    const TSoftObjectPtr<UMaterialInterface> Soft(SlotMat);
                    bool bExists = false;
                    for (const FMaterialBinding& MBnd : MaterialBindings)
                    {
                        if (MBnd.Material.Get() == SlotMat && MBnd.TypeName == MatType) { bExists = true; break; }
                    }
                    if (!bExists)
                    {
                        FMaterialBinding MBnd; MBnd.Material = Soft; MBnd.TypeName = MatType;
                        MaterialBindings.Add(MBnd);
                        ++MatBindingsAdded;
                    }
                }
            }
        }
    }

    Modify();
    UE_LOG(LogTemp, Log,
        TEXT("ScanAndAssign: %d mesh(es) scanned, %d material binding(s) added, %d mesh-slot binding(s) added."),
        MeshesScanned, MatBindingsAdded, SlotBindingsAdded);
}

void UMaterialThermalLibrary::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
    Super::PostEditChangeChainProperty(PropertyChangedEvent);
    if (!PropertyChangedEvent.Property) { return; }

    // Stamp preset values when a type's ThermalPreset changes (mirrors
    // USemanticPaletteAsset::PostEditChangeChainProperty). ADR-0022.
    if (PropertyChangedEvent.Property->GetFName()
        == GET_MEMBER_NAME_CHECKED(FMaterialTypeEntry, ThermalPreset))
    {
        const int32 Idx = PropertyChangedEvent.GetArrayIndex(
            GET_MEMBER_NAME_CHECKED(UMaterialThermalLibrary, Types).ToString());
        if (Types.IsValidIndex(Idx) && Types[Idx].ThermalPreset != EThermalMaterialPreset::Custom)
        {
            Types[Idx].ApplyThermalPreset(Types[Idx].ThermalPreset);
        }
    }
}
#endif // WITH_EDITOR
