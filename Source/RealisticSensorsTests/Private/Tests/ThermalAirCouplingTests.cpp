// ThermalAirCouplingTests.cpp — the per-material air coupling (RS ADR-0029).
//
// Five PURE tests over `ComputeEquilibrium_C` (no world): the scale-1 identity, the
// shaded-canopy numbers against hand arithmetic, the SUNLIT direction (a tightly-coupled
// leaf must run COOLER in sun as well as warmer in shade — the whole reason `h_x` sits
// outside `W_env`), the clamp, and the level-identity tuple. Then one WORLD test: a mesh
// TYPE level with `GroundThermalInertia_tiu > 0` gets the force-restore term the landscape
// has, seed and hold included (decision 4).
//
// Expectations are RECOMPUTED here from the same h_c / h_r the pure function forms, never
// pasted from the research note — the note's §7 table uses round h_c = 10.9 / h_r = 5.9 and
// a denominator of `h_c + F·h_r`, while ours is `h_c + h_r` with the `(1 − F)` share pulling
// toward AIR. The note's row is logged beside each number as a cross-check on the SHAPE.
// Ref: ADR-0029's appendix §7.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include <limits>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"   // GetThermalPresetProperties
#include "Thermal/ThermalLevelKeys.h"                 // MakeTypeKey — the mesh key
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/MaterialThermal.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "GameFramework/Actor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The research note's §7 canopy scenario as inputs: a leaf at 14:00 under a clear sky.
     *  `FSky` 0.66 and `HcNaturalWPerM2K` 10.9 are the note's canopy row; ε 0.97 is the
     *  shipped `Vegetation` preset's. h_r is NOT forced to the note's 5.9 — the pure
     *  function forms its own about the linearisation point, and that is the number every
     *  expectation here is built from. */
    FThermalEqInputs MakeCanopy(float TSelfC, float AirC, float Scale)
    {
        FThermalEqInputs In;
        In.TSelfC           = TSelfC;
        In.AirC             = AirC;
        In.SkyC             = 8.0f;
        In.FSky             = 0.66f;
        In.Eps              = 0.97f;
        In.HcNaturalWPerM2K = 10.9f;
        In.AirCouplingScale = Scale;
        return In;
    }

    /** h_c and h_r exactly as `ComputeEquilibrium_C` forms them — the ONE place this file
     *  re-derives the function's internals, so every expectation is built from the same two
     *  numbers the answer was. */
    void CoefficientsOf(const FThermalEqInputs& In, float& OutHc, float& OutHr)
    {
        constexpr float SigmaSB = 5.670374419e-8f;
        constexpr float TC2K    = 273.15f;
        const float T_m_K = 0.5f * ((In.TSelfC + TC2K) + (In.AirC + TC2K));
        OutHc = In.HcNaturalWPerM2K
              + GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 * FMath::Pow(In.VRelMps, 0.8f);
        OutHr = 4.0f * FMath::Clamp(In.Eps, 0.0f, 1.0f) * SigmaSB * T_m_K * T_m_K * T_m_K;
    }

    /** T_eq by hand from the blend ADR-0029 specifies, written out rather than factored so a
     *  reader can see the air coupling enter as ONE more weighted term toward AIR and
     *  nothing else move:
     *      ( h_c·T_air + h_r·(F·T_sky + (1−F)·T_air) + W_env·ΔSolar + h_x·T_air )
     *    / ( W_env + h_x ) ,   h_x = (clamp(scale) − 1)·h_c */
    float ExpectedTEq(const FThermalEqInputs& In)
    {
        float Hc = 0.0f, Hr = 0.0f;
        CoefficientsOf(In, Hc, Hr);
        const float WEnv  = Hc + Hr;
        const float Scale = FMath::Clamp(In.AirCouplingScale,
                                         RS::Thermal::MinAirCouplingScale,
                                         RS::Thermal::MaxAirCouplingScale);
        const float HX    = (Scale - 1.0f) * Hc;
        const float Num   = Hc * In.AirC
                          + Hr * (In.FSky * In.SkyC + (1.0f - In.FSky) * In.AirC)
                          + WEnv * In.DeltaSolarC
                          + HX * In.AirC;
        return Num / (WEnv + HX);
    }

    /** Iterate T ← T_eq(T) to the path-free fixed point: `h_r` is linearised about
     *  mean(T_self, T_air), so one evaluation would make every number below depend on where
     *  it was asked from. The same budget `SeedLevelAtEquilibrium` uses. */
    float FixedPoint(FThermalEqInputs In, FThermalEqDetail* OutDetail = nullptr,
                     float* OutTauScale = nullptr)
    {
        float T = In.AirC;
        for (int32 Pass = 0; Pass < 24; ++Pass)
        {
            In.TSelfC = T;
            const float Next = ComputeEquilibrium_C(In, OutTauScale, OutDetail);
            const bool bDone = FMath::Abs(Next - T) < 1.0e-4f;
            T = Next;
            if (bDone) { break; }
        }
        return T;
    }
}

// ----------------------------------------------------------------------------
// 1 — scale 1 is the pre-ADR model, EXACTLY
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAirCouplingIdentityTest,
    "RealisticSensors.Thermal.AirCoupling.IdentityAtScaleOne",
    TestFlags)
bool FRSThermalAirCouplingIdentityTest::RunTest(const FString& Parameters)
{
    // The claim ADR-0029 decision 1 makes, and the reason ThermalEquilibriumGoldenTests.cpp
    // is untouched by this ADR: at scale 1 the extra weight is exactly zero and cannot move
    // the answer BY ANY AMOUNT — not "within a tolerance". Asserted bit-for-bit, across a
    // solar and a no-solar case and with wind on (which scales h_c, and so would scale h_x).
    const float Solars[] = { 0.0f, 24.0f };
    const float Winds[]  = { 0.0f, 3.0f };
    for (float Solar : Solars)
    {
        for (float Wind : Winds)
        {
            FThermalEqInputs Bare = MakeCanopy(/*TSelf*/ 22.0f, /*Air*/ 26.35f, /*scale*/ 1.0f);
            Bare.DeltaSolarC = Solar;
            Bare.VRelMps     = Wind;

            float Tau = -1.0f;
            FThermalEqDetail Det;
            const float Got = ComputeEquilibrium_C(Bare, &Tau, &Det);

            // THE REAL FENCE, and the reason this is not a comparison of two structs that are
            // already equal: at scale 1 the blend's TOTAL WEIGHT must still be exactly `W_env`.
            // An off-by-one in the extra weight (`scale · h_c` instead of `(scale − 1) · h_c`)
            // adds a whole `h_c` here and is red on this line and the two below, while a
            // "scale 1 equals the default" assertion would stay green through it — both sides
            // being 1. Asserted with a tolerance of ZERO.
            float Hc = 0.0f, Hr = 0.0f;
            CoefficientsOf(Bare, Hc, Hr);
            TestEqual(FString::Printf(
                TEXT("scale 1 leaves the blend's total weight at W_env exactly (solar %.0f, "
                     "wind %.0f m/s): %.6f"), Solar, Wind, Hc + Hr),
                Det.WeightTotalWPerM2K, Hc + Hr, 0.0f);
            TestEqual(TEXT("the extra air conductance is exactly zero"),
                      Det.AirExtraHWPerM2K, 0.0f, 0.0f);
            TestEqual(TEXT("...so the dilution is exactly 1 and solar_rise_c == delta_solar_c"),
                      Det.SolarDilution, 1.0f, 1.e-6f);
            TestEqual(TEXT("...checked as the temperature it is"),
                      Det.SolarRiseC, Solar, 1.e-4f);
            // And the ANSWER is the pre-ADR blend, recomputed here with no air term at all.
            TestEqual(TEXT("...and T_eq is the no-coupling blend"),
                      Got, ExpectedTEq(Bare), 1.e-4f);
            TestTrue(TEXT("...with a tau scale of 1 in still air"),
                     Wind > 0.0f || FMath::IsNearlyEqual(Tau, 1.0f, 1.e-6f));
        }
    }

    // A SUB-1 scale is clamped to 1, so it too must be bit-identical — the clamp is not an
    // approximation of "nearly no coupling", it is the flat-slab law exactly.
    {
        FThermalEqInputs One  = MakeCanopy(22.0f, 26.35f, 1.0f);
        FThermalEqInputs Half = MakeCanopy(22.0f, 26.35f, 0.5f);
        One.DeltaSolarC = Half.DeltaSolarC = 18.0f;
        TestTrue(TEXT("a scale below 1 clamps to the flat slab, bit-for-bit"),
                 ComputeEquilibrium_C(One) == ComputeEquilibrium_C(Half));
    }

    // And the default really is 1 in the two places a level's physics is compared.
    TestEqual(TEXT("FMaterialThermal ships the flat slab"),
              FMaterialThermal().AirCouplingScale, 1.0f, 0.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 2 — the shaded canopy, against hand arithmetic and the note's rows
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAirCouplingShadedTest,
    "RealisticSensors.Thermal.AirCoupling.ShadedCanopy",
    TestFlags)
bool FRSThermalAirCouplingShadedTest::RunTest(const FString& Parameters)
{
    // The scenario this ADR exists for: a fully shaded canopy at 14:00, air 26.35 C against
    // a fixed 8 C clear sky. M1 r3 measured the canopy as the coldest daytime class, air
    // − 5.4 C, which nothing in the literature reports (note §3).
    //
    // INDEPENDENT ARITHMETIC, so a reader can check the assertions without running anything.
    // h_c = 10.9 (still air, no wind), h_r = 4·0.97·σ·T_m³ with T_m ≈ 297.3 K → 5.79, F = 0.66:
    //   scale 1:  H = 16.69,  T_eq = 22.150  (air − 4.200)
    //   scale 4:  h_x = 3·10.9 = 32.7,  H = 49.47,  T_eq = 24.913  (air − 1.437)
    //   scale 7:  h_x = 6·10.9 = 65.4,  H = 82.19,  T_eq = 25.483  (air − 0.867)
    // (h_r rises slightly with the scale because the surface it is linearised about is
    // warmer — 5.787 / 5.868 / 5.885 — which is why every expectation below is recomputed
    // from the function's own coefficients rather than from these three lines.)
    // The note's §7 table for the same case reads −4.83 / −1.46 / −0.91; it differs by using
    // `h_c + F·h_r` where our blend puts the (1 − F) share on AIR, and the agreement to a
    // few tenths at every scale is the cross-check.
    constexpr float AirC = 26.35f;

    struct FRow { float Scale; float NoteOffsetC; };
    const FRow Rows[] = { { 1.0f, -4.83f }, { 4.0f, -1.46f }, { 7.0f, -0.91f } };

    float PrevOffset = -TNumericLimits<float>::Max();
    for (const FRow& Row : Rows)
    {
        FThermalEqDetail Detail;
        float TauScale = 1.0f;
        const float T = FixedPoint(MakeCanopy(AirC, AirC, Row.Scale), &Detail, &TauScale);

        // Rebuilt AT the fixed point, so `ExpectedTEq` linearises about the same T the
        // answer did.
        const FThermalEqInputs At = MakeCanopy(T, AirC, Row.Scale);
        float Hc = 0.0f, Hr = 0.0f;
        CoefficientsOf(At, Hc, Hr);
        const float HX = (Row.Scale - 1.0f) * Hc;

        AddInfo(FString::Printf(
            TEXT("scale %.0f: h_c=%.3f h_r=%.3f h_x=%.3f => H=%.3f; T_eq=%.4f (air %+.4f; "
                 "note row %+.2f), dilution=%.5f, tau_scale=%.5f"),
            Row.Scale, Hc, Hr, HX, Hc + Hr + HX, T, T - AirC, Row.NoteOffsetC,
            Detail.SolarDilution, TauScale));

        TestEqual(FString::Printf(TEXT("scale %.0f: T_eq is the hand blend over OUR coefficients"),
                                  Row.Scale),
                  T, ExpectedTEq(At), 2.e-3f);
        TestEqual(FString::Printf(TEXT("scale %.0f: h_x = (scale - 1) * h_c, reported"), Row.Scale),
                  Detail.AirExtraHWPerM2K, HX, 1.e-3f);
        TestEqual(FString::Printf(TEXT("scale %.0f: H = h_c + h_r + h_x"), Row.Scale),
                  Detail.WeightTotalWPerM2K, Hc + Hr + HX, 1.e-3f);

        // The SHAPE check against the note: same sign, same size. A band wide enough that
        // only a gross error (a factor, a missing weight, the wrong T the weight pulls
        // toward) trips it, and tight enough that folding the scale into `W_env` instead —
        // which gives the same shaded answer — could not be told apart HERE. Test 3 is what
        // separates those two.
        TestTrue(FString::Printf(
            TEXT("scale %.0f: the shaded offset from air is within 0.7 C of the note's %+.2f "
                 "(got %+.4f)"), Row.Scale, Row.NoteOffsetC, T - AirC),
            FMath::Abs((T - AirC) - Row.NoteOffsetC) < 0.7f);

        // Monotone toward air, which is the claim in one line: more coupling, less deficit.
        TestTrue(FString::Printf(TEXT("scale %.0f pulls the shaded canopy closer to air than "
                                      "the scale below it (%+.4f > %+.4f)"),
                                 Row.Scale, T - AirC, PrevOffset),
                 (T - AirC) > PrevOffset);
        PrevOffset = T - AirC;

        // Decision 2: the time constant follows automatically, through the SAME
        // `W_baseline/W_actual` that already carries wind. With no wind `W_baseline == W_env`,
        // so the tau scale IS the dilution — a ×7 leaf responds five times faster than its
        // preset. At the Vegetation preset's Fast 120 s that is ~24.5 s, inside the note's
        // own 15-35 s estimate for a leaf's areal heat capacity.
        TestEqual(FString::Printf(TEXT("scale %.0f: with no wind the tau scale IS the dilution "
                                       "(nothing new was built for decision 2)"), Row.Scale),
                  TauScale, Detail.SolarDilution, 1.e-4f);
    }

    // The bottom line, stated as the ADR states it: the coupling removes 70-81 % of the
    // shaded deficit, and what is left belongs to the sky model and to diffuse solar.
    {
        const float Slab   = FixedPoint(MakeCanopy(AirC, AirC, 1.0f)) - AirC;
        const float Needle = FixedPoint(MakeCanopy(AirC, AirC, 7.0f)) - AirC;
        const float Removed = 1.0f - (Needle / Slab);
        AddInfo(FString::Printf(TEXT("needle/scrub (7) removes %.1f%% of the slab's %.3f C "
                                     "shaded deficit, leaving %+.3f C (ADR: 70-81%%)"),
                                Removed * 100.0f, Slab, Needle));
        TestTrue(TEXT("the ×7 coupling removes 70-90 % of the shaded deficit"),
                 Removed > 0.70f && Removed < 0.90f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 3 — SUNLIT: the weight is outside W_env, so the solar rise is diluted too
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAirCouplingSunlitTest,
    "RealisticSensors.Thermal.AirCoupling.SunlitDilution",
    TestFlags)
bool FRSThermalAirCouplingSunlitTest::RunTest(const FString& Parameters)
{
    // THE ASSERTION THAT SEPARATES THIS DESIGN FROM ITS REJECTED ALTERNATIVE. Scaling `h_c`
    // INSIDE `W_env` gives the same shaded answer as test 2 — but the solar rise arrives as a
    // TEMPERATURE calibrated at the reference exchange (`S/W_env`), so only a weight OUTSIDE
    // `W_env` shrinks it. Fold the scale in and sunlit leaves stay slab-hot at +15 K over air
    // while shaded ones warm, which is wrong in the direction the note is most confident
    // about (§3: measured sunlit crowns run +0.3 to +4.8 K).
    //
    // INDEPENDENT ARITHMETIC (air 26.35, sky 8, F 0.66, h_c 10.9, ΔSolar 20 C):
    //   scale 1: W_env = 17.28 at its fixed point, H = 17.28, dilution 1     → T_eq 41.877 (+15.53)
    //   scale 7: h_x = 65.4, H = 82.31,            dilution 0.2054           → T_eq 29.574 (+3.22)
    //   realised rise: 20.000 C against 4.108 C.
    constexpr float AirC  = 26.35f;
    constexpr float Solar = 20.0f;

    FThermalEqInputs SlabIn = MakeCanopy(AirC, AirC, 1.0f);  SlabIn.DeltaSolarC   = Solar;
    FThermalEqInputs LeafIn = MakeCanopy(AirC, AirC, 7.0f);  LeafIn.DeltaSolarC   = Solar;

    FThermalEqDetail SlabDet, LeafDet;
    const float Slab = FixedPoint(SlabIn, &SlabDet);
    const float Leaf = FixedPoint(LeafIn, &LeafDet);

    // At the fixed point, so the coefficients are the ones the answers used.
    float Hc = 0.0f, Hr = 0.0f;
    CoefficientsOf(MakeCanopy(Leaf, AirC, 7.0f), Hc, Hr);
    const float WEnv = Hc + Hr;
    const float HX   = 6.0f * Hc;

    AddInfo(FString::Printf(
        TEXT("sunlit (delta_solar %.1f C): slab T=%.4f (air %+.4f, rise %.4f); "
             "needle/scrub T=%.4f (air %+.4f, rise %.4f); dilution %.5f = W_env %.3f / H %.3f"),
        Solar, Slab, Slab - AirC, SlabDet.SolarRiseC, Leaf, Leaf - AirC, LeafDet.SolarRiseC,
        LeafDet.SolarDilution, WEnv, WEnv + HX));

    TestEqual(TEXT("the dilution is W_env / (W_env + h_x) — the ratio the blend itself used"),
              LeafDet.SolarDilution, WEnv / (WEnv + HX), 1.e-4f);
    TestEqual(TEXT("...and the REALISED solar rise is delta_solar times it"),
              LeafDet.SolarRiseC, Solar * LeafDet.SolarDilution, 1.e-3f);
    TestEqual(TEXT("the slab's rise is undiluted, as it has always been"),
              SlabDet.SolarRiseC, Solar, 1.e-4f);

    // THE DIRECTION. Both must hold at once, and folding the scale into `W_env` breaks the
    // second while keeping the first — which is precisely why this is two assertions.
    TestTrue(FString::Printf(TEXT("a tightly-coupled leaf in FULL SUN runs COOLER than a slab "
                                  "in the same sun (%.3f < %.3f)"), Leaf, Slab),
             Leaf < Slab);
    TestTrue(FString::Printf(TEXT("...and is still ABOVE air, not driven to it (%+.3f C)"),
                             Leaf - AirC),
             (Leaf - AirC) > 0.5f);

    // Against the note §3's measured band for a sunlit conifer / Mediterranean crown, +0.3
    // to +4.8 K. This scene's ΔSolar is a plausible mid-afternoon one, so the band is a
    // SHAPE check (the absolute depends on the scene's solar gain) — logged wide.
    TestTrue(FString::Printf(TEXT("the sunlit needle canopy lands in the measured +0.3..+5 K "
                                  "band over air (%+.3f), where the slab is %+.3f"),
                             Leaf - AirC, Slab - AirC),
             (Leaf - AirC) < 5.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 4 — the clamp, at both ends
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAirCouplingClampTest,
    "RealisticSensors.Thermal.AirCoupling.Clamp",
    TestFlags)
bool FRSThermalAirCouplingClampTest::RunTest(const FString& Parameters)
{
    // The UPROPERTY meta clamps the EDITOR. A tag, a Blueprint, a preset table or a test can
    // set the field directly, so the blend clamps too — and this is the test that says so.
    TestEqual(TEXT("the lower clamp is the flat slab"), RS::Thermal::MinAirCouplingScale, 1.0f, 0.0f);
    TestEqual(TEXT("the upper clamp is 20"),            RS::Thermal::MaxAirCouplingScale, 20.0f, 0.0f);

    struct FCase { float Given; float Want; const TCHAR* Why; };
    const FCase Cases[] = {
        { -3.0f,  1.0f, TEXT("a NEGATIVE scale would be a negative weight, and past "
                             "1 - W_env/h_c it inverts the total weight and the blend with it") },
        {  0.0f,  1.0f, TEXT("zero is not 'no air exchange' — that is h_c, which stays") },
        {  0.9f,  1.0f, TEXT("a sheltered surface is a lower WIND, which v^0.8 already carries") },
        {  1.0f,  1.0f, TEXT("the flat slab passes through") },
        {  7.0f,  7.0f, TEXT("the shipped needle/scrub value passes through") },
        { 20.0f, 20.0f, TEXT("the upper clamp itself passes through") },
        { 75.0f, 20.0f, TEXT("a coefficient mistaken for a MULTIPLIER (75 W/m2K is the note's "
                             "needle h, not its ×7) clamps rather than freezing the canopy to air") },
        // NON-FINITE goes to the NEUTRAL, not the ceiling — and the reason is MEASURED, not
        // reasoned from the shape of `FMath::Clamp`. Removing the guard (automation probe
        // RED6, 2026-09-21) did NOT produce a NaN: it read `air_extra_h_w_per_m2k` = 218.0,
        // which is 20 x 10.9, so UE's Clamp hands a NaN back as its MAXIMUM. An Inf lands
        // there too. That is the dangerous direction — a corrupted read would become the most
        // tightly-coupled material there is, a surface pinned to air, and nothing would say
        // so. Neither is a scale anyone authored, so the honest answer is the flat slab.
        { std::numeric_limits<float>::quiet_NaN(), 1.0f,
          TEXT("a NaN scale is a corrupted read, not a very tight coupling — it falls to the "
               "flat slab instead of poisoning the whole blend") },
        { std::numeric_limits<float>::infinity(), 1.0f,
          TEXT("...and so does an infinity, which would otherwise clamp to 20 and read as a "
               "deliberate authoring choice") },
        { -std::numeric_limits<float>::infinity(), 1.0f,
          TEXT("...and a negative infinity") },
    };

    for (const FCase& C : Cases)
    {
        FThermalEqInputs Given = MakeCanopy(22.0f, 26.35f, C.Given);
        FThermalEqInputs Want  = MakeCanopy(22.0f, 26.35f, C.Want);
        Given.DeltaSolarC = Want.DeltaSolarC = 20.0f;

        FThermalEqDetail GotDet, WantDet;
        const float Got     = ComputeEquilibrium_C(Given, nullptr, &GotDet);
        const float Wanted  = ComputeEquilibrium_C(Want,  nullptr, &WantDet);

        // THE INDEPENDENT EXPECTATION, so the in-range rows are not two calls agreeing with
        // each other by construction. `h_x` must be `(Want - 1) * h_c` computed HERE — for
        // the pass-through rows (1, 7, 20) that is the whole claim "the clamp does not touch
        // an in-range value", and it is a number this test owns rather than one the function
        // hands back twice.
        float Hc = 0.0f, Hr = 0.0f;
        CoefficientsOf(Given, Hc, Hr);
        TestEqual(FString::Printf(TEXT("scale %.1f gives h_x = (%.1f - 1) * h_c = %.4f — %s"),
                                  C.Given, C.Want, (C.Want - 1.0f) * Hc, C.Why),
                  GotDet.AirExtraHWPerM2K, (C.Want - 1.0f) * Hc, 1.e-3f);
        TestTrue(FString::Printf(TEXT("...and the whole answer matches scale %.1f's"), C.Want),
                 Got == Wanted);
        // Stated separately because `Got == Wanted` is FALSE for two NaNs as well as for two
        // different numbers: a NaN leaking through would fail the line above for the right
        // reason but read like an ordinary mismatch.
        TestTrue(FString::Printf(TEXT("...and T_eq is a finite number (%f)"), Got),
                 FMath::IsFinite(Got));
        TestEqual(FString::Printf(TEXT("...with the two reports agreeing (%.4f)"),
                                  GotDet.AirExtraHWPerM2K),
                  GotDet.AirExtraHWPerM2K, WantDet.AirExtraHWPerM2K, 0.0f);
        // Never negative, whatever was asked for: that is the property the clamp protects.
        TestTrue(TEXT("...and h_x is never negative"), GotDet.AirExtraHWPerM2K >= 0.0f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 4b — the SANITISERS, and that LEVEL IDENTITY asks the question the BLEND answers
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAirCouplingSanitizeTest,
    "RealisticSensors.Thermal.AirCoupling.Sanitize",
    TestFlags)
bool FRSThermalAirCouplingSanitizeTest::RunTest(const FString& Parameters)
{
    const float NaNf = std::numeric_limits<float>::quiet_NaN();
    const float Inf  = std::numeric_limits<float>::infinity();

    // ---- the air-coupling sanitiser ------------------------------------------------------
    TestEqual(TEXT("a NaN scale sanitises to the flat slab"),
              RS::Thermal::SanitizeAirCouplingScale(NaNf), 1.0f, 0.0f);
    TestEqual(TEXT("+Inf too — NOT to the ceiling, which is where FMath::Clamp would send it"),
              RS::Thermal::SanitizeAirCouplingScale(Inf), 1.0f, 0.0f);
    TestEqual(TEXT("-Inf too"), RS::Thermal::SanitizeAirCouplingScale(-Inf), 1.0f, 0.0f);
    TestEqual(TEXT("a sub-1 scale is the flat slab"),
              RS::Thermal::SanitizeAirCouplingScale(0.5f), 1.0f, 0.0f);
    TestEqual(TEXT("an over-range scale is the ceiling"),
              RS::Thermal::SanitizeAirCouplingScale(75.0f), RS::Thermal::MaxAirCouplingScale, 0.0f);
    TestEqual(TEXT("an in-range scale passes through untouched"),
              RS::Thermal::SanitizeAirCouplingScale(7.0f), 7.0f, 0.0f);

    // ---- the ground-inertia sanitiser ----------------------------------------------------
    // NaN -> 0 is safe by luck today (`> 0` is false for a NaN); +Inf is NOT — it would give
    // h_g = Inf, an infinite total weight and a NaN T_eq. ADR-0029 decision 4 put this value
    // in CONTENT's hands on any mesh level, so the guard stops being hypothetical.
    TestEqual(TEXT("a NaN inertia is 'no ground'"),
              RS::Thermal::SanitizeGroundInertia_tiu(NaNf), 0.0f, 0.0f);
    TestEqual(TEXT("+Inf is 'no ground', not an infinite conductance"),
              RS::Thermal::SanitizeGroundInertia_tiu(Inf), 0.0f, 0.0f);
    TestEqual(TEXT("a negative inertia is 'no ground'"),
              RS::Thermal::SanitizeGroundInertia_tiu(-500.0f), 0.0f, 0.0f);
    TestEqual(TEXT("an absurd inertia clamps to the ceiling (Oke's densest is ~2550)"),
              RS::Thermal::SanitizeGroundInertia_tiu(1.0e9f),
              RS::Thermal::MaxGroundInertia_tiu, 0.0f);
    TestEqual(TEXT("a handbook value passes through untouched"),
              RS::Thermal::SanitizeGroundInertia_tiu(1000.0f), 1000.0f, 0.0f);

    // ...and the CONSUMERS are guarded, which is the point of the sanitiser existing.
    TestEqual(TEXT("h_g from a +Inf inertia is 0, not Inf"),
              RS::Thermal::GroundConductance_W_per_m2K(Inf), 0.0f, 0.0f);
    TestTrue(TEXT("C_g from a +Inf inertia is finite"),
             FMath::IsFinite(RS::Thermal::GroundCapacity_J_per_m2K(Inf)));
    TestEqual(TEXT("...and tau falls back to the PRESET rather than to C_g/H of nothing"),
              RS::Thermal::LevelTau_s(Inf, /*preset*/ 1800.0f, /*scale*/ 1.0f, /*H*/ 22.8f),
              1800.0f, 1.e-3f);
    {
        // The blend itself: a +Inf ground on a level must not produce a NaN temperature.
        FThermalEqInputs In = MakeCanopy(22.0f, 26.35f, 1.0f);
        In.GroundHWPerM2K = RS::Thermal::GroundConductance_W_per_m2K(Inf);
        In.TDeepC         = 22.0f;
        const float T = ComputeEquilibrium_C(In);
        TestTrue(FString::Printf(TEXT("T_eq stays finite under a +Inf authored inertia (%f)"), T),
                 FMath::IsFinite(T));
    }

    // ---- LEVEL IDENTITY ASKS THE QUESTION THE BLEND ANSWERS ------------------------------
    // The silent half of the raw-quantiser bug, and the reason the sanitiser is SHARED rather
    // than copied: 75 and 20 are the SAME physics (the blend clamps both to 20), so they must
    // be ONE level and ONE pooled MID. Quantising the raw value gave them two of each, and
    // nothing would ever have reported it — two MIDs rendering identical pixels off two
    // levels carrying identical temperatures.
    FMaterialThermal Ceil20; Ceil20.AirCouplingScale = 20.0f;
    FMaterialThermal Over75; Over75.AirCouplingScale = 75.0f;
    TestTrue(TEXT("75 and 20 are ONE level — the blend cannot tell them apart, so neither may "
                  "the pool"), Ceil20.LevelEquals(Over75));
    TestTrue(TEXT("...and ONE pooling hash"), Ceil20.LevelHash() == Over75.LevelHash());

    FMaterialThermal Slab1;  Slab1.AirCouplingScale  = 1.0f;
    FMaterialThermal Under;  Under.AirCouplingScale  = 0.5f;
    TestTrue(TEXT("0.5 and 1 are ONE level, for the same reason at the other end"),
             Slab1.LevelEquals(Under));
    TestTrue(TEXT("...and ONE pooling hash"), Slab1.LevelHash() == Under.LevelHash());

    FMaterialThermal Junk;   Junk.AirCouplingScale   = NaNf;
    TestTrue(TEXT("a NaN scale is the flat slab's level, not a level of its own (and never "
                  "reaches RoundToInt, which is undefined for it)"),
             Slab1.LevelEquals(Junk));

    // Same rule on the ground term, which ADR-0029 decision 4 handed to content.
    FMaterialThermal GCeil;  GCeil.GroundThermalInertia_tiu = RS::Thermal::MaxGroundInertia_tiu;
    FMaterialThermal GOver;  GOver.GroundThermalInertia_tiu = 1.0e9f;
    FMaterialThermal GNone;  GNone.GroundThermalInertia_tiu = 0.0f;
    FMaterialThermal GJunk;  GJunk.GroundThermalInertia_tiu = Inf;
    TestTrue(TEXT("an over-range ground inertia is the ceiling's level"),
             GCeil.LevelEquals(GOver));
    TestTrue(TEXT("a +Inf ground inertia is the NO-GROUND level"), GNone.LevelEquals(GJunk));
    return true;
}

// ----------------------------------------------------------------------------
// 5 — the scale is LEVEL PHYSICS: it separates levels and it separates pools
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAirCouplingLevelTupleTest,
    "RealisticSensors.Thermal.AirCoupling.LevelTuple",
    TestFlags)
bool FRSThermalAirCouplingLevelTupleTest::RunTest(const FString& Parameters)
{
    // Two materials alike in everything but the scale give DIFFERENT levels: the scale is a
    // weight in the blend and (through TauScale) a different τ, so a level whose scale
    // changed cannot keep a temperature computed under the old one. The three consumers
    // named at `GetLevelTuple` — AdvanceLevels, the inline MID pool's content hash, and
    // RegisterLevel's re-seed rule — all ride these two functions.
    FMaterialThermal Slab;
    FMaterialThermal Leaf = Slab;
    Leaf.AirCouplingScale = 7.0f;

    TestFalse(TEXT("a ×7 leaf is NOT the same level physics as a slab"), Slab.LevelEquals(Leaf));
    TestFalse(TEXT("...and hashes differently, so two pooled slots cannot share one MID"),
              Slab.LevelHash() == Leaf.LevelHash());

    // Reflexive and symmetric, and a scale that merely round-tripped through a float is not
    // an edit (the tuple quantizes to hundredths — the same discipline every other field has).
    FMaterialThermal LeafAgain = Slab;
    LeafAgain.AirCouplingScale = 7.0f + 1.e-4f;
    TestTrue(TEXT("7.0 and 7.0001 are ONE level — a float round-trip is not an authoring edit"),
             Leaf.LevelEquals(LeafAgain));
    TestTrue(TEXT("...equal implies same hash, by construction"),
             Leaf.LevelHash() == LeafAgain.LevelHash());

    // The smallest authored difference the quantizer is meant to keep. Asserted after the
    // preset loop below, where it belongs to the content argument.
    FMaterialThermal Broadleaf = Slab;
    Broadleaf.AirCouplingScale = 4.0f;

    // DECISION 5 — THE SHIPPED TABLE, asserted value by value. `GetThermalPresetProperties`
    // is not a default a scene opts into: `USemanticPaletteAsset_CARLA` and `_Cityscapes` are
    // native-class assets whose `.uasset`s serialise no `Classes` array, so their constructors
    // rebuild through `ApplyThermalPreset` at LOAD and a number typed there reaches every
    // consumer of those palettes, this project's and a consumer project's, with no asset edit and
    // no stage check sampling it. That blast radius is now MEASURED and recorded rather than a
    // reason to withhold the value: `Vegetation` ships 4 (the conservative broadleaf end of the
    // research note's band), which moved S09's `class_id=9` noon level 47.980 -> 31.694 °C and
    // reaches a consumer project at its next pin bump. Every other preset is a flat slab at 1 —
    // `Wood` included, because a trunk's defect is inertia, not coupling.
    //
    // The EXPECTED VALUE IS A TABLE and the WALK IS THE ENUM. Both halves earn their place:
    // a hand-written list of presets is the failure mode the old loop existed to prevent (it
    // says "every preset" and checks the nine someone thought of, so a 4 on `Fabric` stays
    // green), while a single blanket expectation could no longer express a table with two
    // values in it. So the enum drives the walk, the table supplies the expectation, and a
    // preset ADDED without a table entry falls to the `else` and fails by name. `StaticEnum`
    // cannot go stale; the table is the thing a reviewer reads.
    const TMap<EThermalMaterialPreset, float> ExpectedScale = {
        { EThermalMaterialPreset::Vegetation, 4.0f },   // broadleaf, research note §7 row (a)
    };
    const UEnum* PresetEnum = StaticEnum<EThermalMaterialPreset>();
    if (!PresetEnum) { AddError(TEXT("no UEnum for EThermalMaterialPreset")); return false; }
    int32 Checked = 0;
    for (int32 Idx = 0; Idx < PresetEnum->NumEnums(); ++Idx)
    {
        // UHT appends a hidden `_MAX` sentinel to every UENUM; it is not a preset.
        if (PresetEnum->HasMetaData(TEXT("Hidden"), Idx)) { continue; }
        const FString Name = PresetEnum->GetNameStringByIndex(Idx);
        if (Name.EndsWith(TEXT("_MAX"))) { continue; }

        const EThermalMaterialPreset P =
            (EThermalMaterialPreset)PresetEnum->GetValueByIndex(Idx);
        const float* Want = ExpectedScale.Find(P);
        if (Want)
        {
            TestEqual(FString::Printf(
                TEXT("preset '%s' ships the TABLE value %.1f — a default with a recorded "
                     "blast radius (ADR-0029 decision 5)"), *Name, *Want),
                GetThermalPresetProperties(P).AirCouplingScale, *Want, 0.0f);
        }
        else
        {
            TestEqual(FString::Printf(
                TEXT("preset '%s' is not in the table, so it ships the FLAT SLAB: only a "
                     "material with a cited coefficient gets one (ADR-0029 decision 5)"), *Name),
                GetThermalPresetProperties(P).AirCouplingScale, 1.0f, 0.0f);
        }
        ++Checked;
    }
    AddInfo(FString::Printf(TEXT("checked AirCouplingScale on all %d presets against a "
                                 "%d-entry table"), Checked, ExpectedScale.Num()));
    // The rig only means something if it really walked the whole enum — a 1-entry walk would
    // pass this loop and prove nothing.
    TestTrue(FString::Printf(TEXT("PRECONDITION: the enum walk covered every preset (%d, "
                                  "expected >= 20)"), Checked),
             Checked >= 20);
    // ...and the level physics still SEPARATES an authored 4 from an authored 7, which is what
    // makes content able to carry them at all — M1's library's 7 must not pool with the
    // `Vegetation` preset's 4. Set on the material DIRECTLY and not read off a preset: these
    // two assertions are about the tuple, and borrowing the table's numbers would make one
    // test move whenever the other's does.
    TestFalse(TEXT("an authored broadleaf 4 and needle 7 are two levels, preset or no preset"),
              Broadleaf.LevelEquals(Leaf));
    return true;
}

// ----------------------------------------------------------------------------
// 6 — a MESH TYPE level may stand on the ground (decision 4)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAirCouplingTypeGroundTest,
    "RealisticSensors.Thermal.AirCoupling.TypeLevelGround",
    TestFlags)
bool FRSThermalAirCouplingTypeGroundTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // ADR-0028 decision 5 shipped the ground term for the LANDSCAPE key and named mesh levels
    // as the follow-up. ADR-0029 decision 4 says the mechanism was already per-FMaterialThermal
    // and nothing is landscape-only — this is the test that says so out loud, on a TYPE key,
    // which is what M1's dirt `Road` is.
    //
    // A real diurnal day and a real sun arc, so `T_d` is a genuine 24-hour mean far from the
    // frozen hour's surface; without that gap every assertion below would be vacuous.
    UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(Fx.World);
    Profile->AirTemperatureMean_C            = 22.0f;
    Profile->AirTemperatureRange_C           = 12.0f;
    Profile->AirTemperaturePeakHour_h        = 15.0f;
    Profile->ClearSkyTemperature_C           = 8.0f;
    Profile->CloudCover_frac                 = 0.0f;
    Profile->SolarBulkGain_C                 = 40.0f;
    Profile->SolarSurfaceGain_C              = 40.0f;
    Profile->ConvectionCoefficient_W_per_m2K = 10.9f;
    Profile->WindVelocity_m_per_s            = FVector::ZeroVector;
    Subsys->DefaultClimateProfile = Profile;

    AActor* RigActor = Fx.World->SpawnActor<AActor>();
    UThermalObjectComponent* Source = NewObject<UThermalObjectComponent>(RigActor);
    Source->Shape         = EThermalSourceShape::Directional;
    Source->Temperature_C = 5500.0f;
    Source->bSkipDynamics = true;
    RigActor->AddInstanceComponent(Source);
    Source->RegisterComponent();
    URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>(RigActor);
    Driver->bEnabled = true;
    RigActor->AddInstanceComponent(Driver);
    Driver->RegisterComponent();

    Subsys->SetTimeOfDayHours(14.0f);
    Driver->ApplyHour(14.0f);

    // TWO TYPE keys, identical but for P — a dirt road that rests on soil and the same road
    // floating free. The pair is the whole test: an absolute band would encode this fixture's
    // climate, while the DIFFERENCE between two levels in one world is the claim.
    const FThermalLevelKey RoadKey     = RS::Thermal::MakeTypeKey(FName(TEXT("Road")));
    const FThermalLevelKey FloatingKey = RS::Thermal::MakeTypeKey(FName(TEXT("RoadNoGround")));

    FMaterialThermal RoadMat;
    RoadMat.Emissivity               = 0.93f;
    RoadMat.SolarAbsorptivity        = 0.70f;
    RoadMat.SkyViewFactor            = 1.0f;
    RoadMat.ThermalInertia           = EThermalInertia::Slow;
    RoadMat.GroundThermalInertia_tiu = 1000.0f;       // M1's authored value
    FMaterialThermal FloatMat = RoadMat;
    FloatMat.GroundThermalInertia_tiu = 0.0f;

    Subsys->RegisterLevel(RoadKey,     RoadMat,  FVector::ZeroVector);
    Subsys->RegisterLevel(FloatingKey, FloatMat, FVector::ZeroVector);
    Subsys->ColdStartLevels();

    const FThermalLevel* Road  = Subsys->GetLevel(RoadKey);
    const FThermalLevel* Float = Subsys->GetLevel(FloatingKey);
    if (!Road || !Float) { AddError(TEXT("a type level did not register")); return false; }

    const FThermalEqInputs RoadIn  = Subsys->ResolveLevelInputs(RoadKey, *Road);
    const FThermalEqInputs FloatIn = Subsys->ResolveLevelInputs(FloatingKey, *Float);
    FThermalEqDetail RoadDet, FloatDet;
    ComputeEquilibrium_C(RoadIn,  nullptr, &RoadDet);
    ComputeEquilibrium_C(FloatIn, nullptr, &FloatDet);

    AddInfo(FString::Printf(
        TEXT("TYPE 'Road' (P=1000): h_g=%.4f W/m2K T_deep=%.3f C T=%.3f tau=%.1f s dilution=%.5f; "
             "TYPE 'RoadNoGround' (P=0): h_g=%.4f T_deep=%.3f T=%.3f tau=%.1f dilution=%.5f"),
        RoadIn.GroundHWPerM2K, RoadIn.TDeepC, Road->T_C, Road->LastSolvedTau_s,
        Road->LastSolvedSolarDilution,
        FloatIn.GroundHWPerM2K, FloatIn.TDeepC, Float->T_C, Float->LastSolvedTau_s,
        Float->LastSolvedSolarDilution));

    // (a) The RESOLVER gives a mesh key its h_g — nothing is keyed on the Landscape scope.
    TestEqual(TEXT("a TYPE level with P = 1000 resolves the SAME h_g the landscape does"),
              RoadIn.GroundHWPerM2K,
              RS::Thermal::GroundConductance_W_per_m2K(1000.0f), 1.e-4f);
    TestEqual(TEXT("...and its P = 0 twin resolves none"), FloatIn.GroundHWPerM2K, 0.0f, 0.0f);

    // (b) The SEED runs for it: `T_d` is a real 24-hour mean, not the 0 C default.
    TestTrue(TEXT("the mesh level was seeded"), Road->bDeepSeeded);
    TestTrue(FString::Printf(TEXT("its T_deep is a real daily mean, not the 0 C default (%.3f)"),
                             Road->T_deep_C),
             FMath::Abs(Road->T_deep_C) > 1.0f);
    // Both levels carry the state (ADR-0028: maintained for every level, consumed only where
    // P > 0), and they are the same material otherwise, so the two means must agree.
    TestEqual(TEXT("the P = 0 twin keeps the same T_deep — the state is maintained for every "
                   "level, only its CONSUMPTION is conditional"),
              Float->T_deep_C, Road->T_deep_C, 0.2f);

    // (c) τ is DERIVED, not the Slow preset — the second half of ADR-0028 decision 2, on a mesh.
    const float WantTau = RS::Thermal::GroundCapacity_J_per_m2K(1000.0f)
                        / RoadDet.WeightTotalWPerM2K;
    TestEqual(TEXT("the mesh level's tau is the derived C_g/H"), Road->LastSolvedTau_s, WantTau, 5.0f);
    TestTrue(FString::Printf(TEXT("...which is nothing like the Slow preset it replaces "
                                  "(%.0f s vs 14400 s)"), Road->LastSolvedTau_s),
             Road->LastSolvedTau_s < 5000.0f);
    TestEqual(TEXT("its P = 0 twin still steps with the preset"),
              Float->LastSolvedTau_s, FloatMat.GetTauSeconds(), 1.0f);

    // (d) And the level PUBLISHES a dilution below 1, which is what decision 3's pushes
    // consume — the mesh push that ADR-0028 could leave at a literal 1 no longer can.
    TestTrue(FString::Printf(TEXT("the mesh level publishes a real dilution (%.5f < 0.9)"),
                             Road->LastSolvedSolarDilution),
             Road->LastSolvedSolarDilution < 0.9f);
    TestEqual(TEXT("...and it is the one the level's own blend computed"),
              Road->LastSolvedSolarDilution, RoadDet.SolarDilution, 1.e-4f);
    TestEqual(TEXT("the P = 0 twin publishes exactly 1"),
              Float->LastSolvedSolarDilution, 1.0f, 1.e-5f);

    // (e) HOLD UNDER A STEADY-STATE SOLVE (ADR-0028 decision 3), on a mesh key. A solve is a
    // fictitious-time iteration, so `T_d` must come out AT ITS SEED however many iterations
    // the tolerance happened to take — otherwise the answer depends on a numerical knob.
    auto SolveWith = [&](int32 MaxIters, float Tol, float Step) -> TPair<float, float>
    {
        Subsys->ColdStartLevels();
        {
            FThermalLevel* Lv = const_cast<FThermalLevel*>(Subsys->GetLevel(RoadKey));
            check(Lv);
            Lv->T_C      = -20.0f;    // far off, so the solve really iterates
            Lv->T_deep_C = 300.0f;    // absurd, so only the entry re-seed can undo it
        }
        const FThermalSolveReport R = Subsys->SolveSteadyState(MaxIters, Tol, Step);
        const FThermalLevel* Lv = Subsys->GetLevel(RoadKey);
        AddInfo(FString::Printf(TEXT("mesh solve(tol=%.4f, step=%.0f s): iters=%d -> T=%.5f "
                                     "T_deep=%.5f"), Tol, Step, R.Iterations, Lv->T_C, Lv->T_deep_C));
        return TPair<float, float>(Lv->T_C, Lv->T_deep_C);
    };
    const TPair<float, float> Coarse = SolveWith(10000, 0.01f,  600.0f);
    const TPair<float, float> Fine   = SolveWith(60000, 1.e-4f,  30.0f);
    TestEqual(TEXT("a mesh level's steady-state surface is independent of tolerance and step"),
              Fine.Key, Coarse.Key, 0.05f);
    TestEqual(TEXT("...and so is its T_deep, because the solve HOLDS the ground for a mesh key "
                   "exactly as it does for the landscape"),
              Fine.Value, Coarse.Value, 1.e-3f);

    Subsys->ColdStartLevels();
    const float SeedDeep = Subsys->GetLevel(RoadKey)->T_deep_C;
    TestEqual(TEXT("the post-solve T_deep IS the seed (so the entry re-seed ran and nothing "
                   "marched it)"), Coarse.Value, SeedDeep, 1.e-3f);
    TestTrue(FString::Printf(TEXT("PRECONDITION: the 14:00 surface (%.2f C) is far from the "
                                  "24-hour mean (%.2f C), so a drifting T_d would be visible"),
                             Coarse.Key, SeedDeep),
             FMath::Abs(Coarse.Key - SeedDeep) > 5.0f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
