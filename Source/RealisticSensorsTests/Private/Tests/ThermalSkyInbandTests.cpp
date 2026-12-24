// ThermalSkyInbandTests.cpp — the SECOND sky: 8-14 µm, hemispherical (RS ADR-0031).
//
// Seven PURE tests, no world. The band-Planck quadrature and its inverse; the research note's
// §5 worked rows; the two limits that say the model is the right SHAPE (in-band is always colder
// than broadband under a clear sky; a solid deck drives it to the cloud base, not past it); the
// `Fixed`/Indoor grey case; and — the one that says the CONSUMER actually changed — the note's
// apparent-temperature error table, run through the sensor's own radiance model.
//
// WHERE THE EXPECTED NUMBERS COME FROM. Every number below was computed OUTSIDE this codebase,
// in a throwaway Python model of the note's §6 chain (Magnus inverse → Berdahl & Martin Eq. 2 →
// Martin & Berdahl Eq. 11 → an 8-node Gauss-Legendre band-Planck integral and its bisection
// inverse), and then cross-checked against the note's own §5 table, which was itself computed
// independently of the plugin. Nothing here was read off the code under test.
//
// WHY THE NOTE'S PRINTED VALUES ARE NOT THE TIGHT BOUND. The note's §5 table walks `eps_s` through
// LBL-14913 Eq. 14, the LINEAR dew-point fit `0.709 + 0.00696·T_dp`; ADR-0031 decision 1 specifies
// Eq. 2, the 24-hour QUADRATIC. The note calls the difference "≤ 0.005 in eps_s, < 1 K" — the eps
// half is right (worst row 0.0043) and the temperature half is NOT: Eq. 11 is quadratic in eps_s,
// so it amplifies 0.0043 to 0.0086 in eps_w and 1.28 K in the in-band sky. Both bounds are
// asserted separately below — the note's printed value to 1.5 K, my own Eq. 2 recompute to 0.05 —
// so a coefficient typo (whole degrees) fails while the documented model difference does not.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include "Misc/AutomationTest.h"
#include "Thermal/ThermalSky.h"
#include "Control/ThermalEnvironment.h"
#include "Math/RandomStream.h"
// The sensor's OWN radiance model — see the PrivateIncludePaths note in the Build.cs.
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"

#include <cmath>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Agreement with MY independent Eq. 2 recompute. 0.05 °C is "the same arithmetic"; the
     *  chain has no tuned constant, so anything that moves it moves it by degrees. */
    constexpr float RecomputeTol_C = 0.05f;

    /** Agreement with the NOTE's printed §5 value, which used the LINEAR eps_s fit. The header
     *  says why 1.5 and not 0.05: the worst row differs by 1.28 K for a documented reason. */
    constexpr float NoteTol_C = 1.5f;

    /** An INDEPENDENT band-Planck reference — deliberately a different algorithm from the one
     *  under test (0.01 µm composite trapezoid in doubles, vs 8-node Gauss-Legendre). A
     *  reimplementation of the same quadrature would only prove the constants were copied. */
    double RefSpectralRadiance(double LambdaM, double TK)
    {
        constexpr double Hp = 6.62607015e-34, Cc = 2.99792458e8, Kb = 1.380649e-23;
        const double L5 = LambdaM * LambdaM * LambdaM * LambdaM * LambdaM;
        return (2.0 * Hp * Cc * Cc / L5) / std::expm1((Hp * Cc) / (LambdaM * Kb * TK));
    }

    /** 8-14 µm band radiance by composite trapezoid at a 0.01 µm step (600 intervals). */
    double RefBandRadiance(double TK)
    {
        constexpr double Lo = 8.0e-6, Hi = 14.0e-6;
        constexpr int32  N  = 600;
        const double Step = (Hi - Lo) / double(N);
        double Sum = 0.5 * (RefSpectralRadiance(Lo, TK) + RefSpectralRadiance(Hi, TK));
        for (int32 i = 1; i < N; ++i) { Sum += RefSpectralRadiance(Lo + Step * double(i), TK); }
        return Sum * Step;
    }

    RS::Thermal::FSkyResolveResult Clear(float Air_C, float RH_pct)
    {
        return RS::Thermal::ResolveSky({ Air_C, RH_pct, 0.0f, 0.0f, EClearSkyModel::Humidity, 0.0f });
    }

    RS::Thermal::FSkyResolveResult Cloudy(float Air_C, float RH_pct, float N)
    {
        return RS::Thermal::ResolveSky({ Air_C, RH_pct, N, 0.0f, EClearSkyModel::Humidity, 0.0f });
    }

    /** `Ref_C` is the air the fixed sky was AUTHORED against (the profile's mean); `Air_C` is the
     *  LIVE air. Since 2026-09-22 the in-band twin is pinned against the former and must not move
     *  with the latter — the whole point of ADR-0031 decision 1's amendment, so every call here
     *  states both rather than letting one default. */
    RS::Thermal::FSkyResolveResult FixedSky(float Fixed_C, float Air_C, float N, float Ref_C)
    {
        return RS::Thermal::ResolveSky(
            { Air_C, 50.0f, N, 0.0f, EClearSkyModel::Fixed, Fixed_C, Ref_C });
    }
}

// ----------------------------------------------------------------------------
// 1. The band-Planck quadrature, against an independent 0.01 µm reference.
//    SEEN RED (measured, log AutomationInband_RED1_quadrature.log): the 8 Gauss-Legendre
//    weights were replaced by 8 equal 0.25 weights — a "reasonable-looking" uniform rule.
//    B_band(+30 °C) read 5.654659e+01 against the reference 5.761048e+01: −1.847 %, 18x the
//    bound, and all 9 temperature rows failed (as did tests 3, 6 and 7 downstream).
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandQuadratureTest,
    "RealisticSensors.Thermal.Sky.Inband.BandQuadrature",
    TestFlags)
bool FRSThermalSkyInbandQuadratureTest::RunTest(const FString& Parameters)
{
    // 0.1 % is the ADR's stated requirement. The measured error is ~1e-5 %, five orders inside
    // it — the bound is set where a WRONG QUADRATURE fails, not where this one sits, so that a
    // later node-count change has room without silently loosening anything.
    constexpr double MaxRelErrorPct = 0.1;
    const float TempsC[] = { -60.0f, -40.0f, -20.0f, 0.0f, 20.0f, 30.0f, 40.0f, 60.0f, 80.0f };
    for (float TC : TempsC)
    {
        const double TK  = double(TC) + 273.15;
        const double Ref = RefBandRadiance(TK);
        const double Got = double(RS::Thermal::BandRadiance(float(TK)));
        const double ErrPct = 100.0 * FMath::Abs(Got - Ref) / Ref;
        AddInfo(FString::Printf(TEXT("B_band(%+.0f °C): got %.6e, ref(0.01 µm trapezoid) %.6e — rel err %.6f %%"),
                                TC, Got, Ref, ErrPct));
        TestTrue(FString::Printf(TEXT("B_band quadrature error < %.2f %% at %+.0f °C"), MaxRelErrorPct, TC),
                 ErrPct < MaxRelErrorPct);
        // Monotone in T is what makes the bisection inverse well posed — asserted, not assumed.
        if (TC > -60.0f)
        {
            TestTrue(TEXT("B_band is increasing in T"),
                     RS::Thermal::BandRadiance(float(TK)) > RS::Thermal::BandRadiance(float(TK) - 1.0f));
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// 2. The band-Planck inverse round-trips to 0.01 K.
//    SEEN RED (measured, log AutomationInband_RED2_bisection.log): the bisection's convergence
//    tolerance was widened from 1e-4 K to 1.0 K. Worst round-trip error became 0.265045 K at
//    +2 °C — 26x the bound — and 69 of the 71 rows failed.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandInverseTest,
    "RealisticSensors.Thermal.Sky.Inband.BandInverse",
    TestFlags)
bool FRSThermalSkyInbandInverseTest::RunTest(const FString& Parameters)
{
    constexpr float RoundTripTol_K = 0.01f;
    float Worst = 0.0f; float WorstAt = 0.0f;
    for (int32 TC = -60; TC <= 80; TC += 2)
    {
        const float TK  = float(TC) + 273.15f;
        const float Got = RS::Thermal::BandTemperatureK(RS::Thermal::BandRadiance(TK));
        const float Err = FMath::Abs(Got - TK);
        if (Err > Worst) { Worst = Err; WorstAt = float(TC); }
        TestTrue(FString::Printf(TEXT("B⁻¹(B(%d °C)) round-trips within %.3f K (err %.5f)"),
                                 TC, RoundTripTol_K, Err),
                 Err < RoundTripTol_K);
    }
    AddInfo(FString::Printf(TEXT("worst round-trip error %.6f K, at %+.0f °C (bound %.3f K)"),
                            Worst, WorstAt, RoundTripTol_K));
    return true;
}

// ----------------------------------------------------------------------------
// 3. The research note's §5 worked rows — the model's numbers, row by row.
//    SEEN RED (measured, log AutomationInband_RED3_windoweps.log): `WindowEps2` was changed
//    1.807 → 1.907, a plausible transcription slip off a noisy 1982 scan. The 26.35 °C row read
//    ε_w 0.59612 (expected 0.53016) and T_inband −4.267 against my recompute's −10.417 and the
//    note's −10.3 — 6.15 K out on a 0.05 K bound — and all four rows failed both bounds.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandWorkedTableTest,
    "RealisticSensors.Thermal.Sky.Inband.WorkedTable",
    TestFlags)
bool FRSThermalSkyInbandWorkedTableTest::RunTest(const FString& Parameters)
{
    // air °C, RH %, expected T_dp °C, expected eps_w, MY Eq. 2 recompute of T_inband °C,
    // and the note §5 "Hemispherical: M&B" printed value (its Eq. 14 chain).
    struct FRow { float Air; float RH; float Tdp; float EpsW; float Inband; float NoteInband; };
    const FRow Rows[] =
    {
        { 26.35f, 50.0f, 15.10f, 0.53016f, -10.417f, -10.3f },
        { 18.10f, 50.0f,  7.51f, 0.41671f, -28.234f, -27.0f },
        { 35.00f, 20.0f,  8.70f, 0.43267f, -14.181f, -12.9f },
        {  5.00f, 70.0f, -0.02f, 0.32968f, -47.255f, -46.6f },
    };

    for (const FRow& R : Rows)
    {
        const RS::Thermal::FSkyResolveResult S = Clear(R.Air, R.RH);
        const float Tdp = RS::Thermal::DewPointFromVapourPressure_C(S.VapourPressure_hPa);
        AddInfo(FString::Printf(
            TEXT("air %.2f °C / RH %.0f %%: T_dp %.3f (exp %.2f) ε_w %.5f (exp %.5f) ")
            TEXT("T_inband %.3f (my recompute %.3f, note %.1f) — broadband %.3f, gap %.2f K"),
            R.Air, R.RH, Tdp, R.Tdp, S.InbandEmissivity, R.EpsW,
            S.SkyTemperatureInband_C, R.Inband, R.NoteInband,
            S.SkyTemperature_C, S.SkyTemperature_C - S.SkyTemperatureInband_C));
        TestTrue(FString::Printf(TEXT("T_dp at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(Tdp, R.Tdp, 0.01f));
        TestTrue(FString::Printf(TEXT("ε_w at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(S.InbandEmissivity, R.EpsW, 0.0005f));
        TestTrue(FString::Printf(TEXT("T_inband vs my recompute at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(S.SkyTemperatureInband_C, R.Inband, RecomputeTol_C));
        TestTrue(FString::Printf(TEXT("T_inband vs note §5 at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(S.SkyTemperatureInband_C, R.NoteInband, NoteTol_C));
        // Clear sky: the in-band cloud term is the identity, so `InbandEmissivity` IS eps_w.
        TestTrue(TEXT("in-band ε is the clear window ε at n=0"),
                 FMath::IsNearlyEqual(
                     S.InbandEmissivity,
                     RS::Thermal::SkyInbandClearEmissivity(
                         RS::Thermal::ClearSkyTotalEmissivityLBL(Tdp),
                         /*bPinnedTemperature*/ false, R.Air),
                     1e-6f));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 4. THE WINDOW IS COLDER. In-band <= broadband at n = 0, for every profile and a wide grid.
//    This is the sign the whole ADR rests on, so it is asserted as a law and not sampled.
//    SEEN RED (measured, log AutomationInband_RED5_colder.log): the grey short-circuit in
//    `SkyInbandClearEmissivity` was disabled AND the `eps_w <= 1` ceiling in
//    `WindowEmissivityFromTotal` was removed. The 40 °C / 80 % row then read in-band +41.21
//    against broadband +40.00 — WARMER than the air, which is impossible for a downwelling sky —
//    and 7 grid points failed (up to +74.78 vs +50.00 at 50 °C / 80 %).
//    WORTH RECORDING: disabling the grey short-circuit ALONE does NOT fail this test (measured,
//    RED4 log — the eps_w ceiling clamps to 1 and the two skies tie at air, gap 0.000 K). This
//    test's green is therefore a claim about the CEILING as much as about the grey rule; test 6
//    is what actually guards the grey rule.
//    (Both probes were run on 2026-09-21, before the `Fixed` path was split out into
//    `FixedClearSkyInbandTemperature_C` on 09-22. The rows above are `Humidity` rows and the
//    Humidity grey rule still lives in `SkyInbandClearEmissivity`, so both narratives still
//    describe the code they name. The `Fixed` half of this test is the block below, which was
//    added on 09-22 and carries its own domain statement.)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandColderTest,
    "RealisticSensors.Thermal.Sky.Inband.ColderThanBroadband",
    TestFlags)
bool FRSThermalSkyInbandColderTest::RunTest(const FString& Parameters)
{
    int32 Checked = 0; float WorstGap = 1e9f; float WorstAir = 0.0f, WorstRH = 0.0f;
    for (int32 AirC = -40; AirC <= 50; AirC += 5)
    {
        for (float RH : { 1.0f, 5.0f, 20.0f, 50.0f, 80.0f, 100.0f })
        {
            const RS::Thermal::FSkyResolveResult S = Clear(float(AirC), RH);
            const float Gap = S.SkyTemperature_C - S.SkyTemperatureInband_C;
            if (Gap < WorstGap) { WorstGap = Gap; WorstAir = float(AirC); WorstRH = RH; }
            TestTrue(FString::Printf(
                         TEXT("in-band (%.2f) <= broadband (%.2f) at air %d °C / RH %.0f %%"),
                         S.SkyTemperatureInband_C, S.SkyTemperature_C, AirC, RH),
                     S.SkyTemperatureInband_C <= S.SkyTemperature_C + 1e-3f);
            // And never below absolute zero, which an unclamped chain could reach.
            TestTrue(TEXT("in-band sky is above absolute zero"),
                     S.SkyTemperatureInband_C > -273.15f);
            ++Checked;
        }
    }
    AddInfo(FString::Printf(
        TEXT("%d (air, RH) points; smallest broadband−inband gap %.3f K at air %.0f °C / RH %.0f %%"),
        Checked, WorstGap, WorstAir, WorstRH));

    // ---- The same law under `Fixed`, ON ITS STATED DOMAIN (2026-09-22) ----
    // A `Fixed` profile may author ANY (clear sky, reference air) pair, including pairs no
    // atmosphere produces. The law holds wherever the authored sky is one Li's form can actually
    // reach — `eps_clear > 0.618`, the form's floor — and that is asserted here over 1950 points.
    // OUTSIDE it the law does NOT hold and that is correct, not a bug: below the floor the chain
    // lands on the dew-point clamp, so the in-band sky SATURATES at "the driest window this model
    // can defend" while the broadband sky keeps following the authored number down. Measured:
    // a −60 °C sky authored against 30 °C air (eps_clear 0.244) reads in-band −52.13 against
    // broadband −60.00, i.e. +7.87 K the "wrong" way — a sky of eps 0.24 is not an atmosphere.
    // The exception is stated at `FixedClearSkyInbandTemperature_C` and in ADR-0031's limits.
    int32 FixedChecked = 0, FixedSkipped = 0;
    for (int32 Tfix = -60; Tfix <= 30; Tfix += 2)
    {
        for (float Tref : { -10.0f, 0.0f, 10.0f, 20.0f, 30.0f })
        {
            const float EpsClear = RS::Thermal::FixedClearSkyEmissivity(float(Tfix), Tref);
            if (EpsClear <= RS::Thermal::BruntIntercept || EpsClear >= 1.0f)
            {
                ++FixedSkipped;   // outside Li's producible range, or grey — see above
                continue;
            }
            for (float N : { 0.0f, 0.5f, 1.0f })
            {
                for (float Air : { Tref - 10.0f, Tref, Tref + 10.0f })
                {
                    const RS::Thermal::FSkyResolveResult S = FixedSky(float(Tfix), Air, N, Tref);
                    TestTrue(FString::Printf(
                                 TEXT("Fixed: in-band (%.2f) <= broadband (%.2f) — sky %d °C authored at %.0f °C, live %.0f °C, n %.2f"),
                                 S.SkyTemperatureInband_C, S.SkyTemperature_C, Tfix, Tref, Air, N),
                             S.SkyTemperatureInband_C <= S.SkyTemperature_C + 1e-3f);
                    ++FixedChecked;
                }
            }
        }
    }
    AddInfo(FString::Printf(
        TEXT("Fixed profiles: %d points inside Li's producible range checked, %d (sky, ref-air) pairs skipped as outside it"),
        FixedChecked, FixedSkipped));
    return true;
}

// ----------------------------------------------------------------------------
// 5. A SOLID DECK radiates at the cloud BASE, not at screen air. n → 1 must land the in-band
//    sky in [T_air − 13, T_air] — closing on the air, but never reaching it.
//    SEEN RED (measured, log AutomationInband_RED6_cloudbase.log): `InbandCloudBaseDepression_K`
//    was set to 0 — "a deck is at air temperature", the broadband term's own idealisation. At
//    air 26.35 °C the n=1 in-band sky read exactly 26.350 with ε_w,all 1.00000, and all 5 rows
//    failed the strict `< air` bound.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandCloudLimitTest,
    "RealisticSensors.Thermal.Sky.Inband.CloudLimit",
    TestFlags)
bool FRSThermalSkyInbandCloudLimitTest::RunTest(const FString& Parameters)
{
    const float Airs[] = { 26.35f, 18.10f, 35.0f, 5.0f, -10.0f };
    for (float Air : Airs)
    {
        const RS::Thermal::FSkyResolveResult Overcast = Cloudy(Air, 60.0f, 1.0f);
        const RS::Thermal::FSkyResolveResult ClearSky = Cloudy(Air, 60.0f, 0.0f);
        AddInfo(FString::Printf(
            TEXT("air %.2f °C: in-band clear %.3f → overcast %.3f (ε_w,all %.5f); band window [%.2f, %.2f]"),
            Air, ClearSky.SkyTemperatureInband_C, Overcast.SkyTemperatureInband_C,
            Overcast.InbandEmissivity, Air - 13.0f, Air));
        TestTrue(FString::Printf(TEXT("overcast in-band sky >= air − 13 K at air %.2f"), Air),
                 Overcast.SkyTemperatureInband_C >= Air - 13.0f - 1e-3f);
        TestTrue(FString::Printf(TEXT("overcast in-band sky < air at air %.2f"), Air),
                 Overcast.SkyTemperatureInband_C < Air - 1e-3f);
        TestTrue(FString::Printf(TEXT("cloud WARMS the in-band sky at air %.2f"), Air),
                 Overcast.SkyTemperatureInband_C > ClearSky.SkyTemperatureInband_C);
        // Monotone in n — a soft-edged weather cell ramps n across its skirt, so a
        // non-monotone term would put a band in the sky where the blend exists to remove one.
        float Prev = -1e9f;
        for (int32 Step = 0; Step <= 10; ++Step)
        {
            const float T = Cloudy(Air, 60.0f, float(Step) * 0.1f).SkyTemperatureInband_C;
            TestTrue(FString::Printf(TEXT("in-band sky monotone in n at air %.2f (n=%.1f)"),
                                     Air, float(Step) * 0.1f),
                     T >= Prev - 1e-4f);
            Prev = T;
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// 6. `Fixed` and the INDOOR CEILING. A grey sky (eps_s >= 1) has no window, so the in-band sky
//    IS the authored value — ADR-0031 decision 1. Below that the chain applies normally.
//    SEEN RED (measured at the CURRENT site, log inband2_5a996f9/Sky_RED10_greyoff.log): the
//    grey short-circuit in `FixedClearSkyInbandTemperature_C` was disabled, so the Indoor ceiling
//    fell through the Li inverse and Eq. 11 like an atmosphere. It read 13.9823 °C at every live
//    air against its authored 21.0000 — 7.0 K of silent drift on the one number `Fixed` exists to
//    hold exactly, against a 0.002 K bound. (The 2026-09-21 probe measured the same defect at the
//    branch's previous home in `SkyInbandClearEmissivity`, where it cost 0.5-1.0 K; the move to
//    the pinned chain made the consequence larger, not smaller, because the fall-through now
//    walks the whole atmosphere chain.)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandFixedTest,
    "RealisticSensors.Thermal.Sky.Inband.FixedAndIndoor",
    TestFlags)
bool FRSThermalSkyInbandFixedTest::RunTest(const FString& Parameters)
{
    // The Indoor preset: a 21 °C ceiling authored against its own 21 °C mean air, over live air
    // that drifts ±0.5 K around it. GREY at every live air, so the ceiling comes back verbatim.
    for (float Air : { 21.0f, 20.5f, 20.0f })
    {
        const RS::Thermal::FSkyResolveResult S = FixedSky(21.0f, Air, 0.0f, /*Ref*/ 21.0f);
        AddInfo(FString::Printf(
            TEXT("Indoor: ceiling 21.0 °C (authored at 21.0) over live air %.2f — ε_clear %.6f, in-band %.4f, broadband %.4f"),
            Air, S.ClearEmissivity, S.SkyTemperatureInband_C, S.SkyTemperature_C));
        TestTrue(FString::Printf(TEXT("grey ceiling: in-band == 21.0 at live air %.2f"), Air),
                 FMath::IsNearlyEqual(S.SkyTemperatureInband_C, 21.0f, 0.002f));
        TestTrue(TEXT("grey ceiling: in-band == broadband"),
                 FMath::IsNearlyEqual(S.SkyTemperatureInband_C, S.SkyTemperature_C, 0.002f));
    }

    // S12's radiometric sky: TemperateWinter serialises `Fixed` at −10 °C with cloud 0.3, and its
    // own mean air is 3.0 °C, which is the air that sky was authored against.
    //
    // MY HAND CHAIN, computed outside this codebase (the numbers the code must reproduce):
    //   ε_clear = (263.15/276.15)⁴ = 0.824581        (the authored sky against its reference air)
    //   P_w     = ((0.824581 − 0.618)/0.056)² = 13.6083 hPa      (Li Eq. 22c, inverted)
    //   T_dp    = 243.04·ln(13.6083/6.1094)/(17.625 − ln(…)) = 11.5690 °C
    //   ε_s     = 0.711 + 0.56·0.115690 + 0.73·0.115690² = 0.785557   (Berdahl & Martin Eq. 2)
    //   ε_w     = −0.034 − 0.773·0.785557 + 1.807·0.785557² = 0.473864 (Eq. 11)
    //   T       = B⁻¹(0.473864·B(276.15 K)) = −33.8369 °C
    {
        const float Pinned = RS::Thermal::FixedClearSkyInbandTemperature_C(-10.0f, 3.0f);
        AddInfo(FString::Printf(TEXT("S12 pinned in-band clear sky: %.4f °C (hand chain −33.8369)"), Pinned));
        TestTrue(TEXT("S12 pinned in-band clear == my hand chain −33.8369"),
                 FMath::IsNearlyEqual(Pinned, -33.8369f, RecomputeTol_C));
        // Each link, so a failure says WHICH one moved rather than only that the answer did.
        const float EpsClear = RS::Thermal::FixedClearSkyEmissivity(-10.0f, 3.0f);
        const float Pw       = RS::Thermal::VapourPressureFromClearSkyEmissivity(EpsClear);
        const float Tdp      = RS::Thermal::DewPointFromVapourPressure_C(Pw);
        const float EpsS     = RS::Thermal::ClearSkyTotalEmissivityLBL(Tdp);
        const float EpsW     = RS::Thermal::WindowEmissivityFromTotal(EpsS);
        AddInfo(FString::Printf(TEXT("  chain: ε_clear %.6f → P_w %.4f hPa → T_dp %.4f → ε_s %.6f → ε_w %.6f"),
                                EpsClear, Pw, Tdp, EpsS, EpsW));
        TestTrue(TEXT("S12 ε_clear"), FMath::IsNearlyEqual(EpsClear, 0.824581f, 0.0005f));
        TestTrue(TEXT("S12 P_w (Li inverse)"), FMath::IsNearlyEqual(Pw, 13.6083f, 0.005f));
        TestTrue(TEXT("S12 T_dp"), FMath::IsNearlyEqual(Tdp, 11.5690f, 0.01f));
        TestTrue(TEXT("S12 ε_s (LBL)"), FMath::IsNearlyEqual(EpsS, 0.785557f, 0.0005f));
        TestTrue(TEXT("S12 ε_w (Eq. 11)"), FMath::IsNearlyEqual(EpsW, 0.473864f, 0.0005f));

        // With its authored cloud 0.3, at its own mean air and at the air the stage actually runs.
        const RS::Thermal::FSkyResolveResult At3 = FixedSky(-10.0f, 3.0f, 0.3f, 3.0f);
        const RS::Thermal::FSkyResolveResult AtS = FixedSky(-10.0f, 5.4749f, 0.3f, 3.0f);
        AddInfo(FString::Printf(
            TEXT("S12 with n=0.3: at air 3.0 → %.4f, at the stage's 5.4749 → %.4f (broadband %.4f / %.4f)"),
            At3.SkyTemperatureInband_C, AtS.SkyTemperatureInband_C,
            At3.SkyTemperature_C, AtS.SkyTemperature_C));
        TestTrue(TEXT("S12 n=0.3 at air 3.0 == −23.391"),
                 FMath::IsNearlyEqual(At3.SkyTemperatureInband_C, -23.391f, RecomputeTol_C));
        TestTrue(TEXT("S12 n=0.3 at air 5.4749 == −22.532"),
                 FMath::IsNearlyEqual(AtS.SkyTemperatureInband_C, -22.532f, RecomputeTol_C));
        TestTrue(TEXT("S12 fixed sky: in-band colder than broadband"),
                 At3.SkyTemperatureInband_C < At3.SkyTemperature_C);
    }

    // A `Fixed` sky authored far BELOW its reference air is outside Li's producible range
    // (ε_clear 0.400 < 0.618), so the chain lands on the dew-point clamp rather than
    // extrapolating. It must still be finite, positive in ε, and above absolute zero.
    {
        const RS::Thermal::FSkyResolveResult S = FixedSky(-40.0f, 20.0f, 0.0f, /*Ref*/ 20.0f);
        AddInfo(FString::Printf(
            TEXT("extreme fixed sky −40 authored at 20: ε_clear %.5f (below Li's 0.618 floor) ε_w %.5f in-band %.3f"),
            S.ClearEmissivity, S.InbandEmissivity, S.SkyTemperatureInband_C));
        TestTrue(TEXT("ε_w stays positive on an extreme fixed sky"), S.InbandEmissivity > 0.0f);
        TestTrue(TEXT("in-band sky stays above absolute zero"), S.SkyTemperatureInband_C > -273.15f);
        TestTrue(TEXT("extreme fixed sky lands on the dew-point clamp (−57.750)"),
                 FMath::IsNearlyEqual(S.SkyTemperatureInband_C, -57.7504f, RecomputeTol_C));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 6b. "FIXED" MEANS KNOWN — the in-band twin of an authored sky does not move with the live air.
//    This is ADR-0031 decision 1 as amended 2026-09-22, and it is the defect the fresh-context
//    review found: the broadband resolve returns an authored sky verbatim at n = 0 whatever the
//    air is doing, and the in-band twin did NOT — it moved −0.6 K per +1 K of air, the opposite
//    sign to any real sky.
//    SEEN RED (measured, log inband2_5a996f9/Sky_RED8_airdrift.log): the pin was removed — the
//    Fixed chain evaluated against the LIVE air instead of the reference air, everything else
//    unchanged. S12's "fixed" −10 °C sky then read −22.0097 / −33.8368 / −56.5780 / −54.9286 °C
//    at live air −5 / 3 / 15 / 25: a 34.6 K spread, and not even monotone (the dew-point clamp
//    turns it around above ~20 °C air). 3 of the 4 invariance rows failed — the air = 3 row
//    passes by construction, because there the reference air IS the live air, which is exactly
//    why a single-air test could never have caught this.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandFixedIsPinnedTest,
    "RealisticSensors.Thermal.Sky.Inband.FixedIsPinned",
    TestFlags)
bool FRSThermalSkyInbandFixedIsPinnedTest::RunTest(const FString& Parameters)
{
    // S12's sky, authored against its own 3 °C mean, seen at four very different live airs.
    const float Ref = 3.0f;
    const float Expected = -33.8369f;
    for (float Air : { -5.0f, 3.0f, 15.0f, 25.0f })
    {
        const RS::Thermal::FSkyResolveResult S = FixedSky(-10.0f, Air, 0.0f, Ref);
        AddInfo(FString::Printf(
            TEXT("fixed −10 °C authored at 3.0, live air %.1f: in-band %.4f (broadband %.4f)"),
            Air, S.SkyTemperatureInband_C, S.SkyTemperature_C));
        TestTrue(FString::Printf(TEXT("in-band twin is air-invariant at live %.1f"), Air),
                 FMath::IsNearlyEqual(S.SkyTemperatureInband_C, Expected, 0.01f));
        // The broadband sky is authored-invariant too, and always has been — asserted beside it
        // so the two `Fixed` skies are shown to behave alike, which is the rule.
        TestTrue(FString::Printf(TEXT("broadband is air-invariant at live %.1f"), Air),
                 FMath::IsNearlyEqual(S.SkyTemperature_C, -10.0f, 0.01f));
    }

    // Changing the REFERENCE air legitimately changes the twin: the pair (sky, reference air)
    // names an atmosphere, and a different pair names a different one. Asserted so nobody
    // "fixes" the invariance by pinning the wrong thing.
    const float A = RS::Thermal::FixedClearSkyInbandTemperature_C(-10.0f, 15.0f);
    const float B = RS::Thermal::FixedClearSkyInbandTemperature_C(-10.0f, 25.0f);
    AddInfo(FString::Printf(TEXT("same −10 °C sky authored at 15 vs 25 °C: %.3f vs %.3f"), A, B));
    TestTrue(TEXT("a different reference air names a different atmosphere"),
             !FMath::IsNearlyEqual(A, B, 0.5f));
    return true;
}

// ----------------------------------------------------------------------------
// 6c. THE SCALE PROOF. A `Fixed` sky and a `Humidity` sky at the SAME broadband clear-sky
//    temperature and the same air must produce the SAME in-band twin. This is what makes the
//    Fixed path's route through Li's inverse correct rather than merely different: there is no
//    external arbiter of the LBL-vs-SURFRAD pyrgeometer scale, so internal consistency is the
//    criterion that CAN be tested — and it is what the mixed-model soft-edge blend needs.
//    SEEN RED (measured, log inband2_5a996f9/Sky_RED9_scale.log): the Li inverse was removed and
//    the authored ε fed straight into Eq. 11 — the pre-fix route, with the pin left in place so
//    this isolates the scale question. The two models then disagreed by +7.736 / +8.521 / +9.112
//    / +9.280 K on the four rows below, and 4 of 4 failed. (That spread is the note §2.2 caveat
//    measured end to end: 0.035-0.045 in ε becomes 7-9 K in the window.)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandScaleConsistencyTest,
    "RealisticSensors.Thermal.Sky.Inband.FixedMatchesHumidity",
    TestFlags)
bool FRSThermalSkyInbandScaleConsistencyTest::RunTest(const FString& Parameters)
{
    struct FRow { float Air; float RH; };
    const FRow Rows[] = { { 26.35f, 50.0f }, { 18.10f, 50.0f }, { 35.0f, 20.0f }, { 5.0f, 70.0f } };
    for (const FRow& R : Rows)
    {
        const RS::Thermal::FSkyResolveResult H = Clear(R.Air, R.RH);
        // Author a Fixed sky AT the humidity model's own answer, against the same air.
        const RS::Thermal::FSkyResolveResult F =
            FixedSky(H.SkyTemperature_C, R.Air, 0.0f, /*Ref*/ R.Air);
        AddInfo(FString::Printf(
            TEXT("air %.2f / RH %.0f: broadband %.4f — Humidity in-band %.4f vs Fixed in-band %.4f (Δ %+.5f K)"),
            R.Air, R.RH, H.SkyTemperature_C, H.SkyTemperatureInband_C,
            F.SkyTemperatureInband_C, F.SkyTemperatureInband_C - H.SkyTemperatureInband_C));
        TestTrue(FString::Printf(TEXT("Fixed == Humidity for the same sky at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(F.SkyTemperatureInband_C, H.SkyTemperatureInband_C, 0.02f));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 7. THE CONSUMER TEST. The note's §5 apparent-temperature error table, computed through the
//    SENSOR'S OWN radiance model (`FThermalRadianceModel`, R-grey — the sensor's default and
//    the model the note's table is in) with the broadband sky and then the in-band sky. This is
//    the test that says the reflected term changed, and by how much.
//    SEEN RED (measured, log AutomationInband_RED7_consumer.log): the test's sky endpoint was
//    pointed at `SkyTemperature_C` — i.e. the reflected term left unchanged. Every row's drop
//    read 0.000 K against expectations of 1.805 to 30.775 K; all 24 tolerance assertions and all
//    12 sign assertions failed.
//    SCOPE, STATED: this runs the radiance model directly, so it proves the SIZE of the change,
//    not that a frame's `ComputeTemperatureField` (ThermalFrameCompute.cpp) is wired to the in-band sky. That wiring
//    is covered by the stage staircase (S12's radiometric ladder, S13's radiance closure and its
//    background-reads-T_sky check), not here.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandApparentErrorTest,
    "RealisticSensors.Thermal.Sky.Inband.ApparentTemperatureError",
    TestFlags)
bool FRSThermalSkyInbandApparentErrorTest::RunTest(const FString& Parameters)
{
    FThermalRadianceModel Radiance;
    Radiance.InitRGrey();

    constexpr float SurfaceC = 30.0f;   // the note's §5 surface temperature
    constexpr float FSky     = 1.0f;    // horizontal, fully sky-facing — the note's geometry

    // air °C, RH %, then per-ε: MY recompute of (broadband error − in-band error) in K, and the
    // note's §5 printed "M&B" error. The note's column used the Eq. 14 eps_s chain, so it is
    // held to NoteTol_C for the same reason test 3 is.
    struct FCase { float Air; float RH; float Eps; float ErrK; float NoteErrK; };
    const FCase Cases[] =
    {
        { 26.35f, 50.0f, 0.05f, 23.163f, 23.0f },
        { 26.35f, 50.0f, 0.50f, 10.577f, 10.5f },
        { 26.35f, 50.0f, 0.90f,  1.905f,  1.9f },
        { 18.10f, 50.0f, 0.05f, 27.963f, 26.7f },
        { 18.10f, 50.0f, 0.50f, 11.657f, 11.1f },
        { 18.10f, 50.0f, 0.90f,  1.993f,  1.9f },
        { 35.00f, 20.0f, 0.05f, 30.775f, 29.6f },
        { 35.00f, 20.0f, 0.50f, 14.076f, 13.6f },
        { 35.00f, 20.0f, 0.90f,  2.541f,  2.5f },
        {  5.00f, 70.0f, 0.05f, 30.174f, 29.2f },
        {  5.00f, 70.0f, 0.50f, 11.159f, 10.5f },
        {  5.00f, 70.0f, 0.90f,  1.805f,  1.7f },
    };

    for (const FCase& C : Cases)
    {
        const RS::Thermal::FSkyResolveResult S = Clear(C.Air, C.RH);

        // The endpoints exactly as a frame's `ComputeTemperatureField` forms them: the
        // sky endpoint is what ADR-0031 changed, the air endpoint is untouched.
        const float AirEndpoint      = Radiance.EnvEndpoint(C.Air);
        const float BroadbandEndpoint = Radiance.EnvEndpoint(S.SkyTemperature_C);
        const float InbandEndpoint    = Radiance.EnvEndpoint(S.SkyTemperatureInband_C);

        const float AppBroadband = Radiance.Evaluate(SurfaceC, C.Eps, FSky,
                                                     BroadbandEndpoint, AirEndpoint).ApparentTempC;
        const float AppInband    = Radiance.Evaluate(SurfaceC, C.Eps, FSky,
                                                     InbandEndpoint, AirEndpoint).ApparentTempC;
        const float ErrK = AppBroadband - AppInband;

        AddInfo(FString::Printf(
            TEXT("air %.2f / RH %.0f, ε %.2f, surface 30.0: apparent %.3f (broadband sky %.2f) → ")
            TEXT("%.3f (in-band sky %.2f) — drop %.3f K (my recompute %.3f, note %.1f)"),
            C.Air, C.RH, C.Eps, AppBroadband, S.SkyTemperature_C,
            AppInband, S.SkyTemperatureInband_C, ErrK, C.ErrK, C.NoteErrK));

        TestTrue(FString::Printf(TEXT("apparent-T drop vs my recompute (air %.2f, ε %.2f)"), C.Air, C.Eps),
                 FMath::IsNearlyEqual(ErrK, C.ErrK, RecomputeTol_C));
        TestTrue(FString::Printf(TEXT("apparent-T drop vs note §5 (air %.2f, ε %.2f)"), C.Air, C.Eps),
                 FMath::IsNearlyEqual(ErrK, C.NoteErrK, NoteTol_C));
        // The sign is the ADR's whole claim: the simulator's low-ε content was TOO WARM.
        TestTrue(TEXT("the in-band sky always LOWERS the apparent temperature"), ErrK > 0.0f);
        // And the size is set by (1 − ε): ε 0.9 content is fine at the ~2 K level.
        if (C.Eps >= 0.9f)
        {
            TestTrue(TEXT("ε 0.9 content moves by under 3 K"), ErrK < 3.0f);
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// 9. An authored sky AT OR BELOW 0 K is "the sky is the air" in BOTH bands (testbed 2.1i, FIXME
//    fix). FixedClearSkyEmissivity falls back to 1 for it, so the broadband sky is the live air;
//    the in-band twin used to read B(T <= 0 K)/B(air) = 0 and land on BandTemperatureK's 150 K
//    floor (−123.15 °C), against the GREY rule that a grey sky is the same in every band.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandBelowZeroKTest,
    "RealisticSensors.Thermal.Sky.Inband.BelowAbsoluteZeroIsTheAir",
    TestFlags)
bool FRSThermalSkyInbandBelowZeroKTest::RunTest(const FString& Parameters)
{
    for (const float Authored : { -273.15f, -300.0f, -1.0e6f })
    {
        for (const float Air : { -5.0f, 3.0f, 15.0f, 25.0f })
        {
            for (const float N : { 0.0f, 0.3f })
            {
                const RS::Thermal::FSkyResolveResult S = FixedSky(Authored, Air, N, /*Ref*/ 3.0f);
                const FString Where = FString::Printf(TEXT("authored %.2f °C, live air %.1f, n %.1f"), Authored, Air, N);
                TestTrue(FString::Printf(TEXT("%s: broadband is the air (%.4f)"), *Where, S.SkyTemperature_C),
                         FMath::IsNearlyEqual(S.SkyTemperature_C, Air, 0.002f));
                TestTrue(FString::Printf(TEXT("%s: in-band is the air too (%.4f)"), *Where, S.SkyTemperatureInband_C),
                         FMath::IsNearlyEqual(S.SkyTemperatureInband_C, Air, 0.002f));
            }
        }
        TestEqual(FString::Printf(TEXT("authored %.2f °C: the pinned in-band clear emissivity is 1 (grey)"), Authored),
                  RS::Thermal::SkyInbandClearEmissivity(
                      RS::Thermal::FixedClearSkyInbandTemperature_C(Authored, 3.0f), /*bPinned*/ true, 15.0f),
                  1.0f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 10. Bit-identical above 0 K (testbed 2.1i, FIXME fix). (a) SkyInbandClearEmissivity against a
//     COPY of the pre-fix function (RS 0ebf45bc) over a sweep of pinned temperatures above 0 K and
//     live airs, both branches. (b) ResolveSky over a sweep of Fixed and Humidity skies above 0 K,
//     bit for bit over every result field, against a COPY of the pre-fix ResolveSky that calls the
//     same unchanged helpers and the pre-fix SkyInbandClearEmissivity copy from (a). Copies, not a
//     recorded hash: both run on this machine's CRT (the chain's expf / powf), so a CPU that takes
//     another path moves both alike.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyInbandAboveZeroKUnchangedTest,
    "RealisticSensors.Thermal.Sky.Inband.AboveAbsoluteZeroUnchanged",
    TestFlags)
bool FRSThermalSkyInbandAboveZeroKUnchangedTest::RunTest(const FString& Parameters)
{
    auto FiniteOr = [](float V, float Fallback) { return FMath::IsFinite(V) ? V : Fallback; };
    auto OldClearEmissivity = [&](float Handle, bool bPinned, float Air) -> float
    {
        if (!bPinned)
        {
            const float Es = FiniteOr(Handle, 1.0f);
            if (Es < 1.0f) { return RS::Thermal::WindowEmissivityFromTotal(Es); }
            return 1.0f;
        }
        const float TAirK    = FiniteOr(Air,    RS::Thermal::NeutralAirTemperature_C) + RS::Thermal::CelsiusToKelvin;
        const float TPinnedK = FiniteOr(Handle, RS::Thermal::NeutralAirTemperature_C) + RS::Thermal::CelsiusToKelvin;
        const float BAir     = RS::Thermal::BandRadiance(TAirK);
        if (BAir <= KINDA_SMALL_NUMBER) { return 1.0f; }
        return RS::Thermal::BandRadiance(TPinnedK) / BAir;
    };
    auto Same = [](float A, float B)
    {
        uint32 BA, BB;
        FMemory::Memcpy(&BA, &A, sizeof(BA));
        FMemory::Memcpy(&BB, &B, sizeof(BB));
        return BA == BB;
    };

    FRandomStream R(0x5EED2105);
    int32 Compared = 0, Mismatches = 0;
    for (int32 i = 0; i < 20000; ++i)
    {
        const bool  bPinned = (i & 1) != 0;
        const float Handle  = bPinned ? R.FRandRange(-273.0f, 150.0f) : R.FRandRange(0.0f, 1.2f);
        const float Air     = (i % 97 == 0) ? -280.0f : R.FRandRange(-60.0f, 60.0f);
        if (bPinned && !(Handle + RS::Thermal::CelsiusToKelvin > 0.0f)) { continue; }
        ++Compared;
        const float New = RS::Thermal::SkyInbandClearEmissivity(Handle, bPinned, Air);
        const float Old = OldClearEmissivity(Handle, bPinned, Air);
        if (!Same(New, Old) && ++Mismatches <= 10)
        {
            AddError(FString::Printf(TEXT("SkyInbandClearEmissivity(%.9g, %d, %.9g): old %.9g new %.9g"),
                                     Handle, bPinned ? 1 : 0, Air, Old, New));
        }
    }
    AddInfo(FString::Printf(TEXT("SkyInbandClearEmissivity: %d calls compared against the pre-fix copy, %d mismatches"),
                            Compared, Mismatches));
    TestEqual(TEXT("SkyInbandClearEmissivity unchanged above 0 K"), Mismatches, 0);

    // ResolveSky as it was at RS 0ebf45bc, comments dropped, with the pre-fix in-band emissivity.
    auto OldResolveSky = [&](const RS::Thermal::FSkyResolveInputs& In)
    {
        using namespace RS::Thermal;
        FSkyResolveResult Res;
        const float Air = FiniteOr(In.AirTemperature_C, NeutralAirTemperature_C);
        switch (In.Model)
        {
        case EClearSkyModel::Fixed:
            Res.ClearEmissivity    = FixedClearSkyEmissivity(In.FixedClearSkyTemperature_C, Air);
            Res.VapourPressure_hPa = 0.0f;
            break;
        case EClearSkyModel::Humidity:
        default:
            Res.VapourPressure_hPa = VapourPressure_hPa(Air, In.Humidity_pct);
            Res.ClearEmissivity    = ClearSkyEmissivity(Res.VapourPressure_hPa);
            break;
        }
        Res.CloudFractionEffective = EffectiveCloudFraction(In.CloudCover, In.PrecipitationIntensity_mm_per_h);
        Res.Emissivity       = ApplyCloudCover(Res.ClearEmissivity, Res.CloudFractionEffective);
        Res.SkyTemperature_C = SkyTemperatureFromEmissivity(Res.Emissivity, Air);
        float ClearInbandEps;
        if (In.Model == EClearSkyModel::Fixed)
        {
            const float PinnedInband_C = FixedClearSkyInbandTemperature_C(
                In.FixedClearSkyTemperature_C, In.FixedClearSkyReferenceAir_C);
            ClearInbandEps = OldClearEmissivity(PinnedInband_C, /*bPinned*/ true, Air);
            Res.InbandTotalEmissivityLBL = FixedClearSkyTotalEmissivityLBL(
                In.FixedClearSkyTemperature_C, In.FixedClearSkyReferenceAir_C);
        }
        else
        {
            const float EpsS = ClearSkyTotalEmissivityLBL(DewPointFromVapourPressure_C(Res.VapourPressure_hPa));
            ClearInbandEps = OldClearEmissivity(EpsS, /*bPinned*/ false, Air);
            Res.InbandTotalEmissivityLBL = FMath::Min(EpsS, 1.0f);
        }
        Res.InbandClearEmissivity  = ClearInbandEps;
        Res.InbandEmissivity       = ApplyCloudCoverInband(ClearInbandEps, Res.CloudFractionEffective, Air);
        Res.SkyTemperatureInband_C = SkyTemperatureInbandFromEmissivity(Res.InbandEmissivity, Air);
        return Res;
    };

    int32 Resolved = 0, ResolveMismatches = 0;
    for (int32 i = 0; i < 4000; ++i)
    {
        RS::Thermal::FSkyResolveInputs In;
        In.AirTemperature_C                 = R.FRandRange(-40.0f, 45.0f);
        In.Humidity_pct                     = R.FRandRange(0.0f, 100.0f);
        In.CloudCover                       = R.FRand() < 0.5f ? 0.0f : R.FRand();
        In.PrecipitationIntensity_mm_per_h  = R.FRand() < 0.8f ? 0.0f : R.FRandRange(0.0f, 10.0f);
        In.Model                            = (i & 1) ? EClearSkyModel::Fixed : EClearSkyModel::Humidity;
        In.FixedClearSkyTemperature_C       = R.FRandRange(-90.0f, 30.0f);
        In.FixedClearSkyReferenceAir_C      = R.FRandRange(-30.0f, 40.0f);
        const RS::Thermal::FSkyResolveResult S = RS::Thermal::ResolveSky(In);
        const RS::Thermal::FSkyResolveResult O = OldResolveSky(In);
        const bool bSame = Same(S.SkyTemperature_C, O.SkyTemperature_C) && Same(S.Emissivity, O.Emissivity)
            && Same(S.SkyTemperatureInband_C, O.SkyTemperatureInband_C) && Same(S.InbandEmissivity, O.InbandEmissivity)
            && Same(S.InbandClearEmissivity, O.InbandClearEmissivity)
            && Same(S.InbandTotalEmissivityLBL, O.InbandTotalEmissivityLBL)
            && Same(S.ClearEmissivity, O.ClearEmissivity) && Same(S.VapourPressure_hPa, O.VapourPressure_hPa)
            && Same(S.CloudFractionEffective, O.CloudFractionEffective);
        if (!bSame && ++ResolveMismatches <= 10)
        {
            AddError(FString::Printf(TEXT("sky %d (model %d, fixed %.6g, ref %.6g, air %.6g): in-band old %.9g new %.9g, broadband old %.9g new %.9g"),
                                     i, (int32)In.Model, In.FixedClearSkyTemperature_C, In.FixedClearSkyReferenceAir_C,
                                     In.AirTemperature_C, O.SkyTemperatureInband_C, S.SkyTemperatureInband_C,
                                     O.SkyTemperature_C, S.SkyTemperature_C));
        }
        ++Resolved;
    }
    AddInfo(FString::Printf(TEXT("ResolveSky sweep: %d skies above 0 K against the pre-fix copy, %d mismatches"),
                            Resolved, ResolveMismatches));
    TestEqual(TEXT("ResolveSky unchanged above 0 K"), ResolveMismatches, 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
