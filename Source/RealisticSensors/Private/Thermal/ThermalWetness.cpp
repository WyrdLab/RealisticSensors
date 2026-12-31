// ThermalWetness.cpp — see Thermal/ThermalWetness.h.
#include "Thermal/ThermalWetness.h"

namespace RS::Thermal::Wet
{
    namespace
    {
        constexpr double SecondsPerHour = 3600.0;

        /** The vapour in the air, kg/m³. */
        double AirVapour_kg_per_m3(const float AirC, const float Humidity_pct)
        {
            return 0.01 * FMath::Clamp(static_cast<double>(Humidity_pct), 0.0, 100.0) * SaturatedVapourDensity_kg_per_m3(AirC);
        }

        /** The film a share held by hand stands for, mm. */
        double WaterOfShare_mm(const float Share, const float Hold_mm)
        {
            return FMath::Min(Share * FullShare_mm, Hold_mm);
        }

        /** The equilibrium of a result's balance; its time constant and what it keeps of a solar rise go into the result. */
        float Solve(FResult& Result)
        {
            FThermalEqDetail Detail;
            const float TEq_C = ComputeEquilibrium_C(Result.Balance.In, nullptr, &Detail);
            Result.Tau_s         = Result.Balance.Tau_s(Detail.WeightTotalWPerM2K);
            Result.SolarDilution = Result.Balance.SourceScale * Detail.SolarDilution;
            return TEq_C;
        }

        /** How fast a partly wet surface's absorptivity rises with the dry one's. */
        float DarkeningSlope(const FSurface& Surface, const float Share)
        {
            return FMath::Lerp(1.0f, WetAbsorptivitySlope(Surface.SolarAbsorptivity, Surface.Hold_mm), Share);
        }
    }

    double SaturatedVapourDensity_kg_per_m3(const double T_C)
    {
        const double Pressure_Pa = 611.2 * FMath::Exp(17.62 * T_C / (243.12 + T_C));
        return static_cast<double>(MolarMassWater_kg_per_mol) * Pressure_Pa / (static_cast<double>(GasConstant_J_per_molK) * (T_C + 273.15));
    }

    float WetBulb_C(const float AirC, const float Humidity_pct)
    {
        // The zero of (T - air) + Lv/(rho cp) (rho_sat(T) - rho_air), which rises with T and curves upward: from the air's own
        // temperature Newton's steps come down to it and never pass it. Six are far more than it needs.
        constexpr double Rise = static_cast<double>(LatentHeat_J_per_kg) / (static_cast<double>(AirDensity_kg_per_m3) * AirHeat_J_per_kgK);
        const double Vapour = AirVapour_kg_per_m3(AirC, Humidity_pct);
        double T_C = AirC;
        for (int32 Pass = 0; Pass < 6; ++Pass)
        {
            const double Slope = SaturatedVapourDensity_kg_per_m3(T_C + 0.5) - SaturatedVapourDensity_kg_per_m3(T_C - 0.5);
            T_C -= (T_C - AirC + Rise * (SaturatedVapourDensity_kg_per_m3(T_C) - Vapour)) / (1.0 + Rise * Slope);
        }
        return FMath::Min(static_cast<float>(T_C), AirC);
    }

    float WetAbsorptivity(const float Dry, const float Hold_mm)
    {
        if (Hold_mm < PorousHold_mm) { return Dry; }
        const float Albedo = 1.0f - FMath::Clamp(Dry, 0.0f, 1.0f);
        return 1.0f - Albedo / (WaterIndex * WaterIndex * (1.0f - Albedo) + Albedo);
    }

    float WetAbsorptivitySlope(const float Dry, const float Hold_mm)
    {
        if (Hold_mm < PorousHold_mm) { return 1.0f; }
        const float Alpha = FMath::Clamp(Dry, 0.0f, 1.0f), Square = WaterIndex * WaterIndex;
        return Square / FMath::Square(Square * Alpha + (1.0f - Alpha));
    }

    FEvaporation Evaporate(const float T_C, const float AirC, const float Humidity_pct, const float AirExchange_W_per_m2K,
                           const float Share)
    {
        FEvaporation Out;
        Out.TowardC = T_C;
        const double PerVapour = static_cast<double>(AirExchange_W_per_m2K) * Share * LatentHeat_J_per_kg
                                 / (static_cast<double>(AirDensity_kg_per_m3) * AirHeat_J_per_kgK);
        const double Heat_W = PerVapour * (SaturatedVapourDensity_kg_per_m3(T_C) - AirVapour_kg_per_m3(AirC, Humidity_pct));
        if (Heat_W <= 0.0) { return Out; }   // never dew. A NaN goes on, for the hold to find

        const double Slope_W = PerVapour * (SaturatedVapourDensity_kg_per_m3(T_C + 0.5) - SaturatedVapourDensity_kg_per_m3(T_C - 0.5));
        Out.HWPerM2K = static_cast<float>(Slope_W);
        Out.TowardC  = static_cast<float>(T_C - Heat_W / Slope_W);
        return Out;
    }

    float MeanOverStep_C(const float T_C, const float TEq_C, const float Tau_s, const float Dt_s)
    {
        // The mean of an exponential, (1 - e^-x) / x, which is 1 at no time at all.
        const double Spans = static_cast<double>(Dt_s) / FMath::Max(Tau_s, 0.1f);
        const double Left  = Spans > 1.0e-6 ? (1.0 - FMath::Exp(-Spans)) / Spans : 1.0;
        return static_cast<float>(TEq_C + (static_cast<double>(T_C) - TEq_C) * Left);
    }

    double StepWater_mm(const double Water_mm, const float Rain_mm_per_h, const float Heat_W_per_m2, const float Hold_mm, const float Dt_s)
    {
        const double Next_mm = Water_mm + (Rain_mm_per_h / SecondsPerHour - static_cast<double>(Heat_W_per_m2) / LatentHeat_J_per_kg) * Dt_s;
        if (Rain_mm_per_h <= 0.0f && Next_mm < DryBelow_mm) { return 0.0; }
        return FMath::Clamp(Next_mm, 0.0, static_cast<double>(Hold_mm));
    }

    FBalance BalanceOf(const FThermalEqInputs& Dry, const FSurface& Surface, const FWeather& Weather, const float T_C, const float TDeep_C,
                       const float Share)
    {
        FBalance Out;
        Out.In             = Dry;
        Out.In.TSelfC      = T_C;
        Out.In.TDeepC      = TDeep_C;
        Out.Share          = Share;
        Out.SolarPerAlphaC = Surface.SolarPerAlphaC;

        // The dry surface at this temperature: its stored heat, and the exchange its solar rise is a temperature of.
        float DryTauScale = 1.0f;
        FThermalEqDetail DryDetail;
        ComputeEquilibrium_C(Out.In, &DryTauScale, &DryDetail);
        Out.Capacity_J_per_m2K = HasGroundTerm(Surface.GroundInertia_tiu)
            ? GroundCapacity_J_per_m2K(Surface.GroundInertia_tiu)
            : Surface.PresetTau_s * DryTauScale * DryDetail.WeightTotalWPerM2K;
        if (Share == 0.0f) { return Out; }

        FThermalEqInputs& In = Out.In;
        In.Eps = FMath::Lerp(FMath::Clamp(Dry.Eps, 0.0f, 1.0f), WaterEmissivity, Share);
        FThermalEqDetail WetDetail;
        ComputeEquilibrium_C(In, nullptr, &WetDetail);
        // W_env of both: FThermalEqDetail::SolarDilution is W_env over the total. Bare metal's grows by half when it is wet.
        Out.SourceScale = (DryDetail.SolarDilution * DryDetail.WeightTotalWPerM2K)
                        / FMath::Max(WetDetail.SolarDilution * WetDetail.WeightTotalWPerM2K, (float)KINDA_SMALL_NUMBER);
        const float DarkerBy = Share * (WetAbsorptivity(Surface.SolarAbsorptivity, Surface.Hold_mm) - Surface.SolarAbsorptivity);
        In.DeltaSolarC      = (Dry.DeltaSolarC + DarkerBy * Surface.SolarPerAlphaC) * Out.SourceScale;
        In.BulkTempOffsetC  = Dry.BulkTempOffsetC * Out.SourceScale;
        Out.SolarPerAlphaC *= Out.SourceScale * DarkeningSlope(Surface, Share);

        // Vapour leaves through the same air layer as heat, so a leaf's evaporation is as much faster as its exchange with the air.
        const float Air_W_per_m2K = SanitizeAirCouplingScale(Dry.AirCouplingScale)
            * (Dry.HcNaturalWPerM2K + GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8
               * SanitizeForcedConvectionMultiplier(Dry.ForcedConvectionMultiplier) * FMath::Pow(Dry.VRelMps, 0.8f));
        Out.Evaporation    = Evaporate(T_C, Dry.AirC, Weather.Humidity_pct, Air_W_per_m2K, Share);
        In.EvapHWPerM2K    = Out.Evaporation.HWPerM2K;
        In.EvapTC          = Out.Evaporation.TowardC;
        In.RainHWPerM2K    = static_cast<float>(Weather.Rain_mm_per_h / SecondsPerHour * WaterHeat_J_per_kgK);
        In.RainTC          = Weather.RainC;
        return Out;
    }

    FResult StepFilm(const FThermalEqInputs& Dry, const FSurface& Surface, const FWeather& Weather, const double Water_mm, const float T_C,
                     const float TDeep_C, const float Dt_s, const bool bTemperatureGiven)
    {
        const bool bHeld = Weather.HeldShare >= 0.0f;
        const double There_mm = Water_mm + Weather.Rain_mm_per_h * Dt_s / SecondsPerHour;
        const float Share = bHeld ? FMath::Min(Weather.HeldShare, 1.0f) : WetShare(FMath::Min(There_mm, static_cast<double>(Surface.Hold_mm)));

        FResult Out;
        Out.Balance = BalanceOf(Dry, Surface, Weather, T_C, TDeep_C, Share);
        float TEq_C = Solve(Out);
        float Heat_W = Out.Balance.Evaporation.HeatAt_W_per_m2(bTemperatureGiven ? T_C : MeanOverStep_C(T_C, TEq_C, Out.Tau_s, Dt_s));
        if (!bHeld && Dt_s > 0.0f)
        {
            // A millimetre of water on a square metre is a kilogram.
            const double Most_W = There_mm * LatentHeat_J_per_kg / Dt_s;
            if (Heat_W > Most_W)
            {
                Heat_W = static_cast<float>(Most_W);
                Out.Balance.Evaporation.HWPerM2K   = 0.0f;
                Out.Balance.Evaporation.FluxWPerM2 = Heat_W;
                Out.Balance.In.EvapHWPerM2K        = 0.0f;
                Out.Balance.In.SurfFluxWPerM2      = Dry.SurfFluxWPerM2 - Heat_W;
                TEq_C = Solve(Out);
            }
        }
        // At 0 s StepLevel_C would still round.
        Out.T_C = bTemperatureGiven || Dt_s <= 0.0f ? T_C : StepLevel_C(T_C, TEq_C, Out.Tau_s, /*TauScale*/ 1.0f, Dt_s);
        Out.Water_mm = bHeld ? WaterOfShare_mm(Share, Surface.Hold_mm)
                             : StepWater_mm(Water_mm, Weather.Rain_mm_per_h, Heat_W, Surface.Hold_mm, Dt_s);
        Out.Share = bHeld || Weather.Rain_mm_per_h > 0.0f ? Share : WetShare(Out.Water_mm);
        return Out;
    }

    FResult SettleFilm(const FThermalEqInputs& Dry, const FSurface& Surface, const FWeather& Weather, const float T_C, const float TDeep_C,
                       const bool bTemperatureGiven)
    {
        const bool bHeld = Weather.HeldShare >= 0.0f;
        FResult Out;
        Out.T_C      = T_C;
        Out.Share    = bHeld ? FMath::Min(Weather.HeldShare, 1.0f) : WetShare(Surface.Hold_mm);
        Out.Water_mm = bHeld ? WaterOfShare_mm(Out.Share, Surface.Hold_mm) : Surface.Hold_mm;

        // A level's own seed has this budget and tolerance (SeedLevelAtEquilibrium). The evaporation is linearised anew at each
        // pass, which is Newton's method for it.
        constexpr int32 MaxPasses = 8;
        constexpr float ToleranceC = 1.0e-3f;
        for (int32 Pass = 0; ; ++Pass)
        {
            Out.Balance = BalanceOf(Dry, Surface, Weather, Out.T_C, TDeep_C, Out.Share);
            const float TEq_C = Solve(Out);
            if (bTemperatureGiven || Pass == MaxPasses) { return Out; }
            const float Moved_C = FMath::Abs(TEq_C - Out.T_C);
            if (Moved_C < ToleranceC) { return Out; }
            Out.T_C = TEq_C;
            if (!FMath::IsFinite(TEq_C)) { return Out; }   // for the hold to find
        }
    }

    FSunFactors SettledSunFactors(const FSurface& Surface, const FResult& Step, const float DrySolarDilution)
    {
        FSunFactors Out;
        if (!(DrySolarDilution > 0.0f)) { return Out; }
        const float Kept = Step.SolarDilution / DrySolarDilution, Dry = Surface.SolarAbsorptivity, Share = Step.Balance.Share;
        Out.Colour = DarkeningSlope(Surface, Share) * Kept;
        if (Dry > 0.0f) { Out.Gain = FMath::Lerp(Dry, WetAbsorptivity(Dry, Surface.Hold_mm), Share) / Dry * Kept; }
        return Out;
    }

    FSunFactors StepSunFactors(const FSunFactors& Before, const FSunFactors& Settled, const float Tau_s, const float Dt_s)
    {
        if (Dt_s <= 0.0f) { return Before; }   // StepLevel_C would still round
        return { StepLevel_C(Before.Gain, Settled.Gain, Tau_s, /*TauScale*/ 1.0f, Dt_s),
                 StepLevel_C(Before.Colour, Settled.Colour, Tau_s, /*TauScale*/ 1.0f, Dt_s) };
    }
}
