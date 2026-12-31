// ThermalEquilibrium.h — THE Tier-1 equilibrium, as a pure free function.
//
// Surface-state contract §4: there is exactly ONE equilibrium implementation and it
// takes inputs, not a world. `UThermalWorldSubsystem::ComputeEquilibriumTemp_C` is a
// RESOLVER that gathers these inputs from the component/environment and calls in here.
// Ref: docs/references/RESEARCH_tier1_reference_model.md §§2-6 (the thermal host project);
// golden scenarios S1-S7 (§9) are covered by ThermalEquilibriumGoldenTests.cpp.
#pragma once

#include "CoreMinimal.h"

/**
 * R10 (M3.10.8) forced-convection fit constant:
 *
 *   h_c_effective = h_natural + M · K · |v_rel|^0.8      K = 5 W/(m²·K)·(m/s)^-0.8
 *
 * M is the per-object shape multiplier (FThermalEqInputs::ForcedConvectionMultiplier, 1 = the
 * fit as it stands).
 * (turbulent-flat-plate fit; see ComputeEffectiveConvectionCoeff in
 * ThermalWorldSubsystem.cpp for the full engineering note and refs). Lives here
 * because the pure equilibrium needs it too — one definition, two callers.
 */
REALISTICSENSORS_API extern const float GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8;

namespace RS::Thermal
{
    /**
     * Mean of the material's sun pattern `max(0, cos theta)` over an ISOTROPIC set of
     * surface normals: integrating cos theta over the lit hemisphere and dividing by the
     * full sphere gives pi / 4pi = 1/4 exactly. Ref: Lambert's cosine law over a
     * uniformly-oriented normal distribution.
     *
     * `M_ThermalPass` adds `SolarGain_C * saturate(N.Sun) * Vis` per pixel; the LEVEL
     * (the key's bulk temperature) already carries the mean solar share, so the pattern
     * must be made zero-mean about the level by subtracting this number (surface-state
     * contract section 3 item 2; audit section 2 — the material graph's inline `-0.25`
     * IS this constant, and Task 9 relocates it into the pushed `PatternMean` parameter).
     *
     * CORRECT ONLY for the isotropic-mesh geometry class. The LANDSCAPE does not use this
     * constant: its line of the table carries, per capture, the MEASURED mean of
     * `saturate(N.Sun)` over its actual terrain surface
     * (`UThermalWorldSubsystem::ComputeLandscapeSunPatternMean`, contract section 12
     * item 1). Flat ground reduces that measurement to `sin(elevation)`.
     */
    constexpr float IsotropicPatternMean = 0.25f;

    // ========================================================================
    // Air coupling — a material that trades heat with the air faster than a slab
    // (ADR-0029)
    // ========================================================================
    //
    // `h_c = 4 + 5·v^0.8` is a building-physics number for a FLAT SLAB. A leaf is a few
    // centimetres across, so its boundary layer is thin and it exchanges with the air
    // several times faster, from both faces — which is why real canopies read within a
    // degree or two of air while a slab-coupled one balances against the cold sky and
    // sits five degrees under it. `AirCouplingScale` is how many times the generic
    // exchange this material gets, and it enters the blend as ONE MORE WEIGHT toward
    // T_air: `h_x = (scale − 1)·h_c`. Ref: ADR-0029's appendix
    // §7 (`h ≈ 8–11·sqrt(u/d)` per one-sided leaf area, both faces exchanging; 45 broadleaf
    // / 75 needle-scrub at the 1.5 m/s reference against the generic 10.9).

    /** The lower clamp: 1 is "a flat slab", and BELOW 1 would be a NEGATIVE weight in
     *  the blend — not a sheltered surface but a term that pulls T_eq away from every
     *  input at once, and at scale < 1 − W_env/h_c an inverted (negative) total weight.
     *  A genuinely sheltered surface is a lower WIND, which the `v^0.8` law already
     *  carries. ADR-0029 decision 1. */
    constexpr float MinAirCouplingScale = 1.0f;

    /** The upper clamp. The research note's widest cited range is 50–150 W/m²K for a
     *  needle canopy against a reference 10.9 — about ×14 at its top — so 20 admits every
     *  coefficient the note supports and refuses a typo'd 700. */
    constexpr float MaxAirCouplingScale = 20.0f;

    // ========================================================================
    // Ground heat storage — force-restore (ADR-0028)
    // ========================================================================
    //
    // A surface that sits ON ground trades heat with the soil under it: it banks heat
    // by day and gives it back at night. The cheap standard model is FORCE-RESTORE
    // (Bhumralkar 1975; Deardorff 1978; Dickinson 1988): ONE extra conductance from the
    // surface toward a slowly-moving deep temperature `T_d`, plus one state equation for
    // `T_d` itself. One authored number per key — the soil's thermal inertia
    // `P = sqrt(k·rho·c)` in tiu (J m^-2 K^-1 s^-1/2) — fixes both coefficients.
    //
    // Ref: ADR-0028's appendix §7.1-7.2
    // (Dickinson 1988 Eq. 6 multiplied by lambda/D_1; the identification of his damping
    // `a` with our `h_c + F·h_r` is that note's own derivation and is marked so there).
    // The exactness proof is for the DIURNAL harmonic about constant coefficients only
    // (note §4.3 / §7.6: after a 1-hour shadow the model reads 2-4 K too warm).

    /** The diurnal angular frequency, 2*pi / 86400 s. Everything below is a function of it. */
    constexpr float DiurnalOmega_rad_per_s = 7.2722052e-5f;

    /** The restore time constant of `T_d` itself — one day (ISBA / Noilhan & Planton 1989
     *  form; note §7.3). `T_d` converges to the running daily MEAN of `T`, which is why the
     *  ground term cannot move the daily-mean surface temperature, only compress the swing
     *  about it. */
    constexpr float DeepRestoreTau_s = 86400.0f;

    /** The ceiling on an authored ground inertia, tiu. Oke (1987) Table 2.1's densest
     *  entries are saturated soil ~2550 and stone ~2220 (research note §5), so 5000 is
     *  roughly twice anything real — wide enough to admit every handbook material and
     *  narrow enough to refuse a typo or a unit mix-up. It is the same number
     *  `FMaterialThermal::GroundThermalInertia_tiu`'s UPROPERTY meta clamps to; this is
     *  where the runtime enforces it, because a tag, a Blueprint or a data asset built in
     *  code never passes through that meta. */
    constexpr float MaxGroundInertia_tiu = 5000.0f;

    /**
     * THE one sanitiser for an authored ground inertia. Non-finite or negative is not a
     * thermal inertia — it is a corrupted or un-authored read — and the honest answer is
     * "no ground beneath this key", which is a physical statement (ADR-0028 decision 5).
     *
     * `+Inf` is the case that makes this load-bearing rather than tidy: it would give
     * `h_g = Inf`, an infinite total weight, and a NaN `T_eq` that spreads to every
     * consumer of that level. Harmless while only `Config.LandscapeThermal` set P, which
     * no one types by hand; ADR-0029 decision 4 opened the term to CONTENT-authored mesh
     * levels, so the guard stops being hypothetical.
     *
     * @param Raw  The authored ground inertia P, tiu (J m^-2 K^-1 s^-1/2).
     * @return 0 when Raw is non-finite or <= 0; otherwise Raw capped at MaxGroundInertia_tiu
     *         (5000), tiu.
     */
    FORCEINLINE float SanitizeGroundInertia_tiu(float Raw)
    {
        if (!FMath::IsFinite(Raw) || Raw <= 0.0f) { return 0.0f; }
        return FMath::Min(Raw, MaxGroundInertia_tiu);
    }

    /**
     * THE one sanitiser for an authored air-coupling scale, shared by the blend and by the
     * LEVEL IDENTITY tuple so the two cannot disagree about what a material IS.
     *
     * Two different jobs, one answer. In `ComputeEquilibrium_C` it keeps `h_x` finite and
     * non-negative. In `FMaterialThermal::GetLevelTuple` it keeps the quantiser honest:
     * quantising the RAW value sends NaN and Inf through `RoundToInt` (formally undefined),
     * and — worse because it is silent — gives 75 and 20 two different levels and two
     * different pooled MIDs when they are the SAME physics, since the blend clamps both to
     * 20. Same for 0.5 and 1. Two copies of this rule would be exactly the drift the
     * surface-state contract's "one spelling" exists to stop.
     *
     * NON-FINITE FALLS TO THE NEUTRAL, NOT THE CEILING. Measured, not assumed: UE's
     * `FMath::Clamp` hands a NaN back as the MAXIMUM (the automation probe that removed this
     * guard read `air_extra_h_w_per_m2k` = 218.0 = 20 × 10.9, not a NaN), so leaning on the
     * clamp would turn a corrupted read into the most tightly-coupled material there is —
     * a surface pinned to air. The flat slab is the honest answer to "I do not know".
     *
     * @param Raw  The authored air-coupling scale, dimensionless.
     * @return MinAirCouplingScale (1) when Raw is non-finite; otherwise Raw clamped to
     *         [MinAirCouplingScale, MaxAirCouplingScale] = [1, 20].
     */
    FORCEINLINE float SanitizeAirCouplingScale(float Raw)
    {
        if (!FMath::IsFinite(Raw)) { return MinAirCouplingScale; }
        return FMath::Clamp(Raw, MinAirCouplingScale, MaxAirCouplingScale);
    }

    /**
     * The forced-convection shape multiplier as the blend consumes it
     * (FThermalEqInputs::ForcedConvectionMultiplier): never negative — a negative forced term
     * would be a negative coefficient — and 1, the fit as it stands, for a value that is not
     * finite, for the reason SanitizeAirCouplingScale gives: a Blueprint, a tag or a test can
     * write the field directly, and "I do not know" must not become no convection or an
     * infinite one. No upper bound: none is known for a shape. The ONE sanitiser: the pure
     * equilibrium and the component resolver both go through it, so the wire reports what the
     * blend used. Test: RealisticSensors.Thermal.ForcedConvectionMultiplier.
     *
     * @param Raw  The authored multiplier, dimensionless.
     * @return 1 when Raw is non-finite; otherwise Raw floored at 0.
     */
    FORCEINLINE float SanitizeForcedConvectionMultiplier(float Raw)
    {
        if (!FMath::IsFinite(Raw)) { return 1.0f; }
        return FMath::Max(Raw, 0.0f);
    }

    /** Surface-to-ground conductance `h_g = P·sqrt(omega/2)` [W m^-2 K^-1] — the ground's
     *  weight in the equilibrium blend. 6.030e-3 per tiu; P = 1000 gives 6.03.
     *  Ref: note §7.2. A non-positive P means "no ground beneath this key" and returns 0,
     *  which is the no-ground model exactly (every existing number is then bit-identical).
     *  @param GroundInertia_tiu  P, tiu; sanitised first (SanitizeGroundInertia_tiu).
     *  @return h_g, W m^-2 K^-1; 0 when the sanitised P is 0. */
    FORCEINLINE float GroundConductance_W_per_m2K(float GroundInertia_tiu)
    {
        const float P = SanitizeGroundInertia_tiu(GroundInertia_tiu);
        return (P > 0.0f) ? P * FMath::Sqrt(0.5f * DiurnalOmega_rad_per_s) : 0.0f;
    }

    /** Does a key with this ground inertia get a ground term in the blend (`h_g > 0`)? That is a
     *  positive, finite inertia once sanitised (SanitizeGroundInertia_tiu) — the h_g the level resolver
     *  hands ComputeEquilibrium_C, which adds the T_d weight only for h_g > 0. Without one the blend
     *  never reads T_d, so a held deep temperature must not hold its surface.
     *  @param GroundInertia_tiu  P, tiu, as authored.
     *  @return True when GroundConductance_W_per_m2K(GroundInertia_tiu) > 0. */
    FORCEINLINE bool HasGroundTerm(float GroundInertia_tiu)
    {
        return GroundConductance_W_per_m2K(GroundInertia_tiu) > 0.0f;
    }

    /** Effective surface heat capacity `C_g = P/sqrt(2·omega)` [J m^-2 K^-1] — 82.92 per tiu.
     *  Ref: note §7.2. This is what makes tau DERIVED rather than chosen (decision 2).
     *  @param GroundInertia_tiu  P, tiu; sanitised first (SanitizeGroundInertia_tiu).
     *  @return C_g, J m^-2 K^-1; 0 when the sanitised P is 0. */
    FORCEINLINE float GroundCapacity_J_per_m2K(float GroundInertia_tiu)
    {
        const float P = SanitizeGroundInertia_tiu(GroundInertia_tiu);
        return (P > 0.0f) ? P / FMath::Sqrt(2.0f * DiurnalOmega_rad_per_s) : 0.0f;
    }

    /**
     * The time constant of a GROUND-COUPLED level: `tau = C_g / H`, with `H` the blend's
     * total conductance (`FThermalEqDetail::WeightTotalWPerM2K`). ADR-0028 decision 2.
     *
     * The `Slow`/`Medium`/`Fast` inertia preset and `TauScale` do NOT apply to such a level:
     * keeping a tuned tau while adding `h_g` is the amplitude-only shortcut the research note
     * rejects (note §7.2) — it matches the diurnal amplitude but gets the PHASE wrong, leaving
     * peak ground temperature at solar noon instead of lagging it. Wind and coupled sources
     * still shorten tau, because they are in `H` — the same direction `TauScale` moves it.
     * P = 1000 at H ~ 22.8 gives ~61 min.
     *
     * P = 0 (no ground): the preset scaled by `TauScale`, exactly as before this ADR.
     *
     * @param GroundInertia_tiu   P, tiu; ground-coupled when SanitizeGroundInertia_tiu gives > 0.
     * @param PresetTau_s         The inertia preset's tau, s; used only when there is no ground.
     * @param TauScale            The blend's tau scale; used only when there is no ground.
     * @param WeightTotalWPerM2K  H, W/m²K; floored at KINDA_SMALL_NUMBER; used only with ground.
     * @return tau in seconds: C_g / H with ground, else PresetTau_s * TauScale. Not floored here
     *         (the caller floors it at 0.1 s).
     */
    FORCEINLINE float LevelTau_s(float GroundInertia_tiu, float PresetTau_s, float TauScale,
                                 float WeightTotalWPerM2K)
    {
        if (SanitizeGroundInertia_tiu(GroundInertia_tiu) > 0.0f)
        {
            const float H = FMath::Max(WeightTotalWPerM2K, (float)KINDA_SMALL_NUMBER);
            return GroundCapacity_J_per_m2K(GroundInertia_tiu) / H;
        }
        return PresetTau_s * TauScale;
    }

    /**
     * A key's solar share as a temperature (ADR-0027 decision 1):
     *
     *     DeltaSolar_C = SolarBulkGain_C · α · SunVis · m · sin(elev)^(k−1)
     *
     * ONE spelling, because there are two callers who must not drift: the LIVE resolver
     * (`UThermalWorldSubsystem::ResolveLevelInputs`, at the current sun) and ADR-0028's `T_d`
     * SEED (at each of 24 sampled hours). The seed used to re-type this expression, which is
     * how a clamp or a floor gets fixed in one place only — the α clamp, the `k ≥ 1` floor and
     * the "sun at or below the horizon contributes nothing" rule all live here now.
     *
     * `SinElev` is the sine of the solar elevation (≤ 0 ⇒ the whole term is 0). `SunVis` is 1
     * for every LEVEL by contract §3 — per-pixel sun-shade is the material's — and is a
     * parameter only so a component caller cannot be tempted to re-type it either.
     *
     * @param SolarBulkGain_C          The environment's solar bulk gain, °C.
     * @param SolarAbsorptivity        α, clamped to [0, 1] (a NaN reads 1).
     * @param ShapeFactorM             m, the key's mean sun-incidence factor; not clamped.
     * @param SinElev                  The sine of the solar elevation; <= 0 gives 0.
     * @param SolarElevationExponentK  k, floored at 1 (a NaN reads 1).
     * @param SunVis                   The sun visibility, 1 for a level; not clamped.
     * @return SolarBulkGain_C · α · SunVis · m · SinElev^(k−1), °C; 0 when SinElev <= 0.
     */
    FORCEINLINE float SolarDeltaT_C(float SolarBulkGain_C, float SolarAbsorptivity,
                                    float ShapeFactorM, float SinElev,
                                    float SolarElevationExponentK, float SunVis = 1.0f)
    {
        if (SinElev <= 0.0f) { return 0.0f; }
        const float K     = FMath::Max(SolarElevationExponentK, 1.0f);
        const float Alpha = FMath::Clamp(SolarAbsorptivity, 0.0f, 1.0f);
        return SolarBulkGain_C * Alpha * SunVis * ShapeFactorM * FMath::Pow(SinElev, K - 1.0f);
    }

    /** One restore step for the deep temperature: `T_d <- T + (T_d − T)·exp(−dt/tau_d)`
     *  (note §7.4). A contraction for any dt > 0, so the split scheme T-then-T_d is
     *  unconditionally stable — no step-size rule anywhere.
     *  @param TDeep_C     The deep temperature T_d now, °C.
     *  @param TSurface_C  The surface temperature T it relaxes toward, °C.
     *  @param Dt_s        The step, s; a negative or NaN one is taken as 0.
     *  @return The new T_d, °C, with tau_d = DeepRestoreTau_s (86400 s). */
    FORCEINLINE float StepDeep_C(float TDeep_C, float TSurface_C, float Dt_s)
    {
        return TSurface_C + (TDeep_C - TSurface_C) * FMath::Exp(-FMath::Max(Dt_s, 0.0f) / DeepRestoreTau_s);
    }
}

/** Inputs to the one pure Tier-1 equilibrium (surface-state contract §4).
 *  A term a key cannot have resolves to its neutral value EXPLICITLY at the
 *  resolver — never implicitly inside this function. Units: °C, W/m²K, m², W/m². */
struct FThermalEqInputs
{
    // The LINEARISATION POINT, not just a reading: h_r = 4·ε·σ·T_m³ is taken about
    // T_m = mean(TSelfC, AirC), so the answer depends on where you asked from. A SEED must
    // therefore iterate T ← T_eq(T) to a fixed point, not evaluate once — that is what
    // UThermalWorldSubsystem::SeedLevelAtEquilibrium does, and taking it once made the cold
    // start path-dependent by up to ~0.7 °C. Also anchors the τ baseline.
    float TSelfC = 25.0f;
    float AirC = 25.0f;
    float SkyC = -10.0f;
    float FSky = 1.0f;           // sky-radiation form factor (ISO 13790 §11.4.6)
    float Eps = 0.95f;
    float HcNaturalWPerM2K = 4.0f;  // still-air baseline
    float VRelMps = 0.0f;        // |wind − object velocity|; forced-convection fit input
    // Per-object shape multiplier on the FORCED term only: h_c = h_natural + M·K·v^0.8
    // (UThermalObjectComponent::ForcedConvectionMultiplier; consumed through
    // RS::Thermal::SanitizeForcedConvectionMultiplier — floored at 0, 1 if not finite).
    // 1 is the flat-plate fit and bit-identical to the model without it; explicitly 1 for a
    // level, which has no such property. Test: RealisticSensors.Thermal.ForcedConvectionMultiplier.
    float ForcedConvectionMultiplier = 1.0f;
    float DeltaSolarC = 0.0f;    // SolarBulkGain_C · α · sunVis · elevFac, resolved upstream
    float QGenW = 0.0f;          // internal generation (Watts)
    float ASurfM2 = 1.0f;
    float SurfFluxWPerM2 = 0.0f; // Σ(EnergyBalanceFlux · Coverage); evap negative
    float SourceCouplingSumM2 = 0.0f;    // Σ_i(Coupling_i · Vis_i)         [m²]
    float SourceCouplingTSumM2C = 0.0f;  // Σ_i(Coupling_i · Vis_i · T_i_C) [m²·°C]
    float TClampC = TNumericLimits<float>::Max();  // snow cold-layer clamp (min-composed upstream)
    // ---- ground heat storage (ADR-0028 decision 1) ----
    // One more CONDUCTANCE in the blend, toward the ground beneath this key, exactly as a
    // coupled source already is. `h_g = 0` is the no-ground model and reproduces every
    // pre-ADR number bit-for-bit — which is what keeps ThermalEquilibriumGoldenTests.cpp
    // untouched. Resolved from `FMaterialThermal::GroundThermalInertia_tiu` by the level
    // resolver; explicitly 0 for a component (contract §4: no implicit neutrals inside).
    float GroundHWPerM2K = 0.0f;         // h_g = P·sqrt(ω/2)               [W/m²K]
    float TDeepC = 0.0f;                 // T_d, the level's own deep temperature [°C]
    // ---- air coupling (ADR-0029 decision 1) ----
    // How many times the generic flat-slab air exchange this material gets. The SCALE
    // rides here rather than the resolved extra weight `h_x`, because `h_x = (scale−1)·h_c`
    // and `h_c` is the WIND-AUGMENTED coefficient the pure function forms — a resolver that
    // built `h_x` would have to re-type `4 + 5·v^0.8`, which is the second physics contract
    // §4 exists to forbid. The pure function forms it and REPORTS it
    // (`FThermalEqDetail::AirExtraHWPerM2K`). 1 adds a zero weight and is bit-identical to
    // the pre-ADR model. Clamped to [1, 20] inside, not here: a tag or a Blueprint can set
    // this field past the UPROPERTY's editor clamp.
    float AirCouplingScale = 1.0f;       // dimensionless, [1, 20]
    // ---- the authored bias (ADR-0033 "The offset double-count", 2026-09-24) ----
    // `FMaterialThermal::BulkTempOffset_C`: "this surface runs N K above its balance", i.e. a
    // constant internal source calibrated at the reference exchange — `Q = W_env·N`, exactly as
    // `DeltaSolarC` is `S/W_env`. So it enters the blend the way the solar rise does, inside the
    // `W_env` term, and every weight OUTSIDE `W_env` (the ground `h_g`, the air coupling `h_x`)
    // dilutes it by `W_env/H` like any source. It used to be added to the ANSWER instead, which
    // on a ground-coupled level counted it twice: the `T_d` seed carried it, the ground weight
    // returned `h_g/H` of it, and the offset was then added again on top (S07's rocks: +20.69 °C
    // for an authored 15). With no extra weight the two spellings are bit-identical — fenced by
    // `RealisticSensors.Thermal.Ground.OffsetCountedOnce`. Resolved from the level's material by
    // the level resolver (so the seed's 24 hourly samples carry it too); explicitly 0 for a
    // component, which carries no `FMaterialThermal` to author one (contract §4).
    float BulkTempOffsetC = 0.0f;        // °C, a source expressed at the reference exchange
    // ---- a film of rain (RS ADR-0066) ----
    // Two more CONDUCTANCES in the blend, as the ground is one: the evaporation, linearised at the present temperature
    // (its slope, and where that line is zero), and the rain that falls and is warmed. 0 adds nothing to either accumulator
    // and is bit-identical to the model without them. Set by RS::Thermal::Wet::BalanceOf for a level's wet twin; explicitly 0
    // for a dry level and for a component, whose evaporation is a flux (SurfFluxWPerM2).
    float EvapHWPerM2K = 0.0f;           // [W/m²K]
    float EvapTC = 0.0f;                 // [°C]
    float RainHWPerM2K = 0.0f;           // rain rate · c_water               [W/m²K]
    float RainTC = 0.0f;                 // the rain's own temperature        [°C]
};

/** What the one blend DID, beside producing a temperature (ADR-0028 decisions 1/2/6).
 *  Everything here is a by-product of weights the equilibrium already formed — nothing
 *  is recomputed, so a reader of these numbers cannot disagree with the solve. */
struct FThermalEqDetail
{
    /** `H` — the blend's total conductance, W/m²K. τ for a ground-coupled level is
     *  `C_g / H` (RS::Thermal::LevelTau_s). */
    float WeightTotalWPerM2K = 0.0f;

    /** `W_env / H`: the fraction of a solar input — or of the authored offset, which enters
     *  the same way since ADR-0033's offset fix — that survives the blend. It is 1 for a
     *  key with no ground term and no coupled sources — which is every level before this
     *  ADR, and every mesh level after it. Adding a conductance shrinks the solar rise
     *  from `S/(h_c + F·h_r)` to `S/H`, and a material PATTERN about that level has to
     *  shrink by the same factor or its shaded end leaves the no-sun equilibrium
     *  (ADR-0027 decision 6; S14 referees it). */
    float SolarDilution = 1.0f;

    /** `DeltaSolarC · SolarDilution` — the solar rise `T_eq` actually carries, °C. The
     *  REALISED rise, as against the resolver's `DeltaSolarC` input. */
    float SolarRiseC = 0.0f;

    /** `h_x = (AirCouplingScale − 1)·h_c` — the EXTRA air conductance this material got
     *  beyond the flat-slab law, W/m²K (ADR-0029 decision 1). Formed here because `h_c`
     *  is formed here; 0 at scale 1. Reported so a reader can see the coefficient the
     *  blend actually used (`h_c + h_x` is the material's effective air exchange) rather
     *  than re-deriving it from the scale and a wind speed. */
    float AirExtraHWPerM2K = 0.0f;
};

/** THE equilibrium — pure, no component pointer (contract §4). Optionally
 *  returns the τ scale (W_baseline / W_actual, clamped [0.01, 1]) and the
 *  blend's own bookkeeping (ADR-0028).
 *  A non-finite equilibrium (a NaN or an infinite input reached the blend) is returned as it is
 *  — NaN, +inf or -inf — past the snow clamp: `Min(NaN, TClampC)` and `Min(+inf, TClampC)` would
 *  be TClampC, FLT_MAX °C with no clamp set and 0 °C under snow, a valid-looking answer. This pure function is honest about it; it is the CALLER that
 *  must not store it. UThermalWorldSubsystem keeps a level's or a component's LAST value when a
 *  step would make it non-finite and logs one Error naming the bad input
 *  (RS::Thermal::FirstNonFiniteInput), and a steady-state solve with a held value reports not
 *  converged (owner's decision, 2026-11-01). Tests: RealisticSensors.Thermal.Equilibrium.NaNStaysNaN
 *  (this function), RealisticSensors.Thermal.NonFiniteHold.* (the hold).
 *  @param In           The resolved inputs (units on FThermalEqInputs). Eps is clamped to
 *                      [0, 1] (a NaN reads 1), ForcedConvectionMultiplier and AirCouplingScale
 *                      go through their sanitisers, GroundHWPerM2K, EvapHWPerM2K and RainHWPerM2K
 *                      are floored at 0 and ASurfM2 at 1e-3 m².
 *  @param OutTauScale  When not null, receives W_baseline / H clamped to [0.01, 1], where
 *                      W_baseline = h_c_natural + h_r (no wind) and H is the blend's total
 *                      weight.
 *  @param OutDetail    When not null, receives H, SolarDilution (W_env / H), SolarRiseC and
 *                      AirExtraHWPerM2K.
 *  @return T_eq in °C, capped above at In.TClampC; the non-finite value itself when T_eq is not
 *          finite, whatever TClampC is. */
REALISTICSENSORS_API float ComputeEquilibrium_C(const FThermalEqInputs& In,
                                                float* OutTauScale = nullptr,
                                                FThermalEqDetail* OutDetail = nullptr);

/** One relaxation step toward T_eq (reference model eq. 11).
 *  @param T_C          The temperature now, °C.
 *  @param TEq_C        The equilibrium it relaxes toward, °C.
 *  @param TauPreset_s  The time constant, s.
 *  @param TauScale     Multiplies TauPreset_s; the product is floored at 0.1 s (a NaN product
 *                      stays NaN: FMath::Max(0.1f, NaN) is NaN).
 *  @param Dt_s         The step, s. Not clamped here, unlike StepDeep_C: a negative one moves
 *                      T away from TEq_C.
 *  @return TEq_C + (T_C − TEq_C)·exp(−Dt_s / tau), °C. */
REALISTICSENSORS_API float StepLevel_C(float T_C, float TEq_C, float TauPreset_s, float TauScale, float Dt_s);

namespace RS::Thermal
{
    /** How much more of the sun the absorption twin takes up than the surface it belongs to (ADR-0058). */
    inline constexpr float AbsorptionTwinStep = 0.05f;

    /**
     * The inputs of a surface's absorption twin (ADR-0058): the same surface with AbsorptionTwinStep more absorptivity,
     * at the temperatures the twin has reached. A solve evaluates its one equilibrium a second time with these.
     * NOTE: the absorptivity is not clamped at 1: the solar rise is linear in it, and a twin of a black surface needs
     * the same step as any other.
     * @param In              The surface's own resolved inputs, TSelfC and TDeepC its temperatures.
     * @param SolarPerAlphaC  The surface's solar rise per unit of absorptivity, °C (the resolver's).
     * @param Slope_C         The twin's surface temperature above the surface's, per unit of absorptivity, °C.
     * @param DeepSlope_C     The same for the deep temperature, °C.
     * @return The twin's inputs.
     */
    FORCEINLINE FThermalEqInputs AbsorptionTwinInputs(const FThermalEqInputs& In, float SolarPerAlphaC, float Slope_C,
                                                      float DeepSlope_C)
    {
        FThermalEqInputs Twin = In;
        Twin.TSelfC      += AbsorptionTwinStep * Slope_C;
        Twin.TDeepC      += AbsorptionTwinStep * DeepSlope_C;
        Twin.DeltaSolarC += AbsorptionTwinStep * SolarPerAlphaC;
        return Twin;
    }
}

namespace RS::Thermal
{
    /**
     * Which input made an equilibrium non-finite — the name UThermalWorldSubsystem's hold Error
     * gives. Every float field of FThermalEqInputs is checked, in declaration order, whether or
     * not the blend sanitises it (a NaN `Eps` reads 1 there, but it is still not a number, and
     * the Error is for a person looking for the bad input). Test:
     * RealisticSensors.Thermal.Equilibrium.FirstNonFiniteInput.
     *
     * @param In  The resolved inputs.
     * @return The field's name (e.g. TEXT("BulkTempOffsetC")) of the first input that is NaN or
     *         infinite; nullptr when every input is finite.
     */
    REALISTICSENSORS_API const TCHAR* FirstNonFiniteInput(const FThermalEqInputs& In);
}
