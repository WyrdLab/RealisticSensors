// ThermalLevelRegistry.h — the per-key thermal LEVEL registry types
// (surface-state contract §§2/5).
//
// After P3 no sensor owns thermal state: a bulk temperature lives here, keyed by
// value-identity, pinned or released, advanced on the ONE thermal clock
// (`UThermalWorldSubsystem::GetThermalSeconds`) through the pure
// `ComputeEquilibrium_C` / `StepLevel_C` pair in `Thermal/ThermalEquilibrium.h`.
//
// The registry itself lives on `UThermalWorldSubsystem` (Control/ThermalWorldSubsystem.h);
// this header only defines the key and the value.
#pragma once

#include "CoreMinimal.h"
#include "Misc/Optional.h"
#include "Thermal/MaterialThermal.h"   // FMaterialThermal — the per-key material bundle
#include "ThermalLevelRegistry.generated.h"

/**
 * Whether an advance moves the force-restore DEEP temperature (ADR-0028 decision 3).
 *
 * The two are different KINDS of time and the distinction is load-bearing:
 *
 *  - `Advance` — REAL elapsed thermal time. `Tick` under a running clock,
 *    `advance_thermal_seconds`, `DiurnalSpinup`'s march. `T_d` relaxes toward the surface
 *    on its 24 h constant, which is what makes it the running daily mean.
 *  - `Hold` — a FICTITIOUS-TIME iteration toward "the equilibrium at this frozen hour"
 *    (`SolveSteadyState`). The iteration's steps are a numerical device, not hours of the
 *    day: `T_d` is a DAILY-MEAN history and cannot be advanced by them. Left advancing, it
 *    relaxes toward the frozen hour's surface, its own fixed point becomes `T_d == T` —
 *    where the ground conductance contributes nothing and the whole model cancels itself —
 *    and the answer comes out depending on how many iterations the tolerance happened to
 *    take. Measured before the fix, S14 at 185 × 600 s: `t_deep` 38.63 °C against a
 *    24-hour-mean seed of ~28, and the landscape level 2 °C off as a result.
 *
 * `SolveSteadyState` re-seeds `T_d` at entry (the seed is hour-free) and then holds it.
 */
enum class EThermalDeepAdvance : uint8
{
    Advance,
    Hold,
};

/** What owns a thermal level (surface-state contract §2). */
UENUM()
enum class EThermalLevelScope : uint8
{
    /** A `UThermalObjectComponent`. Kept for the future unification of the
     *  component registry with this one; unused by the level registry today. */
    Component,
    /** A stencil / segmentation class (`ClassId`). */
    Class,
    /** A material-library type (`Name`). */
    Type,
    /** A tagged per-actor override (`Name` = the actor's `RS_Name:` tag value, else its
     *  FName — ADR-0024: the tag is the addressable identity and survives cooking). */
    ActorOverride,
    /** The one landscape level. */
    Landscape,
};

/**
 * Value-identity key for a thermal level — hashable, and deliberately carrying NO
 * object pointers: a weak pointer in a map key goes stale silently, and the map
 * then holds a level nothing can ever address again.
 *
 * `Name`: the type name (Type); for ActorOverride the actor's `RS_Name:` tag value,
 * else its FName (ADR-0024); NAME_None otherwise.
 * `ClassId`: the Class scope only, 0 otherwise.
 * `Actor`: a MEMBER level (ADR-0027 decision 2b) — see below. NAME_None otherwise.
 */
USTRUCT()
struct REALISTICSENSORS_API FThermalLevelKey
{
    GENERATED_BODY()

    /** What owns the level: a stencil class, a library type (the default), a tagged actor, or the
     *  landscape. The registry does not use Component. */
    UPROPERTY()
    EThermalLevelScope Scope = EThermalLevelScope::Type;

    /** The type name for a Type key; for an ActorOverride key the actor's RS_Name: tag value, else
     *  its FName (ADR-0024); NAME_None otherwise. Compared ignoring case, as FNames are. */
    UPROPERTY()
    FName Name = NAME_None;

    /** The stencil class id for a Class key (class 0 is the ambient level); 0 on every other scope. */
    UPROPERTY()
    uint8 ClassId = 0;

    // MEMBER levels (ADR-0027 decision 2b). For Scope Class or Type, a NON-None `Actor` names
    // ONE actor that renders through that class/type — the actor's ADDRESSABLE name per ADR-0024
    // (`RS_Name:` tag value, else the cook-stable FName; `RS::Thermal::MakeActorKeyName` is
    // the one spelling of that rule). Such a key is the level of THAT ACTOR's surface: its own
    // mean incidence `m` (measured, or the isotropic 0.25 of a body that cannot be: skeletal, no
    // baked sun table), its own probe, its own MID, registered with the TYPE's material bundle.
    //
    // NAME_None on a Class/Type key is the POOLED key: the level of what draws through the pooled
    // MID (objects with no actor, as a world packed by FastGeo has; terrains; a bound actor's
    // typed slots) — flat
    // `m = sin(elev)`, `bShapeMeasured = false`, and the pooled MID's `PatternMean` is that same
    // `m` (UThermalSensor::SharedSetPatternMean; ADR-0027 2b, amended 2026-12-21).
    //
    // NAME_None on every other scope. An ActorOverride key already names its actor in `Name`;
    // a member key and an ActorOverride key never coexist on the same actor (the bind path wins
    // and no member MID is minted for a bound actor).
    //
    // NOTE (the S14 incident this exists for): before 2b a class/type key took the AREA-WEIGHTED
    // mean of its members, so S14's Stone type — a sphere and a 30 × 24 m wall behind the camera
    // — handed the sphere the WALL's level (+0.74 °C residual once the azimuth swept). A ball and
    // a sheet of the same material must not read the same level; each member now owns its own.
    //
    // Ref: ADR-0027 2b.
    /** The member actor. For a Class or Type key, the addressable name of one actor that renders
     *  through that class or type (its RS_Name: tag value, else its FName: MakeActorKeyName); the
     *  level is then that actor's own. NAME_None for the pooled key and on every other scope. */
    UPROPERTY()
    FName Actor = NAME_None;

    bool operator==(const FThermalLevelKey& O) const
    {
        return Scope == O.Scope && Name == O.Name && ClassId == O.ClassId && Actor == O.Actor;
    }
};

/** Hash of a level key, for TMap/TSet.
 *  @param K  The key.
 *  @return HashCombine over Scope, Name, ClassId and Actor. The FName hashes ignore case, as
 *          FThermalLevelKey::operator== does. */
FORCEINLINE uint32 GetTypeHash(const FThermalLevelKey& K)
{
    return HashCombine(HashCombine(HashCombine(GetTypeHash((uint8)K.Scope), GetTypeHash(K.Name)),
                                   GetTypeHash(K.ClassId)),
                       GetTypeHash(K.Actor));
}

/** A level where the rain falls on it (RS ADR-0066): the same surface with a film of water, which has lived the same history. The
 *  level itself stays the dry surface, as it is under a roof. Stepped by UThermalWorldSubsystem::AdvanceLevels after the level,
 *  with RS::Thermal::Wet::StepFilm; plain state. */
struct FThermalWetTwin
{
    /** The film, mm. A double, as RS::Thermal::Wet::StepFilm has it: what a deep puddle loses in one short step is less than a
     *  float of it can show. */
    double Water_mm = 0.0;

    /** The share of the surface that is wet, 0..1 (RS::Thermal::Wet::FResult::Share): while it rains the one the last step was taken
     *  with, else the one the film wets; the hand-set one where there is one (FThermalEnvironment::Wetness). */
    float WetShare = 0.0f;

    /** The surface temperature, °C; the level's own at a pinned or fixed level. */
    float T_C = 0.0f;

    /** The deep temperature, °C. */
    float T_deep_C = 0.0f;

    /** Its sun pattern over the level's: 1 at the first drop and where the temperature is given, else stepped as T_C is. */
    RS::Thermal::Wet::FSunFactors Sun;

    /** FThermalLevel::AbsorptionSlope_C and DeepAbsorptionSlope_C of the wet surface, °C per unit of the DRY surface's absorptivity. */
    float AbsorptionSlope_C = 0.0f;
    float DeepAbsorptionSlope_C = 0.0f;

    /** Is it being wetted now: by rain, or by a wetness set by hand? Else it dries. */
    bool bWetted = false;

    /** True while a step was not taken because it was not finite: the twin keeps its last values, as a level does. */
    bool bHoldingNonFinite = false;
};

/** One level per key (surface-state contract §§2/5). Plain state, no UObject. */
USTRUCT()
struct REALISTICSENSORS_API FThermalLevel
{
    GENERATED_BODY()

    /** The bulk temperature this key currently reads at, °C. */
    UPROPERTY()
    float T_C = 25.0f;

    /** While true the level is HELD at `PinnedT_C` — it consumes thermal time but
     *  does not integrate (contract §5). */
    UPROPERTY()
    bool bPinned = false;

    /** The held value, °C. Only meaningful while `bPinned`. */
    UPROPERTY()
    float PinnedT_C = 0.0f;

    // Per-key material behaviour (ε, α, τ preset, ...). Populated by the key's
    // creator (Task 8), not resolved here.
    /** The level's material values (ε, α, τ preset, ...), set by whatever registered the key and not
     *  resolved here. */
    UPROPERTY()
    FMaterialThermal Mat;

    /** `GetThermalSeconds()` at the last advance; < 0 = never advanced, so the
     *  next advance cold-starts at T_eq (dt 0). */
    UPROPERTY()
    double LastThermalSeconds = -1.0;

    /** Where this key samples the environment field (the component location, a
     *  sensor-set probe, or the landscape region centre). `bHasProbe == false`
     *  resolves the environment at `FVector::ZeroVector`. */
    UPROPERTY()
    FVector EnvProbeLocation = FVector::ZeroVector;

    /** Whether EnvProbeLocation was set. False: the environment is read at the world origin. */
    UPROPERTY()
    bool bHasProbe = false;

    // ========================================================================
    // Ground heat storage (ADR-0028) — the level's one slow state
    // ========================================================================

    /**
     * The DEEP temperature beneath this level, °C — the force-restore `T_d`, relaxing
     * toward the surface on a 24 h constant (`RS::Thermal::DeepRestoreTau_s`). It is the
     * running daily MEAN of this level's own surface temperature, which is why the ground
     * term compresses the diurnal swing without moving the daily mean (research note §7.3).
     *
     * Consumed only where `Mat.GroundThermalInertia_tiu > 0`; maintained on every released
     * level so the wire never reports an uninitialised number and so turning P on costs no
     * spin-up. SEEDED path-free at the 24-hour mean of this level's NO-GROUND equilibrium
     * (`UThermalWorldSubsystem::SeedDeepTemperature`), never integrated up from a history.
     *
     * NOTE (what one T_d per level means): it is the AREA-mean history of the surface the
     * key owns. Permanently shaded ground shares sunlit ground's warm `T_d`; per-pixel `T_d`
     * is not on offer in a per-level model. ADR-0028 "What this does NOT fix".
     */
    UPROPERTY()
    float T_deep_C = 0.0f;

    /** False until `SeedDeepTemperature` has run for this level. Distinguishes "the deep
     *  temperature is 0 °C" from "nobody has computed it yet" — the seed is path-free, so
     *  this is the only thing that makes `T_deep_C` readable at all. */
    UPROPERTY()
    bool bDeepSeeded = false;

    /**
     * `W_env / H` as the LAST SOLVE of this level used it — the factor the blend applied to
     * every zeroth-order input, solar included (`FThermalEqDetail::SolarDilution`).
     *
     * ONE SOURCE (ADR-0028 decision 6, the idiom `UThermalObjectComponent::LastSolvedSunVisibility`
     * established): a material pattern about this level must shrink by the same factor its
     * solar rise did, or the pattern's shaded end leaves the no-sun equilibrium the solver
     * just computed. The sensor READS this; it does not re-derive it.
     *
     * 1.0 until the first solve, and 1.0 forever for a level with no extra weight at all.
     * Since ADR-0029 there are two ways a MESH level gets one — a ground term under a road or
     * a boulder (decision 4) and an air coupling above 1 on foliage (decision 1) — so this is
     * no longer "the landscape's, and nothing else": every level-backed push multiplies by it
     * (decision 3). Coupled sources, the third extra weight, still resolve to an explicit zero
     * for a level (contract §4), so they move this only on a COMPONENT.
     */
    UPROPERTY()
    float LastSolvedSolarDilution = 1.0f;

    /** The τ the last advance of this level actually stepped with, seconds — `C_g/H` for a
     *  ground-coupled level (where the inertia PRESET does not apply) and `preset · TauScale`
     *  otherwise. Stored for the same reason as the dilution: `get_thermal_inputs` reports
     *  what the solve used, never a second derivation of it. 0 = never advanced. */
    UPROPERTY()
    float LastSolvedTau_s = 0.0f;

    // ========================================================================
    // Absorption twin (ADR-0058): what one more unit of absorptivity would have done
    // ========================================================================

    /** How much warmer this level would read per unit of solar absorptivity, °C: the difference between the level
     *  and its twin, which absorbs RS::Thermal::AbsorptionTwinStep more and has lived the same history (the same
     *  seeds, steps, tau, dilution and ground), over that step. So it lags the sun and fades after sunset as the
     *  level itself does. 0 at a pinned or fixed level. Read by the thermal camera for the colour of each pixel
     *  (FThermalConfig::AbsorptionDetailStrength); no solve reads it. */
    float AbsorptionSlope_C = 0.0f;

    /** The same slope of `T_deep_C`, °C per unit of absorptivity: the twin's own ground. Seeded only for a level with
     *  a ground term, the only one that reads it. */
    float DeepAbsorptionSlope_C = 0.0f;

    /** The same surface wet (RS ADR-0066). Set from the first rain at the level's probe until its water is gone and it is as warm
     *  as the level again (RS::Thermal::Wet::SameWithin_C); nothing in the level reads it. */
    TOptional<FThermalWetTwin> WetTwin;

    // ========================================================================
    // Non-finite hold (testbed 2.1i, the owner's decision 2026-11-01)
    // ========================================================================
    //
    // A step that would make a value non-finite (a NaN or infinite input reached the blend) is
    // not taken: the value keeps its LAST value and UThermalWorldSubsystem logs ONE Error naming
    // the bad input (RS::Thermal::FirstNonFiniteInput). These latches are that "one": set by the
    // hold, cleared when the value next steps finite, so a bad input that lasts a thousand ticks
    // is one Error, and the same bad input coming back later is a second. They also say what is
    // held RIGHT NOW, which is how AdvanceLevels counts held levels for SolveSteadyState (a held
    // value has not converged). Not saved: like the rest of this state, it is a run's.

    /** True while the surface state — `T_C`, `LastSolvedSolarDilution`, `LastSolvedTau_s` — is
     *  held at its last finite value. */
    bool bHoldingNonFinite = false;

    /** True while `T_deep_C` is held: its seed or its step would have been non-finite. A seed
     *  that is held leaves `bDeepSeeded` as it was, so a level never seeded stays unseeded (and
     *  the seed is retried on the next advance) rather than reading a NaN as a real seed. */
    bool bDeepHoldingNonFinite = false;
};
