// ThermalWetness.h — a film of rain on a surface, as pure functions (RS ADR-0066).
//
// A wet surface is the dry one with three things changed: it takes up more sun where it is porous (it darkens), it sends out
// long-wave as water does, and it gives off heat by evaporating its water and by warming the rain. The last two are two more
// conductances of the ONE equilibrium (FThermalEqInputs::EvapHWPerM2K, RainHWPerM2K), as the ground is one.
//
// A step, in the order StepFilm takes it: the wet share of the film, with this step's rain in it; the evaporation, linearised at
// the present temperature; the equilibrium; what evaporates at the mean temperature of the step, and if that is more than the water
// there is, the equilibrium again with the heat that takes all of it; the relaxation toward it; the film that is left.
// UThermalWorldSubsystem keeps such a surface beside each level that is rained on (FThermalWetTwin).
//
// The film is a double: at the clock's own step of 1/30 s a deep puddle loses less than a float of it can show, and never dries.
//
// LIMITS: water that runs, drops, dew, ice and spray are not modelled. A level's ground knows two temperatures, so just after a
// shower it warms back too slowly: an hour after the rain sunlit asphalt is some 7 C cooler than dry, where a layered slab is
// 4.6 C cooler.
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalEquilibrium.h"

namespace RS::Thermal::Wet
{
    // ---- water and air: ordinary handbook values near 25 °C ----
    /** Air at sea level, kg/m³. */
    inline constexpr float AirDensity_kg_per_m3 = 1.225f;
    /** Air at constant pressure, J/kg·K. */
    inline constexpr float AirHeat_J_per_kgK = 1005.0f;
    /** The heat that evaporating a kilogram of water takes, J/kg. */
    inline constexpr float LatentHeat_J_per_kg = 2.45e6f;
    /** Water, kg/mol. */
    inline constexpr float MolarMassWater_kg_per_mol = 0.01801528f;
    /** The gas constant, J/mol·K. */
    inline constexpr float GasConstant_J_per_molK = 8.31446f;
    /** Liquid water, J/kg·K. */
    inline constexpr float WaterHeat_J_per_kgK = 4186.0f;
    /** Water's emissivity in 8 to 14 µm. Ref: 0.983 from reflectance spectra (arXiv 2001.09191); 0.98 on a watered street in
     *  Paris (arXiv 1412.2165). NOTE: a thermal component's wet emissivity is 0.96, an older choice. */
    inline constexpr float WaterEmissivity = 0.98f;
    /** Water's refractive index in sunlight. */
    inline constexpr float WaterIndex = 1.33f;

    // ---- the film ----
    /** The film that wets the whole surface, mm: with less, a share of it. NOTE: no source; with the presets' WaterHold_mm it was
     *  fitted to the cooling measured on a watered street in Paris (arXiv 1412.2165). */
    inline constexpr float FullShare_mm = 0.15f;
    /** A surface that holds this much, mm, is porous, and darkens when it is wet. NOTE: our own line between the presets. */
    inline constexpr float PorousHold_mm = 0.2f;
    /** What a surface is taken to hold when nobody has said it, mm: masonry, stone and soil, which are the surfaces with a ground
     *  term, and everything else, a smooth one. The presets' own numbers for these. */
    inline constexpr float DefaultMassiveHold_mm = 0.4f, DefaultSmoothHold_mm = 0.05f;
    /** The most a surface may hold, mm. A deeper pool stores heat of its own, which a film does not. */
    inline constexpr float MaxHold_mm = 100.0f;
    /** A film thinner than this, mm, is gone once it no longer rains: what is left of it fades and never reaches 0. */
    inline constexpr float DryBelow_mm = 0.001f;
    /** The longest step of a film, s, whatever the clock's. With 900 s sunlit asphalt is dry after 22 minutes where a layered slab
     *  takes 55; with 300 s it takes 52. */
    inline constexpr float MaxStep_s = 300.0f;
    /** The longest span a film is stepped through, s: a week leaves nothing of what was before it. */
    inline constexpr double LongestSpan_s = 7.0 * 86400.0;
    /** A wet surface is the dry one again when its film is gone and it is this near to it, °C. */
    inline constexpr float SameWithin_C = 0.02f;
    /** And its sun pattern this near to the dry one's: what either of FSunFactors may still be off 1. */
    inline constexpr float SameFactorWithin = 0.002f;

    /**
     * What a surface holds where nobody has said it, from what else is known of it.
     * @param bFixedTemperature  Whether its temperature is given: skin and the sky hold nothing.
     * @param GroundInertia_tiu  Its ground's thermal inertia, tiu, as authored.
     * @return mm.
     */
    FORCEINLINE float DefaultHold_mm(bool bFixedTemperature, float GroundInertia_tiu)
    {
        if (bFixedTemperature) { return 0.0f; }
        return HasGroundTerm(GroundInertia_tiu) ? DefaultMassiveHold_mm : DefaultSmoothHold_mm;
    }

    /**
     * What a surface holds, as every reader takes it: the one sanitiser of FMaterialThermal::WaterHold_mm.
     * @param Raw                As authored, mm; below 0 or not finite: nobody has said it.
     * @param bFixedTemperature  As DefaultHold_mm takes it.
     * @param GroundInertia_tiu  As DefaultHold_mm takes it.
     * @return Raw, at most MaxHold_mm; DefaultHold_mm where nobody has said it.
     */
    FORCEINLINE float SanitizeHold_mm(float Raw, bool bFixedTemperature, float GroundInertia_tiu)
    {
        if (!FMath::IsFinite(Raw) || Raw < 0.0f) { return DefaultHold_mm(bFixedTemperature, GroundInertia_tiu); }
        return FMath::Min(Raw, MaxHold_mm);
    }

    /**
     * The density of water vapour over water, or in saturated air.
     * Ref: the Magnus form of Alduchov & Eskridge 1996 and the ideal gas law, as the components' evaporation has them.
     * @param T_C  The temperature, °C.
     * @return kg/m³.
     */
    REALISTICSENSORS_API double SaturatedVapourDensity_kg_per_m3(double T_C);

    /**
     * What a surface that only trades heat and vapour with the air cools to; falling rain has it too.
     * @param AirC          The air, °C.
     * @param Humidity_pct  Its relative humidity, clamped to 0..100.
     * @return °C, never above AirC.
     */
    REALISTICSENSORS_API float WetBulb_C(float AirC, float Humidity_pct);

    /** @return The share of the surface that a film wets, 0..1.
     *  @param Water_mm  The film. */
    FORCEINLINE float WetShare(double Water_mm) { return static_cast<float>(FMath::Clamp(Water_mm / FullShare_mm, 0.0, 1.0)); }

    /**
     * What a wet surface takes up of the sun. Light that a porous surface throws back is partly turned back by the film over it,
     * and meets the surface again. A smooth surface reflects as a mirror, wet or dry, and keeps its own.
     * Ref: Angstrom 1925, albedo_wet = A / (n² (1 - A) + A); compared with measurements by Lekner & Dorf 1988 (Applied Optics 27,
     * 1278), who leave out the film's own outer reflection too.
     * @param Dry      The dry surface's solar absorptivity, clamped to 0..1.
     * @param Hold_mm  What it holds: porous from PorousHold_mm.
     * @return Its absorptivity wholly wet.
     */
    REALISTICSENSORS_API float WetAbsorptivity(float Dry, float Hold_mm);

    /** How fast WetAbsorptivity rises with the dry one: 1 for a surface that keeps its own, 0.79 for concrete, below 1 for what is
     *  dark already.
     *  @param Dry      As for WetAbsorptivity.
     *  @param Hold_mm  As for WetAbsorptivity.
     *  @return Its derivative by Dry. */
    REALISTICSENSORS_API float WetAbsorptivitySlope(float Dry, float Hold_mm);

    /** The evaporation of one step, as the equilibrium takes it: a conductance toward a temperature, or a plain flux. */
    struct FEvaporation
    {
        /** The slope of the evaporation at the temperature before the step, W/m²K; 0 when FluxWPerM2 says it, or there is none. */
        float HWPerM2K = 0.0f;
        /** Where the line through the present evaporation is zero, °C. */
        float TowardC = 0.0f;
        /** The heat that takes all the water there is within the step, W/m²: where the air would take more (StepFilm sets it). */
        float FluxWPerM2 = 0.0f;

        /** @return The heat it takes, W/m², at a surface temperature; never below 0 (no dew).
         *  @param T_C  The mean temperature of the step. */
        float HeatAt_W_per_m2(float T_C) const
        {
            return FluxWPerM2 > 0.0f ? FluxWPerM2 : FMath::Max(0.0f, HWPerM2K * (T_C - TowardC));
        }
    };

    /**
     * The evaporation of a wet surface, linearised, however little water there is. Ref: the Lewis analogy,
     * E = h/(rho cp) Lv (rho_sat(T) - rho_air), as the components' own has it.
     * @param T_C                  The surface before the step, °C.
     * @param AirC                 The air, °C.
     * @param Humidity_pct         Its relative humidity, clamped to 0..100.
     * @param AirExchange_W_per_m2K  The surface's exchange with the air, wind in, W/m²K.
     * @param Share                The share that is wet, 0..1.
     * @return The evaporation; none where the air has no room for more vapour.
     */
    REALISTICSENSORS_API FEvaporation Evaporate(float T_C, float AirC, float Humidity_pct, float AirExchange_W_per_m2K, float Share);

    /**
     * The mean temperature over a step of StepLevel_C.
     * @param T_C    The temperature before it, °C.
     * @param TEq_C  The equilibrium it relaxes toward, °C.
     * @param Tau_s  The time constant, s, floored at 0.1 as StepLevel_C's is.
     * @param Dt_s   The step, s; at 0 the mean is T_C.
     * @return °C.
     */
    REALISTICSENSORS_API float MeanOverStep_C(float T_C, float TEq_C, float Tau_s, float Dt_s);

    /**
     * The film after a step.
     * @param Water_mm       The film before it.
     * @param Rain_mm_per_h  The rain.
     * @param Heat_W_per_m2  The heat its evaporation took.
     * @param Hold_mm        What the surface holds; the rest runs off.
     * @param Dt_s           The step, s.
     * @return mm; 0 below DryBelow_mm when it does not rain.
     */
    REALISTICSENSORS_API double StepWater_mm(double Water_mm, float Rain_mm_per_h, float Heat_W_per_m2, float Hold_mm, float Dt_s);

    /** @return How many equal steps of at most MaxStep_s a span takes; 0 for none.
     *  @param Span_s  The span, s. */
    FORCEINLINE int32 NumSteps(double Span_s)
    {
        return Span_s > 0.0 ? FMath::CeilToInt32(FMath::Min(Span_s, LongestSpan_s) / static_cast<double>(MaxStep_s)) : 0;
    }

    /** What the surface is, whatever the weather. */
    struct FSurface
    {
        /** What it holds, sanitised (SanitizeHold_mm), mm. */
        float Hold_mm = 0.0f;
        /** Its dry absorptivity. */
        float SolarAbsorptivity = 0.0f;
        /** Its solar rise per unit of absorptivity, °C (the level resolver's). */
        float SolarPerAlphaC = 0.0f;
        /** Its ground's thermal inertia, tiu; 0: none. */
        float GroundInertia_tiu = 0.0f;
        /** Its inertia preset's time constant, s, where it has no ground. */
        float PresetTau_s = 1800.0f;
    };

    /** The weather a film meets. */
    struct FWeather
    {
        /** The rain that falls on it, mm/h; 0: none. */
        float Rain_mm_per_h = 0.0f;
        float Humidity_pct = 50.0f;
        /** The rain's own temperature, °C (WetBulb_C). */
        float RainC = 0.0f;
        /** A wet share set by hand, 0..1: the film is held there whatever rains or evaporates. Below 0: none. */
        float HeldShare = -1.0f;
    };

    /** A wet surface's balance: what its equilibrium is given, and what is needed beside it. */
    struct FBalance
    {
        FThermalEqInputs In;
        FEvaporation Evaporation;
        /** The wet share it was made with, 0..1. */
        float Share = 0.0f;
        /** The wet surface's solar rise per unit of the DRY surface's absorptivity, °C: a film darkens a dark surface less than a
         *  light one. */
        float SolarPerAlphaC = 0.0f;
        /** What a solar rise of the dry surface is multiplied by for the wet one, whose air and sky exchange is larger: the sun's
         *  heat is the same, and FThermalEqInputs gives it as a temperature at that exchange. */
        float SourceScale = 1.0f;
        /** The heat the surface stores, J/m²K: its time constant is this over the blend's total weight. */
        float Capacity_J_per_m2K = 0.0f;

        /** @return The time constant, s, floored at 0.1 as a level's is.
         *  @param WeightTotal_W_per_m2K  FThermalEqDetail::WeightTotalWPerM2K. */
        float Tau_s(float WeightTotal_W_per_m2K) const
        {
            return FMath::Max(Capacity_J_per_m2K / FMath::Max(WeightTotal_W_per_m2K, (float)KINDA_SMALL_NUMBER), 0.1f);
        }
    };

    /**
     * The balance of a wet surface at a temperature, its evaporation linearised there. With no wet share it is the dry one, bit for
     * bit.
     * @param Dry        The dry surface's resolved inputs; its two temperatures are not read.
     * @param Surface    What it is.
     * @param Weather    The weather.
     * @param T_C        The wet surface's temperature, °C.
     * @param TDeep_C    Its deep temperature, °C.
     * @param Share      Its wet share, 0..1.
     * @return The balance.
     */
    REALISTICSENSORS_API FBalance BalanceOf(const FThermalEqInputs& Dry, const FSurface& Surface, const FWeather& Weather, float T_C,
                                            float TDeep_C, float Share);

    /** What a step, or a settling, gives. */
    struct FResult
    {
        /** The balance it was taken with. */
        FBalance Balance;
        /** The temperature after it, °C. */
        float T_C = 0.0f;
        /** The film after it, mm. */
        double Water_mm = 0.0;
        /** The wet share: the one held by hand; while it rains, the one the step was taken with; else the share the film after it
         *  wets. Rain falls all through a step, so what the last of it left would read dry in a drizzle, and drier the longer the
         *  step. */
        float Share = 0.0f;
        /** What is left of a solar rise of the dry surface's own, SourceScale in: the wet surface's
         *  FThermalLevel::LastSolvedSolarDilution. */
        float SolarDilution = 1.0f;
        /** The time constant of the step, s; of the balance it settled in, for a settling. */
        float Tau_s = 0.0f;
    };

    /** The wet surface's sun pattern over the dry one's: how far its sunlit places stand above its shaded ones. That is a difference of
     *  two temperatures and moves as they do. Taken as settled from the first drop, shaded ground was shown 17 °C too warm. */
    struct FSunFactors
    {
        /** For the pattern of the surface's own absorptivity. */
        float Gain = 1.0f;
        /** For the pattern of a small difference in absorptivity, a pixel's own colour. */
        float Colour = 1.0f;

        /** @return Whether the pattern is the dry surface's again. */
        bool IsDry() const { return FMath::Abs(Gain - 1.0f) < SameFactorWithin && FMath::Abs(Colour - 1.0f) < SameFactorWithin; }
    };

    /**
     * One step of a wet surface, of at most MaxStep_s where there is a film. The evaporation is the linearised one; only if its heat
     * at the step's mean temperature is more than the water there is can take, all of that water goes. The temperature before the step
     * cannot say so: a warm leaf with little water would lose it all, cool far too much, then find no water to lose, and swing so
     * for as long as it rains.
     * @param Dry                As BalanceOf takes it.
     * @param Surface            What it is.
     * @param Weather            The weather over the step.
     * @param Water_mm           The film before it.
     * @param T_C                The temperature before it, °C.
     * @param TDeep_C            The deep temperature before it, °C.
     * @param Dt_s               The step, s. At 0 nothing moves, but a share held by hand and its film are there at once.
     * @param bTemperatureGiven  The temperature stays as it is (a pinned or fixed level): only the film steps.
     * @return The state after it. The deep temperature is the caller's to step (StepDeep_C).
     */
    REALISTICSENSORS_API FResult StepFilm(const FThermalEqInputs& Dry, const FSurface& Surface, const FWeather& Weather, double Water_mm,
                                          float T_C, float TDeep_C, float Dt_s, bool bTemperatureGiven = false);

    /**
     * A surface that has long been rained on: the film it holds, or the share held by hand, and its equilibrium with that. It is where
     * StepFilm's temperature comes to rest with the same film.
     * @param Dry                As BalanceOf takes it.
     * @param Surface            What it is.
     * @param Weather            The weather.
     * @param T_C                Where to start from, °C: the nearer, the fewer passes; the answer is the same to 0.002.
     * @param TDeep_C            The deep temperature, °C.
     * @param bTemperatureGiven  The temperature stays as it is.
     * @return The state; its balance is taken at the settled temperature.
     */
    REALISTICSENSORS_API FResult SettleFilm(const FThermalEqInputs& Dry, const FSurface& Surface, const FWeather& Weather, float T_C,
                                            float TDeep_C, bool bTemperatureGiven = false);

    /**
     * Where the sun factors come to rest under a step's balance: what the wet surface takes up over what the dry one does, times what
     * each keeps of it.
     * @param Surface           What it is.
     * @param Step              The step, or the settling.
     * @param DrySolarDilution  The dry surface's own (FThermalLevel::LastSolvedSolarDilution); at 0 or below the factors are 1.
     * @return The factors; Gain is 1 for a surface that takes up no sun.
     */
    REALISTICSENSORS_API FSunFactors SettledSunFactors(const FSurface& Surface, const FResult& Step, float DrySolarDilution);

    /**
     * One step of the sun factors, at the pace of the wet surface's temperature.
     * @param Before   Before the step.
     * @param Settled  Where the step's balance leads (SettledSunFactors).
     * @param Tau_s    The step's time constant, s (FResult::Tau_s).
     * @param Dt_s     The step, s; at 0 nothing moves.
     * @return After it.
     */
    REALISTICSENSORS_API FSunFactors StepSunFactors(const FSunFactors& Before, const FSunFactors& Settled, float Tau_s, float Dt_s);
}
