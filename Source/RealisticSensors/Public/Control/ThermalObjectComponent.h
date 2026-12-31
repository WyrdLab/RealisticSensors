#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "Control/ThermalEnvironment.h"  // FAuthoredSurfaceCondition — UPROPERTY array member
#include "Control/ThermalInertia.h"      // EThermalInertia (hoisted to break an include cycle)
#include "Thermal/MaterialThermal.h"     // FMaterialThermal — FThermalSlotOverride::InlineThermal (by value)
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"  // EThermalMaterialPreset — FThermalSlotOverride::ThermalPreset
#include "ThermalObjectComponent.generated.h"

// EThermalSourceShape
//
// Geometric model used to evaluate this thermal object's contribution to the
// scene. Determines how the per-pixel shader contribution is computed in
// `M_ThermalPass`:
//   - Directional: parallel rays at constant flux (sun-style); xyz of the
//     uploaded slot encodes a unit direction TOWARD the source.
//   - Point/Sphere/Box: localized source with inverse-square (or finite-size)
//     falloff; xyz encodes world position.
//   - MeshBounds: source extent inferred from the owning actor's mesh AABB.
//
// Phase A (M3.10.2) consumed only Directional; the other shapes were declared so the property
// surface stayed stable across the M3.10.2 → M3.10.6 phasing. Since M3.10.6a every shape sets the
// solve's volume, surface area and radius (ThermalObjectComponent.cpp).
/** The object's shape in the thermal model. Directional is the sun: a direction (the component's
 *  -X), not a position. Sphere and Box are sized by ShapeExtent; Point and MeshBounds by the owning
 *  actor's bounds (Point counts as radius 0). It sets the object's volume, surface area and radius in
 *  the solve. */
UENUM(BlueprintType)
enum class EThermalSourceShape : uint8
{
    Point         UMETA(DisplayName = "Point"),
    Sphere        UMETA(DisplayName = "Sphere"),
    Box           UMETA(DisplayName = "Box"),
    MeshBounds    UMETA(DisplayName = "Mesh Bounds"),
    Directional   UMETA(DisplayName = "Directional (sun-style)")
};

/**
 * EThermalHeatCapacityMode
 *
 * Two ways to author heat capacity. `Volumetric` is a material property and
 * scales with mesh volume — the natural authoring path for "this is concrete"
 * or "this is steel." `Direct` is the per-object total override for cases
 * where bounds-based volume is wrong (hollow shells, irregular interiors).
 */
UENUM(BlueprintType)
enum class EThermalHeatCapacityMode : uint8
{
    Volumetric    UMETA(DisplayName = "Volumetric (J/(m^3 K) x volume)"),
    Direct        UMETA(DisplayName = "Direct (J/K)")
};

/**
 * EThermalSurfaceMode
 *
 * Mutually exclusive at the pixel level for a given actor.
 *   - Instantaneous (default): per-pixel additive contribution from the top-N
 *     visible heat sources is evaluated inline in `M_ThermalPass`. No
 *     persistent surface state.
 *   - Diffusion (queued for M3.10.7 / Phase F): a UV-space ping-pong render
 *     target carries persistent surface state advanced by a Laplacian compute
 *     pass. Reserved here so Phase A's component does not need a property
 *     surface change when Phase F lands.
 */
UENUM(BlueprintType)
enum class EThermalSurfaceMode : uint8
{
    Instantaneous   UMETA(DisplayName = "Instantaneous (no surface state)"),
    Diffusion       UMETA(DisplayName = "Diffusion (UV-space RT, M3.10.7)")
};

/**
 * EThermalDynamicsMode (M3.10.6b)
 *
 * Which time-evolution model `UThermalWorldSubsystem` uses for this object.
 *   - Tier1Relaxation (default): a single-time-constant relaxation toward an
 *     equilibrium temperature derived from the surroundings —
 *     `T_new = T_eq + (T_old - T_eq)*exp(-dt/tau)`. One observable knob (tau,
 *     the thermal inertia). No Watts / heat capacity / conductivity needed.
 *     The loose-pipeline workhorse.
 *   - Tier2Physics: the full resistance-network ODE (pair-wise radiation +
 *     convection + signed heat-generation, explicit Euler). Reads
 *     HeatGenerationRate_W and the heat-capacity properties. Opt-in for
 *     calibrated pipelines (pair it with a material-property library).
 * `bSkipDynamics` trumps both — a sun / ground / fire stays at Temperature_C.
 */
UENUM(BlueprintType)
enum class EThermalDynamicsMode : uint8
{
    Tier1Relaxation UMETA(DisplayName = "Tier 1 - relaxation (one-knob, default)"),
    Tier2Physics    UMETA(DisplayName = "Tier 2 - resistance-network physics (opt-in)")
};

// EThermalInertia is defined in Control/ThermalInertia.h (hoisted to break the
// MaterialThermal.h <-> ThermalObjectComponent.h include cycle).

class UThermalWorldSubsystem;

// ADR-0020 escape hatch: force a specific material type onto material slot(s),
// overriding the library lookup. Keyed by name-or-index (ADR-0022): SlotName set
// applies to EVERY slot with that MaterialSlotName (group); SlotName None falls
// back to SlotIndex (the single mesh material-element index).
// FIXME: an entry that matches nothing is skipped with no log, and the slot falls through to the
// mesh binding and the defaults (UThermalSensor's slot resolve; SlotKeyResolve.h): a TypeName the
// material library does not hold (or no library), a SlotName no slot has, a SlotIndex past the
// mesh's slots. A silent substitution; the fix is a Warning naming the actor and the entry.
/** Puts a thermal material type (or a one-off inline bundle) on mesh material slots, in place of
 *  the library lookup: every slot named SlotName (ignoring case), or the one slot SlotIndex when
 *  SlotName is None. An entry that matches no type or slot is skipped silently. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalSlotOverride
{
    GENERATED_BODY()

    /** Group key: applies to EVERY slot with this MaterialSlotName. None → use
     *  SlotIndex (single slot). Name wins when set. (ADR-0022.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal")
    FName SlotName;

    /** The mesh's material slot index (from 0) this override targets, used only when SlotName is
     *  None. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal", meta = (ClampMin = "0"))
    int32 SlotIndex = 0;

    /** Material-type name in the UMaterialThermalLibrary (e.g. "Chrome"). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal")
    FName TypeName;

    /** Stamp helper for InlineThermal (ADR-0022 shared value-source). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal")
    EThermalMaterialPreset ThermalPreset = EThermalMaterialPreset::Custom;

    /** One-off thermal bundle used when TypeName is None — the finest granularity
     *  (this slot on this actor), no library entry needed. (ADR-0022.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal")
    FMaterialThermal InlineThermal;
};

/**
 * UThermalObjectComponent
 *
 * Every thermal-active region in the scene — a sun, a fire, an engine block,
 * a brick, an ice cube, a drone fuselage — is a `UThermalObjectComponent`
 * attached to an actor. Has a transform; can be socket-attached or stand
 * alone on a placed empty actor.
 *
 * The component is Phase A's load-bearing primitive. It holds the property
 * surface for the entire M3.10.2 → M3.10.7 phasing; subsequent phases
 * activate properties without reshaping the data model.
 *
 * Properties used per milestone:
 *   M3.10.2 (Phase A): Temperature_C, Shape (Directional), SourceVisibility,
 *                      bSkipDynamics
 *   M3.10.3 (Phase B): + HeatGenerationRate_W, HeatCapacityMode, capacity
 *                        values, Emissivity (resistance-network ODE active)
 *   M3.10.4 (Phase C): + OcclusionSamplePattern (configurable trace bundle)
 *   M3.10.5:           no new properties (per-pixel sources are subsystem +
 *                      material side)
 *   M3.10.6a:          + SurfaceAreaOverride_m2; Shape / ShapeExtent now drive
 *                        the per-object area & heat-capacity model (was a flat
 *                        subsystem-wide placeholder in Phases B/C)
 *   M3.10.6b:          + DynamicsMode (default Tier1Relaxation — the new default
 *                        dynamic mode: dT/dt = (T_eq - T)/tau), ThermalInertia
 *                        {Fast,Medium,Slow}, ThermalTimeConstant_s override,
 *                        SolarAbsorptivity (drives the bulk solar-load term).
 *                        Tier-2 = the old resistance ODE, now opt-in.
 *   M3.10.7 (Phase D): + SurfaceMode (Diffusion only when Phase F lands)
 *   Conductivity_W_per_mK is declared but not yet consumed (Tier-2 only would
 *   use it) — conduction-on-contact is a later/opt-in item (see PLAN M3.10.6).
 *
 * See the original thermal repo's `RESEARCH_thermal_authoring_findings.md` (architecture spec),
 * `REVIEW_thermal_network_response_2026-05-11.md` (the 2026-05-11 pivot),
 * and `PLAN.md` M3.10.x for the milestone scope.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UThermalObjectComponent : public USceneComponent
{
    GENERATED_BODY()

public:
    UThermalObjectComponent();

    // ========================================================================
    // Core thermal state
    // ========================================================================

    /** Temperature in degrees Celsius. Source temperature for Directional /
     *  Point sources; initial temperature for non-skip-dynamics receivers. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal",
        meta = (ClampMin = "-273", ClampMax = "10000"))
    float Temperature_C = 20.0f;

    /** Per-slot material-type overrides (highest precedence; ADR-0020). Empty = none. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Material")
    TArray<FThermalSlotOverride> SlotOverrides;

    /** Heat generation rate in Watts. SIGNED:
     *    > 0 - source (engine running, fire, lamp filament)
     *    < 0 - sink (cold pack, AC vent, cryogenic surface)
     *    = 0 - passive thermal mass.
     *  Phase B onwards: integrated each tick into Q_net for dT/dt evaluation. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal")
    float HeatGenerationRate_W = 0.0f;

    /** If true, this object is held at a target temperature (instead of being integrated by the
     *  resistance-network ODE / Tier-1 relaxation). The target is `Temperature_C` when
     *  `bSourceEnabled` is true and the env's air temperature when false, and `CurrentT_bulk_C`
     *  exponentially relaxes toward that target with `WarmupTimeConstant_s` or
     *  `CooldownTimeConstant_s` (M3.10.8 R11). Both τs default 0 ⇒ snap to target ⇒ the legacy
     *  "held at Temperature_C forever" behaviour — use for the sun, the ground, an air anchor.
     *  Trumps DynamicsMode. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal")
    bool bSkipDynamics = false;

    /** When `bSkipDynamics` is true, picks the relaxation target: `Temperature_C` (this is "on") vs
     *  the env's `AirTemperature_C` (this is "off" / cooling toward ambient). Toggle at runtime
     *  to ignite/extinguish a source — `CurrentT_bulk_C` then ramps to the new target with the
     *  appropriate τ (warmup if rising, cooldown if falling). (M3.10.8 R11.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal")
    bool bSourceEnabled = true;

    /** Warm-up time constant τ (s) — used when `bSkipDynamics` is true AND the current temperature
     *  is *below* the relaxation target (ramping up: just enabled / setpoint raised). 0 ⇒ instant
     *  snap to target (the legacy behaviour; preserves any existing source). Typical values: a heat
     *  lamp ~10 s, an engine ~180 s, an industrial furnace ~600 s. (M3.10.8 R11.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal",
        meta = (ClampMin = "0.0", DisplayName = "Warmup Time Constant (s)"))
    float WarmupTimeConstant_s = 0.0f;

    /** Cool-down time constant τ (s) — used when `bSkipDynamics` is true AND the current temperature
     *  is *above* the relaxation target (cooling down: just disabled / setpoint lowered). 0 ⇒
     *  instant snap. Typically *larger* than warm-up (a burner heats in 30 s and cools in 5 min;
     *  an engine post-shutdown takes ~30 min). Asymmetric warm/cool τs are the dominant feature
     *  here vs. a single τ. (M3.10.8 R11.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal",
        meta = (ClampMin = "0.0", DisplayName = "Cooldown Time Constant (s)"))
    float CooldownTimeConstant_s = 0.0f;

    // ========================================================================
    // Dynamics (M3.10.6b)
    // ========================================================================

    /** Which time-evolution model the world subsystem applies. Tier1Relaxation
     *  (default) needs only a thermal-inertia preset — no Watts / heat capacity
     *  / conductivity. Tier2Physics activates the heat-capacity properties and
     *  integrates HeatGenerationRate_W against them (the resistance-network ODE);
     *  Tier 1 reads HeatGenerationRate_W too, as a steady rise Q / (W_env · area)
     *  of the equilibrium it relaxes toward, and says so at registration. Ignored
     *  when bSkipDynamics is true. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Dynamics")
    EThermalDynamicsMode DynamicsMode = EThermalDynamicsMode::Tier1Relaxation;

    /** Tier-1 thermal-inertia preset (Fast 120 s / Medium 1800 s / Slow
     *  14400 s). Used only when DynamicsMode == Tier1Relaxation and
     *  ThermalTimeConstant_s <= 0. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Dynamics",
        meta = (EditCondition = "DynamicsMode == EThermalDynamicsMode::Tier1Relaxation"))
    EThermalInertia ThermalInertia = EThermalInertia::Medium;

    /** Explicit Tier-1 time constant tau in seconds. > 0 overrides the
     *  ThermalInertia preset; 0 = use the preset. (Tier-2 ignores this — it
     *  derives its effective time constant from heat capacity.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Dynamics",
        meta = (ClampMin = "0.0", DisplayName = "Thermal Time Constant Override (s)"))
    float ThermalTimeConstant_s = 0.0f;

    // ========================================================================
    // Material / geometric properties
    // ========================================================================

    /** Geometric model used to evaluate this object's contribution. Phase A
     *  only consumes Directional; Phases B+ activate Point / Sphere / Box /
     *  MeshBounds. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Geometry")
    EThermalSourceShape Shape = EThermalSourceShape::Point;

    /** Half-extent for Sphere (radius) or Box (per-axis, so the box is a cube of
     *  side 2*ShapeExtent), in centimetres. Ignored for Point / Directional /
     *  MeshBounds. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Geometry",
        meta = (ClampMin = "0.0"))
    float ShapeExtent = 50.0f;

    /** Escape hatch for the M3.10.6a area model: if > 0, this exact value is
     *  used as the object's radiating / convecting surface area instead of the
     *  Shape-derived estimate. Use for hollow shells, finned radiators, or any
     *  geometry the bounding-box approximation gets badly wrong. 0 = compute
     *  from Shape (the default). Floored at 1e-4 m², as every area is (GetSurfaceArea_m2). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Geometry",
        meta = (ClampMin = "0.0", DisplayName = "Surface Area Override (m^2)"))
    float SurfaceAreaOverride_m2 = 0.0f;

    /** Surface emissivity. Used as a per-pair coupling factor in Phase B's
     *  resistance-network and as the override for the actor's MID emissivity
     *  in Phase A material-mode bindings. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Material",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float Emissivity = 0.95f;

    /** Thermal conductivity in W/(m K). Reserved for conduction-on-contact (a
     *  later/opt-in Tier-2 feature); not currently consumed. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Material",
        meta = (ClampMin = "0.0"))
    float Conductivity_W_per_mK = 0.5f;

    /** Solar absorptivity alpha_solar [0..1] — fraction of incident sunlight
     *  this surface absorbs (asphalt ~0.9, concrete ~0.6, white paint ~0.2,
     *  vegetation ~0.5). Distinct from IR Emissivity. Drives how much the
     *  directional sun warms this object's bulk: in Tier-1, T_eq gains
     *  Env.SolarBulkGain_C * SolarAbsorptivity * sun_visibility above ambient
     *  (SolarBulkGain_C from the local environment / climate profile).
     *  (Will also be a material-library field — see PLAN M3.10.6.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Material",
        meta = (ClampMin = "0.0", ClampMax = "1.0", DisplayName = "Solar Absorptivity"))
    float SolarAbsorptivity = 0.7f;

    // ========================================================================
    // Heat capacity (Phase B onward)
    // ========================================================================

    /** Volumetric vs. Direct authoring of heat capacity. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Capacity")
    EThermalHeatCapacityMode HeatCapacityMode = EThermalHeatCapacityMode::Volumetric;

    /** Volumetric heat capacity rho * c_p in J/(m^3 K). Reference values:
     *      concrete  ~= 1.7e6
     *      water     ~= 4.18e6
     *      dense steel ~= 3.7e6
     *      air       ~= 1.2e3
     *  Used when HeatCapacityMode == Volumetric; multiplied by inferred mesh
     *  volume to derive total C. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Capacity",
        meta = (ClampMin = "0.0", EditCondition = "HeatCapacityMode == EThermalHeatCapacityMode::Volumetric"))
    float VolumetricHeatCapacity_J_per_m3K = 1.7e6f;

    /** Direct override of total heat capacity in J/K. Used when
     *  HeatCapacityMode == Direct. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Capacity",
        meta = (ClampMin = "0.0", EditCondition = "HeatCapacityMode == EThermalHeatCapacityMode::Direct"))
    float HeatCapacity_J_per_K = 1000.0f;

    // ========================================================================
    // Occlusion (Phase C onward)
    // ========================================================================

    // Phase C (M3.10.4) added this bundle of traces, a partial-occlusion approximation.
    /** Start points of the line-of-sight rays this component traces to the objects it exchanges
     *  heat radiation with: offsets in cm, in component space (so rotated and scaled with it); their
     *  visibilities are averaged. Default: one ray from the origin. Not used toward the sun. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Occlusion")
    TArray<FVector> OcclusionSamplePattern = { FVector::ZeroVector };

    // ========================================================================
    // Environment exposure (M3.10.7 — cold-sky longwave)
    // ========================================================================

    /** Upper bound on this object's sky-view factor F_sky [0..1] — the fraction
     *  of its upward hemisphere that exchanges longwave with the (cold) sky
     *  rather than with air-temperature surroundings (ground, walls, foliage,
     *  awnings). The effective F_sky used by the solver is
     *  min(this, environment SkyOpenness): the environment volume / climate
     *  profile sets the baseline ("open field" ~1.0 / "suburban" ~0.3 /
     *  "indoor" 0.0), and this per-object override only ever clamps it down —
     *  e.g. 0.05 for an object tucked under an overhang in an otherwise open
     *  scene. Default 1.0 = no clamp (the environment's value is used as-is).
     *  TODO(feature): also min() with a geometric upward-hemisphere occlusion
     *  trace from the object's location, so "under that tree" is detected
     *  automatically — see the original thermal repo's PLAN.md §M3.10.7.
     *  Ref: ISO 13790 §11.4.6 sky-radiation form factor (F_r ≈ 1.0 roof / 0.5 wall);
     *       isotropic SVF (1 + cos β)/2. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Environment",
        meta = (ClampMin = "0.0", ClampMax = "1.0", DisplayName = "Sky View Factor Override (max)"))
    float SkyViewFactorOverride = 1.0f;

    /** Scales the WIND-DRIVEN (forced) part of this object's convection for its shape:
     *      h_c_effective = h_natural + ForcedConvectionMultiplier · K · |v_rel|^0.8
     *  K·|v_rel|^0.8 is a turbulent-flat-plate fit (R10); a finned or ribbed body exchanges more
     *  heat with the same air speed than a smooth plate, a streamlined one less (the
     *  Nusselt-vs-Reynolds relation depends on shape). The still-air baseline h_natural is NOT
     *  scaled, so the multiplier does nothing in calm air on an object at rest.
     *  1 (default) is the flat-plate fit — the model without this property, bit for bit.
     *  Dimensionless, >= 0 (a negative value reads as 0: no forced term; one that is not finite
     *  as 1 — RS::Thermal::SanitizeForcedConvectionMultiplier). Read each solve, in
     *  both dynamics modes; reported by get_thermal_inputs as `inputs.forced_convection_multiplier`,
     *  and the coefficient it produces as `provenance.h_c_w_per_m2k`.
     *  NOTE: per COMPONENT only — a level (class / type / actor-override key) has no such
     *  property and always resolves 1.
     *  NOTE: it moves what the convective coefficient moves in this model: how strongly the air
     *  (against the sky) sets the body's balance, how fast a Tier-2 body sheds heat to the air
     *  (Q_conv), the evaporative term and the Tier-1 time constant. It does NOT move the Tier-1
     *  solar rise, which the blend carries as a temperature (FThermalEqInputs::DeltaSolarC), not
     *  as a flux over h_c.
     *  DEBT(thermal): no value per shape ships with RS and none was measured; the proper version
     *  derives it from the body's geometry (a Nusselt correlation per shape class).
     *  Test: RealisticSensors.Thermal.ForcedConvectionMultiplier. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Environment",
        meta = (ClampMin = "0.0", DisplayName = "Forced Convection Multiplier"))
    float ForcedConvectionMultiplier = 1.0f;

    // ========================================================================
    // Weather coupling (R14 / M3.10.12) — see ADR-0006 + ADR-0011
    // NOTE: an object with a component is wet as long as it rains, by the rate. The film that stays and dries, and the climate's
    // Wetness_frac, are for surfaces with a thermal level (RS ADR-0066); a component keeps this rule by decision.
    // ========================================================================

    /** Gates environmentally-driven surface conditions (rain → wet, snowfall → snow). True
     *  forces Coverage=0 for any condition whose Coverage source is "environmental" (per
     *  ADR-0006) — practical effect: an actor under shelter / inside / under a roof reads
     *  dry under world rain. Authored conditions (`RS_SurfaceCondition=<kind>,<lit>`)
     *  ignore this gate — authoring intent overrides environment. Parsed from
     *  `RS_WeatherShelter=true|false|1|0` on `RescanActorForThermalTags`. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Weather",
        meta = (DisplayName = "Weather Sheltered"))
    bool bWeatherSheltered = false;

    /** Authored per-actor surface conditions parsed from `RS_SurfaceCondition=<kind>[,<cov>]`
     *  tags. Each entry layers on top of (and may replace, per ADR-0006 composition rules)
     *  the environmentally-derived conditions in `EvaluateSurfaceConditions`. Coverage<0 ⇒
     *  derive from world; Coverage>=0 ⇒ literal (ignores world weather AND shelter). Kind is
     *  free-form; v1 understands "wet" and "snow" (others passed through for future
     *  consumers). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Weather")
    TArray<FAuthoredSurfaceCondition> AuthoredSurfaceConditions;

    // ========================================================================
    // Surface persistence (Phase F / M3.10.7, queued)
    // ========================================================================

    /** Mutually exclusive at the pixel level. Instantaneous (default) is the
     *  current shader-additive composition. Diffusion allocates a UV-space
     *  ping-pong RT per actor; M_ThermalPass samples it instead of evaluating
     *  the per-pixel axis-3 loop. Activates only when Phase F lands. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Surface")
    EThermalSurfaceMode SurfaceMode = EThermalSurfaceMode::Instantaneous;

    // ========================================================================
    // Phase A runtime visibility (subsystem-managed)
    // ========================================================================

    // NOTE: nothing in RS writes this after the constructor, and no trace feeds it: the per-pair
    // traces (OcclusionSamplePattern) go into each pair's radiative coupling, and a receiver's own
    // sun occlusion is LastSolvedSunVisibility (ADR-0027 decision 6b). It is a scene-global "is
    // the sun out" scalar, read by UThermalWorldSubsystem::PushSceneThermalScalars.
    /** Read on the directional (sun) source only: scales the sun term of the rendered thermal
     *  pattern (Sun_Visibility, clamped to 0..1) scene-wide, not the solve. Default 1; RS never
     *  lowers it. The sun's occlusion toward one object is that object's LastSolvedSunVisibility. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Runtime")
    float SourceVisibility = 1.0f;

    /** Current bulk temperature in degrees Celsius. Phase B (M3.10.3) onward:
     *  evolved by `UThermalWorldSubsystem`'s resistance-network ODE step.
     *  Initialized from `Temperature_C` on registration. For `bSkipDynamics`
     *  components, this stays equal to `Temperature_C`. Otherwise it
     *  converges over time toward the equilibrium implied by Q_net = 0.
     *
     *  Read by `UThermalSensor` each capture (Phase B chunk 2) to drive the
     *  per-actor MID's `BaseT_C` scalar — that's how the evolved temperature
     *  becomes visible in the rendered thermal output. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Runtime")
    float CurrentT_bulk_C = 20.0f;

    /** Sun visibility [0..1] as the SOLVER last resolved it for this component — the traced
     *  occlusion toward the directional source that went into `DeltaSolar_C`, and so into
     *  `CurrentT_bulk_C` above. 1.0 until the first solve (and whenever no directional source
     *  is registered), which is the no-occlusion default.
     *
     *  WHY IT IS STORED (ADR-0027 decision 6b, 2026-09-20). The render half needs the SAME
     *  number: a bound per-actor MID's solar gain must carry the SunVis its base temperature
     *  was computed with, or a cast-shaded body renders below its own no-sun equilibrium. The
     *  sensor used to call `ComputeDirectionalVisibility` itself at capture time, which ran a
     *  SECOND independent trace — up to 32 sub-rays per bound actor per sensor per capture,
     *  even at night — and two traces can disagree. One source: the solver writes it here, the
     *  sensor reads it.
     *
     *  NOTE: this is the INSTANTANEOUS visibility of the last solve, while `CurrentT_bulk_C`
     *  relaxes toward its equilibrium with τ. An actor crossing a shadow edge therefore has a
     *  gain that snaps 0↔1 in one frame over a base that is still catching up, so its shaded
     *  side renders off-equilibrium for ~τ. DEBT(thermal): the proper version pushes the
     *  REALISED solar rise the bulk actually carries — `(T_bulk − T_bulk_nosun)/m` — as the
     *  gain, which lags with the same τ by construction. Not built: it needs the solver to
     *  expose its no-sun counterfactual, and every stage today runs a frozen clock where the
     *  two are identical. */
    UPROPERTY(BlueprintReadOnly, Transient, Category = "Realistic Sensors|Thermal|Runtime")
    float LastSolvedSunVisibility = 1.0f;

    /** How much warmer this object would be per unit of solar absorptivity, °C: the component's
     *  `FThermalLevel::AbsorptionSlope_C`, advanced with `CurrentT_bulk_C` by the same step (ADR-0058).
     *  0 for a `bSkipDynamics` source and in the Tier-2 solve, whose balance has no solar term. */
    float AbsorptionSlope_C = 0.0f;

    /** The time constant the last Tier-1 step relaxed with, s: GetThermalTimeConstant_s shortened by the wind and the
     *  sources of that step, the component's `FThermalLevel::LastSolvedTau_s`. 0 before the first step. */
    float LastSolvedTau_s = 0.0f;

    // ========================================================================
    // Helpers
    // ========================================================================

    /** Total heat capacity in J/K, derived from HeatCapacityMode. Volumetric
     *  multiplies VolumetricHeatCapacity_J_per_m3K by EstimateVolume_m3().
     *  (Tier-2 only.)
     *  @return Heat capacity in J/K: HeatCapacity_J_per_K in Direct mode, else the volumetric
     *          product; at least 1 either way. */
    float GetTotalHeatCapacity_J_per_K() const;

    /** Tier-1 thermal time constant tau in seconds (M3.10.6b): the explicit
     *  ThermalTimeConstant_s if > 0, otherwise the ThermalInertia preset
     *  (Fast 120 / Medium 1800 / Slow 14400). Always >= 0.1 s.
     *  @return Tau, seconds. */
    float GetThermalTimeConstant_s() const;

    /** Estimated solid volume in m^3 (M3.10.6a). Sphere → (4/3)πr³;
     *  Box → (2·ShapeExtent)³; Point / MeshBounds → owning actor's AABB
     *  volume × 0.5 (a typical mesh fills about half its box); Directional →
     *  1.0 (irrelevant — directional sources are bSkipDynamics).
     *  Used by GetTotalHeatCapacity_J_per_K() in Volumetric mode.
     *  @return Volume in m^3, at least 1e-4 (Directional: 1). With no owning actor the AABB is
     *          taken as 1 m on each side. */
    float EstimateVolume_m3() const;

    /** Radiating / convecting surface area in m^2 (M3.10.6a). Honours
     *  SurfaceAreaOverride_m2 if set; otherwise: Sphere → 4πr²; Box →
     *  6·(2·ShapeExtent)²; Point / MeshBounds → owning actor's AABB surface
     *  2(wl+wh+lh); Directional → 1.0 (irrelevant — directional sources are
     *  bSkipDynamics and never convect). Always ≥ 1e-4, an override included.
     *  @return Area in m^2: SurfaceAreaOverride_m2 when > 0 (floored at 1e-4), else the shape's
     *          area. */
    float GetSurfaceArea_m2() const;

    /** Effective "near-surface" radius in m, subtracted (with the other
     *  endpoint's) from centre-to-centre distance so a wide nearby body isn't
     *  treated as a far-away point in the 1/d² radiative falloff (M3.10.6a).
     *  Sphere / Box → ShapeExtent (conservative — under-subtracts at corners);
     *  MeshBounds → min AABB half-extent; Point / Directional → 0.
     *  @return Radius in m, >= 0. */
    float GetEffectiveRadius_m() const;

    /** Convenience: returns true if this component is acting as a directional
     *  (sun-style) source. Determines slot 0 placement in Phase A.
     *  @return True when Shape is Directional. */
    bool IsDirectional() const { return Shape == EThermalSourceShape::Directional; }

    /** World-space unit direction TOWARD the source for Directional shapes.
     *  For sun-style sources, this is typically -DirectionalLight.Forward.
     *  For non-Directional shapes, returns the component's location.
     *  @return Directional: minus the component's forward vector (a unit vector). Otherwise: its
     *          world location, cm. */
    FVector GetEffectiveDirectionOrPosition() const;

    // ========================================================================
    // USceneComponent interface
    // ========================================================================

    /** A slot override saved before FMaterialThermal::WaterHold_mm was there takes it from its preset (FillWaterHoldFromPreset).
     *  NOTE: where the preset holds another amount than a material that says nothing, the slot's inline level gets another name
     *  (FMaterialThermal::LevelHash). */
    virtual void PostLoad() override;

    virtual void OnRegister() override;
    virtual void OnUnregister() override;

protected:
    /** Cached subsystem pointer set on OnRegister. Cleared on OnUnregister. */
    UPROPERTY(Transient)
    TObjectPtr<UThermalWorldSubsystem> CachedSubsystem;
};
