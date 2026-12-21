#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/CameraSensorBase.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "Core/SensorOutputTypes.h"
#include "Control/ThermalEnvironment.h"   // FThermalEnvironment (resolved per-capture from the world)
#include "Control/ThermalWorldSubsystem.h" // EThermalOwnerPhysicsClock (snapshotted per capture)
#include "Thermal/MaterialThermalLibrary.h"   // ADR-0020: per-slot material-type taxonomy
#include "Thermal/ThermalBranchTable.h"       // branch mode's index rows (FIndexBuilder)
#include "Thermal/ThermalLevelRegistry.h"     // FThermalLevelKey — the world-side level each MID reads
#include "Thermal/ThermalMotionHold.h"        // ADR-0055: moving meshes held still for the distance picture
#include "Thermal/ThermalSky.h"               // ADR-0032: FSkyTiltTable, the per-capture eps_w(β) table
#include "Thermal/ThermalStageTiming.h"       // per-capture stage clock
#include "ThermalSensor.generated.h"

class UMaterialParameterCollection;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UTextureRenderTarget2D;
class UTexture2D;
class UTexture;
class FSensorAsyncReadback;
class UThermalObjectComponent;

// ============================================================================
// Source Mode (M3.10)
// ============================================================================

/**
 * EThermalSourceMode
 *
 * Selects how the per-pixel (ε, α_s, T) fields are sourced for the thermal
 * compute. Stencil mode (default, existing behavior) reads stencil byte from
 * a post-process material and looks up class properties in a 256-entry LUT.
 * Material mode adds a dual-pass render with material override: every visible
 * actor's material is swapped to a shared M_ThermalPass parent during a
 * second CaptureScene call; per-actor MIDs deliver per-pixel thermal data
 * (single-channel temperature texture for sub-mesh variation, scalar params
 * for actor-level constants).
 *
 * Stefan-Boltzmann compute, NETD noise, and all output formats are identical
 * between modes — only the data acquisition differs.
 */
UENUM(BlueprintType)
enum class EThermalSourceMode : uint8
{
    /** Stencil-class lookup (default; existing behavior). */
    Stencil    UMETA(DisplayName = "Stencil (per-class LUT, existing)"),

    /** Material-driven dual-pass with per-actor MIDs (M3.10). */
    Material   UMETA(DisplayName = "Material (per-actor MIDs, M3.10)"),

    /** No swap: the scene's own materials carry a switch and a thermal side (the scene tool,
     *  Content/Python/thermal_branch_scene.py, adds them), which this sensor's own view turns on with a post-process
     *  user flag; every value comes from the plugin's table (Thermal/ThermalBranchTable.h), heat sources included,
     *  except an object's heat-pattern texture, which a private copy of its material carries (made once, at the first
     *  resolve that sees it). The per-actor and pooled value sets are material mode's, unchanged; only the way they
     *  reach the pixel differs. Several sensors of a world share its rows. A see-through slot draws solid through its
     *  switch. A component that draws a material with no switch is left out of the thermal picture (counted and named
     *  once in the log). The capture draws everything but what it leaves out, so an object that has no component (a
     *  world packed by FastGeo) is drawn, by its material's kind; with untagged objects hidden it is not.
     *  TODO(thermal-branch): a working name; the final name is chosen before this mode replaces Material. */
    Branch     UMETA(DisplayName = "Branch (scene materials switch on the thermal view; no swap)"),
};

namespace RS::Thermal
{
    /** Whether a source mode keeps material mode's pass instances (MIDs, bindings, member levels): Material draws
     *  through them, Branch reads their values into its table.
     *  @param Mode  The sensor's source mode.
     *  @return True for Material and Branch, false for Stencil. */
    inline bool UsesPassInstances(EThermalSourceMode Mode)
    {
        return Mode == EThermalSourceMode::Material || Mode == EThermalSourceMode::Branch;
    }
}

/**
 * EUntaggedFallback
 *
 * Material-mode only: how do actors WITHOUT a per-actor MID binding (no
 * RS_Thermal= and no RS_ThermalTex= tag) render?
 *
 * StencilClass (default) preserves the existing class-stencil semantics — an
 * actor with RS_Seg=Pedestrian still appears at 37 °C in material mode.
 * Per-class MIDs are pre-built from the palette at sensor init.
 *
 * Ambient is the simpler opt-out — every untagged actor is one shared MID at
 * default scalars (ε=0.95, α_s=0.5, T = ambient + solar).
 *
 * Hide skips untagged actors entirely. The capture switches to
 * PRM_UseShowOnlyList; only meshes with per-actor bindings render. Untagged
 * pixels come back as the RT clear color (A=0 → NaN sentinel → "no thermal
 * data" in the EXR/colorized output). Useful for ML training masks (only the
 * subjects you tagged are visible) and for sensor-of-interest visualization.
 */
UENUM(BlueprintType)
enum class EUntaggedFallback : uint8
{
    /** Untagged actors render via per-class MID derived from their stencil. */
    StencilClass   UMETA(DisplayName = "Stencil-class fallback (palette-aware)"),

    /** Untagged actors share one ambient MID (uniform background). */
    Ambient        UMETA(DisplayName = "Uniform ambient fallback"),

    /** Untagged actors are excluded from the thermal pass entirely. */
    Hide           UMETA(DisplayName = "Hide untagged (tagged-only mask)"),
};

// EThermalSpectralMode — the radiance fidelity ladder.
//
// Selects P(T,band) in the radiance integral L = ε·P(T_surf) + (1−ε)·P(T_env).
// One code path; only the band integrator changes (CONTEXT.md § radiance ladder).
//
// RGrey (default, existing behavior) — P = σT⁴ (all of LWIR, closed form). The
//   degenerate K=1 case, NOT a defect; the loose-pipeline default.
// RBand — P = ∫_band B(λ,T)dλ via a Widger-Woodall in-band LUT keyed on T
//   (BandLowMicrons … BandHighMicrons). Gives true MWIR-vs-LWIR contrast. ε is
//   still one float (the single-band flat default; per-band ε is a later rung).
/** How the sensor turns a temperature into radiance, P(T) in L = ε·P(T_surf) + (1−ε)·P(T_env):
 *  RGrey (default) σT⁴ over all of LWIR; RBand the in-band Planck radiance over
 *  BandLowMicrons…BandHighMicrons, for MWIR-vs-LWIR contrast. ε is one float in both. */
UENUM(BlueprintType)
enum class EThermalSpectralMode : uint8
{
    /** Graybody σT⁴ over all of LWIR (default; existing behavior). */
    RGrey   UMETA(DisplayName = "R-grey (graybody σT⁴, existing)"),

    /** In-band Planck radiance over [BandLow,BandHigh]µm (Widger-Woodall LUT). */
    RBand   UMETA(DisplayName = "R-band (in-band Planck, LWIR/MWIR contrast)"),
};

/**
 * EThermalDeadPixelMode — what a dead detector site reads (Plan 2 Slice 2).
 * Dead sites are a frozen fixed pattern (FixedPatternSeed); see FThermalConfig
 * and FThermalDetectorStack::ApplyImage.
 */
UENUM(BlueprintType)
enum class EThermalDeadPixelMode : uint8
{
    /** Stuck at MinDisplayTemp_C (default — a recognisable cold dead pixel). */
    StuckCold UMETA(DisplayName = "Stuck cold (MinDisplayTemp_C)"),
    /** Stuck at MaxDisplayTemp_C (a hot dead pixel). */
    StuckHot  UMETA(DisplayName = "Stuck hot (MaxDisplayTemp_C)"),
    /** No reading — NaN (a truly masked-out pixel for analysis pipelines). */
    Dead      UMETA(DisplayName = "Dead (NaN, masked out)"),
};

/**
 * EThermalDisplayMode — how the [min,max] display window for temperature channels
 * is chosen (Plan 2 rung (b), the Display leg). Maps to FThermalDisplay::EWindowMode.
 */
UENUM(BlueprintType)
enum class EThermalDisplayMode : uint8
{
    /** Static [MinDisplayTemp_C, MaxDisplayTemp_C] window (legacy default). */
    Manual UMETA(DisplayName = "Manual (fixed window)"),
    /** Auto-gain: percentile-clip of the scene per frame (robust to dead/hot outliers). */
    AGC    UMETA(DisplayName = "AGC (auto-gain, percentile-clip)"),
};

// ============================================================================
// Thermal Configuration
// ============================================================================

/** A thermal sensor's settings: its palette, material library and source mode, the appearance and
 *  display of its outputs, the detector's noise and fixed pattern, the spectral mode, how actors
 *  are labelled from tags, and material mode's assets and fallbacks. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalConfig
{
    GENERATED_BODY()

    /** The data asset (thermal properties per class) this sensor asks for. Empty (the default) means its world's,
     *  USensorWorldSubsystem::LabelPalette, which every sensor of a world shares (RS ADR-0051 decision 2); a set value
     *  that is not the world's asset refuses the sensor's start, and one equal to it is accepted. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal")
    TObjectPtr<USemanticPaletteAsset> PaletteAsset;

    // ADR-0020: per-slot material types. Null = per-slot resolution off (legacy
    // one-ε-per-mesh behaviour).
    /** The material library: per-slot material types, so one mesh can render several ε. Null =
     *  per-slot resolution off (one ε per mesh). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal")
    TObjectPtr<UMaterialThermalLibrary> MaterialLibrary = nullptr;

    /** Post-process stencil material. Same as segmentation —
     *  reads CustomStencil and outputs value/255 to emissive. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal")
    TObjectPtr<UMaterialInterface> StencilMaterial;

    // NOTE(M3.10.7): the former per-sensor environment knobs — AmbientTemperature_C,
    // SkyTemperature_C, SolarGain_C, SunExposureFactor, bEnableSolarEffects,
    // SkyViewFactor — moved into the world's environment model. They are now fields
    // of FThermalEnvironment / UThermalClimateProfile, scoped by AWeatherEnvironmentVolume
    // and resolved per location via UThermalWorldSubsystem::GetEnvironmentAt() (with a
    // diurnal air-temperature curve driven by the subsystem's TimeOfDay_Hours). A
    // sensor reads the environment; it does not own or override it. The old
    // SunExposureFactor is gone for good: the per-pixel sun-shade
    // (max(0, WorldNormal·SunDir)·sunVisibility) is the spatial sun mask now.
    // See docs/adr/0004-environment-as-volumes.md.

    // ========================================================================
    // Appearance — artistic knobs on the per-pixel layers (axis 2 / axis 3).
    // These are sensor-side stylistic controls, NOT physical environment.
    // ========================================================================

    // M3.10.5: artistic-exaggeration multiplier on the per-pixel contribution
    // from nearby positional heat sources (axis 3 — the `M_ThermalPass` heat-
    // source accumulator). 1.0 = the layer is the physically-consistent zero-
    // mean deviation about the object's bulk (M3.10.6c makes axis 3 zero-mean,
    // so this no longer has to be cranked down to fight a double-count); >1
    // exaggerates the hot-/cold-spot contrast; 0 disables the layer.
    /** Multiplier on the per-pixel warming or cooling from nearby positional heat sources
     *  (material mode).
     *  1 = the physically consistent zero-mean deviation about the object's bulk; >1 exaggerates
     *  the hot- and cold-spot contrast; 0 disables the layer. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Appearance",
        meta = (ClampMin = "0.0", ClampMax = "4.0"))
    float SurfaceVariationStrength = 1.0f;

    // M3.10.6c: gain on the per-pixel heat-source `1/d^2` term (was a Constant
    // node in `M_ThermalPass`; now a `KGain` scalar param so it's runtime-
    // tunable). Honestly an artistic gain in the loose tiers; a calibrated tier
    // would derive it from `1/h_total` instead.
    /** Gain on the per-pixel heat-source `1/d^2` term (material mode, the material's `KGain`): an
     *  artistic gain, not a calibrated one. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Appearance",
        meta = (ClampMin = "0.0", ClampMax = "1000.0", DisplayName = "Heat-Source Gain (KGain)"))
    float HeatSourceGain = 10.0f;

    // M3.10.6c: distance floor (centimetres) clamping the per-pixel heat-source
    // `1/d^2` term so a touching source doesn't blow up (was a Constant node
    // `DMin`; now a `DMin` scalar param).
    /** Distance floor in cm on the per-pixel heat-source `1/d^2` term (material mode, the
     *  material's `DMin`), so a touching source does not blow up. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Appearance",
        meta = (ClampMin = "1.0", ClampMax = "1000.0", DisplayName = "Heat-Source Min Distance (cm)"))
    float HeatSourceMinDistance_cm = 50.0f;

    // ========================================================================
    // Display / Normalization
    // ========================================================================

    /** Minimum display temperature (°C) for normalized/colorized outputs. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display",
        meta = (ClampMin = "-100", ClampMax = "200"))
    float MinDisplayTemp_C = -10.0f;

    /** Maximum display temperature (°C) for normalized/colorized outputs. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display",
        meta = (ClampMin = "-100", ClampMax = "500"))
    float MaxDisplayTemp_C = 50.0f;

    /** Visualization color palette for Colorized output. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display")
    EThermalColorPalette ColorPalette = EThermalColorPalette::Rainbow;

    /** How the temperature-channel display window is chosen (Plan 2 rung (b)).
     *  Manual = the static MinDisplayTemp_C/MaxDisplayTemp_C window above.
     *  AGC    = auto-gain per frame from the scene's percentile-clip (real-camera-like). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display")
    EThermalDisplayMode DisplayMode = EThermalDisplayMode::Manual;

    /** AGC low percentile (fraction). The window's low edge = this percentile of the
     *  scene's finite pixels; clipping the low tail rejects cold dead-pixel outliers. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display",
        meta = (ClampMin = "0.0", ClampMax = "0.5",
                EditCondition = "DisplayMode == EThermalDisplayMode::AGC"))
    float AGCLowPercentile = 0.02f;

    /** AGC high percentile (fraction). Window's high edge; clips the hot tail. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display",
        meta = (ClampMin = "0.5", ClampMax = "1.0",
                EditCondition = "DisplayMode == EThermalDisplayMode::AGC"))
    float AGCHighPercentile = 0.98f;

    /** AGC minimum window span (°C). Floor on (high−low) so a flat/near-uniform scene
     *  doesn't collapse the window to zero and blow up the contrast. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display",
        meta = (ClampMin = "0.01", ClampMax = "100.0",
                EditCondition = "DisplayMode == EThermalDisplayMode::AGC"))
    float AGCMinSpanC = 1.0f;

    /** Invert display polarity (white-hot ↔ black-hot): flips the normalized value
     *  before the palette, so it works for every palette (grayscale, Ironbow, Rainbow).
     *  Affects the colorized VIEW only, not the raw EXR data. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Display")
    bool bInvertPolarity = false;

    // ========================================================================
    // Sensor Noise
    // ========================================================================

    /** Noise Equivalent Temperature Difference (°C) — temporal read-noise, re-rolled
     *  every frame. Typical LWIR sensors: 0.03-0.1°C. DEFAULT 0 (clean) since Plan 2
     *  Slice 2: NETD is now a DetectorStack stage applied to the `measured_temp`
     *  channel, NOT to the clean `apparent_temp` ground-truth channel. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Noise",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float NETD_C = 0.0f;

    // ========================================================================
    // Detector stack (Plan 2 Slice 2) — frozen fixed-pattern non-idealities.
    // Order: MTF → gain/offset → NETD → dead pixels. All default OFF (identity).
    // Applied to the `measured_temp` channel only; `apparent_temp` stays clean.
    // ========================================================================

    /** Seeds the frozen fixed pattern (FPN + dead pixels) — the same sites/values
     *  every frame for a given sensor. Stateless per-pixel hash; reproducible offline. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector")
    int32 FixedPatternSeed = 1;

    /** Enable the dead-pixel stage (Slice 2a). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector")
    bool bEnableDeadPixels = false;

    /** Fraction of the full sensor grid that is dead (0..1). ~0.0005 is typical. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector",
        meta = (ClampMin = "0.0", ClampMax = "1.0",
                EditCondition = "bEnableDeadPixels"))
    float DeadPixelFraction = 0.0f;

    /** What a dead site reads (stuck cold/hot, or NaN). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector",
        meta = (EditCondition = "bEnableDeadPixels"))
    EThermalDeadPixelMode DeadPixelMode = EThermalDeadPixelMode::StuckCold;

    /** Enable the optics MTF blur stage (Slice 2b) — first in the chain. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector")
    bool bEnableMTF = false;

    /** Gaussian PSF blur σ in pixels (0 → identity). Models the lens/optics MTF. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector",
        meta = (ClampMin = "0.0", ClampMax = "10.0", EditCondition = "bEnableMTF"))
    float MTFBlurSigmaPixels = 0.0f;

    /** Enable per-pixel fixed gain/offset (NUC residual / FPN, Slice 2b). Frozen pattern. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector")
    bool bEnableFPN = false;

    /** Fixed per-pixel gain spread (fraction; e.g. 0.01 = 1% RMS gain non-uniformity). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector",
        meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bEnableFPN"))
    float FPNGainSigma = 0.0f;

    /** Fixed per-pixel offset spread (°C RMS). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Detector",
        meta = (ClampMin = "0.0", ClampMax = "10.0", EditCondition = "bEnableFPN"))
    float FPNOffsetSigmaC = 0.0f;

    // ========================================================================
    // Spectral Mode (Plan 2 — radiance fidelity ladder)
    // ========================================================================

    /** R-grey (graybody σT⁴, default/existing) or R-band (in-band Planck via a
     *  Widger-Woodall LUT). R-band gives true MWIR-vs-LWIR emissivity contrast;
     *  R-grey is the degenerate full-LWIR case. See EThermalSpectralMode. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Spectral")
    EThermalSpectralMode SpectralMode = EThermalSpectralMode::RGrey;

    /** R-band only: lower band edge (µm). Default LWIR 8 µm. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Spectral",
        meta = (ClampMin = "0.1", ClampMax = "30.0",
                EditCondition = "SpectralMode == EThermalSpectralMode::RBand"))
    float BandLowMicrons = 8.0f;

    /** R-band only: upper band edge (µm). Default LWIR 14 µm. Must exceed BandLow. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Spectral",
        meta = (ClampMin = "0.1", ClampMax = "30.0",
                EditCondition = "SpectralMode == EThermalSpectralMode::RBand"))
    float BandHighMicrons = 14.0f;

    // ========================================================================
    // Auto-labeling
    // ========================================================================

    /** If true, scan for RS_Thermal= tags at init and apply overrides. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Labeling")
    bool bAutoLabelOnInit = true;

    /** Tag prefix for per-actor thermal overrides. Each overridden actor
     *  gets a unique auto-allocated stencil ID (restored on shutdown).
     *  Either separator is accepted on read ("RS_Thermal=45" == "RS_Thermal:45") and the
     *  key is case-insensitive — FSensorExportUtils::ParseRsTag owns that grammar. The
     *  prefix below may be spelled with or without its trailing separator.
     *
     *  Preset name:     "RS_Thermal=Concrete"
     *  Fixed temp:      "RS_Thermal=45.0"
     *  Fixed + ε:       "RS_Thermal=45.0,0.3"
     *  Fixed + ε + α_s: "RS_Thermal=45.0,0.3,0.8"
     *  Named keys:      "RS_Thermal=temp=45,eps=0.3"
     *  Both source modes read the same grammar (ADR-0010); stencil mode draws temp, eps and alpha only. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Labeling")
    FString ThermalTagPrefix = TEXT("RS_Thermal=");

    // ========================================================================
    // Source Mode (M3.10)
    // ========================================================================

    /** Stencil (per-class LUT, existing) or Material (per-actor MIDs, M3.10).
     *  Material mode adds a dual-pass render with material override; every
     *  visible actor's material is swapped to ThermalPassMaterial during a
     *  second CaptureScene. Per-actor MIDs deliver per-pixel thermal data. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source")
    EThermalSourceMode SourceMode = EThermalSourceMode::Stencil;

    /** Tag prefix for ABSOLUTE-mode per-actor thermal texture binding
     *  (Material mode only). The texture's R channel stores raw °C and is
     *  sampled directly. Tag value is a UE asset path, optionally followed
     *  by an additive offset.
     *
     *  Asset path accepts either the short form `/Game/Foo/T_Bar` or the
     *  canonical `/Game/Foo/T_Bar.T_Bar` — the parser appends the doubled
     *  object name when missing.
     *
     *      RS_ThermalTex=/Game/Thermal/T_Engine
     *      RS_ThermalTex=/Game/Thermal/T_Engine.T_Engine
     *      RS_ThermalTex=/Game/Thermal/T_Engine,5.0          (+5 °C offset)
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source",
        meta = (EditCondition = "SourceMode == EThermalSourceMode::Material"))
    FString ThermalTexTagPrefix = TEXT("RS_ThermalTex=");

    /** Tag prefix for PATTERN-mode per-actor thermal texture binding
     *  (Material mode only). The texture's R channel stores a normalized
     *  [0,1] heat distribution; per-actor min/max remap it to absolute °C:
     *      T = lerp(min_c, max_c, Sample.R) + offset_c
     *
     *  Lets one pattern texture serve multiple thermal states (idle, hot,
     *  cold) via per-actor min/max selection. Asset path accepts either
     *  short or `.PackageName.ObjectName` canonical form. Forms:
     *      RS_ThermalTexPattern=/Game/T_EngineBay,30,90
     *      RS_ThermalTexPattern=/Game/T_EngineBay.T_EngineBay,30,90
     *      RS_ThermalTexPattern=/Game/T_EngineBay,30,90,5
     *
     *  When both this tag AND ThermalTexTagPrefix are set on the same
     *  actor, this one wins (more specific intent) and a warning logs.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source",
        meta = (EditCondition = "SourceMode == EThermalSourceMode::Material"))
    FString ThermalTexPatternTagPrefix = TEXT("RS_ThermalTexPattern=");

    /** Parent material for the material-mode dual-pass. Defaults to plugin's
     *  M_ThermalPass — Unlit mesh-domain material that outputs RGBA emissive
     *  = (ε, α_s, T_value, isFixed). Override to customize. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source",
        meta = (EditCondition = "SourceMode == EThermalSourceMode::Material"))
    TObjectPtr<UMaterialInterface> ThermalPassMaterial;

    /** MaterialParameterCollection the sensor writes the scene-wide thermal scalars to each
     *  material-mode capture, for the thermal and landscape materials: the sun (direction,
     *  temperature, visibility), SunShadow_* (with bThermalUsesSunShadowDepthMap), the landscape's
     *  Land_BaseT_C, Land_SolarGain_C, Land_SkyView, Land_PatternMean and Land_EnvField*, and
     *  ThermalPassActive. Air temperature and solar gain go to each MID instead. Defaults to
     *  plugin's MPC_ThermalScene. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source",
        meta = (EditCondition = "SourceMode == EThermalSourceMode::Material"))
    TObjectPtr<UMaterialParameterCollection> ThermalSceneMPC;

    // ADR-0017 — spatial weather for the landscape (an AREA consumer). A persistent RTF_RGBA16f
    // render target the sensor rewrites each capture (bake of GetEnvironmentAt + per-texel surface
    // conditions) and M_ThermalLandscape samples by world XY. Must be the SAME asset the landscape
    // material references. Null → the landscape weather term no-ops (dry terrain).
    /** Material mode: the landscape's spatial-weather render target (RGBA16f), rebaked each capture
     *  from the environment and surface conditions and sampled by M_ThermalLandscape by world XY.
     *  Must be the asset the landscape material references. Null, or no landscape in the world: dry
     *  terrain and no bake. Default RT_EnvField. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source")
    TObjectPtr<UTextureRenderTarget2D> EnvFieldRT;

    /** How untagged actors (no RS_ThermalTex=) render in Material mode.
     *  StencilClass (default) preserves existing per-class-stencil semantics
     *  via per-class MIDs derived from the palette. Ambient uses one shared
     *  MID at default scalars. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source",
        meta = (EditCondition = "SourceMode == EThermalSourceMode::Material"))
    EUntaggedFallback UntaggedFallback = EUntaggedFallback::StencilClass;

    /** On when this sensor is initialized: from then until it shuts down, vertex movement (World Position Offset: wind
     *  on leaves and grass) is off on every static and skinned mesh of the world, in EVERY sensor's picture, including
     *  meshes made later (landscape grass); each mesh gets its own setting back when the last such sensor shuts down
     *  (UVertexMotionHoldSubsystem, RS ADR-0055). For exact thermal pictures of moving vegetation: the thermal pass
     *  draws a mesh at its rest pose, so with movement on the other sensors show leaves where thermal does not, and
     *  the true-depth check drops what moved on a mesh it cannot hold still for its distance picture (not Nanite, not
     *  skeletal). Default false: the world keeps its movement. It holds for the whole recording: a change on a started
     *  sensor has no effect until the sensor is initialized again, and logs a Warning that says so. The value in force
     *  is written to sensor_config.json as `thermal_config.world_position_offset_disabled`. Game and play-in-editor
     *  worlds only. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Source")
    bool bDisableWorldPositionOffset = false;

    // ========================================================================
    // Debug
    // ========================================================================

    /** When true, *in addition to* the configured `Outputs`, the sensor writes both an EXR
     *  (raw °C / unitless float) and a colorized PNG for every debug channel
     *  (`SurfaceTemperature`, `Emissivity`, `SkyViewFactor`, `ApparentMinusSurface`,
     *  `HeatingRate`, `MeasuredTemperature`, and in material mode `MaterialType`) into
     *  `debug_<label>/` and `debug_<label>_colorized/` subfolders each
     *  frame — mirrors the `raw/` ↔ `raw_colorized/` convention. A one-shot dump of
     *  everything for verifying the model, and (since 2026-05-13) the channel test.py
     *  scripts assert on. Default false: it's extra I/O (the channels are computed
     *  every frame regardless), plus in material mode the material-id render pass, so
     *  leave it off for production / dataset runs.
     *  Individual channels can also be selected per-output via `FThermalOutputConfig::DebugChannel`. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Debug")
    bool bExportAllDebugChannels = false;

    // ========================================================================
    // Material Mode — authored material bundles for the two MID pools that have
    // no tag / palette / library entry to resolve one from (ADR-0004: a value
    // with a home).
    // ========================================================================

    /** Thermal properties of the AMBIENT fallback MID — what an untagged mesh with no
     *  stencil class renders as. Its level key is the ambient key, so this drives the
     *  bulk temperature that pool reads (contract section 4). Defaults set in the
     *  constructor below: eps 0.95, alpha 0.5, tau Medium, SkyViewFactor 0.5. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Material Mode")
    FMaterialThermal AmbientThermal;

    // TODO(scope): resolve from the landscape's RS_Seg class once landscapes are tagged.
    /** Thermal properties of the LANDSCAPE. The landscape carries a permanent
     *  M_ThermalLandscape rather than a swapped MID, so it has no tag and no library
     *  binding — this IS its material bundle, and it drives the landscape level's
     *  energy balance. Defaults: eps 0.95 (matches the bake's kLandscapeEmissivity),
     *  alpha 0.8, tau Slow, SkyViewFactor 1.0 (open flat ground sees the whole sky). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Material Mode")
    FMaterialThermal LandscapeThermal;

    FThermalConfig()
    {
        // FMaterialThermal's own defaults are "generic medium-mass painted surface";
        // these two pools want their documented values instead.
        AmbientThermal.Emissivity         = 0.95f;
        AmbientThermal.SolarAbsorptivity  = 0.5f;
        AmbientThermal.ThermalInertia     = EThermalInertia::Medium;
        AmbientThermal.SkyViewFactor      = 0.5f;

        LandscapeThermal.Emissivity        = 0.95f;
        LandscapeThermal.SolarAbsorptivity = 0.8f;
        LandscapeThermal.ThermalInertia    = EThermalInertia::Slow;
        LandscapeThermal.SkyViewFactor     = 1.0f;
        // ADR-0028 decision 5 — the ONE key shipped with ground beneath it. 1000 tiu is a
        // dry-to-moist mineral soil (Oke 1987 Table 2.1: dry sandy/clay 600-620, saturated
        // 2200-2550), a DEFAULT and not a measurement of any scene. With it the landscape's
        // τ stops being the `Slow` preset above and becomes the derived `C_g/H` (~61 min at
        // H ≈ 22.8); the preset is left authored because it is what the key falls back to at
        // P = 0, and because `Inertia` is still reported on the wire.
        LandscapeThermal.GroundThermalInertia_tiu = 1000.0f;
    }
};

// ============================================================================
// Material-mode per-actor MID binding (M3.10)
// ============================================================================

/**
 * FThermalOverrideSetFlags
 *
 * Which fields an `RS_Thermal=` patch explicitly SET (ADR-0010 sparse patch).
 * A patch is sparse by definition, so "the value in the resolved FMaterialThermal"
 * does not say who put it there — a class default and a `eps=0.5` patch are the same
 * float. These flags carry the provenance the resolved struct loses, and drive the
 * alpha/eps ownership rule on FThermalMaterialModeBinding.
 *
 * CORRECTION (H8c): commit 9b4a1a2's message ends "dead flag/include removed". Neither
 * was removed and neither is dead — `bFixedTemperature` is READ by
 * ApplyMaterialModeBindingToActor (it is what lets an explicit tag `temp=` outrank a
 * live component's bulk, which the merged FMaterialThermal cannot answer), and the
 * test's Control/ThermalWorldSubsystem.h include is NEEDED by the level assertions the
 * same commit added. The message is left as written — the evidence logs are named by
 * that sha — so the correction lives here, at the field it is about.
 */
struct FThermalOverrideSetFlags
{
    /** The patch wrote `temp=` / `fixed=`. Read by ApplyMaterialModeBindingToActor to
     *  let an explicit tag temperature beat a live UThermalObjectComponent's bulk
     *  (H8b) — a question `FMaterialThermal::bFixedTemperature` cannot answer,
     *  because an `RS_Seg=Person` palette default and a `temp=` patch are the same
     *  bool once merged, and only the second may outrank the component. */
    bool bFixedTemperature = false;
    bool bEmissivity       = false;
    bool bAbsorptivity     = false;
    /** The patch wrote `skyview=`. Read by ApplyMaterialModeBindingToActor to say so, once, when
     *  the key has no effect on the actor (WarnOnceSkyViewInert). */
    bool bSkyView          = false;
    /** The patch begins with a preset name. A preset gives a temperature also where it does not fix one, which
     *  bFixedTemperature cannot say. Read by stencil mode (ApplyThermalOverrideToActor). */
    bool bPreset           = false;
    /** The keys the patch wrote beside temp, eps and alpha: the ones stencil mode cannot draw, named in its log. */
    TArray<FString> OtherKeys;
    /** One of OtherKeys changes a material-mode picture: false where each is an offset, curv or noiseamp of 0. */
    bool bOtherKeysAct     = false;
};

/**
 * EThermalBindOutcome — what ApplyMaterialModeBindingToActor did, in three states
 * rather than two (H9).
 *
 * The bool it replaced could not separate the two ways a bind produces no binding, and
 * the caller has to: `NothingBinds` is an OWNERSHIP fact about the world (no tag, no
 * component, no texture — the actor renders through the StencilClass / Ambient
 * fallback), and it is what lets ReconcileActorMIDBinding drop an ActorOverride level
 * that lost its owner (H8e). `Failed` is a TECHNICAL failure of this call — no
 * ThermalPassMaterial asset, or CreateThermalMID returned null — where nobody gave
 * ownership up and a level (possibly a client's pin) must survive untouched. Collapsing
 * the two would delete a declared 90 °C because a MID allocation failed.
 */
enum class EThermalBindOutcome : uint8
{
    /** A binding exists for this actor after the call. */
    Bound,
    /** Nothing in the world binds this actor's surface — the ownership fact. */
    NothingBinds,
    /** The bind could not run or produced no MID — says nothing about ownership. */
    Failed,
};

// NOTE: the H8 … H9b labels in this file, ThermalSensor.cpp, Api/Handlers/ThermalHandlers.cpp, the binding
// tests and ADR-0026 / ADR-0027 name the rules about who owns what on a per-actor binding:
//   H8   eps / alpha provenance: each has exactly one owner — the RS_Thermal= tag when its patch
//        SET the field, else the actor's non-directional UThermalObjectComponent read live, else
//        the binding's resolved `Thermal`.
//   H8b  temperature ownership: a live thermal component owns the rendered temperature unless the
//        tag patch set `temp=` / `fixed=` (FThermalOverrideSetFlags::bFixedTemperature), which wins
//        on a dynamic component; an actor carrying such a component owns no ActorOverride level.
//   H8c  a data texture that LOADS owns its texels' temperature; when ownership flips on a rebind
//        (a component or a loaded texture takes the temperature) the actor's ActorOverride level
//        is dropped (RemoveActorOverrideLevel).
//   H8d  a binding released and replaced by nothing (no tag, no component) drops its
//        ActorOverride level, and a pin that would create a level nothing can render is refused.
//   H8e  that removal runs only when a binding was actually released (ReconcileActorMIDBinding),
//        never on the Apply early-out, so an actor not tagged yet keeps a pin placed ahead of its
//        tag; and the bind path and pin_thermal_level's guard read ONE ownership test
//        (ActorOverrideLevelOwnsTemperature / FindTemperatureOwningComponent, the first
//        non-directional component), so a dynamic tag-only actor stays pinnable.
//   H9   one per-actor reconciliation — release, then apply — taken by both Rescan() and
//        RescanActor(), with a three-state outcome (EThermalBindOutcome); its orphan sweep at the
//        top of Rescan() drops bindings and member MIDs whose actor is GONE (a pinned member level
//        is never removed).
//   H9b  a binding is identified by its actor POINTER and records the level it owns
//        (`bOwnsLevel` / `OwnedLevelKey`), so the streaming sweep can release one whose actor is
//        already gone.
/**
 * FThermalMaterialModeBinding
 *
 * One entry per actor that has a per-actor MID for the thermal pass.
 * Lifetime managed by `UThermalSensor::ApplyMaterialModeBindingToActor` /
 * `ReleaseActorMIDBinding` / `OnActorRemoved`.
 *
 * Must be USTRUCT and the container array must be UPROPERTY so the GC sees
 * the MID reference and keeps it alive across GC passes.
 */
USTRUCT()
struct REALISTICSENSORS_API FThermalMaterialModeBinding
{
    GENERATED_BODY()

    /** The actor this binding renders. Weak: a binding whose actor is gone is swept by Rescan(). */
    UPROPERTY()
    TWeakObjectPtr<AActor> Actor;

    /** The actor's own MID of Config.ThermalPassMaterial, swapped onto its meshes for the material
     *  pass. */
    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> MID;

    /** The actor's internal name (GetName()) at bind: how a binding whose actor is already gone is
     *  matched for release (compared ignoring case). */
    UPROPERTY()
    FString ActorName;

    /** A data texture (RS_ThermalTex= or RS_ThermalTexPattern=) loaded for this binding: the
     *  texture supplies the temperature, so the binding is not Tier-1. */
    UPROPERTY()
    bool bHasTexture = false;

    // ADR-0010 per-instance override: the resolved FMaterialThermal for this
    // binding (the actor's class default ⊕ its RS_Thermal= tag patch). Drives
    // the per-actor Tier-1 bulk relaxation and the micro-variation params
    // (CurvatureGain / NoiseScale / NoiseAmplitude_C) pushed each capture —
    // the per-actor analogue of a palette class entry's FMaterialThermal.
    /** The resolved thermal properties of this binding: the actor's class default with its
     *  RS_Thermal= tag patch applied. They drive its Tier-1 bulk relaxation and the micro-variation
     *  parameters pushed each capture. */
    UPROPERTY()
    FMaterialThermal Thermal;

    /** True when this binding's BaseT_C comes from its own ActorOverride LEVEL in
     *  the world registry (the ADR-0010 dynamic-override path — so the override
     *  rides the diurnal sweep with its own tau). False for fixed-temp overrides and
     *  for any actor carrying a non-directional UThermalObjectComponent, whose BaseT_C
     *  comes from FixedTemperature_C / the component ODE instead.
     *
     *  H8b: "carrying a component" is what decides it, NOT "was bound through the
     *  component". An actor with BOTH an RS_Thermal= tag and a component used to be
     *  Tier-1 and so held a SECOND temperature — a level solved with the palette's
     *  alpha that no pixel ever showed, while the component evolved its own bulk. One
     *  actor, one temperature: this flag and `bOwnsLevel` in the bind path are the
     *  two places that say so. */
    UPROPERTY()
    bool bUsesTier1 = false;

    // ADR-0010 sparse-patch PROVENANCE for this binding's alpha and eps.
    // Each of the two has exactly one owner:
    //   1. the RS_Thermal= tag, when the patch SET that field (`eps=` / `alpha=`,
    //      named or positional) — the bind-time value stands and nothing overwrites it;
    //   2. else the actor's non-directional UThermalObjectComponent, read LIVE every
    //      capture — the same numbers the solver reads for this actor's bulk;
    //   3. else this binding's resolved `Thermal` (palette class / stencil class /
    //      generic defaults), set once at bind.
    // Set from ParseMaterialThermalOverride at bind; false for every untagged binding.
    // Surface-condition composition (wet sheen) is applied on TOP of the baseline the
    // rule picks — it is the actor's, not a fourth owner.
    /** The RS_Thermal= tag's patch set ε (`eps=`, named or positional): its bind-time value stands.
     *  False: ε comes from the actor's non-directional UThermalObjectComponent, read each capture,
     *  else from `Thermal`. False for every untagged binding. */
    UPROPERTY()
    bool bTagSetsEmissivity = false;

    /** As bTagSetsEmissivity, for the solar absorptivity α (`alpha=`). */
    UPROPERTY()
    bool bTagSetsAbsorptivity = false;

    /** Log-once latch for this binding's MEASURED sun-pattern mean: the first
     *  capture that measures it reports the actor, the mean and the sun direction it was measured
     *  at, at Verbose. (The bin count is not on that line — it is on the subsystem's own
     *  table-built Verbose line, which fires once per table build rather than once per binding.)
     *  Per BINDING rather than per actor so a rebind (a retag, a rescan) says it again — the
     *  geometry the mean was measured over may be what changed. */
    UPROPERTY()
    bool bLoggedPatternMean = false;

    // M3.10.5: per-binding data texture (MaxHeatSourceSlots x 2, RGBA32F)
    // carrying this actor's top-N per-pixel heat sources. Bound to the MID's
    // `HeatSrcData` texture-object param; row 0 texel i = (pos.xyz cm, T_K),
    // row 1 texel i = (visibility, 0, 0, 0). Refreshed each capture by
    // PushPerActorHeatSourcesToMIDs. GC'd when this binding is removed.
    /** This actor's nearest heat sources for the per-pixel layer, a MaxHeatSourceSlots x 2 RGBA32F
     *  texture bound to the MID's `HeatSrcData`: row 0 texel i = (pos.xyz cm, T_K), row 1 texel i =
     *  (visibility, 0, 0, 0). Refreshed each capture; freed with the binding. */
    UPROPERTY()
    TObjectPtr<UTexture2D> HeatSrcTex;

    /** Does this binding OWN an `actor_override` level, and which key (H9b)? The bind path
     *  already computes both; they are recorded here because the STREAMING sweep in
     *  Rescan() cannot re-derive them: it holds a dead weak pointer, and
     *  MakeActorOverrideKey reads the actor's RS_Name tag, which went with the actor.
     *  `OwnedLevelKey` is written on every bind; read only when `bOwnsLevel`. */
    UPROPERTY()
    bool bOwnsLevel = false;

    /** The actor_override level key this binding owns: written on every bind, read only when
     *  bOwnsLevel. */
    UPROPERTY()
    FThermalLevelKey OwnedLevelKey;
};

/**
 * FThermalMemberMID — one MEMBER of a class/type key that owns its own level (ADR-0027 2b).
 *
 * Minted by the capture swap loop when a mesh slot resolves to a POOLED class/type MID and the
 * owning actor's geometry is MEASURABLE (`ComputeActorSunPatternMean` → measured). It is a
 * per-actor instance of that type's material: same parameters as the pooled MID it was cloned
 * from, but `BaseT_C` from the member level and `PatternMean` the actor's OWN mean incidence —
 * so the pattern is zero-mean about a level that is the actor's own, not the class's.
 *
 * Keyed in `MemberMIDs` by the MEMBER KEY, so ONE MID serves an actor's every slot of that type,
 * and an actor spanning two types gets one per type.
 *
 * NOTE (ADR-0024, and it bites here): two actors carrying the SAME `RS_Name:` value are ONE
 * addressable thing, so they share one member key — one level, one MID, one temperature. That is
 * the tag's rule, not a defect of this map; it is an authoring error of the copy-paste kind.
 *
 * USTRUCT, and its container a UPROPERTY, for the same GC reason as FThermalMaterialModeBinding:
 * the MID's outer being alive does NOT keep it reachable.
 */
USTRUCT()
struct REALISTICSENSORS_API FThermalMemberMID
{
    GENERATED_BODY()

    /** The member's MID: a clone of the pooled class/type MID, with this actor's own level
     *  (BaseT_C) and sun-pattern mean. */
    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> MID;

    /** The actor this member level is the surface of. Weak: its death is sweep-detected, not
     *  event-driven (the same lifetime FThermalMaterialModeBinding has). */
    UPROPERTY()
    TWeakObjectPtr<AActor> Actor;

    /** The type's material bundle its level is registered with (a re-registration for a moved actor takes it). */
    FMaterialThermal Mat;

    /** Set by the capture swap loop every time it resolves this actor to this key, cleared by the
     *  post-walk sweep. FALSE after a complete walk means the actor STOPPED resolving to that type
     *  — retagged, hidden, its library binding changed — which is when an unpinned member level is
     *  removed. Ref: ADR-0027 2b (lifetime). */
    UPROPERTY()
    bool bSeenThisWalk = false;
};

/**
 * Which POOLED level key a resolved slot MID reads, plus the material bundle that key is
 * registered with (ADR-0027 2b). Carried OUT of `ResolveMIDForMesh` / `ResolvePerSlotMID` because
 * those are the only sites that know it: a MID pointer alone cannot say which key it belongs to,
 * and the mint needs the TYPE's `FMaterialThermal` to register the member level with.
 *
 * `bPooled` is FALSE for a per-actor binding MID (the bind path owns that actor's level) and for
 * the AMBIENT MID (flat by design — see the DEBT in ComputeLevelSolarShapeFactor). Neither mints
 * members.
 */
struct FThermalPooledSlot
{
    FThermalLevelKey Key;
    FMaterialThermal Mat;
    bool bPooled = false;
};

/**
 * UThermalSensor
 *
 * Camera sensor that outputs thermal infrared imagery by mapping semantic
 * class stencil values to physically-motivated apparent temperatures.
 *
 * PIPELINE:
 *   Reuses the segmentation stencil pipeline: the world labels each mesh's CustomDepthStencilValue from its tags
 *   (RS ADR-0051), a post-process material reads CustomStencil and outputs value/255 to emissive,
 *   sensor captures via SCS_FinalColorHDR into RGBA16f.
 *   C++ extracts each pixel's stencil, looks its thermal properties up in the stencil table of the frame's
 *   capture (the class it stands for, or its owner's override), and computes per-pixel apparent temperature.
 *
 * THERMAL MODEL:
 *   The environment (air temperature, sky temperature, solar gain, sky-open
 *   fraction) is resolved per-capture from UThermalWorldSubsystem::GetEnvironmentAt()
 *   — the AWeatherEnvironmentVolume stack over the DefaultClimateProfile bedrock,
 *   with a diurnal air-temperature curve. Stencil mode resolves it once at the
 *   sensor's location (uniform); material mode resolves it per-actor at the
 *   actor centroid and pushes BaseT_C / SolarGain_C as per-actor MID scalars.
 *   Surface temperature (non-fixed):
 *     T_surface = T_air + SolarAbsorptivity * SolarSurfaceGain_C * sunShade
 *       (sunShade = max(0, WorldNormal·SunDir)·sunVisibility in material mode;
 *        a flat 1.0 in stencil mode, which has no per-pixel normal)
 *   Apparent temperature (what the LWIR camera sees), per pixel, CPU side:
 *     T_env = SkyOpenness * T_sky + (1 - SkyOpenness) * T_air
 *     L_sensor = ε * σ * T_surface⁴ + (1-ε) * σ * T_env⁴
 *     T_apparent = (L_sensor / σ)^0.25 (NETD and the rest of the detector stack apply to the
 *       measured channel only)
 *   Fixed-temperature surfaces (sources/sinks) bypass the surface-temp calc.
 *
 * SETUP:
 *   Requires Custom Depth-Stencil Pass enabled in Project Settings.
 *   Actors labeled with RS_Seg= tags (or manual stencil values).
 *   Optional per-actor overrides via RS_Thermal= tags:
 *     RS_Thermal=Concrete           Apply a material preset
 *     RS_Thermal=45.0               Fixed temperature at 45°C
 *     RS_Thermal=45.0,0.3           Fixed temp + emissivity
 *     RS_Thermal=45.0,0.3,0.8       Fixed temp + emissivity + solar absorptivity
 *     RS_Thermal=eps=0.3            Named keys: what the tag leaves out stays the class's
 *   Each RS_Thermal actor gets a unique auto-allocated stencil ID so overrides
 *   are per-actor, not per-class. Original stencils are restored on shutdown.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UThermalSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    UThermalSensor();

    // ========================================================================
    // UCameraSensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::ThermalCamera; }
    virtual bool ExportReadbackFrame(const FReadbackFrame& Frame) override;
    virtual void ApplyRecommendedDefaults() override;

    /** The base's capture, with this capture's stage clock reset before it and reported after it
     *  (`rs.Thermal.StageTiming`), and a Warning first when Config.bDisableWorldPositionOffset was changed since the
     *  sensor started (WarnOnLiveVertexMotionChange). */
    virtual bool PerformCapture(const FSensorTimingInfo& TimingInfo) override;

    // ========================================================================
    // ISensorInterface — Lifecycle / Rescan
    // ========================================================================

    virtual void Rescan() override;
    virtual void RescanActor(AActor* Actor) override;
    virtual void OnActorRemoved(AActor* Actor) override;

    /** The base's session start, then every live stencil allocation's actor name taken again
     *  (AllocationName: written by this session when the sensor writes its sensor_config.json, a
     *  lookup when it does not): an allocation is redone only on a rescan, while every session's
     *  sensor_config.json restates it. Writes the config again when a name changed.
     *  Test: RealisticSensors.Names.Ledger.StencilActorHeldInEachSession. */
    virtual void OnRecordingSessionStarted() override;

    //~ ========================================================================
    //~ Configuration
    //~ ========================================================================

    /** The thermal settings (FThermalConfig): palette, source mode, display, detector, spectral
     *  mode, labelling and material-mode assets. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FThermalConfig Config;

    //~ ========================================================================
    //~ Output Configuration
    //~ ========================================================================

    /** The thermal outputs, each a channel (DebugChannel, default the apparent temperature) in one
     *  encoding written to its Subfolder. Default: the raw EXR in raw/ and the colorized image in
     *  raw_colorized/. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (TitleProperty = "Subfolder"))
    TArray<FThermalOutputConfig> Outputs;

    //~ ========================================================================
    //~ Statistics
    //~ ========================================================================

    /** Frames this sensor exported (its readback landed and its outputs were handed to the sinks)
     *  since InitializeSensor; not reset by a session start. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

    // FIXME: a frame with no non-NaN pixel leaves DetectTemperatureRange's start values. Stencil
    // mode with no labelled pixel in view makes one: every stencil-0 pixel is NaN
    // (PopulatePerPixelFromLUT; ComputeTemperatureField's NaN path), e.g. the default STENCIL
    // sensor aimed at sky or at an unlabelled scene. (Material mode's Hide fallback does not: an
    // untagged pixel decodes as background, which reads the finite in-band sky temperature.)
    // Then LastMinTemperature = FLT_MAX (3.4e38) and LastMaxTemperature = -FLT_MAX, and the frame's
    // metadata `thermal_stats.detected_min_temp_c` / `detected_max_temp_c` says so (ThermalSensor.cpp
    // DetectTemperatureRange, PopulateFrameMetadata).
    /** The lowest clean apparent temperature in the last exported frame, °C, NaN pixels left out;
     *  also its metadata's `thermal_stats.detected_min_temp_c`. A frame with no such pixel reads
     *  3.4e38 (a known bug). Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float LastMinTemperature = 0.0f;

    /** The highest clean apparent temperature in the last exported frame, °C, as
     *  LastMinTemperature (-3.4e38 for a frame with no such pixel, a known bug). Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float LastMaxTemperature = 0.0f;

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;
    virtual ETextureRenderTargetFormat GetRenderTargetFormat() const override;
    /** Snapshots this frame's thermal environment (after the base made room — see the NOTE). */
    virtual void PrepareCapture(const FSensorTimingInfo& TimingInfo) override;

    /** NOTE: the material/id pass belongs HERE, not after the base's PerformCapture —
     *  every pass of a frame must be enqueued before the base drains and polls,
     *  or a synchronous capture would poll the thermal queue one frame early. */
    virtual void CapturePasses(const FSensorTimingInfo& CaptureTimingInfo) override;

    /** Material mode: the (eps, T) pass is the frame, the id pass its "material_type"
     *  companion. Stencil mode: the base image. */
    virtual void GatherReadbackSlots(TArray<FCameraReadbackSlot>& Out) const override;
    virtual bool EnqueuesBaseReadback() const override;
    virtual bool DrawsPostProcessMaterialData() const override;
    /** True in both modes: neither image carries anything from an earlier frame (the definition
     *  says what each mode's renders are). */
    virtual bool CutsCameraOnEveryRender() const override;
    /** By the source mode (the launch switch already applied): ThermalBranch, ThermalMaterial or ThermalLookup. */
    virtual RS::PackedWorld::ESensorKind GetPackedWorldKind() const override;
#if WITH_EDITOR
    /** Material mode: true. Its pass draws the materials its swap puts on the meshes just before the render, so it
     *  makes the first-frame shader rounds itself, after that swap (CaptureThermalPass; RS ADR-0053, decision 10).
     *  Stencil mode: false, the base's rounds. */
    virtual bool MakesFirstFrameShaderRoundsItself() const override;
#endif

    /** Material mode: frame 0 is declared warm-up (1 frame; the NOTE at the definition says what
     *  was measured, and what the shader-map fallback had to do with it). Stencil mode: 0, measured. */
    virtual FSensorWarmup ComputeWarmup() const override;

    // Visualization
    virtual bool SupportsVisualization() const override { return true; }
    virtual void GenerateVisualizationPixels(TArray<FColor>& OutPixels) override;

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo,
        FSensorMetadataBuilder& Builder) const override;

    // Cached data
    TArray<uint8> CachedStencilValues;       // Stencil mode: per-pixel stencil byte
    TArray<float> CachedEps;                  // Per-pixel emissivity (filled by Stencil OR Material path)
    TArray<float> CachedT_surface;            // Per-pixel surface temp °C; NaN sentinel = skip this pixel
    TArray<float> CachedSkyView;              // M3.10.7: per-pixel sky-view factor F_sky [0..1] for the (1-ε)
                                              //   reflected term — material mode reads the M_ThermalPass B channel
                                              //   (min(isotropic SVF, env SkyOpenness)); stencil mode fills it
                                              //   uniformly with CapturedEnvironment.SkyOpenness (no per-pixel normal).
    TArray<bool>  CachedBackground;           // Material mode: true where the pass rendered NO GEOMETRY (the sky). Written by
                                              //   DecodeMaterialPassPixels; ComputeTemperatureField turns it into a blackbody-sky
                                              //   apparent temperature. Stencil mode leaves it all-false — an UNLABELED pixel is
                                              //   not a sky pixel (it is a mesh the stencil pass did not label).
    TArray<float> CachedTemperature;          // Output: per-pixel CLEAN apparent temperature °C (no detector effects — ground truth)
    TArray<float> CachedMeasured;             // Plan 2 Slice 2: apparent-T after the full DetectorStack (measured_temp channel)
    TArray<float> CachedApparentMinusSurface; // M3.10.7 debug channel: CachedTemperature − CachedT_surface (from the CLEAN channel)
                                              //   (the reflected-environment shift); filled in ComputeTemperatureField.
    TArray<float> CachedHeatingRate;          // M3.10.7 debug channel: d(apparent temp)/dt in °C / simulated-minute
                                              //   = (CachedTemperature − CachedTemperaturePrev) / Δ(subsystem sim-seconds);
                                              //   NaN on the first frame / while physics is frozen. Filled in ComputeTemperatureField.
    TArray<float> CachedTemperaturePrev;      // Previous capture's CachedTemperature (snapshot for the heating-rate diff).
    TArray<float> CachedMaterialType;         // ADR-0023 debug channel: per-pixel categorical material-type id decoded from the
                                              //   G-buffer A channel (0=background, 1=untyped, 2+libraryIndex=library type). Filled in
                                              //   DecodeMaterialPassPixels — MATERIAL mode only (empty in stencil mode → channel gracefully skipped).
    double PrevThermalSeconds = -1.0;         // Subsystem GetThermalSeconds() at the previous capture (-1 = none yet).
    FSensorTimingInfo CachedTimingInfo;

    /** M3.10.7: the environment at the sensor's location for the frame in hand.
     *
     *  TWO LIVES, one variable. During PrepareCapture / CapturePasses it is LIVE — just
     *  resolved from the world — and that is what the MID and MPC pushes must use, since
     *  they drive the pixels about to be rendered. From the moment that frame's async
     *  readback lands it is the SNAPSHOT taken for that frame number, restored by
     *  AdoptCaptureViewForFrame, so the decode, ComputeTemperatureField's reflected-sky
     *  term, PopulatePerPixelFromLUT and the frame's metadata sidecar all describe ONE
     *  capture rather than whatever the world had moved on to. */
    FThermalEnvironment CapturedEnvironment;

    /** Solar-elevation factor for the frame in hand — same two lives as
     *  CapturedEnvironment above. */
    float CapturedElevFac = 1.0f;

    /** Time of day (hours) for the frame in hand — same two lives. Stamped into the
     *  metadata sidecar, where a stage's diurnal rung polls it to decide a frame is
     *  "at" a setpoint; reading it live would let a frame captured at 05:00 advertise
     *  14:00 because the hour moved while its pixels were in flight. */
    float CapturedTimeOfDay_H = 12.0f;

    /** Thermal-clock seconds for the frame in hand — same two lives. The heating-rate
     *  channel differences it against the previous frame's value, so both ends have to
     *  be capture-time or a solve landing mid-flight is attributed to the wrong frame. */
    double CapturedThermalSeconds = 0.0;

    /** What thermal physics advanced by under an outside time owner, for the frame in
     *  hand — same two lives. Written per frame as `thermal_stats.owner_physics_clock`, because
     *  sensor_config.json records only the value the session OPENED with and the option can be
     *  switched mid-session. */
    EThermalOwnerPhysicsClock CapturedOwnerPhysicsClock = EThermalOwnerPhysicsClock::FollowOwner;

    /** ADR-0048 decision 13 (amended 2026-11-12): the detector settings one capture is processed
     *  with — the stages `debug_measured_temp` gets (MTF -> FPN gain/offset -> NETD -> dead pixels)
     *  and the two display-window ends a stuck dead pixel reads (`StuckCold` reads the min,
     *  `StuckHot` the max). A copy of those `FThermalConfig` fields, taken in PrepareCapture. */
    struct FThermalDetectorSettings
    {
        bool  bEnableMTF         = false;
        float MTFBlurSigmaPixels = 0.0f;
        bool  bEnableFPN         = false;
        float FPNGainSigma       = 0.0f;
        float FPNOffsetSigmaC    = 0.0f;
        float NETD_C             = 0.0f;
        bool  bEnableDeadPixels  = false;
        float DeadPixelFraction  = 0.0f;
        EThermalDeadPixelMode DeadPixelMode = EThermalDeadPixelMode::StuckCold;
        int32 FixedPatternSeed   = 1;
        float MinDisplayTemp_C   = -10.0f;
        float MaxDisplayTemp_C   = 50.0f;

        /** The detector settings `InConfig` holds now.
         *  @param InConfig the sensor's config.
         *  @return a copy of its detector-stage fields and its display window. */
        static FThermalDetectorSettings FromConfig(const FThermalConfig& InConfig);

        /** Write the ten detector-stage keys, in `thermal_config`'s names and order (`netd_c` ...
         *  `fixed_pattern_seed`; not the display window, which `thermal_config` writes elsewhere).
         *  @param Out the JSON object to add them to. */
        void WriteStageKeys(FJsonObject& Out) const;
    };

    /** The detector settings for the frame in hand — same two lives as CapturedEnvironment.
     *  ComputeTemperatureField fills the detector stack from THIS, never from the live Config:
     *  a configure_sensor landing between a capture and its readback must not reach a frame
     *  captured before it. Written per frame as `thermal_stats.detector`; sensor_config.json
     *  `thermal_config` keeps the values the session OPENED with. */
    FThermalDetectorSettings CapturedDetector;

    /** ADR-0032 decision 2 — the GROUND temperature the reflected term's `(1 − F_sky)` partner
     *  uses, for the frame in hand; same two lives as `CapturedEnvironment`.
     *
     *  What a leaning surface sees below it is the ground it faces, which by day runs 15-25 K
     *  above air on M1 and below air at night — not the air, which is what ADR-0031's reflected
     *  term used because it copied the BALANCE's `T_ground ≡ T_air` simplification. The balance
     *  keeps that simplification deliberately (see the `DEBT(physics)` at `ComputeEquilibrium_C`);
     *  only the RENDER moved. `bCapturedHaveLandscapeLevel` false means there is no landscape
     *  level in this world and this fell back to air. */
    float CapturedGroundTemperature_C = 20.0f;
    bool  bCapturedHaveLandscapeLevel = false;

    /** One-shot guard for the "no landscape level — reflecting ground at air temperature" log. */
    bool bLoggedNoLandscapeGround = false;

    /** The render set of the frame in hand; same two lives. See `FThermalCaptureView`. */
    uint64 CapturedRenderSetHash  = 0;
    int32  CapturedRenderSetCount = 0;
    int32  CapturedRenderSetComponentCount = 0;
    /** ADR-0038 — `thermal_stats.pattern_mean_unmeasured_meshes` of the frame in hand. */
    int32  CapturedPatternMeanUnmeasuredMeshes = 0;

    /** ADR-0032 — the 37-entry `eps_w(β)` table this frame reflected against, rebuilt once per
     *  `ComputeTemperatureField` from the captured environment and kept so the frame's metadata
     *  can report the very numbers the pixels used rather than re-deriving them. Entry 0 equals
     *  the environment's `SkyInbandEmissivity` by construction. */
    RS::Thermal::FSkyTiltTable CapturedSkyTiltTable;

    /** Where THIS PerformCapture's time went. Reset at its top; see ThermalStageTiming.h. */
    RS::Thermal::FStageClock StageClock;

    /** `rs.Thermal.StageTiming 2`: block until the render thread and the GPU are idle and book the
     *  wait to `Stage` — the render-thread + GPU cost of the pass just submitted. No-op otherwise. */
    void DrainGpuIntoStage(RS::Thermal::EStage Stage, bool bSendEndOfFrameUpdatesFirst = false);

    /** ADR-0055: push the true-depth check's switch and tolerances (`rs.Thermal.TrueDepth`, `.AbsTolCm`, `.RelTol`)
     *  to MPC_ThermalScene's `TrueDepth_Params` and, when the check is on, render this sensor's distance picture into
     *  TrueDepthRT: its own view with the capture state as the thermal pass has it (render mode, show-only list,
     *  hidden lists), scene depth, depth-only show flags. Call after the swap walk has decided every slot and before
     *  any material is set, so every mesh still has its own material. At a recording's first capture (editor builds)
     *  it first makes the shader rounds for those own materials (RS ADR-0053), so the picture is not drawn with the
     *  engine's default material.
     *  @param TimingInfo The capture's timing (the shader rounds' lines name its frame).
     *  @return True when the distance picture was rendered (the check is on for this capture's passes). */
    bool RenderTrueDepthPicture(const FSensorTimingInfo& TimingInfo);

    /** ADR-0055: write the true-depth switch, the tolerances and the depth-shift allowance (read from their console
     *  variables) to MPC_ThermalScene's `TrueDepth_Params` (x the switch, y AbsTolCm, z RelTol, w the allowance), for
     *  the renders this sensor sends after it.
     *  @param bCheckOn  True: the pass instances check each pixel; false: none does.
     *  @return True when the world's collection instance took the value (false: no collection, or it has no
     *          `TrueDepth_Params`). */
    bool PushTrueDepthParams(bool bCheckOn) const;

    /** ADR-0055: the depth-shift allowance in force, cm: `rs.Thermal.TrueDepth.DepthShiftAllowanceCm`, a value below 0
     *  or NaN as 0.
     *  @return The allowance, 0 or more. */
    static float DepthShiftAllowanceCm();

    /** ADR-0055: the depth-shifting slots' log line, once and at every change of their number.
     *  @param Slots  How many slots of this capture's walk draw through a depth-shift twin. */
    void LogDepthShiftSlots(int32 Slots);

    /** ADR-0055, at initialization: Config.bDisableWorldPositionOffset as it stands now is in force until the sensor
     *  shuts down (bVertexMotionHeld): on, the world's vertex movement is held off for this sensor
     *  (UVertexMotionHoldSubsystem::Acquire); off, this sensor holds nothing. A world with no hold (not a game or
     *  play-in-editor world) holds nothing, with a Warning when the setting is on. */
    void TakeVertexMotionSetting();

    /** ADR-0055, at shutdown: this sensor's hold of the world's vertex movement given up (the last holder gives every
     *  mesh its own setting back). */
    void GiveUpVertexMotionSetting();

    /** ADR-0055, at each capture: a Warning when Config.bDisableWorldPositionOffset was changed since the sensor started
     *  and differs from the value in force (it acts from the next initialization), once per change; a Log line when it
     *  is back to the value in force. */
    void WarnOnLiveVertexMotionChange();

    /** ADR-0055: the automatic hold's log line, once and at every change (FMotionHoldLogState).
     *  @param Counts  This distance picture's hold counts; null when the hold is switched off. */
    void LogMotionHold(const RS::Thermal::FMotionHoldCounts* Counts);

    /** ADR-0014: render the sun-POV depth shadow map for this sensor's view (the world's thermal subsystem does it).
     *  Virtual so a test sensor can see the state that render is sent with (ADR-0055: the check is off for it).
     *  @param ThermalSubsys        The world's thermal subsystem.
     *  @param bDepthOnlyShowFlags  Render it with the thermal pass's show flags and no translucency (branch mode:
     *                              its depth needs none of the lighting, post-processing or see-through work the
     *                              scene's own materials would bring); false keeps the capture's own (material mode). */
    virtual void RenderSunShadowDepthMap(class UThermalWorldSubsystem& ThermalSubsys, bool bDepthOnlyShowFlags);

    /** ADR-0055: the pass instance a see-through slot draws through: the unchecked twin of Checked
     *  (`bTrueDepthCheck` 0), made on first use as a copy of Checked's values and kept in UncheckedTwins, so a checked
     *  and an unchecked slot never share an instance. Every later write to Checked reaches the twin (SetPassScalar).
     *  @param Checked  The pass instance the walk resolved for the slot; not null.
     *  @return The twin; null only when no instance could be created. */
    UMaterialInstanceDynamic* UncheckedTwinOf(UMaterialInstanceDynamic* Checked);

    /** ADR-0055: the pass instance a depth-shifting slot (its own material has a Pixel Depth Offset) draws through: the
     *  depth-shift twin of Checked (`bTrueDepthShift` 1, so the check gives it the depth-shift allowance), made on
     *  first use as a copy of Checked's values and kept in DepthShiftTwins, so a checked, an unchecked and a
     *  depth-shifting slot never share an instance. Every later write to Checked reaches the twin (SetPassScalar).
     *  @param Checked  The pass instance the walk resolved for the slot; not null.
     *  @return The twin; null only when no instance could be created. */
    UMaterialInstanceDynamic* DepthShiftTwinOf(UMaterialInstanceDynamic* Checked);

    /** ADR-0055: the twin of Checked in Twins, made on first use: a sibling instance of the same parent with Checked's
     *  values and KindName set to KindValue.
     *  @param Checked    The pass instance; null gives null.
     *  @param Twins      The map of one kind of twin, keyed by the checked instance.
     *  @param KindName   The scalar that marks the twin's kind.
     *  @param KindValue  Its value on the twin.
     *  @return The twin; null only when Checked is null or no instance could be created. */
    UMaterialInstanceDynamic* TwinOf(UMaterialInstanceDynamic* Checked,
        TMap<TObjectPtr<UMaterialInstanceDynamic>, TObjectPtr<UMaterialInstanceDynamic>>& Twins, FName KindName,
        float KindValue);

    /** The render set accumulated by the CURRENT capture's swap walk
     *  (`PushPerActorEnvironmentToMIDs`), before `CapturePasses` stamps it into that frame's
     *  view. Reset at the top of the walk so a walk that binds nothing reports 0, not the
     *  previous frame's set. */
    uint64 PendingRenderSetHash  = 0;
    int32  PendingRenderSetCount = 0;
    int32  PendingRenderSetComponentCount = 0;

    /** Render set: how many COMPONENTS resolved to each member key during THIS capture's swap walk.
     *  Rebuilt every walk; consumed by `FoldRenderSetAfterWalk` and then cleared.
     *
     *  A member key is per (actor, material type), so `Landscape_2`'s entire grass HISM set is ONE
     *  key and the key survives while ANY of its components resolves. Without this count a member
     *  that lost half its components hashes identically to one that did not — which is exactly the
     *  partial residency the render set exists to show. */
    TMap<FThermalLevelKey, int32> MemberComponentsThisWalk;

    /** Fold this capture's ACTUAL render set into `PendingRenderSet*`.
     *
     *  Called at the END of the swap walk, after `SweepMemberMIDs(true)`. It cannot be done in
     *  `PushPerActorEnvironmentToMIDs`, which runs at the TOP of `CaptureThermalPass`: at that
     *  point `MemberMIDs` still describes the PREVIOUS frame — this frame's walk has not yet
     *  minted (`EnsureMemberMID`) or swept. Folding there stamped frame N with frame N-1's
     *  residency, which is a subtly wrong answer rather than a missing one. */
    void FoldRenderSetAfterWalk();

    /** ADR-0032 decision 2: the landscape level's temperature right now, and whether one exists.
     *  Reads the SAME level `PushLandscapePassScalarsToMPC` pushes as `Land_BaseT_C`, through the
     *  same key, so the ground a surface reflects and the ground the landscape material renders
     *  are one number rather than two reads that can drift apart. */
    float ResolveLandscapeGroundTemperature_C(bool& bOutHaveLandscapeLevel) const;

    /** Stencil mode: thermal values for each of the 256 values a stencil can show (RS ADR-0051). Held twice. As
     *  ClassValues: the data asset's values by class id. As a stencil table: what a pixel that shows the value is,
     *  built from ClassValues, the world's tables (USensorWorldSubsystem::GetLabelTables: the class and the owner of
     *  each value) and this sensor's overrides by actor (ActorOverrides); immutable once built, and a capture's view
     *  keeps the one it drew with. */
    struct FThermalStencilTable
    {
        float Temperature[256];
        float Emissivity[256];
        bool  Fixed[256];
        float SolarAbsorptivity[256];
    };

    /** One capture's VIEW state — everything resolved from the world that the CPU passes,
     *  the debug channels and the metadata need, and that the world could move underneath
     *  them before the readback lands. Not thermal state: nothing here is integrated, it
     *  is a copy of what was true when the shutter opened. */
    struct FThermalCaptureView
    {
        FThermalEnvironment Env;
        float  ElevFac        = 1.0f;
        float  TimeOfDay_H    = 12.0f;
        double ThermalSeconds = 0.0;
        EThermalOwnerPhysicsClock OwnerPhysicsClock = EThermalOwnerPhysicsClock::FollowOwner;
        /** ADR-0048 decision 13: the detector settings in force when the shutter opened. */
        FThermalDetectorSettings Detector;
        /** ADR-0032 decision 2: the LANDSCAPE level's temperature this capture reflects off the
         *  ground half of a tilted surface's hemisphere, and whether there WAS a landscape level
         *  (false → the air temperature, and a once-per-sensor log). Snapshotted with the rest of
         *  the view because the level integrates between a capture and its readback. */
        float  GroundTemperature_C = 20.0f;
        bool   bHaveLandscapeLevel = false;
        /** The RENDER SET this capture's thermal pass actually drew — the number of actor
         *  bindings the per-capture swap walk pushed to, and an order-independent hash of their
         *  names. Filled after the walk (which runs inside `CapturePasses`, i.e. AFTER the rest
         *  of this struct is snapshotted in `PrepareCapture`). */
        uint64 RenderSetHash  = 0;
        int32  RenderSetCount = 0;
        int32  RenderSetComponentCount = 0;
        /** ADR-0038: static-mesh assets excluded from a PatternMean so far in this world for want
         *  of a baked sun table (`UThermalWorldSubsystem::GetPatternMeanUnmeasuredMeshCount`),
         *  read after the walk. */
        int32  PatternMeanUnmeasuredMeshes = 0;
        /** Stencil mode: the stencil table in force at the capture (RS ADR-0051), so a label or override changed
         *  between the capture and its export does not reach the frame. */
        TSharedPtr<const FThermalStencilTable> StencilTable;
    };

    /** Per-capture view snapshots keyed by the capture's frame number, consumed and erased
     *  when that frame's readback lands (ADR-0025 rendezvous-by-frame-number:
     *  align by IDENTITY, never freshness). The async readback lands 1-2 frames late, so
     *  without this a frame is decoded and stamped with a LATER frame's air/sky
     *  temperature — invisible at a frozen clock, wrong the moment time runs or a
     *  set_time_of_day lands between captures. */
    TMap<int64, FThermalCaptureView> CaptureViewByFrame;

    /** One-shot guard for the "no snapshot for this frame" warning. */
    bool bLoggedMissingCaptureView = false;

    /** Restore the whole capture view (environment, sun elevation, time of day, thermal
     *  seconds) from the snapshot taken for `FrameNumber` and drop it. Warns once and
     *  leaves the latest values in place when the frame has no snapshot (a readback that
     *  outlived its capture). */
    void AdoptCaptureViewForFrame(int64 FrameNumber);

    /** The data asset's thermal values by class id (BuildThermalLUT), which every stencil table reads. */
    FThermalStencilTable ClassValues;
    /** Stencil mode: the stencil table in force, built by RefreshStencilTable. */
    TSharedPtr<const FThermalStencilTable> StencilTable;
    /** The world's label generation StencilTable was built at. */
    uint32 StencilTableGeneration = 0;
    /** ActorOverrides or ClassValues changed since StencilTable was built. */
    bool bStencilTableStale = true;
    /** The stencil table of the frame being exported (AdoptCaptureViewForFrame); PopulatePerPixelFromLUT reads it. */
    TSharedPtr<const FThermalStencilTable> CapturedStencilTable;
    /** Stencil mode: the stencil table in force, built again first when the world's label generation moved or this
     *  sensor's overrides changed since it was built; never per frame otherwise, and never a world walk. For each value:
     *  the override of its owner (OwnerOfStencil) when this sensor holds one, with, where the tag names none, the
     *  temperature, emissivity and absorptivity of the class it stands for, or for an unlabelled mesh's private number (class 0)
     *  the data asset's entry at that number; else the values of the class it stands for (ClassOfStencil).
     *  @return The table, valid until the next change. */
    const TSharedPtr<const FThermalStencilTable>& RefreshStencilTable();

    // Per-actor stencil auto-allocation tracking
    struct FStencilAllocation
    {
        TWeakObjectPtr<UMeshComponent> MeshComponent;
        uint8 AllocatedStencilID;
        /** The mesh's class when the number was handed out (0: unlabelled). */
        uint8 OriginalStencilID;
        /** The actor's internal FName: what ReleaseActorAllocations matches an allocation by. */
        FString ActorInternalName;
        /** The actor's export name (FRsNameRegistry::NameForWriting) at allocation: what
         *  sensor_config.json `stencil_allocations[].actor_name` writes. */
        FString ActorExportName;
    };
    TArray<FStencilAllocation> StencilAllocations;

    /** The name an allocation carries (FStencilAllocation::ActorExportName): recorded as written
     *  (FRsNameRegistry::NameForWriting) when this sensor writes its sensor_config.json — the one
     *  file `stencil_allocations` reaches — else a lookup. */
    FString AllocationName(const AActor* Actor) const;

    // ========================================================================
    // Material Mode (M3.10) — runtime artifacts
    // ========================================================================

    /** Render target for the material-mode dual pass. RGBA16f: ε, T_surface (°C), F_sky and
     *  validity, in the layout Thermal/ThermalPixelDecode.h states. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> ThermalDataRT;

    /** Async readback for ThermalDataRT. */
    TUniquePtr<FSensorAsyncReadback> ThermalDataAsyncReadback;

    // ADR-0023: second RT for the gated material-id pass (seg-style dual-pass). The
    // swapped MIDs flood emissive with their MaterialTypeId (bEmitMaterialId=1); we
    // read R and decode round(R). Captured only when a material_type output is
    // requested (WantsMaterialIdPass); RGBA16f like ThermalDataRT.
    /** Material mode: the RGBA16f render target of the material-id pass, where each MID draws its
     *  material-type id into R. Rendered only when a MaterialType output (or every debug channel)
     *  is asked for. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> ThermalIdRT;

    /** Async readback for ThermalIdRT. */
    TUniquePtr<FSensorAsyncReadback> ThermalIdAsyncReadback;

    /** ADR-0055: this sensor's own distance picture (R32f, the sensor's size), rendered before each capture's swap
     *  with the scene's own materials; every pass instance reads it as `TrueDepthTex`. Made in InitializeMaterialMode
     *  before the first pass instance, released in ShutdownMaterialMode. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> TrueDepthRT;

    /** ADR-0055: the unchecked twin of each checked pass instance a see-through slot resolved to (UncheckedTwinOf),
     *  keyed by the checked instance. A twin no walk used is dropped after that walk. */
    UPROPERTY(Transient)
    TMap<TObjectPtr<UMaterialInstanceDynamic>, TObjectPtr<UMaterialInstanceDynamic>> UncheckedTwins;

    /** ADR-0055: the depth-shift twin of each checked pass instance a depth-shifting slot resolved to
     *  (DepthShiftTwinOf), keyed by the checked instance. A twin no walk used is dropped after that walk. */
    UPROPERTY(Transient)
    TMap<TObjectPtr<UMaterialInstanceDynamic>, TObjectPtr<UMaterialInstanceDynamic>> DepthShiftTwins;

    /** ADR-0055: the check's state as written to the log: logged once, and again at every change of the VALUES (a
     *  tolerance or allowance change smaller than the printed digits is a change). The values are kept only while the
     *  check is on. */
    struct FTrueDepthLogState
    {
        enum class EKind : uint8 { Off, NoPicture, NoCollection, On };
        EKind Kind = EKind::Off;
        float AbsTolCm = 0.0f;
        float RelTol = 0.0f;
        float AllowanceCm = 0.0f;
        /** Bit for bit, so a NaN tolerance is one state, not a new one at every capture. */
        bool operator==(const FTrueDepthLogState& Other) const
        {
            return Kind == Other.Kind && FMemory::Memcmp(&AbsTolCm, &Other.AbsTolCm, sizeof(float)) == 0
                && FMemory::Memcmp(&RelTol, &Other.RelTol, sizeof(float)) == 0
                && FMemory::Memcmp(&AllowanceCm, &Other.AllowanceCm, sizeof(float)) == 0;
        }
    };
    /** Unset before the first capture. */
    TOptional<FTrueDepthLogState> LastTrueDepthState;

    /** ADR-0055: the number of depth-shifting slots as written to the log (LogDepthShiftSlots); unset before the first
     *  walk. */
    TOptional<int32> LastDepthShiftSlots;

    /** ADR-0055: the automatic hold of moving meshes for the distance picture, as written to the log: once, and again
     *  at every change of its counts or its switch (`rs.Thermal.TrueDepth.HoldMovingMeshes`), or of whether the
     *  world's vertex movement is held off (Config.bDisableWorldPositionOffset of some thermal sensor). */
    struct FMotionHoldLogState
    {
        bool bOn = false;
        bool bWorldHeld = false;
        RS::Thermal::FMotionHoldCounts Counts;
        bool operator==(const FMotionHoldLogState& Other) const
        {
            return bOn == Other.bOn && bWorldHeld == Other.bWorldHeld && Counts == Other.Counts;
        }
    };
    /** Unset before the first distance picture. */
    TOptional<FMotionHoldLogState> LastMotionHoldState;

    /** ADR-0055: Config.bDisableWorldPositionOffset as taken at this sensor's initialization, in force until it shuts
     *  down (false while not initialized, and in a world with no hold). What sensor_config.json states. */
    bool bVertexMotionHeld = false;

    /** Config.bDisableWorldPositionOffset when last looked at (initialization, then each capture): a change is warned
     *  about once. */
    bool bLastSeenVertexMotionSetting = false;

    /** Per-class MIDs used for untagged actors when fallback is StencilClass.
     *  Keyed by ClassID byte; values are MIDs of Config.ThermalPassMaterial
     *  with scalar params (Emissivity, SolarAbsorptivity, FixedTemperature_C,
     *  IsFixed) populated from the palette. bUseThermalTexture=0. */
    UPROPERTY(Transient)
    TMap<uint8, TObjectPtr<UMaterialInstanceDynamic>> ClassFallbackMIDs;

    // ADR-0020: shared MID per MATERIAL TYPE (mirrors ClassFallbackMIDs which is
    // per semantic class). Keyed by FMaterialTypeEntry::TypeName. Built at init
    // from Config.MaterialLibrary; pushed env scalars each capture.
    /** Material mode: one shared MID per material type of Config.MaterialLibrary, keyed by the
     *  type's name; built at init, its environment scalars pushed each capture. */
    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UMaterialInstanceDynamic>> MaterialTypeMIDs;

    /** Exact reverse map material→type, rebuilt at init and at every capture
     *  (RefreshMaterialTypeReverseMap). */
    TMap<const UMaterialInterface*, FName> MaterialTypeReverseMap;

    // ADR-0022: minted MIDs for inline per-slot overrides, keyed by a hash of the
    // inline FMaterialThermal so identical values share one MID.
    /** Material mode: the MIDs made for inline per-slot overrides, keyed by a hash of the inline
     *  FMaterialThermal, so identical values share one MID. */
    UPROPERTY(Transient)
    TMap<uint32, TObjectPtr<UMaterialInstanceDynamic>> InlineOverrideMIDs;

    /** Last ENVIRONMENT scalars pushed to the per-type/inline MID pools — replayed
     *  onto a lazily-minted inline MID so it isn't stale for the frame it's created
     *  in. BaseT_C is deliberately NOT here: a bulk temperature is world state, read
     *  from the MID's level (contract section 2). */
    float CachedPushSolar_C = 0.0f;
    float CachedPushSkyOpen = 1.0f;

    /** Single MID used for untagged actors when fallback is Ambient (or as
     *  deeper fallback when StencilClass is selected but a mesh has no
     *  stencil). Default scalars: ε=0.95, α_s=0.5, IsFixed=0. */
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> AmbientFallbackMID;

    /** Per-actor MID binding for actors with RS_ThermalTex= and/or RS_Thermal=
     *  tags. Created by ReconcileActorMIDBinding, released by ReleaseActorMIDBinding /
     *  OnActorRemoved.
     *
     *  Note: this MUST be USTRUCT and the containing TArray below MUST be a
     *  UPROPERTY. The MID is created with `this` (sensor) as Outer, but
     *  UE's garbage collector does NOT keep an inner-of-X alive just because
     *  X is alive — it only follows UPROPERTY references. Without the
     *  reflection wrappers, the MID is unreachable from GC's perspective
     *  and gets collected at the next GC pass (default ~60s of PIE), after
     *  which CaptureThermalPass crashes calling SetMaterial on a stale
     *  pointer. ClassFallbackMIDs and AmbientFallbackMID do not have this
     *  problem because they are already correctly UPROPERTY. */
    UPROPERTY(Transient)
    TArray<struct FThermalMaterialModeBinding> ActorMIDBindings;

    // ADR-0027 2b: one MID per (actor, class/type) for every MEASURABLE member of a pooled
    // class/type key, keyed by the MEMBER KEY (`FThermalLevelKey::Actor` names the actor).
    // Minted in the capture swap loop, pushed each capture like a per-actor binding, swept after
    // each complete walk and by the H9 orphan sweep. UPROPERTY for the GC reason above.
    /** Material mode: one MID per (actor, class or type) for each actor of a pooled class or type
     *  whose own sun-pattern mean can be measured, keyed by its member level key; made and pushed
     *  in the capture walk. An entry goes when its actor is gone, when a complete walk no longer
     *  resolves the actor to that key (a hidden actor and a landscape whose grass the world owns are
     *  kept), when the actor gains a per-actor binding, and at shutdown. */
    UPROPERTY(Transient)
    TMap<FThermalLevelKey, FThermalMemberMID> MemberMIDs;

    // ========================================================================
    // Thermal LEVEL keys — the world-side bulk temperature each MID pool reads
    // (surface-state contract sections 2/4). The sensor owns NO thermal state:
    // it creates the keys, and reads their levels each capture.
    // ========================================================================

    /** The one landscape key, set in InitializeMaterialMode when the world actually
     *  has a Landscape-class actor. Unset ⇒ the landscape push falls back to air. */
    TOptional<FThermalLevelKey> LandscapeLevelKey;

    /** Last `Land_PatternMean` actually logged, so the per-capture push reports the number only
     *  when it MOVES (it moves when the sun does) instead of once per capture. -1 = never. */
    mutable float LastLoggedPatternMean = -1.0f;

    /** One-shot guard so a missing level (a programming error — every MID's creator
     *  registers its key) reports once instead of once per MID per capture. */
    bool bLoggedMissingLevel = false;

    /** One-shot guard for the missing-ThermalPassMaterial warning (H9b). Loud once, because
     *  since H9 a rescan RELEASES every per-actor binding before re-binding, so an unset
     *  pass material silently empties ActorMIDBindings and puts the whole scene on the
     *  StencilClass / Ambient fallback; once, because the alternative is one line per actor
     *  per rescan. */
    bool bLoggedMissingPassMaterial = false;

public:
    /** The non-directional UThermalObjectComponent that owns this actor's rendered
     *  temperature, or nullptr. THE test — ApplyMaterialModeBindingToActor and the
     *  pin guard both call it, so the bind path and the RPC that refuses a pin cannot
     *  disagree about who owns the temperature. Directional sources (the sun)
     *  contribute via axis 3 only and own no surface, so they do not count.
     *
     *  The FIRST NON-DIRECTIONAL component, not "the first component, if it happens to
     *  be non-directional" (H8e): FindComponentByClass returns whichever component the
     *  actor's set yields first, so an actor carrying a directional source AND a dynamic
     *  body read as having NO temperature owner whenever the directional one came out
     *  first — and the level and the component's bulk would then both claim the surface,
     *  which is the exact double temperature H8b removed.
     *  @param Actor  The actor; null gives nullptr.
     *  @return The first UThermalObjectComponent of the actor's components that is not
     *          directional, in the order the actor's component set yields them; nullptr when
     *          there is none. */
    static UThermalObjectComponent* FindTemperatureOwningComponent(const AActor* Actor);

    /** The actor's thermal data TEXTURE, resolved from its `RS_ThermalTexPattern=` /
     *  `RS_ThermalTex=` tags, together with the decode remap the material applies:
     *      T_surface_from_texture = lerp(OutMin_C, OutMax_C, Sample.R) + OutOffset_C
     *  Pattern wins when both tags are present (the more specific intent — and a
     *  normalized pattern texture read under absolute decode renders visibly wrong).
     *  Defaults (Min=0, Max=1, Offset=0) make absolute mode the no-op default.
     *
     *  Returns the LOADED UTexture, or nullptr when there is no tag at all OR the path
     *  does not resolve; `bOutHasTextureTag` separates those two and `OutTexturePath`
     *  carries the path the tag named either way. ONE spelling of the tag -> texture
     *  rule (H8e), because the bind path and the level-ownership predicate below must
     *  reach the same verdict about whether texels own this actor's temperature.
     *
     *  `bLogDiagnostics` gates the AUTHORING warnings (both tag forms on one actor; a
     *  malformed pattern tag): the bind path is the authoritative reader and logs them,
     *  while a guard that merely ASKS the question passes false — so consulting the
     *  predicate can never double a warning. The prefixes are a sensor's Config values;
     *  a caller with no sensor (the pin RPC) passes the class defaults, which is the
     *  only spelling anything in RS uses.
     *
     *  Only the actor's own Tags are read, and of each form only the first tag whose key matches
     *  (ParseRsTag: ignoring case, '=' or ':'). The body is split at ',' with empty fields KEPT in
     *  place, so every field keeps its position (testbed 2.1i: dropping them shifted the later ones
     *  left, and `RS_ThermalTex=,5` read the path "5.5"). A tag counts as no tag of that form — and
     *  the other form is used if present — when a REQUIRED field is empty or whitespace only (the
     *  path; the pattern's min_c and max_c; an empty body is an empty path), with a Warning, or,
     *  for the pattern form, when it has fewer than 3 fields, with a Warning. An empty OPTIONAL
     *  field (offset_c) reads its default, 0. Test: RealisticSensors.Thermal.TexTag.EmptyFieldsKeepTheirPlace.
     *  @param Actor                The actor; null gives nullptr with every out at its default.
     *  @param TexTagPrefix         The absolute tag's key, `path[,offset_c]`.
     *  @param TexPatternTagPrefix  The pattern tag's key, `path,min_c,max_c[,offset_c]`.
     *  @param bLogDiagnostics      Log the authoring Warnings (both forms present; a pattern tag
     *                              with fewer than 3 fields; a tag with an empty required field).
     *  @param OutTexturePath       Receives the chosen tag's path, made an object path (a
     *                              package-only `/Game/A/B` becomes `/Game/A/B.B`); empty with no
     *                              tag.
     *  @param bOutHasTextureTag    Receives whether a usable tag of either form was found.
     *  @param OutMin_C             Receives the pattern tag's min_c, deg C; 0 otherwise.
     *  @param OutMax_C             Receives the pattern tag's max_c, deg C; 1 otherwise.
     *  @param OutOffset_C          Receives the chosen tag's offset_c, deg C; 0 when it has none.
     *                              Numbers are read with Atof: a field that is not a number reads
     *                              0 (an empty field: see above).
     *  @return The texture, loaded now if it is not already (FSoftObjectPath::TryLoad);
     *          nullptr with no usable tag, or when the path loads nothing or no UTexture. */
    static UTexture* ResolveThermalDataTexture(const AActor* Actor,
                                               const FString& TexTagPrefix,
                                               const FString& TexPatternTagPrefix,
                                               bool bLogDiagnostics,
                                               FString& OutTexturePath,
                                               bool& bOutHasTextureTag,
                                               float& OutMin_C,
                                               float& OutMax_C,
                                               float& OutOffset_C);

    /** THE level-ownership rule (H8e), VALUE form: an `actor_override` LEVEL owns an
     *  actor's rendered temperature only when nothing else does — no non-directional
     *  thermal component (H8b) and no data texture that LOADS (H8c). This is exactly
     *  what ApplyMaterialModeBindingToActor's `bOwnsLevel` is, which is the point: the
     *  pin RPC refuses on this test exactly the pins the next rescan would delete. It is
     *  no longer the WHOLE of that guard -- since 2026-09-20 a pin is also refused when
     *  the actor's tag FIXES the temperature, which deletes nothing and strands instead
     *  (ADR-0026 decision 5). Inline because it is one comparison and the callers must
     *  not drift.
     *  @param Comp               The actor's temperature-owning component
     *                            (FindTemperatureOwningComponent), or null.
     *  @param LoadedDataTexture  The actor's loaded data texture (ResolveThermalDataTexture), or
     *                            null.
     *  @return true when both are null. */
    static bool ActorOverrideLevelOwnsTemperature(const UThermalObjectComponent* Comp,
                                                  const UTexture* LoadedDataTexture)
    {
        return Comp == nullptr && LoadedDataTexture == nullptr;
    }

    /** Does the actor carry an `RS_Thermal=` override tag, and what does it say? The one
     *  spelling of that question, so the bind path and the predicate below cannot drift.
     *  @param Actor             The actor; only its own Tags are read (not component tags).
     *  @param ThermalTagPrefix  The tag's key, with or without one trailing '=' or ':'.
     *  @param OutValue          Emptied, then receives the first matching tag's value, trimmed
     *                           (it may be empty).
     *  @return true when a tag is the key followed by '=' or ':' (compared ignoring case); false
     *          for a null Actor, no such tag, or a key that is empty or only a separator. */
    static bool FindThermalOverrideTag(const AActor* Actor, const FString& ThermalTagPrefix,
                                       FString& OutValue);

    /** IS THIS ACTOR BOUND BY THE PER-ACTOR BIND PATH — value form. A WIDER question than
     *  `ActorOverrideLevelOwnsTemperature`, and a different one: that asks who owns the
     *  TEMPERATURE, this asks whether `ApplyMaterialModeBindingToActor` mints a per-actor
     *  MID at all. A tag-only actor (`RS_Thermal=temp=40`, no component, no texture) OWNS
     *  its actor_override level and is still BOUND, and the two answers part company there.
     *
     *  This is the predicate ADR-0027 2b's member rule needs: `EnsureMemberMID` refuses to
     *  mint a member MID for a bound actor whatever binds it (`bActorBound` in the capture
     *  swap loop is exactly "the walk found a per-actor MID for this actor"), so a member
     *  level on a bound actor renders nowhere. `ApplyMaterialModeBindingToActor`'s
     *  NothingBinds early-out and `pin_thermal_level`'s member guard both read THIS.
     *  @param Comp               The actor's temperature-owning component, or null.
     *  @param LoadedDataTexture  The actor's loaded data texture, or null.
     *  @param bHasThermalTag     The actor carries a thermal override tag (FindThermalOverrideTag).
     *  @return true when any of the three is present. */
    static bool ActorHasThermalBinding(const UThermalObjectComponent* Comp,
                                       const UTexture* LoadedDataTexture,
                                       bool bHasThermalTag)
    {
        return LoadedDataTexture != nullptr || Comp != nullptr || bHasThermalTag;
    }

    /** The same predicate, ACTOR form, for a caller that has not done the bind path's work
     *  (the pin RPC). Reports WHICH of the three binds, so a refusal can name it and send
     *  the caller somewhere that works — and, for the tag, whether the tag FIXES the
     *  temperature (`temp=` / `fixed=` / the legacy leading bare number), because that
     *  decides whether the binding reads a LEVEL at all: `bUsesTier1 = !bFixed && no
     *  component && no texture`, and a fixed binding renders `FixedTemperature_C` and reads
     *  no level, so "pin the actor_override level" would be wrong advice for it. Rung 1
     *  only — a palette class default that fixes the temperature is invisible here (see the
     *  implementation).
     *  @param Actor                    The actor; null gives false, with every out null or false.
     *  @param ThermalTagPrefix         The thermal override tag's key.
     *  @param TexTagPrefix             The absolute data-texture tag's key.
     *  @param TexPatternTagPrefix      The pattern data-texture tag's key.
     *  @param OutComp                  Receives FindTemperatureOwningComponent(Actor).
     *  @param OutDataTexture           Receives ResolveThermalDataTexture's texture (loaded now if
     *                                  it was not), or null. RS's own texture-tag authoring
     *                                  Warnings are off (bLogDiagnostics false); the engine's
     *                                  "Failed to find object" load Warning for a path that loads
     *                                  nothing is not, nor are the Warnings and Errors
     *                                  ParseMaterialThermalOverride logs for a malformed thermal
     *                                  tag.
     *  @param bOutHasThermalTag        Receives FindThermalOverrideTag's answer.
     *  @param bOutTagFixesTemperature  Receives whether that tag, parsed as the bind path parses
     *                                  it, fixes the temperature; false with no tag.
     *  @return The value form's answer over the three. */
    static bool ActorHasThermalBinding(const AActor* Actor,
                                       const FString& ThermalTagPrefix,
                                       const FString& TexTagPrefix,
                                       const FString& TexPatternTagPrefix,
                                       UThermalObjectComponent*& OutComp,
                                       UTexture*& OutDataTexture,
                                       bool& bOutHasThermalTag,
                                       bool& bOutTagFixesTemperature);

protected:
    /** Create-or-adopt the level for `Key` and stamp this MID's material bundle and
     *  environment probe onto it, UNCONDITIONALLY — a level a pin created keeps its
     *  pin and gains its material (contract section 5). Never touches T_C /
     *  LastThermalSeconds: the world owns those. */
    void RegisterLevelKey(const FThermalLevelKey& Key, const FMaterialThermal& Mat,
                          const FVector& ProbeLocation) const;

    /** Drop the actor's ActorOverride level, if it has one, because nothing renders it
     *  any more. TWO callers, and since H8e they are the only two:
     *    * the OWNERSHIP FLIP — the binding just re-applied does not own a temperature
     *      because a thermal component or a data texture took it (H8c), on
     *      ApplyMaterialModeBindingToActor's !bOwnsLevel branch;
     *    * ReconcileActorMIDBinding, when a binding was actually RELEASED and the re-apply replaced it
     *      with nothing — no tag and no component, so the actor renders through the
     *      StencilClass / Ambient fallback (H8d, moved out of the Apply early-out by
     *      H8e so that an actor which was never bound keeps a pin placed ahead of its tag).
     *  `Reason` is the clause the log line prints for which.
     *
     *  A no-op when no level was registered, which is the ordinary case. Logs at WARNING
     *  when a PIN went with the level — a declared temperature stopped being honoured —
     *  and at Log otherwise, which is ordinary bookkeeping. A plain rescan that re-binds
     *  keeps its level (see ReleaseActorMIDBinding), and actor removal goes through
     *  OnActorRemoved. */
    void RemoveActorOverrideLevel(const AActor* Actor, const TCHAR* Reason) const;

    /** The same removal for a caller whose ACTOR IS ALREADY GONE (H9b): the streaming sweep
     *  holds a dead weak pointer, so it passes the key the binding recorded at bind time and
     *  a label for the log line. The actor form above is this one with the key derived. */
    void RemoveActorOverrideLevel(const FThermalLevelKey& Key, const TCHAR* ActorLabel,
                                  const TCHAR* Reason) const;

    /** MIDs minted DURING a capture walk, with the level key each reads — an inline override MID
     *  or, since ADR-0027 2b, a member MID. Their creation-time `BaseT_C` replay is deferred with
     *  the cold start (it would read the 25 C struct default), and re-pushed once the seed has
     *  happened. A MEMBER entry is replayed through `PushMemberMIDScalars`, so its first frame
     *  carries its own `m` and not the pooled creation default. */
    TArray<TPair<TObjectPtr<UMaterialInstanceDynamic>, FThermalLevelKey>> MIDsMintedDuringWalk;

    /** How many FLevelColdStartDeferral scopes THIS sensor holds open. While > 0, a MID this sensor
     *  mints goes on `MIDsMintedDuringWalk`, because its level's seed is owed, not taken. The
     *  world's own count (UThermalWorldSubsystem::FThermalColdStartScope) decides the seed; this one
     *  decides only this sensor's replay list (testbed 2.1f B). */
    int32 ColdStartScopesHeld = 0;

    /** RAII: this sensor's deferral. Opens a world cold-start scope on this sensor's OWN world's
     *  subsystem (UThermalWorldSubsystem::FThermalColdStartScope; see it for why the deferral
     *  exists) and counts itself in `ColdStartScopesHeld`. On close, in this order: the world scope
     *  closes (the owed seed, if this was the world's outermost scope), the count drops, and at 0
     *  `FlushMIDsMintedDuringWalk` replays onto what this sensor minted — seed, then flush.
     *
     *  The capture path scopes it to the swap walk alone, not to the whole function: the deferral
     *  has to end as soon as the walk stops minting, while the surrounding scope continues on to
     *  render and then restore the swapped materials. */
    struct FLevelColdStartDeferral
    {
        explicit FLevelColdStartDeferral(UThermalSensor* InOwner);
        ~FLevelColdStartDeferral();
        FLevelColdStartDeferral(const FLevelColdStartDeferral&) = delete;
        FLevelColdStartDeferral& operator=(const FLevelColdStartDeferral&) = delete;

    private:
        UThermalSensor* Owner;
        TOptional<UThermalWorldSubsystem::FThermalColdStartScope> WorldScope;
    };

    /** Push `BaseT_C` to every MID minted during the walk, now that its level has been seeded, and
     *  clear the list. A MID minted mid-walk otherwise renders the 25 C struct default on the frame
     *  it appears. */
    void FlushMIDsMintedDuringWalk();

    /**
     * MINT (or find) the per-actor MEMBER MID for one resolved slot — the ADR-0027 2b step of the
     * capture swap loop. Returns null when this slot does not get one, which is every case but
     * the eligible one:
     *   * the slot's MID is not a pooled class/type MID (`!Pooled.bPooled`) — a per-actor binding
     *     or the ambient pool;
     *   * the owning actor already has a per-actor BINDING (`bActorBound`) — the bind path owns
     *     that actor's temperature and its ActorOverride key, and a member key must never coexist
     *     with one on the same actor;
     *   * the actor's geometry is not MEASURABLE — skeletal or CPU-inaccessible. That actor keeps
     *     the POOLED MID and the pooled key's flat level, which is decision 2's fallback rule
     *     unchanged (S13's skeletal subject rides this).
     *
     * On a mint it registers the member level with the TYPE's `FMaterialThermal` and a probe at
     * the actor, and asks for a cold start — deferred like an inline mint, because a level created
     * mid-walk must be seeded after the walk, not during it.
     *
     * On a HIT it marks the entry seen (that is what keeps the sweep off it) and re-registers the
     * level when the level itself is gone — only ANOTHER material-mode sensor's sweep can do
     * that under a live MID, since this sensor's own removals always take the entry with the
     * level — when it exists but carries no probe (a client created it by pinning), or when the
     * actor has MOVED far enough that its probe no longer samples where it is. Whether that
     * register left the level needing a COLD START is then read back off the level itself
     * (RegisterLevel arms the sentinel for a creation AND for a material change), because a key
     * seeded by nobody renders its struct default — or a stale pin — for the whole of a run at
     * clock rate 0.
     */
    /** A member's level registered again at its actor, when it is gone, has no probe, or its probe is more than 1 m
     *  from the actor, and cold-started when that register armed it (EnsureMemberMID's hit, shared with branch mode's
     *  FollowBranchMembers).
     *  @param MemberKey  The member's level key.
     *  @param Entry      Its entry (its Mat is registered).
     *  @param Owner      Its actor. */
    void RestampMemberIfMoved(const FThermalLevelKey& MemberKey, FThermalMemberMID& Entry, AActor& Owner);

    UMaterialInstanceDynamic* EnsureMemberMID(const FThermalPooledSlot& Pooled, AActor* Owner,
                                              UMaterialInstanceDynamic* PooledMID,
                                              const FVector& SunDirToward, bool bActorBound,
                                              FThermalLevelKey* OutMemberKey = nullptr);

    /** Push one MEMBER MID its per-capture scalars: `BaseT_C` from its own member level,
     *  `SolarGain_C` / `SkyOpenness` from the environment AT THE ACTOR, and `PatternMean` the
     *  actor's OWN measured mean. The same push a bound per-actor MID gets — one spelling, so the
     *  per-capture loop and the mid-walk mint replay cannot drift.
     *
     *  `AtmFac` is `GetSolarAtmosphericFactor()` (`sin(elev)^(k-1)`), NOT the elevation factor:
     *  the pattern's own `saturate(N·Sun)` is the shape half per pixel. See the reason in full at
     *  `PushPerActorEnvironmentToMIDs`.
     *
     *  `PatternMeanMemo`, when given, holds each ACTOR's measured mean for this push: an actor
     *  with several member keys (one per material type — M1's InstancedFoliageActor_0 has three)
     *  is measured once, not once per key. Same actor, same sun, same capture: the same number. */
    void PushMemberMIDScalars(const FThermalLevelKey& Key, const FThermalMemberMID& Entry,
                              float AtmFac, const FVector& SunDirToward, bool bHaveSun,
                              TMap<const AActor*, float>* PatternMeanMemo = nullptr);

    /** Drop member MIDs that no longer describe anything, and their UNPINNED levels (ADR-0027 2b
     *  lifetime). `bAfterFullWalk` means the caller just completed a world-wide swap walk, so an
     *  entry it did not mark is one the actor stopped resolving to — retagged, or its library
     *  binding changed. Without it only a GONE actor is swept, which is what the H9 orphan sweep
     *  in Rescan asks for. A member that is still present but wholly HIDDEN counts as seen (the
     *  swap loop skips invisible meshes, and hiding an object says nothing about its temperature).
     *  A PINNED level is never removed: a pin is declared state and outranks the sweep. Returns
     *  how many entries went. */
    int32 SweepMemberMIDs(bool bAfterFullWalk);

    /** Drop every member MID and UNPINNED member level belonging to ONE actor, whatever type each
     *  is of. The bind path's half of the 2b lifetime rule: an actor that gains a per-actor
     *  binding must not keep a member level a moment longer, or get_levels() reports two
     *  temperatures for one surface. Returns how many entries went. */
    int32 RemoveMemberLevelsForActor(const AActor* Actor, const TCHAR* Reason);

    /** Remove one member LEVEL unless it is pinned. Logs at Log — a level disappearing is a change
     *  in what `get_levels()` reports — and says at Warning when a pin is what kept it. */
    void RemoveMemberLevel(const FThermalLevelKey& Key, const TCHAR* Reason) const;

    /** Read one MID's bulk temperature from its level. A missing level is a
     *  programming error (reported once); the fallback is the local air temperature.
     *
     *  `OutSolarDilution`, when asked for, is the SAME level's `LastSolvedSolarDilution`
     *  — the `W_env/H` the solver's own blend used, which every level-backed pattern gain
     *  must carry (ADR-0029 decision 3). One lookup, so the gain and the base a MID renders
     *  cannot come from two different levels; 1 on the air fallback, where there is no
     *  level to be zero-mean about. */
    float ResolveLevelT_C(const FThermalLevelKey& Key, float FallbackAirT_C,
                          float* OutSolarDilution = nullptr);

    /** The `PatternMean` a SHARED value set subtracts (a class-fallback, material-type, inline or ambient MID): the
     *  shape factor `m` its level is solved with, read from the solve (`ComputeLevelSolarShapeFactor` of the same key),
     *  never derived a second way. The shader writes `T = BaseT_C + alpha*SolarGain_C*SunVis*(sat(N.Sun)*ShadowVis
     *  - PatternMean)`, and that pattern is zero-mean about the level only when `PatternMean` is the level's own `m`;
     *  for these keys that is the flat sheet's `sin(elev)` (ADR-0027 decision 2b, amended 2026-12-21). It follows the
     *  sun, so it is pushed every capture beside `BaseT_C`. With no directional source the isotropic 0.25, the value
     *  every such set held before: the shader's pattern term is then multiplied by a sun visibility of 0, and keeping
     *  the old number keeps every scalar of a sunless world as it was.
     *  @param ThermalSubsys  The world's thermal subsystem; null gives the isotropic 0.25.
     *  @param Key            The set's level key, the one its `BaseT_C` is read from.
     *  @param bSunSource     Whether the world has a directional source (`FindDirectionalSource` not null).
     *  @return The pattern mean to push. */
    static float SharedSetPatternMean(const UThermalWorldSubsystem* ThermalSubsys, const FThermalLevelKey& Key,
                                      bool bSunSource);

    /** Parse an RS_Thermal= override value as a sparse patch onto `InOut`
     *  (ADR-0010 per-instance override). Function-call grammar:
     *    [Preset] [, positional… | , key=value…]
     *    positional order: temp, eps, alpha, tau, offset, curv, noisescale, noiseamp
     *    leading bare number → fixed temp (legacy); leading preset name → base stamp;
     *    first key=value switches to named mode. tau accepts fast|medium|slow.
     *    named only: fixed, rho, cp, k, and skyview (FMaterialThermal::SkyViewFactor, 0..1
     *    clamped — the sky-view factor of the actor's own level; without it the base's
     *    value stands, 0.5 unless a preset or palette says otherwise).
     *  `skyview` is NOT `svf`: `svf=` is a key of the component tags (RS_ThermalDynamic= /
     *  RS_ThermalPhysics= / RS_ThermalSource=) and sets UThermalObjectComponent::
     *  SkyViewFactorOverride (default 1.0, a cap on the environment's SkyOpenness) — the
     *  one a component's balance uses. `skyview=` acts only where the actor owns its own
     *  level (no component, no loaded data texture, not fixed); elsewhere the bind path
     *  warns once (WarnOnceSkyViewInert).
     *  Every numeric value must contain a NUMBER, read as Atof reads it ("45", "-5.5", ".5",
     *  "1e-3", "45C"): a bare token filling a positional slot, and the value of a named key.
     *  One that does not ("skyview:1.0" — a key takes '=' inside the tag —, a mistyped preset,
     *  "-", `temp=abc`, `temp=`, "nan") applies nothing from its token or key, and with
     *  DiagnosticsActor (the bind path) is an Error naming the tag value, the actor and the
     *  token, once per actor and tag value. It used to be read as 0, which for `temp` pinned
     *  the actor at 0 degC.
     */
    bool ParseMaterialThermalOverride(const FString& Value,
                                      FMaterialThermal& InOut,
                                      FThermalOverrideSetFlags& OutSet,
                                      const AActor* DiagnosticsActor = nullptr) const;

    /** One Warning per actor and tag value: its `skyview=` has no effect, Why, and which key
     *  applies instead. */
    static void WarnOnceSkyViewInert(const AActor* Actor, const FString& TagValue, const TCHAR* Why);

public:
    /** Override so a session reset also drops the in-flight capture-view snapshots.
     *
     *  NOTE — this is NOT the old thermal-cache reset. A recording-session reset no
     *  longer touches thermal state: bulk temperature is WORLD state (contract section 2)
     *  and a sensor-side event has no business rewinding the world's history;
     *  `rs.Thermal.ColdStartLevels` is the deliberate way to ask for that. The override
     *  exists again for a narrower reason: the base class drops the managed readback
     *  queues on a reset, so the captures those snapshots belong to will never land, and
     *  CaptureViewByFrame is evicted by frame NUMBER — which is not monotonic across a
     *  reset, so a stale snapshot could be adopted by a same-numbered later frame. */
    virtual void SetFrameCounter(int64 NewValue) override;

private:

    /** Automation fence for alpha/eps provenance (RealisticSensors.Thermal.BindingProvenance):
     *  the test binds actors through ApplyMaterialModeBindingToActor, runs
     *  PushPerActorEnvironmentToMIDs and reads the resulting MIDs' Emissivity /
     *  SolarAbsorptivity, all of which live behind this access wall.
     *  No test-only accessor exists on this class; a friend is the narrower change. */
    friend class FRSThermalBindingProvenanceTest;
    /** Reads MaterialClassOf across tag edits (RealisticSensors.Labels.Readers.ThermalMaterialClassFollowsATagEdit). */
    friend class FRSLabelsThermalMaterialFollowsTagEditTest;
    /** Reads what a stencil-mode frame resolves each value by, captures and exports a frame without a renderer, and
     *  reads material mode's class of a mesh (RealisticSensors.Labels.Numbers.*, RealisticSensors.Labels.Readers.Thermal*). */
    friend struct FRSThermalLabelsTestAccess;
    /** The RS_Thermal= grammar's `skyview=` key: parses values directly and reads the bound level. */
    friend class FRSThermalTagGrammarSkyViewTest;
    friend class FRSThermalTagGrammarSkyViewInertTest;
    friend class FRSThermalTagGrammarBareTokenTest;
    friend class FRSThermalTagGrammarRejectedSaidOnceTest;
    /** Drives BuildMaterialTypeMIDs, RefreshMaterialTypeReverseMap and ResolvePerSlotMID
     *  without an initialized sensor (the -nullrhi world has no render target). */
    friend class FRSMatLibLateMaterialResolvesTest;
    /** Branch mode: drives ResolveBranchRows and reads BranchLeftOut (RealisticSensors.Thermal.BranchMode.LeavesOutUnswitched),
     *  and the launch switch (RealisticSensors.Thermal.BranchMode.LaunchSwitch). */
    friend class FRSThermalBranchLeavesOutUnswitchedTest;
    friend class FRSThermalBranchTerrainSetTest;
    friend class FRSThermalBranchTerrainProxyTagTest;
    friend class FRSThermalBranchLaunchSwitchTest;
    /** Reads the packed-world kind per source mode (RealisticSensors.PackedWorld.Kind.ThermalFollowsTheMode). */
    friend class FRSPackedWorldKindThermalFollowsTheModeTest;
    friend class FRSThermalBranchLeavesOutConstantPinsTest;
    /** Branch mode: several sensors share one world's rows (.SeveralSensors), a see-through slot is drawn solid when its
     *  material carries the switch (.SeeThroughSolid), a heat-pattern texture's private copy is made once
     *  (.PrivateCopyOnce). */
    friend class FRSThermalBranchSeveralSensorsTest;
    friend class FRSThermalBranchSeeThroughSolidTest;
    friend class FRSThermalBranchPrivateCopyOnceTest;
    friend class FRSThermalBranchGameInstanceKeptTest;
    friend class FRSThermalBranchKeepsNonSurfacesOutTest;
    friend class FRSThermalBranchHideTest;
    friend class FRSThermalBranchLeftOutListTest;
    friend class FRSThermalBranchMixedComponentTest;
    friend class FRSThermalBranchLateContentTest;
    friend class FRSThermalBranchSceneChangesTest;
    friend class FRSThermalBranchChangeCostTest;
    friend class FRSThermalBranchChangedActorsOnlyTest;
    friend class FRSThermalBranchLeavesOutUnfedPinsTest;
    /** Branch mode: only the slots a section draws are judged (.DrawnSlotsOnly), a member's probe follows its actor
     *  (.MemberFollowsMove), the left-out Warning is given once (.LeftOutWarnedOnce). */
    friend class FRSThermalBranchDrawnSlotsOnlyTest;
    friend class FRSThermalBranchMemberFollowsMoveTest;
    friend class FRSThermalBranchLeftOutWarnedOnceTest;

    /** Automation fences for ADR-0027 2b (RealisticSensors.Thermal.SolarShape.*). The member
     *  tests drive the MINT the capture swap loop performs — GetOrCreateInlineMID for a pooled
     *  key, then EnsureMemberMID / PushPerActorEnvironmentToMIDs / SweepMemberMIDs — without a
     *  render target, which a transient NullRHI test world has not got. They also read MemberMIDs
     *  to assert the MID's own PatternMean. All of that lives behind this access wall; a friend is
     *  the narrower change than a test-only accessor per member. */
    friend class FRSThermalSolarShapeMemberLevelsTest;
    friend class FRSThermalSolarShapePatternGainTest;
    friend class FRSThermalSolarShapeMemberLifetimeTest;
    friend class FRSThermalSolarShapeMemberUpkeepTest;
    friend class FRSThermalSolarShapeHeldMemberNotReseededOnMoveTest;   // the non-finite hold's kept sentinel
    friend class FRSThermalSolarShapeStaleLatchMemberSeedsTest;         // ...and a stale latch's
    friend class FRSThermalSolarShapeGroundMemberMaterialChangeTest;
    friend class FRSThermalSolarShapeMemberPushMeasuresOnceTest;   // one measurement per actor per push
    friend class FRSThermalSolarShapeSharedSetPatternMeanTest;     // a shared set subtracts its level's m
    friend class FRSThermalSolarShapeSharedSetNoSunTest;           // ...and keeps 0.25 with no sun
    friend struct FRSThermalSharedSetsTestAccess;                  // installs the shared sets those two read
    /** RealisticSensors.Thermal.LevelRegistry.InlineMIDIgnoresUnusedFixedTemperature mints pooled
     *  inline MIDs through GetOrCreateInlineMID, as the swap loop does, and reads their parameters. */
    friend class FRSThermalInlineMIDUnusedFixedTemperatureTest;
    /** RealisticSensors.Thermal.TrueDepth.HeldInstancesReadTheNewPicture mints an inline MID and reads the actor
     *  bindings, to see both, kept across a re-init in place, read the current distance picture (ADR-0055). */
    friend class FRSThermalTrueDepthHeldInstancesTest;

    /** Automation fence for the sink seam (RealisticSensors.Sink.RecordsFromThermalFrame): the test
     *  seeds the cached per-pixel fields and runs ExportOutputs to assert each channel's pixel-
     *  encoding tag — the solve + readback that normally fill them need a renderer, which a
     *  -nullrhi test world has not got. A friend is the narrower change. */
    friend class FRSSinkThermalFrameRecordsTest;
    /** The same route, to compare each record's typed intrinsics with the sensor's sensor_config. */
    friend class FRSSinkImageRecordsCarryIntrinsicsTest;
    /** The parallel per-pixel export loops, on an image that is not a whole number of chunks. */
    friend class FRSSinkThermalPixelLoopsPartialChunkTest;
    /** ADR-0038: `thermal_stats.pattern_mean_unmeasured_meshes` from a capture-view snapshot through
     *  AdoptCaptureViewForFrame into PopulateFrameMetadata — the snapshot is private, and the capture
     *  that normally fills it needs a renderer a -nullrhi test world has not got. */
    friend class FRSThermalMeshSunTableMetadataTest;
    /** The per-frame owner_physics_clock, PrepareCapture's snapshot -> frame metadata. */
    friend class FRSTimeSourceOwnerPhysicsClockPerFrameTest;
    /** ADR-0048 decision 13: the detector settings, PrepareCapture's snapshot -> the stack
     *  ComputeTemperatureField runs and the frame's `thermal_stats.detector`. The readback that
     *  normally drives the export needs a renderer a -nullrhi test world has not got. */
    friend class FRSThermalDetectorPerFrameCaptureTimeTest;
    friend class FRSThermalDetectorPerFrameEveryKeyTest;
    /** ADR-0055 (RealisticSensors.Thermal.TrueDepth.*): the test sensor makes a twin and writes through the one write
     *  door, SetPassScalar, without the capture walk around them. */
    friend class UTestTrueDepthThermalSensor;

    void ApplyStencilMaterial();
    /** ClassValues from Palette (the world's data asset at a start; the default one in the constructor); with none,
     *  generic values. */
    void BuildThermalLUT(const USemanticPaletteAsset* Palette);
    /** At InitializeSensor's start: in stencil mode join the world's label readers, in material mode have the asset
     *  judged (USensorWorldSubsystem::AddLabelReader / JudgeLabelDefinition; RS ADR-0051). False: refused, one Error. */
    bool JoinWorldLabels();
    /** The world's data asset (USensorWorldSubsystem::ResolveLabelPalette). */
    USemanticPaletteAsset* WorldLabelPalette() const;
    /** Material mode's class of a mesh, through the world: its record while the world labels, else the world's tag
     *  resolution now (RS ADR-0051); 0 for none. Read once per mesh and kept (MaterialClassCache): one hash lookup per
     *  mesh and capture. */
    uint8 MaterialClassOf(const UMeshComponent* Mesh) const;
    /** Material mode: each mesh's class (MaterialClassOf), kept until the world's labels change (RefreshMaterialClasses,
     *  once per capture and at a rescan), its actor is rescanned (ForgetMaterialClasses) or the sensor rescans. */
    mutable TMap<TObjectKey<UMeshComponent>, uint8> MaterialClassCache;
    /** Material mode: each class's pooled slot (FillPooledClassSlot), kept with MaterialClassCache. */
    mutable TMap<uint8, FThermalPooledSlot> PooledClassSlotCache;
    /** The world's label generation MaterialClassCache was filled under. */
    uint32 MaterialClassGeneration = 0;
    /** Drop the kept classes when the world's labels changed since they were read
     *  (USensorWorldSubsystem::GetLabelGeneration). */
    void RefreshMaterialClasses();
    /** Drop the kept classes of Actor's meshes (its rescan: a tag edit), or every kept class for a null Actor. */
    void ForgetMaterialClasses(const AActor* Actor);

    /** Stencil mode: an actor's thermal override (its RS_Thermal= tag), held by ACTOR (RS ADR-0051): every value the
     *  world's tables say the actor owns (its meshes' private numbers) reads it, so it
     *  follows the actor wherever its numbers move and never stays on a number another actor takes. */
    struct FThermalActorOverride
    {
        /** The tag gives the temperature (a number or a preset). False: the temperature, and whether it is fixed, are
         *  those of the class the value stands for (for an unlabelled mesh's private number, the data asset's entry at
         *  that number). */
        bool bHasTemperature = false;
        float Temperature = 20.0f;
        bool bFixed = false;
        /** Negative: not in the tag, the emissivity of the class the value stands for (for an unlabelled mesh's
         *  private number, the data asset's entry at that number). */
        float Emissivity = -1.0f;
        /** Negative: not in the tag, the absorptivity of the class the value stands for (for an unlabelled mesh's
         *  private number, the data asset's entry at that number). */
        float SolarAbsorptivity = -1.0f;
    };
    /** Stencil mode: the overrides this sensor applied, by actor. */
    TMap<FObjectKey, FThermalActorOverride> ActorOverrides;
    void RestoreOriginalStencils();


    // Per-pixel population (mode-specific; both fill CachedEps + CachedT_surface)
    void PopulatePerPixelFromLUT();   // Stencil mode: CachedStencilValues → CachedEps/CachedT_surface

    // Material-mode init / shutdown (M3.10)
    void InitializeMaterialMode();
    void ShutdownMaterialMode();
    void BuildClassFallbackMIDs();
    /** ADR-0020: build the shared per-material-type MID pool from Config.MaterialLibrary
     *  (mirror of BuildClassFallbackMIDs). No-op when the library is null. */
    void BuildMaterialTypeMIDs();
    /** Rebuild MaterialTypeReverseMap from the library's bindings whose material is loaded now. */
    void RefreshMaterialTypeReverseMap();

    /** ADR-0022: lazily mint (and cache by content hash) a per-instance MID for an
     *  inline FMaterialThermal override. Identical inline values share one MID. The
     *  freshly-minted MID is seeded with the last-cached env scalars so it isn't
     *  stale for the frame it's created in. */
    UMaterialInstanceDynamic* GetOrCreateInlineMID(const FMaterialThermal& M);
    void BuildAmbientFallbackMID();
    /** The palette entry whose material BuildClassFallbackMIDs registers the ambient key (class 0)
     *  with, or null when it does not register it. BuildAmbientFallbackMID registers that same
     *  material — see the NOTE there (testbed 2.1e). */
    const FSemanticClassEntry* FindAmbientKeyClassEntry() const;

    /** Push the genuinely scene-global scalars into Config.ThermalSceneMPC —
     *  M3.10.7: just the directional sun (Sun_Direction_Toward / _Temperature_K /
     *  _Visibility, via UThermalWorldSubsystem::PushSceneThermalScalars). Air
     *  temperature / solar gain are spatially-varying and now go to per-actor MID
     *  scalars in PushPerActorEnvironmentToMIDs, not the MPC. */
    void PushSceneScalarsToMPC() const;

    /** #96: drive a landscape's permanent M_ThermalLandscape during the thermal pass.
     *  A landscape (legacy OR Nanite) renders its OWN material and ignores a runtime
     *  per-component material swap, so M_ThermalLandscape instead gates its output on
     *  the MPC scalar ThermalPassActive and reads the terrain's flat thermal state
     *  (Land_BaseT_C / Land_SolarGain_C / Land_SkyView — mirroring the ambient
     *  fallback MID at the sensor location) from the MPC. Set active(+scalars) before
     *  CaptureScene, inactive after, so the landscape renders normally otherwise. */
    void PushLandscapePassScalarsToMPC(bool bActive) const;

    /** The terrain's values of this capture: its level, its sun gain, sky view and pattern mean, and the weather
     *  picture's rectangle (the picture is baked here, onto Config.EnvFieldRT, when the world has a landscape). Material
     *  mode pushes them to MPC_ThermalScene (PushLandscapePassScalarsToMPC); branch mode writes them into the table's
     *  scene line, where a landscape material reads them through MF_ThermalScene.
     *  @param Out  Its Land* fields are set; the others are left as they are. */
    void ComputeLandscapePassValues(RS::Thermal::Branch::FSceneValues& Out) const;

    /** M3.10.7: resolve the world thermal environment at a world location via
     *  UThermalWorldSubsystem::GetEnvironmentAt(). With no subsystem (e.g. an editor preview
     *  world) it returns a default climate profile's values at noon, sky resolved (ADR-0048
     *  decision 12).
     *  @param WorldLocation  The world-space point to resolve at, cm.
     *  @return The environment in effect there. */
    FThermalEnvironment ResolveThermalEnvironmentAt(const FVector& WorldLocation) const;

    /** M3.10.3 + M3.10.7: walk ActorMIDBindings and refresh each MID's per-actor
     *  environment scalars from GetEnvironmentAt(actor centroid):
     *    BaseT_C    — Comp->CurrentT_bulk_C for a dynamic UThermalObjectComponent;
     *                 the local air temperature for tag/static bindings (so the
     *                 diurnal curve moves them); left untouched for bSkipDynamics
     *                 source bindings (those render IsFixed at FixedTemperature_C).
     *    SolarGain_C — the environment's SolarSurfaceGain_C (the per-pixel sun-shade
     *                 in the material multiplies it by α_s·max(0,n·L)·sunVisibility).
     *  The shared untagged-fallback MIDs (ClassFallbackMIDs / AmbientFallbackMID)
     *  get the sensor-location environment (CapturedEnvironment). Called each
     *  capture from CaptureThermalPass. */
    /** Non-const only because a missing level trips the one-shot report flag —
     *  the method itself steps nothing (contract section 2: the sensor is stateless). */
    void PushPerActorEnvironmentToMIDs();

    /** M3.10.5: walk ActorMIDBindings and push each MID's per-pixel
     *  heat-source slot array (`HeatSrc0_PosTemp` … `HeatSrc15_PosTemp` +
     *  `HeatSrcVis0_3` … `HeatSrcVis12_15`) from
     *  `UThermalWorldSubsystem::CollectTopHeatSources` — the top-N positional
     *  sources visible from each actor. Applies to ALL bindings (any rendered
     *  actor can receive per-pixel source contributions). Called each capture
     *  from CaptureThermalPass, right after PushPerActorEnvironmentToMIDs.
     *  @param OutBranchTexels  Branch mode: each binding's sources are put here, by its pass instance (row 0 then row 1
     *                          of the texture, MaxHeatSourceSlots texels each), for the instance's line of the table,
     *                          and the binding's texture is not written (branch mode does not read it). Null: material
     *                          mode, the texture is written. */
    void PushPerActorHeatSourcesToMIDs(
        TMap<TObjectKey<UMaterialInstanceDynamic>, TArray<FLinearColor>>* OutBranchTexels = nullptr) const;

    /** Set a scalar parameter on one of this sensor's pass instances, and on its twins when it has them
     *  (UncheckedTwins, DepthShiftTwins, ADR-0055). Every write to a pass instance goes through this function or
     *  SetPassTexture, never through the instance's own setter: a direct write leaves the twins stale.
     *  @param MID    The pass instance; null is ignored.
     *  @param Name   The parameter's name.
     *  @param Value  The value. */
    void SetPassScalar(UMaterialInstanceDynamic* MID, FName Name, float Value) const;

    /** Set a texture parameter on one of this sensor's pass instances (as SetPassScalar).
     *  @param MID      The pass instance; null is ignored.
     *  @param Name     The parameter's name.
     *  @param Texture  The texture. */
    void SetPassTexture(UMaterialInstanceDynamic* MID, FName Name, class UTexture* Texture) const;

    /** Create a Material Instance Dynamic of Config.ThermalPassMaterial.
     *
     *  Decode formula in the material is always
     *      T = lerp(ThermalTexMin_C, ThermalTexMax_C, Sample.R) + ThermalTexOffset_C
     *  The default values (Min=0, Max=1, Offset=0) make the lerp an identity,
     *  i.e. Sample.R is treated as direct °C — that's the "absolute" texture
     *  case. For a "pattern" texture (normalized [0,1]) callers pass the
     *  remap range as Min/Max and (optional) additive Offset.
     *
     *  M3.10.3 (Phase B): `BaseT_C` is the per-MID scalar the material's
     *  IsFixed=false branch uses as the surface-temperature base (it replaced the
     *  old global MPC `AmbientTemperature_C`). The value passed here is just the
     *  initial one — PushPerActorEnvironmentToMIDs overwrites it before every
     *  capture (the local air temperature for static/tag bindings; the physics-
     *  evolved `CurrentT_bulk_C` for actors with a dynamic UThermalObjectComponent,
     *  which is how the resistance-network ODE / Tier-1 relaxation becomes visible).
     */
    UMaterialInstanceDynamic* CreateThermalMID(
        float Emissivity, float SolarAbsorptivity,
        float FixedTemperature_C, bool bIsFixed,
        class UTexture* ThermalDataTex = nullptr,
        float ThermalTexMin_C = 0.0f,
        float ThermalTexMax_C = 1.0f,
        float ThermalTexOffset_C = 0.0f,
        float BaseT_C = 20.0f,
        float SurfaceVariationStrength = 1.0f);

    // Material-mode per-actor MID lifecycle (M3.10)
    //
    // STATIC, with the tag prefix passed in (H8e): ResolveThermalDataTexture is static so
    // the pin RPC — which has no sensor — can ask the same tag question the bind path
    // asks, and it cannot reach Config from there. Every caller inside the sensor passes
    // its own Config.ThermalTex*TagPrefix, so nothing changed about which tag is read.
    /** `bLogMalformed`, here and below, is ResolveThermalDataTexture's bLogDiagnostics: a guard
     *  asking the ownership question must not re-narrate an authoring error the bind path already
     *  reported. */
    static bool ParseThermalTexTag(const AActor* Actor,
                                   const FString& TagPrefix,
                                   FString& OutTexturePath,
                                   float& OutOffset_C,
                                   bool bLogMalformed);
    static bool ParseThermalTexPatternTag(const AActor* Actor,
                                          const FString& TagPrefix,
                                          FString& OutTexturePath,
                                          float& OutMin_C,
                                          float& OutMax_C,
                                          float& OutOffset_C,
                                          bool bLogMalformed);
    /** Bind ONE actor's per-actor MID from its current tags/components, appending to
     *  ActorMIDBindings. NEVER call this without releasing first — go through
     *  ReconcileActorMIDBinding, which is the only legal way to (re)bind an actor in
     *  material mode (H9). The append is unconditional and now checkf()s that no binding
     *  for the actor exists, so a second call without a release is a crash, not a
     *  silently duplicated MID.
     *
     *  Three-state result (see EThermalBindOutcome): `NothingBinds` and `Failed` both
     *  leave no binding, and only the first of them means ownership was released to
     *  nobody. */
    EThermalBindOutcome ApplyMaterialModeBindingToActor(AActor* Actor);

    /** RELEASE then APPLY, plus the one level-removal rule that needs both halves — the
     *  single per-actor reconciliation both Rescan() and RescanActor() take (H9).
     *  Returns true iff a binding exists for the actor afterwards.
     *
     *  Before H9 the full Rescan() called Apply directly with no release. Apply appends
     *  unconditionally, so every `rescan_world` DUPLICATED each bound actor's binding
     *  (S07 calls it 6×; its six rocks reached 22 entries in ActorMIDBindings — a second
     *  MID and HeatSrcTex per stale entry, an inflated per-capture push count, and a swap
     *  map keyed by name that takes whichever was written last), and a tag removed by any
     *  route other than `set_actor_tags` — an editor edit, a `Tags.Remove` in code —
     *  left the stale binding and its MID rendering, because only a release can notice.
     *  The H8e rule (released and not replaced ⇒ the level lost its owner) was likewise
     *  unreachable from a full rescan. */
    bool ReconcileActorMIDBinding(AActor* Actor);

    /** Drop every binding whose actor is GONE, removing the ActorOverride level each of
     *  them owned; returns how many went. Called once at the top of Rescan() (H9b).
     *
     *  The gap it closes is level STREAMING: unloading a sublevel raises no OnDestroyed, so
     *  OnActorRemoved never fires, and the actors are no longer in TActorIterator, so the
     *  per-actor loop cannot reach them either. Their bindings, MIDs, transient HeatSrcTex
     *  textures and levels outlived them — with AdvanceLevels still solving the level and
     *  get_levels() still reporting a temperature nothing renders. */
    int32 ReleaseOrphanedActorMIDBindings();

    /** Drop every per-actor MID binding this actor holds. Returns TRUE when at least one
     *  was actually removed — the signal ReconcileActorMIDBinding needs (H8e): a release followed by a
     *  re-apply that binds NOTHING is the one event that means "this actor's ActorOverride
     *  level lost its owner", and it is distinguishable from "this actor was never bound"
     *  only by this return value. Without it the removal sat at the Apply early-out and
     *  deleted the level of every never-bound actor a Rescan() walked past — including a
     *  key pinned ahead of the tag that would have created it.
     *
     *  The LEVEL deliberately survives this call itself; see the comment at the definition. */
    bool ReleaseActorMIDBinding(AActor* Actor);

    // Material-mode capture pass (M3.10): swap materials, CaptureScene, readback
    void CaptureThermalPass(const FSensorTimingInfo& TimingInfo);

    // ---- Branch mode (EThermalSourceMode::Branch) -----------------------------------------------------------

    /** Branch mode's capture: no walk, no SetMaterial, no distance picture, no restore. Pushes the per-capture values
     *  into the pass instances as material mode does, resolves the object rows when they are stale
     *  (ResolveBranchRows), writes the table, and renders with the view's user flag bit added: everything but what the
     *  resolve kept off its drawn list (BranchHidden), or, with untagged objects hidden or a show-only list of the
     *  capture's own, the drawn list (RS::Thermal::Branch::BranchCaptureList).
     *  @param TimingInfo  This capture's timing; its frame names the readbacks. */
    void CaptureBranchPass(const FSensorTimingInfo& TimingInfo);

    /** The resolve walk: what material mode's swap walk decides per slot (the same ResolvePerSlotMID and
     *  EnsureMemberMID), written ONCE as each object's row (custom primitive data) and as the index picture,
     *  instead of as materials. Runs in full when bBranchRowsDirty (a rescan, a level added or removed, a new label
     *  generation, the first capture), and for the actors told of a change alone (BranchTouchedActors: an actor
     *  rescanned or removed, one whose components the capture's check found changed), never per capture. What it
     *  decides per component is kept (BranchStates), so walking some actors gives what a full walk gives. It makes the
     *  capture's lists: BranchDrawn, and BranchHidden (every component it knows of that is not drawn, and the world's
     *  registered components it never visits, found at a full resolve: BranchUnvisited).
     *  @param World       The sensor's world.
     *  @param OnlyActors  Walk these actors alone, every other component as the last resolve left it; null (or no
     *                     states kept yet) walks every actor. */
    void ResolveBranchRows(UWorld& World, const TSet<TObjectKey<AActor>>* OnlyActors = nullptr);

    /** Leave the world's shared rows (TWorldRows), at this sensor's teardown: the world's next branch-mode capture
     *  hands the rows out again without this sensor's keys, and this sensor's own rows and lines are forgotten. The
     *  last one to leave switches off the custom depth branch mode switched on and puts back the slots' own materials
     *  in place of their private copies. */
    void LeaveBranchWorld();

    /** Forget this sensor's rows and lines: the next capture resolves them afresh and writes the tables whole. */
    void ResetBranchRows();

    /** The world's rows brought up to date before this sensor's capture: when a sensor's view changed, the rows are
     *  handed out again and written on the objects whose number changed (custom primitive data, never per capture);
     *  when the rows moved since this sensor's index picture was built, it is built again.
     *  @param World  The sensor's world. */
    void UpdateBranchWorldRows(UWorld& World);

    /** The test switch rs.Thermal.Branch.ReplacesMaterialMode: while it is 1, a sensor whose source mode is Material is
     *  set to Branch, with one Warning each time. Called at the start (before anything reads the mode) and at every
     *  capture (a mode written on a started sensor). TODO(thermal-branch): deleted when branch mode replaces material
     *  mode.
     *  @return True when it changed the mode. */
    bool ApplyBranchLaunchSwitch();

    /** An object's private copy of a slot's material, for a heat-pattern texture the table cannot carry: made once, the
     *  first time a resolve finds the slot reading a value set with a texture, and set on the slot; a later resolve finds
     *  it there and only points it at the texture when that changed. The slot gets its own material back when the
     *  world's last branch-mode sensor leaves (LeaveBranchWorld). The copy is an instance of the slot's own material,
     *  so every other view draws it as before; only the thermal side reads the texture. A slot that already holds a
     *  dynamic instance (one the game made) gets no copy: the texture is set on that instance, its own parameters kept
     *  (the engine takes no dynamic instance as a parent).
     *  @param Mesh     The object's component.
     *  @param Slot     The slot.
     *  @param Texture  The value set's heat-pattern texture.
     *  @return The dynamic instance on the slot that carries the texture, or null when the slot has no material. */
    UMaterialInstanceDynamic* EnsureBranchPrivateCopy(class UMeshComponent& Mesh, int32 Slot, class UTexture& Texture);

    /** Load and check the two table assets (size, format). Logs one Error and returns false when either is wrong:
     *  the capture then draws nothing rather than read a table it cannot write.
     *  @return True when both tables are usable. */
    bool LoadBranchTables();

    /** Queue the table write before this capture's render: the scene line and every value line of this sensor (heat
     *  sources included), read from the pass instances now; this sensor's index picture too when it was built again or
     *  another sensor wrote the tables since (the tables serve every sensor of the process, each before its capture).
     *  @param EmitMaterialId  1 for the id pass (its pixels carry MaterialTypeId), 0 for the thermal pass. */
    void EnqueueBranchTableWrite(float EmitMaterialId);

    /** The terrain's values of this capture (ComputeLandscapePassValues), for the scene line. */
    RS::Thermal::Branch::FSceneValues BranchLand;
    /** True until the next resolve walk: set by a rescan, a told change, a removal, a level added to or removed from
     *  the world (HandleLevelAdded, HandleLevelRemoved), and by each capture's check of the world
     *  (NoteBranchSceneChanges): a new label generation, a change of the landscape's grass components, of any
     *  component, its mesh or its materials. */
    bool bBranchRowsDirty = true;
    /** Why every row is to be resolved again, each reason once, said by the resolve's log line and emptied by it. */
    TArray<const TCHAR*, TInlineAllocator<4>> BranchRowsDirtyReasons = { TEXT("the first resolve") };
    /** Set bBranchRowsDirty and record why, for the resolve's log line.
     *  @param Reason  A short plain reason (a string literal: it is kept as a pointer). */
    void MarkBranchRowsDirty(const TCHAR* Reason);
    /** The landscape grass components the rows were resolved with (GrassComponentsHash): the engine builds and drops
     *  them itself, telling no one, so a branch-mode capture compares them with the world's. */
    uint64 BranchGrassHash = 0;
    /** The world's components as the last resolve left them (SceneComponentsHash), compared at every capture. */
    uint64 BranchSceneHash = 0;
    /** Branch mode's check before each capture that the world is as the rows were resolved: sets bBranchRowsDirty
     *  when the label generation, the landscape's grass components or the world's components (SceneComponentsHash: a
     *  component added to or taken from any actor, a mesh or a material replaced on one) changed since. The engine
     *  tells no one of a component registered on an actor already in the world, nor of SetMaterial or SetStaticMesh,
     *  so this is how a mesh attached later is drawn, and a material with no switch put on a drawn component is left
     *  out, in the first picture after the change.
     *  @param World  The sensor's world. */
    void NoteBranchSceneChanges(UWorld& World);
    /** Whether the world is as this sensor's last resolve left it, asked now (NoteBranchSceneChanges's checks, without
     *  setting anything): no change was told since, and the label generation, the landscape's grass components and the
     *  world's components are as they were. What get_thermal_left_out answers as "resolved".
     *  @param World  The sensor's world.
     *  @return True when the next capture would not resolve again. */
    bool BranchRowsMatchWorld(const UWorld& World) const;
    /** A level streamed into the sensor's world: its actors were loaded, not spawned, so no spawn tells the sensors of
     *  them. Each is rescanned here (its tags bound, both modes) and the rows are resolved again at the next capture.
     *  @param Level  The level added.
     *  @param InWorld  The world it was added to; another world's is ignored. */
    void HandleLevelAdded(ULevel* Level, UWorld* InWorld);
    /** A level streamed out of the sensor's world: the rows are resolved again at the next capture.
     *  @param Level  The level removed (null: every level).
     *  @param InWorld  The world it was removed from; another world's is ignored. */
    void HandleLevelRemoved(ULevel* Level, UWorld* InWorld);
    /** The bindings of HandleLevelAdded and HandleLevelRemoved, held from InitializeSensor to TeardownSensor. */
    FDelegateHandle LevelAddedHandle, LevelRemovedHandle;
    /** The label generation the rows were resolved under. */
    uint32 BranchRowsLabelGeneration = 0;
    /** Value line k + 1 reads this pass instance (line 0 is the scene line); null on a free line, and on a line whose
     *  instance has gone while a kept row still reads it (it draws background). A line stays with its instance across
     *  resolves and is freed when no row reads it. */
    TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> BranchLineMIDs;
    /** The instance each line was handed to, at line - 1 (the null key on a free line). */
    TArray<TObjectKey<UMaterialInstanceDynamic>> BranchLineKeys;
    /** The line of each instance that holds one. */
    TMap<TObjectKey<UMaterialInstanceDynamic>, int32> BranchLineOf;
    /** Free line numbers, ascending: a new instance takes the lowest. */
    TArray<int32> BranchFreeLines;
    /** This sensor's cells of the index picture: the default line of each column and the cells of each key a resolve
     *  gave an object (RS::Thermal::Branch::FSensorCells). The rows that carry the keys are the world's. */
    RS::Thermal::Branch::FSensorCells BranchCells;
    /** This sensor's index picture, built from the world's rows and BranchCells; rebuilt when either changed. */
    TArray<float> BranchIndexTexels;
    /** The world rows' generation BranchIndexTexels was built at (TWorldRows::GetGeneration); none before the first. */
    TOptional<uint32> BranchIndexGeneration;
    /** True while BranchIndexTexels has not been written to the index table since it was built. */
    bool bBranchIndexUnwritten = true;
    /** Each binding's heat sources of this capture, by its pass instance (PushPerActorHeatSourcesToMIDs): written into
     *  the instance's line. */
    TMap<TObjectKey<UMaterialInstanceDynamic>, TArray<FLinearColor>> BranchHeatTexels;
    /** A terrain's line of a shared value set: its set and the set's level key (BranchTerrainSet). */
    struct FBranchTerrainSet
    {
        TWeakObjectPtr<UMaterialInstanceDynamic> Set;
        FThermalLevelKey Key;
    };
    /** The terrains' lines of shared value sets, by the instance that holds each line. */
    TMap<TObjectKey<UMaterialInstanceDynamic>, FBranchTerrainSet> BranchTerrainSets;
    /** The instances that hold them, kept alive. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<UMaterialInstanceDynamic>> BranchTerrainSetMIDs;
    /** The index table asset (/RealisticSensors/Rendering/RT_ThermalBranchIndex), loaded by LoadBranchTables. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> BranchIndexRT;
    /** The values table asset (/RealisticSensors/Rendering/RT_ThermalBranchValues), loaded by LoadBranchTables. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> BranchValuesRT;
    /** 1 = usable, 0 = not loaded yet, -1 = refused (logged once). */
    int32 BranchTablesState = 0;
    /** True while rs.Thermal.Branch.Switch is 0 and its one line has been given (a line again when it goes back to 1). */
    bool bBranchSwitchOffLogged = false;
    /** One-line reports already given (unswitched materials, usage flags, textures and heat sources per object, Hide,
     *  library columns, a refusal). */
    TSet<FString> BranchReported;
    /** The components the last resolve left out of the thermal picture: a material they draw carries no switch, has
     *  a switched pin that compiles its constant or is not fed by the switch (editor builds), or lacks a usage flag
     *  their type needs
     *  (ResolveBranchRows). Hidden from the branch capture only (on BranchHidden); one the capture would not draw anyway
     *  is listed too, but not counted in the Warning. */
    TArray<TWeakObjectPtr<UPrimitiveComponent>> BranchLeftOut;
    /** The components the last resolve drew through the switch (ResolveBranchRows): the list the branch capture draws
     *  by when it draws a list (RS::Thermal::Branch::ECaptureList: untagged objects hidden, or a show-only list of the
     *  capture's own). */
    TArray<TWeakObjectPtr<UPrimitiveComponent>> BranchDrawn;
    /** Every other registered component the last resolve knows of: each walked one not on BranchDrawn, for whatever
     *  reason (left out, not a surface, an effect, a sprite, the sky, no material, untagged in hide mode), and each of
     *  BranchUnvisited. Added to the capture's own hidden list for the branch pass when it draws everything but these
     *  (ECaptureList::HideKeptOff), so an object that has no component is drawn and nothing the resolve kept off is. */
    TArray<TWeakObjectPtr<UPrimitiveComponent>> BranchHidden;
    /** The registered primitive components of the sensor's world that the walk never visits, found at each full
     *  resolve: those of no actor (the world's debug-line batchers, a level's brush geometry) and those of an actor the
     *  world's actor iterator skips (a level not in the active collection). On BranchHidden; one registered after the
     *  last full resolve is not, until the next. */
    TArray<TWeakObjectPtr<UPrimitiveComponent>> BranchUnvisited;
    /** Appends the actors of the levels the world's actor iterator skips now: a level the engine is adding or removing
     *  over several frames, whose components are registered while the resolve cannot see its actors. The branch pass
     *  hides them when it draws everything but its hidden list (CaptureBranchPass), until the level is walked.
     *  @param World The sensor's world.
     *  @param Out The actors are appended to this list. */
    static void AppendActorsOfUnwalkedLevels(const UWorld& World, TArray<TObjectPtr<AActor>>& Out);
    /** One component the last resolve left out of the thermal picture: which, the material that decided it, and why. */
    struct FBranchLeftOutEntry
    {
        FString Object;     // actor.component
        FString Material;   // its path; empty when none decided it
        FString Reason;
    };
    /** Every component the last resolve left out, the ones the Warnings do not name included (BranchLeftOutJson). */
    TArray<FBranchLeftOutEntry> BranchLeftOutList;
    /** One component as the last resolve left it: what the capture's lists (BranchDrawn, BranchHidden, BranchLeftOut), this
     *  sensor's keys and the member counts are built from, so that a resolve of a few actors keeps every other
     *  component's decision. */
    struct FBranchComponentState
    {
        TWeakObjectPtr<UPrimitiveComponent> Prim;
        TObjectKey<AActor> Owner;
        FString Key;                   // its cells' key (FSensorCells::KeyFor, or a hidden one's kept key); empty: none
        FBranchLeftOutEntry LeftOut;   // when bLeftOut
        TArray<FThermalLevelKey, TInlineAllocator<2>> Members;   // the member levels its slots resolved to
        bool bDrawn = false;           // drawn through the switch: on BranchDrawn, else on BranchHidden
        bool bLeftOut = false;
        bool bLeftOutCounted = false;  // left out as a fault, drawable: in the Warning's count
        bool bLeftOutNotDrawn = false; // left out as a fault, the capture would not draw it anyway
        bool bCounted = false;         // a visible mesh walked to its cells
        bool bNumbered = false;        // ... that got a key
        bool bHidden = false;          // a hidden mesh (its key kept)
    };
    /** Every component of the world as the last resolve left it, by component. */
    TMap<TObjectKey<UPrimitiveComponent>, FBranchComponentState> BranchStates;
    /** Each actor's components in BranchStates. */
    TMap<TObjectKey<AActor>, TArray<TObjectKey<UPrimitiveComponent>>> BranchActorStates;
    /** Each actor's part of the world's hash as the last resolve left it (SceneActorHashes): compared at every capture
     *  that finds the world's hash moved, to name the actors that changed. */
    TMap<TObjectKey<AActor>, uint64> BranchActorHashes;
    /** True once a resolve filled BranchStates for the world's rows this sensor holds; false after a reset or a leave. */
    bool bBranchStatesValid = false;
    /** The actors told of a change since the last resolve (NoteBranchActorChanged, FindBranchChangedActors): the next
     *  capture walks them alone, unless bBranchRowsDirty asks for every actor. */
    TSet<TObjectKey<AActor>> BranchTouchedActors;
    /** An actor rescanned or removed: its components are walked again at the next capture (all of them when no
     *  states are kept).
     *  @param Actor  The actor; none walks every actor. */
    void NoteBranchActorChanged(AActor* Actor);
    /** The rows brought up to date as the capture needs them: every actor walked when bBranchRowsDirty, else the actors
     *  told of a change alone (BranchTouchedActors), else nothing.
     *  @param World  The sensor's world. */
    void ResolveStaleBranchRows(UWorld& World);
    /** When the world's components no longer hash as the last resolve left them: the actors whose components came,
     *  went or changed their mesh or a material, added to BranchTouchedActors.
     *  @param PerActor  Each actor's hash now (SceneActorHashes).
     *  @return False when every actor must be walked instead (no states kept, or more than an eighth of the actors and
     *          at least 64 changed). */
    bool FindBranchChangedActors(const TArray<TPair<TObjectKey<AActor>, uint64>>& PerActor);
    /** A member level's probe follows its actor in branch mode as material mode's swap walk makes it (EnsureMemberMID
     *  at every capture): each member whose actor moved more than 1 m from its probe is registered again there
     *  (RestampMemberIfMoved). Branch mode walks only on a change, and a move changes no row. Called per capture.
     *  Cost: one level look-up per member, and for each moved member a registration (the DEBT at EnsureMemberMID). */
    void FollowBranchMembers();
    /** The sensor's settings and its library's and palette's contents as a hash (their bytes, object references by
     *  address): a change while the sensor runs makes every row resolve again (NoteBranchSceneChanges).
     *  @return The hash. */
    uint64 BranchSettingsHash() const;
    /** BranchSettingsHash at the last walk of every actor. */
    uint64 BranchSettingsHashAtResolve = 0;
    /** Branch mode's left-out Warning is given once per sensor, by the first resolve that leaves a surface out; later
     *  arrivals are counted in a Log line at most every BranchLeftOutLogSeconds (an arriving traffic is not a Warning
     *  per car). The time of the last such line, and the count it gave. */
    double BranchLeftOutLoggedAt = -1.0;
    int32 BranchLeftOutLoggedCount = 0;
    bool bBranchLeftOutWarned = false;

public:
    /** The world's components as an order-independent hash: each registered primitive component of each actor, by its
     *  identity, and for a mesh component its mesh and every slot's material. Equal hashes: no component came, went,
     *  or changed its mesh or a material. Cost: one pass over the world's actors and their components, no allocation.
     *  @param World  The world.
     *  @return The hash; 0 for a world with no primitive component. */
    static uint64 SceneComponentsHash(const UWorld& World);

    /** One component's part of SceneComponentsHash: its identity, and for a mesh component its mesh and every slot's
     *  material.
     *  @param Prim  The component.
     *  @return Its hash. */
    static uint64 ComponentHash(const UPrimitiveComponent& Prim);

    /** SceneComponentsHash, and each actor's part of it.
     *  @param World        The world.
     *  @param OutPerActor  When not null: each actor with a registered primitive component, and the sum of its
     *                      components' hashes (ComponentHash), appended in the world's actor order.
     *  @return The world's hash, the sum of the actors'. */
    static uint64 SceneActorHashes(const UWorld& World, TArray<TPair<TObjectKey<AActor>, uint64>>* OutPerActor);

    /** What every branch-mode thermal sensor of a world left out of its thermal picture at its last resolve, as the
     *  RPC get_thermal_left_out answers it: {"sensors": [{"sensor", "resolved", "left_out": [{"object", "material",
     *  "reason"}]}]}. Built only on request; no part of a recording.
     *  @param World  The world whose sensors are listed.
     *  @return The list. */
    static TSharedRef<class FJsonObject> BranchLeftOutJson(const UWorld& World);
private:

    /** Fill `OutPooled` for a POOLED class / library-type MID: its level key and the
     *  FMaterialThermal that key was registered with (ADR-0027 2b). No-ops on a null out-param,
     *  on the AMBIENT class id 0, and on a name the palette / library does not carry. */
    void FillPooledClassSlot(uint8 ClassID, FThermalPooledSlot* OutPooled) const;
    void FillPooledTypeSlot(FName TypeName, FThermalPooledSlot* OutPooled) const;

    // `OutPooled` (ADR-0027 2b) receives which POOLED level key the returned MID reads and the
    // material bundle that key carries — set only when the answer IS a pooled class MID; left
    // `bPooled=false` for a per-actor binding and for the ambient MID.
    UMaterialInstanceDynamic* ResolveMIDForMesh(const UMeshComponent* Mesh,
        const TMap<FString, UMaterialInstanceDynamic*>& ActorNameToMID,
        FThermalPooledSlot* OutPooled = nullptr) const;

    // ADR-0020/0021: resolve the MID for ONE material slot. Precedence:
    //   (1) explicit per-slot override -> (2) library material-type -> (3) actor MID.
    // Non-const: the inline-override branch may mint a MID (GetOrCreateInlineMID).
    // `ActorPooled` is what ResolveMIDForMesh said about `ActorMID`, so the rung-4 fallthrough can
    // pass it straight out; `OutPooled` is this slot's answer (ADR-0027 2b).
    UMaterialInstanceDynamic* ResolvePerSlotMID(const UMeshComponent* Mesh,
        int32 SlotIndex, UMaterialInstanceDynamic* ActorMID,
        const FThermalPooledSlot& ActorPooled = FThermalPooledSlot(),
        FThermalPooledSlot* OutPooled = nullptr);

    /** Branch mode: the value set of a terrain whose ordinary material carries the switch, for one material it draws,
     *  taken as a mesh slot takes its type: the library's binding of the material (ResolvePerSlotMID's rung 3), else
     *  the actor's (ResolveMIDForMesh: its binding by name; in hide mode nothing more; the class of its own label tag),
     *  else the general values. A streaming proxy of a partitioned terrain with neither a binding nor a label class of
     *  its own takes its main landscape actor's. One value set per material the terrain draws: a value set per painted
     *  layer is not in this version.
     *  @param Owner           The terrain's actor.
     *  @param Material        A material the terrain draws.
     *  @param ActorNameToMID  The per-actor value sets, by actor name.
     *  @param OutSharedKey    Set to the level key of the answer when it is a shared value set (a library type, a
     *                         label class, the ambient one); left unset for an actor's own.
     *  @return The value set; null in hide mode when neither the library nor the actor gives one. */
    UMaterialInstanceDynamic* ResolveTerrainMID(const AActor* Owner, const UMaterialInterface* Material,
        const TMap<FString, UMaterialInstanceDynamic*>& ActorNameToMID, TOptional<FThermalLevelKey>& OutSharedKey) const;

    /** Branch mode: the terrain's own line for a shared value set (BranchTerrainSets), made once per set. Its values
     *  are the set's but for PatternMean, read from the set's level key at every table write (BranchLineScalar): with
     *  a sun the same `m` the set itself holds, with no directional source the solve's 0 where the set keeps 0.25.
     *  @param Set  The shared value set.
     *  @param Key  The set's level key.
     *  @return The instance that holds the terrain's line of the set. */
    UMaterialInstanceDynamic* BranchTerrainSet(UMaterialInstanceDynamic& Set, const FThermalLevelKey& Key);

    /** Branch mode: one value of a value line, as the values table is written. A terrain's line of a shared set
     *  (BranchTerrainSets) reads its set's values, but for PatternMean: the shape factor its set's level is solved with
     *  now (UThermalWorldSubsystem::ComputeLevelSolarShapeFactor).
     *  @param LineMID  The instance a value line holds.
     *  @param Name     The value's parameter name.
     *  @return The value; 0 when the instance (or its set) is gone or has no such parameter. */
    float BranchLineScalar(const UMaterialInstanceDynamic& LineMID, FName Name) const;

    // Material-mode RGBA decode (M3.10), by RS::Thermal::DecodeMaterialPassPixel
    void DecodeMaterialPassPixels(const TArray<FLinearColor>& RGBA);

    // ADR-0023: gated material-id pass. WantsMaterialIdPass = a material_type output
    // is requested (or bExportAllDebugChannels); SetEmitMaterialIdOnAllMIDs flips the
    // bEmitMaterialId scalar across all five MID pools; DecodeIdPassPixels fills
    // CachedMaterialType from the id RT's R channel.
    bool WantsMaterialIdPass() const;
    void SetEmitMaterialIdOnAllMIDs(float Value);
    void DecodeIdPassPixels(const TArray<FLinearColor>& RGBA);

    // Per-actor rescan helpers
    bool ApplyThermalOverrideToActor(AActor* Actor);
    void ReleaseActorAllocations(AActor* Actor);
    void ExtractClassIDs(const TArray<FLinearColor>& HDRPixels);
    void ComputeTemperatureField();
    void DetectTemperatureRange();

    TArray<FString> ExportOutputs(const FSensorTimingInfo& TimingInfo);

    /** The cached per-pixel array backing a debug channel:
     *    ApparentTemperature  -> CachedTemperature
     *    SurfaceTemperature   -> CachedT_surface
     *    Emissivity           -> CachedEps
     *    SkyViewFactor        -> CachedSkyView
     *    ApparentMinusSurface -> CachedApparentMinusSurface
     *  Returns nullptr if the array isn't populated (returns CachedTemperature for
     *  the default channel). */
    const TArray<float>* GetDebugChannelArray(EThermalDebugChannel Channel) const;

    /** The display range (min, max) for a debug channel's normalized/colorized
     *  output: temperatures use Config.MinDisplayTemp_C / MaxDisplayTemp_C;
     *  Emissivity / SkyViewFactor are 0..1; ApparentMinusSurface is -5..+5 °C. */
    void GetDebugChannelDisplayRange(EThermalDebugChannel Channel, const TArray<float>& Field, float& OutMin, float& OutMax) const;

    // The exporters take an explicit per-pixel field + (for the normalized/colorized
    // variants) the display range, so any debug channel reuses the same encodings.
    FString ExportFieldRawEXR(const FString& Subfolder, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field,
                              ESensorPixelEncoding Encoding);
    FString ExportFieldNorm16PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field, float MinV, float MaxV);
    FString ExportFieldGrayscale8PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field, float MinV, float MaxV);
    FString ExportFieldColorizedPNG(const FThermalOutputConfig& OutputConfig, const FSensorTimingInfo& TimingInfo, const TArray<float>& Field, float MinV, float MaxV);

    static float NormalizeValue(float Value, float MinV, float MaxV);
    FColor ValueToColor(float Value, float MinV, float MaxV) const;   // applies Config.ColorPalette
    // Thin wrapper over the above using the apparent-temperature display range —
    // kept for GenerateVisualizationPixels (the realtime preview RT shows temperature).
    FColor TemperatureToColor(float T_C) const;

    // Preset name lookup for RS_Thermal= tag parsing
    static bool TryParsePresetName(const FString& Name, EThermalMaterialPreset& OutPreset);

    FRandomStream NoiseRNG;
};
