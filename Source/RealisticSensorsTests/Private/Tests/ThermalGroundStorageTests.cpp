// ThermalGroundStorageTests.cpp — the force-restore ground term (RS ADR-0028).
//
// Four PURE tests over `ComputeEquilibrium_C` / `StepLevel_C` / `StepDeep_C` (no world):
// the P = 0 identity, the coefficients against hand arithmetic, unconditional stability,
// and a 3-day march against a no-ground twin. Then four WORLD tests over the registry:
// the seed is HOUR-free, path-free, idempotent and equal to an independently computed
// 24-hour mean; a pinned level holds T while its ground keeps listening and still publishes
// the dilution its pattern needs; a steady-state solve HOLDS T_d so its answer does not
// depend on tolerance or step; and pin -> release seeds the ground before anything reads it.
// Then ADR-0033's two: the preset table over the whole enum, and an authored offset counted
// ONCE on a ground-coupled level (seed, 24 h march, 10-day fixed point, against a P = 0 twin).
//
// Expectations are RECOMPUTED here from the same h_c / h_r the pure function forms, never
// pasted from the research note — the note's §7.5 table uses round h_c = 10.9 / h_r = 5.9,
// and ours are whatever `4·eps·sigma·T_m^3` gives at the linearisation point. The note's
// row is logged beside each number as a cross-check on the SHAPE, with a band wide enough
// that only a gross error trips it. Ref:
// ADR-0028's appendix §7.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/ThermalEnvironment.h"
#include "Control/RsSunDriverComponent.h"   // the pure ElevationDegAtHour arc the seed samples
#include "Control/ThermalObjectComponent.h"   // the directional SOURCE the level's own solar term reads
#include "GameFramework/Actor.h"
#include "Thermal/ThermalLevelKeys.h"   // MakeActorOverrideKey — the non-flat key
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"   // ADR-0033: GetThermalPresetProperties
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The research note's §7.5 scenario as inputs: open flat ground under a clear sky.
     *  `HcNaturalWPerM2K` is the note's 10.9 so the H below is comparable with its table;
     *  h_r is NOT forced to the note's 5.9 — the pure function forms its own, and that is
     *  the number every expectation here is built from. */
    FThermalEqInputs MakeGround(float TSelfC, float AirC, float TDeepC, float GroundP_tiu)
    {
        FThermalEqInputs In;
        In.TSelfC           = TSelfC;
        In.AirC             = AirC;
        In.SkyC             = 8.0f;
        In.FSky             = 1.0f;      // open flat ground sees the whole sky
        In.Eps              = 0.95f;
        In.HcNaturalWPerM2K = 10.9f;
        In.GroundHWPerM2K   = RS::Thermal::GroundConductance_W_per_m2K(GroundP_tiu);
        In.TDeepC           = TDeepC;
        return In;
    }

    /** h_c and h_r exactly as `ComputeEquilibrium_C` forms them — the ONE place this file
     *  re-derives the function's internals, so every expectation below is built from the
     *  same two numbers the answer was. */
    void CoefficientsOf(const FThermalEqInputs& In, float& OutHc, float& OutHr)
    {
        constexpr float SigmaSB = 5.670374419e-8f;
        constexpr float TC2K    = 273.15f;
        const float T_m_K = 0.5f * ((In.TSelfC + TC2K) + (In.AirC + TC2K));
        OutHc = In.HcNaturalWPerM2K
              + GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 * FMath::Pow(In.VRelMps, 0.8f);
        OutHr = 4.0f * FMath::Clamp(In.Eps, 0.0f, 1.0f) * SigmaSB * T_m_K * T_m_K * T_m_K;
    }

    /** T_eq by hand from the blend the ADR specifies:
     *      (h_c·T_air + h_r·(F·T_sky + (1−F)·T_air) + W_env·ΔSolar + h_g·T_d) / (W_env + h_g)
     *  Written out rather than factored so a reader can see the ground enter as ONE more
     *  weighted term and nothing else move. */
    float ExpectedTEq(const FThermalEqInputs& In)
    {
        float Hc = 0.0f, Hr = 0.0f;
        CoefficientsOf(In, Hc, Hr);
        const float WEnv = Hc + Hr;
        const float HG   = FMath::Max(In.GroundHWPerM2K, 0.0f);
        const float Num  = Hc * In.AirC
                         + Hr * (In.FSky * In.SkyC + (1.0f - In.FSky) * In.AirC)
                         + WEnv * In.DeltaSolarC
                         + HG * In.TDeepC;
        return Num / (WEnv + HG);
    }

    // ---- the synthetic clear day the march test integrates (note §7.6's shape) ----
    float MarchAir_C(float Hour)   { return 22.2f + 4.1f * FMath::Sin(2.0f * PI * (Hour - 9.0f) / 24.0f); }
    float MarchSolar_C(float Hour)
    {
        // A ΔT, not a flux: `DeltaSolarC` is already a temperature by the time the blend
        // sees it (the resolver folds gain·α·m·atm). Zero from dusk to dawn.
        const float S = FMath::Sin(PI * (Hour - 6.0f) / 12.0f);
        return 40.0f * FMath::Max(0.0f, S);
    }

    /** The 24-hour NO-GROUND mean, exactly as `SeedDeepTemperature` computes it: each
     *  hourly sample iterated to its own fixed point, then meaned. Mirrored here (not
     *  called) because these four tests are PURE — no world, no registry. */
    float SeedDeepPure()
    {
        double Sum = 0.0;
        for (int32 Hour = 0; Hour < 24; ++Hour)
        {
            const float H = (float)Hour;
            float T = MarchAir_C(H);
            for (int32 Pass = 0; Pass < 8; ++Pass)
            {
                FThermalEqInputs In = MakeGround(T, MarchAir_C(H), 0.0f, /*P*/ 0.0f);
                In.DeltaSolarC = MarchSolar_C(H);
                const float Next = ComputeEquilibrium_C(In);
                const bool bDone = FMath::Abs(Next - T) < 1.0e-3f;
                T = Next;
                if (bDone) { break; }
            }
            Sum += (double)T;
        }
        return (float)(Sum / 24.0);
    }

    /**
     * The diurnal fixture the two world tests share: a real air curve, a real sun ARC (the
     * driver, which is what the seed samples) AND a real directional SOURCE (the thermal
     * component, which is what `GetSolarAtmosphericFactor` reads for the LEVEL's own solar
     * term). Both, on ONE actor, because that is the shipped rig — the driver aims the
     * component. A first cut of these tests spawned only the driver: the seed then sampled a
     * sunlit day while every level solved to its NO-SUN equilibrium, which is a rig in which
     * the two halves disagree and the frozen-hour surface sits a few degrees from the daily
     * mean instead of 20 (measured: 22.65 C at 14:00 where ~49 was owed).
     */
    struct FDiurnalRig
    {
        URsSunDriverComponent*   Driver = nullptr;
        UThermalObjectComponent* Source = nullptr;
    };

    FDiurnalRig BuildDiurnalRig(UWorld* World, UThermalWorldSubsystem& Subsys)
    {
        UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(World);
        Profile->AirTemperatureMean_C            = 22.0f;
        Profile->AirTemperatureRange_C           = 12.0f;
        Profile->AirTemperaturePeakHour_h        = 15.0f;
        Profile->ClearSkyTemperature_C           = 8.0f;
        Profile->CloudCover_frac                 = 0.0f;   // no lerp toward air
        Profile->SolarBulkGain_C                 = 40.0f;
        Profile->SolarSurfaceGain_C              = 40.0f;
        Profile->ConvectionCoefficient_W_per_m2K = 10.9f;
        Profile->WindVelocity_m_per_s            = FVector::ZeroVector;
        Subsys.DefaultClimateProfile = Profile;

        FDiurnalRig Rig;
        AActor* RigActor = World->SpawnActor<AActor>();

        // The SOURCE first: `CollectDrivenComponents` picks up every directional thermal
        // component under the owner, so ApplyHour aims this one exactly as it does in a map.
        Rig.Source = NewObject<UThermalObjectComponent>(RigActor);
        Rig.Source->Shape         = EThermalSourceShape::Directional;
        Rig.Source->Temperature_C = 5500.0f;
        Rig.Source->bSkipDynamics = true;
        RigActor->AddInstanceComponent(Rig.Source);
        Rig.Source->RegisterComponent();

        Rig.Driver = NewObject<URsSunDriverComponent>(RigActor);
        Rig.Driver->bEnabled = true;
        RigActor->AddInstanceComponent(Rig.Driver);
        Rig.Driver->RegisterComponent();
        return Rig;
    }

    /** Spawn a sphere. Mobility MUST be Movable BEFORE SetStaticMesh: a spawned
     *  AStaticMeshActor's component is Static and refuses a runtime mesh assignment, which
     *  would silently leave the key on the no-geometry FLAT fallback — the exact condition
     *  that makes the hour-free assertion below unable to fail. */
    AStaticMeshActor* SpawnSphere(UWorld* World, const FVector& Location)
    {
        UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
        if (!Mesh) { return nullptr; }
        AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(Location, FRotator::ZeroRotator);
        if (!Actor) { return nullptr; }
        UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        return (SMC->GetStaticMesh() == Mesh) ? Actor : nullptr;
    }

    /** Move the clock AND the sun together. In a map the driver's `OnTimeOfDayChanged`
     *  binding does this; a transient test world runs no BeginPlay, so the two halves are
     *  stepped explicitly rather than left to disagree. */
    void SetHourWithSun(UThermalWorldSubsystem& Subsys, const FDiurnalRig& Rig, float Hour)
    {
        Subsys.SetTimeOfDayHours(Hour);
        if (Rig.Driver) { Rig.Driver->ApplyHour(Hour); }
    }

    struct FMarchResult
    {
        float AmplitudeC = 0.0f;   // max − min over the final day
        float MeanC      = 0.0f;
        float At05C      = 0.0f;
        float At14C      = 0.0f;
        float TauUsed_s  = 0.0f;
        float DeepSeedC  = 0.0f;   // what SeedDeepPure gave at t = 0
        float DeepMeanFinalDayC = 0.0f;   // where T_d sat over the last day
    };

    /**
     * Integrate `Days` of the synthetic day at `Dt_s`, in the ADR's order: T_d frozen while
     * T steps, then T_d restored toward the NEW T. Statistics are over the FINAL day only.
     *
     * `TauOverride_s > 0` forces both arms onto one τ — which is how the ground TERM is
     * separated from the τ REPLACEMENT that decision 2 makes at the same time.
     */
    FMarchResult RunMarch(float GroundP_tiu, float PresetTau_s, float TauOverride_s,
                          int32 Days, float Dt_s)
    {
        const float TDeepSeed = SeedDeepPure();
        float TDeep = TDeepSeed;

        // Start at the fixed point WITH the ground term at the seeded T_d — the same seed
        // `SeedLevelAtEquilibrium` performs, so day 1 does not begin with a transient the
        // statistics would have to outrun.
        float T = MarchAir_C(0.0f);
        for (int32 Pass = 0; Pass < 8; ++Pass)
        {
            FThermalEqInputs In = MakeGround(T, MarchAir_C(0.0f), TDeep, GroundP_tiu);
            In.DeltaSolarC = MarchSolar_C(0.0f);
            const float Next = ComputeEquilibrium_C(In);
            const bool bDone = FMath::Abs(Next - T) < 1.0e-3f;
            T = Next;
            if (bDone) { break; }
        }

        FMarchResult R;
        R.DeepSeedC  = TDeepSeed;
        R.AmplitudeC = 0.0f;
        float MinT = TNumericLimits<float>::Max();
        float MaxT = -TNumericLimits<float>::Max();
        double Sum = 0.0;
        double DeepSum = 0.0;
        int32 NInFinalDay = 0;

        const int32 Steps = FMath::RoundToInt((float)Days * 86400.0f / Dt_s);
        for (int32 i = 0; i < Steps; ++i)
        {
            const float Elapsed = (float)i * Dt_s;
            const float Hour    = FMath::Fmod(Elapsed / 3600.0f, 24.0f);
            const float Air     = MarchAir_C(Hour);

            FThermalEqInputs In = MakeGround(T, Air, TDeep, GroundP_tiu);
            In.DeltaSolarC = MarchSolar_C(Hour);

            float TauScale = 1.0f;
            FThermalEqDetail Detail;
            const float TEq = ComputeEquilibrium_C(In, &TauScale, &Detail);

            const float Tau = (TauOverride_s > 0.0f)
                ? TauOverride_s
                : RS::Thermal::LevelTau_s(GroundP_tiu, PresetTau_s, TauScale,
                                          Detail.WeightTotalWPerM2K);
            R.TauUsed_s = Tau;

            T     = StepLevel_C(T, TEq, Tau, /*TauScale*/ 1.0f, Dt_s);
            TDeep = RS::Thermal::StepDeep_C(TDeep, T, Dt_s);

            if (Elapsed >= (float)(Days - 1) * 86400.0f)
            {
                MinT = FMath::Min(MinT, T);
                MaxT = FMath::Max(MaxT, T);
                Sum += (double)T;
                DeepSum += (double)TDeep;
                ++NInFinalDay;
                if (FMath::IsNearlyEqual(Hour, 5.0f, 0.05f))  { R.At05C = T; }
                if (FMath::IsNearlyEqual(Hour, 14.0f, 0.05f)) { R.At14C = T; }
            }
        }
        R.AmplitudeC = MaxT - MinT;
        R.MeanC      = (NInFinalDay > 0) ? (float)(Sum / (double)NInFinalDay) : 0.0f;
        R.DeepMeanFinalDayC = (NInFinalDay > 0) ? (float)(DeepSum / (double)NInFinalDay) : 0.0f;
        return R;
    }
}

// ----------------------------------------------------------------------------
// 1 — P = 0 is the pre-ADR model, EXACTLY
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundIdentityTest,
    "RealisticSensors.Thermal.Ground.IdentityAtZeroP",
    TestFlags)
bool FRSThermalGroundIdentityTest::RunTest(const FString& Parameters)
{
    // The claim ADR-0028 decision 1 makes, and the reason ThermalEquilibriumGoldenTests.cpp
    // is untouched by this ADR: with no ground beneath the key, the two extra inputs cannot
    // move the answer BY ANY AMOUNT — not "within a tolerance". Asserted bit-for-bit.
    const float TDeeps[] = { -40.0f, 0.0f, 22.0f, 300.0f };
    for (float TDeep : TDeeps)
    {
        FThermalEqInputs Bare = MakeGround(/*TSelf*/ 19.0f, /*Air*/ 26.35f, /*TDeep*/ 0.0f, /*P*/ 0.0f);
        Bare.DeltaSolarC = 12.0f;
        FThermalEqInputs WithDeep = Bare;
        WithDeep.TDeepC = TDeep;        // ...but h_g stays 0

        float TauA = -1.0f, TauB = -1.0f;
        FThermalEqDetail DetA, DetB;
        const float A = ComputeEquilibrium_C(Bare,     &TauA, &DetA);
        const float B = ComputeEquilibrium_C(WithDeep, &TauB, &DetB);

        TestTrue(FString::Printf(
            TEXT("h_g = 0 ignores T_deep entirely (T_d = %.1f C): %.9f == %.9f, bit-for-bit"),
            TDeep, A, B), A == B);
        TestTrue(TEXT("...and the tau scale with it"), TauA == TauB);

        // The blend's dilution is exactly 1 with no extra weight, so the REALISED solar rise
        // IS the resolver's delta_solar — the pre-ADR identity every referee reads.
        TestEqual(TEXT("dilution is exactly 1 with no ground and no coupled source"),
                  DetB.SolarDilution, 1.0f, 1.e-6f);
        TestEqual(TEXT("...so solar_rise_c == delta_solar_c"),
                  DetB.SolarRiseC, Bare.DeltaSolarC, 1.e-4f);
    }

    // And P = 0 really does produce h_g = 0 / C_g = 0 (the helpers, not just this call site).
    TestEqual(TEXT("GroundConductance(0) == 0"),
              RS::Thermal::GroundConductance_W_per_m2K(0.0f), 0.0f, 0.0f);
    TestEqual(TEXT("GroundCapacity(0) == 0"),
              RS::Thermal::GroundCapacity_J_per_m2K(0.0f), 0.0f, 0.0f);
    // A tau helper at P = 0 must hand back the preset TIMES the scale, untouched — the one
    // place a "derived tau" could silently capture a level that has no ground.
    TestEqual(TEXT("LevelTau_s at P = 0 is preset * TauScale, untouched"),
              RS::Thermal::LevelTau_s(0.0f, 14400.0f, 0.5f, /*H*/ 22.8f), 7200.0f, 1.e-3f);
    return true;
}

// ----------------------------------------------------------------------------
// 2 — the coefficients, and T_eq, against hand arithmetic
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundCoefficientsTest,
    "RealisticSensors.Thermal.Ground.Coefficients",
    TestFlags)
bool FRSThermalGroundCoefficientsTest::RunTest(const FString& Parameters)
{
    // h_g = P·sqrt(omega/2) = 6.030e-3·P and C_g = P/sqrt(2·omega) = 82.92·P (note §7.2).
    // Asserted per tiu, so the constant is fenced independently of any scenario.
    TestEqual(TEXT("h_g per tiu is 6.030e-3 (note section 7.2)"),
              RS::Thermal::GroundConductance_W_per_m2K(1.0f), 6.0300e-3f, 1.e-7f);
    TestEqual(TEXT("C_g per tiu is 82.92 J/m2K (note section 7.2)"),
              RS::Thermal::GroundCapacity_J_per_m2K(1.0f), 82.9185f, 1.e-2f);
    TestEqual(TEXT("h_g at P = 1000 is 6.03 W/m2K (the note's table row)"),
              RS::Thermal::GroundConductance_W_per_m2K(1000.0f), 6.030f, 1.e-3f);
    TestEqual(TEXT("C_g at P = 1000 is 82.9 kJ/m2K (the note's table row)"),
              RS::Thermal::GroundCapacity_J_per_m2K(1000.0f), 82918.5f, 5.0f);

    // The note's DAY row: air 26.35, T_sky 8, no solar, T_d 22. Its table reads T_eq 19.91
    // with no ground and 20.46 at P = 1000 — against ITS round h_c 10.9 / h_r 5.9. Ours
    // differ (h_r is formed from the linearisation point), so the assertion is against the
    // hand blend recomputed from OUR two coefficients, and the note's number is only logged.
    {
        FThermalEqInputs NoGround = MakeGround(/*TSelf*/ 19.91f, /*Air*/ 26.35f, /*T_d*/ 22.0f, 0.0f);
        FThermalEqInputs Ground   = MakeGround(/*TSelf*/ 19.91f, /*Air*/ 26.35f, /*T_d*/ 22.0f, 1000.0f);

        float Hc = 0.0f, Hr = 0.0f;
        CoefficientsOf(Ground, Hc, Hr);
        const float HG = RS::Thermal::GroundConductance_W_per_m2K(1000.0f);
        const float H  = Hc + Hr + HG;

        float TauScale = 1.0f;
        FThermalEqDetail Detail;
        const float GotNone   = ComputeEquilibrium_C(NoGround);
        const float GotGround = ComputeEquilibrium_C(Ground, &TauScale, &Detail);

        AddInfo(FString::Printf(
            TEXT("day row: h_c=%.3f h_r=%.3f h_g=%.3f => H=%.3f (note: 10.9 / 5.9 / 6.03 => 22.83); "
                 "T_eq none=%.3f ground=%.3f (note: 19.91 / 20.46)"),
            Hc, Hr, HG, H, GotNone, GotGround));

        TestEqual(TEXT("T_eq with the ground weight == the hand blend over OUR coefficients"),
                  GotGround, ExpectedTEq(Ground), 1.e-3f);
        TestEqual(TEXT("H is reported as h_c + h_r + h_g"),
                  Detail.WeightTotalWPerM2K, H, 1.e-3f);
        // The SHAPE check against the note: the ground pulls a sub-air surface UP, and by a
        // small amount at these numbers because T_d (22) is itself below air (26.35). A band
        // wide enough that only a gross error (a sign, a factor, a missing weight) trips it.
        TestTrue(FString::Printf(
            TEXT("the ground raises the no-solar day equilibrium by +0.2..+1.5 C (note: +0.55): "
                 "%+.3f"), GotGround - GotNone),
            (GotGround - GotNone) > 0.2f && (GotGround - GotNone) < 1.5f);

        // tau = C_g/H, and NOT the preset. The note's row is 3632 s at its H of 22.83.
        const float Tau = RS::Thermal::LevelTau_s(1000.0f, /*preset*/ 14400.0f, TauScale, H);
        AddInfo(FString::Printf(TEXT("tau = C_g/H = %.1f/%.3f = %.1f s (%.1f min); note: 3632 s at H 22.83"),
                                RS::Thermal::GroundCapacity_J_per_m2K(1000.0f), H, Tau, Tau / 60.0f));
        TestEqual(TEXT("tau is the DERIVED C_g/H"),
                  Tau, RS::Thermal::GroundCapacity_J_per_m2K(1000.0f) / H, 1.e-2f);
        TestTrue(FString::Printf(TEXT("...which is nothing like the Slow preset it replaces "
                                      "(%.0f s vs 14400 s)"), Tau),
                 Tau < 5000.0f);
        TestTrue(FString::Printf(TEXT("...and within 5%% of the note's 3632 s: %.1f"), Tau),
                 FMath::Abs(Tau - 3632.0f) < 182.0f);
    }

    // The DILUTION, which is the whole of decision 6: a solar input arrives worth W_env/H.
    {
        FThermalEqInputs Ground = MakeGround(/*TSelf*/ 30.0f, /*Air*/ 26.35f, /*T_d*/ 22.0f, 1000.0f);
        Ground.DeltaSolarC = 30.0f;

        float Hc = 0.0f, Hr = 0.0f;
        CoefficientsOf(Ground, Hc, Hr);
        const float WEnv = Hc + Hr;
        const float HG   = RS::Thermal::GroundConductance_W_per_m2K(1000.0f);

        FThermalEqDetail Detail;
        const float Got = ComputeEquilibrium_C(Ground, nullptr, &Detail);
        TestEqual(TEXT("the dilution is W_env / (W_env + h_g)"),
                  Detail.SolarDilution, WEnv / (WEnv + HG), 1.e-5f);
        TestEqual(TEXT("the realised solar rise is delta_solar times that"),
                  Detail.SolarRiseC, 30.0f * (WEnv / (WEnv + HG)), 1.e-3f);
        TestTrue(FString::Printf(TEXT("...which is a REAL shrink at P = 1000: %.4f of the input "
                                      "(%.3f of 30.0 C)"), Detail.SolarDilution, Detail.SolarRiseC),
                 Detail.SolarDilution < 0.78f && Detail.SolarDilution > 0.68f);
        TestEqual(TEXT("and T_eq matches the hand blend with that solar term in it"),
                  Got, ExpectedTEq(Ground), 1.e-3f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 3 — unconditionally stable: 1 s, 300 s, one whole day, same scheme
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundStabilityTest,
    "RealisticSensors.Thermal.Ground.Stability",
    TestFlags)
bool FRSThermalGroundStabilityTest::RunTest(const FString& Parameters)
{
    // The claim (ADR-0028 decision 3 / note §7.4): BOTH updates are exponential, so each is
    // a contraction for any dt > 0 and the split scheme needs no step-size rule. The test is
    // that no step, however large, overshoots its target — explicit Euler would fail the
    // 86400 s case spectacularly, which is exactly why the form is not Euler.
    const float Dts[] = { 1.0f, 300.0f, 86400.0f };
    for (float Dt : Dts)
    {
        // Start far from equilibrium in BOTH directions, so an overshoot cannot hide behind
        // a sign.
        const float Starts[] = { -30.0f, 80.0f };
        for (float T0 : Starts)
        {
            float T     = T0;
            float TDeep = 22.0f;
            const float TDeep0 = TDeep;

            FThermalEqInputs In = MakeGround(T, /*Air*/ 26.35f, TDeep, 1000.0f);
            In.DeltaSolarC = 12.0f;

            float TauScale = 1.0f;
            FThermalEqDetail Detail;
            const float TEq = ComputeEquilibrium_C(In, &TauScale, &Detail);
            const float Tau = RS::Thermal::LevelTau_s(1000.0f, 14400.0f, TauScale,
                                                      Detail.WeightTotalWPerM2K);

            T     = StepLevel_C(T, TEq, Tau, 1.0f, Dt);
            TDeep = RS::Thermal::StepDeep_C(TDeep, T, Dt);

            // No overshoot: T lands in [min(T0, T_eq), max(T0, T_eq)], closed.
            const float Lo = FMath::Min(T0, TEq);
            const float Hi = FMath::Max(T0, TEq);
            TestTrue(FString::Printf(
                TEXT("dt=%.0f s from %.1f C: T lands inside [%.4f, %.4f] (got %.4f) — no overshoot"),
                Dt, T0, Lo, Hi, T),
                T >= Lo - 1.e-3f && T <= Hi + 1.e-3f);
            TestTrue(FString::Printf(TEXT("dt=%.0f s from %.1f C: T is finite"), Dt, T0),
                     FMath::IsFinite(T));

            // T_d lands between where it started and the new T, for the same reason.
            const float DLo = FMath::Min(TDeep0, T);
            const float DHi = FMath::Max(TDeep0, T);
            TestTrue(FString::Printf(
                TEXT("dt=%.0f s from %.1f C: T_deep lands inside [%.4f, %.4f] (got %.4f)"),
                Dt, T0, DLo, DHi, TDeep),
                TDeep >= DLo - 1.e-3f && TDeep <= DHi + 1.e-3f);
        }
    }

    // A whole DAY of restore moves T_d almost all the way to T (1 − e⁻¹ = 0.632 at exactly
    // tau_d), which is the number that says tau_d really is 86400 s and not a typo.
    {
        const float Moved = RS::Thermal::StepDeep_C(/*T_d*/ 10.0f, /*T*/ 30.0f,
                                                    RS::Thermal::DeepRestoreTau_s);
        TestEqual(TEXT("one tau_d of restore closes 63.2 % of the T_d gap"),
                  (Moved - 10.0f) / 20.0f, 0.6321206f, 1.e-4f);
        TestEqual(TEXT("dt = 0 moves T_deep not at all"),
                  RS::Thermal::StepDeep_C(10.0f, 30.0f, 0.0f), 10.0f, 1.e-6f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 4 — a 3-day march: what the ground term does, and what REPLACING tau does
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundDiurnalMarchTest,
    "RealisticSensors.Thermal.Ground.DiurnalMarch",
    TestFlags)
bool FRSThermalGroundDiurnalMarchTest::RunTest(const FString& Parameters)
{
    constexpr float Dt_s        = 300.0f;   // the spin-up's own step
    constexpr int32 Days        = 3;
    constexpr float SlowPreset  = 14400.0f; // the landscape's authored inertia preset

    const FMarchResult Ground = RunMarch(/*P*/ 1000.0f, SlowPreset, /*TauOverride*/ 0.0f, Days, Dt_s);

    // ---- (a) THE GROUND TERM, at the SAME tau ------------------------------------------
    // ADR-0028 changes two things at once (decision 1 adds h_g, decision 2 replaces tau), and
    // they pull in OPPOSITE directions on the amplitude. This arm holds tau fixed at the
    // derived value so the assertions are about the TERM alone — which is the comparison the
    // research note's §7.6 table makes, and the only one in which "smaller swing" is a
    // property of force-restore rather than of a tuning choice.
    const FMarchResult NoGroundSameTau =
        RunMarch(/*P*/ 0.0f, SlowPreset, /*TauOverride*/ Ground.TauUsed_s, Days, Dt_s);

    AddInfo(FString::Printf(
        TEXT("equal-tau (%.0f s): no-ground amp=%.3f mean=%.3f T@05=%.3f T@14=%.3f | "
             "ground amp=%.3f mean=%.3f T@05=%.3f T@14=%.3f"),
        Ground.TauUsed_s,
        NoGroundSameTau.AmplitudeC, NoGroundSameTau.MeanC, NoGroundSameTau.At05C, NoGroundSameTau.At14C,
        Ground.AmplitudeC, Ground.MeanC, Ground.At05C, Ground.At14C));

    TestTrue(FString::Printf(
        TEXT("the ground term COMPRESSES the diurnal swing: %.3f C vs %.3f C (< 85 %% of it)"),
        Ground.AmplitudeC, NoGroundSameTau.AmplitudeC),
        Ground.AmplitudeC < 0.85f * NoGroundSameTau.AmplitudeC);

    TestTrue(FString::Printf(
        TEXT("...and the pre-dawn hour is WARMER for it: 05:00 %.3f C vs %.3f C (>= 2 C up) — "
             "the M1 B2 symptom, open ground colder than a parked car at dawn"),
        Ground.At05C, NoGroundSameTau.At05C),
        (Ground.At05C - NoGroundSameTau.At05C) >= 2.0f);

    // THE INVARIANT that says this is STORAGE and not a heat source: T_d converges to the
    // running daily mean of T, so the daily-mean ground flux is zero and the mean cannot
    // move (note §7.3). A term that moved it would be adding energy over a whole day.
    TestTrue(FString::Printf(
        TEXT("the daily MEAN is unmoved (|%.4f - %.4f| = %.4f C < 0.25) — the ground stores "
             "heat, it does not make it (note section 7.3)"),
        Ground.MeanC, NoGroundSameTau.MeanC, FMath::Abs(Ground.MeanC - NoGroundSameTau.MeanC)),
        FMath::Abs(Ground.MeanC - NoGroundSameTau.MeanC) < 0.25f);

    // ---- (b) THE WHOLE CHANGE, as a landscape actually experiences it -------------------
    // The real before/after is the Slow PRESET against the derived tau, and it does NOT
    // simply cool the day: the derived tau is ~4x shorter, so the surface tracks its (now
    // diluted) equilibrium far more closely and a RUNNING clock reads HOTTER at 14:00 than
    // the heavily-damped preset did. Recorded as a measurement, not asserted as a direction,
    // because it is a property of these synthetic forcings. What every STAGE sees is the
    // cold-start column below instead — they freeze the clock, so tau never enters.
    const FMarchResult NoGroundPreset =
        RunMarch(/*P*/ 0.0f, SlowPreset, /*TauOverride*/ 0.0f, Days, Dt_s);
    AddInfo(FString::Printf(
        TEXT("preset-tau twin (%.0f s, the pre-ADR landscape): amp=%.3f mean=%.3f T@05=%.3f "
             "T@14=%.3f | ground (tau %.0f s): amp=%.3f T@05=%.3f T@14=%.3f => a running "
             "clock reads %+.3f C at 14:00 and %+.3f C at 05:00"),
        SlowPreset, NoGroundPreset.AmplitudeC, NoGroundPreset.MeanC,
        NoGroundPreset.At05C, NoGroundPreset.At14C, Ground.TauUsed_s,
        Ground.AmplitudeC, Ground.At05C, Ground.At14C,
        Ground.At14C - NoGroundPreset.At14C, Ground.At05C - NoGroundPreset.At05C));
    TestTrue(TEXT("the pre-dawn hour is warmer against the preset twin too — the one direction "
                  "that holds either way"),
             Ground.At05C > NoGroundPreset.At05C);

    // THE SEED IS LOAD-BEARING, and the three assertions above do not say so: a seed that was
    // uniformly wrong would shift both arms and leave amplitude, the 05:00 gap and the mean
    // difference intact. `T_d` converges to the running daily mean of `T`, so after three days
    // it must have come back to the seed it started at — which is only true if the seed WAS
    // that mean. A seed taken at one hour's equilibrium (the pre-review implementation, and
    // the natural shortcut) fails this by several degrees.
    AddInfo(FString::Printf(TEXT("seed T_deep=%.4f vs day-3 T_deep mean=%.4f (drift %+.4f)"),
                            Ground.DeepSeedC, Ground.DeepMeanFinalDayC,
                            Ground.DeepMeanFinalDayC - Ground.DeepSeedC));
    TestEqual(TEXT("after 3 days T_deep has returned to its SEED — the seed really is the "
                   "running daily mean the restore equation converges to (note section 7.3)"),
              Ground.DeepMeanFinalDayC, Ground.DeepSeedC, 0.6f);

    // ---- (c) THE COLD START, which is what every stage and every M1 frame captures -------
    // A frozen clock never steps, so tau is irrelevant and the level IS its equilibrium. Here
    // the direction is unambiguous and is what ADR-0028's Consequences promises.
    auto ColdStart = [](float Hour, float P) -> float
    {
        const float TDeep = (P > 0.0f) ? SeedDeepPure() : 0.0f;
        float T = MarchAir_C(Hour);
        for (int32 Pass = 0; Pass < 8; ++Pass)
        {
            FThermalEqInputs In = MakeGround(T, MarchAir_C(Hour), TDeep, P);
            In.DeltaSolarC = MarchSolar_C(Hour);
            const float Next = ComputeEquilibrium_C(In);
            const bool bDone = FMath::Abs(Next - T) < 1.0e-3f;
            T = Next;
            if (bDone) { break; }
        }
        return T;
    };
    const float Noon0 = ColdStart(14.0f, 0.0f), Noon1 = ColdStart(14.0f, 1000.0f);
    const float Dawn0 = ColdStart(5.0f,  0.0f), Dawn1 = ColdStart(5.0f,  1000.0f);
    AddInfo(FString::Printf(TEXT("cold start: 14:00 %.3f -> %.3f (%+.3f); 05:00 %.3f -> %.3f (%+.3f)"),
                            Noon0, Noon1, Noon1 - Noon0, Dawn0, Dawn1, Dawn1 - Dawn0));
    TestTrue(FString::Printf(TEXT("a cold-started AFTERNOON is COOLER with ground: %.3f -> %.3f"),
                             Noon0, Noon1), Noon1 < Noon0 - 1.0f);
    TestTrue(FString::Printf(TEXT("a cold-started PRE-DAWN is WARMER with ground: %.3f -> %.3f"),
                             Dawn0, Dawn1), Dawn1 > Dawn0 + 1.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 5 — the seed: HOUR-FREE, path-free, idempotent, and equal to an independently
//     computed 24-hour mean (world)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundSeedPathFreeTest,
    "RealisticSensors.Thermal.Ground.SeedIsPathFree",
    TestFlags)
bool FRSThermalGroundSeedPathFreeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // A REAL DIURNAL WORLD. The first cut of this test ran on the bare FThermalEnvironment
    // defaults with no sun: the air curve was FLAT and every one of the 24 samples was the
    // same number, so "the seed is hour-free" was true of any implementation — including the
    // one that divided by sin(elev_now), which is the defect this test now exists to catch.
    // With a flat day there is nothing for an hour to change (mind: a check only ever seen
    // green is an assertion).
    // A REAL SUN ARC, at the driver's defaults (70 deg max, 06:00-18:00). `FindSunDriver`
    // takes the first ENABLED driver; nothing has to tick or bind for `ElevationDegAtHour`
    // to answer, because it is pure.
    const FDiurnalRig Rig = BuildDiurnalRig(Fx.World, *Subsys);
    URsSunDriverComponent* Driver = Rig.Driver;
    if (Subsys->FindSunDriver() != Driver)
    {
        AddError(TEXT("the subsystem did not find the sun driver — the seed would sample a "
                      "day with no sun and every assertion below would be vacuous"));
        return false;
    }

    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Landscape;

    FMaterialThermal Mat;
    Mat.Emissivity               = 0.95f;
    Mat.SolarAbsorptivity        = 0.8f;
    Mat.SkyViewFactor            = 1.0f;
    Mat.ThermalInertia           = EThermalInertia::Slow;
    Mat.GroundThermalInertia_tiu = 1000.0f;
    Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);

    auto SeedNow = [&](float AtHour, float TStart, float TDeepStart, bool bMarchFirst)
        -> TPair<float, float>
    {
        SetHourWithSun(*Subsys, Rig, AtHour);
        FThermalLevel* L = const_cast<FThermalLevel*>(Subsys->GetLevel(Key));
        check(L);
        L->T_C         = TStart;
        L->T_deep_C    = TDeepStart;
        L->bDeepSeeded = true;              // pretend a history already seeded it
        L->LastThermalSeconds = 0.0;
        if (bMarchFirst)
        {
            // Reach this arm's state by a REAL path rather than by assignment.
            Subsys->AdvanceLevels(3600.0);
        }
        // `ColdStartLevels`, not a hand-armed sentinel on ONE level: the sphere key below has
        // to be re-seeded at every hour too, and arming only the landscape left it seeded once
        // at the first hour and identical at every later one — trivially "hour-free", which is
        // how the reverted-scaling probe stayed GREEN through two attempts at this test.
        Subsys->ColdStartLevels();
        return TPair<float, float>(L->T_C, L->T_deep_C);
    };

    // ---- (a) HOUR-FREE. The headline claim of decision 4 and the one the first cut broke:
    // it scaled all 24 samples by the key's CURRENT `m / sin(elev_now)`, so a cold start just
    // after sunrise (06:02, sin = 0.011) multiplied the whole seed by ~3 against a relief mean,
    // and a sphere by ~24. `T_d` is a DAILY MEAN; a daily mean that depends on the hour you
    // asked for it is not one.
    // A SECOND, NON-FLAT KEY — and this one is what can actually catch the defect. The
    // landscape key in a world with no ALandscape falls back to the FLAT `m = sin(elev)`, so
    // the broken scaling `m / sin(elev_now)` is exactly 1 there and reverting the fix changes
    // nothing (measured: the probe was green until this sphere existed). A SPHERE's measured
    // `m` is 0.25 at every sun, so the ratio is `0.25 / sin(elev_now)` — ~1.4 at noon and ~23
    // just after sunrise. Registered with a ground term because the SEED is a property of
    // every level, not only of the ones that consume it.
    AStaticMeshActor* Sphere = SpawnSphere(Fx.World, FVector::ZeroVector);
    if (!Sphere) { AddError(TEXT("could not spawn the sphere — the hour-free assertion would "
                                 "run only on a flat key and could not fail")); return false; }
    const FThermalLevelKey SphereKey = RS::Thermal::MakeActorOverrideKey(Sphere);
    Subsys->RegisterLevel(SphereKey, Mat, Sphere->GetActorLocation());

    const float Hours[] = { 3.0f, 6.0333f, 12.0f, 18.5f };
    float FirstDeep = 0.0f;
    float FirstSphereDeep = 0.0f;
    for (int32 i = 0; i < UE_ARRAY_COUNT(Hours); ++i)
    {
        const TPair<float, float> R = SeedNow(Hours[i], 25.0f, 25.0f, /*bMarchFirst=*/ false);
        FThermalLevel* SL = const_cast<FThermalLevel*>(Subsys->GetLevel(SphereKey));
        check(SL);
        bool bSphereMeasured = false;
        const float SphereM = Subsys->ComputeLevelSolarShapeFactor(SphereKey, &bSphereMeasured);
        AddInfo(FString::Printf(
            TEXT("seed at %.4f h: landscape T_deep=%.6f (T=%.4f) | sphere T_deep=%.6f "
                 "(m=%.4f measured=%s, sin(elev_now)=%.4f)"),
            Hours[i], R.Value, R.Key, SL->T_deep_C, SphereM,
            bSphereMeasured ? TEXT("yes") : TEXT("NO"),
            FMath::Sin(FMath::DegreesToRadians(Driver->ElevationDegAtHour(Hours[i])))));
        if (i == 0)
        {
            FirstDeep = R.Value;
            FirstSphereDeep = SL->T_deep_C;
            // The rig only bites if the sphere's m really was MEASURED and really is far from
            // the flat sheet's. Both asserted, so a mesh that silently failed to load cannot
            // turn this into the flat case again.
            TestTrue(FString::Printf(TEXT("PRECONDITION: the sphere's m is MEASURED (%.4f) and "
                                          "unlike a flat sheet's — without that, scaling by "
                                          "m/sin(elev_now) is a no-op and cannot be caught"),
                                     SphereM),
                     bSphereMeasured && FMath::IsNearlyEqual(SphereM, 0.25f, 0.02f));
            continue;
        }
        TestEqual(FString::Printf(
            TEXT("the LANDSCAPE seed at %.4f h equals the seed at %.4f h — T_deep is a DAILY "
                 "mean and cannot depend on the hour the cold start happened at"),
            Hours[i], Hours[0]), R.Value, FirstDeep, 1.e-4f);
        TestEqual(FString::Printf(
            TEXT("...and so does the SPHERE's at %.4f h, whose measured m (0.25) is nothing "
                 "like sin(elev_now) — the key on which an hour-dependent seed actually shows"),
            Hours[i]), SL->T_deep_C, FirstSphereDeep, 1.e-4f);
    }
    // 06:02 is in the list for a reason: it is where `sin(elev_now)` is ~0.011 and a divide
    // by it blows up. Asserted as a rig property so the list cannot be quietly trimmed.
    TestTrue(TEXT("PRECONDITION: 06:02 really is just after sunrise, where a sin(elev_now) "
                  "divisor would be near zero"),
             FMath::Sin(FMath::DegreesToRadians(Driver->ElevationDegAtHour(6.0333f))) < 0.02f);

    // ---- (b) AGAINST AN INDEPENDENT NUMBER. Everything above would hold for a seed that was
    // uniformly wrong. This is the value computed OUTSIDE this codebase from the ADR's own
    // equations — scratch script reproduced in full so it can be re-run:
    //
    //   MEAN,RANGE,PEAK = 22,12,15 ; RH=50 ; GAIN=40 ; HCN=10.9 ; EPS,ALPHA,FSKY=0.95,0.8,1.0
    //   K=1.1 ; MAXELEV,SUNRISE,SUNSET=70,6,18 ; SIG=5.670374419e-8 ; TC2K=273.15
    //   air(h)      = MEAN + 0.5*RANGE*cos(2*pi*(h-PEAK)/24)
    //   sky(h)      : a=air(h) ; pw=6.1094*(RH/100)*exp(17.625*a/(a+243.04))
    //                 e=min(1, 0.618+0.056*sqrt(pw)) ; return e**0.25*(a+TC2K) - TC2K
    //   sin_elev(h) = max(0, sin(radians(MAXELEV*sin(pi*(h-SUNRISE)/(SUNSET-SUNRISE)))))
    //   teq(t,a,d,s): tm=0.5*((t+TC2K)+(a+TC2K)) ; hr=4*EPS*SIG*tm**3 ; wenv=HCN+hr
    //                 tenv=(HCN*a + hr*FSKY*s + hr*(1-FSKY)*a)/wenv ; return tenv+d
    //   for hour in range(24):
    //       a=air(h) ; s=sin_elev(h) ; d=GAIN*ALPHA*s*(s**(K-1) if s>0 else 0)
    //       t=a ; repeat 8x: nxt=teq(t,a,d,sky(h)) ; done=abs(nxt-t)<1e-3 ; t=nxt ; break if done
    //       total += t
    //   print(total/24)  ->  27.359958
    //
    // RE-DERIVED 2026-09-21 under ADR-0030 (was 27.269082). The old script carried `SKY=8`, a
    // constant — which is exactly what ADR-0030 removed. The `sky(h)` line above is the
    // replacement: Magnus + Li et al. Eq. 22c on each hour's own air at the profile's RH 50
    // (the rig authors no humidity, so it is the field default). It is NOT a loosened band —
    // the same tolerance, against a number recomputed from the new physics — and the direction
    // is the one the ADR predicts: the 24-hour MEAN sky under the humidity form is 7.95 °C
    // against the old flat 8, essentially unchanged, but the sky now leans WARM in the warm
    // hours and cold in the cold ones, which correlates it with the solar term and lifts the
    // 24-hour mean of the equilibrium by +0.091 K.
    //
    // It is a second implementation of the ADR's equations, not a transcript of the C++, which
    // is the only way this assertion is worth anything (mind: never let a fixture be a copy of
    // the code's own belief).
    constexpr float kIndependentSeed_C = 27.359958f;
    TestEqual(FString::Printf(
        TEXT("the seeded T_deep matches an independently computed 24-hour mean (%.6f C)"),
        kIndependentSeed_C), FirstDeep, kIndependentSeed_C, 0.02f);

    // ---- (c) PATH-FREE: two prior histories, one answer (the path-free seed's claim, for the new state).
    const TPair<float, float> A = SeedNow(12.0f, -40.0f, -40.0f, /*bMarchFirst=*/ false);
    const TPair<float, float> B = SeedNow(12.0f, 120.0f, 300.0f, /*bMarchFirst=*/ true);
    AddInfo(FString::Printf(TEXT("path-free: from (-40,-40) T=%.6f T_deep=%.6f | from (120,300) "
                                 "+ a marched hour T=%.6f T_deep=%.6f"),
                            A.Key, A.Value, B.Key, B.Value));
    TestEqual(TEXT("two prior histories seed the SAME deep temperature"), B.Value, A.Value, 1.e-4f);
    TestEqual(TEXT("...and the same surface temperature"),                B.Key,   A.Key,   1.e-3f);

    // ---- (d) IDEMPOTENT: a second cold start moves nothing.
    const TPair<float, float> C = SeedNow(12.0f, B.Key, B.Value, /*bMarchFirst=*/ false);
    TestEqual(TEXT("a second seed is a no-op on T_deep"), C.Value, B.Value, 1.e-4f);
    TestEqual(TEXT("...and on T"),                        C.Key,   B.Key,   1.e-3f);

    const FThermalLevel* L = Subsys->GetLevel(Key);
    TestTrue(TEXT("the level reports itself seeded"), L->bDeepSeeded);
    return true;
}

// ----------------------------------------------------------------------------
// 6 — a PINNED level holds T while its ground keeps relaxing (world)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundPinnedDeepTest,
    "RealisticSensors.Thermal.Ground.PinnedLevelStillRelaxesDeep",
    TestFlags)
bool FRSThermalGroundPinnedDeepTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Landscape;
    FMaterialThermal Mat;
    Mat.SkyViewFactor            = 1.0f;
    Mat.GroundThermalInertia_tiu = 1000.0f;
    Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);

    // Seed, then pin far from the seeded ground so the relaxation has somewhere to go.
    Subsys->AdvanceLevels(0.0);
    constexpr float PinC = 90.0f;
    Subsys->PinLevel(Key, PinC);

    const FThermalLevel* L = Subsys->GetLevel(Key);
    const float DeepBefore = L->T_deep_C;

    // Six hours of thermal time. A pin CONSUMES time without integrating T (contract §5);
    // ADR-0028 decision 3 says its ground does NOT stop listening — release the pin after a
    // hot afternoon and the ground has to remember it.
    Subsys->AdvanceLevels(6.0 * 3600.0);
    const float DeepAfter = L->T_deep_C;

    AddInfo(FString::Printf(TEXT("pinned at %.1f C: T_deep %.4f -> %.4f over 6 h (pin - deep0 = %+.3f)"),
                            PinC, DeepBefore, DeepAfter, PinC - DeepBefore));
    TestEqual(TEXT("a PINNED level's T is untouched by the advance"), L->T_C, PinC, 1.e-4f);
    TestTrue(FString::Printf(TEXT("...while its T_deep relaxes TOWARD the pin: %.4f -> %.4f"),
                             DeepBefore, DeepAfter),
             DeepAfter > DeepBefore + 0.5f && DeepAfter < PinC);

    // The exact number, not just the direction — the closed form of the step it took.
    const float Expected = RS::Thermal::StepDeep_C(DeepBefore, PinC, 6.0f * 3600.0f);
    TestEqual(TEXT("and it is exactly one exponential restore over that span"),
              DeepAfter, Expected, 1.e-3f);

    // A held level still PUBLISHES the dilution its pattern needs (review, 2026-09-20): the
    // sensor scales `Land_SolarGain_C` by it whatever branch the level took, and a landscape
    // pinned from birth would otherwise render its pattern about the 1.0 initialiser.
    TestTrue(FString::Printf(TEXT("a pinned ground-coupled level publishes a REAL dilution, not "
                                  "the 1.0 initialiser (got %.5f)"), L->LastSolvedSolarDilution),
             L->LastSolvedSolarDilution < 0.95f && L->LastSolvedSolarDilution > 0.0f);
    TestTrue(FString::Printf(TEXT("...and a derived tau, not the preset (got %.1f s vs preset "
                                  "%.0f s)"), L->LastSolvedTau_s, Mat.GetTauSeconds()),
             !FMath::IsNearlyEqual(L->LastSolvedTau_s, Mat.GetTauSeconds(), 1.0f));

    // A FROZEN clock advances nothing, ground included (contract §6: one clock).
    const float BeforeFrozen = L->T_deep_C;
    Subsys->AdvanceLevels(6.0 * 3600.0);   // same thermal seconds as the last call ⇒ dt 0
    TestEqual(TEXT("dt = 0 moves T_deep not at all — a frozen clock freezes the ground too"),
              L->T_deep_C, BeforeFrozen, 1.e-6f);
    return true;
}

// ----------------------------------------------------------------------------
// 7 — a STEADY-STATE solve holds T_d, so its answer is independent of how the
//     iteration was configured (world)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundSteadyStateHoldsDeepTest,
    "RealisticSensors.Thermal.Ground.SteadyStateHoldsDeep",
    TestFlags)
bool FRSThermalGroundSteadyStateHoldsDeepTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // A real diurnal day and a real sun arc, so the seed is a genuine 24-hour mean and the
    // frozen hour's surface is far from it — without that gap, holding and advancing T_d
    // give the same answer and the assertion is vacuous.
    const FDiurnalRig Rig = BuildDiurnalRig(Fx.World, *Subsys);

    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Landscape;
    FMaterialThermal Mat;
    Mat.Emissivity               = 0.95f;
    Mat.SolarAbsorptivity        = 0.8f;
    Mat.SkyViewFactor            = 1.0f;
    Mat.ThermalInertia           = EThermalInertia::Slow;
    Mat.GroundThermalInertia_tiu = 1000.0f;
    Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);
    SetHourWithSun(*Subsys, Rig, 14.0f);

    // THE CLAIM (ADR-0028 decision 3): a steady-state solve is a FICTITIOUS-TIME iteration
    // toward "the equilibrium at this frozen hour". Its step size and tolerance are numerical
    // knobs, so the ANSWER may not depend on them. Before the fix it did, badly: `AdvanceDeep`
    // ran with the iteration's dt, `T_d` relaxed toward the frozen-hour surface (its fixed
    // point being `T_d == T`, where the ground term contributes nothing at all), and the
    // convergence gate never looked at `T_d` — so the result was "however far the ground
    // drifted before the SURFACE stopped moving". Measured on S14 at 185 x 600 s: `t_deep`
    // 38.63 C against a ~28 C seed.
    int32 OutIters = 0;
    auto SolveWith = [&](int32 MaxIters, float Tol, float Step) -> TPair<float, float>
    {
        // Cold-start first so each arm begins from the same place; the point of the test is
        // the SOLVE's sensitivity, not the starting state's.
        Subsys->ColdStartLevels();
        // ...then PUSH THE SURFACE FAR OFF IT. Without this the cold start has already left
        // the level at its fixed point, the solve converges in ONE iteration, and "the answer
        // does not depend on the step" is true of any implementation — including the one that
        // marched T_d, whose error only accumulates over many iterations. Measured: 1
        // iteration before this line, hundreds after (logged below). A rig that cannot
        // reproduce the defect cannot fence it.
        {
            FThermalLevel* Lv = const_cast<FThermalLevel*>(Subsys->GetLevel(Key));
            check(Lv);
            Lv->T_C = -20.0f;
            // AND PUT THE GROUND SOMEWHERE ABSURD. Perturbing only `T_C` left the solve's
            // RE-SEED unfenced: the cold start above had already seeded `T_d` correctly, so
            // deleting the re-seed loop entirely stayed green. 300 C is reachable by no
            // physics here, so if the post-solve value is the seed, the re-seed ran.
            Lv->T_deep_C = 300.0f;
        }
        const FThermalSolveReport R = Subsys->SolveSteadyState(MaxIters, Tol, Step);
        const FThermalLevel* Lv = Subsys->GetLevel(Key);
        AddInfo(FString::Printf(
            TEXT("solve(tol=%.4f, step=%.0f s): converged=%s iters=%d -> T=%.5f T_deep=%.5f "
                 "(fictitious time spanned = %.2f h)"),
            Tol, Step, R.bConverged ? TEXT("yes") : TEXT("NO"), R.Iterations,
            Lv->T_C, Lv->T_deep_C, R.Iterations * Step / 3600.0f));
        OutIters = R.Iterations;
        return TPair<float, float>(Lv->T_C, Lv->T_deep_C);
    };

    // Two settings that span more than two orders of magnitude of fictitious time.
    const TPair<float, float> Coarse = SolveWith(10000, 0.01f,   600.0f);
    const int32 CoarseIters = OutIters;
    const TPair<float, float> Fine   = SolveWith(60000, 1.0e-4f,  30.0f);
    const int32 FineIters = OutIters;

    TestTrue(TEXT("PRECONDITION: the two settings really did iterate, and by very different "
                  "amounts — otherwise 'independent of the configuration' is vacuous"),
             CoarseIters > 5 && FineIters > 5 * CoarseIters);
    TestEqual(TEXT("the steady-state SURFACE is independent of tolerance and internal step"),
              Fine.Key, Coarse.Key, 0.05f);
    TestEqual(TEXT("...and so is T_deep, because the solve HOLDS it at its seed rather than "
                   "marching it through fictitious hours"),
              Fine.Value, Coarse.Value, 1.e-3f);

    // And it is the SEED, not something the iteration produced — and, since each arm entered
    // the solve with `T_deep_C` at an absurd 300 C, the solve must have RE-SEEDED it on the way
    // in. One assertion covers both: only the entry re-seed can turn 300 into the seed, and only
    // `Hold` can keep it there. Asserted against a fresh cold start's value.
    Subsys->ColdStartLevels();
    const float SeedDeep = Subsys->GetLevel(Key)->T_deep_C;
    AddInfo(FString::Printf(TEXT("seed T_deep=%.5f vs post-solve %.5f / %.5f"),
                            SeedDeep, Coarse.Value, Fine.Value));
    TestEqual(TEXT("the post-solve T_deep IS the seed"), Coarse.Value, SeedDeep, 1.e-3f);

    // The rig only means something if the frozen hour's surface is far from the seed — else
    // "held" and "advanced" agree and this whole test passes against the defect.
    TestTrue(FString::Printf(TEXT("PRECONDITION: the 14:00 surface (%.2f C) is far from the "
                                  "24-hour mean (%.2f C), so drifting T_d would be visible"),
                             Coarse.Key, SeedDeep),
             FMath::Abs(Coarse.Key - SeedDeep) > 5.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 8 — pin → release with no advance between: the ground is SEEDED before it is READ
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundPinThenReleaseTest,
    "RealisticSensors.Thermal.Ground.PinThenReleaseSeedsBeforeRead",
    TestFlags)
bool FRSThermalGroundPinThenReleaseTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // The same diurnal rig the other world tests use: with the BARE environment defaults the
    // seed is about -12 C, so a 0 C "unseeded" ground is WARMER than the correct one and the
    // counterfactual below would have to assert the opposite sign for the same defect. A
    // realistic +27 C ground makes the direction unambiguous as well as the magnitude.
    const FDiurnalRig Rig = BuildDiurnalRig(Fx.World, *Subsys);
    SetHourWithSun(*Subsys, Rig, 14.0f);

    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Landscape;

    // A PIN CREATES THE LEVEL — with a default FMaterialThermal and no probe. This is the
    // order that used to reach `ResolveLevelInputs` with an unseeded `T_deep_C`: the seed
    // lived inside the step lambda, which ran AFTER the resolve that reads it, so the first
    // released step blended the level toward a 0 C ground. One step of an exponential is
    // enough to be visible and is never recovered — the surface then feeds T_d, not the
    // other way round.
    Subsys->PinLevel(Key, 40.0f);
    FMaterialThermal Mat;
    Mat.Emissivity               = 0.95f;
    Mat.SolarAbsorptivity        = 0.8f;
    Mat.SkyViewFactor            = 1.0f;
    Mat.GroundThermalInertia_tiu = 1000.0f;
    Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);   // the real material arrives after

    Subsys->ReleaseLevel(Key);
    const FThermalLevel* L = Subsys->GetLevel(Key);
    if (!L) { AddError(TEXT("the pin created no level")); return false; }

    // ONE advance with real elapsed time, straight off the release. `ReleaseLevel`
    // deliberately does NOT re-arm the cold start (the level relaxes FROM its pin, contract
    // §5), so this takes the released branch, not the seed branch.
    Subsys->AdvanceLevels(600.0);

    AddInfo(FString::Printf(TEXT("pin(40) -> register -> release -> one 600 s step: T=%.4f "
                                 "T_deep=%.4f seeded=%s dilution=%.5f"),
                            L->T_C, L->T_deep_C, L->bDeepSeeded ? TEXT("yes") : TEXT("NO"),
                            L->LastSolvedSolarDilution));
    TestTrue(TEXT("the level was SEEDED before anything read its deep temperature"),
             L->bDeepSeeded);
    // The specific failure: an unseeded T_deep is 0.0, which drags a ~20 C equilibrium down
    // by h_g/H of 20 C — several degrees. Asserted as "nowhere near 0", not as an exact
    // number, because the point is the ORDER of two operations.
    TestTrue(FString::Printf(TEXT("T_deep is a real 24-hour mean, not the 0 C default (%.4f)"),
                             L->T_deep_C),
             FMath::Abs(L->T_deep_C) > 1.0f);
    // ...and the SURFACE took its step against that ground, not against 0 C. Asserted by
    // reconstructing BOTH counterfactuals through the same resolver and the same step rather
    // than against a hand-picked band: a band would encode this fixture's climate, and the
    // claim is about WHICH deep temperature the step used.
    // The SEED, recomputed on a COPY: `L->T_deep_C` has already taken its own restore step by
    // now, and using it would compare the step against a ground 0.01 C from the one it
    // actually used — a difference small enough to look like a tolerance question and not
    // like the ordering claim this test makes.
    FThermalLevel SeedProbe = *L;
    Subsys->SeedDeepTemperature(Key, SeedProbe, Subsys->ResolveSunElevationDegAtHour());
    const float SeedDeepC = SeedProbe.T_deep_C;

    auto StepFromPin = [&](float TDeepForStep) -> float
    {
        FThermalLevel Probe = *L;
        Probe.T_C      = 40.0f;            // the pin, where the released step started
        Probe.T_deep_C = TDeepForStep;
        const FThermalEqInputs In = Subsys->ResolveLevelInputs(Key, Probe);
        float TauScale = 1.0f;
        FThermalEqDetail Detail;
        const float TEq = ComputeEquilibrium_C(In, &TauScale, &Detail) + Probe.Mat.BulkTempOffset_C;
        const float Tau = RS::Thermal::LevelTau_s(Probe.Mat.GroundThermalInertia_tiu,
                                                  Probe.Mat.GetTauSeconds(), TauScale,
                                                  Detail.WeightTotalWPerM2K);
        return StepLevel_C(40.0f, TEq, FMath::Max(Tau, 0.1f), 1.0f, 600.0f);
    };
    const float TSeeded = StepFromPin(SeedDeepC);
    const float TZero   = StepFromPin(0.0f);
    AddInfo(FString::Printf(TEXT("one 600 s step from the 40 C pin: actual %.4f | with the "
                                 "seeded ground %.4f | with an UNSEEDED 0 C ground %.4f"),
                            L->T_C, TSeeded, TZero));
    TestEqual(TEXT("the released step used the SEEDED ground"), L->T_C, TSeeded, 1.e-2f);
    TestTrue(FString::Printf(TEXT("...and an UNSEEDED 0 C ground would have moved it %+.3f C "
                                  "instead — the gap this ordering bug opened"),
                             TZero - TSeeded),
             (TSeeded - TZero) > 0.5f);
    return true;
}

// ----------------------------------------------------------------------------
// 9 — the RELEASED branch advances T_d under REAL elapsed time (world)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundReleasedAdvanceTest,
    "RealisticSensors.Thermal.Ground.ReleasedBranchAdvancesDeep",
    TestFlags)
bool FRSThermalGroundReleasedAdvanceTest::RunTest(const FString& Parameters)
{
    // The gap this closes: until now the only WORLD test of `AdvanceDeep` was the PINNED
    // branch, and `DiurnalMarch` — which does exercise the released pair — is a pure mirror
    // written in this file, not the subsystem's own code. So the released branch's
    // `AdvanceDeep(L.T_C, Dt)` could have been deleted and every test stayed green.
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    const FDiurnalRig Rig = BuildDiurnalRig(Fx.World, *Subsys);
    SetHourWithSun(*Subsys, Rig, 14.0f);

    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Landscape;
    FMaterialThermal Mat;
    Mat.Emissivity               = 0.95f;
    Mat.SolarAbsorptivity        = 0.8f;
    Mat.SkyViewFactor            = 1.0f;
    Mat.ThermalInertia           = EThermalInertia::Slow;
    Mat.GroundThermalInertia_tiu = 1000.0f;
    Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);

    Subsys->ColdStartLevels();
    const FThermalLevel* L = Subsys->GetLevel(Key);
    const float T0     = L->T_C;
    const float TDeep0 = L->T_deep_C;

    // The rig only means anything if the surface and its ground START APART — the restore is
    // a contraction toward T, so an already-converged pair cannot show movement.
    TestTrue(FString::Printf(TEXT("PRECONDITION: the 14:00 surface (%.3f C) and its seeded "
                                  "ground (%.3f C) start well apart"), T0, TDeep0),
             FMath::Abs(T0 - TDeep0) > 5.0f);

    // SIX HOURS OF REAL ELAPSED TIME through the RELEASED branch (the level is neither pinned
    // nor fixed-temperature), with `Advance` — the default, which is what `Tick`,
    // `advance_thermal_seconds` and the spin-up march all take.
    constexpr double Dt = 6.0 * 3600.0;
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + Dt);
    const float TDeep1 = L->T_deep_C;

    AddInfo(FString::Printf(TEXT("released branch, 6 h elapsed: T %.4f -> %.4f, T_deep %.4f -> %.4f"),
                            T0, L->T_C, TDeep0, TDeep1));
    TestTrue(FString::Printf(TEXT("T_deep MOVED toward the surface under elapsed time "
                                  "(%.4f -> %.4f)"), TDeep0, TDeep1),
             FMath::Abs(TDeep1 - TDeep0) > 0.5f);
    // Toward T, never past it — the restore is a contraction (note section 7.4).
    const float Lo = FMath::Min(TDeep0, L->T_C);
    const float Hi = FMath::Max(TDeep0, L->T_C);
    TestTrue(FString::Printf(TEXT("...and landed between where it started and the new surface "
                                  "[%.4f, %.4f]"), Lo, Hi),
             TDeep1 >= Lo - 1.e-3f && TDeep1 <= Hi + 1.e-3f);
    // The exact closed form, against the subsystem's own stepped surface.
    TestEqual(TEXT("and it is exactly one exponential restore toward the STEPPED surface"),
              TDeep1, RS::Thermal::StepDeep_C(TDeep0, L->T_C, (float)Dt), 1.e-2f);

    // `Hold` on the same elapsed span must move NOTHING — the parameter is what separates
    // elapsed time from a fictitious-time iteration, and this is the released branch's half
    // of that claim (the solve test covers the caller's half).
    const float Before = L->T_deep_C;
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + 2.0 * Dt,
                          /*OutMaxDeltaC*/ nullptr, EThermalDeepAdvance::Hold);
    TestEqual(TEXT("the SAME released branch under Hold leaves T_deep untouched"),
              L->T_deep_C, Before, 1.e-6f);
    return true;
}

// ----------------------------------------------------------------------------
// 10 — WHICH PRESETS SHIP A GROUND TERM (ADR-0033), as an explicit table over the
//      whole enum, and the same P arriving as h_g on a real level
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundPresetTableTest,
    "RealisticSensors.Thermal.Ground.PresetTable",
    TestFlags)
bool FRSThermalGroundPresetTableTest::RunTest(const FString& Parameters)
{
    // ADR-0033 decision 1. `GetThermalPresetProperties` is not a default a scene opts into:
    // `USemanticPaletteAsset_CARLA` and `_Cityscapes` are native-class assets whose `.uasset`s
    // serialise no `Classes` array, so their constructors rebuild the table through
    // `ApplyThermalPreset` AT LOAD and a number typed there reaches every consumer of those
    // palettes — this project's and a consumer project's — with no asset edit. So it is asserted
    // VALUE BY VALUE, and the walk is the ENUM: a hand-written list of presets is the exact
    // failure mode this shape exists to prevent (it says "every preset" and checks the ones
    // someone thought of, so a stray 1785 on `Fabric` stays green), while a blanket "all zero"
    // can no longer express a table with four entries. A preset ADDED without a table entry
    // falls to the `else` and fails by name. Mirrors
    // `RealisticSensors.Thermal.AirCoupling.LevelTuple`, deliberately — same argument, same rig.
    //
    // Every value is Oke (1987) Table 2.1 / 7.4 via
    // ADR-0028's appendix §5. A 0 is the physical
    // statement "no diurnal store beneath this skin", not an absence; the reasons live at the
    // cases in SemanticPaletteAsset.cpp, where someone editing a value will read them.
    const TMap<EThermalMaterialPreset, float> ExpectedP = {
        { EThermalMaterialPreset::Soil,     1000.0f },  // Table 2.1, dry-to-moist mineral soil
        { EThermalMaterialPreset::Asphalt,  1205.0f },  // Table 7.4 asphalt
        { EThermalMaterialPreset::Concrete, 1785.0f },  // Table 7.4 dense concrete
        { EThermalMaterialPreset::Brick,    1065.0f },  // Table 7.4 brick (av.)
        // Added after ADR-0033 on its review's recommendation (2026-09-24). This row was
        // omitted once on purpose and the walk went red BY NAME ("preset 'Stone' is not in
        // the table ... it was 2220", `AutomationMass_a41b1ca-RED1.log`) — the enum walk is
        // what keeps a new preset from shipping a P nobody wrote down here.
        { EThermalMaterialPreset::Stone,    2220.0f },  // Table 2.1 stone (av.)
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
        const float Got = GetThermalPresetProperties(P).GroundThermalInertia_tiu;
        if (const float* Want = ExpectedP.Find(P))
        {
            TestEqual(FString::Printf(
                TEXT("preset '%s' ships the TABLE value P = %.0f tiu — a massive substrate "
                     "with a cited handbook inertia (ADR-0033)"), *Name, *Want), Got, *Want, 0.0f);
        }
        else
        {
            TestEqual(FString::Printf(
                TEXT("preset '%s' is not in the table, so it ships NO ground store: a thin "
                     "section, or a case one number cannot answer (ADR-0033)"), *Name),
                Got, 0.0f, 0.0f);
        }
        ++Checked;
    }
    AddInfo(FString::Printf(TEXT("checked GroundThermalInertia_tiu on all %d presets against a "
                                 "%d-entry table"), Checked, ExpectedP.Num()));
    // The rig only means something if it really walked the whole enum.
    TestTrue(FString::Printf(TEXT("PRECONDITION: the enum walk covered every preset (%d, "
                                  "expected >= 20)"), Checked),
             Checked >= 20);

    // The three presets most likely to be "tidied" into the table by someone reading only the
    // values, each with its reason asserted rather than merely commented. `Water` is not thin
    // — the note's own §5 note (b) forbids its still-water row for open water; `Ice` is one
    // name for a 16x spread (fresh snow 130 / old 595 / ice 2080); `Wood` is a plank in the
    // shipped palettes (`Fence`), not a trunk.
    TestEqual(TEXT("Water ships no ground store (mixing + penetration, not conduction into a "
                   "half-space — note §5 (b))"),
              GetThermalPresetProperties(EThermalMaterialPreset::Water).GroundThermalInertia_tiu,
              0.0f, 0.0f);
    TestEqual(TEXT("Ice/Snow ships none (one preset, three materials a factor of 16 apart)"),
              GetThermalPresetProperties(EThermalMaterialPreset::Ice).GroundThermalInertia_tiu,
              0.0f, 0.0f);
    TestEqual(TEXT("Wood ships none (a plank is no half-space; a trunk is content's to author)"),
              GetThermalPresetProperties(EThermalMaterialPreset::Wood).GroundThermalInertia_tiu,
              0.0f, 0.0f);

    // A preset's P is LEVEL PHYSICS: two presets that differ only here must not pool into one
    // level. Without this the whole table could be carried and silently collapsed by the MID
    // pool's content hash (`FMaterialThermal::GetLevelTuple`).
    const FMaterialThermal ConcreteMat = GetThermalPresetProperties(EThermalMaterialPreset::Concrete);
    FMaterialThermal ConcreteNoGround  = ConcreteMat;
    ConcreteNoGround.GroundThermalInertia_tiu = 0.0f;
    TestFalse(TEXT("Concrete and a P=0 twin of it are TWO levels, so the table cannot be "
                   "pooled away"), ConcreteMat.LevelEquals(ConcreteNoGround));

    // ------------------------------------------------------------------
    // ...and the number reaches a real level as h_g, through the ordinary
    // resolver — the table is only worth asserting if it is consumed.
    // ------------------------------------------------------------------
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    const FThermalLevelKey WallKey  = RS::Thermal::MakeTypeKey(FName(TEXT("PresetConcrete")));
    const FThermalLevelKey PanelKey = RS::Thermal::MakeTypeKey(FName(TEXT("PresetConcreteNoGround")));
    Subsys->RegisterLevel(WallKey,  ConcreteMat,      FVector::ZeroVector);
    Subsys->RegisterLevel(PanelKey, ConcreteNoGround, FVector::ZeroVector);
    Subsys->ColdStartLevels();

    const FThermalLevel* Wall  = Subsys->GetLevel(WallKey);
    const FThermalLevel* Panel = Subsys->GetLevel(PanelKey);
    if (!Wall || !Panel) { AddError(TEXT("a preset type level did not register")); return false; }
    const FThermalEqInputs WallIn  = Subsys->ResolveLevelInputs(WallKey,  *Wall);
    const FThermalEqInputs PanelIn = Subsys->ResolveLevelInputs(PanelKey, *Panel);
    FThermalEqDetail WallDet;
    ComputeEquilibrium_C(WallIn, nullptr, &WallDet);

    AddInfo(FString::Printf(
        TEXT("ADR-0033 Concrete preset on a TYPE level: P=%.0f tiu -> h_g=%.4f W/m2K, "
             "T_deep=%.3f C, T=%.3f C, tau=%.1f s (Slow preset = %.0f s), dilution=%.5f; "
             "P=0 twin: h_g=%.4f T=%.3f tau=%.1f dilution=%.5f"),
        ConcreteMat.GroundThermalInertia_tiu, WallIn.GroundHWPerM2K, WallIn.TDeepC,
        Wall->T_C, Wall->LastSolvedTau_s, ConcreteMat.GetTauSeconds(),
        Wall->LastSolvedSolarDilution,
        PanelIn.GroundHWPerM2K, Panel->T_C, Panel->LastSolvedTau_s,
        Panel->LastSolvedSolarDilution));

    // h_g = P·sqrt(omega/2), asserted as the NUMBER and not only as the helper's output —
    // 1785 · 6.030e-3 = 10.764 W/m²K, the note's §5 dense-concrete row.
    TestEqual(TEXT("the Concrete preset's P arrives as h_g = P*sqrt(omega/2) on a TYPE level"),
              WallIn.GroundHWPerM2K,
              RS::Thermal::GroundConductance_W_per_m2K(1785.0f), 1.e-4f);
    TestEqual(TEXT("...which is the research note's 10.764 W/m2K for dense concrete"),
              WallIn.GroundHWPerM2K, 10.764f, 5.e-3f);
    TestEqual(TEXT("and the P = 0 twin resolves none"), PanelIn.GroundHWPerM2K, 0.0f, 0.0f);

    // tau is DERIVED for it, so a table entry silently costs a preset its inertia setting —
    // stated in the ADR, fenced here (ADR-0028 decision 2).
    const float WantTau = RS::Thermal::GroundCapacity_J_per_m2K(1785.0f) / WallDet.WeightTotalWPerM2K;
    TestEqual(TEXT("its tau is the derived C_g/H, NOT the Slow preset the table left in place"),
              Wall->LastSolvedTau_s, WantTau, 5.0f);
    TestTrue(FString::Printf(TEXT("...and the two are nowhere near each other (%.0f s vs %.0f s)"),
                             Wall->LastSolvedTau_s, ConcreteMat.GetTauSeconds()),
             Wall->LastSolvedTau_s < 0.75f * ConcreteMat.GetTauSeconds());
    TestEqual(TEXT("the P = 0 twin still steps with the preset"),
              Panel->LastSolvedTau_s, ConcreteNoGround.GetTauSeconds(), 1.0f);

    // And it publishes a dilution below 1, which is what every pattern push must consume.
    TestTrue(FString::Printf(TEXT("the preset level publishes a real dilution (%.5f < 0.95)"),
                             Wall->LastSolvedSolarDilution),
             Wall->LastSolvedSolarDilution < 0.95f);
    TestEqual(TEXT("...and it is the one its own blend computed"),
              Wall->LastSolvedSolarDilution, WallDet.SolarDilution, 1.e-4f);
    TestEqual(TEXT("the P = 0 twin publishes exactly 1"),
              Panel->LastSolvedSolarDilution, 1.0f, 1.e-5f);
    return true;
}

// ----------------------------------------------------------------------------
// 11 — AN AUTHORED OFFSET IS COUNTED ONCE on a ground-coupled level (ADR-0033
//      "the offset double-count", fixed 2026-09-24)
// ----------------------------------------------------------------------------
namespace
{
    /** A world with NO sun and a FLAT day: constant air, constant sky, no solar gain. With
     *  nothing varying, the no-ground balance is one number at every hour, the 24-hour seed
     *  is that number, and every level's fixed point is known in closed form — so the
     *  assertions below can be EXACT rather than banded. */
    void BuildFlatNoSunDay(UWorld* World, UThermalWorldSubsystem& Subsys, float AirC)
    {
        UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(World);
        Profile->AirTemperatureMean_C            = AirC;
        Profile->AirTemperatureRange_C           = 0.0f;   // flat: every hour is the same hour
        Profile->ClearSkyTemperature_C           = 8.0f;
        Profile->CloudCover_frac                 = 0.0f;
        Profile->SolarBulkGain_C                 = 0.0f;   // and no sun rig is spawned either
        Profile->SolarSurfaceGain_C              = 0.0f;
        Profile->ConvectionCoefficient_W_per_m2K = 10.9f;
        Profile->WindVelocity_m_per_s            = FVector::ZeroVector;
        Subsys.DefaultClimateProfile = Profile;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalGroundOffsetCountedOnceTest,
    "RealisticSensors.Thermal.Ground.OffsetCountedOnce",
    TestFlags)
bool FRSThermalGroundOffsetCountedOnceTest::RunTest(const FString& Parameters)
{
    // THE DEFECT (found in review of ADR-0033, measured on S07's P2 rock cluster). An authored
    // `BulkTempOffset_C` means "this surface runs N K above its balance" — a constant internal
    // source. Until the fix it was added OUTSIDE the blend AND folded into the `T_d` seed, so on
    // a level with P > 0 it was counted twice: the seed put the offset into T_d, the ground
    // weight returned h_g/H of it through the blend, and the offset was then added again on
    // top. Seed state: N·(1 + h_g/H) — S07 measured 20.69 for an authored 15 (h_g/H = 0.379).
    // Multi-day fixed point (T_d -> T): N·H/W_env, 24.2 for the same 15. The fix folds the
    // offset INTO the blend as a source `W_env·N` (ADR-0033 "The offset double-count"), so the
    // ground dilutes it like any source and returns it from a T_d that now carries it once.
    //
    // ε = 0 ARM: h_r = 4·ε·σ·T_m³ is 0, so W_env = h_c exactly, T_env = T_air exactly, and the
    // balance is the AIR temperature at every linearisation point. "Balance + 15" is then a
    // number, not a model: 20 + 15 = 35, to float precision, at the seed, after a 24-hour
    // march, and at the 10-day fixed point.
    // ε = 0.91 ARM (the Concrete preset's own ε, P and all): h_r now moves with T, so the
    // balance depends on where it is asked from. The referee is the P = 0 TWIN carrying the
    // same offset: both solve the SAME fixed-point equation `T = T_env(T) + N` once T_d = T
    // (the twin trivially, the ground-coupled level because the seed and the march both hand
    // it T_d = T), so they must agree — and the old code split them by 15·h_g/H.
    //
    // Red on the pre-fix code at every one of the three instants (logged, not guessed:
    // `AutomationMass_a41b1ca-RED1.log`).
    constexpr float AirC    = 20.0f;
    constexpr float OffsetC = 15.0f;

    // ------------------------------------------------------------------
    // (1) PURE: with no extra weight (P = 0, air coupling 1) the offset INSIDE the blend is
    //     bit-for-bit the offset that used to be added outside it — the P = 0 twin, and every
    //     level with no ground and no air coupling, is byte-identical to the pre-fix model.
    // ------------------------------------------------------------------
    {
        const float Offsets[] = { -2.0f, 0.0f, 5.0f, 15.0f };
        const float Solars[]  = { 0.0f, 7.3f, 26.4f };
        const float Winds[]   = { 0.0f, 2.5f };
        int32 Cases = 0;
        for (float Off : Offsets)
        for (float Sol : Solars)
        for (float V : Winds)
        {
            FThermalEqInputs Bare = MakeGround(/*TSelf*/ 31.7f, /*Air*/ 26.35f, /*TDeep*/ 0.0f, /*P*/ 0.0f);
            Bare.SkyC        = 3.62f;
            Bare.FSky        = 0.5f;
            Bare.DeltaSolarC = Sol;
            Bare.VRelMps     = V;
            FThermalEqInputs WithOffset = Bare;
            WithOffset.BulkTempOffsetC = Off;

            // The pre-fix spelling, exactly: the pure equilibrium, then `+ offset` in float.
            const float PreFix = ComputeEquilibrium_C(Bare) + Off;
            const float Now    = ComputeEquilibrium_C(WithOffset);
            TestTrue(FString::Printf(
                TEXT("P = 0, scale 1: offset %.1f inside the blend == outside it, BIT-FOR-BIT "
                     "(solar %.1f, wind %.1f): %.9f vs %.9f"), Off, Sol, V, Now, PreFix),
                Now == PreFix);
            ++Cases;
        }
        AddInfo(FString::Printf(TEXT("P = 0 identity checked bit-for-bit on %d input sets"), Cases));

        // THE CONSEQUENCE, asserted rather than discovered: a weight OUTSIDE W_env dilutes the
        // offset exactly as it dilutes the solar rise (ADR-0029 decision 1's rule, now applied
        // to the one zeroth-order input that escaped it). A ×4 air-coupled leaf keeps
        // N·W_env/H of an authored N, which is `SolarDilution` of it — not all of it.
        FThermalEqInputs Leaf = MakeGround(/*TSelf*/ 24.0f, /*Air*/ 26.35f, /*TDeep*/ 0.0f, /*P*/ 0.0f);
        Leaf.AirCouplingScale = 4.0f;
        FThermalEqInputs LeafOff = Leaf;
        LeafOff.BulkTempOffsetC = -2.0f;
        FThermalEqDetail LeafDet;
        const float LeafT0 = ComputeEquilibrium_C(Leaf, nullptr, &LeafDet);
        const float LeafT1 = ComputeEquilibrium_C(LeafOff);
        TestTrue(FString::Printf(TEXT("PRECONDITION: the x4 leaf really has an extra weight "
                                      "(dilution %.5f < 0.5)"), LeafDet.SolarDilution),
                 LeafDet.SolarDilution < 0.5f);
        TestEqual(FString::Printf(TEXT("a x4 air-coupled leaf keeps offset x dilution of an "
                                       "authored -2 K (%.4f), not all of it"),
                                  -2.0f * LeafDet.SolarDilution),
                  LeafT1 - LeafT0, -2.0f * LeafDet.SolarDilution, 1.e-4f);
    }

    // ------------------------------------------------------------------
    // (2) WORLD: the seed, a 24-hour march and the 10-day fixed point, through the
    //     registry's own seed and advance.
    // ------------------------------------------------------------------
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }
    BuildFlatNoSunDay(Fx.World, *Subsys, AirC);

    const FMaterialThermal Concrete = GetThermalPresetProperties(EThermalMaterialPreset::Concrete);
    auto MakeMat = [&](float Eps, float GroundP, float Off)
    {
        FMaterialThermal M = Concrete;          // the preset S07's rocks resolve to
        M.Emissivity               = Eps;
        M.SkyViewFactor            = 1.0f;
        M.GroundThermalInertia_tiu = GroundP;
        M.BulkTempOffset_C         = Off;
        return M;
    };
    const float P = Concrete.GroundThermalInertia_tiu;   // 1785, the preset's own

    struct FArm { const TCHAR* Name; FThermalLevelKey Key; };
    const FArm Arms[] = {
        { TEXT("eps0 ground+offset"),  RS::Thermal::MakeTypeKey(FName(TEXT("OffGroundE0"))) },
        { TEXT("eps0 bare+offset"),    RS::Thermal::MakeTypeKey(FName(TEXT("OffBareE0"))) },
        { TEXT("eps0 ground"),         RS::Thermal::MakeTypeKey(FName(TEXT("GroundE0"))) },
        { TEXT("eps.91 ground+offset"),RS::Thermal::MakeTypeKey(FName(TEXT("OffGroundE91"))) },
        { TEXT("eps.91 bare+offset"),  RS::Thermal::MakeTypeKey(FName(TEXT("OffBareE91"))) },
    };
    Subsys->RegisterLevel(Arms[0].Key, MakeMat(0.0f,  P,    OffsetC), FVector::ZeroVector);
    Subsys->RegisterLevel(Arms[1].Key, MakeMat(0.0f,  0.0f, OffsetC), FVector::ZeroVector);
    Subsys->RegisterLevel(Arms[2].Key, MakeMat(0.0f,  P,    0.0f),    FVector::ZeroVector);
    Subsys->RegisterLevel(Arms[3].Key, MakeMat(0.91f, P,    OffsetC), FVector::ZeroVector);
    Subsys->RegisterLevel(Arms[4].Key, MakeMat(0.91f, 0.0f, OffsetC), FVector::ZeroVector);
    Subsys->ColdStartLevels();

    const FThermalLevel* L[UE_ARRAY_COUNT(Arms)] = {};
    for (int32 i = 0; i < UE_ARRAY_COUNT(Arms); ++i)
    {
        L[i] = Subsys->GetLevel(Arms[i].Key);
        if (!L[i]) { AddError(FString::Printf(TEXT("level '%s' did not register"), Arms[i].Name)); return false; }
    }

    // The rig only means something if the ground term is really in the blend.
    const FThermalEqInputs GroundIn = Subsys->ResolveLevelInputs(Arms[0].Key, *L[0]);
    FThermalEqDetail GroundDet;
    ComputeEquilibrium_C(GroundIn, nullptr, &GroundDet);
    const float HgOverH = GroundIn.GroundHWPerM2K / FMath::Max(GroundDet.WeightTotalWPerM2K, 1.e-3f);
    TestTrue(FString::Printf(TEXT("PRECONDITION: the eps0 arm carries a real ground weight "
                                  "(h_g %.3f, h_g/H %.4f > 0.3)"), GroundIn.GroundHWPerM2K, HgOverH),
             HgOverH > 0.3f);
    TestEqual(TEXT("PRECONDITION: with eps = 0 the balance IS the air (the no-offset ground arm "
                   "seeds at T_air exactly)"), L[2]->T_C, AirC, 1.e-3f);

    auto CheckAt = [&](const TCHAR* When)
    {
        AddInfo(FString::Printf(
            TEXT("%s: eps0 ground+off T=%.4f T_d=%.4f | bare+off T=%.4f | ground T=%.4f | "
                 "eps.91 ground+off T=%.4f T_d=%.4f | bare+off T=%.4f   (double-count model: "
                 "seed %.4f, fixed point %.4f)"),
            When, L[0]->T_C, L[0]->T_deep_C, L[1]->T_C, L[2]->T_C,
            L[3]->T_C, L[3]->T_deep_C, L[4]->T_C,
            AirC + OffsetC * (1.0f + HgOverH), AirC + OffsetC / (1.0f - HgOverH)));

        TestEqual(FString::Printf(TEXT("%s: eps0, P = %.0f, offset %.0f sits at balance + "
                                       "offset EXACTLY (%.1f), not balance + offset·(1 + h_g/H)"),
                                  When, P, OffsetC, AirC + OffsetC),
                  L[0]->T_C, AirC + OffsetC, 2.e-3f);
        TestEqual(FString::Printf(TEXT("%s: ...and so does its P = 0 twin"), When),
                  L[1]->T_C, AirC + OffsetC, 2.e-3f);
        TestEqual(FString::Printf(TEXT("%s: ...and its no-offset sibling stays AT the balance"), When),
                  L[2]->T_C, AirC, 2.e-3f);
        // THE CHOICE (a), visible in the state: the ground under a permanently warm body is
        // warm. T_d is the surface's own running daily mean (ADR-0028 decision 3) and on a
        // flat day that is the surface — offset included, once.
        TestEqual(FString::Printf(TEXT("%s: the ground CARRIES the offset (T_d == T): force-"
                                       "restore's T_d is the surface's daily mean"), When),
                  L[0]->T_deep_C, L[0]->T_C, 2.e-3f);
        TestEqual(FString::Printf(TEXT("%s: eps .91 — the ground-coupled level equals its P = 0 "
                                       "twin carrying the same offset"), When),
                  L[3]->T_C, L[4]->T_C, 5.e-3f);   // two 1e-3 seed fixed points, stacked
    };

    CheckAt(TEXT("seed (cold start)"));

    // 24 hours of REAL elapsed time through the released branch, at the spin-up's own step.
    double Now = Subsys->GetThermalSeconds();
    for (int32 Step = 0; Step < 288; ++Step)
    {
        Now += 300.0;
        Subsys->AdvanceLevels(Now);
    }
    CheckAt(TEXT("after a 24 h march"));

    // Nine more days. The coupled pair restores at `tau_d·H/W_env` (~2 days on the eps0 arm,
    // h_g/H ≈ 0.5), so ~e^-5 of any T_d error is left: this is the multi-day fixed point the
    // double count drifted to (N·H/W_env on the eps0 arm — the pre-fix run read 49.75 of 49.81).
    for (int32 Step = 0; Step < 9 * 24; ++Step)
    {
        Now += 3600.0;
        Subsys->AdvanceLevels(Now);
    }
    CheckAt(TEXT("at the 10-day fixed point"));
    return true;
}

#endif  // WITH_DEV_AUTOMATION_TESTS
