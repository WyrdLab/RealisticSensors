#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "UObject/ObjectKey.h"
#include "Control/ThermalEnvironment.h"   // FThermalEnvironment, UThermalClimateProfile
#include "Thermal/ThermalLevelRegistry.h" // FThermalLevelKey / FThermalLevel (contract §§2/5)
#include "Thermal/ThermalEquilibrium.h"  // FThermalEqInputs — what the resolvers below return
#include "Control/ThermalTimeSource.h"   // IThermalTimeSource — an outside owner of the clock (ADR-0037)
#include "Thermal/ThermalDriving.h"      // FDriving — what is seen of a labelled vehicle (ADR-0064)
#include "ThermalWorldSubsystem.generated.h"

struct FEngineShowFlags;

class UThermalObjectComponent;
class UThermalUseComponent;
class UThermalUseRecipes;
struct FThermalPrint;
struct FThermalPrintResult;
struct FThermalUseRecipe;
class UActorComponent;
class UStaticMesh;
class UInstancedStaticMeshComponent;
class UMaterialInstanceDynamic;
class UTextureRenderTarget2D;
class AActor;
class ULevel;
class UMaterialParameterCollection;
class AWeatherEnvironmentVolume;
class UPrimitiveComponent;
class URsThermalShadowHistory;

/** Outcome report of a one-shot thermal solve (SolveSteadyState / DiurnalSpinup).
 *  Components == 0 means BOTH registries — the thermal components AND the level
 *  registry — were empty and nothing was solved; the RPC layer turns that into an
 *  error (surface-state contract §6). */
USTRUCT(BlueprintType)
struct FThermalSolveReport
{
    GENERATED_BODY()

    /** True when the solve reached its own success criterion — max delta under the tolerance before
     *  the iteration cap, or a spin-up that reached its target hour without the MaxSteps cap — AND
     *  nothing was held at its last finite value (`Held` is 0). False on the cap OR a held value. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    bool bConverged = false;

    /** ODE iterations / spin-up steps actually run. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    int32 Iterations = 0;

    /** Units of thermal state the solve operated on: dynamic components PLUS the
     *  thermal levels advanced (contract §§5/6). 0 = both registries were empty. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    int32 Components = 0;

    /** Largest per-component change in the final iteration, degC.
     *  0 for DiurnalSpinup (not tracked there). */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    float FinalMaxDelta_C = 0.0f;

    /** Non-empty = the call was REFUSED and changed nothing; the text says why (an outside
     *  owner of the time of day, ADR-0037 — it names the owner). The RPC layer returns it as
     *  the error message. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    FString Refusal;

    /** How many thermal values the call HELD at their last finite value (the non-finite hold), at its
     *  end: levels (each once, however many of its parts were held) plus components. Non-zero makes
     *  `bConverged` false; the UE log has an Error naming each bad input. The RPC replies carry it as
     *  `held`, so a client need not infer the cause from `Iterations` (since schema 2026-11-01.1). */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    int32 Held = 0;
};

/** Outcome report of a deterministic thermal time advance (AdvanceSeconds).
 *  Components == 0 means BOTH registries were empty and nothing ran; the RPC
 *  layer turns that into an error, exactly as it does for the solves. */
USTRUCT(BlueprintType)
struct FThermalAdvanceReport
{
    GENERATED_BODY()

    /** Simulated seconds actually integrated. Equals the request unless the
     *  step-count cap was hit or the registry was empty. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    double SecondsAdvanced = 0.0;

    /** ODE steps run: floor(Seconds / InternalStep_s), plus one short step for
     *  the remainder when the span is not a whole number of steps. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    int32 Steps = 0;

    /** Units of thermal state advanced: dynamic components PLUS thermal levels
     *  (contract §§5/6). 0 = both registries were empty. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    int32 Components = 0;

    /** The step actually used, seconds — the caller's, or FixedStep_s when the
     *  caller left it unset. Reported so a client that passed no step can still say
     *  what dt the physics ran at without keeping its own copy of the default. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    float ResolvedStep_s = 0.0f;

    /** Non-empty = the call was REFUSED and changed nothing; the text says why (an outside
     *  owner of the time of day, ADR-0037 — it names the owner). The RPC layer returns it as
     *  the error message. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal")
    FString Refusal;
};

/** One resolved surface condition, plus whether an `RS_SurfaceCondition` tag
 *  produced it (as opposed to the weather at the probe). Report-only. */
struct FThermalResolvedCondition
{
    FSurfaceCondition Cond;
    bool bAuthored = false;
};

/** What a resolver CONSUMED to build one `FThermalEqInputs` — the environment at
 *  the probe, the material as the solve read it, the two factors behind
 *  `DeltaSolarC`, and the resolved surface conditions.
 *
 *  Report-only: the solve passes nullptr for it and nothing here feeds back into
 *  the physics. It exists because the numbers that reach the equilibrium are not
 *  the authored ones (α clamped, wetness composed with the weather, evaporation at
 *  the wind-augmented h_c) and were unreadable until now — the design is in rs_client's
 *  ThermalOps.get_inputs docstring.
 *  POD, no USTRUCT (mirrors FSurfaceShaderScalars). */
struct FThermalInputsProvenance
{
    // ---- The environment resolved at the probe (GetEnvironmentAt) ----
    float AirC = 0.0f;
    float SkyC = 0.0f;
    // ---- How SkyC was arrived at (ADR-0030 decision 6) ----
    // `sky_c` alone stopped being self-explanatory the moment it became derived: a reader seeing
    // 13.4 °C where the profile says 8 needs to see that the sky FOLLOWED the air, and through
    // which model. `SkyEmissivity` is the all-sky broadband ε behind it (`T_sky = ε^¼·T_air`);
    // `VapourPressure_hPa` is the P_w the humidity model formed, and 0 under `Fixed`.
    EClearSkyModel SkyModel = EClearSkyModel::Humidity;
    float SkyEmissivity = 0.0f;
    float VapourPressure_hPa = 0.0f;
    // ---- The SECOND sky (ADR-0031 decision 4) ----
    // `SkyC` above is the sky this resolver's equilibrium actually used, and it is BROADBAND.
    // These two are the 8-14 µm sky the SENSOR renders reflections and background against, from
    // the same resolve. They are reported HERE, in the balance's own provenance, precisely so a
    // reader who is holding an apparent temperature and a level temperature can see that the two
    // were computed against different skies ON PURPOSE — that is the whole content of ADR-0031,
    // and a reader who cannot see it would read the difference as a bug.
    float SkyInbandC = 0.0f;
    float SkyInbandEmissivity = 0.0f;
    /** The cloud fraction the resolve used — `CloudCover` unless it was precipitating
     *  (ADR-0030 decision 2b). Reported because a reader comparing `sky_c` with `cloud_cover`
     *  on a rainy frame would otherwise not be able to reproduce `sky_emissivity`. */
    float CloudFractionEffective = 0.0f;
    /** The rate the SKY saw — the chain maximum, not the receiver's. Differs from
     *  `PrecipitationIntensity` exactly under a roof (ADR-0030 decision 2b). */
    float SkyPrecipitationIntensity_mm_per_h = 0.0f;
    float Humidity_pct = 0.0f;
    EPrecipitationType PrecipitationType = EPrecipitationType::Clear;
    float PrecipitationIntensity = 0.0f;
    float Wind_mps = 0.0f;
    /** The WIND-AUGMENTED coefficient (h_natural + K·|v_rel|^0.8) — what drives
     *  evaporation. `FThermalEqInputs::HcNaturalWPerM2K` is the still-air baseline;
     *  the two differ whenever there is wind, so both are reported. */
    float Hc_W_per_m2K = 0.0f;
    float SolarBulkGain_C = 0.0f;
    float SolarSurfaceGain_C = 0.0f;
    float SkyOpenness = 0.0f;
    float CloudCover = 0.0f;

    // ---- The material as CONSUMED (clamped where the resolver clamps) ----
    float SolarAbsorptivity = 0.0f;
    float Emissivity = 0.0f;
    float SkyViewFactor = 0.0f;
    EThermalInertia Inertia = EThermalInertia::Medium;
    float Tau_s = 0.0f;

    // ---- The two factors behind DeltaSolarC ----
    /** 0 when no directional source is registered. A LEVEL has no per-key sun trace
     *  and reports 1 (contract §3). */
    float SunVisibility = 0.0f;
    /** `sin(elev)^k` — the OLD whole solar factor, kept as the number a reader compares
     *  the shaped one against. Since ADR-0027 the product that reproduces
     *  `FThermalEqInputs::DeltaSolarC` is
     *  `SolarBulkGain_C · SolarAbsorptivity · SunVisibility · SolarShapeFactor ·
     *   ElevationFactor^((k-1)/k)`, and `SolarShapeFactor == sin(elev)` makes the two
     *  identical (ADR-0027 decision 1). */
    float ElevationFactor = 0.0f;

    // ---- The SHAPE half of the solar share (ADR-0027) ----
    /** `m` = the key's own mean incidence `E[saturate(N·Sun)]` over the surface it owns:
     *  a measured mesh/terrain mean, the area-weighted mean of a shared key's members, or
     *  the flat `sin(elev)` fallback. Ref: ADR-0027 decision 4. */
    float SolarShapeFactor = 0.0f;
    /** `sin(elev)^(k-1)` — the atmospheric-path remainder, reported so a reader holding ONLY the
     *  JSON can reproduce `DeltaSolarC` without knowing `k`. Recovering it from `ElevationFactor`
     *  needs the exponent, which is not on the wire. Ref: ADR-0027 decision 1. */
    float AtmosphericFactor = 0.0f;
    /** False when `SolarShapeFactor` is a FALLBACK rather than a measurement — an
     *  unmeasurable mesh (skeletal / no baked sun table, isotropic 0.25), a POOLED class/type key
     *  (flat `sin(elev)`: ADR-0027 2b gives every actor of that class/type its own level),
     *  or the ambient key, which is flat BY DESIGN (ADR-0027 decision 2). A reader
     *  must be able to tell geometry from fallback (a plausible number is the dangerous
     *  one). */
    bool bShapeMeasured = false;

    // ---- The resolved surface conditions (always empty for a level) ----
    TArray<FThermalResolvedCondition> SurfaceConditions;

    /** Component-only: a skip-dynamics component ignores weather in v1, so its
     *  condition list is empty and its flux/clamp stay at their neutrals. */
    bool bSkipDynamics = false;
};

/**
 * UThermalWorldSubsystem
 *
 * Single source of truth for the thermal-object registry, occlusion traces,
 * the resistance-network ODE step (Phase B onward), and the per-frame
 * CPU-to-GPU bridge that pushes thermal state into per-actor MIDs.
 *
 * Phase A (M3.10.2) scope:
 *   - Owns the registry of `UThermalObjectComponent`s.
 *   - At world begin-play, walks placed actors and synthesizes
 *     `UThermalObjectComponent`s from `RS_ThermalSource=` /
 *     `RS_ThermalDynamic=` tags. Lets users opt in via tagging from Python
 *     without authoring components in the editor.
 *   - Resolves the active "directional sun" source by selecting the first
 *     registered component with `Shape == Directional`.
 *   - Provides `PushSceneThermalScalars` for `UThermalSensor` to call each
 *     capture; updates `Sun_Direction_Toward`, `Sun_Temperature_K`,
 *     `Sun_Visibility` parameters in `MPC_ThermalScene`.
 *
 * Phase B (M3.10.3) adds: the resistance-network ODE step (Tick / StepODE),
 *   CurrentT_bulk_C runtime state, the thermal clock rate, SolveSteadyState.
 *
 * Phase C (M3.10.4) adds: per-pair line-of-sight occlusion in the radiative
 *   term — `UThermalOccluderComponent` / `RS_ThermalOccluder=` tag,
 *   ECC_Visibility traces walking the path occluder-by-occluder, a
 *   Beer-Lambert thickness discount, untagged geometry treated as fully
 *   opaque. The shader path stays actor-uniform (S-a); per-pixel SDF
 *   occlusion (S-b) is queued.
 *
 * NOT yet:
 *   - The 16-slot per-pixel heat-source array in M_ThermalPass (the axis-3
 *     GPU upload — only the single sun is wired so far).
 *   - Conduction-on-contact, spatial pair culling, the per-object area model.
 *   - UV-space ping-pong RT for surface diffusion (Phase F, M3.10.7).
 *
 * The subsystem mirrors `USensorWorldSubsystem` in shape and lifecycle.
 * Camera-frustum independent: the registry is whole-world; the CPU-to-GPU
 * bridge runs per capture regardless of which sensors are observing.
 */
/** Fired by SetTimeOfDayHours AFTER the field is written, in the SAME call. The
 *  sun rig listens here (URsSunDriverComponent) so the light is re-aimed before
 *  the caller returns — a rig that only re-aims on its next tick leaves a window
 *  in which a capture seeds levels at the OLD sun while the material pattern
 *  already rides the new hour (S07's landscape level, RS 4ea0d2f: 49.16 C seeded
 *  at the saved noon vs 47.02 C at the requested 14:00). */
DECLARE_MULTICAST_DELEGATE_OneParam(FOnThermalTimeOfDayChanged, float /*NewHours*/);

/** Outcome of `UThermalWorldSubsystem::TryClaimClockSeed`. A BeginPlay clock seed is a
 *  START hour, never a runtime writer, so there are two distinct ways to be too late and
 *  the caller must be able to tell them apart: one is a scene-authoring bug (two rigs
 *  claiming authority — an Error) and one is ordinary lifecycle (the harness, or an
 *  earlier seed, already moved the clock — a Warning). */
enum class EThermalClockSeedResult : uint8
{
    /** No other seeder, clock untouched at runtime: the caller may seed and is recorded. */
    Granted,
    /** A DIFFERENT live component already holds the seed claim. Scene-authoring bug. */
    RefusedOtherSeeder,
    /** The clock has already been written at runtime (by anyone, this component's own
     *  earlier seed included). Seeding now would overwrite a hour something already
     *  chose — and every level cold-started against it. */
    RefusedAlreadyWritten,
};

/** NOTE on which refusal a scene actually sees, because the two are not symmetric: the
 *  other-seeder test runs FIRST, so two rigs that both seed at BeginPlay produce the Error
 *  naming both actors — but two rigs arriving AFTER a harness write both get the Warning
 *  and NEITHER gets the Error, because neither ever claims. That is by design: once the
 *  hour has been chosen at runtime, "who would have owned the start hour" is a question
 *  with no consequence, and reporting a clash over an authority nobody exercised would be
 *  noise. The Error is for the case where the choice was actually contested. */

/** What thermal PHYSICS advances by while an outside owner holds the time of day
 *  (UThermalWorldSubsystem::SetTimeSource, ADR-0037 Amendments). The HOUR is
 *  the owner's under either value — snapped every tick, a jump included. Ignored while RS owns
 *  the clock (TimeOfDayRate_hours_per_sec drives both then). */
UENUM(BlueprintType)
enum class EThermalOwnerPhysicsClock : uint8
{
    /** The default: physics advances by the owner's `Sample().ContinuousSeconds`, so the hour and
     *  the physics stay one clock — and an owner whose day is frozen (rate 0) freezes the thermal
     *  physics too. */
    FollowOwner,
    /** Physics advances by the tick's plain WORLD seconds (DeltaTime: dilated, not ticked while
     *  paused) while the hour follows the owner — surfaces keep relaxing under a frozen owner
     *  day. The one-clock rule (hour change = thermal seconds / 3600) no longer holds. */
    WorldSeconds,
};

/** One weather volume that contributes at a point, and the weight it mixes in by there (1 replaces
 *  what is below; a weight in (0, 1) blends). UThermalWorldSubsystem::GetContributingVolumesAt. */
struct FThermalContributingVolume
{
    /** The volume; registered with the subsystem. */
    const AWeatherEnvironmentVolume* Volume = nullptr;
    /** Its spatial weight at the point, in (0, 1] (AWeatherEnvironmentVolume::GetSpatialWeight). */
    float Weight = 0.0f;
};

// NOTE: Config=Game so a PROJECT can choose the clock's start state in its DefaultGame.ini
// ([/Script/RealisticSensors.ThermalWorldSubsystem]). The code default keeps the clock RUNNING
// (a project that sets nothing sees the behaviour it always had); a dataset-generating project sets
// TimeOfDayRate_hours_per_sec=0 so every map starts FROZEN and no thermal time accrues
// between world start-up and a harness's first RPC (otherwise the half
// second before `set_time_of_day` is a wall-clock race visible in `last_thermal_seconds`).
/** The world's thermal state: the registry of thermal objects and levels, the time of day and its
 *  clock, the environment resolved at a point (climate profiles and weather volumes), and the solve
 *  that advances temperatures. Thermal sensors read it at each capture. */
UCLASS(Config=Game)
class REALISTICSENSORS_API UThermalWorldSubsystem : public UTickableWorldSubsystem
{
    GENERATED_BODY()

    /** The past shadow maps read the sun driver's path (FindSunDriver). */
    friend class URsThermalShadowHistory;

    /** Automation tests that call a member made private in testbed 2.1e (1.1 decision #4) —
     *  GetOrCreateLevel, GetLevelCount, FindSunDriver, SeedLevelAtEquilibrium,
     *  SeedDeepTemperature, ResolveSunElevationDegAtHour. They drive the registry below its public operations (a
     *  level created bare, a seed taken alone), which no caller outside the class does; a
     *  friend keeps that reach out of the public interface. */
    friend class FRSThermalLevelKeyIdentityTest;
    friend class FRSThermalLevelSolveGatesOnLevelsTest;
    friend class FRSThermalLevelColdStartTest;
    friend class FRSThermalLevelFixedTemperatureTest;
    friend class FRSThermalLevelFrozenClockTest;
    friend class FRSThermalLevelSkyViewFactorTest;
    friend class FRSThermalLevelColdStartLevelsTest;
    friend class FRSThermalLevelColdStartFixedPointTest;
    friend class FRSThermalLevelRemoveTest;
    friend class FRSThermalLevelReRegisterReseedTest;
    friend class FRSThermalLevelUnusedFixedTemperatureTest;
    friend class FRSThermalResizeKeepsLevelsTest;
    friend class FRSThermalGroundSeedPathFreeTest;
    friend class FRSThermalGroundPinThenReleaseTest;
    friend class FRSSunDriverSeedRefusedAfterRuntimeWriteTest;
    friend class FRSSunDriverSeedColdStartsExistingLevelsTest;
    friend class FRSFrameCostPreSessionSolveTest;
    friend class FRSThermalNonFiniteHoldLevelAdvanceTest;
    friend class FRSThermalNonFiniteHoldPinnedBlendStateTest;
    friend class FRSThermalNonFiniteHoldSeedTest;
    friend class FRSThermalNonFiniteHoldSolveNotConvergedTest;
    friend class FRSThermalNonFiniteHoldDeepSeedHoldsSurfaceTest;
    friend class FRSThermalNonFiniteHoldInfiniteInputTest;
    friend class FRSThermalNonFiniteHoldFixedTemperatureTest;
    friend class FRSThermalNonFiniteHoldStaleLatchTest;
    friend class FRSThermalNonFiniteHoldSpinupTest;
    friend class FRSThermalNonFiniteHoldDeepStepTest;
    friend class FRSThermalNonFiniteHoldGroundReseedHeldTest;
    friend class FRSThermalNonFiniteHoldNoGroundStepsTest;
    friend class FRSThermalNonFiniteHoldSpinupReseedHeldTest;
    friend class FRsApiReplyNonFiniteRealSchemaTest;
    /** ...and four that read the env-field bake's signatures (EnvFieldBakeSignature, EnvFieldBakeSigs). */
    friend class FRSThermalEnvFieldChangedTargetRebakesTest;
    friend class FRSThermalEnvFieldNoResourceDoesNotSkipTest;
    friend class FRSThermalEnvFieldAlternatingTargetsSkipTest;
    friend class FRSThermalEnvOverridesOverrideRebakesFieldTest;

public:
    UThermalWorldSubsystem();

    // ========================================================================
    // USubsystem interface
    // ========================================================================

    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;
    virtual bool ShouldCreateSubsystem(UObject* Outer) const override;

    // ========================================================================
    // UTickableWorldSubsystem interface (Phase B / M3.10.3)
    // ========================================================================

    virtual void Tick(float DeltaTime) override;
    virtual TStatId GetStatId() const override;
    // DEBT: with bEnablePhysics false this subsystem does not tick at all, so under an outside
    // owner (SetTimeSource) the hour STOPS following the owner too — the one-shot solves still
    // run, against a stale hour. The proper version ticks whenever an owner is set and gates only
    // the integration on bEnablePhysics. Not done: no scene of the thermal host project disables physics.
    virtual bool IsTickable() const override { return bEnablePhysics; }
    virtual bool IsTickableInEditor() const override { return false; }

    // ========================================================================
    // Physics configuration (Phase B)
    // ========================================================================

    /** Master enable. When false, the resistance-network ODE does not run
     *  and `CurrentT_bulk_C` stays equal to each component's initial
     *  `Temperature_C` — useful as a Phase A regression toggle. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Physics")
    bool bEnablePhysics = true;

    /** Fixed integration step in seconds. The ODE advances in increments of
     *  this duration regardless of frame rate; sub-frame remainder
     *  accumulates. Default 1/30s gives stable explicit-Euler behavior at
     *  typical heat capacities. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Physics",
        meta = (ClampMin = "0.001", ClampMax = "1.0"))
    float FixedStep_s = 0.0333f;

    /** Cap on per-tick integration steps. Prevents the accumulator from
     *  blowing up if the world hangs and dt becomes large. Each frame the
     *  subsystem runs at most this many ODE steps. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Physics",
        meta = (ClampMin = "1", ClampMax = "100"))
    int32 MaxStepsPerTick = 4;

    // NOTE(M3.10.7): the former subsystem-global `AmbientTemperature_C` and
    // `ConvectionCoefficient_W_per_m2K` moved into the environment model — they
    // are now `FThermalEnvironment::AirTemperature_C` /
    // `::ConvectionCoefficient_W_per_m2K`, resolved per location via
    // `GetEnvironmentAt()` (volume stack -> DefaultClimateProfile bedrock). The
    // solver reads the local environment per component each step.

    /** Global scale on the radiative pair-coupling term (dimensionless;
     *  default 1.0 = no scaling). Was a flat per-pair area placeholder in
     *  Phases B/C; M3.10.6a made the radiating/convecting areas per-object
     *  (`UThermalObjectComponent::GetSurfaceArea_m2()`), so this is now just a
     *  single knob to dial the overall radiative exchange up or down. The
     *  proper point-to-point view factor that replaces the remaining
     *  `sqrt(A_A·A_B)/4 · 1/d²` lump is gated behind the MC-ray-cast spike —
     *  see PLAN M3.10.6. (Convection no longer reads this — it uses each
     *  object's own surface area directly.)
     *  TODO(refactor): global radiative-coupling fudge — removed when #77
     *  (Monte-Carlo ray-cast view factors) lands and the pair coupling becomes
     *  a real point-to-point view factor. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Physics",
        meta = (ClampMin = "0.0", DisplayName = "Radiative Coupling Scale"))
    float EffectiveArea_m2 = 1.0f;

    /** Distance floor in meters used to clamp the inverse-square radiative
     *  falloff. Prevents Q from blowing up for components colocated at the
     *  same world position. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Physics",
        meta = (ClampMin = "0.01"))
    float MinPairDistance_m = 0.5f;

    // NOTE(M3.10.7 chunk 2): the former Tier1ConvectionWeight knob is gone. The
    // Tier-1 equilibrium blend now weights the environment by W_env = h_c + h_r
    // (the ASHRAE combined outdoor coefficient — h_c from the local environment,
    // h_r = 4·ε·σ·T_m³ the linearized longwave coefficient), and the radiative
    // pair weights w_i are rescaled to the same W/m²K-ish units so the
    // convection-vs-radiation balance is self-consistent rather than a free dial.
    // See ComputeEquilibriumTemp_C and the original thermal repo's CONTEXT.md.

    /** When true, log per-step temperature snapshots to LogThermalWorld at
     *  Verbose level. Used during Phase B chunk 1 to validate ODE behavior
     *  before the material/MID push path lands in chunk 2. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Physics")
    bool bLogPhysicsState = true;

    // ========================================================================
    // Environment (M3.10.7) — see docs/adr/0004-environment-as-volumes.md
    // ========================================================================

    /** The always-present bedrock environment: the diurnal air-temperature shape
     *  + the value bundle a scene gets when no AWeatherEnvironmentVolume applies.
     *  Null is allowed — then a default-constructed UThermalClimateProfile's values
     *  apply (ADR-0048 decision 12: the profile's default diurnal air cycle; its
     *  default convection coefficient `ConvectionCoefficient_W_per_m2K` is
     *  4 W/(m^2 K), natural only, plus the wind term), and the world logs
     *  `[NoClimate]` once. bUnbound volumes override this globally; bounded volumes
     *  override it in their region. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Environment")
    TObjectPtr<UThermalClimateProfile> DefaultClimateProfile;

private:
    // Current time of day in hours [0,24). Drives the diurnal air-temperature
    // curve and (M3.10.7 R12) the sun's effective intensity vs. elevation, and —
    // with a sun driver — the sun's POSITION too: SetTimeOfDayHours broadcasts
    // OnTimeOfDayChanged, which URsSunDriverComponent uses to re-aim the rig in the
    // same call. RS still reads elevation from the directional source's transform;
    // it just now owns what moves that transform. (A map without the driver keeps
    // the old arrangement: its own sun-rig reads this field on its next tick.)
    // READ-ONLY to Blueprints on purpose — a BP write would bypass the one runtime
    // writer and no re-aim would fire, which is exactly the stale-sun defect
    // SetTimeOfDayHours exists to close. EditAnywhere stays: the map's authored
    // START hour is load-time state, not a runtime move.
    // NOTE: that START hour does not exist. A world subsystem has no Details panel, and this field is
    // neither Config nor saved with a map, so every world's clock starts at 12. A start hour is
    // URsSunDriverComponent's bSeedThermalClockAtBeginPlay with PreviewHour, or a SetTimeOfDayHours.
    // PRIVATE to C++ (testbed 2.1e, 1.1 decision #4): read it with GetTimeOfDayHours, write it
    // with SetTimeOfDayHours. Blueprints keep reading it (AllowPrivateAccess): BP_ThermalSun
    // does.
    /** The time of day, hours: every world starts at 12, and every write wraps into [0,24) (24 is 0).
     *  Drives the diurnal air temperature, and the sun only through what moves it: a sun driver, or
     *  a rig reading this field. Blueprints can only read it; set it with SetTimeOfDayHours. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Environment",
        meta = (ClampMin = "0.0", ClampMax = "24.0", AllowPrivateAccess = "true"))
    float TimeOfDay_Hours = 12.0f;

public:
    /** The current time of day in hours, [0,24): what TimeOfDay_Hours holds.
     *  @return The hour of the day. */
    float GetTimeOfDayHours() const { return TimeOfDay_Hours; }

    /** The PUBLIC runtime writer of TimeOfDay_Hours (the console command, an RPC, a
     *  Blueprint, a sun driver's BeginPlay seed): wraps `Hours` to [0,24), assigns, then
     *  broadcasts OnTimeOfDayChanged — synchronously, before returning — and returns true.
     *  While an outside owner holds the clock (SetTimeSource, ADR-0037) it is REFUSED:
     *  an Error naming the owner, nothing changes, and it returns false. The subsystem's
     *  own writers (the Tick advance, AdvanceSeconds' per-step move, DiurnalSpinup's
     *  cold-start / march / snap) go through `SetTimeOfDayHoursInternal`, the same write
     *  and broadcast without the refusal, so a listener cannot be routed around either
     *  way. The UPROPERTY above is EditAnywhere, but no map saves an hour: every world starts at 12
     *  (see the NOTE there).
     *  A NaN or infinite `Hours` is REFUSED too: a Warning, nothing changes, nothing is broadcast,
     *  and it returns false (it was wrapped to NaN, stored and broadcast until testbed 2.1i).
     *  @param Hours  The hour of the day; any finite value, wrapped to [0,24).
     *  @return true when the clock was set; false when an outside owner holds it or `Hours` is not
     *          finite. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Environment")
    bool SetTimeOfDayHours(float Hours);

    /** THE hour normalisation: wrap into [0,24), negatives included. `SetTimeOfDayHours`
     *  applies it, so this is what the clock will actually hold for a given input, and any
     *  caller that has to PREDICT that hour — URsSunDriverComponent's editor preview, which
     *  aims the rig without going through the setter — calls this rather than repeating the
     *  Fmod. Static and public for exactly that: one definition, every caller (DiurnalSpinup too).
     *  @param Hours  The hour; any finite value. A NaN or infinite one returns NaN (FMath::Fmod).
     *  @return Hours modulo 24, a negative remainder moved up by 24, in [0,24) for every finite
     *          input: a negative remainder so small that adding 24 rounds to 24.0 in float (within
     *          about 9.5e-7 of zero) returns 0. */
    static float WrapHours24(float Hours);

    /** Hand the time of day to an owner OUTSIDE RS (ADR-0037), or take it back with null.
     *  While one is set: Tick takes the hour from `Source->Sample()`, and physics advances by
     *  its continuous span or by world seconds as SetOwnerPhysicsClock says (default the span;
     *  TimeOfDayRate_hours_per_sec is ignored either way); every RS clock writer is refused with an
     *  Error naming the owner (`RefuseClockWriteIfOwned`; DiurnalSpinup only when it would
     *  end off the owner's hour); `Source->GetSun()` is the sun once registered
     *  (FindDirectionalSource) — see ReviewOwnerSun for what is reported about it; the
     *  deep-ground seed samples the owner's elevation; a URsSunDriverComponent is inert.
     *  Setting an owner samples it ONCE, here, and snaps the hour, so the owner's hour is on
     *  the clock before the first Tick (that first sample's ContinuousSeconds is 0 by contract).
     *  @param Source  The outside owner, replacing any installed one; null hands the clock back
     *                 to RS. A non-finite hour from its first sample is not put on the clock
     *                 (an Error, once per owner). */
    void SetTimeSource(TSharedPtr<IThermalTimeSource> Source);

    /** The installed outside owner of the time of day, or null when RS owns it.
     *  @return The owner; nullptr when none is installed. */
    IThermalTimeSource* GetTimeSource() const { return TimeSource.Get(); }

    /** What thermal physics advances by under an outside owner — see EThermalOwnerPhysicsClock.
     *  Default FollowOwner (the START value is `Config`; see the property). Not a clock WRITER,
     *  so it is never refused: switching it under an owner is the point. Takes effect on the
     *  next Tick; a sub-step remainder already in the accumulator carries over. Console:
     *  `rs.Thermal.OwnerPhysicsClock`. Reported as `owner_physics_clock` by get_thermal_inputs,
     *  in every sensor_config.json (the value when the SESSION OPENED) and per frame in a
     *  thermal sensor's `thermal_stats` (the value when that frame was CAPTURED). A change while
     *  a recording session is active logs a Warning saying exactly that.
     *  @param Clock  FollowOwner (the owner's continuous seconds) or WorldSeconds. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Environment")
    void SetOwnerPhysicsClock(EThermalOwnerPhysicsClock Clock);

    /** What thermal physics advances by under an outside owner of the time of day.
     *  @return The value SetOwnerPhysicsClock (or the project config) last set. */
    UFUNCTION(BlueprintPure, Category = "Realistic Sensors|Thermal|Environment")
    EThermalOwnerPhysicsClock GetOwnerPhysicsClock() const { return OwnerPhysicsClock; }

    /** The CLASS default of the owner physics clock: what a project that sets nothing starts with
     *  (the property is `Config`, so a world's start value may be a project's instead). */
    static constexpr EThermalOwnerPhysicsClock DefaultOwnerPhysicsClock = EThermalOwnerPhysicsClock::FollowOwner;

    /** THE external spelling of an EThermalOwnerPhysicsClock — "follow_owner" / "world_seconds" —
     *  shared by the console command, get_thermal_inputs and sensor_config.json.
     *  @param Clock  The value to spell.
     *  @return "follow_owner" or "world_seconds"; "unknown" for any other value. */
    static const TCHAR* OwnerPhysicsClockName(EThermalOwnerPhysicsClock Clock);

    /** THE refusal every RS writer of the clock asks first. With no outside owner: false,
     *  nothing logged. With one: an Error "`Writer` refused: the time of day is owned by
     *  <owner> ..., so this call changed nothing" and true — the caller must then change
     *  NOTHING. `OutMessage`, when given, receives the Error's text so an RPC or a console
     *  reply can carry it. Public because the console commands live outside the class.
     *  @param Writer      The refused writer's name, at the head of the Error.
     *  @param OutMessage  Optional; receives the Error's text when refused, untouched otherwise.
     *  @return True when an outside owner holds the clock (the caller must change nothing). */
    bool RefuseClockWriteIfOwned(const TCHAR* Writer, FString* OutMessage = nullptr) const;

    /** Broadcast by SetTimeOfDayHours, in-call. Not a UPROPERTY/dynamic delegate:
     *  the one subscriber is C++ (URsSunDriverComponent) and the call has to be
     *  ordinary and synchronous. */
    FOnThermalTimeOfDayChanged OnTimeOfDayChanged;

    /** The component that seeded TimeOfDay_Hours at BeginPlay — today only a
     *  URsSunDriverComponent with `bSeedThermalClockAtBeginPlay`. Recorded so a SECOND
     *  seeder can be refused instead of silently overwriting the first: with two, which
     *  hour survived would be actor-initialisation order.
     *  WEAK on purpose, twice over: the clock must never keep a component alive, and a
     *  DESTROYED seeder must not fence a live one (a re-created rig is allowed to claim).
     *  Not a UPROPERTY — `TWeakObjectPtr<const T>` is not a reflectable property type, and
     *  a weak pointer needs no reflection to stay safe. */
    TWeakObjectPtr<const UActorComponent> ClockSeededBy;

    /** True once ANY runtime writer has moved the clock — the write both setters share
     *  (SetTimeOfDayHoursInternal) sets it, so the console command, the Tick advance (an
     *  outside owner's included), AdvanceThermalSeconds, DiurnalSpinup, an RPC
     *  `set_time_of_day` and a BeginPlay seed all count.
     *
     *  It exists because a BeginPlay seed is a START hour, not a writer, and BeginPlay is
     *  NOT once per world: a streamed sublevel's RemoveFromWorld/AddToWorld re-runs
     *  BeginPlay on the SAME driver, and a cell reload builds a NEW one (whose claim the
     *  weak `ClockSeededBy` would happily grant). Either way a rig arriving after the
     *  harness has already called `set_time_of_day(14, rate 0)` would drag the clock back
     *  to its own PreviewHour while every level cold-started at 14 keeps 14's T_eq — the
     *  clock is frozen, so dt is 0 in AdvanceLevels and nothing would ever correct it.
     *  Never cleared: the question it answers is "has the clock been chosen at runtime
     *  yet", and once the answer is yes it stays yes for the world's life. */
    bool bClockWrittenAtRuntime = false;

    /** Arbitrate a BeginPlay clock seed, in this order — see EThermalClockSeedResult:
     *    1. a DIFFERENT live component holds the claim  -> RefusedOtherSeeder
     *    2. the clock has already been written at runtime -> RefusedAlreadyWritten
     *    3. otherwise records `Seeder` and returns Granted.
     *  The other-seeder test comes FIRST deliberately: after any seed both conditions are
     *  true, and "two rigs both claim to own the start hour" is the more actionable of the
     *  two reports. The claim is written only on Granted, so a refused caller never leaves
     *  a claim behind that it did not use.
     *  This function only ARBITRATES; it neither moves the clock nor logs. The caller
     *  reports, because it knows its own actor, can read `ClockSeededBy` for the other,
     *  and owns the log category the report belongs in.
     *  @param Seeder  The component asking to seed; must not be null (a check()).
     *  @return Granted, RefusedOtherSeeder or RefusedAlreadyWritten, as above. */
    EThermalClockSeedResult TryClaimClockSeed(const UActorComponent* Seeder);

    /** Auto-advance rate for TimeOfDay_Hours, in hours of simulated time-of-day
     *  per WORLD second — the tickable's DeltaTime: dilated by the world's time
     *  dilation, and not ticked at all while the world is paused. It is NOT
     *  wall-clock time. This is the speed of the ONE thermal clock: the ODE
     *  integrates `rate × 3600` simulated seconds per world second, and
     *  TimeOfDay_Hours advances by exactly those seconds / 3600 — the diurnal
     *  clock and the thermal clock are the same clock.
     *    0        = frozen: no ODE stepping, no TOD advance, no sensor-cache
     *               relaxation (the deterministic-capture setting).
     *    1/3600   = the default — thermal time runs at 1× world time.
     *    0.01     = a full simulated day in ~40 minutes of undilated world time.
     *  The console command `rs.Thermal.TimeMultiplier M` (M in simulated seconds
     *  per world second) is sugar for `rate = M / 3600`.
     *  IGNORED while an outside owner holds the clock (SetTimeSource): the owner's
     *  continuous span (or world seconds, per SetOwnerPhysicsClock) is the advance then,
     *  and rate 0 freezes nothing.
     *  `Config`: a project may override the START rate in DefaultGame.ini (a
     *  dataset generator starts frozen; see the UCLASS note). Runtime writes are unchanged. */
    UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Environment",
        meta = (ClampMin = "0.0"))
    float TimeOfDayRate_hours_per_sec = 1.0f / 3600.0f;

    /** The runtime writer of TimeOfDayRate_hours_per_sec (clamped to >= 0), and why the
     *  property is BlueprintReadOnly: a Blueprint write under an outside owner would be stored
     *  and silently ignored. Refused (an Error naming the owner, returns false) while one holds
     *  the clock. The console commands write the rate through here.
     *  @param HoursPerSecond  Simulated hours per world second; negative and NaN store 0 (frozen).
     *  @return true when the rate was set; false when an outside owner holds the clock. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Environment")
    bool SetTimeOfDayRate(float HoursPerSecond);

    // ADR-0038: the project's ONE `URsMeshSunTableLibrary` — the baked per-mesh sun-exposure
    // tables `ComputeActorSunPatternMean` reads in every build (Thermal/MeshSunTable.h).
    // `Config`: a project may move it in DefaultGame.ini
    // ([/Script/RealisticSensors.ThermalWorldSubsystem] MeshSunTableLibrary=/Game/...). Whatever
    // the path, the COOK must include it — nothing references it, so list its directory in
    // `[/Script/UnrealEd.ProjectPackagingSettings] +DirectoriesToAlwaysCook`, or a packaged build
    // has no tables and every static mesh drops out of its PatternMean (logged as Errors).
    /** The project's one mesh sun-table library: the baked per-mesh sun-exposure tables RS reads.
     *  Config (DefaultGame.ini) may move it. A packaged build must cook its directory
     *  (DirectoriesToAlwaysCook), or every static mesh drops out of its sun-pattern mean (Errors). */
    UPROPERTY(Config, EditAnywhere, Category = "Realistic Sensors|Thermal|Environment",
        meta = (AllowedClasses = "/Script/RealisticSensors.RsMeshSunTableLibrary"))
    FSoftObjectPath MeshSunTableLibrary = FSoftObjectPath(TEXT("/Game/RealisticSensors/RS_MeshSunTables.RS_MeshSunTables"));

    /** The project's own recipes for objects in use (a UThermalUseRecipes asset; RS ADR-0062), beside the plugin's Car and
     *  ElectricCar; one of the same name takes the plugin's place. Empty: the plugin's alone. Set it in DefaultGame.ini; it
     *  is one for the project, read from there and not from a world. A packaged build cooks it without being told. */
    UPROPERTY(Config, EditAnywhere, Category = "Realistic Sensors|Thermal|Environment",
        meta = (AllowedClasses = "/Script/RealisticSensors.ThermalUseRecipes"))
    FSoftObjectPath UseRecipes;

    /** A labelled vehicle that is seen to drive is warm by itself (RS ADR-0064): an object of a class a recipe stands for
     *  (FThermalUseRecipe::ForLabels; the plugin's Car for "Car") gets that recipe as an RS_ThermalUse= tag would give it.
     *  One that never drives stays as it is. A tag, a component placed by hand and set_thermal_use go before it, and
     *  RS_ThermalUse=off keeps one object out. Off: heat from use is for what is tagged alone. A change is taken at the next tick. */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Environment")
    bool bWarmLabelledVehicles = true;

    /** How long the engine of such a vehicle idles after it last moved, minutes of the thermal clock, before it goes off: a
     *  queue at a red light stays warm in front. A choice, not a measurement (RS ADR-0064). */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Environment", meta = (ClampMin = "0.0"))
    float LabelledVehicleIdle_min = 2.0f;

    //  ClampMin is 1.0, NOT 0.1, since ADR-0027 split this into `m · sin(elev)^(k-1)`. Below 1
    //  the exponent goes NEGATIVE and sin^(k-1) diverges as the sun reaches the horizon, while `m`
    //  does NOT fall with it for a curved body (a sphere's m is 0.25 at every elevation) — so a
    //  sphere's solar share would blow up at sunrise instead of going to zero. k >= 1 keeps the
    //  factor <= 1 and the product bounded. k = 1 is the geometric cosine-of-zenith law with no
    //  atmospheric correction at all, which is the physical floor anyway.
    /** Exponent k in the solar-elevation gain factor `max(0, sin(elev))^k`
     *  (M3.10.7 R12): the solar load on a sunlit object is scaled by this factor,
     *  where `sin(elev)` is the directional sun's height above the horizon
     *  (= the +Z component of the unit-toward-sun direction RS reads from the sun
     *  actor's transform). `k = 1` is the geometric `sin(elev)` (cosine-of-zenith)
     *  insolation; `k > 1` makes the gain fall off slightly faster near the horizon
     *  to crudely absorb the longer atmospheric path. Below the horizon (sin(elev) ≤ 0)
     *  the factor is 0 — no daytime solar warming at night. The level's sun-rig
     *  positions the sun from TimeOfDay_Hours; RS just reads where it points. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Environment",
        meta = (ClampMin = "1.0", ClampMax = "4.0"))
    float SolarElevationExponent = 1.1f;

    /** Solar-elevation gain factor for the *current* sun position: `max(0, sin(elev))^k`
     *  where `elev` is the directional source's height above the horizon and `k` is
     *  SolarElevationExponent. 1 at the zenith, 0 at or below the horizon, 0 if no
     *  directional source is registered.
     *
     *  THIS IS THE WHOLE SOLAR FACTOR OF A FACE-UP SHEET — the shape half `m = sin(elev)` times
     *  the atmospheric half `sin^(k-1)` (ADR-0027 decision 1 named those two). So it is the
     *  right factor for exactly the surfaces that ARE modelled as a face-up sheet and have no
     *  per-pixel geometry of their own, and its remaining callers are all of that kind:
     *    - STENCIL mode's per-pixel LUT (`RS::Thermal::PopulatePerPixelFromLUT`) — a flat sun mask of 1.0;
     *    - the `elevation_factor` field of `get_thermal_inputs` provenance, and the
     *      `SunDriver.Report` console command — reporting, not physics;
     *
     *  It is NOT what a level's solar share or a material pattern's gain uses any more. A level
     *  takes `m · GetSolarAtmosphericFactor()` with its own `m` (ADR-0027), and since 2026-09-20
     *  (M1 r2 finding F1) a material PATTERN takes `GetSolarAtmosphericFactor()` alone, because
     *  its per-pixel `saturate(N·Sun)` is the shape half already. Using this function in either
     *  place counts sin(elev) twice — which is the defect S14's amplitude checks now fence.
     *  @return The factor, 0..1; 0 at or below the horizon and when no directional source is
     *          registered. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Environment")
    float GetSolarElevationFactor() const;

    /**
     * The ATMOSPHERIC half of the solar factor: `max(0, sin(elev))^(k-1)` (ADR-0027 decision 1).
     *
     * ADR-0027 splits the old single `sin(elev)^k` into a SHAPE factor `m` (the key's own mean
     * incidence — a geometric quantity) and this one (the crude atmospheric-path correction the
     * exponent `k` was ever about). The solar share is then
     *   `DeltaSolar_C = SolarBulkGain_C · α · SunVis · m · sin(elev)^(k-1)`
     * and for a face-up plane, where `m == sin(elev)`, the product is EXACTLY the old
     * `sin(elev)^k` — which is why every (flat) golden scenario in
     * `ThermalEquilibriumGoldenTests.cpp` is unchanged by construction and that file was not
     * touched. `ThermalSolarShapeTests.cpp` fences the identity numerically.
     *
     * Ref: ADR-0027.
     *
     * @return The factor, 0..1; 0 at or below the horizon and when no directional source is
     *         registered.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Environment")
    float GetSolarAtmosphericFactor() const;

    /** GetSolarAtmosphericFactor for a sun that stood elsewhere (the past suns of RS ADR-0059).
     *  @param SinElev  The sine of the sun's height above the horizon.
     *  @return The factor, 0..1; 0 at or below the horizon. */
    float SolarAtmosphericFactorAt(float SinElev) const;

    /**
     * `m` for one LEVEL key — the mean incidence `E[saturate(N·Sun)]` over the surface that key
     * owns (ADR-0027 decision 2). The number the level's solar share is multiplied by, and the
     * same number the corresponding PATTERN push uses for that surface, so the pattern stays
     * zero-mean about the level (ADR-0026 §2 is the invariant).
     *
     * Per key kind:
     *   - `Landscape` — `ComputeLandscapeSunPatternMean` over the world's landscape bounds, with
     *     the sun-ward occlusion trace decided by the WORLD cvar
     *     `rs.Thermal.LandscapePatternMeanOcclusion` (default on), NEVER by a sensor's depth-map
     *     flag: the level is world state and may not depend on which sensor happens to render.
     *     The bounds come from this subsystem's own `FindLandscapeBounds`, so the level does not
     *     depend on a sensor having pushed first.
     *   - `Class` at `ClassId == 0` (the AMBIENT fallback key) — FLAT, `bOutMeasured=false`, BY
     *     DESIGN. See the DEBT in the .cpp: its members would be every untagged mesh in the world.
     *   - `Class` (tagged) / `Type` with a non-None `Key.Actor` — a MEMBER key (ADR-0027 2b): the
     *     ONE actor it names, via `ComputeActorSunPatternMean`: measured, or the isotropic 0.25 with
     *     `bOutMeasured=false` for an actor that cannot be (skeletal, no baked sun table). An actor
     *     that is not found (destroyed, streamed out, pinned ahead of its spawn) falls flat.
     *   - `Class` (tagged) / `Type` with `Key.Actor == NAME_None` — the POOLED key: flat,
     *     `bOutMeasured=false`. It is the level of what draws through the pooled MID: objects with
     *     no actor (a world packed by FastGeo), terrains, a bound actor's typed slots.
     *   - `ActorOverride` — the one actor the key names, as a member key's.
     *   - anything else, or no directional sun ⇒ flat `max(0, sin(elev))`, `bOutMeasured=false`.
     *
     * `bOutMeasured` false means the returned number is a FALLBACK, not a measurement — the
     * provenance reports it so a reader can tell the two apart.
     *
     * Ref: ADR-0027, ADR-0027 2b.
     *
     * @param Key           The level key.
     * @param bOutMeasured  Optional; set to whether the result was measured (false: a fallback).
     * @return `m`, a mean incidence in 0..1; 0 when no directional source is registered.
     */
    float ComputeLevelSolarShapeFactor(const FThermalLevelKey& Key,
                                       bool* bOutMeasured = nullptr) const;

    /**
     * Tell the world whether the actor of a member key could be measured just now. When that differs from what
     * the key's kept `m` was made from (the actor's mesh was swapped, its first instances were added), the kept
     * `m` is dropped and the next `ComputeLevelSolarShapeFactor` makes it afresh, so the level's share follows
     * the one its pattern subtracts. A changed mean alone drops nothing.
     *
     * @param Key        The member's level key.
     * @param Actor      The actor that was asked; a key that resolved to another actor is left alone.
     * @param bMeasured  What `ComputeActorSunPatternMean` reported for it.
     */
    void NoteActorMeasurability(const FThermalLevelKey& Key, const AActor& Actor, bool bMeasured) const;

    /**
     * Accumulated bounds of every Landscape-class actor in the world, false when there is none.
     * Found by CLASS NAME so this module keeps no Landscape-module dependency.
     *
     * MOVED here from `ThermalSensor.cpp`'s anonymous namespace (ADR-0027): the landscape LEVEL's
     * shape factor is world state and has to be computable with no sensor in the world at all, so
     * the scan cannot live in the sensor. `UThermalSensor` calls this one.
     *
     * @param OutBounds  Set to the union of the components' bounds of every actor whose class name
     *                   contains "Landscape" (colliding or not); left as it is with no world.
     * @return True when at least one such actor has valid bounds.
     */
    bool FindLandscapeBounds(FBox& OutBounds) const;

    /** Resolve the environment at a world location: the DefaultClimateProfile
     *  bedrock, then every bUnbound AWeatherEnvironmentVolume and every bounded
     *  one whose brush contains the point, applied in ascending Priority (higher
     *  overwrites). The returned FThermalEnvironment has AirTemperature_C already
     *  evaluated at TimeOfDay_Hours and SkyTemperature_C already RESOLVED from that
     *  air temperature, the humidity and the cloud cover (ADR-0030 — one resolve, at
     *  the end of composition). The thermal solver (and, M3.10.7 onward,
     *  the per-actor MIDs) read this — never the raw subsystem/sensor scalars.
     *  @param WorldLocation  The point to resolve, in world space (cm).
     *  @return The environment resolved at that point and the current hour. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Environment")
    FThermalEnvironment GetEnvironmentAt(const FVector& WorldLocation) const;

    /**
     * The same resolution AT AN ARBITRARY HOUR — `GetEnvironmentAt` is this with
     * `TimeOfDay_Hours`, and nothing else differs.
     *
     * The whole climate stack was already a pure function of the hour (it is threaded
     * through `EvaluateClimateAt` / `ApplyClimateProfileToEnvironment` as a parameter);
     * only the subsystem's entry point read the member. Split so ADR-0028's `T_d` seed can
     * sample 24 hours of the diurnal air curve WITHOUT moving the one clock. Mutate-and-
     * restore was the alternative and is refused: `SetTimeOfDayHours` broadcasts
     * `OnTimeOfDayChanged`, which re-aims the sun rig — a "read" that swings the sun 24
     * times and puts it back is not a read (contract §6, one clock, one writer).
     *
     * NOTE: `Hours` is NOT the whole world at that hour. The SUN does not move with it
     * (it is driven by the clock), so a caller that needs the hour's solar geometry asks
     * the sun driver's pure `ElevationDegAtHour` for it — which is what the seed does.
     *
     * @param WorldLocation  The point to resolve, in world space (cm).
     * @param Hours          The hour of the day to evaluate the climate at.
     * @return The resolved environment, as GetEnvironmentAt returns it.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Environment")
    FThermalEnvironment GetEnvironmentAtHour(const FVector& WorldLocation, float Hours) const;

    /** Blend two resolved environments at a soft edge (ADR-0018 slice 2b, Cond 1). Lerps the
     *  independent DRIVERS (air temp, the clear-sky temperature, sky openness, cloud cover,
     *  convection, the authored solar-gain ΔTs, humidity, precip intensity, the SKY's own
     *  precipitation (ADR-0030 decision 2b), wind); the non-lerpable
     *  PrecipitationType takes the dominant side (T≥0.5→B). Sides that disagree about
     *  `ClearSkyModel` blend their CLEAR-sky temperatures and report `Fixed` (ADR-0030).
     *  It deliberately does NOT RESOLVE the sky — that derived step happens ONCE at the end of
     *  GetEnvironmentAt on the fully-blended drivers, so the soft edge blends drivers and
     *  recomputes the derived field rather than lerping the collapsed product (the silent signed
     *  error Cond 1 guards against). T=0 → A, T=1 → B.
     *  @param A  The environment at T=0.
     *  @param B  The environment at T=1.
     *  @param T  The blend weight; clamped to [0,1].
     *  @return The blended environment, its sky not yet resolved. */
    static FThermalEnvironment LerpEnvironment(const FThermalEnvironment& A,
                                               const FThermalEnvironment& B, float T);

    /** Apply a climate profile's values at an hour onto an environment, as the bedrock and every
     *  volume do in GetEnvironmentAt (no overrides, no bands). For a caller with no subsystem that
     *  still needs the default profile's values (ADR-0048 decision 12: one set of defaults). The sky
     *  is not resolved: the caller runs RS::Thermal::ResolveSky on the result.
     *  @param Profile          The profile; never written.
     *  @param TimeOfDay_Hours  The hour its air-temperature cycle is sampled at.
     *  @param InOut            The environment its fields are written onto. */
    static void ApplyClimateProfile(const UThermalClimateProfile& Profile, float TimeOfDay_Hours,
                                    FThermalEnvironment& InOut);

    /** Derive the EMERGENT precipitation phase at a point (ADR-0018 slice 3, Cond 2/9/11) — a pure
     *  function of presence + composed air temp, the single place rain↔snow is decided:
     *    Intensity > 0  → Snow if AirTemp_C ≤ 0 °C (the freeze datum), else Rain;
     *    else           → Clear.
     *  Called ONCE at the end of GetEnvironmentAt on the fully-composed env, so it tracks whatever set
     *  the air temp (climate altitude, a dictating front, a soft-edge blend). It only sets the FALLING
     *  phase; authored lying-snow/frost surface conditions (ADR-0006) compose on top, untouched (Cond 11).
     *  Ref: 0 °C rain/snow transition (ICAO/WMO falling-precip phase; wet-bulb refinement deferred to v2).
     *  @param PrecipitationIntensity  Composed precipitation intensity, mm/h.
     *  @param AirTemperature_C        Composed air temperature, °C.
     *  @return Snow, Rain or Clear, as above. */
    static EPrecipitationType DerivePrecipitationPhase(float PrecipitationIntensity,
                                                       float AirTemperature_C);

    /**
     * Per-texel environment-field outputs for an AREA consumer (the landscape), packed into the
     * baked field texture (R19 / S09 slice-5; ADR-0017). The landscape can't be a registered
     * UThermalObjectComponent (it is one surface with weather that varies over it)
     * and the per-object evap solver never touches it. ADR-0017's bridge: each capture, bake
     * GetEnvironmentAt + this per-texel resolve onto a 2D world-XY texture the landscape material
     * samples by world position — ONE resolver (GetEnvironmentAt), no weather on the MPC, no HLSL
     * re-implementation of the volume priority/overlap rule. Computed via the SAME Lewis-analogy
     * producer the per-object solver uses, so the field cannot disagree with a point query.
     */
    struct FEnvFieldTexel
    {
        float WetTargetC = 0.0f;     // ABSOLUTE °C a fully-wet surface relaxes to (≈ wet-bulb); the
                                     // material lerps BaseTC→WetTargetC by Wetness (per-region-correct,
                                     // since C++ has no per-region dry T — only the material does)
        float SnowClampC = 0.0f;     // bulk-clamp T under snow (°C); valid only when bHasClamp
        bool  bHasClamp  = false;    // snow present → material applies min(T, SnowClampC)
        float Wetness    = 0.0f;     // 0..1 wet coverage (lerp weight + ε-boost / visual hook)
    };

    /** Resolve the per-texel env-field outputs for a single resolved environment. Reuses the
     *  solver's Lewis-analogy evap + snow-clamp. There is NO surface-temperature term and no
     *  solar input: a wet texel relaxes toward the wet-bulb target from AIR, and the snow clamp
     *  is air/phase driven. (A representative `T_surf = air + SolarSurfaceGain·sin^k` local was
     *  carried here until 2026-09-20 and was dead — see the NOTE at the definition, and
     *  `BakeMemoKey`, which excludes solar for that reason.) DEBT(thermal): the #76/R16
     *  per-region mini-solver is what would give this a real per-texel surface temperature.
     *  @param Env  A resolved environment (GetEnvironmentAt).
     *  @return For rain with intensity > 0: WetTargetC and Wetness (coverage = intensity / 5 mm/h,
     *          0..1). For snow with coverage (intensity / 2 mm/h) over 0.1: bHasClamp with
     *          SnowClampC 0 °C. Otherwise all zero (no wetness, no clamp). */
    FEnvFieldTexel ComputeEnvFieldTexel(const FThermalEnvironment& Env) const;

    /** The bake memo key (ADR-0018 slice 4, Cond 5): a coarse-bucketed FNV-1a hash over the fields
     *  `ComputeEnvFieldTexel` actually consumes (phase EXACT; intensity / air / humidity / convection /
     *  wind magnitude bucketed). Coarse buckets BOUND the distinct-key count so the heavy relaxation runs
     *  ~once per bucket (the RPC-timeout guard). The old bit-pack key omitted CONVECTION + WIND
     *  (which feed the wet-bulb W_env) → wrong reuse under a varying climate; now fixed. Solar is
     *  deliberately EXCLUDED — its only consumer (`T_surf_C`) is dead in v1 (wet-target is air-relative),
     *  so keying on it would needlessly explode the cache under a solar gradient. Static so the bake and
     *  the divergence probe (`rs.Thermal.ProbeBakeDivergence`) share ONE definition.
     *  @param Env  A resolved environment.
     *  @return The 32-bit key. */
    static uint32 BakeMemoKey(const FThermalEnvironment& Env);

    /** Bake the env field onto `RT` (a RTF_RGBA16f render target the landscape material samples):
     *  for each texel, GetEnvironmentAt at the texel's world XY (at SampleZ) → ComputeEnvFieldTexel
     *  → pack {R=WetTargetC (absolute °C), G=SnowClampC, B=Wetness, A=bHasClamp?1:0}.
     *  `MinXY`/`SizeXY` define the world rectangle the RT covers (the sensor pushes the same
     *  Min/Size to the MPC so the material's world→UV matches the bake exactly). CPU-computes the
     *  texels then uploads via RHIUpdateTexture2D on the render thread (FlushRenderingCommands so
     *  it lands before the capture samples it). ADR-0017. Cost: ~35 ms @128² when it runs (measured
     *  2026-11-06), not the ~1.4 ms of condition 2.
     *
     *  Z-CORRECTNESS: each texel queries GetEnvironmentAt at the texel's ACTUAL ground height
     *  (a downward ECC_Visibility trace from `TraceZTop` to `TraceZBottom`, cached per-texel since
     *  terrain is static), NOT a single representative Z — so a peak whose ground pokes ABOVE a
     *  bounded weather volume bakes DRY (ContainsPoint fails at the true height). `SampleZ` is the
     *  fallback for texels where the trace finds no ground.
     *
     *  SKIP-IF-UNCHANGED, PER TARGET: a call whose EnvFieldBakeSignature (the target's size, the
     *  rectangle, SampleZ, the trace span and every environment input) equals the one THIS target was
     *  last baked with does nothing, so targets baked alternately each skip. A signature counts as
     *  baked only once its upload landed, so a call whose target has no render-target resource is not
     *  remembered: it redoes the work on every call (under -nullrhi, every call). A target whose
     *  resource is re-created at the same size keeps its signature and is skipped until an input
     *  changes (testbed 2.1i). Tests: RealisticSensors.Thermal.EnvField.ChangedTargetRebakes,
     *  .NoResourceDoesNotSkip, .AlternatingTargetsSkip.
     *  @param RT            The target; null or zero-sized does nothing. Not touched when nothing
     *                       the field depends on changed since the last bake; with no render-target
     *                       resource the texels are computed and nothing is uploaded.
     *  @param MinXY         World XY (cm) of the rectangle's minimum corner.
     *  @param SizeXY        World size (cm) of the rectangle.
     *  @param SampleZ       Fallback query height (cm) for a texel the trace finds no ground under.
     *  @param TraceZTop     Start height (cm) of each texel's downward ground trace.
     *  @param TraceZBottom  End height (cm) of that trace. */
    void BakeEnvironmentField(UTextureRenderTarget2D* RT, const FVector2D& MinXY,
                              const FVector2D& SizeXY, float SampleZ,
                              float TraceZTop, float TraceZBottom) const;

    /** ADR-0017 condition-2 probe: run N×N GetEnvironmentAt over a square grid (ExtentCm, centred
     *  on the registered volumes / origin) to measure the per-texel env-field bake cost before
     *  building the bake out (Emissary reality-check; perf-cliff caution). Returns the
     *  grid centre used (caller times the call); accumulates internally (logged) to defeat
     *  dead-code elimination. Diagnostic only — not part of the bake. Backs rs.Thermal.ProbeBakeCost.
     *  @param N         Samples per side; <= 0 samples nothing, 1 samples one point at the
     *                   grid's minimum corner (the centre minus half ExtentCm on X and Y).
     *  @param ExtentCm  The grid's side length, cm.
     *  @return The grid centre: the mean location of the live registered volumes, else the
     *          origin. */
    FVector ProbeEnvironmentGrid(int32 N, float ExtentCm) const;

    // ADR-0048 decision 1: the runtime override state below is the only thing a runtime write changes;
    // nothing writes the DefaultClimateProfile asset or a placed volume's fields (set_weather once wrote
    // both in place, so in the editor an air pin outlived the PIE run that set it). The one writer from
    // outside is set_environment, through RS::Thermal::EnvFormat (Control/ThermalEnvFormat.h). Tests:
    // RealisticSensors.Thermal.EnvOverrides.AssetUnchangedAfterSet / .VolumeActorUnchangedAfterSet.

    /** The registered weather volumes that are still alive, in the order they registered.
     *  @return The volumes. */
    TArray<AWeatherEnvironmentVolume*> GetRegisteredEnvironmentVolumes() const;

    /** The volumes that contribute at a point, in the order GetEnvironmentAtHour applies them
     *  (ascending Priority; equal priorities in no fixed order, ADR-0048 "What would make it wrong"),
     *  each with its weight there. GetEnvironmentAtHour applies exactly this list, so a caller that
     *  reports the layers at a point (get_environment `at`) reports the ones that were applied.
     *  @param WorldLocation  The point, in world space (cm).
     *  @return Every registered volume whose spatial weight at the point is above 0. */
    TArray<FThermalContributingVolume> GetContributingVolumesAt(const FVector& WorldLocation) const;

    /** What a layer authors, as one value per format field (ADR-0048 decision 7, get_environment's
     *  `authored`): unset for a field the layer does not set. The world layer: the bedrock profile's
     *  fields (DefaultClimateProfile, or a default-constructed profile when there is none, decision
     *  12; a banded profile's base fields), its air only when the profile holds its air at every hour
     *  (bOverride_AirTemperature), and its wind as the profile resolves it (a WindActor's included). A
     *  volume: its profile's fields where no inherit flag covers them, then its authored bOverride_*
     *  fields; a field it does not set is unset, and its wind is a WORLD vector. Never written.
     *  @param Volume  The volume layer; nullptr for the world layer.
     *  @return The authored values. */
    FThermalEnvOverrides GetAuthoredEnvLayer(const AWeatherEnvironmentVolume* Volume) const;

    /** The world layer's runtime overrides (ADR-0048), applied with the bedrock profile.
     *  @return The world's override set; empty when none is set. */
    const FThermalEnvOverrides& GetWorldEnvOverrides() const { return WorldEnvOverrides; }

    /** A registered volume's runtime overrides (ADR-0048).
     *  @param Volume  The volume.
     *  @return Its override set; nullptr when it has none. */
    const FThermalEnvOverrides* FindVolumeEnvOverrides(const AWeatherEnvironmentVolume* Volume) const;

    /** Set runtime overrides on one layer (ADR-0048): every field Overrides sets replaces that layer's
     *  override, and the others are left as they are. Nothing authored is written.
     *  @param Volume     The volume layer, which must be registered; nullptr for the world layer.
     *  @param Overrides  The fields to set.
     *  @return False, with nothing set, when Volume is not registered. */
    bool MergeEnvOverrides(const AWeatherEnvironmentVolume* Volume, const FThermalEnvOverrides& Overrides);

    /** Clear one runtime override on one layer (ADR-0048), so that field resolves as authored again.
     *  @param Volume  The volume layer; nullptr for the world layer.
     *  @param Field   The field to clear.
     *  @return True when the field was set on that layer. */
    bool ClearEnvOverride(const AWeatherEnvironmentVolume* Volume, EThermalEnvOverrideField Field);

    /** Called by `AWeatherEnvironmentVolume::BeginPlay`.
     *  @param Volume  The volume; null, or one already registered, does nothing. */
    void RegisterEnvironmentVolume(AWeatherEnvironmentVolume* Volume);

    /** Called by `AWeatherEnvironmentVolume::EndPlay`. Drops the volume's runtime overrides
     *  (ADR-0048 decision 2), with one Log line naming it when it had any.
     *  @param Volume  The volume; null does nothing. */
    void UnregisterEnvironmentVolume(AWeatherEnvironmentVolume* Volume);

    /** Diagnostic: log the world's runtime overrides, every registered AWeatherEnvironmentVolume
     *  (name / ClimateProfile / bUnbound / Priority / world bounds / authored and runtime overrides)
     *  and, for each registered UThermalObjectComponent,
     *  the environment resolved at its location + which volume(s) contain that point. Backs the
     *  `rs.Thermal.DumpEnv` console command — use to debug "my env volume isn't taking effect". */
    void DumpEnvironmentDiagnostics() const;

    /** Static helper: get the `UThermalWorldSubsystem` for the world the supplied object belongs to.
     *  `WorldContextObject` can be any UObject in the world (an actor, the editor world, etc.).
     *  Returns null if the world or the subsystem isn't there. Reachable from Python as
     *  `unreal.ThermalWorldSubsystem.get(world)` — the editor utility `setup_stage.py` uses this
     *  because UE 5.7's `unreal.SubsystemBlueprintLibrary` isn't exposed to Python.
     *  @param WorldContextObject  Any object in the world.
     *  @return The world's thermal subsystem; null when there is no world or no subsystem. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal",
        meta = (WorldContext = "WorldContextObject", DisplayName = "Get Thermal World Subsystem"))
    static UThermalWorldSubsystem* Get(const UObject* WorldContextObject);

    /** Toggle `bSourceEnabled` on every registered held-temp (`bSkipDynamics`) source whose owner's
     *  ADR-0024 name (its `RS_Name` tag value, else its FName — `RS::Thermal::MakeActorKeyName`)
     *  matches `ActorName`, trimmed and case-insensitively; never the editor label. Triggers the
     *  M3.10.8 R11 warm-up or cool-down ramp toward the new target. Returns the number of
     *  components that matched. Backs the `rs.Thermal.SetSourceEnabled` console command.
     *  @param ActorName  The owner actor's name (RS_Name tag value, else its object name).
     *  @param bEnabled   true to switch the matched sources on, false to switch them off.
     *  @return The number of components matched (sources already in the asked state included);
     *          0 when none matched. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    int32 SetSourceEnabledByName(const FString& ActorName, bool bEnabled);

    /** Wipe stage-authored state off every actor in the world: per-actor thermal components,
     *  sensor components, occluder components, and (optionally) `RS_Thermal*` tags. Each flag is
     *  independent so callers can scrub one layer without disturbing the others (e.g., `test.py`
     *  re-attaching sensors via the runtime API will pass `bSensors=true` only, leaving the
     *  scene authoring alone).
     *  - `bThermalScene` → destroys every `UThermalObjectComponent`.
     *  - `bSensors`      → destroys every component implementing `ISensorInterface` (camera /
     *                       LiDAR / IMU / Thermal / DVS / etc. — anything the RS pipeline owns).
     *  - `bOccluders`    → destroys every `UThermalOccluderComponent`.
     *  - `bAlsoStripTags` → strips any `RS_Thermal*` tag from each touched owner so the next
     *                       `rescan_world()` doesn't re-synthesise from leftovers.
     *  `Skip` is matched case-insensitively against each actor's ADR-0024 name (its `RS_Name` tag
     *  value, else its FName — `RS::Thermal::MakeActorKeyName`), never its editor label (which a
     *  cooked build does not have) — matching actors are left untouched on every layer. Use for
     *  persistent fixtures (the env volume, the auto-recording BP). An entry that keeps no actor
     *  logs a Warning naming it. Exempt WITHOUT a keep-list entry: an actor carrying a
     *  `URsSunDriverComponent` (the sun rig, every layer) and every DIRECTIONAL
     *  `UThermalObjectComponent` (the sun, scene layer). Nothing else is exempt by class — an
     *  `AWeatherEnvironmentVolume` is swept like any other actor. The actors and their meshes
     *  always stay; only the authoring is destroyed. Returns the total count of components destroyed.
     *  (M3.10.x stage harness — generalised from #87's thermal-only ClearAllThermalAuthoring.)
     *  @param bThermalScene   Destroy thermal object components (directional ones are kept) and use components.
     *  @param bSensors        Destroy sensor components.
     *  @param bOccluders      Destroy thermal occluder components, every one on each actor.
     *  @param bAlsoStripTags  Also remove the `RS_Thermal*` tags of every actor not skipped (keep-list
     *                         and sun-rig actors keep theirs).
     *  @param Skip            Names of actors to leave untouched (case-insensitive).
     *  @return The number of components destroyed; 0 when there is no world. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    int32 ClearAllStageAuthoring(bool bThermalScene, bool bSensors, bool bOccluders, bool bAlsoStripTags, const TArray<FString>& Skip);

    /** Apply a single `RS_ThermalSource=`/`RS_ThermalDynamic=`/`RS_ThermalPhysics=` tag string
     *  directly to a `UThermalObjectComponent`, using the same parser as `RescanWorldForThermalTags`.
     *  Used by the editor utility (`setup_stage.py`) so the manual-component authoring path and the
     *  runtime tag-synth path share one parser implementation — no drift if the tag grammar grows.
     *  TagString itself is parsed; the owner's own tags are neither read nor changed (they were, and
     *  an owner's own thermal tag won over TagString until testbed 2.1i). (M3.10.x stage harness.)
     *  @param TagString  One tag, e.g. "RS_ThermalDynamic=15,3600,eps=0.93".
     *  @param Component  The component to configure; it must have an owner actor (an
     *                    ADirectionalLight owner makes a source directional, as at runtime).
     *  @return true when TagString parsed and was applied; false when Component is null or has no
     *          owner, or TagString is not a thermal-object tag or has no temperature (a Warning), or
     *          its temperature or heat generation is not a finite float ("inf", "nan", "1e39": an
     *          Error). On false nothing changes. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    bool ApplyThermalTagToComponent(const FString& TagString, UThermalObjectComponent* Component) const;

    // ========================================================================
    // Component registration
    // ========================================================================

    /** Called by `UThermalObjectComponent::OnRegister`.
     *  @param Component  The component; null, or one already registered, does nothing. After a
     *                    registration every world sensor whose RescanPolicy is Subsystem is
     *                    told to rescan the owning actor, and the actor is offered to actor
     *                    tracking (USensorWorldSubsystem::DispatchActorRescan). */
    void RegisterThermalObject(UThermalObjectComponent* Component);

    /** Called by `UThermalObjectComponent::OnUnregister`.
     *  @param Component  The component; null does nothing. Entries of destroyed components go
     *                    with it. Only when something was removed is the owning actor
     *                    dispatched as RegisterThermalObject says. */
    void UnregisterThermalObject(UThermalObjectComponent* Component);

    /** Called by `UThermalUseComponent::OnRegister` (heat from use, RS ADR-0061).
     *  @param Component  The component; null, or one already registered, does nothing. */
    void RegisterThermalUse(UThermalUseComponent* Component);

    /** Called by `UThermalUseComponent::OnUnregister`.
     *  @param Component  The component; null does nothing. */
    void UnregisterThermalUse(UThermalUseComponent* Component);

    /** The objects in use of this world.
     *  @return The registered use components, in registration order; an entry may be stale. */
    const TArray<TWeakObjectPtr<UThermalUseComponent>>& GetThermalUses() const { return ThermalUses; }

    /** Leave a print: the warmth of something that touched an actor (RS ADR-0063). From now on the thermal picture shows it, in
     *  material mode; it blurs and fades on the thermal clock as the material makes it, and goes by itself. A picture it has
     *  the shape of is waited for here (RS::Thermal::Pictures::WaitFor).
     *  @param Actor   What was touched.
     *  @param Print   The touch.
     *  @param Result  Its number, the material it was worked out for, its fade, and whether it is kept: one that is too faint to
     *                 see is not. Where it was refused, what stood in the way.
     *  @param Error   Why it was refused, in words; empty otherwise.
     *  @return False when it was refused: something of it makes no sense, or there is nothing to touch. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    bool AddThermalPrint(AActor* Actor, const FThermalPrint& Print, FThermalPrintResult& Result, FString& Error);

    /** Take prints away.
     *  @param Actor  Those of this actor; null: of every one.
     *  @param Id     The one with this number; 0: all.
     *  @return How many went. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    int32 ClearThermalPrints(AActor* Actor = nullptr, int32 Id = 0);

    /** Where recipes for objects in use are kept (RS ADR-0062).
     *  @return The project's own asset (UseRecipes), where there is one, then the plugin's. */
    static TArray<FSoftObjectPath> UseRecipePaths();

    /** The assets with the recipes, loaded now if they are not. One that does not load is one Error.
     *  @return The project's own, then the plugin's; those that load. */
    static TArray<UThermalUseRecipes*> LoadUseRecipes();

    /** A recipe by its name, the project's before the plugin's.
     *  @param Assets  What LoadUseRecipes gave.
     *  @param Name    The name; upper and lower case are the same.
     *  @return The recipe, or null. Not to be kept: an edit of its asset moves it. */
    static const FThermalUseRecipe* FindUseRecipe(TConstArrayView<UThermalUseRecipes*> Assets, FName Name);

    /** The recipe that stands for a label, the project's before the plugin's (RS ADR-0064). One whose name an asset before it has too
     *  is not asked: that one replaces it, with its labels.
     *  @param Assets  What LoadUseRecipes gave.
     *  @param Label   The class name; upper and lower case are the same.
     *  @return The recipe's name, or none. */
    static FName FindUseRecipeForLabel(TConstArrayView<UThermalUseRecipes*> Assets, const FString& Label);

    /** The world labelled its meshes again, or reads its labels another way: which of them are vehicles is read again at the next tick. */
    void ReadLabelsAgain() { bReadAllLabels = true; }

    /** @return How many labelled vehicles are watched and have not driven yet. */
    int32 NumWatchedVehicles() const { return WatchedVehicles.Num(); }
    /** @return How many actors wait for their label to be read at the next tick; every actor may wait besides (ReadLabelsAgain). */
    int32 NumLabelsToRead() const { return LabelsToRead.Num(); }

    /** The recipes there are.
     *  @return Their names, each once: the plugin's first. */
    static TArray<FName> UseRecipeNames();

private:
    /**
     * After a thermal-component lifecycle event (or tag re-parse on an existing
     * component), tell the sensor world subsystem to dispatch `RescanActor` for
     * the owning actor. Implements Gap D from ADR-0005 — sensors with stale
     * scans of the now-mutated actor refresh their per-actor MID / stencil
     * bindings on the next call (synchronous; no per-capture polling).
     *
     * Goes through `USensorWorldSubsystem::DispatchActorRescan` (not
     * `NotifyActorMutated`) on purpose: the registry update is *our* event —
     * we don't want the synth phase to re-walk tags and resurrect a component
     * we just removed.
     */
    void NotifyOwnerMutated(UThermalObjectComponent* Component) const;

    // See SetOwnerPhysicsClock. Private so every RUNTIME write goes through the setter (its log
    // line, and its mid-session Warning).
    // `Config`: the START value — a project may set it in DefaultGame.ini
    // ([/Script/RealisticSensors.ThermalWorldSubsystem], the NOTE precedent above the class).
    // NOTE: the ini spelling is the ENUM NAME (`OwnerPhysicsClock=WorldSeconds`); the console and
    // JSON spelling is `world_seconds` (OwnerPhysicsClockName). Two spellings, one per medium: the
    // ini is read by UE's reflection, which knows only the enum names.
    // NOTE: under an outside owner in WorldSeconds, thermal time accrues from the FIRST tick, so
    // a project's "every map starts FROZEN" (TimeOfDayRate_hours_per_sec=0) does not hold there: RS's
    // rate is ignored under an owner in either mode, and in WorldSeconds a frozen owner day does
    // not freeze physics either.
    /** What thermal physics advances by while an outside owner holds the time of day (default
     *  FollowOwner). Write it with SetOwnerPhysicsClock; a start value may be set in
     *  DefaultGame.ini, spelled as the enum name (OwnerPhysicsClock=WorldSeconds). */
    UPROPERTY(Config)
    EThermalOwnerPhysicsClock OwnerPhysicsClock = DefaultOwnerPhysicsClock;

public:

    /** Read-only registry view. Includes all live components.
     *  @return The registered components, in registration order; an entry may be stale (its
     *          component destroyed) until it is pruned. */
    const TArray<TWeakObjectPtr<UThermalObjectComponent>>& GetRegistry() const
    {
        return RegisteredComponents;
    }

    // ========================================================================
    // Tag synthesis (Phase A)
    // ========================================================================

    /**
     * Walk every actor in the world and synthesize a `UThermalObjectComponent`
     * for any actor carrying an `RS_ThermalSource=` or `RS_ThermalDynamic=`
     * tag (and not already having one). Idempotent.
     *
     * Tag forms:
     *   RS_ThermalSource=<C>[,<W>[,Sun]]      - fixed-temp source/sink (bSkipDynamics);
     *                                           ",Sun" (or an ADirectionalLight owner) -> Directional
     *   RS_ThermalDynamic=<C>[,<tau_s|fast|medium|slow>]
     *                                         - Tier-1 relaxation receiver (the default dynamic mode);
     *                                           2nd arg = thermal-inertia preset word or tau in seconds
     *   RS_ThermalPhysics=<C>[,<W>[,<vol_capacity_J/m3K>]]
     *                                         - Tier-2 resistance-network ODE receiver (opt-in)
     * Any form may carry trailing comma-separated `key=value` overrides, in any order, after the
     * positional args:  `eps=`/`emis=` (Emissivity 0..1), `alpha=`/`absorp=` (SolarAbsorptivity
     * 0..1), `svf=` (SkyViewFactorOverride 0..1) — M3.10.7; and `warmup=`/`cooldown=` (source ramp
     * τs in seconds, ≥0) + `enabled=` (true|false|1|0|yes|no|on|off — initial bSourceEnabled state)
     * — M3.10.8 R11. e.g. `RS_ThermalDynamic=15,3600,alpha=0.92,eps=0.93,svf=1.0` or
     * `RS_ThermalSource=800,0,warmup=30,cooldown=300,enabled=false`. Keys not present keep the
     * component's current value. (Lets a Python-tagged stage set per-object material/dynamics
     * props without hand-placed components — the #81 showcase rungs rely on this.)
     * Shape for tag-synthesised non-directional objects = MeshBounds (so the
     * area/heat-capacity model uses the actor's geometry).
     *
     * `RS_ThermalUse=<recipe>[,engine=on|off][,speed=<km/h>][,parked=<minutes>][,rise=<factor>]
     * [,front=+x|-x|+y|-y]` makes a `UThermalUseComponent` (heat from use, RS ADR-0061); the recipe is Car, ElectricCar or
     * one of the project's own (UseRecipes). A name nobody knows or a bad part is an Error and
     * nothing of the tag is applied. The same text again leaves the component as it is; a changed one starts it over;
     * a tag taken off takes the component it made with it. `RS_ThermalUse=off` keeps a labelled vehicle from getting one by
     * itself, takes it from one that has it, and silences one made by hand while the tag is there (RS ADR-0064). The labels are
     * read again too, at the next tick.
     *
     * Called automatically at world begin-play; an actor that comes later, spawned or with a
     * streamed level, is read by ReadLateActorTags. Can be re-invoked after
     * external tag mutation (e.g. `set_actor_tags` from Python).
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    void RescanWorldForThermalTags();

    /** Single-actor variant of the above. Synthesizes / updates the actor's
     *  components to match its current tags; returns true only when this call
     *  applied a tag, so an actor with a hand-placed thermal component but no
     *  thermal, occluder or weather tag returns false.
     *  @param Actor  The actor whose tags to read; null returns false.
     *  @return True when a thermal object, occluder or weather tag was applied to a component by
     *          this call. */
    bool RescanActorForThermalTags(AActor* Actor);

    /** Read the tags of the actors that came since the last call while the world plays: spawned, or
     *  with a level that was streamed in. The world's recorder calls it before every capture and at
     *  every tick start (USensorWorldSubsystem::DispatchPendingRescans), so a car spawned in one
     *  tick is warm in the next picture. Each actor is read once, after it has begun play; one that
     *  RescanActorForThermalTags read meanwhile is not read again. A component the actor has
     *  already is left as it is: its Blueprint made it, or its level was here before. */
    void ReadLateActorTags();


    // ========================================================================
    // Sun resolution
    // ========================================================================

    /** Returns the currently-active directional ("sun") source, or nullptr if
     *  none is registered. While an outside owner holds the clock and its `GetSun()`
     *  is registered, that is the sun. Otherwise, if multiple are registered, returns
     *  the first registered.
     *  @return The sun; nullptr when no directional source is registered. */
    UThermalObjectComponent* FindDirectionalSource() const;

private:
    // Private since testbed 2.1e (1.1 decision #4): called only inside this class and by tests (the friends at the top of the class).
    /** The world's enabled `URsSunDriverComponent`, or null. `FindDirectionalSource` above
     *  answers "where is the sun NOW" (it reads a transform); this answers "where would the
     *  sun be at hour h", which only the driver's arc knows — `ElevationDegAtHour` /
     *  `RotationAtHour` are pure. The ONE consumer is ADR-0028's 24-hour `T_d` seed. */
    const class URsSunDriverComponent* FindSunDriver() const;
public:

    // ========================================================================
    // CPU-to-GPU bridge (called per capture by `UThermalSensor`)
    // ========================================================================

    /**
     * Push current scene-level thermal state into the supplied
     * MaterialParameterCollection. Phase A scope:
     *   Sun_Direction_Toward (Vector4) - xyz unit toward sun, w 1=valid 0=none
     *   Sun_Temperature_K    (Scalar)
     *   Sun_Visibility       (Scalar)  - the sun's SourceVisibility clamped to 0..1, 0 with no
     *                                    sun; nothing in RS sets SourceVisibility below 1
     *
     * The sun is genuinely scene-global, so it stays in the MPC. Everything
     * spatially-varying (air temperature, sky temperature, solar gain, sky-view
     * factor) is resolved per-actor via `GetEnvironmentAt()` and pushed to
     * per-actor MID scalars by `UThermalSensor` — not here.
     *
     * @param MPC  The collection; its instance in this world receives the three values (all
     *             zeros with no directional source). Null, no world or no instance does nothing.
     */
    void PushSceneThermalScalars(UMaterialParameterCollection* MPC) const;

    /**
     * Mean of the landscape material's sun pattern `saturate(N.Sun) * ShadowVis` over the ACTUAL
     * terrain surface — the number `Land_PatternMean` must carry for the pattern to be zero-mean
     * about the landscape's LEVEL over RELIEF, not merely over a flat plane
     * (surface-state contract section 12 item 1). Traces an N x N grid of downward rays over
     * `LandscapeBounds` XY (texel centres), keeps each texel's landscape face normal and hit
     * point, and returns `mean over hit texels of max(0, dot(n, SunDirToward)) * V`.
     *
     * A texel whose ray meets something OTHER than the landscape first is DROPPED — it is terrain
     * the camera cannot see anyway, and the mean is subtracted from a pattern only the landscape
     * material draws. The ray therefore starts above the tallest BLOCKING geometry in the world,
     * not merely above the terrain: starting inside a tall occluder made its footprint read as
     * clean-but-shadowed terrain and biased the mean low (see the .cpp; S14's 24 m wall). Pawns
     * and physics bodies are excluded from that top and it is banded to 10 m, both so a mover
     * cannot rebuild the cache every capture — the .cpp says what that gives up. The count is in
     * the cache-build log line as `dropped_under_occluder`.
     *
     * `SunDirToward` is the unit vector TOWARD the sun — the same one the MPC's
     * `Sun_Direction_Toward` carries (`PushSceneThermalScalars`).
     *
     * `bWithSunOcclusion` is the CALLER's statement that the material's `ShadowVis` is a real
     * per-pixel factor and not the constant 1 — i.e. the sensor's `bThermalUsesSunShadowDepthMap`.
     * True => V is a sun-ward trace per texel over `SunShadowReach` — the SAME distance the depth
     * capture sees up-sun, so the two agree about what casts (0 blocked, 1 lit); false => V is 1 and the mean is
     * the unshadowed `E[saturate(N.Sun)]`. Pushing the unshadowed mean while the sensor renders
     * shadows leaves the terrain `Land_SolarGain_C * (shadowed fraction) * (mean lit value)` below
     * its level, which is the defect this argument exists to remove.
     *
     * Both traces are CACHED: the normals on (Bounds, N, trace top) because terrain is static —
     * the trace TOP tracks the tallest blocking geometry BANDED TO 10 m, so a new or grown
     * occluder invalidates them but a nudge within its band does not — and the sun-ward
     * visibility is additionally keyed on the sun DIRECTION, QUANTIZED to 0.1 deg of sun
     * movement, so a jitter in the pushed direction cannot restart the trace storm. The mean itself is recomputed
     * on every call — N^2 multiply-adds, negligible.
     * No texel hits a landscape => returns the FLAT form `max(0, SunDirToward.Z)` = sin(elevation),
     * warning ONCE per cache build.
     *
     * `rs.Thermal.LandscapePatternMeanOcclusion 0` forces the unshadowed mean regardless of
     * `bWithSunOcclusion` — the probe S14's shadow referee flips to state the bug in RED.
     *
     * TWO consumers since ADR-0027, and they pass `bWithSunOcclusion` differently ON PURPOSE:
     * `UThermalSensor` passes its own `bThermalUsesSunShadowDepthMap` (its PATTERN must match what
     * it renders), while `ComputeLevelSolarShapeFactor` always passes true and lets the world cvar
     * decide (the LEVEL is world state and may not depend on which sensor renders). Where they
     * disagree the sensor's terrain pixels sit above its level — see the NOTE at the top of the
     * .cpp body.
     *
     * COST at the default N, so the number is at the knob and not only in a plan: the downward
     * normal trace runs ONCE per (bounds, N, trace top) — 128^2 = 16 384 complex line traces — and
     * the sun-ward occlusion pass is another ~16 384 simple traces PER RECOMPUTE. Measured off the
     * `[PatternMean] sun-ward occlusion pass` log line, 2026-09-01, Threadripper 5995WX:
     * 8.9 ms on S14 (16 380 traces) and 17-21 ms on S09 (16 164 traces, real relief). The pass is
     * linear in texels, so 256 costs 4x that. 128 puts 70 cm texels on S14's 89.6 m landscape.
     * NOTE: 256 WAS tried, against S14's +0.144 C GREEN residual, and bought nothing — the CPU
     * shadowed fraction moved 0.05397 -> 0.05400 while the pixels measured 0.0509 — so it was
     * reverted. That gap was neither quantization NOR the PCF penumbra, which is what this NOTE
     * asserted before without evidence: it was the wall's FOOTPRINT, counted as shadowed terrain
     * because the down-trace started INSIDE the 24 m hull. Fixed at source in the .cpp, and the
     * 84 footprint texels are the measured difference between 884/16 380 shadowed before and
     * 800/16 296 after. The CPU fraction is now 0.04909 against the pixels' 0.0509 and the GREEN
     * residual is -0.012 C (was +0.144). What is LEFT at 128 is small and signed the OTHER way:
     * the strip quantizes to about -0.002 in f, and the 3x3-PCF penumbra enters the pixel mean at
     * half weight along the shadow edge. Do not spend N on that remainder.
     *
     * @param LandscapeBounds    The terrain's world bounds; an invalid box, or one with no XY
     *                           extent, returns the flat form.
     * @param SunDirToward       The direction toward the sun; normalized before use.
     * @param bWithSunOcclusion  Whether to apply the sun-ward occlusion term, as above.
     * @param N                  Texels per side of the grid; <= 0 returns the flat form.
     * @return The mean, 0..1; on any fallback the flat form, max(0, Z) of the normalized sun
     *         direction.
     */
    float ComputeLandscapeSunPatternMean(const FBox& LandscapeBounds, const FVector& SunDirToward,
                                         bool bWithSunOcclusion, int32 N = 128) const;

    /** Whether the LAST `ComputeLandscapeSunPatternMean` call actually applied the sun-ward
     *  occlusion term (asked for, cvar on, and the sun above the horizon) — for the caller's
     *  push log, so a stage log says which of the two means it pushed.
     *  @return True when that call applied it; false before any call. */
    bool DidLastPatternMeanUseOcclusion() const { return bLastPatternMeanUsedOcclusion; }

    /** Fraction of the landscape grid's hit texels the LAST `ComputeLandscapeSunPatternMean` call
     *  found in shadow (0 when the occlusion term was not applied).
     *  @return The fraction, 0..1. */
    float GetLastPatternMeanShadowedFraction() const { return LastPatternMeanShadowedFraction; }

    /**
     * The per-MESH twin of `ComputeLandscapeSunPatternMean`: the
     * AREA-WEIGHTED mean of `saturate(dot(N, SunDirToward))` over `Actor`'s rendered static-mesh
     * surface. This is the number a per-actor MID pushes as `PatternMean`, so that its sun pattern
     *   `alpha_s * SolarGain_C * SunVis * (saturate(N.Sun)*ShadowVis - PatternMean)`
     * is ZERO-MEAN about the level the solver evolved (contract §3 item 2;
     * `Shaders/Private/ThermalSurfacePattern.ush` DEBT 1). Push the wrong mean and the surface
     * renders `alpha_s * SolarGain_C * (true mean - pushed mean)` away from its own solved state:
     * the S09 pond, a horizontal plane whose true mean is sin(elev) = 0.934, sat +3.8 °C above its
     * solved 18.93 on the isotropic 0.25 alone.
     *
     * `SunDirToward` is the unit vector TOWARD the sun — the same one the MPC's
     * `Sun_Direction_Toward` carries, and the same one the landscape mean above takes.
     *
     * THREE definitional points, none of them bugs — they are what "the mean" means here:
     *   1. ShadowVis is taken as 1. A mesh under a cast shadow then reads BELOW its level by
     *      `GainC*PatternMean`, which is the ush's stated convention ("a cast shadow is the
     *      coldest deviation"). The landscape mean carries a measured shadow term because it is
     *      an AREA the sensor's depth map covers wholesale; a mesh has no such per-actor grid.
     *   2. The mean is over the WHOLE render surface, including faces no camera ever sees. A
     *      closed slab (a thin box) therefore has a bottom face at `sat = 0` and its top renders
     *      `level + alpha*G*(s - s/2)` — the contract-correct answer for a body whose LEVEL is an
     *      area mean over both faces. A single-sided plane (`/Engine/BasicShapes/Plane`) has only
     *      up-facing triangles, so its mean is sin(elev) and it renders its level exactly. Author
     *      water and ground-contact surfaces as PLANES, not slabs.
     *   3. FACE normals, not vertex normals: the face normal is what a flat plane or cube actually
     *      renders with, and its cross product supplies the triangle AREA for free. A smooth-shaded
     *      sphere is unaffected (its faces and vertices average to the same 0.25).
     *
     * WHAT IS IN THE SURFACE. Every VISIBLE `UStaticMeshComponent` carrying a mesh, at every
     * transform it RENDERS at: its own for a plain component, and one per INSTANCE for an
     * ISM/HISM (`GetInstanceTransform(i, world)`) — an instanced component renders nothing at its
     * component transform, and M1's scene is instanced foliage nearly throughout. A component
     * failing `IsVisible()` is skipped, mirroring the thermal resolve walk's own test. A MIRRORED
     * component (negative-determinant world transform) keeps an OUTWARD normal: the bake negates
     * a reversed-winding cross product, and the runtime fold applies the cofactor of the scale
     * with the same determinant sign, so baked and direct agree (zero scale axes included). A
     * component whose mesh is a GENERATED sub-object (not a package's asset: a landscape's Nanite
     * mesh, an HLOD instancing mesh) is skipped by design in every build, logged once at Log and
     * not counted as unmeasured (`RS::Thermal::MeshSun::IsGeneratedSubObjectMesh`).
     *
     * WHERE THE NORMALS COME FROM (ADR-0038) — no triangle is read here, in any build. Each mesh
     * ASSET has a BAKED table in its LOCAL frame (`RS::Thermal::MeshSun`, Thermal/MeshSunTable.h):
     * occupied octahedral bins of (area-weighted mean normal, summed area), stored in the project's
     * `URsMeshSunTableLibrary` (`MeshSunTableLibrary` above). The actor's WORLD table is those
     * bins folded under each component's (or instance's) world transform —
     * `normal' = normalize(M^-T n)`, `area' = area·|det M|·|M^-T n|` (`FoldTransformed`). Exact
     * per bin for rotation, uniform scale and mirroring; under NON-uniform scale the direction is
     * exact and a multi-direction bin's area is approximated (measured: MeshSunTableParity test,
     * ADR-0038 Consequences). A library table is used only when FRESH: its LOD0 index/vertex
     * counts and bounds match the live mesh (checked in EVERY build, packaged included) and, in an
     * editor build, its derived-data-key hash matches the one recomputed at every lookup. An
     * EDITOR build (editor, PIE, editor-binary -game) bakes a missing or STALE table in memory on
     * demand, never saving it. A PACKAGED build cannot bake: missing or stale is unmeasured.
     *
     * FALLBACKS — never silent. `bOutMeasured` is set false and
     * `RS::Thermal::IsotropicPatternMean` returned whenever nothing measurable exists: a null
     * actor, or no visible `UStaticMeshComponent` with a mesh (an ISM with zero instances counts
     * as none), or every such component's mesh UNMEASURED. A mesh is unmeasured when it has no
     * usable table: packaged with none baked or a stale one (an ERROR, once per mesh per world,
     * naming it and the bake command) or an editor build whose builder cannot read its LOD0 (a
     * Warning). THAT mesh
     * drops out of the surface, the rest of the actor is still measured, and
     * `GetPatternMeanUnmeasuredMeshCount()` counts it — every thermal frame's metadata carries
     * that as `thermal_stats.pattern_mean_unmeasured_meshes`, so the data says so.
     * A skeletal-mesh component is never measured and is logged ONCE per actor at Log, in both
     * shapes: skeletal-ONLY (`bMeasured=false`, 0.25 kept) and MIXED — a static+skeletal actor
     * returns `bMeasured=true` for a mean over its static geometry ALONE, with the skeletal part
     * absent from it. A body is near-isotropic, and its reference pose is a later refinement.
     *
     * COST: the world table is built ONCE per actor and cached, keyed on the component set, each
     * mesh's table identity, and each component's world rotation and scale — and each ISM
     * instance's — so a rotated or rescaled mesh rebuilds and a moved one does not. A build folds
     * <= 1024 baked bins per transform, not the mesh's triangles. An INSTANCED component's build
     * folds at most 4,000,000 bins (instances x the mesh's bins) per component; beyond that the
     * instances are strided uniformly and the mean becomes an approximation over the sampled
     * subset, logged once per component. The signature walk that runs on EVERY call hashes at most
     * 2,048 instances per component (a coarser stride than the fold's when needed): on M1 that is
     * 3.3 ms per full pass over the foliage, not the 10.6 ms the fold stride would cost (ADR-0038).
     * Per call it is at most 1024 dots — one per occupied
     * octahedral bin of the world table — which is why this is affordable per actor per capture.
     *
     * `OutTotalArea_cm2` receives the table's summed face area (0 on any fallback). It is the
     * WEIGHT a shared key's area-weighted member mean needs (ADR-0027 decision 2) — exposed off
     * the cached table rather than recomputed, so the weight and the mean can never come from two
     * different walks of the geometry.
     *
     * @param Actor             The actor; null is the isotropic fallback.
     * @param SunDirToward      The direction toward the sun; normalized before use.
     * @param bOutMeasured      Optional; set to false on every fallback, true otherwise.
     * @param OutTotalArea_cm2  Optional; as above.
     * @return The area-weighted mean incidence, 0..1; RS::Thermal::IsotropicPatternMean (0.25) on
     *         a fallback.
     */
    float ComputeActorSunPatternMean(const AActor* Actor, const FVector& SunDirToward,
                                     bool* bOutMeasured = nullptr,
                                     float* OutTotalArea_cm2 = nullptr) const;

    /** NOTE: what `ComputeActorSunPatternMean` has cost since the last call to
     *  this — wall ms, calls, and table (re)builds — then zeroed. The thermal stage report reads it
     *  once per capture; the MeshPatternMean / SolarShape automation tests read it as their fence. */
    struct FPatternMeanCost
    {
        double WallMs = 0.0;
        int32  Calls = 0;
        int32  Rebuilds = 0;
        /** Signature parts made again the slow way: a mesh's path and resolve, or an instanced component's sampled
         *  poses (FMeshSigPart, FInstanceSigPart). 0 for an actor that did not change. */
        int32  SigPartsMade = 0;
    };
    /** A stretch of `ComputeActorSunPatternMean` calls in which no static mesh is renamed, moved to another outer or
     *  rebuilt, such as one capture's push of per-actor scalars: inside it each mesh's kept signature part
     *  (`FMeshSigPart`) is checked once, not once per call. What it leaves out is only that check; everything else a
     *  signature reads (the component set, visibility, poses, instances) is read at every call, as outside. */
    struct FPatternMeanBatch
    {
        /** Open a batch on the subsystem.
         *  @param InSubsys  The subsystem whose calls it covers (null: the scope does nothing). */
        explicit FPatternMeanBatch(const UThermalWorldSubsystem* InSubsys) : Subsys(InSubsys)
        {
            if (Subsys) { ++Subsys->PatternMeanEpoch; ++Subsys->PatternMeanBatchDepth; }
        }
        ~FPatternMeanBatch()
        {
            if (Subsys && --Subsys->PatternMeanBatchDepth == 0) { Subsys->BatchActorSignatures.Reset(); }
        }
        FPatternMeanBatch(const FPatternMeanBatch&) = delete;
        FPatternMeanBatch& operator=(const FPatternMeanBatch&) = delete;
    private:
        const UThermalWorldSubsystem* Subsys;
    };

    /** Inside a `FPatternMeanBatch`: make the actors' table signatures at once, on several threads, for the
     *  `ComputeActorSunPatternMean` calls of the batch to take instead of making each its own. An actor whose
     *  signature needs a kept part made first (a mesh or instance set met for the first time, or changed) is left to
     *  its call, which makes it as before. Outside a batch it does nothing. Its time counts in the calls' wall ms.
     *  @param Actors  The actors the batch will measure (null entries are skipped). */
    void PrepareActorSignatures(TConstArrayView<const AActor*> Actors) const;

    /** Read the cost the NOTE above describes and zero it.
     *  @return Wall ms, calls and table (re)builds since the last call. */
    FPatternMeanCost ConsumePatternMeanCost() const
    {
        const FPatternMeanCost Out = PatternMeanCost;
        PatternMeanCost = FPatternMeanCost();
        return Out;
    }

    /** ADR-0038: how many distinct static-mesh ASSETS `ComputeActorSunPatternMean` has excluded
     *  from a mean in this world so far because they had no usable sun-exposure table (packaged
     *  with none baked; editor with an unreadable LOD0). Monotone over the world's life; each
     *  thermal frame's metadata carries it as `thermal_stats.pattern_mean_unmeasured_meshes`.
     *  0 is the only healthy value.
     *  @return The number of distinct mesh assets excluded so far. */
    int32 GetPatternMeanUnmeasuredMeshCount() const { return UnmeasuredPatternMeanMeshes.Num(); }

    /**
     * Sun-POV depth shadow-map for cast shadows (ADR-0014, S09 slice-2).
     * Called by `UThermalSensor` from its capture path — right BEFORE its own
     * `CaptureScene()` — when the sensor's `bThermalUsesSunShadowDepthMap` is set.
     *
     * Renders a one-shot orthographic SCS_SceneDepth capture from the sun's POV
     * (over all opaque+masked geometry) into the shared RT asset at
     * `SunShadowRTPath`, fitting its footprint to the supplied sensor view, then
     * pushes the world→shadow-space basis (center/right/up/forward + ortho
     * extents + texel size + bias) to `MPC` as `SunShadow_*` params. The thermal
     * material samples the RT by world position and cools occluded pixels.
     *
     * If no directional sun is registered or the sun is below the horizon, sets
     * `SunShadow_Enabled = 0` (material → Vis = 1, fully lit) and renders nothing.
     * `SensorView` is the requesting sensor's capture component (used only to fit
     * the shadow footprint to what the sensor sees).
     * "Below the horizon" is a sun direction Z of 0.01 or less (about 0.6 degrees).
     *
     * @param SensorView  The requesting sensor's capture component; null fits the footprint as if
     *                    from the origin looking straight down.
     * @param MPC         The collection that receives the SunShadow_* params; null (or no world
     *                    or instance) does nothing, not even the disable.
     * @param AdjustShowFlags  Null renders with the capture's own show flags. Otherwise it changes a copy of them for
     *                    this one render (the capture's own are put back after it).
     */
    void RenderSunShadowDepthForView(const USceneCaptureComponent2D* SensorView,
                                     UMaterialParameterCollection* MPC,
                                     const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags = nullptr);

    /**
     * The point the sun shadow's footprint is centred on for a sensor: the first thing its view axis hits, else 50 m
     * ahead.
     * @param SensorView  The sensor's capture component; null looks straight down from the origin.
     * @return The world position, cm.
     */
    FVector FindSunShadowFocus(const USceneCaptureComponent2D* SensorView) const;

    /**
     * Render the scene's depth from the sun: the footprint SunShadowOrthoWidth around a point, from SunShadowReach up-sun
     * of it (RenderSunShadowDepthForView's render, and that of the past maps of RS ADR-0059).
     * @param SunToward        The unit vector toward the sun.
     * @param Focus            The footprint's middle, world cm.
     * @param Into             The render target; null is the live map's own asset (SunShadowRTPath).
     * @param Hidden           Components left out of the render.
     * @param AdjustShowFlags  As for RenderSunShadowDepthForView.
     * @param OutRight         The picture's axis along +u.
     * @param OutUp            The picture's axis along -v.
     * @param OutForward       The axis depth is measured along: the way the light goes.
     * @return False when the capture could not be made (nothing is rendered).
     */
    bool RenderSunDepth(const FVector& SunToward, const FVector& Focus, UTextureRenderTarget2D* Into,
                        const TArray<TWeakObjectPtr<UPrimitiveComponent>>& Hidden,
                        const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags,
                        FVector& OutRight, FVector& OutUp, FVector& OutForward);

    /**
     * Join the sensors that share this world's past shadow maps (RS ADR-0059); the first one makes the history.
     * @param Sensor  A thermal sensor with FThermalConfig::bShadowMemory on; joining twice is joining once.
     * @return The history, until the last sensor leaves it.
     */
    URsThermalShadowHistory* JoinShadowHistory(const USceneCaptureComponent2D& Sensor);
    /** Leave them; with the last one the past suns go, and the memory too unless the rain cover still needs it.
     *  @param Sensor  A sensor that joined; any other changes nothing. */
    void LeaveShadowHistory(const USceneCaptureComponent2D& Sensor);
    /**
     * Join the sensors that draw wet surfaces, and so need this world's map of what the rain does not reach (RS ADR-0066). It lies
     * beside the past shadow maps, in the same room.
     * @param Sensor  A thermal sensor with FThermalConfig::bWetSurfaces on, while HasWetLevels; joining twice is joining once.
     * @return What holds the maps, until the last sensor of either kind leaves it.
     */
    URsThermalShadowHistory* JoinRainCover(const USceneCaptureComponent2D& Sensor);
    /** Leave them; with the last one the cover goes, and the memory too unless a sensor remembers past suns.
     *  @param Sensor  A sensor that joined; any other changes nothing. */
    void LeaveRainCover(const USceneCaptureComponent2D& Sensor);
    /** Is any level wet, or not yet back to the dry surface it was (FThermalLevel::WetTwin)? As of the last AdvanceLevels.
     *  @return False in a world that no rain fell on: nothing of a wet surface is drawn or asked for there. */
    bool HasWetLevels() const { return NumWetLevels > 0; }
    /** Is any of them being wetted, by rain or by a wetness set by hand? As of the last AdvanceLevels.
     *  @return True while the cover from the rain has to be kept up to date. */
    bool IsWettingLevels() const { return bWettingLevels; }
    /** This world's past shadow maps and rain cover.
     *  @return Their holder; null while no sensor needs either. */
    URsThermalShadowHistory* GetShadowHistory() const { return ShadowHistory; }

    /** Plugin content path of the shared sun-shadow depth render-target asset.
     *  Created by `ue_build_material.py`; the capture writes it, the thermal
     *  material samples it. Keep in sync with the material build script. */
    static constexpr const TCHAR* SunShadowRTPath =
        TEXT("/RealisticSensors/Rendering/RT_SunShadowDepth.RT_SunShadowDepth");

    /**
     * The sun shadow's FOOTPRINT and REACH — the one place both consumers read them.
     *
     * `SunShadowOrthoWidth` is the square ground footprint the depth capture covers.
     * `SunShadowReach` is how far UP-SUN that capture can see: the capture origin sits
     * that far behind the focus point along the sun, so any geometry within it casts into
     * the map, and nothing beyond it does.
     *
     * Both are read by exactly two sites, and they MUST agree or the CPU mean and the
     * rendered shadow disagree by construction (that was the defect: the occlusion trace
     * stopped at the terrain's ceiling — ~6 m of horizontal reach on flat ground — while the
     * map saw 605 m, so a 24 m wall's shadow was in the pixels and not in the mean):
     *   - `RenderSunShadowDepthForView` (ThermalWorldSubsystem.cpp) — renders the depth RT.
     *   - `ComputeLandscapeSunPatternMean` (ThermalWorldSubsystem.cpp) — traces each terrain
     *     texel sun-ward for this SAME length.
     * Ref: ADR-0014.
     *
     * DEBT(feature): both are fixed rather than fitted to the scene (the ortho footprint
     * covers the S09 landscape; the reach is half-footprint + a 500 m height margin). A
     * frustum-fitted footprint is the documented refinement; the reach then follows it.
     */
    static constexpr float SunShadowOrthoWidth = 21000.0f;                           // cm
    static constexpr float SunShadowReach      = 0.5f * SunShadowOrthoWidth + 50000.0f;  // cm

    /** Per-pixel heat-source slot cap — the width of the data texture
     *  `UThermalSensor` builds per material-mode binding, and the upper bound
     *  on how many sources `M_ThermalPass` loops over. Distance falloff makes
     *  far sources contribute ~0, so a generous cap is effectively free. Must
     *  match the texture width in `UThermalSensor`. */
    static constexpr int32 MaxHeatSourceSlots = 64;

    /**
     * M3.10.5: fill the top-`MaxSlots` positional heat sources visible from a
     * receiver actor, ranked by `T_K^4 * visibility / d^2`. Directional sources
     * (the sun goes via MPC) and the receiver's own component are excluded.
     * Both out-arrays are written with exactly `MaxSlots` entries, zero-padded
     * past the real count -- mirroring the data texture's two rows:
     *   `OutPosTempK[i]` = `(pos.x, pos.y, pos.z, T_K)` -- world position in cm
     *                      (the material's `Absolute World Position` space),
     *                      source temperature in Kelvin; empty = `(0,0,0,0)`.
     *   `OutVisRows[i]`  = `(visibility [0..1], 0, 0, 0)`; empty = `(0,0,0,0)`.
     *                      (rgb reserved for future per-source attributes.)
     * Returns the count of real sources `[0..MaxSlots]` -- the `NumHeatSources`
     * scalar the shader uses as its loop bound.
     * Called per-capture by `UThermalSensor` for each material-mode actor
     * binding (visibility reuses Phase C's occlusion trace).
     *
     * @param ReceiverActor     The receiver; every thermal component it owns is excluded.
     * @param ReceiverLocation  The point (world cm) the distances and visibility are taken to.
     * @param MaxSlots          The slot count; <= 0 empties both arrays and returns 0.
     * @param OutPosTempK       Emptied, then filled as above.
     * @param OutVisRows        Emptied, then filled as above.
     * @return The count of real sources, 0..MaxSlots.
     */
    int32 CollectTopHeatSources(AActor* ReceiverActor,
                                const FVector& ReceiverLocation,
                                int32 MaxSlots,
                                TArray<FLinearColor>& OutPosTempK,
                                TArray<FLinearColor>& OutVisRows);

    /**
     * Iteratively run the ODE until all dynamic component temperatures
     * stabilize (max delta-per-iteration < ToleranceC) or MaxIterations is
     * hit. One-shot — independent of the thermal clock rate (it runs even while
     * the clock is frozen), but it does add its integrated span to the thermal
     * clock (see GetThermalSeconds).
     *
     * Use case: ML dataset generation where transient warm-up doesn't
     * matter. Configure the scene, call SolveSteadyState, capture once.
     * The result is the equilibrium temperature configuration implied by
     * the current sources / sinks / capacities.
     *
     * Thermal LEVELS (contract §5) are advanced alongside the components each
     * iteration and their largest per-iteration change is folded into the same
     * convergence test — a warm level mid-transient keeps the solve running, and a
     * solve over 0 components but >0 levels is a real solve, not an empty registry.
     *
     * A value HELD at its last finite value (a step would have made it non-finite: the
     * non-finite hold in StepODE / AdvanceLevels) has NOT converged: once everything else is
     * under the tolerance the solve stops, returns `bConverged` false and logs a Warning saying
     * how many were held. The deltas are folded NaN-safely, so a NaN delta can never read as
     * converged either. Test: RealisticSensors.Thermal.NonFiniteHold.SolveNotConverged.
     *
     * Returns an FThermalSolveReport: `bConverged` (max delta fell below
     * ToleranceC before the iteration cap, with nothing held), `Iterations` actually run
     * (== MaxIterations if we hit the cap without converging), `Components`
     * (dynamic components + levels advanced — 0 means BOTH registries were empty
     * and nothing ran; the RPC layer treats that as an error), and
     * `FinalMaxDelta_C` (largest per-component / per-level change in the last
     * iteration).
     *
     * Runtime-triggerable via CVar `rs.Thermal.SolveSteadyState` (no args)
     * in the PIE console.
     *
     * @param MaxIterations   Iteration cap; below 1 runs 1.
     * @param ToleranceC      Convergence threshold in °C per iteration; floored at 1e-5.
     * @param InternalStep_s  Integration step in seconds; floored at 0.001.
     * @return The solve report described above.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    FThermalSolveReport SolveSteadyState(int32 MaxIterations = 1000,
                                         float ToleranceC = 0.01f,
                                         float InternalStep_s = 1.0f);

    /**
     * Diurnal spin-up (M3.10.7 R12): cold-start every dynamic component at the
     * `FromHour` air temperature, then march the ODE forward — advancing the
     * TimeOfDay clock as it goes — until it reaches `TargetHour` (or `MaxSteps`
     * is hit). Unlike SolveSteadyState (which jumps straight to equilibrium at
     * the *current* hour), this carries the thermal-mass lag the diurnal forcing
     * builds up over the morning, so e.g. a spin-up to 15:00 leaves a heavy
     * concrete slab still climbing while a thin metal panel has already turned
     * over. The clock wraps; `(TargetHour - FromHour)` is taken on the forward
     * path (e.g. FromHour=20, TargetHour=6 → 10 sim-hours, crossing midnight).
     * `InternalStep_s` is the integration step (coarse is fine — Tier-1 is
     * unconditionally stable; Tier-2's per-step soft clamp catches blow-ups).
     * Independent of the thermal clock rate, but it adds its integrated span to
     * the thermal clock (see GetThermalSeconds).
     *
     * Thermal LEVELS (contract §5) march alongside: every RELEASED level is
     * cold-started to the `FromHour` air temperature at its probe — the same
     * semantics the components get — and then advanced once per step. PINNED levels
     * are declared state and are left holding their pin across the whole march.
     * Unlike SolveSteadyState this marches a fixed span and does not gate on a
     * delta, so nothing about levels changes its stopping rule.
     *
     * Returns an FThermalSolveReport: `Iterations` = ODE steps run,
     * `Components` = components cold-started + levels advanced (0 means BOTH
     * registries were empty and nothing ran; the RPC layer treats that as an
     * error), `bConverged` = reached the target span without hitting the MaxSteps
     * cap and with nothing held at the end, `FinalMaxDelta_C` = 0 (per-step delta is not
     * tracked here).
     *
     * The non-finite hold: a cold start to an air temperature that is not finite is not
     * taken (the value keeps its last one, one Error), and a value held at the end of the march
     * makes `bConverged` false, with a Warning. Test: RealisticSensors.Thermal.NonFiniteHold.Spinup.
     *
     * Runtime-triggerable via `rs.Thermal.DiurnalSpinup <target_h> [from_h] [step_s] [max_steps]`.
     *
     * While an outside owner holds the clock (SetTimeSource) the spin-up runs ONLY when
     * `TargetHour` is the owner's hour to within a minute (wrap-aware) — it may prepare the
     * thermal state for the hour the owner is at, never move the clock off it. It then ends
     * on the owner's hour. Otherwise it is REFUSED: an Error naming the owner, nothing
     * changes, and the report carries the reason in `Refusal`.
     *
     * A NaN or infinite TargetHour or FromHour is REFUSED first, owner or not: an Error, nothing
     * changes, and the report carries the reason in `Refusal` (it became a NaN hour, stored and
     * broadcast, until testbed 2.1i).
     *
     * @param TargetHour      The hour to end at; any finite value, wrapped to [0,24).
     * @param FromHour        The hour to cold-start at; any finite value, wrapped to [0,24).
     *                        Equal to TargetHour marches a full day.
     * @param InternalStep_s  Integration step in seconds; floored at 0.001.
     * @param MaxSteps        Step cap; below 1 runs 1.
     * @return The solve report described above.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    FThermalSolveReport DiurnalSpinup(float TargetHour, float FromHour = 0.0f,
                                      float InternalStep_s = 300.0f, int32 MaxSteps = 2000);

    /** Step-count ceiling for one AdvanceSeconds call. A request needing more is
     *  REFUSED, not truncated — the RPC layer answers -32602 and nothing moves.
     *  This is a cost bound, not a safety one: the call is synchronous on the game
     *  thread and each step is a full StepODE (pairwise radiation over N components,
     *  so N(N-1) occlusion traces). rs_client's HTTP timeout is 30 s, and measured
     *  on the S03 stage (5 components) ~7.5e3 steps ran in well under a second, so
     *  ~1e5 steps is the practical ceiling on a small scene and far less on a busy
     *  one — the cap is the absurdity guard, not the budget. */
    static constexpr int32 MaxAdvanceSteps = 1000000;

    /**
     * Advance the thermal simulation by an exact span of SIMULATED seconds.
     * This is what "let the sim run for N seconds" means when the answer
     * has to be reproducible: it integrates `Seconds` of thermal time in steps of
     * `InternalStep_s` regardless of frame rate, machine load, or the thermal
     * clock rate (it runs while the clock is frozen). The wall-clock idiom it
     * replaces — set a time multiplier, sleep, restore — made the simulated span
     * a function of RPC latency and tick cadence, so the same stage produced a
     * different delta on a different machine.
     *
     * Per step: `TimeOfDay_Hours` is set from the start hour plus the elapsed span,
     * then StepODE, then levels on the same clock (contract §§5/6). Moving TOD
     * *inside* the loop matters because `GetEnvironmentAt` re-resolves the climate
     * profile at the live hour — but be precise about WHAT tracks it, because it is
     * narrower than "the weather" (see `ApplyClimateProfileToEnvironment`):
     *   - AIR TEMPERATURE is the only term sampled from the hour
     *     (`SampleAirTemperature_C`, unless the profile pins air).
     *   - SKY TEMPERATURE tracks the hour too since ADR-0030, because it is DERIVED from the
     *     live air and the profile's humidity rather than authored. (Under `ClearSkyModel =
     *     Fixed` it is the profile's clear-sky constant; the cloud term still applies.) The
     *     text below describes the pre-ADR-0030 behaviour and is kept only for the contrast:
     *     it moves only
     *     indirectly, through the cloud-lerp toward that now-moving air temperature. (That is
     *     the PRE-ADR-0030 description; see the correction above.)
     *   - SOLAR GAINS (`SolarBulkGain_C` / `SolarSurfaceGain_C`) are profile
     *     constants. The one time-varying solar term is the elevation factor, and
     *     that reads the directional source's transform — see THE SUN FOLLOWS THE MARCH below.
     * This is finer-grained than Tick (which bumps TOD once per tick, after its step
     * batch) and matches DiurnalSpinup, which moves TOD before every step.
     * `ThermalSeconds` advances by the same span: one clock.
     *
     * THE SUN FOLLOWS THE MARCH, shared with DiurnalSpinup: each step's hour goes
     * through the setter, which broadcasts OnTimeOfDayChanged in-call, so a
     * URsSunDriverComponent re-aims the directional source at every step and the
     * elevation factor (`GetSolarElevationFactor` → that component's -X) tracks the
     * span — 14:00 → 20:00 gives the evening air curve AND the solar ramp-down. A map
     * whose sun is moved by something else — a Blueprint rig that reads the clock on
     * its own tick — still holds its start angle for the whole call, because nothing
     * ticks inside a synchronous call.
     *
     * REFUSED while an outside owner holds the clock (SetTimeSource): an Error naming
     * the owner, nothing changes, and the report carries the reason in `Refusal`.
     *
     * Unlike SolveSteadyState there is no convergence test, so a settled scene still
     * advances its full span; unlike DiurnalSpinup nothing is cold-started and TOD is
     * not snapped to a target.
     *
     * `InternalStep_s <= 0` resolves to `FixedStep_s`, the engine's own canonical
     * thermal step — the one home for that default, reported back as
     * `ResolvedStep_s`. The span is split into `floor(Seconds / step)` full steps
     * plus one short step for the remainder and `SecondsAdvanced` is then set to
     * `Seconds` exactly. `Seconds <= 0`, a non-finite request, an empty registry, or
     * a span over `MaxAdvanceSteps` all return a zeroed report having changed
     * nothing.
     *
     * @param Seconds         Simulated seconds to advance; must be positive and finite.
     * @param InternalStep_s  Integration step in seconds; 0 or less uses FixedStep_s, and a
     *                        positive step is floored at 0.001.
     * @return The advance report (span, steps, components, step used); zeroed when refused.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    FThermalAdvanceReport AdvanceSeconds(double Seconds, float InternalStep_s = 0.0f);

    /** The one thermal clock (surface-state contract §6): monotonic simulated
     *  thermal-seconds. Advances in Tick by `WorldDeltaSeconds ×
     *  TimeOfDayRate_hours_per_sec × 3600` (rate ≤ 0 ⇒ frozen) — or, while an outside
     *  owner holds the clock, by the owner's `Sample().ContinuousSeconds` (default) or the
     *  world's DeltaTime (SetOwnerPhysicsClock WorldSeconds); SolveSteadyState /
     *  DiurnalSpinup / AdvanceSeconds add their integrated span. In Tick, with no owner
     *  or under FollowOwner, TimeOfDay_Hours advances by the same seconds / 3600 — the
     *  diurnal clock and the thermal clock are the same clock (under WorldSeconds the
     *  hour is the owner's and the two are decoupled). (Solves manage TOD themselves:
     *  SolveSteadyState advances the counter without moving TOD; DiurnalSpinup
     *  snaps TOD to its target — so ΔThermalSeconds across a solve is not a TOD
     *  delta. AdvanceSeconds is the exception: it is Tick without the world clock,
     *  so it moves TOD by its span like Tick does.) Every thermal dt
     *  anywhere (sensor caches included) is a difference of this value.
     *  @return The thermal clock, in simulated seconds. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal")
    double GetThermalSeconds() const { return ThermalSeconds; }

    // ========================================================================
    // Thermal LEVEL registry (surface-state contract §§2/5/6)
    //
    // One bulk temperature per key — pinned or released — advanced on the one
    // thermal clock through the pure ComputeEquilibrium_C / StepLevel_C pair.
    // After P3 no sensor owns thermal state; this is where it lives.
    // ========================================================================

private:
    // Private since testbed 2.1e (1.1 decision #4): called only inside this class and by tests (the friends at the top of the class); outside, RegisterLevel / PinLevel create a level.
    /** Find-or-add the level for `Key`, default-constructed on first touch
     *  (contract §5). The reference is stable only until the next
     *  GetOrCreateLevel — do not hold it across calls. */
    FThermalLevel& GetOrCreateLevel(const FThermalLevelKey& Key);
public:

    /** Read-only lookup; null when the key has no level yet (contract §5).
     *  @param Key  The level key.
     *  @return The level; nullptr when the key has none. The pointer is valid only until the
     *          registry next changes. */
    const FThermalLevel* GetLevel(const FThermalLevelKey& Key) const;

    /** Hold `Key` at `T_C` (contract §5). Creates the level if needed and sets the
     *  CURRENT temperature to the pin immediately — a pinned level reads its pin,
     *  it does not wait for the next advance. Also stamps `LastThermalSeconds` to
     *  the current clock, so a pin RELEASED before its first advance relaxes from
     *  the pinned value rather than taking the cold-start branch and teleporting
     *  to T_eq.
     *  A non-finite pin is REFUSED: one Error, nothing created or changed (it would be a NaN
     *  in every reader). Test: RealisticSensors.Thermal.NonFiniteHold.PinRefused.
     *  @param Key  The level key.
     *  @param T_C  The pin, °C; must be finite.
     *  @return True when pinned; false when T_C is not finite. */
    bool PinLevel(const FThermalLevelKey& Key, float T_C);

    /** Release a pinned level (contract §5). Returns false if the key has no level.
     *  `LastThermalSeconds` is deliberately left as-is, so the level RELAXES from
     *  its pinned value toward T_eq on subsequent advances — the contract's
     *  mid-capture transient (release a pinned 90 °C engine and it cools).
     *  @param Key  The level key.
     *  @return True when the key has a level (pinned or not); false otherwise. */
    bool ReleaseLevel(const FThermalLevelKey& Key);

    /** Create-or-adopt the level for `Key` and stamp a MID pool's material bundle and
     *  environment probe onto it (contract section 5). The one place the re-seed rule
     *  lives, so the sensor and the tests exercise the same code.
     *
     *  RE-SEED RULE. A re-register PRESERVES the level's temperature — a rescan is
     *  release-then-apply and reaches any cosmetic tag edit, so it must not cost an
     *  object its stored heat — UNLESS the incoming material differs in a
     *  LEVEL-CONSUMED field (`FMaterialThermal::LevelEquals`: eps, alpha, inertia,
     *  offset, the fixed-temperature pair — its temperature only when fixed — sky-view,
     *  ground inertia, air coupling). Then the stored temperature
     *  describes physics that no longer applies, so `LastThermalSeconds` is reset to
     *  the cold-start sentinel and the next advance seeds at the NEW T_eq.
     *
     *  A PINNED level is never re-seeded: its material is updated and the pin kept —
     *  a pin is declared state and outranks any material edit (contract section 5).
     *  Micro-variation and Tier-2 fields are not level-consumed, so a curvature- or
     *  noise-only re-tag preserves the temperature.
     *  @param Key            The level key.
     *  @param Mat            The material bundle, stored unconditionally.
     *  @param ProbeLocation  World location (cm) the level's environment is resolved at. */
    void RegisterLevel(const FThermalLevelKey& Key, const FMaterialThermal& Mat,
                       const FVector& ProbeLocation);

    /** Forget the level for `Key` entirely (contract section 5). Returns false when the
     *  key had none. Used when the thing that OWNS the key goes away — a per-actor
     *  override binding released or its actor destroyed — so the registry does not
     *  accumulate levels nothing can address.
     *  @param Key  The level key.
     *  @return True when a level was removed. */
    bool RemoveLevel(const FThermalLevelKey& Key);

private:
    // Private since testbed 2.1e (1.1 decision #4): the seed's three steps, called only inside this class and by tests
    // (the friends at the top of the class).
    /** Seed one level at the PATH-FREE fixed point of `T <- T_eq(T)`: iterate the
     *  level's own equilibrium, feeding each answer back in as the linearisation point,
     *  until the step is under 1e-3 C or 8 passes are spent. Returns the number of passes
     *  taken (>= 1). Writes `T_C` only — the caller owns `LastThermalSeconds`.
     *
     *  A pass whose answer is not finite ends the seed: the level keeps its PRE-SEED `T_C`,
     *  dilution and tau, and one Error per episode names the bad input (FThermalLevel::
     *  bHoldingNonFinite). Its ground re-seed (SeedDeepTemperature, unconditional) can be held too:
     *  `bOutGroundHeld` says so, and for a level whose surface READS its ground (a ground term) the
     *  surface seed is then held as well — it would be taken against a T_d that is not today's
     *  seed — with nothing written and 0 passes returned. A level with no ground term seeds as it
     *  would have. `bOutSurfaceHeld` says the surface was not seeded; AdvanceLevels then keeps the
     *  cold-start sentinel, so the seed is retried. Tests: RealisticSensors.Thermal.NonFiniteHold.Seed,
     *  .DeepSeedHoldsSurface, .GroundReseedHeld.
     *
     *  WHY it converges: `ComputeEquilibrium_C` linearises the longwave exchange as
     *  h_r = 4*eps*sigma*T_m^3 about T_m = mean(T_self, T_air), and T_self enters the answer
     *  ONLY through that coefficient — as a weight in a blend of T_air and T_sky, never as a
     *  term. A 10 C move in T_self shifts h_r by ~3*10/300 = 3%, and shifts the blend by a
     *  fraction of that (the derivative carries the factor h_c*h_r/(h_c+h_r)^2 <= 1/4, times
     *  the air/sky gap over T_m in kelvin). The map is therefore a strong contraction for any
     *  physically-reachable air/sky pair, and each pass cuts the error by roughly that factor.
     *  That is an ARGUMENT, not a proof — which is why the cap logs (once per world).
     *
     *  THE INCIDENT (2026-09-09): both seed sites took the equilibrium ONCE, so
     *  the seed depended on where the level happened to sit. Measured: 3.383 -> 2.893 C on a
     *  second cold start from the first's answer, 0.5 C between two 02:00 anchors in S07's
     *  hourly sweep, and +0.738 C on S14's Stone level when the sun rig changed the path in
     *  and nothing about the render moved. */
    int32 SeedLevelAtEquilibrium(const FThermalLevelKey& Key, FThermalLevel& L,
                                 const TFunction<float(float)>& SunElevationDegAtHour,
                                 bool* bOutSurfaceHeld = nullptr, bool* bOutGroundHeld = nullptr);

    /**
     * Seed a level's force-restore deep temperature `T_d` at the 24-hour mean of its own
     * NO-GROUND equilibrium (ADR-0028 decision 4). Writes `T_deep_C` / `bDeepSeeded` and
     * nothing else; idempotent — calling it twice on the same world gives the same number.
     *
     * WHY A MEAN, AND WHY NO SPIN-UP. `T_d` relaxes toward the running daily mean of `T`
     * and the daily-mean ground flux is therefore zero, so the steady-state `T_d` IS that
     * mean — exactly, for constant coefficients (research note §7.5). Integrating a day to
     * find it would make every level's state depend on the path taken to get there, which
     * is the defect the path-free seed closed for the surface seed. `DEBT(physics)`: our coefficients are
     * not constant (h_r is relinearised each pass and h_c follows the wind), so this is the
     * exact answer to a slightly different problem — the error is second-order in the
     * diurnal swing and is what a measured ground series would settle.
     *
     * HOW THE 24 SAMPLES ARE TAKEN. The air curve comes from `GetEnvironmentAtHour`, which
     * moves NO clock. The sun comes from `SunElevationDegAtHour` (degrees at an hour; see
     * `ResolveSunElevationDegAtHour`: the outside owner's, else the sun driver's pure
     * `ElevationDegAtHour` — the places RS can learn where the sun is at an hour it is not
     * at; empty = no solar in the seed). The solar term is built
     * by the SHARED `RS::Thermal::SolarDeltaT_C`, the same helper the level's own resolver
     * uses, at the FLAT shape factor `sin(elev_h)`.
     *
     * FLAT, NOT THE KEY'S OWN `m`, AND THAT IS THE POINT: this seed is HOUR-FREE. Scaling the
     * key's CURRENT measured `m` to the sampled hour (`m · sin(elev_h)/sin(elev_now)`, the
     * first implementation) divides by the sun's elevation AT THE MOMENT OF THE COLD START —
     * 0.011 at 06:02 — and a sphere's seed came out at 252.5 °C against a correct 27.3
     * (measured; `RealisticSensors.Thermal.Ground.SeedIsPathFree` fences it on exactly that
     * key). `T_d` is a DAILY MEAN; one that depends on the hour it was asked for is not one.
     * `DEBT(physics)` at the code: a flat sheet is not the measured terrain (S09's landscape
     * reads m = 0.876 against sin(elev) = 0.940 at noon), so its daily-mean solar share is a
     * few per cent high. The proper version samples the key's measured `m` at each of the 24
     * hours — 24 pattern-mean traces, or one cached daily table per key.
     *
     * Each hourly sample is itself iterated to the path-free fixed point — a single evaluation
     * would make the SEED path-dependent through `T_self`, which is the whole reason that
     * discipline exists.
     *
     * THE SUN IT SAMPLES IS AN ARC (the owner's or the driver's), while the live solar term reads
     * the directional SOURCE's transform. A map with a directional thermal source but NO owner and NO
     * `URsSunDriverComponent`
     * (one still driven by a Blueprint rig, say) therefore seeds every `T_d` as if the sun never
     * rose — too cold by the day's mean solar rise — while its levels solve with full sun. That
     * case is a once-per-world WARNING naming the consequence. A world with no sun at ALL is
     * legitimate (indoor, rig-less) and stays at Log.
     *
     * A sample that is not finite ends the seed with nothing written: `T_deep_C` and `bDeepSeeded`
     * keep their values (a NaN is not a seed, so a never-seeded level stays unseeded and the next
     * advance retries), and one Error per episode names the bad input (FThermalLevel::
     * bDeepHoldingNonFinite). Test: RealisticSensors.Thermal.NonFiniteHold.Seed.
     *
     * @param Key                    The level's key (for the logs).
     * @param L                      The level; its `T_deep_C`, `bDeepSeeded` and hold latch are written.
     * @param SunElevationDegAtHour  The sun's elevation in degrees at an hour; empty = no solar in the seed.
     * @return True when `T_deep_C` was seeded; false when a non-finite sample held it.
     */
    bool SeedDeepTemperature(const FThermalLevelKey& Key, FThermalLevel& L,
                             const TFunction<float(float)>& SunElevationDegAtHour) const;

    /** The sun's elevation (degrees) as a function of the hour, for the deep-ground seed: the
     *  outside owner's `SunElevationDegAtHour` when one holds the clock, else the enabled
     *  `URsSunDriverComponent`'s pure arc (FindSunDriver), else EMPTY (the seed then samples a
     *  day with no sun). Resolve it once per seeding pass and do not keep it: the driver form
     *  captures a raw component pointer, and FindSunDriver is a full actor iteration. */
    TFunction<float(float)> ResolveSunElevationDegAtHour() const;
public:

    /** Cold-start every RELEASED level: clear `LastThermalSeconds` and advance once, so
     *  each level re-seeds at its current T_eq (contract sections 5/6). PINNED
     *  levels are declared state and are left holding their pin.
     *
     *  The seed is the PATH-FREE fixed point of `T <- T_eq(T)` (via the cold-start
     *  branch of `AdvanceLevels` -> `SeedLevelAtEquilibrium`), so this really is "a clean
     *  steady snapshot for that hour": it does not depend on the hour the levels were last
     *  seeded at, on BeginPlay order, or on how many times it is called.
     *
     *  This replaced the sensor-side bulk-cache reset: thermal state is world state now,
     *  so "cold-start every surface at the current hour" — the diurnal-sweep idiom
     *  (set_time_of_day -> cold start -> capture = a clean steady snapshot for that hour,
     *  with no relaxation wait) — is a world operation. Driven by the
     *  `rs.Thermal.ColdStartLevels` console command, and by URsSunDriverComponent's
     *  BeginPlay seed — a level cold-started before the seed would otherwise hold the
     *  pre-seed hour's T_eq forever under a frozen clock (dt = 0 in AdvanceLevels).
     *  Returns the number of RELEASED levels re-seeded (pinned ones are not counted and
     *  not touched), so a caller can say whether it changed anything.
     *  @return That count. */
    int32 ColdStartLevels();

    /** Advance every level to the current thermal second, once — `AdvanceLevels(GetThermalSeconds())`.
     *  A thermal sensor calls it after each key creation batch so a NEW key cold-starts at its T_eq
     *  even while the clock is frozen (rate 0 — every stage test), which the world Tick would
     *  otherwise never do. dt is 0 for keys that already advanced, which leaves them unchanged in
     *  practice (the NOTE at StepLevel_C, ThermalEquilibrium.cpp).
     *
     *  While an FThermalColdStartScope is open in THIS world the seed is OWED, not taken: the
     *  request is recorded and the outermost scope's close performs the one seed.
     *
     *  NOT the path `ColdStartLevels` or Tick's `AdvanceLevels` take: those are the world's own
     *  seeds and act at once, whatever a scope is doing (testbed 2.1f B). `PinLevel` does not seed. */
    void RequestColdStart();

    /**
     * RAII: defer `RequestColdStart` in this world while it lives. Nestable; only the OUTERMOST
     * close performs the owed seed, once. Holds the subsystem by weak pointer and does nothing
     * when it is null or gone, so a scope can never reach another world's subsystem or a dead one
     * (the suite runs two-world fixtures). A thermal sensor holds one across its init and across
     * its capture's resolve walk (UThermalSensor::FLevelColdStartDeferral).
     *
     * WHY IT STILL EXISTS AFTER ADR-0027 2b. The membership half of the original reason went with
     * the class mean — no key is a reduction over a set any more, so nothing can be seeded against
     * the wrong set. What remains, and is why every part of this machinery stays:
     *   * A cold start is ONCE PER KEY (it seeds only keys whose LastThermalSeconds is still the
     *     sentinel) and it is WORLD-WIDE. A key MINTED IN THE MIDDLE of the capture's resolve walk —
     *     an inline override MID (`UThermalSensor::GetOrCreateInlineMID`) or, since 2b, a MEMBER MID
     *     (`UThermalSensor::EnsureMemberMID`) — would otherwise seed every other un-seeded key in the
     *     registry at that moment, and would itself be seeded before the walk finished minting.
     *   * Under a FROZEN clock (every stage pins its hour) a key that misses its seed keeps
     *     FThermalLevel's 25 °C struct default and RENDERS it, with no line anywhere in the log.
     *     That is why the fences (the sensor's walk start and shutdown, Deinitialize here) are
     *     `ensure`s and not comments.
     * So: defer across the walk, seed once on release; the sensor then replays `BaseT_C` /
     * `PatternMean` onto whatever it minted during it (`UThermalSensor::MIDsMintedDuringWalk`).
     *
     * The guard is the WORLD's (testbed 2.1f B) because what it guards — one `AdvanceLevels` over
     * every un-seeded level — is per world; each sensor used to hold its own.
     */
    struct REALISTICSENSORS_API FThermalColdStartScope
    {
        explicit FThermalColdStartScope(UThermalWorldSubsystem* InSubsys);
        ~FThermalColdStartScope();
        FThermalColdStartScope(const FThermalColdStartScope&) = delete;
        FThermalColdStartScope& operator=(const FThermalColdStartScope&) = delete;

    private:
        TWeakObjectPtr<UThermalWorldSubsystem> Subsys;
    };

    /** How many FThermalColdStartScopes are open in this world (0: a request seeds at once). For
     *  the fences that must find none open.
     *  @return The open scope count. */
    int32 GetColdStartScopeDepth() const { return ColdStartScopeDepth; }

    /** Advance every level to `ThermalSecondsNow` (contract §§5/6). Pinned levels
     *  are snapped to their pin and consume the time without integrating; levels
     *  whose `Mat.bFixedTemperature` is set hold `Mat.FixedTemperature_C`; released levels
     *  resolve the environment at their probe, build the ONE `FThermalEqInputs`
     *  (terms a key cannot have resolve to their neutral EXPLICITLY — contract §4)
     *  and take a single `StepLevel_C`. A level that has never advanced cold-starts at the
     *  PATH-FREE fixed point of `T <- T_eq(T)` (`SeedLevelAtEquilibrium`) rather than
     *  at one evaluation from wherever it was sitting.
     *  Returns the number of levels advanced (pinned + released).
     *
     *  `OutMaxDeltaC`, when non-null, receives the largest |T_new − T_old| over the
     *  call — held levels (pinned / fixed-temperature) contribute 0, since they are
     *  declared state and not a transient. SolveSteadyState folds this into its own
     *  convergence test so LEVELS gate convergence exactly like components do;
     *  without it a solve over 0 components and N warm levels would report
     *  converged after one iteration off an empty max.
     *
     *  THE NON-FINITE HOLD (testbed 2.1i, the owner's decision 2026-11-01): a step that would
     *  make a level's `T_C` (with its dilution and tau), its published blend state, or its
     *  `T_deep_C` non-finite is not taken. The value keeps its last value, one Error per episode
     *  names the bad input (RS::Thermal::FirstNonFiniteInput), and the level counts in
     *  `OutHeldCount`. Such a level contributes 0 to `OutMaxDeltaC` — its step was not taken —
     *  which is why SolveSteadyState reads the count: a held value has not converged.
     *  Tests: RealisticSensors.Thermal.NonFiniteHold.*.
     *
     *  RAIN (RS ADR-0066): where it rains at a level's probe, the level gets a wet twin (FThermalLevel::WetTwin), stepped here
     *  after the level with the same inputs. The level stays the dry surface and never reads it. A cold start and a
     *  steady-state solve settle the twin with all the water it holds, in rain, and drop it without. It counts in
     *  `OutHeldCount` as any other value of its level, and not in `OutMaxDeltaC`. Tests: RealisticSensors.Thermal.Wetness.*.
     *
     *  @param ThermalSecondsNow  The thermal clock (simulated seconds) to advance to.
     *  @param OutMaxDeltaC       Optional; as above (0 when there are no levels).
     *  @param DeepMode           Whether the deep (ground) temperature advances too: Advance for
     *                            real elapsed time, Hold for a fictitious-time iteration
     *                            (EThermalDeepAdvance).
     *  @param OutHeldCount       Optional; receives how many levels had a value held at its last
     *                            finite value by this call (0 on a healthy registry). A latch left by an
     *                            earlier call does not count.
     *  @param OutHeldKeys        Optional; the key of each level this call held is ADDED to it (what is
     *                            already in the set stays), so a caller can count a level once across
     *                            its own holds and these.
     *  @return The number of levels advanced: every level in the registry. */
    int32 AdvanceLevels(double ThermalSecondsNow, float* OutMaxDeltaC = nullptr,
                        EThermalDeepAdvance DeepMode = EThermalDeepAdvance::Advance,
                        int32* OutHeldCount = nullptr, TSet<FThermalLevelKey>* OutHeldKeys = nullptr);

private:
    // Private since testbed 2.1e (1.1 decision #4): called only inside this class and by tests (the friends at the top of the class); outside, GetAllLevels.
    /** Number of levels currently registered. */
    int32 GetLevelCount() const { return Levels.Num(); }
public:

    /** Snapshot every (key, level) pair for read-only inspection — the whole
     *  registry, small by construction (contract §5: O(types + classes +
     *  overrides + 1)). Copies deliberately: a reference into `Levels` is only
     *  valid until the next GetOrCreateLevel. Consumer: the
     *  `get_thermal_levels` RPC.
     *  @param Out  Emptied, then filled with a copy of every (key, level) pair. */
    void GetAllLevels(TArray<TPair<FThermalLevelKey, FThermalLevel>>& Out) const;

    /** Thermal wall-ms (Tick ODE steps + one-shot SolveSteadyState / DiurnalSpinup /
     *  AdvanceSeconds)
     *  accumulated since it was last consumed. Read-and-reset, by the sensor-world
     *  recorder only: once per in-session global capture (the value attributes to the
     *  frame that took it), and once at StartRecording, which discards what came
     *  before the session so it is not booked to frame 0.
     *  @return The accumulated wall-clock milliseconds. */
    double ConsumeSolveWallMs()
    {
        const double Ms = SolveWallMsAccum;
        SolveWallMsAccum = 0.0;
        return Ms;
    }

protected:
    /** Accumulator behind ConsumeSolveWallMs. Game-thread only. */
    double SolveWallMsAccum = 0.0;

    /** The per-key thermal level registry (contract §§2/5). Transient runtime
     *  state — never serialized. */
    UPROPERTY(Transient)
    TMap<FThermalLevelKey, FThermalLevel> Levels;

    /** What the last AdvanceLevels saw of the levels' wet twins (HasWetLevels, IsWettingLevels): asked at every capture. */
    int32 NumWetLevels = 0;
    bool bWettingLevels = false;

    /** Live registry of thermal-object components. Weak refs survive actor
     *  destruction without leaking. */
    UPROPERTY(Transient)
    TArray<TWeakObjectPtr<UThermalObjectComponent>> RegisteredComponents;

    /** The world's objects in use (RS ADR-0061). */
    TArray<TWeakObjectPtr<UThermalUseComponent>> ThermalUses;
    /** The number of the last print (AddThermalPrint). */
    int32 LastPrintId = 0;
    /** The materials a line has said no thermal type is known of. */
    TSet<FString> PrintMaterialsAssumed;
    /** Take away the components that were made for prints and hold none any more. */
    void DropEmptyPrintHolders();
    /** Make, change or remove an actor's use component as its RS_ThermalUse= tag says.
     *  @param Actor  The actor.
     *  @return True when a good tag was read. */
    bool ReadUseTag(AActor& Actor);
    /** @return Whether the actor carries an RS_ThermalUse tag, a refused one too. */
    static bool HasUseTag(const AActor& Actor);
    /** Take the use from a component that a tag or a label made: it goes, or stays for its prints. */
    static void EndUse(UThermalUseComponent& Component);

    // ---- Labelled vehicles, warm by themselves once they drive (RS ADR-0064; ThermalLabelledVehicles.cpp) ----
    /** A labelled vehicle that has not driven yet. */
    struct FWatchedVehicle
    {
        /** The class name of its label, and the recipe that stands for it. */
        FString Label;
        FName Recipe;
        RS::Thermal::Use::FDriving Driving;
    };
    TMap<TWeakObjectPtr<AActor>, FWatchedVehicle> WatchedVehicles;
    /** The actors whose labels are to be read at the next tick: the world labels its meshes only after the thermal tags are read. */
    TSet<TWeakObjectPtr<AActor>> LabelsToRead;
    /** Every actor's labels are to be read at the next tick. */
    bool bReadAllLabels = false;
    /** bWarmLabelledVehicles, and UThermalUseRecipes::Edits, when they were read last. */
    bool bWarmWhenRead = true;
    int32 RecipesWhenRead = 0;
    /** The recipe of each class met while labels are read: none for a class no recipe stands for. */
    struct FLabelRecipes
    {
        TOptional<TArray<UThermalUseRecipes*>> Assets;
        TMap<uint8, TPair<FName, FString>> OfClass;
        /** Of the actors read: those that are watched or warm by their label, and those that draw many instances. */
        int32 Vehicles = 0, Crowds = 0;
    };
    /** What the log said last of the labelled vehicles, and of those that are many instances of one actor. */
    FIntPoint SaidVehicles = FIntPoint::ZeroValue;
    /** Have an actor's label read at the next tick. Without the thermal physics there is none: every label is read when it comes back. */
    void ReadLabelLater(AActor* Actor);
    /** The recipe that stands for the label of an actor's meshes, and the label; none: it is no vehicle.
     *  @param Actor   The actor.
     *  @param Known   What was found for other actors.
     *  @param bCrowd  Set where the vehicle is many instances of one component, and left as it is elsewhere. */
    TPair<FName, FString> VehicleOf(const AActor& Actor, FLabelRecipes& Known, bool& bCrowd) const;
    /** @return Whether an actor is attached to one that is a vehicle or has a use of its own: a wheel or a door that is an actor of its own. */
    bool IsPartOfVehicle(const AActor& Actor, FLabelRecipes& Known) const;
    /** Read the labels of one actor: watch it, leave it, or take from it what its old label gave. */
    void ReadVehicleLabel(AActor& Actor, FLabelRecipes& Known);
    /** Read the labels of every actor of the world. */
    void ReadAllVehicleLabels();
    /** Look where each watched vehicle is now; one that drives is in use from now on.
     *  @param Dt_s  Seconds of the world's clock. */
    void WatchVehicles(float Dt_s);
    /** What RescanActorForThermalTags does.
     *  @param Actor     The actor.
     *  @param bOnlyNew  Make the components its tags ask for, and leave each kind it has already as it is.
     *  @return True when a tag was applied to a component. */
    bool ReadThermalTags(AActor& Actor, bool bOnlyNew);

    /** Actors that came while the world plays, their tags still to be read (ReadLateActorTags). */
    TSet<TWeakObjectPtr<AActor>> LateActors;
    void HandleActorSpawned(AActor* Actor);
    void HandleLevelAdded(ULevel* Level, UWorld* InWorld);
    FDelegateHandle ActorSpawnedHandle, LevelAddedHandle;
    /** Let every object in use follow its state of use.
     *  @param Dt_s  Seconds of the thermal clock. */
    void AdvanceThermalUses(double Dt_s);

    /** The components whose temperature is HELD at its last finite value right now, because a
     *  step would have made it non-finite (StepODE; the owner's decision, 2026-11-01). The latch
     *  for "one Error per episode": added, with the Error, on the first held step; removed when
     *  the component next steps finite. */
    TSet<TWeakObjectPtr<UThermalObjectComponent>> NonFiniteHeldComponents;

    /** Live registry of placed environment volumes (M3.10.7). Weak refs; sorted
     *  by Priority on demand inside GetEnvironmentAt. */
    UPROPERTY(Transient)
    TArray<TWeakObjectPtr<AWeatherEnvironmentVolume>> RegisteredEnvironmentVolumes;

    // ADR-0048 decision 1: the runtime environment state. Seeded empty, it lives and dies with this
    // subsystem (one per world), sits on top of the authored assets and volumes, and is the only
    // thing a runtime write changes.
    /** The world layer's runtime overrides, applied with the bedrock profile (GetEnvironmentAtHour). */
    FThermalEnvOverrides WorldEnvOverrides;

    /** Each registered volume's runtime overrides, by volume; a volume with none has no entry. An
     *  entry goes when its volume unregisters. */
    TMap<TObjectKey<AWeatherEnvironmentVolume>, FThermalEnvOverrides> VolumeEnvOverrides;

    /** The skip-if-unchanged signature of one BakeEnvironmentField call (ADR-0017): an FNV-1a hash
     *  over the raw float bits of what the bake depends on — the target's size, the region, SampleZ,
     *  the trace span, TOD, the bedrock profile, the world's runtime overrides, and every registered
     *  volume's transform, blend, profile, authored overrides and runtime overrides. Not the target itself: each target keeps its own (EnvFieldBakeSigs).
     *  @param RT            The bake's target, read for its size; null folds as size 0.
     *  @param MinXY         World XY (cm) of the rectangle's minimum corner.
     *  @param SizeXY        World size (cm) of the rectangle.
     *  @param SampleZ       The bake's fallback query height (cm).
     *  @param TraceZTop     Start height (cm) of the bake's ground traces.
     *  @param TraceZBottom  End height (cm) of those traces.
     *  @return The 32-bit signature. */
    uint32 EnvFieldBakeSignature(const UTextureRenderTarget2D* RT, const FVector2D& MinXY, const FVector2D& SizeXY,
                                 float SampleZ, float TraceZTop, float TraceZBottom) const;

    /** Per target, the signature (EnvFieldBakeSignature) of its last bake whose upload landed
     *  (ADR-0017). Keyed by a weak pointer, so a new target at a reused address is a new key; an
     *  entry whose target is gone is dropped at the next stored bake.
     *  BakeEnvironmentField skips the whole W·H resolve when unchanged — the recording captures
     *  continuously, but the field only changes on TOD/weather/volume-move, so this collapses the
     *  bake from per-capture to per-change (a per-capture bake overran the solve RPC). */
    mutable TMap<TWeakObjectPtr<const UTextureRenderTarget2D>, uint32> EnvFieldBakeSigs;

    /** Per-texel ground Z for the env-field bake (ADR-0017 Z-correctness): a downward trace per
     *  texel, cached because the terrain is static — built once and reused across bakes. Rebuilt only
     *  when the field's region/dims change (EnvFieldGroundZCacheSig). Lets a peak above a bounded
     *  weather volume bake dry without a per-bake trace storm. */
    mutable TArray<float> EnvFieldGroundZCache;
    mutable uint32 EnvFieldGroundZCacheSig = 0u;

    /** Per-texel landscape surface NORMAL for the `Land_PatternMean` measurement:
     *  one downward trace per texel over the landscape's XY bounds, cached because the terrain is
     *  static — the SUN moves, so only the mean of max(0, n.sun) is recomputed per capture. A zero
     *  vector marks a texel whose ray found no landscape; `LandscapeNormalCacheHits` is the count
     *  of the non-zero ones (the mean's denominator).
     *  DEBT(thermal): `EnvFieldGroundZCache` above traces the SAME terrain for ground Z on its own
     *  grid. One cache serving both (normal + Z per texel, one trace storm) is the proper version;
     *  not done here — the two grids have independent sizes and lifetimes today. */
    mutable TArray<FVector3f> LandscapeNormalCache;
    mutable TArray<FVector>   LandscapeHitPointCache;   // world hit point per texel (occlusion origin)
    mutable uint32 LandscapeNormalCacheSig = 0u;
    mutable int32  LandscapeNormalCacheHits = 0;

    /** Per-texel sun-ward visibility for the SHADOW-AWARE `Land_PatternMean` (0 blocked, 1 lit),
     *  traced from each texel's hit point toward the sun. Cached on the sun DIRECTION as well as
     *  the normal cache, because the sun moves a handful of times per stage run while the terrain
     *  never does. `LandscapeSunVisDir` is the direction it was traced for
     *  (zero = never traced / invalidated); `LandscapeSunVisShadowed` is the blocked count. */
    mutable TArray<float> LandscapeSunVisCache;
    mutable FVector       LandscapeSunVisDir = FVector::ZeroVector;
    mutable int32         LandscapeSunVisShadowed = 0;

    /** What the LAST ComputeLandscapeSunPatternMean call did, for the caller's push log. */
    mutable bool  bLastPatternMeanUsedOcclusion = false;
    mutable float LastPatternMeanShadowedFraction = 0.0f;

    /**
     * The geometry half of `ComputeActorSunPatternMean`: one actor's static-mesh
     * FACE normals in WORLD space, area-accumulated into an OCTAHEDRAL 32x32 bin table of unit
     * normals (<= 1024 entries; only occupied bins are stored). Since ADR-0038 it is built by
     * folding each mesh's BAKED local table under its world transforms, not from triangles. A plane fills 1 bin, a cube 6, a UV
     * sphere a few hundred — so the per-capture cost is the number of DISTINCT directions the
     * mesh has, not its triangle count (the S09 pond's plane is 2 triangles; a car body is
     * thousands of triangles in a few hundred bins).
     *
     * `BinNormals[i]` is the AREA-WEIGHTED MEAN direction of the triangles that landed in bin i,
     * renormalised — NOT the bin's geometric centre. That matters: at 32x32 a bin spans ~3°, and
     * quantising a plane's +Z to a cell centre would cost up to 2% of the mean, twenty times the
     * 1e-3 the analytic fences assert. Within a bin every triangle of a flat face has the SAME
     * normal, so a plane and a cube come out exact.
     *
     * A bin STRADDLING the terminator carries a Jensen bias: `saturate` is applied to the dot of
     * the bin's mean direction, so the bin reports `max(0, dot(meanN, Sun))` where the true answer
     * is `mean(max(0, dot(N, Sun)))`. The first is never larger, so a CURVED mesh reads slightly
     * LOW — ESTIMATED (not measured) at about −5e-4 on the engine sphere at 32×32 (only the ~one bin-row along the terminator
     * is mixed). A flat face is exact. That bias, not tessellation alone, is what the sphere
     * fence's 0.01 tolerance covers.
     *
     * `Sig` is the cache key: the component set (and each mesh's resolved table identity — its
     * geometry key, so an editor rebake of an edited mesh rebuilds) plus each component's world
     * rotation quaternion and scale, quantised — and, for an ISM/HISM, its instance COUNT plus every instance's
     * rotation/scale quantised the same way, because an ISM renders at its instance transforms and
     * adding or rotating one instance moves the mean. Translation is deliberately absent — moving
     * a mesh cannot change the mean, and keying on it would rebuild the table every frame for
     * anything that drives.
     */
    struct FActorNormalTable
    {
        TArray<FVector3f> BinNormals;
        TArray<float>     BinAreas;      // cm^2
        float             TotalArea = 0.0f;
        uint32            Sig = 0u;
        /** False when nothing measurable was found — the caller returns the isotropic 0.25 and
         *  says so through `bOutMeasured`, rather than reporting an empty table as a mean. */
        bool              bMeasured = false;
    };

    /** Per-actor normal/area tables for `ComputeActorSunPatternMean`, rebuilt when `Sig` moves.
     *  Stale weak keys are swept on a FIXED CADENCE (every 256 calls, alongside
     *  `LoggedSkeletalActors`), so a level that spawns its actors once and then destroys them
     *  cannot grow this without bound — an add-triggered sweep never fires again in that world. */
    mutable TMap<TWeakObjectPtr<const AActor>, FActorNormalTable> ActorNormalTables;

    /** ADR-0038: the mesh ASSETS (by path) excluded from a mean for want of a usable baked table —
     *  the once-per-mesh latch of that Error/Warning AND the count frame metadata reports
     *  (`GetPatternMeanUnmeasuredMeshCount`). Per world: it lives and dies with this subsystem. */
    mutable TSet<FName> UnmeasuredPatternMeanMeshes;

    /** ADR-0038 (review A5): log-once latch, per mesh path, for a GENERATED sub-object mesh skipped
     *  by design (`RS::Thermal::MeshSun::IsGeneratedSubObjectMesh`). Not counted as unmeasured. */
    mutable TSet<FName> LoggedGeneratedMeshes;

    /** Log-once latch, per ACTOR, for a skipped skeletal-mesh component — in BOTH shapes: the
     *  skeletal-ONLY actor (isotropic 0.25 kept) and the MIXED actor, whose static geometry IS
     *  measured and whose skeletal part is silently absent from that measurement. Swept with
     *  `ActorNormalTables` on the same cadence. */
    mutable TSet<TWeakObjectPtr<const AActor>> LoggedSkeletalActors;

    /** Log-once latch, per ISM/HISM COMPONENT path, for the instance STRIDE approximation — the
     *  one place the measured mean is a sample of the geometry rather than all of it. */
    mutable TSet<FName> LoggedInstanceStrideComponents;

    /** One static mesh's part of an actor table's signature (`ComputeActorSunPatternMean`): its path hash and what
     *  `RS::Thermal::MeshSun::Resolve` answered for it, kept so that an unchanged actor costs no path string and no
     *  resolve per component per call. Valid only while everything those two answers depend on is as it was: the
     *  mesh object itself, its outer chain (names and classes: they make its path and its generated-sub-object
     *  test), in an editor build its render data's derived-data key (the resolver's geometry key is a hash of it),
     *  and the resolver's generation (`GetResolveGeneration`). Any of them moved: both are asked again, the old way.
     *  Checked once per mesh per call, or once per mesh inside a `FPatternMeanBatch`. */
    struct FMeshSigPart
    {
        /** The mesh the part was made for: a new mesh at the same address is not it. */
        TWeakObjectPtr<const UStaticMesh> Mesh;
        /** The `PatternMeanEpoch` the part was last checked in. */
        uint32 CheckedEpoch = 0u;
        /** The mesh, then each outer: its name and class (the path is made of these alone). */
        TArray<TPair<FName, const UClass*>, TInlineAllocator<4>> Chain;
#if WITH_EDITOR
        /** The render data's derived-data key as the part was made; empty without render data. */
        FString DerivedDataKey;
#endif
        uint32 ResolveGeneration = 0u;
        uint32 PathHash  = 0u;   // GetTypeHash of the mesh's path name
        uint64 TableKey  = 0u;   // the resolved table's geometry key, 0 without a table
        int32  TableBins = 0;    // its bin count (the instance stride reads it)
        uint8  Source    = 0u;   // the resolve's ESource
        bool   bHasTable = false;
    };

    /** The mesh parts above, per mesh address (a lookup by address costs no object-array read; the part's own weak
     *  pointer says whether it is still that mesh). Swept with `ActorNormalTables`, by that weak pointer. */
    mutable TMap<const UStaticMesh*, FMeshSigPart> MeshSigParts;

    /** One instanced component's sampled instance poses, folded into a signature part (`InstSig`, quantised exactly as
     *  before), kept with a 64-bit hash of the raw bytes of those same sampled instances: while the count, the stride
     *  and the raw hash are as they were, the poses are, and the quantised walk is not repeated. A changed byte (a
     *  moved instance too, whose translation the signature leaves out) makes the part again the old way. */
    struct FInstanceSigPart
    {
        /** For the sweep only: the part is checked by content, so whose it is does not matter. */
        TWeakObjectPtr<const UInstancedStaticMeshComponent> Component;
        int32  NumInst = 0;
        int32  Stride  = 0;
        uint64 RawHash = 0u;
        uint32 InstSig = 0u;
    };

    /** The instance parts above, per component address. Swept with `ActorNormalTables`, by the part's weak pointer. */
    mutable TMap<const UInstancedStaticMeshComponent*, FInstanceSigPart> InstanceSigParts;

    /** Moved at each `ComputeActorSunPatternMean` call outside a batch and at each batch's start: a mesh part checked
     *  in the current epoch is not checked again (`FMeshSigPart::CheckedEpoch`). */
    mutable uint32 PatternMeanEpoch = 0u;
    /** How many `FPatternMeanBatch` scopes are open. */
    mutable int32 PatternMeanBatchDepth = 0;

    /** What `ComputeActorSunPatternMean` keys an actor's table on, and the two facts of the same walk. */
    struct FActorSignature
    {
        uint32 Sig = 0u;
        bool   bAnyStaticMesh = false;
        bool   bAnySkeletal   = false;
    };
    /** The signatures `PrepareActorSignatures` made for the open batch; emptied when the last batch closes. */
    mutable TMap<const AActor*, FActorSignature> BatchActorSignatures;

    /** Walk an actor's components into its table signature.
     *  @param Actor      The actor (not null).
     *  @param bReadOnly  True: change nothing (no part made or marked checked, no log, no cost), safe on several
     *                    threads at once while the game thread waits; give up where a part would have to be made.
     *  @param Out        Set to the signature and the walk's two facts.
     *  @return False only in read-only mode, when a part would have to be made; Out is then not to be used. */
    bool MakeActorSignature(const AActor* Actor, bool bReadOnly, FActorSignature& Out) const;

    /** Call counter driving the cadence sweep of the weak-keyed caches above. */
    mutable uint32 ActorNormalSweepCounter = 0u;   // unsigned: wraps instead of UB after 2^31 calls

    /** What ComputeActorSunPatternMean has cost since the last ConsumePatternMeanCost. */
    mutable FPatternMeanCost PatternMeanCost;

    /** One key's cached `m`. Rebuilt when the sun moves; see `FLevelShapeCache::Sig`. */
    struct FLevelShapeCache
    {
        float  Mean = 0.0f;
        bool   bMeasured = false;
        /** The actor the key resolved to — an ActorOverride's (`Key.Name`) or a MEMBER key's
         *  (`Key.Actor`) — so the O(actors) name lookup (`RS::Thermal::FindActorByKeyName`) is
         *  not repeated per key per tick. SURVIVES invalidation: an invalidated entry keeps the
         *  pointer and only drops `bValid`, because re-walking the world for ~45 S09 actors every
         *  time would put back most of the cost the cache exists to remove. */
        TWeakObjectPtr<AActor> ResolvedActor;
        /** The sun direction, folded at the same 1e-4 resolution the per-actor table signature
         *  uses. The MEMBERSHIP half went with ADR-0027 2b: a member owns its own key
         *  now, so no key's `m` is a reduction over a set that can change under it. */
        uint32 Sig = 0u;
        bool   bValid = false;
    };

    /** Per-key `m` cache, so `AdvanceLevels` costs a lookup per key per tick instead of a world
     *  walk per key. EVERY key kind goes through it, and that is the point: the landscape's entry
     *  is what keeps `FindLandscapeBounds` (a full actor walk) and the 16 384-texel terrain mean
     *  off the per-tick path, and an ActorOverride's or a MEMBER's entry is what keeps
     *  `FindActorByKeyName` (another full actor walk, per key) off it. Before this cache the
     *  "per-tick cost is a lookup" claim at the call site was false — two world scans per key per
     *  tick, plus a second landscape scan per capture from the push log's `level m=`.
     *  Invalidation clears `bValid`, it does NOT drop the map: `ResolvedActor` is kept (see it).
     *
     *  WHAT THIS CACHE DOES NOT SEE, because its signature is the SUN:
     *    * An actor that ROTATES between invalidations keeps the previous resolve's `m`. Rotation
     *      changes a mesh's mean incidence, and nothing here notices it — the per-actor table
     *      underneath does (it is keyed on rotation and scale), but this entry never asks it again
     *      until the next invalidation. One capture of lag, on a level whose own time constant is
     *      minutes to hours; stated rather than fixed. A MEMBER's actor that becomes measurable or
     *      stops being so IS noticed, at the next capture (`NoteActorMeasurability`).
     *    * A DESTROYED actor returns its last mean until the next invalidation, for the same
     *      reason. `ResolvedActor` is weak, so the following resolve re-looks-up and finds
     *      nothing, and the key falls back to flat. */
    mutable TMap<FThermalLevelKey, FLevelShapeCache> LevelShapeCache;

    /** Warn-once latch for ComputeLandscapeSunPatternMean's zero-hit fallback. RESET whenever the
     *  cache signature changes: a world that gains its landscape after the first push (or a second
     *  landscape with different bounds) is a NEW statement, and a latch that never reopens would
     *  silently swallow it. */
    mutable bool bWarnedLandscapePatternMeanFallback = false;

    /** Warn-once latch for `SeedLevelAtEquilibrium` spending its whole pass budget without
     *  reaching 1e-3 C. One per world, never re-armed: the claim it fences is that the
     *  equilibrium map is a contraction (see the helper), and one counterexample retires the
     *  claim — repeating it every key every cold start would only bury it. */
    bool bWarnedSeedFixedPointCap = false;

    /** Warn-once latch for `SeedDeepTemperature` finding no sun arc — no outside owner and no
     *  `URsSunDriverComponent`. The
     *  seed then samples a day with the sun switched off, which is a legitimate world (an
     *  indoor map, a stage with no rig) and a silently wrong `T_d` in an outdoor one — so
     *  it is said once, not per level per cold start. Ref: ADR-0028 decision 4. */
    mutable bool bWarnedDeepSeedWithoutSunDriver = false;

    /** Largest pass count `SeedLevelAtEquilibrium` has spent since `ColdStartLevels` last
     *  reset it. Reported on that call's existing Log line, which is the cheap version of
     *  the path-free seed's optional provenance: a stage log then SAYS how hard its levels were to seed,
     *  instead of the convergence claim resting only on the Python model. */
    int32 LastSeedMaxPasses = 0;

    /** Hook into UWorld::OnWorldBeginPlay for the initial rescan pass. */
    FDelegateHandle WorldBeginPlayHandle;

    void HandleWorldBeginPlay();

    /** The outside owner of the time of day, or null (RS owns it). See SetTimeSource. */
    TSharedPtr<IThermalTimeSource> TimeSource;

    /** The write + broadcast half of SetTimeOfDayHours, WITHOUT the outside-owner refusal: the
     *  subsystem's own writers (Tick, AdvanceSeconds, DiurnalSpinup) use it, having already
     *  decided they may write — under an owner that is Tick snapping to the owner's hour and a
     *  spin-up marching toward it. */
    void SetTimeOfDayHoursInternal(float Hours);

    /** Integrate `AccumulatedTime_s` in fixed steps (at most MaxStepsPerTick, stretched when
     *  over the cap), advance ThermalSeconds and the levels by what was integrated, and return
     *  those seconds. Tick's shared machinery, whoever filled the accumulator. */
    float IntegrateAccumulatedTime();

    /** The two-suns Error: the outside owner aims `OwnerSun`, `Rival` is another registered
     *  directional source, and only `OwnerSun` is used. */
    void ReportRivalSun(const UThermalObjectComponent* OwnerSun, const UThermalObjectComponent* Rival) const;

    /** Under an outside owner, say what FindDirectionalSource now answers — ONCE per change of
     *  (the sun used, whether it is the owner's): the owner's sun becoming the sun -> the
     *  two-suns Error per rival; a sun the owner does NOT aim becoming the sun (the owner's is
     *  null, not yet registered, or gone) -> one Warning. With nothing changed, a newly
     *  registered rival of an active owner sun gets its own Error. Called on SetTimeSource,
     *  on (un)registering a component and on every owner Tick (GetSun() can change with no
     *  registry event). Silent during world teardown. */
    void ReviewOwnerSun(const UThermalObjectComponent* NewlyRegistered);

    /** What ReviewOwnerSun last reported; `bOwnerSunReviewed` false = nothing yet for this owner. */
    TWeakObjectPtr<const UThermalObjectComponent> ReviewedEffectiveSun;
    bool bReviewedOwnerSunActive = false;
    bool bOwnerSunReviewed = false;

    /** Put the owner's hour on the clock through the internal writer — unless it is not
     *  finite, which keeps the last hour and logs an Error once per owner. */
    void SnapToOwnerHour(float OwnerHours);

    /** Latch for SnapToOwnerHour's non-finite Error; re-armed by SetTimeSource. */
    bool bWarnedNonFiniteOwnerHour = false;

    /** Sub-frame time accumulator for fixed-step ODE integration. */
    float AccumulatedTime_s = 0.0f;

    /** The one thermal clock — see GetThermalSeconds(). */
    double ThermalSeconds = 0.0;

private:
    // The cold-start guard (testbed 2.1f B): private, reached through FThermalColdStartScope and
    // RequestColdStart only.
    /** Open FThermalColdStartScopes in this world; while > 0, `RequestColdStart()` records that a
     *  seed is owed and returns without seeding. */
    int32 ColdStartScopeDepth = 0;
    /** Set when a deferred `RequestColdStart()` was asked for; cleared when it is performed. */
    bool  bColdStartOwed = false;

    /** Open one FThermalColdStartScope. */
    void BeginColdStartScope() { ++ColdStartScopeDepth; }
    /** Close one; the outermost close performs the single owed seed. */
    void ReleaseColdStartScope();
protected:

    /** Wall-clock counter for periodic verbose logging (every N steps). */
    int32 StepCounter = 0;

    /**
     * Run one fixed-step thermal integration over all registered components.
     * Per non-skip-dynamics, non-directional component, branch on DynamicsMode:
     *   - Tier1Relaxation (M3.10.6b, the default): exact exponential relaxation
     *     `T_new = T_eq + (T_old - T_eq)*exp(-dt/tau)` toward the equilibrium
     *     temperature from ComputeEquilibriumTemp_C(). Unconditionally stable
     *     for any dt.
     *   - Tier2Physics: the resistance-network ODE — pair-wise radiative heat
     *     transfer (ComputeRadiativeCoupling * occlusion) + convection-to-air
     *     + sky/ground longwave (M3.10.7: Q_lw = ε·σ·A·[F_sky·(T_sky⁴−T⁴) +
     *     (1−F_sky)·(T_air⁴−T⁴)]) + signed heat-generation, integrated
     *     dT/dt = Q_net / C via explicit Euler (per-step delta soft-clamped
     *     against stiff blow-ups).
     * Updates are snapshotted and applied atomically so a step is order-free.
     * Skips: bSkipDynamics components (held at Temperature_C) and Directional
     * sources (their contribution is the per-pixel/solar layers, not the ODE).
     *
     * A step that would make a component's temperature non-finite is not taken: the component
     * keeps its last value and one Error per episode names the bad input (NonFiniteHeldComponents).
     * A Tier-2 dT that is not finite is held BEFORE the ±50 K soft clamp, which would read NaN as
     * +50 K. Test: RealisticSensors.Thermal.NonFiniteHold.Component.
     *
     * @param dt  The step, s.
     * @return How many components were held this step (0 on a healthy world). SolveSteadyState
     *         reads it: a held component has not converged.
     */
    int32 StepODE(float dt);

    /** Log a component's non-finite hold once per episode: added to NonFiniteHeldComponents with the
     *  Error, which names the owner, the dynamics mode and the input; nothing when already held.
     *  @param Where  The caller, for the log ("StepODE", "DiurnalSpinup").
     *  @param Comp   The held component; nothing when null.
     *  @param Input  The bad input's name; null reads "the step". */
    void LogComponentHeldOnce(const TCHAR* Where, UThermalObjectComponent* Comp, const TCHAR* Input);

    // ------------------------------------------------------------------------
    // Phase C (M3.10.4) — radiative-pair geometry & occlusion
    // ------------------------------------------------------------------------

    /**
     * Walk one occlusion ray from StartW to EndW on ECC_Visibility, stepping
     * occluder by occluder (Visibility stops at the first blocking hit, so we
     * re-trace with each processed actor added to the ignore list, bounded by a
     * small safety counter). A hit actor with a UThermalOccluderComponent
     * attenuates the surviving factor by its ComputeTransmissionFactor(chord-
     * from-bounds, 1.0 m reference); any other (or actor-less) hit fully blocks
     * (returns 0). `QP` is the caller-seeded query (caller pre-adds ignored
     * actors). When `bLog` is set, the first time an UNMAPPED actor blocks a
     * given (LogOwnerA-owner, LogOwnerB-owner, blocker) triple a one-time
     * Warning is emitted (deduped via WarnedUnmappedOccluders). Returns the
     * surviving transmission factor [0..1]; a clear path returns 1.0. Shared by
     * ComputeOcclusionFactor (positional pairs) and ComputeDirectionalVisibility
     * (the sun).
     */
    float TraceOcclusionRay(const FVector& StartW, const FVector& EndW,
                            FCollisionQueryParams& QP, bool bLog,
                            const AActor* LogOwnerA, const AActor* LogOwnerB);

    /**
     * Geometric + emissive coupling for a radiative pair, EXCLUDING the
     * Stefan-Boltzmann constant, the T^4 difference, and occlusion. Returns
     * `Eps_pair · EffectiveArea_m2 · (sqrt(A_surf,A · A_surf,B) / 4) / d_surf_m²`
     * and writes the clamped surface-to-surface pair distance (m) to
     * OutDistance_m, where:
     *   - `Eps_pair` = geometric mean of the two emissivities,
     *   - `A_surf` = each object's per-shape surface area (M3.10.6a;
     *     `/4` ≈ the mean projected area of a convex body),
     *   - `d_surf_m` = centre-to-centre distance minus each endpoint's
     *     `GetEffectiveRadius_m()`, floored at `MinPairDistance_m`,
     *   - `EffectiveArea_m2` = the global radiative-coupling scale (default 1).
     * The `sqrt(A·A)/4 · 1/d²` factor is still a lump — the proper point-to-
     * point view factor (or a Monte-Carlo ray-cast estimate that also absorbs
     * occlusion) is gated behind the M3.10.6 spike (see PLAN). Occlusion stays
     * a separate multiplicative term in StepODE.
     */
    float ComputeRadiativeCoupling(const UThermalObjectComponent* A,
                                   const UThermalObjectComponent* B,
                                   float& OutDistance_m) const;

    /**
     * Tier-1 equilibrium temperature (deg C) for component `A`: a coupling-weighted
     * blend of (the combined air+sky+ground environment temperature + dT_solar) and
     * every visible non-directional thermal object's current temperature, where
     * `Env` is the local environment at `A` (resolved by the caller via
     * `GetEnvironmentAt(A->GetComponentLocation())`). Concretely (M3.10.7 chunk 2):
     *   h_c   = Env.ConvectionCoefficient_W_per_m2K
     *   h_r   = 4·ε_A·σ·T_m³,  T_m = mean(A->CurrentT_bulk_C, Env.AirTemperature_C) in K  (linearized longwave)
     *   F_sky = ComputeSkyViewFactor(A, Env)   [= min(Env.SkyOpenness, A->SkyViewFactorOverride)]
     *   T_env = (h_c·T_air + h_r·F_sky·T_sky + h_r·(1−F_sky)·T_air) / (h_c + h_r)   [T_ground ≡ T_air]
     *   W_env = h_c + h_r                                          (the environment-coupling weight)
     *   dT_solar = Env.SolarBulkGain_C · A->SolarAbsorptivity · ComputeDirectionalVisibility(A, sun)
     *   w_i      = h_r · ComputeRadiativeCoupling(A, B_i) · vis_i  (W/m²K-ish, commensurate with W_env)
     *   T_eq     = (W_env·(T_env + dT_solar) + Σ w_i·T_B_i) / (W_env + Σ w_i)
     * Refs: ASHRAE Fundamentals h_o = h_c + h_r; EN ISO 6946 R_se; ISO 13790 §11.4.6
     *       (sky-radiation form factor); Li, Jiang & Coimbra 2017 Eq. 22c + Martin & Berdahl
     *       1984's cloud term via `RS::Thermal::ResolveSky` (ADR-0030) for the effective
     *       sky temperature, here supplied already RESOLVED by GetEnvironmentAt — ADR-0030).
     * Used by StepODE for components whose DynamicsMode == Tier1Relaxation. Not const
     * — it routes through the occlusion traces, which may update WarnedUnmappedOccluders.
     */
    /**
     * `OutTauScale`, when non-null, receives the multiplier that Tier-1 should apply
     * to its preset τ to make relaxation rate consistent with the actual heat
     * exchange. Computed as W_baseline / W_actual where W_baseline = h_c_natural + h_r
     * (calm air, no source coupling) and W_actual is the full sum used in the T_eq
     * blend (wind-augmented h_c + h_r + sum of per-source w_i). Under default
     * conditions the ratio is 1.0 and τ is unchanged; under wind or near a hot
     * source, ratio < 1.0 and τ shrinks. See M3.10.8 follow-up notes.
     * `OutInputs` and `OutSolarPerAlphaC`, when non-null, receive the resolved inputs it evaluated and
     * ResolveComponentInputs' solar rise per unit of absorptivity: what the step makes the absorption
     * twin from (ADR-0058).
     */
    float ComputeEquilibriumTemp_C(const UThermalObjectComponent* A,
                                   const FThermalEnvironment& Env,
                                   float* OutTauScale = nullptr,
                                   FThermalEqInputs* OutInputs = nullptr,
                                   float* OutSolarPerAlphaC = nullptr);

    /**
     * Effective sky-view factor F_sky ∈ [0..1] for component `A` in environment
     * `Env`: the fraction of `A`'s upward hemisphere that exchanges longwave with
     * the (cold) sky rather than with air-temperature surroundings. v1:
     * `min(Env.SkyOpenness, A->SkyViewFactorOverride)` — the environment volume /
     * climate profile sets the regional baseline; the per-component override only
     * clamps it down. Used by both Tier-1 (the T_env blend) and Tier-2 (the Q_lw
     * lump). const for now.
     * TODO(feature): also min() with a geometric upward-hemisphere occlusion trace
     * from `A`'s location (under trees / awnings) — would make this non-const.
     */
    float ComputeSkyViewFactor(const UThermalObjectComponent* A,
                               const FThermalEnvironment& Env) const;

public:
    /**
     * THE component resolver (surface-state contract §4): gather every term component
     * `A` and environment `Env` imply and return them as the one `FThermalEqInputs`.
     * No physics — anything that looks like an equation in here is a term being
     * *resolved* (folded to a scalar), and a term this key cannot have is set to its
     * neutral value EXPLICITLY. `Env` is the local environment at `A`, resolved by the
     * caller via `GetEnvironmentAt(A->GetComponentLocation())`.
     *
     * Extracted from `ComputeEquilibriumTemp_C`'s body so the SOLVE and the
     * `get_thermal_inputs` RPC read the same resolution instead of two that can drift
     * (the design is in rs_client's ThermalOps.get_inputs docstring;
     * the env-field divergence lesson, ADR-0017/0018). `OutProvenance`, when non-null,
     * receives what was consumed on the way — report-only, never read back.
     *
     * Not const: it routes through the occlusion traces, which may update
     * WarnedUnmappedOccluders.
     *
     * @param A              The component; null returns default inputs.
     * @param Env            The environment at A.
     * @param OutProvenance  Optional; as above.
     * @param OutSolarPerAlphaC  Optional; receives the solar rise per unit of absorptivity, °C (0 without a sun),
     *                       from which the solve makes the absorption twin (ADR-0058).
     * @return The resolved equilibrium inputs.
     */
    FThermalEqInputs ResolveComponentInputs(const UThermalObjectComponent* A,
                                            const FThermalEnvironment& Env,
                                            FThermalInputsProvenance* OutProvenance = nullptr,
                                            float* OutSolarPerAlphaC = nullptr);

    /**
     * THE level resolver (surface-state contract §4) — the level twin of
     * `ResolveComponentInputs`. Resolves the environment at the level's own probe
     * (origin when it has none) and returns the `FThermalEqInputs` `AdvanceLevels`
     * integrates. Every term a KEY cannot have (Q_gen, area, surface flux, source
     * coupling, clamp) is its neutral value, set EXPLICITLY here.
     *
     * `Mat.BulkTempOffset_C` IS in the result (`In.BulkTempOffsetC`) since ADR-0033's offset
     * fix: the authored bias is a source inside the blend, not something each caller adds to
     * the answer — added outside, a ground-coupled level counted it twice. So
     * `T_eq = ComputeEquilibrium_C(In)`, full stop, everywhere. `OutProvenance` as above.
     *
     * Takes the KEY as well as the value since ADR-0027: the solar share is now the mean incidence
     * of the surface the key OWNS, and which surface that is (the landscape, a class's members, one
     * actor) is a property of the key, not of the stored temperature. Every caller already has it.
     *
     * @param Key            The level key: decides the solar share's surface.
     * @param L              The level: its material, probe and current temperature.
     * @param OutProvenance  Optional; as above.
     * @param OutSolarPerAlphaC  Optional; as ResolveComponentInputs gives it.
     * @param OutEnv         Optional; receives the environment they were resolved from.
     * @return The resolved equilibrium inputs.
     */
    FThermalEqInputs ResolveLevelInputs(const FThermalLevelKey& Key, const FThermalLevel& L,
                                        FThermalInputsProvenance* OutProvenance = nullptr,
                                        float* OutSolarPerAlphaC = nullptr,
                                        FThermalEnvironment* OutEnv = nullptr) const;

    /**
     * Per-actor surface-condition evaluator (R14 / M3.10.12; ADR-0006). Returns the list of
     * `FSurfaceCondition`s active on `A` given the resolved local environment `Env`.
     *
     * v1 instances and their Coverage sources:
     *   Wet  (env.PrecipitationType == Rain): Coverage = saturate(intensity_mm_h / 5.0) ·
     *                                         ComputeSkyViewFactor(A, Env) · !A->bWeatherSheltered
     *   Snow (env.PrecipitationType == Snow): Coverage = saturate(intensity_mm_h / 2.0) ·
     *                                         ComputeSkyViewFactor(A, Env) · !A->bWeatherSheltered
     *   Authored (from RS_SurfaceCondition=<kind>,<coverage_or_auto>): if Coverage < 0, take
     *           the environmental result for that kind verbatim; if Coverage >= 0, use the
     *           literal (overrides environment AND shelter — authoring intent wins).
     *
     * Targets are constant per kind in v1 (ε_target Wet=0.96 / Snow=0.85; α_target Wet=
     * material.α / Snow=0.15; T_clamp Wet=MAX / Snow=0). Q_flux is filled per kind:
     *   - Wet (slice 4): Lewis-analogy Q_evap = −h_mass · max(Δρ_v,0) · L_v · Coverage,
     *     using A->CurrentT_bulk_C as T_surf and the caller-supplied h_c_eff. Producer-side
     *     Kind switch is intentional — ADR-0006 says *consumers* don't switch on Kind, the
     *     producer is where each kind's physics lives.
     *   - Snow / Clear: Q_flux = 0 (snow does its work via T_clamp in slice 6).
     *
     * `h_c_eff` is the wind-augmented convection coefficient already computed by the caller
     * (the Tier-1 solver has it; the diagnostics path recomputes via ComputeEffective-
     * ConvectionCoeff). Plumbing this in avoids drift between the solver and producer.
     * Same const-ness as ComputeSkyViewFactor.
     *
     * @param A        The component; null returns an empty list.
     * @param Env      The resolved environment at A.
     * @param h_c_eff  The wind-augmented convection coefficient, W/(m²·K).
     * @return The active conditions: the environment's one first (if any; an authored one of the
     *         same Kind replaces it in place), then the other authored ones in their order.
     */
    TArray<FSurfaceCondition> EvaluateSurfaceConditions(const UThermalObjectComponent* A,
                                                        const FThermalEnvironment& Env,
                                                        float h_c_eff) const;

    /** Diagnostic: log every registered UThermalObjectComponent's resolved
     *  TArray<FSurfaceCondition> from EvaluateSurfaceConditions (R14 / M3.10.12; ADR-0006).
     *  Backs the `rs.Thermal.DumpSurfaceConditions` console command. */
    void DumpSurfaceConditionsDiagnostics() const;

    /** Shader-side scalars derived from a resolved FSurfaceCondition list (R14 slice 7).
     *  POD; no USTRUCT — consumed by ThermalSensor's MID push, not exposed to BP.
     *    Wetness_eff = Σ Coverage for Kind=Wet (case-insensitive), clamped [0,1].
     *    Eps_eff     = lerp(MaterialEpsilon, EmissivityTarget, Coverage) composed in
     *                  registration order across all conditions (ADR-0006 §Composition). */
    struct FSurfaceShaderScalars
    {
        float Wetness_eff = 0.0f;
        float Eps_eff     = 0.0f;
    };

    /** Compose the two shader-side scalars from a resolved FSurfaceCondition list and
     *  the actor's baseline material ε. Pure-data extraction — no env query, no h_c.
     *  Called from both the diagnostic dump (slice 7 verify) and the per-actor MID push
     *  in ThermalSensor (slice 7 production).
     *  @param Conds            The resolved conditions, composed in order.
     *  @param MaterialEpsilon  The baseline ε; clamped to [0,1] before composing.
     *  @return Wetness_eff and Eps_eff as defined above. */
    static FSurfaceShaderScalars ResolveSurfaceShaderScalars(
        const TArray<FSurfaceCondition>& Conds, float MaterialEpsilon);

protected:
    /**
     * Line-of-sight visibility [0..1] from a source component toward a receiver
     * world location. Traces the source's `OcclusionSamplePattern` rays
     * (component-relative offsets; default a single centre-to-centre ray)
     * toward `EndW` on ECC_Visibility, ignoring the source's owner and
     * `OwnerB`, walking each ray's path occluder by occluder:
     *   - an actor with a UThermalOccluderComponent attenuates the ray by its
     *     ComputeTransmissionFactor(chord-from-bounds, 1.0 m reference)
     *   - any other actor in the path -> that ray is fully blocked (factor 0)
     * Ray factors are averaged across the bundle. A clear path returns 1.0.
     * When bLog is set, the first time an UNMAPPED actor blocks a given
     * (source-owner, OwnerB, blocker) triple a one-time Warning is emitted
     * (deduped via WarnedUnmappedOccluders) so silent pair-zeroing surfaces.
     */
    float ComputeOcclusionFactor(const UThermalObjectComponent* A,
                                 const FVector& EndW,
                                 AActor* OwnerB,
                                 bool bLog = true);
    /** Convenience: source component A to receiver component B (uses B's
     *  component location and ignores B's owning actor). Used by StepODE. */
    float ComputeOcclusionFactor(const UThermalObjectComponent* A,
                                 const UThermalObjectComponent* B,
                                 bool bLog = true);

    /**
     * Visibility [0..1] of the directional sun source from a receiver
     * component: traces a long ray (~100 km — sun "at infinity") from the
     * receiver toward `Sun->GetEffectiveDirectionOrPosition()` and walks any
     * occluders via TraceOcclusionRay (tagged ones attenuate, untagged ones
     * block), ignoring the receiver's and the sun's owning actors. Returns 1.0
     * if `Sun` is null or not Directional. This is the first time the *bulk*
     * thermal model respects sun-shadowing (the per-pixel sun-shade does cos
     * theta but never checked for occluders). (M3.10.6b.)
     */
    // NOT public, and deliberately so: this TRACES (no cache — one centre ray per call, and up
    // to 32 sub-rays in the positional-pair form). It was briefly promoted on 2026-09-20 so the
    // sensor could read a bound actor's sun visibility at capture time; that was a SECOND trace
    // of geometry the solver had already traced, and the two could disagree. The solve now
    // publishes its result on the component (`LastSolvedSunVisibility`) and the render half
    // reads that. One trace, one number.
    float ComputeDirectionalVisibility(const UThermalObjectComponent* Receiver,
                                       const UThermalObjectComponent* Sun);

    /** (A-owner|B-owner|blocker) name triples already warned about an unmapped
     *  occluder. Cleared by RescanWorldForThermalTags so a fresh scene config
     *  re-emits the diagnostics. */
    TSet<FString> WarnedUnmappedOccluders;

    /** Latch for the `[NoSun]` Warning below — one per world, re-armed by
     *  RegisterThermalObject when a DIRECTIONAL component registers (a sun that arrives
     *  late is a fixed scene, and a scene that loses its sun again deserves to be told
     *  again). `mutable` because the resolve path that notices is const. */
    mutable bool bWarnedNoDirectionalSource = false;

    /** True when anything in this world would actually consume a solar term: a registered
     *  NON-directional component, or a released (unpinned) level. A world holding only the
     *  sun rig, or only declared pins, is asking nothing of the sun and must stay silent. */
    bool HasThermalContentNeedingSun() const;

    /** THE "this thermal scene has no sun" fence, emitted ONCE per world (see the latch).
     *  Called from the two solar resolvers — ResolveComponentInputs and ResolveLevelInputs —
     *  because the point is to fire when something thermal actually ASKED for the sun, not
     *  at world start: an empty world, or one still loading, is legitimately sunless.
     *
     *  NOTE: this is deliberately NOT the sun driver's business and fires whether or not a
     *  URsSunDriverComponent exists anywhere. That component's own warning covers the RIG
     *  side — "this driver is aiming lights RS cannot read" — and a scene with no sun rig at
     *  all has no driver to complain. Only the subsystem sees the whole world, so only the
     *  subsystem can say that every component and level is taking a zero solar share. */
    void WarnOnceIfSolarResolvedWithoutSun() const;

    /** Latch for the `[NoClimate]` Warning below — one per world, re-armed when a resolve finds
     *  the climate authored (a DefaultClimateProfile set, or an unbound profiled volume
     *  registered, after the warning). `mutable` because the resolve path that notices is const. */
    mutable bool bWarnedNoClimate = false;

    /** True when something chooses this world's climate everywhere: a DefaultClimateProfile, or a
     *  registered bUnbound AWeatherEnvironmentVolume with a ClimateProfile. A bounded volume with a
     *  profile covers only its region, so it does not count.
     *  @return Whether the world's climate is authored. */
    bool IsClimateAuthored() const;

    /** The "this world has no climate" fence (ADR-0048 decision 12), emitted ONCE per world (see
     *  the latch) from GetEnvironmentAtHour, when the environment is first resolved — the moment
     *  something asks, as for `[NoSun]`. The message stands on its own: a stencil-only scene
     *  resolves no thermal object, so `[NoSun]` may never fire beside it. */
    void WarnOnceIfNoClimateAuthored() const;

    // ------------------------------------------------------------------------
    // Sun-POV depth shadow-map (ADR-0014, S09 slice-2) — lazily created
    // ------------------------------------------------------------------------

    /** Hidden host actor carrying the sun-shadow depth capture component.
     *  Spawned on first RenderSunShadowDepthForView, destroyed in Deinitialize. */
    UPROPERTY(Transient)
    TObjectPtr<AActor> SunShadowHostActor;

    /** The sun-POV orthographic SCS_SceneDepth capture. Renders into the shared
     *  RT asset (SunShadowRTPath) that the thermal material samples. */
    UPROPERTY(Transient)
    TObjectPtr<USceneCaptureComponent2D> SunShadowCapture;

    /** The past shadow maps of the sensors with shadow memory (RS ADR-0059) and the rain cover of those that draw wet surfaces (RS
     *  ADR-0066); null while no sensor needs either. */
    UPROPERTY(Transient)
    TObjectPtr<URsThermalShadowHistory> ShadowHistory;
    /** Give ShadowHistory and its memory back once neither kind of sensor uses it. */
    void ReleaseShadowHistoryIfUnused();

    /** Lazily spawn + configure the sun-shadow capture (and bind its RT). Returns
     *  false if the RT asset can't be loaded (capture is then a no-op). */
    bool EnsureSunShadowCapture();
};
