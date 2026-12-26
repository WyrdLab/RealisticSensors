// ThermalSky.cpp — see Public/Thermal/ThermalSky.h. Pure; no world, no UObject.
#include "Thermal/ThermalSky.h"

#include <cmath>   // std::expm1 — FMath has no expm1, and exp(x)-1 loses digits in this range

namespace
{
    /** A non-finite input never reaches the arithmetic. One helper so every entry point
     *  sanitises identically — a NaN that got through here would be laundered into a level's
     *  stored temperature, where nothing can tell it from a solved one. */
    float Finite(float V, float Fallback)
    {
        return FMath::IsFinite(V) ? V : Fallback;
    }

    // ------------------------------------------------------------------------
    // Band-Planck quadrature (ADR-0031). Doubles throughout: `2hc²/λ⁵` is ~1.19e-16 in SI
    // and λ⁵ at 8 µm is 3.3e-29, so the intermediate products leave float's exponent range.
    // ------------------------------------------------------------------------

    constexpr double PlanckH  = 6.62607015e-34;   // J·s      (SI 2019 exact)
    constexpr double SpeedOfLight = 2.99792458e8; // m/s      (SI exact)
    constexpr double BoltzmannK   = 1.380649e-23; // J/K      (SI 2019 exact)

    /** Spectral radiance `B(λ,T) = 2hc²/λ⁵ / (exp(hc/(λkT)) − 1)`, W·m⁻²·sr⁻¹·m⁻¹.
     *  `expm1` rather than `exp(x) − 1`: at 14 µm and 200 K the exponent is 5.1, fine, but the
     *  same routine is used at 80 °C where it is 2.8 and the subtraction loses digits. */
    double SpectralRadiance(double LambdaMetres, double TemperatureK)
    {
        const double L5 = LambdaMetres * LambdaMetres * LambdaMetres * LambdaMetres * LambdaMetres;
        const double X  = (PlanckH * SpeedOfLight) / (LambdaMetres * BoltzmannK * TemperatureK);
        return (2.0 * PlanckH * SpeedOfLight * SpeedOfLight / L5) / std::expm1(X);
    }

    /** 8-node Gauss-Legendre abscissae/weights on [−1, 1]. Standard values (Abramowitz &
     *  Stegun Table 25.4); 8 nodes integrate a degree-15 polynomial exactly, and the Planck
     *  function over a 6 µm window is smooth enough that the measured error against a 0.01 µm
     *  trapezoid is under 1e-5 % across −60…+80 °C — see the automation test, which owns that
     *  claim rather than this comment. */
    constexpr double GLNodes[8] = {
        -0.1834346424956498, 0.1834346424956498,
        -0.5255324099163290, 0.5255324099163290,
        -0.7966664774136267, 0.7966664774136267,
        -0.9602898564975363, 0.9602898564975363
    };
    constexpr double GLWeights[8] = {
        0.3626837833783620, 0.3626837833783620,
        0.3137066458778873, 0.3137066458778873,
        0.2223810344533745, 0.2223810344533745,
        0.1012285362903763, 0.1012285362903763
    };

    /** BandTemperatureK's bracket, K. */
    constexpr double BandInverseLow_K = 150.0, BandInverseHigh_K = 700.0;

    /** BandRadiance every quarter kelvin over that bracket, worked out once: where a radiance's temperature about is. */
    struct FBandInverseGuide
    {
        static constexpr int32 PerKelvin = 4;
        static constexpr int32 Entries = int32(BandInverseHigh_K - BandInverseLow_K) * PerKelvin + 1;
        float Radiance[Entries];

        FBandInverseGuide()
        {
            for (int32 i = 0; i < Entries; ++i)
            {
                Radiance[i] = RS::Thermal::BandRadiance(float(BandInverseLow_K + double(i) / PerKelvin));
            }
        }

        /** The temperature of a radiance between the first and the last entry, by a straight line between its two
         *  neighbours: within 0.0004 K of the true one, the most at 150 K (a cell's square / 8 times B''/B'). */
        double About_K(float L) const
        {
            int32 Lo = 0, Hi = Entries - 1;
            while (Hi - Lo > 1)
            {
                const int32 Mid = (Lo + Hi) / 2;
                if (Radiance[Mid] <= L) { Lo = Mid; } else { Hi = Mid; }
            }
            const double Within = double(L - Radiance[Lo]) / double(Radiance[Hi] - Radiance[Lo]);
            return BandInverseLow_K + (double(Lo) + Within) / PerKelvin;
        }
    };

    // ------------------------------------------------------------------------
    // TiltSkyPartShape's quadrature over the zenith angle (ADR-0032). 256 midpoint nodes: the integrand is smooth in θ
    // apart from the `1/cos θ` tail, and against a 4096-node reference the 256-node value agrees
    // to better than 1e-5 in eps_w — two orders inside the 5°-cell interpolation error, which is
    // itself three inside the chain's ±5 K. Midpoint (not endpoint) so no node sits ON θ = 90°.
    // ------------------------------------------------------------------------

    constexpr int32 ZenithNodes = 256;
    constexpr double ZenithStep = double(HALF_PI) / double(ZenithNodes);

    /** One tilt's node weights: `sinθ dθ` times the closed-form azimuth integral of `(ω·n)` over the visible azimuths (see
     *  the header), 0 where none is visible. They depend on the tilt alone, not on the air.
     *  @param Beta        The tilt, radians.
     *  @param OutWeight   The weights.
     *  @return Their sum. */
    double TiltNodeWeights(float Beta, double (&OutWeight)[ZenithNodes])
    {
        const float SinB = FMath::Sin(Beta), CosB = FMath::Cos(Beta);
        double Den = 0.0;
        for (int32 i = 0; i < ZenithNodes; ++i)
        {
            const double Th = (double(i) + 0.5) * ZenithStep;
            const double St = FMath::Sin(Th), Ct = FMath::Cos(Th);
            const double A  = St * double(SinB);              // a = sinθ·sinβ
            const double B  = Ct * double(CosB);              // b = cosθ·cosβ
            const double AbsA = FMath::Abs(A);

            double Ring;
            if (B >= AbsA)        { Ring = 2.0 * PI * B; }                       // whole ring visible
            else if (B <= -AbsA)  { Ring = 0.0; }                                // none of it visible
            else
            {
                const double Phi0 = FMath::Acos(FMath::Clamp(-B / A, -1.0, 1.0));
                Ring = 2.0 * B * Phi0 + 2.0 * A * FMath::Sin(Phi0);
            }
            OutWeight[i] = Ring > 0.0 ? Ring * St * ZenithStep : 0.0;
            Den += OutWeight[i];
        }
        return Den;
    }

    /** The clear sky's emissivity at every node (SkyAngularEmissivity). */
    void ZenithNodeEmissivity(float Es, double (&Out)[ZenithNodes])
    {
        for (int32 i = 0; i < ZenithNodes; ++i)
        {
            Out[i] = double(RS::Thermal::SkyAngularEmissivity(Es, float(FMath::Cos((double(i) + 0.5) * ZenithStep))));
        }
    }

    /** The weighted mean of the nodes, for one tilt. */
    float TiltMean(float Es, const double (&Emissivity)[ZenithNodes], const double (&Weight)[ZenithNodes], double Den)
    {
        // Den is `π·(1+cos β)/2` analytically; it vanishes only at β = 180° (facing straight down),
        // where the visible sky has shrunk to nothing AT THE HORIZON. The limit of the cosine-weighted
        // mean as that cap closes is therefore the GRAZING value, not the hemispherical one — and
        // returning the hemispherical one (as this first did) put a cliff at the last table entry:
        // 1.0000 at β = 175° dropping to 0.5328 at β = 180°, which the monotonicity test caught.
        // `F_sky` is 0 there so the row is multiplied by zero and cannot reach a pixel, but a table
        // that is not monotone is a table no reader can trust, and the cliff would also have been
        // interpolated into the 175-180° cell.
        if (Den <= 0.0) { return RS::Thermal::SkyAngularEmissivity(Es, 0.0f); }
        double Num = 0.0;
        for (int32 i = 0; i < ZenithNodes; ++i) { Num += Emissivity[i] * Weight[i]; }
        return float(Num / Den);
    }

    /** The node weights of every entry of the tilt table, worked out once. */
    struct FTiltTableWeights
    {
        double Weight[RS::Thermal::TiltTableEntries][ZenithNodes];
        double Den[RS::Thermal::TiltTableEntries];

        FTiltTableWeights()
        {
            for (int32 j = 0; j < RS::Thermal::TiltTableEntries; ++j)
            {
                Den[j] = TiltNodeWeights(FMath::DegreesToRadians(float(j) * RS::Thermal::TiltTableStepDeg), Weight[j]);
            }
        }
    };

    /** TiltSkyPartShape at the first Num entries of the tilt table, the same floats (in a build with precise maths, as the
     *  editor's; a build with fast maths may order a sum anew and move a last bit): the sky's emissivity is worked out once
     *  for all tilts and the weights once per process. Es finite. */
    void TiltTableShapes(float Es, float* Out, int32 Num)
    {
        static const FTiltTableWeights Weights;
        double Emissivity[ZenithNodes];
        if (Es < 1.0f) { ZenithNodeEmissivity(Es, Emissivity); }
        for (int32 j = 0; j < Num; ++j)
        {
            Out[j] = Es < 1.0f ? TiltMean(Es, Emissivity, Weights.Weight[j], Weights.Den[j]) : 1.0f;   // grey: flat in β
        }
    }
}

float RS::Thermal::VapourPressure_hPa(float AirTemperature_C, float Humidity_pct)
{
    const float T  = Finite(AirTemperature_C, NeutralAirTemperature_C);
    const float RH = FMath::Clamp(Finite(Humidity_pct, NeutralHumidity_pct),
                                  MinRelativeHumidity_pct, 100.0f);
    // Ref: research note §5 — Magnus over water, Li et al. Eqs. 5-6.
    // The denominator `T + 243.04` vanishes at −243.04 °C, which is 30 K — cold, but ABOVE
    // absolute zero, so it is reachable in principle. No guard all the same: the Magnus fit is
    // meaningless three hundred degrees outside its range, `FMath::Exp` of the resulting infinity
    // is handled by the `Finite` sanitising at every consumer, and inventing a clamp here would
    // hide an input that is already nonsense. Li et al.'s data span roughly −30..+40 °C.
    return MagnusA_hPa * (RH * 0.01f) * FMath::Exp((MagnusB * T) / (T + MagnusC_C));
}

float RS::Thermal::ClearSkyEmissivity(float VapourPressure_hPa)
{
    const float Pw = FMath::Max(0.0f, Finite(VapourPressure_hPa, 0.0f));
    // Ref: research note §4 / §7 — Li, Jiang & Coimbra 2017 Eq. 22c.
    // DEBT(physics): no pressure term. Berdahl & Martin's `+0.00012·(P − 1000)` is −0.019 in eps
    // at 1500 m, about −1.7 K of sky, and this simulator's profiles carry no station pressure
    // (nor an altitude to derive one barometrically). Li's coefficients were themselves fitted
    // across 98-1689 m with no pressure term, so part of the elevation effect is already inside
    // them and adding it on top may double-count — the proper version authors a station pressure
    // (or an elevation) on the climate profile and is tested against it. Ref: note §2, §7.
    // DEBT(physics): no precipitable-water or aerosol term either; near sea level, fine.
    const float Eps = BruntIntercept + BruntSlope * FMath::Sqrt(Pw);
    // The form exceeds 1 only above P_w = 46.5 hPa (35 °C air above ~83 % RH), which is past the
    // fitted range, not a real sky. Note §6.
    return FMath::Clamp(Eps, KINDA_SMALL_NUMBER, 1.0f);
}

float RS::Thermal::FixedClearSkyEmissivity(float ClearSkyTemperature_C, float AirTemperature_C)
{
    const float TSkyK = Finite(ClearSkyTemperature_C, NeutralAirTemperature_C) + CelsiusToKelvin;
    const float TAirK = Finite(AirTemperature_C,      NeutralAirTemperature_C) + CelsiusToKelvin;
    if (TAirK <= KINDA_SMALL_NUMBER || TSkyK <= 0.0f)
    {
        // Air at or below absolute zero is not a climate; an authored sky below it is not a sky.
        // Return the neutral "the sky is the air" rather than a negative or infinite emissivity.
        return 1.0f;
    }
    const float Ratio = TSkyK / TAirK;
    // NOT clamped at 1 — see the header. The Indoor preset's ceiling sits AT the HVAC setpoint
    // while the air dips half a degree below it through the night, so its eps_clear is 1.007 and
    // clamping would move the one number `Fixed` exists to hold exactly.
    return FMath::Max(KINDA_SMALL_NUMBER, Ratio * Ratio * Ratio * Ratio);
}

float RS::Thermal::EffectiveCloudFraction(float CloudCover,
                                          float PrecipitationIntensity_mm_per_h)
{
    const float Authored = FMath::Clamp(Finite(CloudCover, 0.0f), 0.0f, 1.0f);
    // ADR-0030 decision 2b. A short linear ramp so a soft-edged weather cell, whose intensity
    // ramps across its skirt, does not put a hard line in the sky temperature across the blend.
    // A rate of 0 makes the ramp 0 and the `max` below the identity, so "is it precipitating" is
    // not a separate input — it was one briefly, and was exactly `Rate > 0`.
    const float Rate = FMath::Max(0.0f, Finite(PrecipitationIntensity_mm_per_h, 0.0f));
    const float FromPrecip = FMath::Clamp(
        Rate / FMath::Max(FullOvercastIntensity_mm_per_h, KINDA_SMALL_NUMBER), 0.0f, 1.0f);
    // MAX, not a sum: the authored cover and "it is raining" describe the SAME deck, so a scene
    // already authored overcast must not change its sky when the rain starts.
    return FMath::Max(Authored, FromPrecip);
}

float RS::Thermal::ApplyCloudCover(float ClearEmissivity, float CloudCover)
{
    const float EpsClear = Finite(ClearEmissivity, 1.0f);
    const float N        = FMath::Clamp(Finite(CloudCover, 0.0f), 0.0f, 1.0f);
    // Ref: research note §3.1 — Martin & Berdahl 1984 as restated by Zhang et al. Eqs. 11-18 and
    // TRNSYS. Additive because cloud fills the window `(1 − eps_clear)` the vapour left open.
    const float Eps = EpsClear + (1.0f - EpsClear) * N * CloudBaseFactor;
    // Clamp at 1 only where the clear sky was already at or below it: a `Fixed` sky warmer than
    // the air legitimately carries eps > 1 (header, `FixedClearSkyEmissivity`), and the term
    // above moves it monotonically TOWARD 1 as `n` rises, so it never runs away.
    const float Ceiling = FMath::Max(1.0f, EpsClear);
    return FMath::Clamp(Eps, KINDA_SMALL_NUMBER, Ceiling);
}

float RS::Thermal::SkyTemperatureFromEmissivity(float Emissivity, float AirTemperature_C)
{
    const float Eps   = FMath::Max(KINDA_SMALL_NUMBER, Finite(Emissivity, 1.0f));
    const float TAirK = Finite(AirTemperature_C, NeutralAirTemperature_C) + CelsiusToKelvin;
    if (TAirK <= 0.0f) { return AirTemperature_C; }
    // Ref: research note §1 — `L↓ = eps·sigma·T_air^4 = sigma·T_sky^4`, VERIFIED identically in
    // EnergyPlus, TRNSYS Eq. 4.10.11-4 and Li Eq. 3.
    return FMath::Pow(Eps, 0.25f) * TAirK - CelsiusToKelvin;
}

// ============================================================================
// ADR-0031 — the in-band (8-14 µm) chain. Ref: ADR-0031's appendix (the research note it folded)
// ============================================================================

float RS::Thermal::DewPointFromVapourPressure_C(float VapourPressure_hPa)
{
    const float Pw = Finite(VapourPressure_hPa, 0.0f);
    if (Pw <= KINDA_SMALL_NUMBER)
    {
        // No vapour is not a dew point. Return the floor rather than -inf: the caller's next
        // step is a quadratic fit that is meaningless there anyway, and the floor is the
        // documented "driest window sky this model can defend". Ref: header, MinDewPoint_C.
        return MinDewPoint_C;
    }
    // Ref: in-band note §6 — the Magnus form of `VapourPressure_hPa` solved for T. Same three
    // constants, so RH → P_w → T_dp round-trips exactly (the automation test checks it).
    const float L = FMath::Loge(Pw / MagnusA_hPa);
    // The denominator vanishes at L = 17.625, i.e. P_w = 2.8e8 hPa — 280 000 atmospheres. No
    // guard: the same argument as `VapourPressure_hPa`'s own, and `Finite` at every consumer.
    const float Tdp = (MagnusC_C * L) / (MagnusB - L);
    return FMath::Max(MinDewPoint_C, Finite(Tdp, MinDewPoint_C));
}

float RS::Thermal::ClearSkyTotalEmissivityLBL(float DewPoint_C)
{
    const float T = Finite(DewPoint_C, MinDewPoint_C) * 0.01f;   // the fit is in T_dp/100
    // Ref: in-band note §2.2 / §6 — Berdahl & Martin 1984 Eq. 2 (LBL-15367), the 24-h average.
    // NOT Li et al.'s eps: different scale, see the header's scale caveat.
    const float Eps = BerdahlTotalEps0 + BerdahlTotalEps1 * T + BerdahlTotalEps2 * T * T;
    // Floored only. NOT clamped at 1 — `>= 1` is the grey-sky signal, see
    // `SkyInbandClearEmissivity`.
    return FMath::Max(KINDA_SMALL_NUMBER, Eps);
}

float RS::Thermal::WindowEmissivityFromTotal(float TotalEmissivity)
{
    const float Es = Finite(TotalEmissivity, 1.0f);
    // Ref: in-band note §2.2 — Martin & Berdahl 1984 Eq. 11, hemispherical 8.1-13.7 µm.
    const float Ew = WindowEps0 + WindowEps1 * Es + WindowEps2 * Es * Es;
    // The quadratic's roots are at eps_s = 0.468 and eps_s = −0.040, so it is NEGATIVE for
    // 0 < eps_s < 0.468. The `Humidity` chain cannot get there (its coldest eps_s is 0.628, at
    // the dew-point floor), but a `Fixed` sky authored far below its own air can — eps_s
    // = (T_fix/T_air)^4 is 0.40 for a −40 °C sky over 20 °C air — and a negative band radiance
    // is not a sky, it is a sign error waiting to be decoded as data. Floored, and capped at 1
    // because the window cannot emit more than a blackbody (the grey case is short-circuited
    // before this function is reached).
    return FMath::Clamp(Ew, KINDA_SMALL_NUMBER, 1.0f);
}

float RS::Thermal::BandRadiance(float TemperatureK)
{
    const double T = (double)Finite(TemperatureK, 0.0f);
    if (T <= 0.0) { return 0.0f; }
    // Gauss-Legendre on [lo, hi] via the affine map x -> Half*x + Mid.
    const double Lo   = (double)InbandLowMicrons  * 1e-6;
    const double Hi   = (double)InbandHighMicrons * 1e-6;
    const double Half = 0.5 * (Hi - Lo);
    const double Mid  = 0.5 * (Hi + Lo);
    double Sum = 0.0;
    for (int32 i = 0; i < 8; ++i)
    {
        Sum += GLWeights[i] * SpectralRadiance(Half * GLNodes[i] + Mid, T);
    }
    return (float)(Sum * Half);
}

float RS::Thermal::BandTemperatureK(float Radiance)
{
    const float L = Finite(Radiance, 0.0f);
    // The bracket: 150 K is below any atmosphere this simulator models (the coldest in-band sky
    // it can produce is ~210 K) and 700 K is above any surface it renders. Outside it, return
    // the end rather than extrapolate — a saturated answer is inspectable, an extrapolated one
    // is not.
    double Lo = BandInverseLow_K, Hi = BandInverseHigh_K;
    if (L <= (double)BandRadiance((float)Lo)) { return (float)Lo; }
    if (L >= (double)BandRadiance((float)Hi)) { return (float)Hi; }
    // Bisection, not Newton: monotonicity is the only property this relies on (the header says
    // why), and 23 halvings of a 550 K bracket already reach 6.6e-5 K. 64 is the never-hit cap
    // that makes the loop terminate on its own terms rather than on the tolerance alone.
    // A midpoint further from the guide's answer than the margin needs no radiance: which side it lies on is known, for
    // the radiance only rises with temperature. The halvings, and so the answer, are those of a loop that asks every time.
    static const FBandInverseGuide Guide;
    constexpr double Margin_K = 0.002;   // 5 times the guide's error; the floats of a radiance and a midpoint blur it by under 1e-4 K
    const double About = Guide.About_K(L);
    for (int32 Iter = 0; Iter < 64 && (Hi - Lo) > 1e-4; ++Iter)
    {
        const double Mid = 0.5 * (Lo + Hi);
        const bool bBelow = FMath::Abs(Mid - About) > Margin_K ? Mid < About : (double)BandRadiance((float)Mid) < (double)L;
        if (bBelow) { Lo = Mid; } else { Hi = Mid; }
    }
    return (float)(0.5 * (Lo + Hi));
}

float RS::Thermal::VapourPressureFromClearSkyEmissivity(float Emissivity)
{
    const float Eps = Finite(Emissivity, BruntIntercept);
    if (Eps <= BruntIntercept) { return 0.0f; }   // below the form's floor — see the header
    const float Root = (Eps - BruntIntercept) / BruntSlope;
    return Root * Root;
}

float RS::Thermal::FixedClearSkyInbandTemperature_C(float ClearSkyTemperature_C,
                                                    float ReferenceAirTemperature_C)
{
    const float TFixC = Finite(ClearSkyTemperature_C,    NeutralAirTemperature_C);
    const float TRefC = Finite(ReferenceAirTemperature_C, NeutralAirTemperature_C);
    // The authored sky's TOTAL emissivity against the air it was authored against. This IS the
    // LBL total-emissivity definition (note §1 / LBL-14913 Eq. 7 — `L↓/(sigma·T_air⁴)`), so no
    // scale conversion happens on this leg; see the header for what the 0.035-0.045 note-§2.2
    // offset actually applies to.
    const float EpsClear = FixedClearSkyEmissivity(TFixC, TRefC);
    if (EpsClear >= 1.0f)
    {
        // GREY — an indoor ceiling. Return the authored number untouched.
        return TFixC;
    }
    // "What atmosphere would produce this sky?" — Li's own form, inverted, so a `Fixed` profile
    // walks the SAME dew-point → LBL → Eq. 11 chain a `Humidity` one does and the two agree for
    // the same sky. Measured agreement: 0.0000 K at four air/RH points (the automation test).
    const float Pw   = VapourPressureFromClearSkyEmissivity(EpsClear);
    const float Tdp  = DewPointFromVapourPressure_C(Pw);
    const float EpsW = WindowEmissivityFromTotal(ClearSkyTotalEmissivityLBL(Tdp));
    // Evaluated at the REFERENCE air, once. That is what pins it: the result is a temperature the
    // live air cannot move (ADR-0031 decision 1, amended). An authored sky colder than Li's form
    // can reach lands on the dew-point clamp, i.e. on "the driest window this model can defend",
    // and says so by being a floor rather than an extrapolation.
    return SkyTemperatureInbandFromEmissivity(EpsW, TRefC);
}

float RS::Thermal::SkyInbandClearEmissivity(float Handle,
                                            bool bPinnedTemperature,
                                            float AirTemperature_C)
{
    if (!bPinnedTemperature)
    {
        // `Humidity`: the handle is the LBL total emissivity from the LIVE dew point.
        const float Es = Finite(Handle, 1.0f);
        if (Es < 1.0f) { return WindowEmissivityFromTotal(Es); }
        // A saturated atmosphere (T_dp above the quadratic's eps_s = 1 crossing, ≈ 35.3 °C) is
        // grey: it radiates the same effective temperature in every band, which for the
        // `Humidity` model — whose eps clamps at 1 — is the air itself. Fall through to the
        // pinned-temperature form with the air as the pinned value, so the two branches share
        // one expression instead of one of them carrying a special case.
        return 1.0f;
    }
    // `Fixed` (and the grey case): the handle is a pinned in-band CLEAR TEMPERATURE. Express it
    // as the emissivity that reproduces it against the LIVE air, so the cloud term below can act
    // in emissivity space and `n = 0` returns the pinned temperature exactly, air-independent.
    const float TAirK    = Finite(AirTemperature_C, NeutralAirTemperature_C) + CelsiusToKelvin;
    const float TPinnedK = Finite(Handle,           NeutralAirTemperature_C) + CelsiusToKelvin;
    // A pinned sky at or below absolute zero is not a sky: the GREY branch of
    // `FixedClearSkyInbandTemperature_C` hands an authored one through as given. The same
    // fallback as `FixedClearSkyEmissivity` — "the sky is the air", the LIVE air — so the in-band
    // sky agrees with the broadband one instead of landing on BandTemperatureK's 150 K floor.
    if (TPinnedK <= 0.0f) { return 1.0f; }
    const float BAir     = BandRadiance(TAirK);
    if (BAir <= KINDA_SMALL_NUMBER) { return 1.0f; }
    return BandRadiance(TPinnedK) / BAir;
}

float RS::Thermal::ApplyCloudCoverInband(float ClearWindowEmissivity,
                                         float CloudCover,
                                         float AirTemperature_C)
{
    const float EwClear = Finite(ClearWindowEmissivity, 1.0f);
    const float N       = FMath::Clamp(Finite(CloudCover, 0.0f), 0.0f, 1.0f);
    if (N <= 0.0f) { return EwClear; }   // exactly clear at n = 0, no Planck round-trip at all
    const float TAirK = Finite(AirTemperature_C, NeutralAirTemperature_C) + CelsiusToKelvin;
    const float BAir  = BandRadiance(TAirK);
    if (BAir <= KINDA_SMALL_NUMBER) { return EwClear; }
    // Ref: in-band note §3 — Kimball et al. 1982's structure in the window's own units. The deck
    // radiates at its BASE, 6.5 K/km × 2 km below screen air, so `Gamma` is 0.79-0.82 here and
    // the term can never close the window completely: under a solid deck the in-band sky lands
    // between `T_air − 13` and `T_air`, which is the physically right answer and the reason the
    // broadband and in-band skies converge under overcast without meeting.
    const float Gamma = BandRadiance(TAirK - InbandCloudBaseDepression_K) / BAir;
    const float Ew    = EwClear + (1.0f - EwClear) * N * Gamma;
    // Same ceiling rule as `ApplyCloudCover`: a grey sky WARMER than its air (the indoor ceiling)
    // keeps its own value as the ceiling, because the term moves it toward air from above.
    const float Ceiling = FMath::Max(1.0f, EwClear);
    return FMath::Clamp(Ew, KINDA_SMALL_NUMBER, Ceiling);
}

float RS::Thermal::SkyTemperatureInbandFromEmissivity(float WindowEmissivity,
                                                      float AirTemperature_C)
{
    const float Ew    = FMath::Max(KINDA_SMALL_NUMBER, Finite(WindowEmissivity, 1.0f));
    const float TAirK = Finite(AirTemperature_C, NeutralAirTemperature_C) + CelsiusToKelvin;
    if (TAirK <= 0.0f) { return AirTemperature_C; }
    // Ref: in-band note §1 — Martin & Berdahl's own convention: an in-band emissivity IS the band
    // radiance over the band blackbody radiance at screen-level air temperature, and its apparent
    // temperature is the band-Planck inverse of the product. Note the shape difference from the
    // broadband `eps^(1/4)·T_air`: there is no closed form here, because the band is not `sigma·T⁴`.
    return BandTemperatureK(Ew * BandRadiance(TAirK)) - CelsiusToKelvin;
}

// ============================================================================
// ADR-0032 — the ANGULAR chain: what a TILTED surface reflects
// ============================================================================

float RS::Thermal::SkyAngularEmissivity(float TotalEmissivity, float CosZenith)
{
    const float Es = Finite(TotalEmissivity, 1.0f);
    // A grey sky has no angular structure — the equation below returns exactly 1 for eps_s = 1
    // anyway, but short-circuiting says so and keeps the indoor ceiling free of a quadrature.
    if (Es >= 1.0f) { return 1.0f; }
    // The air mass `1/cos θ` diverges AT the horizon. The floor is a slip-guard on a quadrature
    // node landing on θ = 90°, not a model statement: the equation is already unvalidated past
    // 80° (see the DEBT at `AngularCoeffA`), and by then `eps_s(θ)` is within a percent of 1.
    const float Ct = FMath::Max(Finite(CosZenith, 1.0f), 1e-4f);
    const float B  = AngularCoeffA * Es + AngularCoeffB;       // b
    const float Tt = AngularCoeffC * Es + AngularCoeffD;       // t(λ)/t̄
    const float Ang = 1.0f - (1.0f - Es) * Tt * FMath::Exp(B * (1.7f - 1.0f / Ct));
    // Bounded: an emissivity is a fraction. The upper clamp can bind near the horizon at low
    // eps_s, which is the over-prediction the authors warn about rather than a coding error.
    return FMath::Clamp(Ang, 0.0f, 1.0f);
}

float RS::Thermal::TiltSkyPartShape(float TotalEmissivity, float TiltBeta_rad)
{
    const float Es = Finite(TotalEmissivity, 1.0f);
    if (Es >= 1.0f) { return 1.0f; }                       // grey: flat in β
    const float Beta = FMath::Clamp(Finite(TiltBeta_rad, 0.0f), 0.0f, PI);

    // 1-D quadrature over the zenith angle; the azimuth integral of `(ω·n)` over the VISIBLE
    // azimuths is closed-form (see the header).
    double Weight[ZenithNodes], Emissivity[ZenithNodes];
    const double Den = TiltNodeWeights(Beta, Weight);
    ZenithNodeEmissivity(Es, Emissivity);
    return TiltMean(Es, Emissivity, Weight, Den);
}

float RS::Thermal::SkyViewFactorFromTilt(float CosTiltBeta)
{
    return FMath::Clamp(0.5f * (1.0f + FMath::Clamp(Finite(CosTiltBeta, 1.0f), -1.0f, 1.0f)),
                        0.0f, 1.0f);
}

float RS::Thermal::CosTiltFromSkyViewFactor(float SkyViewFactor)
{
    // The exact inverse of `SkyViewFactorFromTilt` on [0,1] — and see the header for the ONE
    // condition under which it is also the exact inverse of what the G-buffer channel carries.
    const float F = FMath::Clamp(Finite(SkyViewFactor, 1.0f), 0.0f, 1.0f);
    return FMath::Clamp(2.0f * F - 1.0f, -1.0f, 1.0f);
}

float RS::Thermal::FSkyTiltTable::EvaluateAtCosTilt(float CosTiltBeta) const
{
    const float Ct = FMath::Clamp(Finite(CosTiltBeta, 1.0f), -1.0f, 1.0f);
    const float BetaDeg = FMath::RadiansToDegrees(FMath::Acos(Ct));
    const float Pos = FMath::Clamp(BetaDeg / TiltTableStepDeg,
                                   0.0f, float(TiltTableEntries - 1));
    const int32 Lo = FMath::Clamp(FMath::FloorToInt(Pos), 0, TiltTableEntries - 2);
    const float Frac = Pos - float(Lo);
    return FMath::Lerp(WindowEmissivity[Lo], WindowEmissivity[Lo + 1], Frac);
}

RS::Thermal::FSkyTiltTable RS::Thermal::BuildSkyTiltTable(float TotalEmissivityLBL,
                                                          float ClearWindowEmissivity,
                                                          float CloudCover,
                                                          float AirTemperature_C)
{
    FSkyTiltTable T;
    const float Es      = Finite(TotalEmissivityLBL, 1.0f);
    const float EwClear = FMath::Max(KINDA_SMALL_NUMBER, Finite(ClearWindowEmissivity, 1.0f));

    // VALIDITY IS DECIDED ON THE INPUTS, before any flooring. An environment that never went
    // through `ResolveSky` carries zeros, and zeros are not a sky — the caller must fall back to
    // ADR-0031's single hemispherical endpoint rather than reflect whatever the floors produce.
    // `eps_w` above 1 is legitimate (the indoor ceiling), so the upper bound is generous; what is
    // rejected is non-finite, non-positive, or absurd.
    T.bBuiltFromResolvedSky =
        FMath::IsFinite(AirTemperature_C)
        && FMath::IsFinite(ClearWindowEmissivity) && ClearWindowEmissivity > KINDA_SMALL_NUMBER
        && ClearWindowEmissivity <= 2.0f
        && FMath::IsFinite(TotalEmissivityLBL) && TotalEmissivityLBL > KINDA_SMALL_NUMBER;

    // SHAPE from the angular equation, LEVEL from the resolve. The ratio against the integral's
    // OWN beta = 0 value is what makes entry 0 exact: the integral and Eq. 11 differ by the
    // `2E₃(b) ≈ e^(−1.7b)` approximation (~0.002, ~0.3 K), and taking the ratio cancels it
    // identically instead of leaving it as a silent shift on every face-up pixel in the suite.
    float Shape[TiltTableEntries];
    TiltTableShapes(Es, Shape, TiltTableEntries);
    const float Shape0 = Shape[0];
    for (int32 j = 0; j < TiltTableEntries; ++j)
    {
        const float Ratio = (Shape0 > KINDA_SMALL_NUMBER) ? (Shape[j] / Shape0) : 1.0f;
        // Cloud is applied PER ENTRY to the CLEAR part only — see the header for why the deck
        // does not get the vapour's angular law.
        //
        // THE CEILING IS `max(1, EwClear)`, NOT 1 — the same rule `ApplyCloudCoverInband` and
        // `ApplyCloudCover` both carry, and for the same reason. `eps_w > 1` is the INDOOR
        // CEILING: a surface under a ceiling warmer than the air it sits in. A hard clamp at 1
        // here read as "obviously an emissivity cannot exceed 1" and was WRONG — it silently
        // moved the Indoor profile's authored sky down to the air temperature, which is the one
        // number `Fixed` exists to hold. Caught by the identity test's grey row (measured:
        // 1.007927 clamped to 1.000000, a 0.5 K shift on every indoor pixel), not by reasoning.
        const float Ceiling = FMath::Max(1.0f, EwClear);
        T.WindowEmissivity[j] = ApplyCloudCoverInband(FMath::Min(EwClear * Ratio, Ceiling),
                                                      CloudCover, AirTemperature_C);
    }
    return T;
}

RS::Thermal::FSkyDirectionTable RS::Thermal::BuildSkyDirectionTable(float TotalEmissivityLBL, float ClearWindowEmissivity,
                                                                    float CloudCover, float AirTemperature_C)
{
    // BuildSkyTiltTable's rule with one direction in place of a tilted surface's half sky: the same level, the same
    // ceiling, the same cloud on the clear part.
    FSkyDirectionTable T;
    const float Es      = Finite(TotalEmissivityLBL, 1.0f);
    const float EwClear = FMath::Max(KINDA_SMALL_NUMBER, Finite(ClearWindowEmissivity, 1.0f));
    const float Ceiling = FMath::Max(1.0f, EwClear);
    float Shape0;
    TiltTableShapes(Es, &Shape0, 1);
    for (int32 j = 0; j < SkyDirectionEntries; ++j)
    {
        const float SinElevation = FMath::Sin(FMath::DegreesToRadians(float(j) * SkyDirectionStepDeg));
        const float Ratio = (Shape0 > KINDA_SMALL_NUMBER) ? SkyAngularEmissivity(Es, SinElevation) / Shape0 : 1.0f;
        T.WindowEmissivity[j] = ApplyCloudCoverInband(FMath::Min(EwClear * Ratio, Ceiling), CloudCover, AirTemperature_C);
    }
    return T;
}

float RS::Thermal::FixedClearSkyTotalEmissivityLBL(float ClearSkyTemperature_C,
                                                    float ReferenceAirTemperature_C)
{
    // The same chain `FixedClearSkyInbandTemperature_C` walks, stopped one link early at eps_s.
    // Kept as its own entry point rather than returned by reference out of that function: the two
    // are read at different times (the twin at resolve, this at table-build) and a shared out-param
    // would make the resolve's one-expression form harder to read than the duplicated four lines.
    const float TFixC = Finite(ClearSkyTemperature_C,    NeutralAirTemperature_C);
    const float TRefC = Finite(ReferenceAirTemperature_C, NeutralAirTemperature_C);
    const float EpsClear = FixedClearSkyEmissivity(TFixC, TRefC);
    if (EpsClear >= 1.0f) { return 1.0f; }   // GREY — an indoor ceiling has no angular law
    return ClearSkyTotalEmissivityLBL(
        DewPointFromVapourPressure_C(VapourPressureFromClearSkyEmissivity(EpsClear)));
}

RS::Thermal::FSkyResolveResult RS::Thermal::ResolveSky(const FSkyResolveInputs& In)
{
    FSkyResolveResult R;
    const float Air = Finite(In.AirTemperature_C, NeutralAirTemperature_C);

    switch (In.Model)
    {
    case EClearSkyModel::Fixed:
        // The author stated the clear sky. Turn it into the emissivity it implies against the
        // LIVE air, so decision 2's one cloud rule can act on it exactly as it does on the
        // humidity model's. At `n = 0` this round-trips to the authored temperature exactly.
        // `vapour_pressure_hpa` stays 0: nothing here read the humidity, and a P_w reported
        // beside a sky that ignored it invites the reader to connect the two.
        R.ClearEmissivity    = FixedClearSkyEmissivity(In.FixedClearSkyTemperature_C, Air);
        R.VapourPressure_hPa = 0.0f;
        break;

    case EClearSkyModel::Humidity:
    default:
        // DEBT(physics): the humidity is ONE CONSTANT per profile (50 % unless authored), and
        // real RH swings inversely with air temperature through the day because the DEW POINT is
        // what is conserved, not the RH. At constant RH this model puts slightly too much vapour
        // overhead at 14:00 and too little at 05:00 — a property of the profile, not of the sky
        // form. The proper version authors a dew point (or a diurnal RH curve) on
        // `UThermalClimateProfile` and derives RH from it. Ref: note §7 reason 1.
        R.VapourPressure_hPa = VapourPressure_hPa(Air, In.Humidity_pct);
        R.ClearEmissivity    = ClearSkyEmissivity(R.VapourPressure_hPa);
        break;
    }

    // ADR-0030 decision 2b: it cannot precipitate out of a clear sky. The cloud term runs on the
    // EFFECTIVE fraction, which a precipitating environment raises to 1 however its `CloudCover`
    // was authored — otherwise the clear-sky form is evaluated where there is demonstrably no
    // clear sky, and a snow cell reads a sky tens of degrees too cold.
    R.CloudFractionEffective = EffectiveCloudFraction(
        In.CloudCover, In.PrecipitationIntensity_mm_per_h);
    R.Emissivity       = ApplyCloudCover(R.ClearEmissivity, R.CloudFractionEffective);
    R.SkyTemperature_C = SkyTemperatureFromEmissivity(R.Emissivity, Air);

    // ---- THE SECOND SKY (ADR-0031) ----
    // Same site, same P_w, same n_eff — it is one resolve that produces two numbers, not a second
    // resolve. The ONLY thing that differs is which measured emissivity chain each walks:
    //   Humidity : P_w → T_dp → eps_s (Berdahl & Martin, LBL pyrgeometer scale) → eps_w (Eq. 11)
    //   Fixed    : the authored clear sky against the live air IS the total emissivity handle —
    //              there is no dew point behind an authored number. ADR-0031 decision 1.
    // Under `Fixed` this puts a grey-scale eps into an LBL-scale map; that is the ADR's choice
    // and its size is the note's §2.2 caveat (7-9 K). It is exact where it matters most — the
    // indoor ceiling, where eps_s >= 1 short-circuits to the authored value verbatim.
    {
        float ClearInbandEps;
        if (In.Model == EClearSkyModel::Fixed)
        {
            // PINNED at authoring time, against the REFERENCE air — not the live one. See
            // `FixedClearSkyInbandTemperature_C` for both reasons (cross-model consistency, and
            // "fixed means known"). At n = 0 this round-trips to the pinned value exactly.
            const float PinnedInband_C = FixedClearSkyInbandTemperature_C(
                In.FixedClearSkyTemperature_C, In.FixedClearSkyReferenceAir_C);
            ClearInbandEps = SkyInbandClearEmissivity(PinnedInband_C, /*bPinned*/ true, Air);
            // ADR-0032: the ANGULAR equation takes eps_s, not eps_w, and the `Fixed` path has no
            // live dew point — so re-walk the same pinned chain one link short of Eq. 11.
            R.InbandTotalEmissivityLBL = FixedClearSkyTotalEmissivityLBL(
                In.FixedClearSkyTemperature_C, In.FixedClearSkyReferenceAir_C);
        }
        else
        {
            // `Humidity`: the LIVE dew point, down LBL's own chain.
            const float EpsS = ClearSkyTotalEmissivityLBL(
                DewPointFromVapourPressure_C(R.VapourPressure_hPa));
            ClearInbandEps = SkyInbandClearEmissivity(EpsS, /*bPinned*/ false, Air);
            // ADR-0032: eps_s >= 1 is the GREY signal `SkyInbandClearEmissivity` keys off, and it
            // means the same thing to the angular equation — no structure. Clamped so the tilt
            // table reads one grey flag rather than re-deriving the branch.
            R.InbandTotalEmissivityLBL = FMath::Min(EpsS, 1.0f);
        }
        R.InbandClearEmissivity  = ClearInbandEps;
        R.InbandEmissivity       = ApplyCloudCoverInband(ClearInbandEps,
                                                         R.CloudFractionEffective, Air);
        R.SkyTemperatureInband_C = SkyTemperatureInbandFromEmissivity(R.InbandEmissivity, Air);
    }

    // DEBT(physics): a SOFT-EDGE BLEND between two regions that disagree about the clear-sky
    // MODEL is still not continuous in the in-band sky, though it is in the broadband one — but
    // the CAUSE changed on 2026-09-22 and so did the size. `LerpEnvironment` collapses such a
    // blend to `Fixed` at the lerped clear-sky temperature (ADR-0030 decision 2), and the `Fixed`
    // branch above pins its twin against the REFERENCE air. The old scale mismatch is gone (the
    // two models now agree to 0.0000 K for the same sky at the same air — the automation test
    // asserts it); what remains is pinned-vs-live air. Measured on a 22 °C-mean profile at RH 60:
    // 0.000 K at the profile's mean, +6.87 K at a 26.35 °C afternoon, −8.36 K at a 17.5 °C
    // pre-dawn. Fixing it properly still means carrying the in-band CLEAR temperature as its own
    // two-stage composition driver so the mixed-model branch can lerp it; not done here because
    // it widens the ADR rather than implementing it, and because the blend already reports
    // `Fixed` — i.e. it already tells the reader it collapsed to an authored sky.
    return R;
}

float RS::Thermal::ClearSkyTemperature_C(const FSkyResolveInputs& In)
{
    FSkyResolveInputs Clear = In;
    // A CLEAR sky means n_eff = 0, so the precipitation override is suppressed here too — this
    // is the endpoint a soft-edge blend lerps, not a sky anyone sees.
    Clear.CloudCover                     = 0.0f;
    Clear.PrecipitationIntensity_mm_per_h = 0.0f;
    return ResolveSky(Clear).SkyTemperature_C;
}
