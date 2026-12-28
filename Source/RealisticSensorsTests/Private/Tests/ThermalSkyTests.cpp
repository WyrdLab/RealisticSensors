// ThermalSkyTests.cpp — the clear-sky temperature model (RS ADR-0030).
//
// Six PURE tests over `RS::Thermal::ResolveSky` and its parts (no world): the research note's
// worked table, monotonicity in humidity and in cloud, the n=0 / n=1 cloud limits, the Fixed
// model's exactness, input sanitising, and 24-hour continuity on a real diurnal profile. Then
// five over the composition: the preset classes' and the shipped assets' models, the preset
// classes' AUTHORED humidity and where it lands on those same assets, a blend of two regions
// that disagree about the model, the resolve inside `GetEnvironmentAtHour` plus an explicit
// `Fixed` profile winning over a `Humidity` bedrock, and the ADR-0028 deep-temperature seed
// seeing a per-hour sky.
//
// WHERE THE EXPECTED NUMBERS COME FROM. Every temperature below was computed OUTSIDE this
// codebase — by hand arithmetic over Magnus + Li et al. Eq. 22c + the Martin-Berdahl cloud term —
// and cross-checked against the worked table in ADR-0030's appendix
// §6, which was itself computed independently of the plugin. Nothing here was read off the code
// under test (a fixture copied from the code's own belief cannot fail).
// The six §6 rows agreed to the note's stated 0.1 °C precision on the first evaluation.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Thermal/ThermalSky.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalClimatePresets.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Thermal/ThermalLevelKeys.h"   // MakeTypeKey
#include "GameFramework/Actor.h"
#include "UObject/UObjectHash.h"   // GetDerivedClasses — the humidity table's discovery half

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The tolerance every worked-table row is judged at. The note prints T_sky to 0.1 °C, so
     *  0.05 is "agrees with the note as printed"; a coefficient typo moves these by whole
     *  degrees, and a day/night coefficient swap by 3. */
    constexpr float TableTol_C = 0.05f;

    /** Clear-sky convenience: model, air, RH, no cloud. */
    RS::Thermal::FSkyResolveResult Clear(float Air_C, float RH_pct)
    {
        return RS::Thermal::ResolveSky({ Air_C, RH_pct, 0.0f, 0.0f, EClearSkyModel::Humidity, 0.0f });
    }

    RS::Thermal::FSkyResolveResult Cloudy(float Air_C, float RH_pct, float N)
    {
        return RS::Thermal::ResolveSky({ Air_C, RH_pct, N, 0.0f, EClearSkyModel::Humidity, 0.0f });
    }

    RS::Thermal::FSkyResolveResult FixedSky(float Fixed_C, float Air_C, float N)
    {
        return RS::Thermal::ResolveSky({ Air_C, 50.0f, N, 0.0f, EClearSkyModel::Fixed, Fixed_C });
    }

    /** Clear-sky-authored, but PRECIPITATING at `Rate_mm_h` (ADR-0030 decision 2b). */
    RS::Thermal::FSkyResolveResult Precipitating(float Air_C, float RH_pct, float Rate_mm_h,
                                                 float AuthoredCloud = 0.0f)
    {
        return RS::Thermal::ResolveSky(
            { Air_C, RH_pct, AuthoredCloud, Rate_mm_h, EClearSkyModel::Humidity, 0.0f });
    }
}

// ----------------------------------------------------------------------------
// 1. The research note's worked table, row by row.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyWorkedTableTest,
    "RealisticSensors.Thermal.Sky.WorkedTable",
    TestFlags)
bool FRSThermalSkyWorkedTableTest::RunTest(const FString& Parameters)
{
    // air °C, RH %, expected P_w hPa, expected ε, expected T_sky °C.
    // Hand-computed, cross-checked against research note §6's "Li all-day" column.
    struct FRow { float Air; float RH; float Pw; float Eps; float Sky; };
    const FRow Rows[] =
    {
        { 26.35f, 50.0f, 17.1268f, 0.84975f,  14.404f },   // note: 17.13 / .850 / 14.4
        { 18.10f, 50.0f, 10.3636f, 0.79828f,   2.149f },   // note: 10.36 / .798 /  2.1
        { 18.10f, 80.0f, 16.5817f, 0.84604f,   6.177f },   // note: 16.58 / .846 /  6.2
        { 35.00f, 20.0f, 11.2351f, 0.80571f,  18.799f },   // note: 11.24 / .806 / 18.8
        {  5.00f, 70.0f,  6.1009f, 0.75632f, -13.759f },   // note:  6.10 / .756 / -13.8
        {-10.00f, 60.0f,  1.7206f, 0.69146f, -33.187f },   // note:  1.72 / .691 / -33.2
    };

    for (const FRow& R : Rows)
    {
        const RS::Thermal::FSkyResolveResult S = Clear(R.Air, R.RH);
        AddInfo(FString::Printf(
            TEXT("air %.2f °C / RH %.0f %%: P_w %.4f (exp %.4f) ε %.5f (exp %.5f) T_sky %.3f (exp %.3f) — depression %.2f K"),
            R.Air, R.RH, S.VapourPressure_hPa, R.Pw, S.Emissivity, R.Eps, S.SkyTemperature_C, R.Sky,
            R.Air - S.SkyTemperature_C));
        TestTrue(FString::Printf(TEXT("P_w at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(S.VapourPressure_hPa, R.Pw, 0.005f));
        TestTrue(FString::Printf(TEXT("ε at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(S.Emissivity, R.Eps, 0.0005f));
        TestTrue(FString::Printf(TEXT("T_sky at %.2f/%.0f"), R.Air, R.RH),
                 FMath::IsNearlyEqual(S.SkyTemperature_C, R.Sky, TableTol_C));
        // Clear sky, so the cloud term is the identity.
        TestTrue(TEXT("clear ε == all-sky ε at n=0"),
                 FMath::IsNearlyEqual(S.Emissivity, S.ClearEmissivity, 1e-6f));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 2. Monotone in humidity and in cloud — the two knobs a user turns.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyMonotonicTest,
    "RealisticSensors.Thermal.Sky.Monotonic",
    TestFlags)
bool FRSThermalSkyMonotonicTest::RunTest(const FString& Parameters)
{
    // A RELATIONSHIP, not an absolute: more vapour overhead ⇒ a warmer sky, at every
    // air temperature, with no turn-over anywhere in the authorable range. The Berdahl-Martin
    // quadratic this form replaced has a MINIMUM at T_dp = −38 °C, below which drier air reads
    // WARMER — research note §6. That is the defect this asserts we do not have.
    for (const float Air : { -20.0f, -10.0f, 0.0f, 10.0f, 20.0f, 30.0f, 40.0f })
    {
        float Prev = -1.0e9f;
        for (int32 RH = 0; RH <= 100; RH += 5)
        {
            const float Sky = Clear(Air, (float)RH).SkyTemperature_C;
            TestTrue(FString::Printf(TEXT("sky rises with RH at air %.0f (RH %d: %.3f vs %.3f)"),
                                     Air, RH, Sky, Prev),
                     Sky >= Prev - 1e-4f);
            // Never ABOVE the air: a clear sky is a heat sink. It can REACH the air, and does,
            // in air so warm and wet that the Brunt form's ε passes 1 and is clamped — P_w above
            // 46.5 hPa, which is 40 °C at RH 63 % and up (research note §6). That is an
            // extrapolation past the fitted range showing itself as the clamp, not a real sky,
            // and it is stated here rather than hidden: the assertion is `<=`, with the clamp's
            // boundary asserted separately below so it cannot creep inward unnoticed.
            TestTrue(FString::Printf(TEXT("clear sky at or below air at %.0f/%d (%.3f)"), Air, RH, Sky),
                     Sky <= Air + 1e-4f);
            Prev = Sky;
        }
    }

    // Where the ε ≤ 1 clamp binds, and nowhere warmer. P_w = 46.5 hPa is the boundary
    // (((1 − 0.618)/0.056)² = 46.532 hPa); at 40 °C air that is RH 63.1 %, hand-computed from
    // P_w(40, RH) = 6.1094·(RH/100)·exp(17.625·40/283.04) = 0.73747·RH. So RH 60 must still be
    // strictly below air (ε 0.9905) and RH 65 must be clamped. A coefficient drift moves this line.
    TestTrue(TEXT("40 °C / RH 60 is still an un-clamped sky"), Clear(40.0f, 60.0f).Emissivity < 1.0f);
    TestTrue(TEXT("40 °C / RH 65 is clamped"),
             FMath::IsNearlyEqual(Clear(40.0f, 65.0f).Emissivity, 1.0f, 1e-5f));
    // The wettest air any shipped profile could plausibly author is nowhere near it: a saturated
    // 26.35 °C tropical night is ε 0.9458, a 1.9 K depression, still a heat sink.
    TestTrue(TEXT("a saturated temperate sky is still below the clamp"),
             FMath::IsNearlyEqual(Clear(26.35f, 100.0f).Emissivity, 0.94575f, 0.0005f));

    // Cloud: monotone up, and bounded by the air temperature.
    for (const float Air : { -10.0f, 5.0f, 20.0f, 35.0f })
    {
        float Prev = -1.0e9f;
        for (int32 I = 0; I <= 20; ++I)
        {
            const float N   = (float)I / 20.0f;
            const RS::Thermal::FSkyResolveResult S = Cloudy(Air, 50.0f, N);
            TestTrue(FString::Printf(TEXT("sky rises with cloud at air %.0f (n %.2f: %.3f vs %.3f)"),
                                     Air, N, S.SkyTemperature_C, Prev),
                     S.SkyTemperature_C >= Prev - 1e-4f);
            TestTrue(FString::Printf(TEXT("ε ≤ 1 at air %.0f n %.2f (%.5f)"), Air, N, S.Emissivity),
                     S.Emissivity <= 1.0f + 1e-5f);
            TestTrue(FString::Printf(TEXT("sky ≤ air at %.0f n %.2f"), Air, N),
                     S.SkyTemperature_C <= Air + 1e-4f);
            Prev = S.SkyTemperature_C;
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// 3. The two cloud limits.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyCloudLimitsTest,
    "RealisticSensors.Thermal.Sky.CloudLimits",
    TestFlags)
bool FRSThermalSkyCloudLimitsTest::RunTest(const FString& Parameters)
{
    // n = 0 is EXACTLY the clear sky — the cloud term must be the identity, not "close".
    for (const float Air : { -10.0f, 18.1f, 35.0f })
    {
        const RS::Thermal::FSkyResolveResult S = Cloudy(Air, 50.0f, 0.0f);
        TestTrue(FString::Printf(TEXT("n=0 is the identity at air %.1f"), Air),
                 FMath::IsNearlyEqual(S.Emissivity, S.ClearEmissivity, 1e-7f));
    }

    // n = 1: a solid low deck. The OLD model lerped the sky ALL THE WAY to the air, which says a
    // cloud base radiates at screen-level temperature — it does not; it radiates at its own,
    // ~2 km up a 5.6 °C/km lapse. ADR-0030 decision 2's `0.784` is exactly that lapse, so a full
    // overcast lands a few K BELOW air and the difference from the old model is the whole point
    // of the decision. Hand-computed depressions: 2.47 K at 26.35 °C, 3.23 at 18.1, 3.29 at 35
    // (RH 20), 4.51 at −10 (RH 60) — it widens as the air cools, because the clear sky it starts
    // from is colder.
    struct FRow { float Air; float RH; float Depression; };
    const FRow Rows[] =
    {
        { 26.35f, 50.0f, 2.465f },
        { 18.10f, 50.0f, 3.232f },
        { 35.00f, 20.0f, 3.291f },
        {-10.00f, 60.0f, 4.507f },
    };
    for (const FRow& R : Rows)
    {
        const RS::Thermal::FSkyResolveResult S = Cloudy(R.Air, R.RH, 1.0f);
        const float D = R.Air - S.SkyTemperature_C;
        AddInfo(FString::Printf(TEXT("overcast at air %.2f / RH %.0f: ε %.4f, T_sky %.3f, depression %.3f K (exp %.3f)"),
                                R.Air, R.RH, S.Emissivity, S.SkyTemperature_C, D, R.Depression));
        TestTrue(FString::Printf(TEXT("overcast depression at %.2f"), R.Air),
                 FMath::IsNearlyEqual(D, R.Depression, TableTol_C));
        TestTrue(TEXT("overcast never reaches or passes air"), D > 0.0f);
        TestTrue(TEXT("overcast ε ≤ 1"), S.Emissivity <= 1.0f + 1e-6f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 4. The Fixed model — an author's number comes back, exactly.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyFixedModelTest,
    "RealisticSensors.Thermal.Sky.FixedModel",
    TestFlags)
bool FRSThermalSkyFixedModelTest::RunTest(const FString& Parameters)
{
    // The round trip: T_fixed → ε against the live air → back to T. At n = 0 it must be EXACT
    // (to float), because "the user knows better" is worth nothing if the number moves.
    for (const float Fixed : { -40.0f, -10.0f, 8.0f, 21.0f })
    {
        for (const float Air : { -5.0f, 3.0f, 20.5f, 21.0f, 30.0f })
        {
            const float Sky = FixedSky(Fixed, Air, 0.0f).SkyTemperature_C;
            TestTrue(FString::Printf(TEXT("fixed %.1f over air %.1f returns itself (got %.5f)"),
                                     Fixed, Air, Sky),
                     FMath::IsNearlyEqual(Sky, Fixed, 0.002f));
        }
    }

    // THE INDOOR CASE, which is why `FixedClearSkyEmissivity` refuses to clamp at ε = 1: the
    // preset's ceiling sits AT the 21 °C setpoint while the air dips to 20.5 overnight, so
    // ε_clear = (294.15/293.65)^4 = 1.0068. Clamping would have quietly moved the authored sky
    // half a degree — the one thing `Fixed` exists to prevent.
    const RS::Thermal::FSkyResolveResult Warm = FixedSky(21.0f, 20.5f, 0.0f);
    AddInfo(FString::Printf(TEXT("indoor case: fixed 21.0 over air 20.5 → ε_clear %.5f, T_sky %.5f"),
                            Warm.ClearEmissivity, Warm.SkyTemperature_C));
    TestTrue(TEXT("ε_clear above 1 is carried, not clamped"), Warm.ClearEmissivity > 1.0f);
    TestTrue(TEXT("indoor sky is exactly its authored value"),
             FMath::IsNearlyEqual(Warm.SkyTemperature_C, 21.0f, 0.002f));

    // Cloud still applies under Fixed — one rule for both models — and pulls TOWARD the air from
    // whichever side it started. Below air it warms; above air it cools.
    const float ColdClear  = FixedSky(-10.0f, 20.0f, 0.0f).SkyTemperature_C;
    const float ColdCloudy = FixedSky(-10.0f, 20.0f, 1.0f).SkyTemperature_C;
    TestTrue(TEXT("cloud warms a cold fixed sky toward air"), ColdCloudy > ColdClear && ColdCloudy < 20.0f);
    const float WarmCloudy = FixedSky(21.0f, 20.5f, 1.0f).SkyTemperature_C;
    TestTrue(TEXT("cloud cools a fixed sky that started ABOVE air, toward air"),
             WarmCloudy < 21.0f && WarmCloudy > 20.5f);

    // Nothing reports a vapour pressure it did not use.
    TestTrue(TEXT("Fixed reports no P_w"), FMath::IsNearlyZero(Warm.VapourPressure_hPa));
    TestTrue(TEXT("Humidity reports a P_w"), Clear(20.0f, 50.0f).VapourPressure_hPa > 0.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 5. Sanitising — a slip in authoring, and a NaN from anywhere.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkySanitiseTest,
    "RealisticSensors.Thermal.Sky.Sanitise",
    TestFlags)
bool FRSThermalSkySanitiseTest::RunTest(const FString& Parameters)
{
    const float NaN = std::numeric_limits<float>::quiet_NaN();
    const float Inf = std::numeric_limits<float>::infinity();

    // A NaN must not reach a level's stored temperature: once there it survives every subsequent
    // blend and nothing downstream can tell it from a solved value (the plausible
    // output is the dangerous one, and a NaN is not even plausible, it is permanent).
    const RS::Thermal::FSkyResolveInputs Bad[] =
    {
        { NaN,   50.0f, 0.0f, 0.0f, EClearSkyModel::Humidity, 0.0f },
        { 20.0f, NaN,   0.0f, 0.0f, EClearSkyModel::Humidity, 0.0f },
        { 20.0f, 50.0f, NaN,  0.0f, EClearSkyModel::Humidity, 0.0f },
        { Inf,   50.0f, 0.0f, 0.0f, EClearSkyModel::Humidity, 0.0f },
        { 20.0f, 50.0f, 0.0f, 0.0f, EClearSkyModel::Fixed,    NaN   },
        { -Inf,  -50.0f, 7.0f, 0.0f, EClearSkyModel::Fixed,   Inf   },
        { 20.0f, 50.0f, 0.0f, NaN,  EClearSkyModel::Humidity, 0.0f },
        { 20.0f, 50.0f, NaN,  -Inf, EClearSkyModel::Humidity, 0.0f },
    };
    for (const RS::Thermal::FSkyResolveInputs& In : Bad)
    {
        const RS::Thermal::FSkyResolveResult S = RS::Thermal::ResolveSky(In);
        TestTrue(TEXT("a non-finite input never produces a non-finite sky"),
                 FMath::IsFinite(S.SkyTemperature_C) && FMath::IsFinite(S.Emissivity)
                 && FMath::IsFinite(S.VapourPressure_hPa));
    }

    // RH is clamped to [floor, 100]. Above 100 is an authoring slip; below the floor is an
    // UNFILLED field, and the floor stops it claiming the driest sky the model can express.
    const float At0   = Clear(20.0f, 0.0f).SkyTemperature_C;
    const float AtMin = Clear(20.0f, RS::Thermal::MinRelativeHumidity_pct).SkyTemperature_C;
    const float At100 = Clear(20.0f, 100.0f).SkyTemperature_C;
    const float At150 = Clear(20.0f, 150.0f).SkyTemperature_C;
    AddInfo(FString::Printf(TEXT("RH clamp at 20 °C: 0%%→%.3f, floor(%.0f%%)→%.3f, 100%%→%.3f, 150%%→%.3f"),
                            At0, RS::Thermal::MinRelativeHumidity_pct, AtMin, At100, At150));
    TestTrue(TEXT("RH 0 is floored"),   FMath::IsNearlyEqual(At0,   AtMin, 1e-4f));
    TestTrue(TEXT("RH 150 is clamped"), FMath::IsNearlyEqual(At150, At100, 1e-4f));
    // The floored value is still a SANE sky, not a runaway: ε 0.645 at 20 °C air, a 26 K
    // depression — cold-dry, which is what RH ~0 means. Hand-computed.
    TestTrue(TEXT("dry-air floor gives ε 0.645"),
             FMath::IsNearlyEqual(Clear(20.0f, 0.0f).Emissivity, 0.64505f, 0.0005f));

    // Cloud outside [0,1] clamps rather than extrapolating past overcast.
    TestTrue(TEXT("cloud > 1 clamps to overcast"),
             FMath::IsNearlyEqual(Cloudy(20.0f, 50.0f, 3.0f).SkyTemperature_C,
                                  Cloudy(20.0f, 50.0f, 1.0f).SkyTemperature_C, 1e-4f));
    TestTrue(TEXT("cloud < 0 clamps to clear"),
             FMath::IsNearlyEqual(Cloudy(20.0f, 50.0f, -2.0f).SkyTemperature_C,
                                  Cloudy(20.0f, 50.0f, 0.0f).SkyTemperature_C, 1e-4f));
    return true;
}

// ----------------------------------------------------------------------------
// 6. Continuity across the 24 hours — the reason for ONE coefficient set.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyDiurnalContinuityTest,
    "RealisticSensors.Thermal.Sky.DiurnalContinuity",
    TestFlags)
bool FRSThermalSkyDiurnalContinuityTest::RunTest(const FString& Parameters)
{
    // ADR-0030 decision 1 chose Li et al.'s ALL-DAY coefficient set over the better-fitting
    // day (22a, intercept 0.598) and night (22b, 0.633) pair, because switching between them
    // steps ε by 0.035 at sunrise — 3.0 K of sky in one frame, a visible artefact in a thermal
    // time-lapse. This is the test that would catch anyone reintroducing the pair: it walks a
    // REAL diurnal profile at 10-minute resolution and asserts no step anywhere approaches 3 K.
    //
    // THE BOUND: 0.5 K per 10-minute sample. The air itself moves at most 0.196 K per sample on
    // this profile (9 K peak-to-trough cosine), and the sky's sensitivity to air is a little over
    // 1, so ~0.29 K is the true maximum (hand-computed, at 09:10 where the cosine is steepest).
    // 0.5 leaves headroom for a curve-shaped profile without admitting a 3 K discontinuity.
    constexpr float MaxStep_C = 0.5f;

    const UThermalClimateProfile* Profile = GetDefault<UThermalClimateProfile_TemperateSummer>();
    if (!Profile) { AddError(TEXT("no TemperateSummer CDO")); return false; }

    float Worst = 0.0f;
    float WorstHour = 0.0f;
    float Prev = 0.0f;
    bool bHavePrev = false;
    for (int32 I = 0; I <= 24 * 6; ++I)
    {
        const float Hour = FMath::Fmod((float)I * (10.0f / 60.0f), 24.0f);
        const float Air  = Profile->SampleAirTemperature_C(Hour);
        const float Sky  = Clear(Air, Profile->Humidity_pct).SkyTemperature_C;
        if (bHavePrev)
        {
            const float Step = FMath::Abs(Sky - Prev);
            if (Step > Worst) { Worst = Step; WorstHour = Hour; }
        }
        Prev = Sky;
        bHavePrev = true;
    }
    AddInfo(FString::Printf(
        TEXT("worst 10-minute sky step over 24 h on TemperateSummer: %.4f K at hour %.2f (bound %.2f; ")
        TEXT("a day/night coefficient switch would put 3.0 K here)"), Worst, WorstHour, MaxStep_C));
    TestTrue(TEXT("no step approaching a coefficient-set switch"), Worst < MaxStep_C);
    // And it is not trivially flat — the sky really does move through the day, by ~13 K.
    const float SkyAtTrough = Clear(Profile->SampleAirTemperature_C(3.0f),  Profile->Humidity_pct).SkyTemperature_C;
    const float SkyAtPeak   = Clear(Profile->SampleAirTemperature_C(15.0f), Profile->Humidity_pct).SkyTemperature_C;
    AddInfo(FString::Printf(TEXT("TemperateSummer sky swings %.2f → %.2f °C (air %.2f → %.2f)"),
                            SkyAtTrough, SkyAtPeak,
                            Profile->SampleAirTemperature_C(3.0f), Profile->SampleAirTemperature_C(15.0f)));
    TestTrue(TEXT("the sky is no longer a constant"), (SkyAtPeak - SkyAtTrough) > 10.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 6b. Precipitation implies an overcast sky (ADR-0030 decision 2b).
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyPrecipOvercastTest,
    "RealisticSensors.Thermal.Sky.PrecipImpliesOvercast",
    TestFlags)
bool FRSThermalSkyPrecipOvercastTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal;
    const float Ramp = FullOvercastIntensity_mm_per_h;   // 0.5 mm/h

    // ---- The truth table for n_eff = max(cloud, ramp(intensity)) ----
    // cloud, intensity, precipitating?, expected n_eff.
    // Rate 0 makes the ramp 0 and the `max` the identity, so there is no separate "is it
    // precipitating" input — the r3 signature carried one and it was exactly `Rate > 0`.
    struct FRow { float Cloud; float Rate; float Expect; const TCHAR* Why; };
    const FRow Rows[] =
    {
        { 0.00f, 0.00f, 0.00f, TEXT("clear and dry — the rule must change nothing") },
        { 0.40f, 0.00f, 0.40f, TEXT("authored cloud, no precip — unchanged") },
        { 0.00f, 0.25f, 0.50f, TEXT("half the ramp") },
        { 0.00f, 0.50f, 1.00f, TEXT("at the ramp top: fully overcast") },
        { 0.00f, 5.00f, 1.00f, TEXT("steady rain — clamped, not extrapolated") },
        { 0.00f, 2.00f, 1.00f, TEXT("S09's snow cell") },
        { 0.80f, 0.10f, 0.80f, TEXT("MAX: authored 0.8 beats a 0.2 ramp — one deck, not two") },
        { 1.00f, 5.00f, 1.00f, TEXT("already overcast — rain must not change the sky") },
        { 0.30f, 0.30f, 0.60f, TEXT("ramp wins over a thinner authored deck") },
        { -1.0f, 0.00f, 0.00f, TEXT("cloud below range clamps") },
        { 3.00f, 0.00f, 1.00f, TEXT("cloud above range clamps") },
        { -1.0f, 9.00f, 1.00f, TEXT("a clamped-low cloud cover still takes the rain's deck") },
    };
    for (const FRow& R : Rows)
    {
        const float N = EffectiveCloudFraction(R.Cloud, R.Rate);
        AddInfo(FString::Printf(TEXT("cloud %.2f, %.2f mm/h → n_eff %.4f (exp %.2f) — %s"),
                                R.Cloud, R.Rate, N, R.Expect, R.Why));
        TestTrue(FString::Printf(TEXT("n_eff for cloud %.2f / %.2f mm/h"), R.Cloud, R.Rate),
                 FMath::IsNearlyEqual(N, R.Expect, 1e-4f));
    }

    // ---- The ramp is CONTINUOUS ----
    // A hard 0→1 step would put a several-K line in the sky across a soft-edged weather cell,
    // whose intensity ramps over its skirt (ADR-0018 slice 2b) — the exact artefact the blend
    // exists to avoid. Step the intensity finely and require both monotonicity and a small
    // per-step move; the bound is the ramp's own slope, 1/0.5 per mm/h × the step.
    float PrevN = -1.0f;
    float WorstStep = 0.0f;
    constexpr int32 Steps = 200;
    const float RateMax = 1.0f;
    for (int32 I = 0; I <= Steps; ++I)
    {
        const float Rate = RateMax * (float)I / (float)Steps;
        const float N = EffectiveCloudFraction(0.0f, Rate);
        TestTrue(TEXT("n_eff is monotone in intensity"), N >= PrevN - 1e-6f);
        if (PrevN >= 0.0f) { WorstStep = FMath::Max(WorstStep, N - PrevN); }
        PrevN = N;
    }
    const float ExpectedStep = (RateMax / (float)Steps) / Ramp;
    AddInfo(FString::Printf(TEXT("ramp continuity: worst step %.5f over %d samples (slope bound %.5f)"),
                            WorstStep, Steps, ExpectedStep));
    TestTrue(TEXT("no step exceeds the ramp slope"), WorstStep <= ExpectedStep + 1e-5f);
    // And the sky itself is continuous THROUGH the onset of precipitation: the value just above
    // zero intensity must be the clear-sky value, not a jump.
    const float SkyDry  = Clear(-5.0f, 60.0f).SkyTemperature_C;
    const float SkyWisp = Precipitating(-5.0f, 60.0f, 0.001f).SkyTemperature_C;
    AddInfo(FString::Printf(TEXT("sky at the onset: dry %.3f → 0.001 mm/h %.3f (Δ %.4f)"),
                            SkyDry, SkyWisp, SkyWisp - SkyDry));
    TestTrue(TEXT("the sky does not jump when precipitation starts"),
             FMath::Abs(SkyWisp - SkyDry) < 0.1f);

    // ---- A precipitating sky IS the overcast sky for its air and RH ----
    // S09's snow cell is the case that forced this decision: air −5 °C, RH 60, snow at 2 mm/h,
    // CloudCover authored 0. Hand-computed: ε_clear = 0.618 + 0.056·sqrt(2.531) = 0.7071, which
    // ALONE gives a sky of −27.256 °C — a 35 K depression under a sky that is visibly snowing.
    // With n_eff = 1: ε = 0.7071 + 0.2929·0.7836 = 0.9366, T_sky = 0.9366^¼·268.15 − 273.15 =
    // −9.354 °C. That is the number the decision exists to produce.
    const RS::Thermal::FSkyResolveResult SnowCell = Precipitating(-5.0f, 60.0f, 2.0f);
    const RS::Thermal::FSkyResolveResult Overcast = Cloudy(-5.0f, 60.0f, 1.0f);
    AddInfo(FString::Printf(
        TEXT("S09 snow cell: ε_clear %.4f, n_eff %.2f, ε %.4f, T_sky %.3f (exp −9.354; ")
        TEXT("the clear-sky form alone would say %.3f)"),
        SnowCell.ClearEmissivity, SnowCell.CloudFractionEffective, SnowCell.Emissivity,
        SnowCell.SkyTemperature_C, Clear(-5.0f, 60.0f).SkyTemperature_C));
    TestTrue(TEXT("the snow cell's sky is the overcast value"),
             FMath::IsNearlyEqual(SnowCell.SkyTemperature_C, -9.354f, TableTol_C));
    TestTrue(TEXT("precipitating == fully overcast, exactly"),
             FMath::IsNearlyEqual(SnowCell.SkyTemperature_C, Overcast.SkyTemperature_C, 1e-4f));
    TestTrue(TEXT("n_eff is reported as 1"),
             FMath::IsNearlyEqual(SnowCell.CloudFractionEffective, 1.0f, 1e-4f));
    // The clear-sky form is 17.9 K colder — the size of the defect this fixes.
    TestTrue(TEXT("the rule moved the snow-cell sky by ~18 K"),
             (SnowCell.SkyTemperature_C - Clear(-5.0f, 60.0f).SkyTemperature_C) > 17.0f);

    // S08's Rain phase, the other measured case: air 25.182, RH 60, 5 mm/h. Hand-computed
    // ε_clear 0.8632 → clear 14.412; with n_eff = 1, ε 0.9704 → 22.950.
    const RS::Thermal::FSkyResolveResult Rain = Precipitating(25.182f, 60.0f, 5.0f);
    AddInfo(FString::Printf(TEXT("S08 rain phase: T_sky %.3f (exp 22.950; clear-sky form says %.3f)"),
                            Rain.SkyTemperature_C, Clear(25.182f, 60.0f).SkyTemperature_C));
    TestTrue(TEXT("S08's rain sky"), FMath::IsNearlyEqual(Rain.SkyTemperature_C, 22.950f, TableTol_C));

    // ---- Nothing that is NOT precipitating changes ----
    // The whole rest of the staircase must be untouched by this decision, so assert the identity
    // rather than trusting it: every clear/cloudy case resolves bit-identically with the
    // precipitation fields at their defaults.
    for (const float Air : { -10.0f, 5.0f, 18.1f, 26.35f, 35.0f })
    {
        for (const float N : { 0.0f, 0.3f, 0.85f, 1.0f })
        {
            const RS::Thermal::FSkyResolveResult Dry = Cloudy(Air, 50.0f, N);
            TestTrue(TEXT("a dry environment's n_eff is its authored cloud cover"),
                     FMath::IsNearlyEqual(Dry.CloudFractionEffective, N, 1e-5f));
            // Flagged precipitating at rate 0 must also change nothing (the phase can be Rain
            // with intensity 0 only if something upstream is inconsistent; be inert, not wrong).
            const RS::Thermal::FSkyResolveResult Zero = Precipitating(Air, 50.0f, 0.0f, N);
            TestTrue(TEXT("precipitating at 0 mm/h is the dry answer"),
                     FMath::IsNearlyEqual(Zero.SkyTemperature_C, Dry.SkyTemperature_C, 1e-4f));
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// 6c. A roof is not a hole in the clouds (ADR-0030 decision 2b, corrected).
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyRoofNotHoleTest,
    "RealisticSensors.Thermal.Sky.RoofIsNotAHoleInTheClouds",
    TestFlags)
bool FRSThermalSkyRoofNotHoleTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // Bedrock: it is RAINING, everywhere, at 5 mm/h. Air pinned so the two regions cannot differ
    // for any reason but the one under test.
    UThermalClimateProfile* Wet = NewObject<UThermalClimateProfile>(Fx.World);
    Wet->bOverride_AirTemperature   = true;
    Wet->AirTemperature_C           = 20.0f;
    Wet->Humidity_pct               = 60.0f;
    Wet->CloudCover_frac            = 0.0f;     // AUTHORED clear — the rain is what makes the deck
    Wet->PrecipitationRate_mm_per_h = 5.0f;
    Subsys->DefaultClimateProfile = Wet;
    Subsys->SetTimeOfDayHours(12.0f);

    const FThermalEnvironment Outside = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    AddInfo(FString::Printf(TEXT("outdoors, raining: sky %.3f, n_eff %.2f, sky_precip %.2f mm/h"),
                            Outside.SkyTemperature_C, Outside.CloudFractionEffective,
                            Outside.SkyPrecipitationIntensity_mm_per_h));
    TestTrue(TEXT("PRECONDITION: the open scene is under a full deck"),
             FMath::IsNearlyEqual(Outside.CloudFractionEffective, 1.0f, 1e-4f));

    // ---- An UNBOUND volume IS the atmosphere: its override REPLACES the deck (r4) ----
    // This is the volume a script names to set the scene's weather, so a precipitation of 0 set on it
    // (set_environment, RS ADR-0048) over raining bedrock has to be able to clear the SKY and not just the surfaces. Under the
    // r3 rule (a plain chain max) it dried every surface and left n_eff pinned at 1 with no way
    // to author a clear region inside raining bedrock at all.
    AWeatherEnvironmentVolume* Atmosphere = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    if (!Atmosphere) { AddError(TEXT("could not spawn the unbound volume")); return false; }
    Atmosphere->bUnbound                         = true;
    Atmosphere->bOverride_PrecipitationRate      = true;
    Atmosphere->PrecipitationRate_mm_per_h       = 0.0f;
    Subsys->RegisterEnvironmentVolume(Atmosphere);
    const FThermalEnvironment Cleared = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    const float ClearSkyRef = RS::Thermal::ResolveSky(
        { 20.0f, 60.0f, 0.0f, 0.0f, EClearSkyModel::Humidity, 0.0f }).SkyTemperature_C;
    AddInfo(FString::Printf(
        TEXT("precipitation 0 on the UNBOUND volume: sky %.3f (clear-sky ref %.3f), n_eff %.2f, ")
        TEXT("sky_precip %.2f"),
        Cleared.SkyTemperature_C, ClearSkyRef, Cleared.CloudFractionEffective,
        Cleared.SkyPrecipitationIntensity_mm_per_h));
    TestTrue(TEXT("an UNBOUND volume's precipitation REPLACES the sky's — it can clear the deck"),
             FMath::IsNearlyEqual(Cleared.SkyTemperature_C, ClearSkyRef, 0.01f)
             && FMath::IsNearlyZero(Cleared.CloudFractionEffective)
             && FMath::IsNearlyZero(Cleared.SkyPrecipitationIntensity_mm_per_h));
    Subsys->UnregisterEnvironmentVolume(Atmosphere);

    // ---- A BOUNDED volume is a local feature UNDER that atmosphere: it takes the MAX ----
    // A roof. Its surfaces are dry — that is what a roof does — and it must NOT clear the sky
    // above them. Before this rule the volume's contents looked through a hole at the clear-sky
    // form: at 20 °C / RH 60 that is 6.45 °C against the 17.23 °C the rain deck gives
    // (hand-computed), a 10.8 K step across an edge that is a ceiling, not a weather front.
    AWeatherEnvironmentVolume* Roof = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    if (!Roof) { AddError(TEXT("could not spawn a weather volume")); return false; }
    Roof->bUnbound                          = false;   // BOUNDED — a roof, not an atmosphere
    Roof->bOverride_PrecipitationRate       = true;
    Roof->PrecipitationRate_mm_per_h        = 0.0f;
    Subsys->RegisterEnvironmentVolume(Roof);
    // PRECONDITION: a bounded volume only contributes where its brush contains the point. A
    // spawned test volume with a degenerate brush would contribute NOTHING and every assertion
    // below would pass for the wrong reason (mind: a check only ever seen green...).
    TestTrue(TEXT("PRECONDITION: the bounded roof actually contains the probe point"),
             FMath::IsNearlyEqual(Roof->GetSpatialWeight(FVector::ZeroVector), 1.0f, 1e-4f));

    const FThermalEnvironment Under = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    AddInfo(FString::Printf(
        TEXT("under the roof: sky %.3f (outdoor %.3f), n_eff %.2f, precip_on_surface %.2f, ")
        TEXT("sky_precip %.2f mm/h, phase=%d"),
        Under.SkyTemperature_C, Outside.SkyTemperature_C, Under.CloudFractionEffective,
        Under.PrecipitationIntensity, Under.SkyPrecipitationIntensity_mm_per_h,
        (int32)Under.PrecipitationType));

    // THE CLAIM, both halves:
    //  - the roof works: nothing is falling on the surface under it;
    //  - the deck is unbroken: its sky is the SAME sky as the open scene beside it.
    TestTrue(TEXT("the roof keeps the surface dry"),
             FMath::IsNearlyZero(Under.PrecipitationIntensity)
             && Under.PrecipitationType == EPrecipitationType::Clear);
    TestTrue(TEXT("the sky under a roof is the OVERCAST sky, not a clear one"),
             FMath::IsNearlyEqual(Under.SkyTemperature_C, Outside.SkyTemperature_C, 0.01f));
    TestTrue(TEXT("n_eff under the roof is still 1"),
             FMath::IsNearlyEqual(Under.CloudFractionEffective, 1.0f, 1e-4f));
    TestTrue(TEXT("the sky's precipitation is the CHAIN MAXIMUM, not the local rate"),
             FMath::IsNearlyEqual(Under.SkyPrecipitationIntensity_mm_per_h, 5.0f, 1e-3f)
             && FMath::IsNearlyZero(Under.PrecipitationIntensity));
    // And it is emphatically not the clear-sky answer — the number the defect produced.
    const float ClearSky = RS::Thermal::ResolveSky(
        { 20.0f, 60.0f, 0.0f, 0.0f, EClearSkyModel::Humidity, 0.0f }).SkyTemperature_C;
    AddInfo(FString::Printf(TEXT("the clear-sky form at the same air/RH would give %.3f"), ClearSky));
    TestTrue(TEXT("the roof did not open a clear-sky hole"),
             FMath::Abs(Under.SkyTemperature_C - ClearSky) > 10.0f);

    // The converse still has to work: a volume that ADDS precipitation raises the deck for what
    // is under it, so `max` is not silently ignoring the volume.
    Subsys->UnregisterEnvironmentVolume(Roof);
    UThermalClimateProfile* Dry = NewObject<UThermalClimateProfile>(Fx.World);
    Dry->bOverride_AirTemperature   = true;
    Dry->AirTemperature_C           = 20.0f;
    Dry->Humidity_pct               = 60.0f;
    Dry->CloudCover_frac            = 0.0f;
    Dry->PrecipitationRate_mm_per_h = 0.0f;
    Subsys->DefaultClimateProfile = Dry;
    const FThermalEnvironment DryScene = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    TestTrue(TEXT("a genuinely dry scene still gets its clear sky"),
             FMath::IsNearlyEqual(DryScene.SkyTemperature_C, ClearSky, 0.01f));

    AWeatherEnvironmentVolume* Cell = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    if (!Cell) { AddError(TEXT("could not spawn the cell volume")); return false; }
    Cell->bUnbound                         = false;   // a local cell, not the atmosphere
    Cell->bOverride_PrecipitationRate      = true;
    Cell->PrecipitationRate_mm_per_h       = 5.0f;
    Subsys->RegisterEnvironmentVolume(Cell);
    const FThermalEnvironment UnderCell = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    AddInfo(FString::Printf(TEXT("dry bedrock + a raining volume: sky %.3f, n_eff %.2f"),
                            UnderCell.SkyTemperature_C, UnderCell.CloudFractionEffective));
    TestTrue(TEXT("a volume that brings rain brings its deck with it"),
             FMath::IsNearlyEqual(UnderCell.CloudFractionEffective, 1.0f, 1e-4f)
             && FMath::IsNearlyEqual(UnderCell.SkyTemperature_C, Outside.SkyTemperature_C, 0.01f));
    Subsys->UnregisterEnvironmentVolume(Cell);
    return true;
}

// ----------------------------------------------------------------------------
// 6d. The sky-precipitation driver: skirt lerp, and a roof nested inside a cell.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyPrecipDriverTest,
    "RealisticSensors.Thermal.Sky.SkyPrecipitationDriver",
    TestFlags)
bool FRSThermalSkyPrecipDriverTest::RunTest(const FString& Parameters)
{
    // ---- (1) The driver blends like a driver across a soft edge ----
    // Tests `LerpEnvironment`'s handling of the field, not brush geometry: a soft-skirted volume
    // ramps its intensity across the skirt, and if the SKY's copy stepped instead of ramping,
    // the sky would put a hard line down the middle of a blend that exists to avoid one.
    FThermalEnvironment Dry;  Dry.AirTemperature_C  = 20.0f; Dry.Humidity_pct  = 60.0f;
    FThermalEnvironment Wet;  Wet.AirTemperature_C  = 20.0f; Wet.Humidity_pct  = 60.0f;
    Wet.PrecipitationIntensity               = 5.0f;
    Wet.SkyPrecipitationIntensity_mm_per_h   = 5.0f;

    float PrevRate = -1.0f, PrevSky = -1.0e9f, WorstSkyStep = 0.0f;
    constexpr int32 Steps = 100;
    for (int32 I = 0; I <= Steps; ++I)
    {
        const float T = (float)I / (float)Steps;
        const FThermalEnvironment M = UThermalWorldSubsystem::LerpEnvironment(Dry, Wet, T);
        const float Rate = M.SkyPrecipitationIntensity_mm_per_h;
        TestTrue(TEXT("the sky's precipitation is monotone across the skirt"), Rate >= PrevRate - 1e-5f);
        TestTrue(TEXT("...and is the plain lerp of the two sides"),
                 FMath::IsNearlyEqual(Rate, 5.0f * T, 1e-3f));
        const float Sky = RS::Thermal::ResolveSky(
            { M.AirTemperature_C, M.Humidity_pct, M.CloudCover, Rate,
              M.ClearSkyModel, M.SkyTemperature_C }).SkyTemperature_C;
        if (PrevSky > -1.0e8f) { WorstSkyStep = FMath::Max(WorstSkyStep, FMath::Abs(Sky - PrevSky)); }
        PrevRate = Rate; PrevSky = Sky;
    }
    // The ramp tops out at 0.5 mm/h, i.e. one tenth of the way across this skirt, so the sky's
    // whole 10.8 K excursion happens over ~10 samples: ~1.1 K per sample, and no step above it.
    AddInfo(FString::Printf(TEXT("worst sky step across a 100-sample skirt: %.4f K"), WorstSkyStep));
    TestTrue(TEXT("the sky ramps across the skirt rather than stepping"), WorstSkyStep < 2.0f);

    // ---- (2) A roof nested inside a rain cell, both bounded ----
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    UThermalClimateProfile* Bedrock = NewObject<UThermalClimateProfile>(Fx.World);
    Bedrock->bOverride_AirTemperature   = true;
    Bedrock->AirTemperature_C           = 20.0f;
    Bedrock->Humidity_pct               = 60.0f;
    Bedrock->CloudCover_frac            = 0.0f;
    Bedrock->PrecipitationRate_mm_per_h = 0.0f;          // DRY bedrock
    Subsys->DefaultClimateProfile = Bedrock;
    Subsys->SetTimeOfDayHours(12.0f);

    AWeatherEnvironmentVolume* Cell = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    AWeatherEnvironmentVolume* Roof = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    if (!Cell || !Roof) { AddError(TEXT("could not spawn the nested volumes")); return false; }
    Cell->bUnbound = false; Cell->Priority = 0.0f;
    Cell->bOverride_PrecipitationRate      = true;  Cell->PrecipitationRate_mm_per_h = 5.0f;
    Roof->bUnbound = false; Roof->Priority = 1.0f;   // applied AFTER the cell
    Roof->bOverride_PrecipitationRate      = true;  Roof->PrecipitationRate_mm_per_h = 0.0f;
    Subsys->RegisterEnvironmentVolume(Cell);
    Subsys->RegisterEnvironmentVolume(Roof);
    TestTrue(TEXT("PRECONDITION: both nested volumes contain the probe point"),
             FMath::IsNearlyEqual(Cell->GetSpatialWeight(FVector::ZeroVector), 1.0f, 1e-4f)
             && FMath::IsNearlyEqual(Roof->GetSpatialWeight(FVector::ZeroVector), 1.0f, 1e-4f));

    const FThermalEnvironment Nested = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    AddInfo(FString::Printf(
        TEXT("dry bedrock + bounded cell (5 mm/h) + bounded roof (0): surface %.2f mm/h, ")
        TEXT("sky_precip %.2f, n_eff %.2f, sky %.3f"),
        Nested.PrecipitationIntensity, Nested.SkyPrecipitationIntensity_mm_per_h,
        Nested.CloudFractionEffective, Nested.SkyTemperature_C));
    // The shelter under a cell: dry underfoot, and still under the cell's deck.
    TestTrue(TEXT("a roof inside a cell is dry"), FMath::IsNearlyZero(Nested.PrecipitationIntensity));
    TestTrue(TEXT("...and keeps the CELL's deck above it"),
             FMath::IsNearlyEqual(Nested.SkyPrecipitationIntensity_mm_per_h, 5.0f, 1e-3f)
             && FMath::IsNearlyEqual(Nested.CloudFractionEffective, 1.0f, 1e-4f));
    Subsys->UnregisterEnvironmentVolume(Roof);
    Subsys->UnregisterEnvironmentVolume(Cell);
    return true;
}

// ----------------------------------------------------------------------------
// 7. Every shipped preset class, and the shipped DA_Climate_* assets.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyPresetModelsTest,
    "RealisticSensors.Thermal.Sky.PresetModels",
    TestFlags)
bool FRSThermalSkyPresetModelsTest::RunTest(const FString& Parameters)
{
    // The class defaults. `Humidity` everywhere but Indoor is the DEFAULT CHANGING FOR EVERYONE,
    // which is the point of ADR-0030 decision 3 — asserted here so nobody quietly opts a preset
    // out to keep an old number.
    TestTrue(TEXT("plain profile defaults to Humidity"),
             GetDefault<UThermalClimateProfile>()->ClearSkyModel == EClearSkyModel::Humidity);
    TestTrue(TEXT("TemperateSummer is Humidity"),
             GetDefault<UThermalClimateProfile_TemperateSummer>()->ClearSkyModel == EClearSkyModel::Humidity);
    TestTrue(TEXT("TemperateWinter is Humidity"),
             GetDefault<UThermalClimateProfile_TemperateWinter>()->ClearSkyModel == EClearSkyModel::Humidity);
    TestTrue(TEXT("Desert is Humidity"),
             GetDefault<UThermalClimateProfile_Desert>()->ClearSkyModel == EClearSkyModel::Humidity);
    TestTrue(TEXT("Overcast is Humidity"),
             GetDefault<UThermalClimateProfile_Overcast>()->ClearSkyModel == EClearSkyModel::Humidity);
    TestTrue(TEXT("Indoor is Fixed"),
             GetDefault<UThermalClimateProfile_Indoor>()->ClearSkyModel == EClearSkyModel::Fixed);

    // THE SHIPPED ASSETS. Two separate claims live here and both had to be checked by loading,
    // not reasoned about:
    //   (a) A `.uasset` saved BEFORE this UPROPERTY existed has no entry for it in its tagged-
    //       property record, so it takes the class default at load. That is how the default
    //       reaches every existing climate asset with no migration — and it is a claim about UE's
    //       delta serialisation, which is exactly the kind of claim that deserves a test rather
    //       than a comment. DA_Climate_Indoor is an instance of the Indoor preset class, so it
    //       must come back `Fixed` with nobody having touched the asset.
    //   (b) DA_Climate_TemperateWinter was DELIBERATELY edited to `Fixed` (ADR-0030 decision 4):
    //       it is used by exactly one stage, S12_Radiometry, whose whole purpose is a specified
    //       cold test sky driving an (1−ε) reflection ladder. Under `Humidity` its sky would be
    //       a function of the hour, which is not a radiometric reference.
    struct FAssetRow { const TCHAR* Path; EClearSkyModel Expect; const TCHAR* Why; };
    const FAssetRow Assets[] =
    {
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_Indoor.DA_Climate_Indoor"),
          EClearSkyModel::Fixed,    TEXT("inherits the Indoor CDO — untouched asset, new default") },
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_TemperateWinter.DA_Climate_TemperateWinter"),
          EClearSkyModel::Fixed,    TEXT("S12's specified radiometric sky — edited deliberately") },
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_TemperateSummer.DA_Climate_TemperateSummer"),
          EClearSkyModel::Humidity, TEXT("the default changes for everyone") },
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_Desert.DA_Climate_Desert"),
          EClearSkyModel::Humidity, TEXT("the default changes for everyone") },
        // S11's profiles (DA_Climate_Banded_S11 and its bands Valley_Warm / Peak_Cold) left the
        // plugin with the stage maps (testbed 2.2c); they are stage content, not shipped presets.
    };
    for (const FAssetRow& Row : Assets)
    {
        const UThermalClimateProfile* Asset =
            LoadObject<UThermalClimateProfile>(nullptr, Row.Path);
        if (!Asset)
        {
            AddError(FString::Printf(TEXT("could not load %s"), Row.Path));
            continue;
        }
        AddInfo(FString::Printf(TEXT("%s → model %d (exp %d), ClearSkyTemperature_C %.1f — %s"),
                                Row.Path, (int32)Asset->ClearSkyModel, (int32)Row.Expect,
                                Asset->ClearSkyTemperature_C, Row.Why));
        TestTrue(FString::Printf(TEXT("%s model"), Row.Path), Asset->ClearSkyModel == Row.Expect);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 7b. Every preset class's AUTHORED humidity, and where it lands on the shipped assets.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyPresetHumidityTest,
    "RealisticSensors.Thermal.Sky.PresetHumidity",
    TestFlags)
bool FRSThermalSkyPresetHumidityTest::RunTest(const FString& Parameters)
{
    // WHY THIS TEST EXISTS. Until 2026-09-21 not one preset set `Humidity_pct`, so every one
    // ran at the field's 50 % default — and ADR-0030 had just made that number decide how far
    // the sky sits below the air. `Desert` was the visible cost: an authored −8 °C clear sky
    // over an unexamined 50 % RH, which the new formula read at its word as +17.0 °C.
    //
    // ATTRIBUTION. The OWNER decided the WHAT — that presets should author humidity at all, and
    // that Desert was the one to fix first. The VALUES below and how they were derived are the
    // SESSION's; each one's derivation and citation is the `Ref:` beside it in
    // `ThermalClimatePresets.h`, and they are not all the same kind of number (four are station
    // climatology, Indoor is a design guideline, and TemperateSummer is a judgement BETWEEN two
    // station families — see its `Ref:`). Read them as the session's arithmetic under the
    // owner's call, not as numbers the owner supplied.
    //
    // This table is the fence, in two halves: a preset whose humidity is edited on either side
    // fails with BOTH numbers printed, and — the discovery loop after it — a subclass added
    // without a table row fails BY NAME. The second half exists because the first is a
    // hard-coded list and a list cannot notice what is missing from it.
    //
    // NOT a physics assertion — the sky arithmetic is tested against the research note above.
    // This asserts only that the authored content is what the ADR says it is.
    struct FHumidityRow { UClass* Class; float Expect_pct; const TCHAR* Why; };
    const FHumidityRow Rows[] =
    {
        { UThermalClimateProfile::StaticClass(),                 50.0f,
          TEXT("PLAIN BASE: deliberately UNCHANGED at the neutral 'nobody said' value") },
        { UBandedClimateProfile::StaticClass(),                  50.0f,
          TEXT("a CONTAINER, not a climate: its bands carry the climate, so it keeps the base 50") },
        { UThermalClimateProfile_TemperateSummer::StaticClass(), 60.0f,
          TEXT("clear mid-latitude summer, between humid-continental 66-68 and dry-summer 53") },
        { UThermalClimateProfile_TemperateWinter::StaticClass(), 80.0f,
          TEXT("cool + cloudy; Seattle-Tacoma Jan 79.9 %, a damped DTR like this preset's") },
        { UThermalClimateProfile_Desert::StaticClass(),          20.0f,
          TEXT("Las Vegas Jul 19.2 %, Phoenix pre-monsoon Jun 16.3 % — the dry end, as authored") },
        { UThermalClimateProfile_Indoor::StaticClass(),          45.0f,
          TEXT("EPA's 30-50 % indoor band, middle; inert on the sky (Fixed) but not on wetting") },
        { UThermalClimateProfile_Overcast::StaticClass(),        80.0f,
          TEXT("marine overcast; Astoria Jul 80.7 % at DTR 6.2, matching this preset's DTR 5") },
    };
    for (const FHumidityRow& Row : Rows)
    {
        const UThermalClimateProfile* CDO = Row.Class->GetDefaultObject<UThermalClimateProfile>();
        if (!CDO) { AddError(FString::Printf(TEXT("no CDO for %s"), *Row.Class->GetName())); continue; }
        AddInfo(FString::Printf(TEXT("%s → Humidity_pct %.1f (exp %.1f) — %s"),
                                *Row.Class->GetName(), CDO->Humidity_pct, Row.Expect_pct, Row.Why));
        TestTrue(FString::Printf(TEXT("%s authors Humidity_pct %.1f, reads %.1f"),
                                 *Row.Class->GetName(), Row.Expect_pct, CDO->Humidity_pct),
                 FMath::IsNearlyEqual(CDO->Humidity_pct, Row.Expect_pct, 0.01f));
    }

    // THE PLAIN BASE CLASS STAYS AT 50, and that is load-bearing, not an omission. 50 % is the
    // "nobody said" value: a profile authored from scratch, and any `UBandedClimateProfile`,
    // which derives from the plain base and so inherits no preset's climate. Moving it would move
    // every such profile at once, which is the opposite of what authoring per-preset humidity is
    // for. (It is also a row in the table above; this line states WHY, where the row only states
    // what.)
    TestTrue(TEXT("the plain UThermalClimateProfile default is still the neutral 50 %"),
             FMath::IsNearlyEqual(GetDefault<UThermalClimateProfile>()->Humidity_pct, 50.0f, 0.01f));

    // DISCOVERY: every NATIVE subclass must be in that table. The table above is a hard-coded
    // list, and a list cannot fail for something that is not in it — a new
    // `UThermalClimateProfile_X` left at the 50 % default would have passed this test silently,
    // which is exactly the condition the whole change exists to end. So enumerate the class
    // tree and fail by name on anything unlisted.
    //
    // NATIVE only, deliberately. A Blueprint or data-only subclass is CONTENT: a scene is
    // entitled to author whatever humidity it likes and owes this table nothing. What the table
    // fences is RS's own shipped C++ climates. The other exclusions are engine bookkeeping —
    // abstract bases have no authored value, and SKEL_/REINST_/TRASHCLASS_ are the editor's
    // hot-reload shadows of a class that is itself already in the list.
    TArray<UClass*> Derived;
    GetDerivedClasses(UThermalClimateProfile::StaticClass(), Derived, /*bRecursive*/ true);
    Derived.Add(UThermalClimateProfile::StaticClass());   // the base is a concrete class too
    int32 Checked = 0;
    for (UClass* Cls : Derived)
    {
        if (!Cls) { continue; }
        if (!Cls->HasAnyClassFlags(CLASS_Native)) { continue; }
        if (Cls->HasAnyClassFlags(CLASS_Abstract | CLASS_Transient | CLASS_Deprecated
                                  | CLASS_NewerVersionExists)) { continue; }
        const FString N = Cls->GetName();
        if (N.StartsWith(TEXT("SKEL_")) || N.StartsWith(TEXT("REINST_"))
            || N.StartsWith(TEXT("TRASHCLASS_"))) { continue; }

        bool bListed = false;
        for (const FHumidityRow& Row : Rows) { if (Row.Class == Cls) { bListed = true; break; } }
        ++Checked;
        TestTrue(FString::Printf(
                     TEXT("%s is in this test's humidity table (a native climate class added ")
                     TEXT("without a row would otherwise keep the 50 %% default unnoticed — add ")
                     TEXT("it to Rows[] with its authored value and its Ref:)"), *N),
                 bListed);
    }
    AddInfo(FString::Printf(TEXT("discovery: %d native UThermalClimateProfile classes found, %d listed"),
                            Checked, int32(UE_ARRAY_COUNT(Rows))));
    // If this ever trips, the count line above says which side is short.
    TestEqual(TEXT("the humidity table lists every native climate class, and no more"),
              Checked, (int32)UE_ARRAY_COUNT(Rows));

    // WHERE IT LANDS ON THE SHIPPED ASSETS — and this half is the claim that could not be
    // reasoned about. UE delta-serialises a `.uasset` against its CLASS DEFAULT, so a property
    // equal to the default (or predating it) is not in the package at all and takes the
    // constructor's value at load. Read directly out of the seven `DA_Climate_*` packages
    // before touching anything (2026-09-21): NOT ONE carries a `Humidity_pct` tagged property —
    // the name does not even appear in their name tables — so a CONSTRUCTOR change reaches
    // every one of them and NO asset had to be edited. The plugin's four shipped presets are
    // asserted here. The three S11 profiles left with the stage maps (testbed 2.2c), and with
    // them the plugin's only assets that are NOT their own preset (Valley_Warm / Peak_Cold,
    // TemperateSummer instances, inherit 60; Banded_S11, a `UBandedClimateProfile`, stays at
    // 50): that inheritance is no longer asserted on a shipped asset here.
    struct FAssetHumidityRow { const TCHAR* Path; float Expect_pct; const TCHAR* Why; };
    const FAssetHumidityRow AssetRows[] =
    {
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_TemperateSummer.DA_Climate_TemperateSummer"),
          60.0f, TEXT("pure CDO instance — serialises no properties at all") },
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_TemperateWinter.DA_Climate_TemperateWinter"),
          80.0f, TEXT("serialises only ClearSkyModel=Fixed, so the RH is inherited AND inert on its sky") },
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_Desert.DA_Climate_Desert"),
          20.0f, TEXT("the row ADR-0030 flagged: +16.96 -> +9.12 °C of sky, no asset edit") },
        { TEXT("/RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_Indoor.DA_Climate_Indoor"),
          45.0f, TEXT("Indoor preset instance") },
    };
    for (const FAssetHumidityRow& Row : AssetRows)
    {
        const UThermalClimateProfile* Asset = LoadObject<UThermalClimateProfile>(nullptr, Row.Path);
        if (!Asset) { AddError(FString::Printf(TEXT("could not load %s"), Row.Path)); continue; }
        AddInfo(FString::Printf(TEXT("%s (class %s) → Humidity_pct %.1f (exp %.1f) — %s"),
                                Row.Path, *Asset->GetClass()->GetName(),
                                Asset->Humidity_pct, Row.Expect_pct, Row.Why));
        TestTrue(FString::Printf(TEXT("%s Humidity_pct"), Row.Path),
                 FMath::IsNearlyEqual(Asset->Humidity_pct, Row.Expect_pct, 0.01f));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 8. A blend of two regions that disagree about the model.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyBlendTest,
    "RealisticSensors.Thermal.Sky.Blend",
    TestFlags)
bool FRSThermalSkyBlendTest::RunTest(const FString& Parameters)
{
    // The soft skirt of an indoor volume reaching into the open: A is `Humidity` at 10 °C /
    // RH 50, B is `Fixed` at 21 °C over 21 °C air. A's clear sky is −9.067 °C (hand-computed:
    // P_w = 6.1094·0.5·exp(17.625·10/253.04) = 6.1360, ε = 0.618 + 0.056·2.4771 = 0.75672,
    // T_sky = 0.75672^¼·283.15 − 273.15 = −9.067). The blend at t = 0.5 must be `Fixed` at
    // lerp(−9.067, 21) = 5.967, and the end-of-composition resolve on the blended air (15.5 °C,
    // no cloud) must return that value unchanged.
    FThermalEnvironment A;
    A.AirTemperature_C = 10.0f; A.Humidity_pct = 50.0f; A.CloudCover = 0.0f;
    A.ClearSkyModel = EClearSkyModel::Humidity; A.SkyTemperature_C = -10.0f;  // inert driver
    FThermalEnvironment B;
    B.AirTemperature_C = 21.0f; B.Humidity_pct = 50.0f; B.CloudCover = 0.0f;
    B.ClearSkyModel = EClearSkyModel::Fixed;    B.SkyTemperature_C = 21.0f;

    const FThermalEnvironment M = UThermalWorldSubsystem::LerpEnvironment(A, B, 0.5f);
    AddInfo(FString::Printf(TEXT("mixed blend at t=0.5: model %d (exp Fixed=%d), clear-sky driver %.4f (exp 5.967), air %.2f"),
                            (int32)M.ClearSkyModel, (int32)EClearSkyModel::Fixed,
                            M.SkyTemperature_C, M.AirTemperature_C));
    TestTrue(TEXT("a mixed blend reports Fixed"), M.ClearSkyModel == EClearSkyModel::Fixed);
    TestTrue(TEXT("the blended clear sky is the lerp of the two clear skies"),
             FMath::IsNearlyEqual(M.SkyTemperature_C, 5.967f, TableTol_C));
    const float Resolved = RS::Thermal::ResolveSky(
        { M.AirTemperature_C, M.Humidity_pct, M.CloudCover, 0.0f,
          M.ClearSkyModel, M.SkyTemperature_C }).SkyTemperature_C;
    TestTrue(TEXT("the resolve returns the blended clear sky when there is no cloud"),
             FMath::IsNearlyEqual(Resolved, M.SkyTemperature_C, 0.002f));

    // ENDPOINTS MUST BE EXACT, or the soft skirt would move the sky inside a volume that a hard
    // edge leaves alone — a skirt is meant to be invisible at its ends.
    const FThermalEnvironment At0 = UThermalWorldSubsystem::LerpEnvironment(A, B, 0.0f);
    const float Resolved0 = RS::Thermal::ResolveSky(
        { At0.AirTemperature_C, At0.Humidity_pct, At0.CloudCover, 0.0f,
          At0.ClearSkyModel, At0.SkyTemperature_C }).SkyTemperature_C;
    TestTrue(TEXT("weight 0 reproduces A's own answer"),
             FMath::IsNearlyEqual(Resolved0, Clear(10.0f, 50.0f).SkyTemperature_C, 0.002f));
    const FThermalEnvironment At1 = UThermalWorldSubsystem::LerpEnvironment(A, B, 1.0f);
    const float Resolved1 = RS::Thermal::ResolveSky(
        { At1.AirTemperature_C, At1.Humidity_pct, At1.CloudCover, 0.0f,
          At1.ClearSkyModel, At1.SkyTemperature_C }).SkyTemperature_C;
    TestTrue(TEXT("weight 1 reproduces B's own answer"),
             FMath::IsNearlyEqual(Resolved1, 21.0f, 0.002f));

    // Same model on both sides: the model survives and the driver lerps plainly.
    FThermalEnvironment C = A; C.AirTemperature_C = 30.0f;
    const FThermalEnvironment MM = UThermalWorldSubsystem::LerpEnvironment(A, C, 0.5f);
    TestTrue(TEXT("Humidity + Humidity stays Humidity"), MM.ClearSkyModel == EClearSkyModel::Humidity);
    return true;
}

// ----------------------------------------------------------------------------
// 9. The resolve inside GetEnvironmentAtHour, and an explicit Fixed profile winning.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyEnvironmentResolveTest,
    "RealisticSensors.Thermal.Sky.EnvironmentResolve",
    TestFlags)
bool FRSThermalSkyEnvironmentResolveTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // Mean 22, range 9, peak 15 — the TemperateSummer shape, so the air at 14:00 is
    // 22 + 4.5·cos(2π·(−1)/24) = 26.347 °C, which is the research note's 26.35 row. RH 50.
    // Hand-computed expectation: ε 0.84975, T_sky 14.404 °C.
    UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(Fx.World);
    Profile->AirTemperatureMean_C     = 22.0f;
    Profile->AirTemperatureRange_C    = 9.0f;
    Profile->AirTemperaturePeakHour_h = 15.0f;
    Profile->Humidity_pct             = 50.0f;
    Profile->CloudCover_frac          = 0.0f;
    Profile->ClearSkyTemperature_C    = 8.0f;    // inert under Humidity — the point of the next line
    Profile->ClearSkyModel            = EClearSkyModel::Humidity;
    Subsys->DefaultClimateProfile = Profile;

    Subsys->SetTimeOfDayHours(14.0f);
    const FThermalEnvironment At14 = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    AddInfo(FString::Printf(TEXT("14:00 → air %.3f, sky %.3f (exp 14.404), ε %.5f (exp 0.84975), P_w %.4f, model %d"),
                            At14.AirTemperature_C, At14.SkyTemperature_C, At14.SkyEmissivity,
                            At14.VapourPressure_hPa, (int32)At14.ClearSkyModel));
    TestTrue(TEXT("the profile's 8 °C constant is NOT what comes out"),
             !FMath::IsNearlyEqual(At14.SkyTemperature_C, 8.0f, 1.0f));
    TestTrue(TEXT("sky at 14:00"), FMath::IsNearlyEqual(At14.SkyTemperature_C, 14.404f, TableTol_C));
    TestTrue(TEXT("ε reported"),   FMath::IsNearlyEqual(At14.SkyEmissivity, 0.84975f, 0.0005f));
    TestTrue(TEXT("P_w reported"), FMath::IsNearlyEqual(At14.VapourPressure_hPa, 17.1268f, 0.01f));
    // `T_sky = ε^¼·T_air` — the reported pair must reproduce the reported temperature, or the
    // provenance is decoration rather than evidence.
    const float FromEps = FMath::Pow(At14.SkyEmissivity, 0.25f) * (At14.AirTemperature_C + 273.15f) - 273.15f;
    TestTrue(TEXT("the reported ε reproduces the reported sky"),
             FMath::IsNearlyEqual(FromEps, At14.SkyTemperature_C, 0.01f));

    // The SKY NOW MOVES WITH THE HOUR. At 03:00 the air is 22 + 4.5·cos(2π·(−12)/24) = 17.5 °C
    // and the sky is 1.29 °C (hand-computed) — a 13.1 K swing where the constant had none.
    Subsys->SetTimeOfDayHours(3.0f);
    const FThermalEnvironment At03 = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    AddInfo(FString::Printf(TEXT("03:00 → air %.3f, sky %.3f (exp 1.29); diurnal sky swing %.2f K"),
                            At03.AirTemperature_C, At03.SkyTemperature_C,
                            At14.SkyTemperature_C - At03.SkyTemperature_C));
    TestTrue(TEXT("sky at 03:00"), FMath::IsNearlyEqual(At03.SkyTemperature_C, 1.29f, 0.1f));

    // ---- ADR-0030 decision 4: an explicit sky wins ----
    // There is no volume sky-OVERRIDE flag in RS (confirmed by reading `AWeatherEnvironmentVolume`) —
    // a user states a sky outright with `ClearSkyModel = Fixed` on a climate profile, or as a runtime
    // climate override read in that profile's place (set_environment, RS ADR-0048), and it must
    // survive composition over a `Humidity` bedrock. An unbound volume is the plainest form of
    // "this region's climate", so that is what this uses.
    UThermalClimateProfile* Stated = NewObject<UThermalClimateProfile>(Fx.World);
    Stated->AirTemperatureMean_C     = 22.0f;
    Stated->AirTemperatureRange_C    = 9.0f;
    Stated->AirTemperaturePeakHour_h = 15.0f;
    Stated->Humidity_pct             = 50.0f;
    Stated->CloudCover_frac          = 0.0f;
    Stated->ClearSkyModel            = EClearSkyModel::Fixed;
    Stated->ClearSkyTemperature_C    = -33.0f;   // a measured sky nothing would derive

    AWeatherEnvironmentVolume* Vol = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    if (!Vol) { AddError(TEXT("could not spawn a weather volume")); return false; }
    Vol->bUnbound       = true;
    Vol->ClimateProfile = Stated;
    Subsys->RegisterEnvironmentVolume(Vol);

    Subsys->SetTimeOfDayHours(14.0f);
    const FThermalEnvironment Overridden = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    AddInfo(FString::Printf(TEXT("stated sky: model %d, sky %.4f (exp -33.0), air %.3f"),
                            (int32)Overridden.ClearSkyModel, Overridden.SkyTemperature_C,
                            Overridden.AirTemperature_C));
    TestTrue(TEXT("an explicit Fixed profile wins over the humidity bedrock"),
             Overridden.ClearSkyModel == EClearSkyModel::Fixed
             && FMath::IsNearlyEqual(Overridden.SkyTemperature_C, -33.0f, 0.01f));

    Subsys->UnregisterEnvironmentVolume(Vol);
    return true;
}

// ----------------------------------------------------------------------------
// 10. The ADR-0028 deep-temperature seed sees a per-hour sky.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyDeepSeedTest,
    "RealisticSensors.Thermal.Sky.DeepSeed",
    TestFlags)
bool FRSThermalSkyDeepSeedTest::RunTest(const FString& Parameters)
{
    // ADR-0030 decision 5's payoff: because the sky resolves inside `GetEnvironmentAtHour`, the
    // 24-sample seed of ADR-0028 decision 4 sees each hour's OWN sky with no extra work — and
    // because the mean sky changed, the ground it seeds changed with it. This is the test that
    // says the seed is not reading one frozen sky twenty-four times.
    //
    // Fixture: mean 22 / range 9 / peak 15, RH 50, no cloud, no sun driver (so no solar term and
    // the seed is a pure air-and-sky mean), h_c_natural 10.9, still air, ε 0.95, F_sky 1.
    //
    // THE ARITHMETIC (hand-computed, outside this codebase):
    //   mean over 24 hourly samples of the humidity-model sky  =  7.899 °C
    //   the Fixed alternative below is authored at             = -10.000 °C
    //   Δ⟨T_sky⟩ = 17.899 K. The sky enters the equilibrium with weight h_r/(h_c + h_r); at
    //   T_m ≈ 295 K and ε 0.95, h_r = 4·0.95·σ·295³ = 5.532, so the weight is 0.337 and the
    //   first-order prediction for the seed gap is 17.899 · 0.337 = 6.03 K. h_r is re-linearised
    //   at each hour's own T_m (which the cold sky pulls down), so the realised gap is 4 % under
    //   that: 5.758 K. The band below is ±0.15 K around the realised value, with 6.03 logged
    //   beside it as the cross-check on the SHAPE — the same discipline ThermalGroundStorageTests
    //   uses against the research note's rounded table.
    auto SeedFor = [this](EClearSkyModel Model, float FixedSky_C) -> float
    {
        RealisticSensorsTests::FControllerFixture Fx;
        if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return NAN; }
        UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return NAN; }

        UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(Fx.World);
        Profile->AirTemperatureMean_C            = 22.0f;
        Profile->AirTemperatureRange_C           = 9.0f;
        Profile->AirTemperaturePeakHour_h        = 15.0f;
        Profile->Humidity_pct                    = 50.0f;
        Profile->CloudCover_frac                 = 0.0f;
        Profile->ConvectionCoefficient_W_per_m2K = 10.9f;
        Profile->WindVelocity_m_per_s            = FVector::ZeroVector;
        Profile->SolarBulkGain_C                 = 0.0f;
        Profile->SolarSurfaceGain_C              = 0.0f;
        Profile->ClearSkyModel                   = Model;
        Profile->ClearSkyTemperature_C           = FixedSky_C;
        Subsys->DefaultClimateProfile = Profile;
        Subsys->SetTimeOfDayHours(14.0f);

        FMaterialThermal Mat;
        Mat.Emissivity               = 0.95f;
        Mat.SolarAbsorptivity        = 0.0f;
        Mat.SkyViewFactor            = 1.0f;
        Mat.ThermalInertia           = EThermalInertia::Slow;
        Mat.GroundThermalInertia_tiu = 1000.0f;   // > 0, so the seed runs
        const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("SeedProbe")));
        Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);
        Subsys->ColdStartLevels();
        const FThermalLevel* L = Subsys->GetLevel(Key);
        return L ? L->T_deep_C : NAN;
    };

    const float SeedHumidity = SeedFor(EClearSkyModel::Humidity, 8.0f);   // 8 is inert here
    const float SeedFixed    = SeedFor(EClearSkyModel::Fixed,  -10.0f);
    if (!FMath::IsFinite(SeedHumidity) || !FMath::IsFinite(SeedFixed)) { return false; }

    const float Gap = SeedHumidity - SeedFixed;
    AddInfo(FString::Printf(
        TEXT("T_deep seed: Humidity %.4f °C, Fixed(-10) %.4f °C, gap %.4f K ")
        TEXT("(expected 5.758; first-order Δ⟨T_sky⟩·h_r/(h_c+h_r) = 17.899·0.337 = 6.03)"),
        SeedHumidity, SeedFixed, Gap));
    TestTrue(TEXT("the seed gap matches the predicted mean-sky difference"),
             FMath::IsNearlyEqual(Gap, 5.758f, 0.15f));
    TestTrue(TEXT("the humidity seed is the warmer one (its mean sky is 17.9 K warmer)"),
             SeedHumidity > SeedFixed);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
