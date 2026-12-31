#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Thermal/MaterialThermal.h"
#include "SemanticPaletteAsset.generated.h"

// ============================================================================
// Thermal Material Presets
// ============================================================================

/**
 * EThermalMaterialPreset
 *
 * Predefined thermal material properties from standard emissivity reference tables.
 * Selecting a preset stamps its values into the thermal fields. Selecting Custom
 * enables manual editing.
 *
 * Sources: FLIR thermal imaging reference, NASA thermal data, engineering handbooks.
 */
UENUM(BlueprintType)
enum class EThermalMaterialPreset : uint8
{
    Custom              UMETA(DisplayName = "Custom"),

    //~ Theoretical
    Blackbody           UMETA(DisplayName = "Blackbody (ε=1.0)"),

    //~ Organic / Living
    Skin                UMETA(DisplayName = "Skin (human/animal)"),
    Vegetation          UMETA(DisplayName = "Vegetation"),

    //~ Natural
    Water               UMETA(DisplayName = "Water"),
    Ice                 UMETA(DisplayName = "Ice / Snow"),
    Soil                UMETA(DisplayName = "Soil / Earth"),
    Stone               UMETA(DisplayName = "Stone / Rock"),   // ADR-0033 follow-up: the 2220-tiu row's home

    //~ Construction
    Asphalt             UMETA(DisplayName = "Asphalt"),
    Concrete            UMETA(DisplayName = "Concrete"),
    Brick               UMETA(DisplayName = "Brick"),
    Plaster             UMETA(DisplayName = "Plaster / Stucco"),
    Wood                UMETA(DisplayName = "Wood"),
    Glass               UMETA(DisplayName = "Glass"),

    //~ Synthetics
    Plastic             UMETA(DisplayName = "Plastic"),
    Rubber              UMETA(DisplayName = "Rubber"),
    Fabric              UMETA(DisplayName = "Fabric / Textile"),

    //~ Paints / Coatings
    PaintBlack          UMETA(DisplayName = "Paint - Black"),
    PaintWhite          UMETA(DisplayName = "Paint - White"),

    //~ Metals
    AluminumPolished    UMETA(DisplayName = "Aluminum - Polished"),
    AluminumOxidized    UMETA(DisplayName = "Aluminum - Oxidized"),
    SteelPolished       UMETA(DisplayName = "Steel - Polished"),
    SteelOxidized       UMETA(DisplayName = "Steel - Oxidized / Rusty"),
    CopperPolished      UMETA(DisplayName = "Copper - Polished"),
    IronCast            UMETA(DisplayName = "Iron - Cast"),

    //~ Special
    SkyLWIR             UMETA(DisplayName = "Sky (LWIR background)")
};

/** Get the FMaterialThermal bundle for a preset. Returns generic defaults for
 *  EThermalMaterialPreset::Custom. Used by FSemanticClassEntry::ApplyThermalPreset
 *  and by editor stamping in PostEditChangeChainProperty.
 *  @param Preset  The preset; a value with no case of its own is treated as Custom.
 *  @return The preset's reference values over FMaterialThermal's defaults; for Custom, those
 *          defaults with SolarAbsorptivity 0.5 instead of the struct's 0.7. */
REALISTICSENSORS_API FMaterialThermal GetThermalPresetProperties(EThermalMaterialPreset Preset);

/** Say how much rain stays on a material that was saved before FMaterialThermal::WaterHold_mm was there: its preset's.
 *  @param Thermal  The values; changed only where WaterHold_mm is below 0.
 *  @param Preset   The preset recorded beside them; Custom says nothing. */
REALISTICSENSORS_API void FillWaterHoldFromPreset(FMaterialThermal& Thermal, EThermalMaterialPreset Preset);

// ============================================================================
// Semantic Class Entry
// ============================================================================

/**
 * Single class entry in a semantic palette.
 * Maps a stencil ID (0-255) to a human-readable name, visualization color,
 * and thermal properties.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FSemanticClassEntry
{
    GENERATED_BODY()

    /** Stencil buffer value (0-255). Must be unique within a palette. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic",
        meta = (ClampMin = "0", ClampMax = "255"))
    uint8 ClassID = 0;

    /** Human-readable class name. Used for metadata export and tag matching. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic")
    FString ClassName;

    /** Visualization color for colorized output. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic")
    FColor Color = FColor::Black;

    // ========================================================================
    // Thermal Properties
    // ========================================================================

    /** Stamp helper. Picking a preset (other than Custom) writes that
     *  material's reference values into `Thermal` below — ε, α, τ-preset,
     *  T-offset, micro-variation, Tier-2 physics. After stamping you can edit
     *  any field freely; the enum is just a starting-point picker, NOT the
     *  runtime source of truth. `Thermal` is always what's used at runtime.
     *  (Set to Custom if you authored values from scratch and don't want a
     *  preset label.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal")
    EThermalMaterialPreset ThermalPreset = EThermalMaterialPreset::Custom;

    /** The class's thermal properties — the **runtime source of truth**. Always
     *  visible + editable. Picking a `ThermalPreset` above stamps sensible
     *  starting values in here; you then tweak as needed. ε, α, τ-preset,
     *  T-offset, the fixed-temperature escape, micro-variation (ADR-0010),
     *  Tier-2 physics. See `Thermal/MaterialThermal.h`. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ShowOnlyInnerProperties))
    FMaterialThermal Thermal;

    /** Stamp a preset's reference values into `Thermal`. No-op for Custom.
     *  @param Preset  The preset, stored in ThermalPreset whatever it is; for any preset but
     *                 Custom, `Thermal` is replaced whole by GetThermalPresetProperties(Preset),
     *                 discarding edits made to it. */
    void ApplyThermalPreset(EThermalMaterialPreset Preset);

    /** The runtime thermal properties for this class. Returns `Thermal`
     *  directly — the inline struct is authoritative (the preset enum is only
     *  a stamp helper).
     *  @return A copy of `Thermal`. */
    FMaterialThermal GetEffectiveMaterialThermal() const;

    FSemanticClassEntry() = default;
    FSemanticClassEntry(uint8 InID, const FString& InName, FColor InColor)
        : ClassID(InID), ClassName(InName), Color(InColor) {}
};

/**
 * USemanticPaletteAsset
 *
 * Data asset defining semantic class definitions for segmentation and thermal sensors.
 * Each entry maps a stencil ID to a name, visualization color, and thermal properties.
 *
 * Built-in palettes are defined as subclasses (e.g., USemanticPaletteAsset_CARLA).
 * Users can create custom palettes in the Content Browser:
 *   Right-click > Miscellaneous > Data Asset > SemanticPaletteAsset
 */
UCLASS(BlueprintType)
class REALISTICSENSORS_API USemanticPaletteAsset : public UDataAsset
{
    GENERATED_BODY()

public:
    USemanticPaletteAsset();

    /** A palette saved before WaterHold_mm was there takes it from each class's preset (FillWaterHoldFromPreset). */
    virtual void PostLoad() override;

#if WITH_EDITOR
    /** The editor's add (ArrayAdd on Classes) gives the new entry one above the highest other
     *  ClassID, else (255 is taken) the lowest ID no other entry has, and its automatic color; with
     *  all 256 IDs taken the add is refused (the entry removed, with an Error). A ThermalPreset
     *  change stamps the preset's values. Test: RealisticSensors.Palette.ClassIds.EditorAddNeverWraps.
     *  @param PropertyChangedEvent  The edit. */
    virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
    /** Asset validation: one error per ClassID that two or more entries share (DescribeDuplicateClassIDs).
     *  Test: RealisticSensors.Palette.ClassIds.DuplicatesAreInvalid.
     *  @param Context  Receives the errors.
     *  @return Invalid with a duplicate; else Valid. */
    virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif

    /** Display name for this palette. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic")
    FString PaletteName;

    /** Description or provenance notes. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic", meta = (MultiLine = true))
    FString Description;

    /** Class definitions. Each entry must have a unique ClassID: asset validation (IsDataValid)
     *  reports a duplicate, and a sensor initialized with one logs an Error (LogDuplicateClassIDs). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic",
        meta = (TitleProperty = "ClassName"))
    TArray<FSemanticClassEntry> Classes;

    // ========================================================================
    // Color Distribution
    //
    // Color is COSMETIC. It reaches only the colorized image output, the
    // visualization render target, and the class_list block in sensor_config.json.
    // No stencil value, thermal property, or exported class ID depends on it, and
    // every capture records its own colors — so a palette recolored today can
    // still be matched against an older capture by re-colorizing from its class IDs.
    // ========================================================================

    /**
     * Protects this palette from RedistributeClassColors. Default ON, which matters
     * for the palettes that ship with the plugin: CARLA and Cityscapes colors are
     * PUBLISHED EXTERNAL CONVENTIONS, not our choice, and silently reassigning them
     * would produce output that claims to follow a standard while not following it.
     *
     * The lock gates the bulk redistribute ONLY. Editing a single entry's color by
     * hand is always allowed, and a newly added class still gets an automatic color
     * (that only fills in a blank, so it cannot destroy anything).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic|General")
    bool bLockColors = true;

    /**
     * Spread every class's color evenly for maximum visual separation, then log the
     * resulting minimum perceptual distance.
     *
     * Ordered by ClassID, not by row order, so the palette does not repaint when rows
     * are dragged around and two palettes with the same IDs agree.
     *
     * Use this after renumbering classes: an entry's automatic color is a function of
     * its ClassID, so renumbering leaves colors attached to the OLD numbers and the
     * palette quietly stops matching its own distribution.
     *
     * Refuses to run while bLockColors is set.
     */
    UFUNCTION(CallInEditor, BlueprintCallable, Category = "Semantic|General")
    void RedistributeClassColors();

    // ========================================================================
    // Class ID Renumbering
    //
    // UNLIKE COLOR, ClassID IS THE DATA. It is the stencil value written into the
    // custom-depth buffer, the number stored in every pixel of the class raster, and
    // the value RS_Seg= tags resolve to. Renumbering a palette therefore:
    //   - makes existing captures disagree with it (a capture's "class 6" was a
    //     different class), and
    //   - silently breaks any ID hardcoded in a Blueprint, a render_api config, or a
    //     downstream fixture.
    // Nothing warns you, because a stale number is still a valid number.
    //
    // Renumber while BUILDING a palette; never after captures exist against it.
    //
    // This is not hypothetical. On 2026-08-05, hours after this tool was added, a palette
    // was renumbered between two captures of the same scene: Pallet moved 14 -> 16 and
    // ForkLiftForks 18 -> 8. Nothing failed, nothing warned. It surfaced only because a
    // design document quoting the old numbers suddenly disagreed with the data, and the
    // disagreement was at first misread as the DOCUMENT being stale rather than the
    // palette having moved. Had the two captures been compared as data instead, the
    // classes would have silently swapped identities.
    // ========================================================================

    /**
     * Protects this palette from RenumberClassIDsInListOrder. Default ON, and separate
     * from bLockColors on purpose: unlocking a palette to redistribute its colors (a
     * cosmetic change) must not also arm a renumber (a data change).
     *
     * CARLA and Cityscapes IDs are published external conventions — CARLA's class 7 IS
     * Road to every consumer of that standard — so renumbering them is worse than
     * recoloring them.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Semantic|General")
    bool bLockClassIDs = true;

    /**
     * Renumber classes 1..N following the order rows appear in the array, closing any
     * gaps and resolving duplicate IDs. The entry with ID 0 keeps it wherever it sits:
     * 0 is the reserved "unlabeled" sentinel, not an ordinary class.
     *
     * Intended flow when authoring a palette: arrange the rows, renumber, then
     * RedistributeClassColors — color derives from ClassID, so renumbering leaves
     * every color attached to the old numbering.
     *
     * Logs the complete old -> new mapping. That log is the only record of what moved,
     * and you need it to fix anything that referenced the old numbers.
     *
     * Refuses to run while bLockClassIDs is set.
     */
    UFUNCTION(CallInEditor, BlueprintCallable, Category = "Semantic|General")
    void RenumberClassIDsInListOrder();

    /**
     * Smallest perceptual distance (CIE76 ΔE, in CIELAB) between any two class colors,
     * ignoring class 0. Roughly: under 10 two classes are near-indistinguishable, 20+ is
     * comfortably distinct. Returns 0 when there are fewer than two colors to compare.
     *
     * ΔE rather than RGB distance because RGB distance does not match what an eye sees —
     * greens crowd together and blues spread apart, which is exactly how a palette ends
     * up with several "different" greens nobody can tell apart.
     *
     * @return The smallest ΔE between two class colors; 0 with fewer than two non-zero classes.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Semantic|General")
    float GetMinColorDeltaE() const;

    // ========================================================================
    // Lookup Helpers
    // ========================================================================

    /** Find class ID by name (case-insensitive, trimmed). Returns -1 if not found.
     *  @param Name  The class name to look up.
     *  @return The ID of the first class with that name (0..255); -1 when none has it. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Semantic")
    int32 FindClassIDByName(const FString& Name) const;

    /** Get color for a class ID. Returns black if not found.
     *  @param ClassID  The class ID, 0..255.
     *  @return The class's color as authored in the palette; black (alpha 255) when no class has
     *          that ID. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Semantic")
    FColor GetColorForClassID(uint8 ClassID) const;

    /** Get class name for a class ID. Returns empty string if not found.
     *  @param ClassID  The class ID, 0..255.
     *  @return The class's name as authored; empty when no class has that ID. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Semantic")
    FString GetClassNameForID(uint8 ClassID) const;

    /** Every ClassID two or more entries share, described for a reader (testbed 2.1i).
     *  ClassID is EditAnywhere and BlueprintReadWrite, and the array's Duplicate copies an entry's
     *  ID (Insert adds a default entry, which the editor's add numbers like any other), so a
     *  duplicate can still be authored; asset validation reports it.
     *  @return One line per duplicated ID, in ID order: "ClassID 3 is used by 2 entries: 'Car',
     *          'Truck'" (the entries in row order); empty when every ID is unique. */
    TArray<FString> DescribeDuplicateClassIDs() const;

    /** Log one Error naming every duplicated ClassID (DescribeDuplicateClassIDs), for a sensor
     *  that initializes with this palette: its LUTs (BuildColorLUT, BuildThermalLUT) take the LAST
     *  entry of an ID while GetClassNameForID (the name in the instance records) and
     *  GetColorForClassID take the FIRST, so one ID is drawn with one entry's colour and thermal
     *  values and named after another. The sensor still initializes.
     *  Test: RealisticSensors.Palette.ClassIds.SensorInitNamesDuplicates.
     *  @param SensorName  The sensor, named in the Error.
     *  @return true when there was a duplicate (and the Error was logged). */
    bool LogDuplicateClassIDs(const FString& SensorName) const;

    /** Populate a 256-entry color LUT from this palette.
     *  @param OutLUT  Receives, per class ID, that class's color with alpha forced to 255; opaque
     *                 black for an ID no class has. With two entries of one ID the last one wins
     *                 (GetColorForClassID returns the first). */
    void BuildColorLUT(FColor OutLUT[256]) const;

    /** Populate 256-entry thermal LUTs from this palette.
     *  Each class's `Thermal` is read as stored (GetEffectiveMaterialThermal): it is the source
     *  of truth and the preset only stamps it, so presets are not resolved here.
     *  Every array is indexed by class ID; an ID no class has gets 20, 0.95, false and 0.5. With
     *  two entries of one ID the last one wins.
     *  @param OutTemperature        Receives each class's FixedTemperature_C, deg C (written for
     *                               every class; meaningful only where OutFixed is true).
     *  @param OutEmissivity         Receives each class's Emissivity.
     *  @param OutFixed              Receives each class's bFixedTemperature.
     *  @param OutSolarAbsorptivity  Receives each class's SolarAbsorptivity. */
    void BuildThermalLUT(float OutTemperature[256], float OutEmissivity[256],
                         bool OutFixed[256], float OutSolarAbsorptivity[256]) const;
};

// ============================================================================
// Built-in Palettes
// ============================================================================

/** CARLA-compatible palette (29 classes, IDs 0-28). */
UCLASS(BlueprintType)
class REALISTICSENSORS_API USemanticPaletteAsset_CARLA : public USemanticPaletteAsset
{
    GENERATED_BODY()
public:
    USemanticPaletteAsset_CARLA();
};

/** Cityscapes evaluation palette (19 eval classes + void, IDs 0-19). */
UCLASS(BlueprintType)
class REALISTICSENSORS_API USemanticPaletteAsset_Cityscapes : public USemanticPaletteAsset
{
    GENERATED_BODY()
public:
    USemanticPaletteAsset_Cityscapes();
};
