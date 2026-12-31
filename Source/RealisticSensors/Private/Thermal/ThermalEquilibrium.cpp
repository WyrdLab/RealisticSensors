// ThermalEquilibrium.cpp — the single Tier-1 equilibrium (surface-state contract §4).
// The math here was extracted verbatim from UThermalWorldSubsystem::ComputeEquilibriumTemp_C;
// the subsystem now only RESOLVES inputs and calls in. Constants and clamps are
// unchanged from that origin; the blend accumulators stay double. One deliberate
// delta: the resolver folds per-source terms into two FLOAT sums before the one
// double add (the old loop added each source in double) — error is O(N·eps_f·term),
// well under 0.001 °C even at ~100 sources, i.e. inside float noise.
#include "Thermal/ThermalEquilibrium.h"

// See the header for the engineering note; definition lives here so both the pure
// equilibrium and the subsystem's ComputeEffectiveConvectionCoeff share one value.
const float GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 = 5.0f;

float ComputeEquilibrium_C(const FThermalEqInputs& In, float* OutTauScale /*=nullptr*/,
                           FThermalEqDetail* OutDetail /*=nullptr*/)
{
    // Stefan-Boltzmann constant [W m^-2 K^-4].
    constexpr float SigmaSB = 5.670374419e-8f;
    constexpr float TC2K = 273.15f;

    // ---- The combined air + sky + ground environment this object exchanges with ----
    // h_c : convective coefficient — still-air baseline plus the R10 forced term.
    // h_r : linearized longwave coefficient = 4·ε·σ·T_m³ ; T_m = mean(this object's
    //       current temp, air) in K. Ref: ASHRAE Fundamentals h_o = h_c + h_r;
    //       EN ISO 6946 R_se. (Linearizing T⁴ about T_m keeps Tier-1 a single
    //       exponential relaxation rather than a stiff quartic ODE — that's Tier-2.)
    const float Eps_A    = FMath::Clamp(In.Eps, 0.0f, 1.0f);
    const float T_self_K = In.TSelfC + TC2K;
    const float T_air_K  = In.AirC + TC2K;
    const float T_m_K    = 0.5f * (T_self_K + T_air_K);
    const float h_c_natural = In.HcNaturalWPerM2K;
    // Sanitised HERE as well as by the resolver, as the air-coupling scale is below: a Blueprint, a
    // tag or a test can write the field directly.
    const float ForcedMultiplier = RS::Thermal::SanitizeForcedConvectionMultiplier(In.ForcedConvectionMultiplier);
    const float h_c      = h_c_natural
        + GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 * ForcedMultiplier * FMath::Pow(In.VRelMps, 0.8f);
    const float h_r      = 4.0f * Eps_A * SigmaSB * T_m_K * T_m_K * T_m_K;
    const float W_env    = FMath::Max(h_c + h_r, (float)KINDA_SMALL_NUMBER);

    // Tier-1 τ-scale tracking. The mathematically-correct lumped-capacitance form is
    //   τ_eff = τ_preset · (H_baseline / H_actual)
    // where each H is a heat conductance (W/K) summed across all paths
    // (convection + sky/ground radiation + per-source radiation). The preset τ in
    // `RS_ThermalDynamic=` is calibrated to "calm air, no source coupling" — when
    // wind augments h_c or a hot source sits nearby, H_actual grows and τ_eff shrinks
    // proportionally. Ref: RESEARCH_tier1_tau_scaling.md (the M3.10.8 unit-consistency
    // audit that fixed the prior mixed W/m²K-vs-W/K blend).
    //
    // Units bookkeeping (everything per-area, W/m²K — multiply by A_surf to get W/K):
    //   - W_baseline       = h_c_natural + h_r          (no wind, calm air)
    //   - W_env (actual)   = h_c_eff + h_r              (wind-augmented)
    //   - Per-source w_i_pa = (h_r · Coupling · Vis) / A_surf_self
    const float A_self_m2  = FMath::Max(In.ASurfM2, 1e-3f);
    const float W_baseline = FMath::Max(h_c_natural + h_r, (float)KINDA_SMALL_NUMBER);

    // T_env = (h_c·T_air + h_r·F_sky·T_sky + h_r·(1−F_sky)·T_ground) / (h_c + h_r),  T_ground ≡ T_air.
    //
    // DEBT(physics): `T_ground ≡ T_air` IS THE SIMPLIFICATION, and since ADR-0032 the RENDER no
    // longer shares it. What a surface exchanges long-wave radiation with below its horizon is the
    // GROUND, which on M1 runs 15-25 K above air by day and below it at night — so the
    // `(1 − F_sky)` term here is systematically cold by day and warm by night for anything that is
    // not face-up. ADR-0032 decision 2 moved the reflected term in `ComputeTemperatureField` onto
    // the landscape level's temperature and deliberately did NOT move this one: the balance feeds
    // every level in the registry, so changing it moves every solved temperature in every scene at
    // once, which is ADR-0026's domain and its own staircase.
    //
    // The two therefore DISAGREE about what is under a surface, and the render is the one that is
    // right. The proper version reads the same landscape level `UThermalSensor::
    // ResolveLandscapeGroundTemperature_C` reads, with the same air fallback where there is no
    // landscape, and passes it in on `FThermalEqInputs` beside `SkyC`. What it would move: every
    // level with `F_sky < 1` — most of M1's vehicles and all of S06's sheltered content — warmer
    // by day and cooler by night, by roughly `h_r·(1 − F_sky)·(T_ground − T_air)/(h_c + h_r)`,
    // which at F_sky 0.5 and a 20 K ground-air gap is a few K of BULK temperature, not of render.
    // Unmeasured: no run has been made with it, deliberately, because it is a separate ADR.
    // Ref: ISO 13790 §11.4.6 (sky-radiation form factor). `In.SkyC` arrives already RESOLVED by
    // `RS::Thermal::ResolveSky` (ADR-0030): the live air and humidity through Li, Jiang & Coimbra
    // 2017 Eq. 22c, or a fixed clear-sky value, with the Martin & Berdahl cloud term on top. It
    // is no longer a constant lerped toward the air.
    const float T_env_C = (h_c * In.AirC
                           + h_r * In.FSky * In.SkyC
                           + h_r * (1.0f - In.FSky) * In.AirC) / W_env;

    // Internal heat generation: a Watts input (not a conductance), parallel to the
    // solar bulk gain the resolver folds into DeltaSolarC. Steady-state form:
    // Q_gen [W] / (W_env [W/m²K] · A_surf [m²]) = °C — shifts T_eq up by that much,
    // doesn't affect τ_eff (zeroth-order input, not first-order coupling).
    float DeltaHeatGen_C = 0.0f;
    if (!FMath::IsNearlyZero(In.QGenW))
    {
        DeltaHeatGen_C = In.QGenW / (W_env * A_self_m2);
    }

    // Surface-condition energy-balance fluxes (R14 slice 4): the resolver sums
    // EnergyBalanceFlux_W_per_m2 × Coverage over the conditions; dividing by the
    // per-area W_env gives a signed °C offset (negative = evaporative cooling).
    const float DeltaEvap_C = In.SurfFluxWPerM2 / W_env;

    // Weighted blend: the environment (weight W_env = h_c + h_r, W/m²K) vs. every
    // visible non-directional thermal object's current temperature. Per-source pair
    // weight (W/m²K) is the radiative heat-conductance per unit receiver area:
    //   w_i_pa = (h_r · Coupling_i · Vis_i) / A_surf_self
    // h_r and 1/A_surf are common to every term, so the resolver folds the loop down
    // to Σ(Coupling·Vis) and Σ(Coupling·Vis·T_i) — algebraically identical.
    //
    // The authored bias `BulkTempOffsetC` rides in the SAME zeroth-order bracket as the solar
    // rise, and LAST in it (ADR-0033 "The offset double-count", 2026-09-24). It is a source
    // expressed as a temperature at the reference exchange (`Q = W_env·N`), so it has to be
    // weighted by `W_env` and divided by the total like the solar rise is — every weight
    // outside `W_env` (h_g, h_x) then dilutes it by `W_env/H`, and a ground-coupled level gets
    // the rest back through `T_d`, which now carries it once. It used to be added to the
    // ANSWER by each caller, which a ground term turned into a double count (+20.69 °C for an
    // authored 15 on S07's rocks). LAST, because with no extra weight the product and quotient
    // below are exact in double (a float × a float fits 48 bits), so `fl(x + N)` here is
    // bit-for-bit the old caller-side `fl(x) + N` — fenced by Ground.OffsetCountedOnce.
    double WeightTotal = (double)W_env;
    double WeightedSum = WeightTotal * (double)(T_env_C + In.DeltaSolarC + DeltaHeatGen_C + DeltaEvap_C
                                                + In.BulkTempOffsetC);

    const float w_pa_sum  = h_r * In.SourceCouplingSumM2 / A_self_m2;
    const float wT_pa_sum = h_r * In.SourceCouplingTSumM2C / A_self_m2;
    WeightedSum += (double)wT_pa_sum;
    WeightTotal += (double)w_pa_sum;

    // Ground heat storage (ADR-0028 decision 1). ONE more conductance in the same blend,
    // toward the deep temperature, in exactly the shape a coupled source already takes:
    //     C_g·dT/dt = h_c(T_air − T) + F·h_r(T_sky − T) + S_abs + h_g(T_d − T)
    //     H = h_c + F·h_r + h_g ,  T_eq = (… + h_g·T_d) / H
    // h_g is already per-area W/m²K (it is P·sqrt(ω/2)), so it needs no A_surf division —
    // unlike a source coupling, which arrives in m². h_g = 0 adds nothing to either
    // accumulator, so the no-ground result is bit-identical.
    // Ref: research note §7.2 (Dickinson 1988 Eq. 6 inserted into this balance).
    const float h_g = FMath::Max(In.GroundHWPerM2K, 0.0f);
    if (h_g > 0.0f)
    {
        WeightedSum += (double)h_g * (double)In.TDeepC;
        WeightTotal += (double)h_g;
    }

    // Air coupling (ADR-0029 decision 1). A material that is not a flat slab — foliage,
    // above all — exchanges with the air several times faster, and that is ONE MORE
    // WEIGHT toward T_air, the same shape the ground takes:
    //     h_x = (scale − 1)·h_c ,  H = h_c + F·h_r + h_g + h_x
    // OUTSIDE `W_env` on purpose, and that is the whole of the decision. The solar rise
    // arrives as a TEMPERATURE calibrated at the reference exchange (`S/W_env`), so only
    // a weight outside `W_env` dilutes it — a tightly-coupled leaf in full sun must run
    // COOLER than a slab in the same sun, not merely a shaded one warmer. Folding the
    // scale into `h_c` instead would warm the shaded end and leave the sunlit end
    // slab-hot (ADR-0029 "Considered options").
    //
    // CLAMPED HERE, not only at the UPROPERTY: a Blueprint, a tag or a test can set the
    // field directly. Below 1 is not "a sheltered surface" but a NEGATIVE `h_x` — a weight
    // that would pull `T_eq` away from every input at once, and past `1 − W_env/h_c` an
    // inverted total weight and an inverted blend with it. A sheltered surface is a lower
    // WIND, which `v^0.8` already carries. THE CLAMP is what makes `h_x >= 0`; the `> 0`
    // test below is only the skip for the scale-1 case, and leaning on it instead would
    // silently drop a negative weight while still REPORTING it (measured: the clamp probe
    // left every temperature identical and only `air_extra_h_w_per_m2k` went to −43.6).
    // Ref: research note §7 (`h ≈ 8–11·sqrt(u/d)` per one-sided leaf area, both faces).
    // THROUGH THE SHARED SANITISER, not a local clamp: `FMaterialThermal::GetLevelTuple`
    // has to reach the same verdict, or two materials the blend treats identically would be
    // two LEVELS and two pooled MIDs (see the sanitiser's own note). Non-finite falls to the
    // flat slab — measured, not assumed: UE's `FMath::Clamp` hands a NaN back as its MAXIMUM
    // (the probe that removed this guard read `air_extra_h_w_per_m2k` = 218.0 = 20 × 10.9),
    // so leaning on the clamp would turn a corrupted read into the most tightly-coupled
    // material there is.
    const float AirScale = RS::Thermal::SanitizeAirCouplingScale(In.AirCouplingScale);
    const float h_x = (AirScale - 1.0f) * h_c;
    if (h_x > 0.0f)
    {
        WeightedSum += (double)h_x * (double)In.AirC;
        WeightTotal += (double)h_x;
    }

    // A film of rain (RS ADR-0066): the evaporation, linearised, toward the temperature where its line is zero, and the rain
    // toward its own. Per-area W/m²K and outside W_env, as the ground's; 0 adds nothing to either accumulator, so a dry
    // surface's result is bit-identical.
    const float h_evap = FMath::Max(In.EvapHWPerM2K, 0.0f);
    if (h_evap > 0.0f)
    {
        WeightedSum += (double)h_evap * (double)In.EvapTC;
        WeightTotal += (double)h_evap;
    }
    const float h_rain = FMath::Max(In.RainHWPerM2K, 0.0f);
    if (h_rain > 0.0f)
    {
        WeightedSum += (double)h_rain * (double)In.RainTC;
        WeightTotal += (double)h_rain;
    }

    if (OutDetail)
    {
        // Dilution of EVERY zeroth-order input, solar and the authored offset included: the
        // blend multiplies `T_env_C + DeltaSolarC + … + BulkTempOffsetC` by W_env and divides
        // by WeightTotal, so what T_eq actually gained from the sun is
        // `DeltaSolarC · W_env/WeightTotal` (and from the offset, `N · W_env/WeightTotal`
        // before the ground hands its share back through T_d). Reported rather than
        // re-derived by the caller — this IS the ratio the answer above used.
        const double H = FMath::Max((float)WeightTotal, (float)KINDA_SMALL_NUMBER);
        OutDetail->WeightTotalWPerM2K = (float)WeightTotal;
        OutDetail->SolarDilution      = (float)((double)W_env / H);
        OutDetail->SolarRiseC         = In.DeltaSolarC * OutDetail->SolarDilution;
        OutDetail->AirExtraHWPerM2K   = h_x;
    }

    if (OutTauScale)
    {
        // τ_eff = τ_preset · (W_baseline / W_actual). With all weights in per-area
        // W/m²K, WeightTotal IS W_actual (= W_env + Σ per-source w_i_pa + h_g + h_x + a wet
        // surface's h_evap + h_rain) and the ratio is dimensionless. Clamped to [0.01, 1.0]: the upper clamp guards
        // floating noise pushing scale > 1 when baseline ≈ actual; the lower clamp
        // keeps τ from collapsing to numerical zero (StepLevel_C's 0.1 s floor is
        // the final safety net).
        const double W_actual = FMath::Max((float)WeightTotal, (float)KINDA_SMALL_NUMBER);
        *OutTauScale = (float)FMath::Clamp((double)W_baseline / W_actual, 0.01, 1.0);
    }

    const float T_eq_raw = (WeightTotal > (double)KINDA_SMALL_NUMBER)
        ? (float)(WeightedSum / WeightTotal)
        : (T_env_C + In.DeltaSolarC + DeltaHeatGen_C + DeltaEvap_C + In.BulkTempOffsetC);

    // A NON-FINITE BALANCE STAYS NON-FINITE: `FMath::Min(NaN, x)` is x, which turned a NaN balance
    // into FLT_MAX °C, or into the snow clamp's 0 °C — an answer that looks valid — and
    // `Min(+inf, x)` is x too, so an infinite input did the same (review fix, 2026-11-01). -inf was
    // already past every clamp. See the header.
    if (!FMath::IsFinite(T_eq_raw)) { return T_eq_raw; }

    // R14 slice 6 — cold-layer clamp (snow). Upper-bound only: the surface can be
    // cooler than T_clamp, but warming flux that would push above it goes into
    // latent-heat melt instead. Composed (min across active conditions) upstream.
    return FMath::Min(T_eq_raw, In.TClampC);
}

// NOTE: Dt_s == 0 returns T_C exactly in practice, but float does not promise it: exp(-0) is 1, and
// TEq + (T − TEq) is exactly T whenever T and TEq are within a factor of two of each other, not for every
// pair. Every dt-0 step logged in testbed 2.1e (50 of 50, a re-init's cold-start advance) was
// bit-identical. The 9-ulp move a re-init made (2.1c) was a re-seed, not this step: the NOTE in
// UThermalSensor::BuildAmbientFallbackMID.
// Ref: Sterbenz's lemma — x − y is exact in floating point when y/2 <= x <= 2y (P. H. Sterbenz,
// Floating-Point Computation, 1974).
float StepLevel_C(float T_C, float TEq_C, float TauPreset_s, float TauScale, float Dt_s)
{
    const float TauEff = FMath::Max(0.1f, TauPreset_s * TauScale);
    return TEq_C + (T_C - TEq_C) * FMath::Exp(-Dt_s / TauEff);
}

const TCHAR* RS::Thermal::FirstNonFiniteInput(const FThermalEqInputs& In)
{
    // Declaration order. Keep in step with FThermalEqInputs: the test
    // RealisticSensors.Thermal.Equilibrium.FirstNonFiniteInput fails on a field added there and not here.
#define RS_FIRST_NON_FINITE(Field) if (!FMath::IsFinite(In.Field)) { return TEXT(#Field); }
    RS_FIRST_NON_FINITE(TSelfC)
    RS_FIRST_NON_FINITE(AirC)
    RS_FIRST_NON_FINITE(SkyC)
    RS_FIRST_NON_FINITE(FSky)
    RS_FIRST_NON_FINITE(Eps)
    RS_FIRST_NON_FINITE(HcNaturalWPerM2K)
    RS_FIRST_NON_FINITE(VRelMps)
    RS_FIRST_NON_FINITE(ForcedConvectionMultiplier)
    RS_FIRST_NON_FINITE(DeltaSolarC)
    RS_FIRST_NON_FINITE(QGenW)
    RS_FIRST_NON_FINITE(ASurfM2)
    RS_FIRST_NON_FINITE(SurfFluxWPerM2)
    RS_FIRST_NON_FINITE(SourceCouplingSumM2)
    RS_FIRST_NON_FINITE(SourceCouplingTSumM2C)
    RS_FIRST_NON_FINITE(TClampC)
    RS_FIRST_NON_FINITE(GroundHWPerM2K)
    RS_FIRST_NON_FINITE(TDeepC)
    RS_FIRST_NON_FINITE(AirCouplingScale)
    RS_FIRST_NON_FINITE(BulkTempOffsetC)
    RS_FIRST_NON_FINITE(EvapHWPerM2K)
    RS_FIRST_NON_FINITE(EvapTC)
    RS_FIRST_NON_FINITE(RainHWPerM2K)
    RS_FIRST_NON_FINITE(RainTC)
#undef RS_FIRST_NON_FINITE
    return nullptr;
}
