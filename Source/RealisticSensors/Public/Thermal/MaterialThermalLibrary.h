// MaterialThermalLibrary.h — task #76 (built by Plan-2 rung c, Deliverable 1).
// The MATERIAL-TYPE taxonomy (glass / steel / rubber / car-paint), ORTHOGONAL to
// the semantic seg palette (car / building / road). See ADR-0020.
#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Thermal/MaterialThermal.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"  // EThermalMaterialPreset + GetThermalPresetProperties
#include "MaterialThermalLibrary.generated.h"

class UMaterialInterface;

/** Author-time match modes for Scan & Assign. Regex deferred (ADR-0022). */
UENUM(BlueprintType)
enum class EMaterialMatchMode : uint8
{
    Substring  UMETA(DisplayName = "Substring (contains)"),
    Wildcard   UMETA(DisplayName = "Wildcard (* ?)")
};

/** One name pattern and how to match it, ignoring case: what MaterialNameMatchesRule tests. Nothing in
 *  the library stores these: a scan rule (FScanRule) carries its own Pattern and Mode. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FMaterialMatchRule
{
    GENERATED_BODY()

    /** The text to find, ignoring case: a substring (Substring), or a pattern with * and ? that must
     *  match the whole name (Wildcard). Empty never matches. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Type")
    FString Pattern;

    /** How Pattern is matched: as a substring (the default) or as a whole-name * ? pattern. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Type")
    EMaterialMatchMode Mode = EMaterialMatchMode::Substring;
};

/** One material type — PURE VALUE (ADR-0022): a name + its thermal bundle (+ a
 *  preset stamp). "What Chrome IS," not "what is made of Chrome." Bindings (which
 *  surfaces ARE this type) live at their natural key on the library, not here. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FMaterialTypeEntry
{
    GENERATED_BODY()

    /** Stable identity, e.g. "AutomotiveGlass", "Steel", "CarPaint". */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Type")
    FName TypeName;

    /** Stamp helper (mirrors FSemanticClassEntry): picking a preset other than
     *  Custom writes its handbook values into `Thermal`. NOT the runtime truth —
     *  `Thermal` always is. (ADR-0022 shared value-source.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Type")
    EThermalMaterialPreset ThermalPreset = EThermalMaterialPreset::Custom;

    /** Stamp a preset's reference values into `Thermal`. No-op for Custom.
     *  @param Preset  The preset to stamp. Any preset but Custom replaces the whole `Thermal`
     *                 with GetThermalPresetProperties(Preset), so a field the preset does not
     *                 set returns to the struct default. ThermalPreset itself is not changed. */
    void ApplyThermalPreset(EThermalMaterialPreset Preset);

    /** The runtime thermal properties for this type (ε, α, τ, …). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Type",
        meta = (ShowOnlyInnerProperties))
    FMaterialThermal Thermal;
};

/** What a scan rule matches against (ADR-0022). */
UENUM(BlueprintType)
enum class EMatchField : uint8
{
    MaterialName  UMETA(DisplayName = "Material Name"),
    SlotName      UMETA(DisplayName = "Slot Name")
};

/** How a scan rule's MeshFilter is interpreted (ADR-0022). */
UENUM(BlueprintType)
enum class EMeshFilterMode : uint8
{
    /** The default: the rule applies to every scan-target mesh but those MeshFilter lists (all of them
     *  when MeshFilter is empty). */
    Exclude      UMETA(DisplayName = "Exclude these meshes"),
    IncludeOnly  UMETA(DisplayName = "Include only these meshes")
};

/** Author-time scan rule: a pattern over a field → a target type. First match wins.
 *  Patterns NEVER run at runtime — the scan writes exact bindings (ADR-0022). */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FScanRule
{
    GENERATED_BODY()
    /** The text to find, ignoring case: a substring (Substring), or a pattern with * and ? that must
     *  match the whole name (Wildcard). Empty never matches. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Scan") FString Pattern;
    /** How Pattern is matched: as a substring (the default) or as a whole-name * ? pattern. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Scan") EMaterialMatchMode Mode = EMaterialMatchMode::Substring;
    /** What Pattern is tested on, for each slot of each scan-target mesh: the slot's name (the
     *  default; a hit writes a slot binding for that mesh in MeshBindings) or the name of the slot's
     *  material (a hit writes a global binding in MaterialBindings). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Scan") EMatchField Field = EMatchField::SlotName;
    /** The library type a hit binds to (a Types entry's TypeName). A rule with no type is skipped. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Scan") FName TypeName;

    /** How MeshFilter is read: Exclude (the default) applies the rule to every scan-target mesh but the
     *  listed ones, IncludeOnly to the listed ones only. With MeshFilter empty the rule applies to all. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Scan")
    EMeshFilterMode MeshFilterMode = EMeshFilterMode::Exclude;
    // Keyed by asset ref (NOT index) — handles a cross-mesh slot-name collision ("glass" →
    // AutoGlass on the car but WindowGlass on a building). (ADR-0022, 2026-06-30.)
    /** Optional mesh scope: the meshes MeshFilterMode excludes or keeps, by asset. Empty = the rule
     *  applies to all ScanTargetMeshes. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Scan")
    TArray<TSoftObjectPtr<UObject>> MeshFilter;
};

// Rung 3 — global material→type binding (the refactor of SourceMaterials, ADR-0022).
// "All chrome reads as Chrome," everywhere it appears.
/** One material bound to a library type, everywhere it appears: every slot showing it renders as
 *  that type, unless the slot's override or a mesh binding decides first. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FMaterialBinding
{
    GENERATED_BODY()
    /** The bound material. A slot whose material is this one, or a material instance whose parent
     *  chain reaches it, renders as TypeName, unless the slot's override or a mesh binding decided
     *  first. Only a material already loaded is matched: nothing here loads one. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Binding") TSoftObjectPtr<UMaterialInterface> Material;
    /** The library type the material renders as (a Types entry's TypeName). None skips the binding; a
     *  name no type has falls through to the actor's own thermal values. When two bindings name one
     *  material, the later one wins. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Binding") FName TypeName;
};

/** A slot key → type within one mesh (reuses the SlotKeyResolve model — name=group,
 *  else index). ADR-0022 rung 2. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FMeshSlotBinding
{
    GENERATED_BODY()
    /** The slot name: the binding covers every slot of that name on the mesh, compared ignoring case.
     *  None: SlotIndex is used instead. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Binding") FName SlotName;
    /** The slot index, used only when SlotName is None. ClampMin limits it in the editor only; a
     *  negative index covers no slot. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Binding", meta=(ClampMin="0")) int32 SlotIndex = 0;
    /** The library type these slots render as (a Types entry's TypeName). A name no type has falls
     *  through to the material binding, then to the actor's own thermal values. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Binding") FName TypeName;
};

// Rung 2 — per mesh asset binding. One entry per mesh; N meshes = N entries. The
// binding applies to EVERY placed instance of that mesh asset (ADR-0022).
/** One mesh asset's slot bindings: which of its slots render as which library type, on every placed
 *  instance of it. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FMeshThermalBinding
{
    GENERATED_BODY()
    /** The mesh asset (static or skeletal) these slot bindings belong to; they apply to every placed
     *  instance of it. Only the first MeshBindings entry for a mesh is read. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Binding") TSoftObjectPtr<UObject> Mesh;
    /** This mesh's slot bindings. For each slot the first binding that covers it decides. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Binding") TArray<FMeshSlotBinding> Slots;
};

/** Curated library of material types + the bindings that map scene surfaces to them.
 *  Type = pure value; bindings live at their natural key (material / mesh-slot),
 *  ADR-0022. Panel order: scan config first, then bindings, then the type values. */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UMaterialThermalLibrary : public UDataAsset
{
    GENERATED_BODY()

public:
#if WITH_EDITOR
    /** Author-time sweep: scan ScanTargetMeshes' slots with ScanRules and write the
     *  resulting material (rung 3) / mesh-slot (rung 2) bindings — idempotent;
     *  fuzzy patterns stay author-time, only exact bindings reach runtime (ADR-0022). */
    UFUNCTION(CallInEditor, Category = "Material Thermal Library")
    void ScanAndAssign();
#endif

    /** The thermal values a preset stamps, for SCRIPT authoring (editor Python that builds Types): a library
     *  serialises its own values, so a script must write them, and FMaterialTypeEntry::ApplyThermalPreset is a
     *  struct method no script can call. Set the entry's ThermalPreset too, so the stamp is recorded.
     *  @param Preset  The material preset.
     *  @return The preset's thermal values; Custom returns the struct defaults with SolarAbsorptivity 0.5. */
    UFUNCTION(BlueprintPure, Category = "Material Thermal Library")
    static FMaterialThermal ThermalForPreset(EThermalMaterialPreset Preset);

    // Panel order pinned via DisplayPriority in ONE category so the asset reads
    // top-to-bottom: scan config → bindings → type values (ADR-0022, 2026-06-30).
#if WITH_EDITORONLY_DATA
    /** The meshes Scan & Assign reads (ADR-0022): each static or skeletal mesh here is loaded and its
     *  slots matched against ScanRules. Another asset is skipped with a Warning, one that does not
     *  load with none. */
    UPROPERTY(EditAnywhere, Category="Material Thermal Library", meta=(DisplayPriority=10))
    TArray<TSoftObjectPtr<UObject>> ScanTargetMeshes;

    // FIXME: a re-scan after a rule's TypeName changed ADDS a binding beside the old one instead of
    // replacing it: ScanAndAssign's "already present" test compares the slot (or material) AND the
    // type (MaterialThermalLibraryEditor.cpp:102-112 and :122-131). For a slot the OLD type keeps
    // winning, since ResolveMeshSlotType returns the first binding that covers the slot
    // (MaterialThermalLibrary.cpp:45-50); for a material the new one wins, since BuildReverseMap's
    // TMap::Add keeps the later (:24-35). Until fixed, delete the stale slot binding by hand.
    /** Author-time rules → bindings. MaterialName hits write MaterialBindings;
     *  SlotName hits write MeshBindings. First matching rule wins (ADR-0022).
     *  Changing a rule's type and scanning again leaves the old slot binding in force (a known bug). */
    UPROPERTY(EditAnywhere, Category="Material Thermal Library", meta=(DisplayPriority=20))
    TArray<FScanRule> ScanRules;
#endif

    // Rung 3 — global material→type bindings (the home the scan writes for
    // MaterialName hits; the runtime reverse-map is built from these).
    /** Material → type bindings, used wherever the material appears; checked after slot overrides and
     *  mesh bindings. Scan & Assign writes its MaterialName hits here. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Thermal Library", meta=(DisplayPriority=30))
    TArray<FMaterialBinding> MaterialBindings;

    // Rung 2 — per mesh asset slot bindings (the home the scan writes for
    // SlotName hits). One entry per mesh asset.
    /** Per mesh asset slot → type bindings, one entry per mesh; checked after slot overrides and before
     *  material bindings. Scan & Assign writes its SlotName hits here. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Thermal Library", meta=(DisplayPriority=40))
    TArray<FMeshThermalBinding> MeshBindings;

    /** The material-type value table (pure value — no bindings, ADR-0022). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Material Thermal Library", meta=(DisplayPriority=50))
    TArray<FMaterialTypeEntry> Types;

    /** Build a fast exact reverse map: every MaterialBinding material loaded NOW →
     *  its TypeName. Soft refs are resolved with .Get() — unloaded refs are skipped,
     *  never loaded, so the map is true only for the moment it was built: build it
     *  again to pick up a bound material that loaded since. (ADR-0022 rung 3.)
     *  @param OutMap  Reset, then filled with material -> TypeName. A binding whose TypeName is
     *                 None is skipped; when two bindings name one material, the later one's
     *                 TypeName is kept. */
    void BuildReverseMap(TMap<const UMaterialInterface*, FName>& OutMap) const;

    /** Resolve a slot to a TypeName via MeshBindings for the given mesh asset
     *  (ADR-0022 rung 2). Name = group (every slot with that MaterialSlotName),
     *  else single index. NAME_None on miss (no binding for this mesh / slot).
     *  @param MeshAsset  The mesh asset, compared by pointer with each binding's Mesh as loaded
     *                    now (an unloaded binding never matches); null gives NAME_None. Only the
     *                    FIRST MeshBindings entry for this mesh is read.
     *  @param SlotNames  The mesh's slot names by index, for name-keyed slot bindings (compared
     *                    as FNames, so ignoring case).
     *  @param SlotIndex  The slot to resolve.
     *  @return The TypeName of the first slot binding that covers SlotIndex; NAME_None when
     *          none does. */
    FName ResolveMeshSlotType(const UObject* MeshAsset, const TArray<FName>& SlotNames, int32 SlotIndex) const;

    /** Find the FMaterialTypeEntry for a TypeName, or nullptr.
     *  @param TypeName  The type's name, compared as an FName, so ignoring case.
     *  @return The first entry in Types with that name; nullptr when none has it. */
    const FMaterialTypeEntry* FindType(FName TypeName) const;

    /** Pick the per-slot FMaterialThermal by precedence:
     *  explicit override type ← library-resolved type ← actor default.
     *  @param OverrideType  The slot's explicit override type; NAME_None for none.
     *  @param LibraryType   The type the library resolved for the slot; NAME_None for none.
     *  @param ActorDefault  The actor's own thermal values.
     *  @return The Thermal of OverrideType when FindType finds it, else of LibraryType when
     *          FindType finds it, else ActorDefault. A name with no entry falls through. */
    FMaterialThermal ResolveSlotThermal(FName OverrideType, FName LibraryType,
                                        const FMaterialThermal& ActorDefault) const;

    /** A library saved before WaterHold_mm was there takes it from each type's preset (FillWaterHoldFromPreset). */
    virtual void PostLoad() override;

#if WITH_EDITOR
    /** Stamp a type's preset into its `Thermal` when ThermalPreset changes (ADR-0022). */
    virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
#endif
};

/** Resolve a slot material to a material-type name using the prebuilt reverse map.
 *  Walks the instance Parent chain so a runtime MID (or a project MI) matches the
 *  cooked ancestor that was registered. Returns NAME_None on miss. Free function so
 *  it is trivially unit-testable without a UMaterialThermalLibrary instance.
 *  @param SlotMaterial  The slot's material; null gives NAME_None.
 *  @param ReverseMap    The map BuildReverseMap built.
 *  @return The TypeName of the first material in the chain (SlotMaterial, then each
 *          UMaterialInstance's Parent) that the map holds; NAME_None when none is. */
REALISTICSENSORS_API FName ResolveTypeForMaterial(
    const UMaterialInterface* SlotMaterial,
    const TMap<const UMaterialInterface*, FName>& ReverseMap);

/** Author-time only: does an asset name satisfy a single rule? Case-insensitive.
 *  @param AssetName  The name to test.
 *  @param Rule       The rule: Substring matches when AssetName contains Pattern, Wildcard
 *                    when it matches Pattern's * and ?.
 *  @return true when the name matches, ignoring case; false when it does not or Pattern is
 *          empty. */
REALISTICSENSORS_API bool MaterialNameMatchesRule(const FString& AssetName, const FMaterialMatchRule& Rule);

/** Author-time only: the FIRST scan rule whose Field == QueryField and whose pattern
 *  matches Name → its TypeName; NAME_None if none match. Rule order = precedence
 *  (first-wins). Pure (no asset registry) so it is unit-testable. (ADR-0022.)
 *  @param Name        The slot or material name to test.
 *  @param QueryField  Which field Name is; only rules for that field are considered.
 *  @param Rules       The rules, in precedence order. A rule whose TypeName is None is
 *                     skipped.
 *  @return The TypeName of the first considered rule whose pattern matches Name (as
 *          MaterialNameMatchesRule: ignoring case, an empty pattern never matches);
 *          NAME_None when none does. */
REALISTICSENSORS_API FName MatchScanRule(
    const FString& Name, EMatchField QueryField, const TArray<FScanRule>& Rules);

/** Author-time only: does a scan rule apply to a given mesh asset? Empty MeshFilter →
 *  applies to all; otherwise Exclude (default) = everything NOT listed / IncludeOnly =
 *  only the listed asset refs. Pure (no asset registry) so it is unit-testable.
 *  (ADR-0022 mesh-scope, 2026-06-30.)
 *  @param Rule       The rule whose MeshFilter and MeshFilterMode are read.
 *  @param MeshAsset  The mesh asset. A MeshFilter entry lists it when the entry's loaded object
 *                    (TSoftObjectPtr::Get) is this pointer, so an entry that is not loaded
 *                    lists nothing but a null MeshAsset.
 *  @return true when MeshFilter is empty; otherwise, for IncludeOnly, whether MeshAsset is
 *          listed, and for Exclude, whether it is not. */
REALISTICSENSORS_API bool ScanRuleAppliesToMesh(const FScanRule& Rule, const UObject* MeshAsset);

namespace RS::Thermal
{
    /** The types of a library that take the absorption detail though their colour misleads (ADR-0058): the preset
     *  recorded in the entry stamps an AbsorptionDetail of 0 (leaves, skin, glass, water), and the entry's is not 0. So
     *  reads a library saved before that field existed. A Custom entry says nothing of what it is, and is not named.
     *  @param Types  The library's entries. One without a name is skipped: no surface reads it.
     *  @return Their type names, in the table's order. */
    REALISTICSENSORS_API TArray<FString> TypesWithMisleadingDetail(TConstArrayView<FMaterialTypeEntry> Types);

    /** The same of a palette's classes.
     *  @param Classes  The palette's entries. One without a name is skipped.
     *  @return Their class names, in the table's order. */
    REALISTICSENSORS_API TArray<FString> TypesWithMisleadingDetail(TConstArrayView<FSemanticClassEntry> Classes);
}
