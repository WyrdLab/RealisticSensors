// ThermalLevelRegistryTests.cpp — the per-key thermal LEVEL registry on
// UThermalWorldSubsystem (surface-state contract §§2/5/6).
//
// Covers key value-identity, the pin/release semantics (a pin consumes time but
// does not integrate; a release RELAXES from the pinned value rather than
// teleporting), the cold start at T_eq, and the frozen clock.
//
// Expectations are computed by calling the SAME pure ComputeEquilibrium_C the
// registry calls — the test asserts the registry's PLUMBING (which inputs it
// resolves, and how it steps), not the equilibrium math. That math has its own
// golden test (ThermalEquilibriumGoldenTests.cpp).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestJudgesOwnLogLines.h"
#include "Api/SensorApiSubsystem.h"          // InvokeMethod — the pin RPC guard test
#include "CameraSensors/Segmentation/ThermalSensor.h"   // FindTemperatureOwningComponent
#include "Thermal/ThermalLevelKeys.h"   // MakeActorOverrideKey / MakeMemberKey
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/ThermalEnvironment.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/Texture.h"                  // the texture-bound pin refusal loads a real asset
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "UObject/StrongObjectPtr.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/ScopeExit.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRSJudgesOwnLogLinesTest;

    /** Get the thermal subsystem or fail LOUDLY — a missing subsystem must never
     *  read as a pass (mind: a green check is a claim about the check). */
    UThermalWorldSubsystem* GetThermalSubsystemOrFail(FAutomationTestBase& Test, UWorld* World)
    {
        if (!World)
        {
            Test.AddError(TEXT("Test fixture provided no UWorld."));
            return nullptr;
        }
        UThermalWorldSubsystem* Subsystem = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsystem)
        {
            Test.AddError(TEXT("UThermalWorldSubsystem not present on the transient test world."));
        }
        return Subsystem;
    }

    /** Mirror of the FThermalEqInputs AdvanceLevels builds for a RELEASED level.
     *  Kept in step with UThermalWorldSubsystem::AdvanceLevels — if the two drift,
     *  these tests are the thing that notices. */
    float ExpectedTEq(const UThermalWorldSubsystem& Subsys, const FThermalLevel& L,
                      float TSelfC, float* OutTauScale)
    {
        const FThermalEnvironment Env =
            Subsys.GetEnvironmentAt(L.bHasProbe ? L.EnvProbeLocation : FVector::ZeroVector);

        FThermalEqInputs In;
        In.TSelfC               = TSelfC;
        In.AirC                 = Env.AirTemperature_C;
        In.SkyC                 = Env.SkyTemperature_C;
        In.FSky                 = FMath::Clamp(L.Mat.SkyViewFactor, 0.0f, 1.0f);
        In.Eps                  = L.Mat.Emissivity;
        In.HcNaturalWPerM2K     = FMath::Max(Env.ConvectionCoefficient_W_per_m2K, 0.0f);
        In.VRelMps              = Env.WindVelocity.Size();
        In.DeltaSolarC          = Env.SolarBulkGain_C
                                * FMath::Clamp(L.Mat.SolarAbsorptivity, 0.0f, 1.0f)
                                * Subsys.GetSolarElevationFactor();
        In.QGenW                = 0.0f;
        In.ASurfM2              = 1.0f;
        In.SurfFluxWPerM2       = 0.0f;
        In.SourceCouplingSumM2  = 0.0f;
        In.SourceCouplingTSumM2C= 0.0f;
        In.TClampC              = TNumericLimits<float>::Max();

        // The authored bias is an INPUT, mirroring the level resolver (ADR-0033 offset fix):
        // added to the answer instead, a ground-coupled level counted it twice.
        In.BulkTempOffsetC      = L.Mat.BulkTempOffset_C;
        return ComputeEquilibrium_C(In, OutTauScale);
    }

    /** The SEED, mirrored: iterate ExpectedTEq feeding each answer back in as the
     *  linearisation point, exactly the loop UThermalWorldSubsystem::SeedLevelAtEquilibrium
     *  runs (1e-3 C or 8 passes).
     *
     *  The expectations below are COMPUTED by this, never pasted. Pasting is precisely what
     *  the one-shot expectations did: they encoded "T_eq evaluated once from 25 °C" as if it
     *  were a property of the key, and it is a property of the PATH. */
    float ExpectedSeedTEq(const UThermalWorldSubsystem& Subsys, const FThermalLevel& L,
                          float TStartC, int32* OutPasses = nullptr)
    {
        float T      = TStartC;
        int32 Passes = 0;
        while (Passes < 8)
        {
            const float TEq   = ExpectedTEq(Subsys, L, T, nullptr);
            const bool  bDone = FMath::Abs(TEq - T) < 1.0e-3f;
            T = TEq;
            ++Passes;
            if (bDone) { break; }
        }
        if (OutPasses) { *OutPasses = Passes; }
        return T;
    }

    FThermalLevelKey TypeKey(const TCHAR* Name)
    {
        FThermalLevelKey K;
        K.Scope = EThermalLevelScope::Type;
        K.Name  = FName(Name);
        return K;
    }
}

// ----------------------------------------------------------------------------
// 1 — key value-identity
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelKeyIdentityTest,
    "RealisticSensors.Thermal.LevelRegistry.KeyIdentity",
    TestFlags)
bool FRSThermalLevelKeyIdentityTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey KA = TypeKey(TEXT("Asphalt"));

    Subsys->GetOrCreateLevel(KA).T_C = 42.0f;
    TestEqual(TEXT("one level after first create"), Subsys->GetLevelCount(), 1);

    // Same (Scope, Name, ClassId) -> the same level, not a second one.
    Subsys->GetOrCreateLevel(KA);
    TestEqual(TEXT("re-create with an equal key adds nothing"), Subsys->GetLevelCount(), 1);
    const FThermalLevel* SameLevel = Subsys->GetLevel(TypeKey(TEXT("Asphalt")));
    TestNotNull(TEXT("equal key resolves"), SameLevel);
    if (SameLevel) { TestEqual(TEXT("equal key reads the same state"), SameLevel->T_C, 42.0f); }

    // Different scope, same name -> a DISTINCT level.
    FThermalLevelKey KB = KA;
    KB.Scope = EThermalLevelScope::ActorOverride;
    Subsys->GetOrCreateLevel(KB);
    TestEqual(TEXT("a different scope is a different key"), Subsys->GetLevelCount(), 2);

    const FThermalLevel* LB = Subsys->GetLevel(KB);
    TestNotNull(TEXT("scope-B key resolves"), LB);
    if (LB) { TestEqual(TEXT("scope-B level is fresh"), LB->T_C, 25.0f); }

    const FThermalLevel* LA = Subsys->GetLevel(KA);
    TestNotNull(TEXT("scope-A key still resolves"), LA);
    if (LA) { TestEqual(TEXT("scope-A level untouched"), LA->T_C, 42.0f); }

    // Different ClassId under the Class scope -> distinct again.
    FThermalLevelKey KC1; KC1.Scope = EThermalLevelScope::Class; KC1.ClassId = 3;
    FThermalLevelKey KC2; KC2.Scope = EThermalLevelScope::Class; KC2.ClassId = 4;
    Subsys->GetOrCreateLevel(KC1);
    Subsys->GetOrCreateLevel(KC2);
    TestEqual(TEXT("distinct ClassIds are distinct keys"), Subsys->GetLevelCount(), 4);

    return true;
}

// ----------------------------------------------------------------------------
// 2 — a pin HOLDS across advances (it consumes time, it does not integrate)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelPinHoldsTest,
    "RealisticSensors.Thermal.LevelRegistry.PinHolds",
    TestFlags)
bool FRSThermalLevelPinHoldsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("Engine"));
    Subsys->PinLevel(K, 90.0f);

    // A pinned level reads its pin immediately — no advance required.
    const FThermalLevel* L = Subsys->GetLevel(K);
    TestNotNull(TEXT("pin created the level"), L);
    if (!L) { return false; }
    TestEqual(TEXT("pin applies immediately"), L->T_C, 90.0f);

    TestEqual(TEXT("advance count at t1"), Subsys->AdvanceLevels(100.0), 1);
    TestEqual(TEXT("pinned at t1"), Subsys->GetLevel(K)->T_C, 90.0f);

    TestEqual(TEXT("advance count at t2"), Subsys->AdvanceLevels(100.0 + 3600.0), 1);
    TestEqual(TEXT("pinned at t2"), Subsys->GetLevel(K)->T_C, 90.0f);

    // The pin consumed the time: LastThermalSeconds tracked the clock.
    TestEqual(TEXT("pin consumed the clock"), Subsys->GetLevel(K)->LastThermalSeconds, 3700.0, 1e-6);

    return true;
}

// ----------------------------------------------------------------------------
// 3 — release RELAXES from the pinned value (the contract's mid-capture transient)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelReleaseRelaxesTest,
    "RealisticSensors.Thermal.LevelRegistry.ReleaseRelaxes",
    TestFlags)
bool FRSThermalLevelReleaseRelaxesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("Engine"));

    // Default FMaterialThermal is EThermalInertia::Medium -> τ = 1800 s exactly.
    Subsys->PinLevel(K, 90.0f);
    const float Tau_s = Subsys->GetLevel(K)->Mat.GetTauSeconds();
    TestEqual(TEXT("default preset tau"), Tau_s, 1800.0f);

    const double T1 = 100.0;
    Subsys->AdvanceLevels(T1);
    TestTrue(TEXT("release finds the level"), Subsys->ReleaseLevel(K));

    // T_eq is linearized about the level's CURRENT temperature (90 °C at release).
    float TauScale = -1.0f;
    const float TEq = ExpectedTEq(*Subsys, *Subsys->GetLevel(K), 90.0f, &TauScale);
    TestEqual(TEXT("no wind / no sources -> tau unscaled"), TauScale, 1.0f, 1e-3f);
    TestTrue(TEXT("T_eq is below the pinned 90 C (so there is a gap to close)"), TEq < 89.0f);

    Subsys->AdvanceLevels(T1 + (double)Tau_s);

    const float TAfter = Subsys->GetLevel(K)->T_C;
    const float Fraction = (90.0f - TAfter) / (90.0f - TEq);
    TestTrue(*FString::Printf(TEXT("one tau closes ~63.2%% of the gap (got %.4f; T=%.3f, T_eq=%.3f)"),
                              Fraction, TAfter, TEq),
             Fraction >= 0.55f && Fraction <= 0.70f);

    // Released, not pinned.
    TestFalse(TEXT("level is no longer pinned"), Subsys->GetLevel(K)->bPinned);

    // Releasing an absent key reports false rather than creating one.
    TestFalse(TEXT("release of an unknown key returns false"),
              Subsys->ReleaseLevel(TypeKey(TEXT("NoSuchType"))));

    return true;
}

// ----------------------------------------------------------------------------
// 3b — a pin RELEASED BEFORE its first advance still relaxes, never teleports (F3)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelReleaseBeforeFirstAdvanceTest,
    "RealisticSensors.Thermal.LevelRegistry.ReleaseBeforeFirstAdvance",
    TestFlags)
bool FRSThermalLevelReleaseBeforeFirstAdvanceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("Engine"));
    const double T0 = Subsys->GetThermalSeconds();

    // Pin, then release WITHOUT an intervening AdvanceLevels. PinLevel must have
    // stamped the clock — otherwise LastThermalSeconds is still < 0 and the next
    // advance takes the COLD-START branch, teleporting the level to T_eq and
    // destroying the pinned 90 °C the caller declared.
    Subsys->PinLevel(K, 90.0f);
    TestEqual(TEXT("pin stamped the clock"),
              Subsys->GetLevel(K)->LastThermalSeconds, T0, 1e-9);
    TestTrue(TEXT("release finds the level"), Subsys->ReleaseLevel(K));

    const float Tau_s = Subsys->GetLevel(K)->Mat.GetTauSeconds();
    float TauScale = -1.0f;
    const float TEq = ExpectedTEq(*Subsys, *Subsys->GetLevel(K), 90.0f, &TauScale);
    TestEqual(TEXT("no wind / no sources -> tau unscaled"), TauScale, 1.0f, 1e-3f);

    Subsys->AdvanceLevels(T0 + (double)Tau_s);

    const float TAfter = Subsys->GetLevel(K)->T_C;
    const float Fraction = (90.0f - TAfter) / (90.0f - TEq);
    TestTrue(*FString::Printf(TEXT("relaxes from the pin, no teleport (fraction %.4f; T=%.3f, T_eq=%.3f)"),
                              Fraction, TAfter, TEq),
             Fraction >= 0.55f && Fraction <= 0.70f);

    return true;
}

// ----------------------------------------------------------------------------
// 6 — SolveSteadyState's convergence test is gated by LEVELS, not just components
//     (F1). Red by construction against the pre-F1 code: with 0 dynamic components
//     MaxDelta was a max over the EMPTY set (0.0), so the very first iteration fell
//     under any tolerance and the solve reported converged=true with the level still
//     mid-transient. The first assertion below is that exact case.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelSolveGatesOnLevelsTest,
    "RealisticSensors.Thermal.LevelRegistry.SolveGatesOnLevels",
    TestFlags)
bool FRSThermalLevelSolveGatesOnLevelsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // No thermal components are registered on this fixture — the registry is empty
    // by construction, so the whole solve rests on the level.
    const FThermalLevelKey K = TypeKey(TEXT("Slab"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.Mat.ThermalInertia = EThermalInertia::Slow;   // tau = 14400 s: a long transient
        L.T_C = 200.0f;                                 // far from any plausible T_eq
        L.LastThermalSeconds = Subsys->GetThermalSeconds();  // warm, not cold-started
    }

    // One iteration, tight tolerance, small step: the level moves ~0.014 C, which is
    // ABOVE the tolerance, so the solve must NOT claim convergence.
    // Expected: the solve's own Warning for exactly that non-convergence, the case asserted below.
    AddExpectedMessagePlain(TEXT("SolveSteadyState did NOT converge in 1 iterations"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    const FThermalSolveReport R1 = Subsys->SolveSteadyState(/*MaxIterations*/ 1,
                                                            /*ToleranceC*/ 0.001f,
                                                            /*InternalStep_s*/ 1.0f);
    TestFalse(TEXT("a warm level mid-transient blocks convergence"), R1.bConverged);
    TestEqual(TEXT("the level counts as solved state"), R1.Components, 1);
    TestTrue(*FString::Printf(TEXT("the reported max delta comes from the level (%.5f)"),
                              R1.FinalMaxDelta_C),
             R1.FinalMaxDelta_C > 0.001f);

    // Generous iterations: the level relaxes and the solve converges on it.
    const FThermalSolveReport R2 = Subsys->SolveSteadyState(/*MaxIterations*/ 20000,
                                                            /*ToleranceC*/ 0.01f,
                                                            /*InternalStep_s*/ 60.0f);
    TestTrue(TEXT("the solve converges once the level settles"), R2.bConverged);
    TestEqual(TEXT("still counts the level"), R2.Components, 1);
    TestTrue(*FString::Printf(TEXT("the level actually moved off 200 C (now %.3f)"),
                              Subsys->GetLevel(K)->T_C),
             Subsys->GetLevel(K)->T_C < 100.0f);

    // Clock coherence: a solve leaves the level stamped at exactly the clock the
    // solve advanced to — no drift between the level's dt and the one thermal clock.
    TestEqual(TEXT("level clock == subsystem thermal clock"),
              Subsys->GetLevel(K)->LastThermalSeconds, Subsys->GetThermalSeconds(), 1e-9);

    return true;
}

// ----------------------------------------------------------------------------
// 4 — a never-advanced level COLD-STARTS at the FIXED POINT of T <- T_eq(T),
//     ignoring the 25 °C default
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelColdStartTest,
    "RealisticSensors.Thermal.LevelRegistry.ColdStart",
    TestFlags)
bool FRSThermalLevelColdStartTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // NOTE: the rig below was sized against the environment a world with no profile had before RS
    // ADR-0048 decision 12 (FThermalEnvironment's own defaults: air a constant 20 °C, sun gains 20/15,
    // sky openness 0.3). Under a default profile's values the fixed point and the one-shot sit 0.044
    // apart, inside the 0.05 guard, so the world is given that old environment explicitly: the
    // environment is incidental here, the separation is what the test needs.
    UThermalClimateProfile* RigClimate = NewObject<UThermalClimateProfile>(Fx.World);
    RigClimate->bOverride_AirTemperature = true;
    RigClimate->AirTemperature_C         = 20.0f;
    RigClimate->SolarBulkGain_C          = 20.0f;
    RigClimate->SolarSurfaceGain_C       = 15.0f;
    RigClimate->SkyOpenness              = 0.3f;
    Subsys->DefaultClimateProfile = RigClimate;

    const FThermalLevelKey K = TypeKey(TEXT("Concrete"));
    const FThermalLevel& Fresh = Subsys->GetOrCreateLevel(K);
    TestEqual(TEXT("fresh level defaults to 25 C"), Fresh.T_C, 25.0f);
    TestEqual(TEXT("fresh level has never advanced"), Fresh.LastThermalSeconds, -1.0, 1e-9);

    // T_eq LINEARIZES about the temperature you ask from, so the seed is the
    // fixed point of the map, iterated here rather than pasted. The one-shot from 25 °C is
    // computed alongside it purely so the assertion can say the two are separated: without
    // a gap this test would pass on the build without the path-free seed, which it exists to fence.
    int32 SeedPasses = 0;
    const float TEq     = ExpectedSeedTEq(*Subsys, Fresh, 25.0f, &SeedPasses);
    const float OneShot = ExpectedTEq(*Subsys, Fresh, 25.0f, nullptr);

    TestTrue(FString::Printf(
        TEXT("the rig separates the fixed point %.4f from the one-shot-from-25 %.4f "
             "(%d passes) — without a gap this test cannot fail"), TEq, OneShot, SeedPasses),
        FMath::Abs(TEq - OneShot) > 0.05f);
    TestTrue(FString::Printf(TEXT("the seed converged inside its budget (%d passes)"), SeedPasses),
             SeedPasses < 8);

    TestEqual(TEXT("advance count"), Subsys->AdvanceLevels(500.0), 1);
    TestEqual(TEXT("cold start lands on the FIXED POINT of T <- T_eq(T)"),
              Subsys->GetLevel(K)->T_C, TEq, 1e-3f);
    TestEqual(TEXT("clock recorded"), Subsys->GetLevel(K)->LastThermalSeconds, 500.0, 1e-9);

    // F2 — the authored bias lifts T_eq: with no ground and no air coupling (this level has
    // neither), T_eq = T_env + dSolar + BulkTempOffset_C exactly — the offset is a source in
    // the blend since the ADR-0033 fix, and a slab with no extra weight keeps all of it.
    const FThermalLevelKey KOff = TypeKey(TEXT("Skin"));
    FThermalLevel& Biased = Subsys->GetOrCreateLevel(KOff);
    Biased.Mat.BulkTempOffset_C = 5.0f;
    // Iterated, like the seed. The offset rides INSIDE the iteration (it shifts
    // T_C, which is the next pass's linearisation point), so it is not simply +5 on the
    // unbiased fixed point; that is why the counterfactual below subtracts 5 from THIS.
    const float TEqBiased = ExpectedSeedTEq(*Subsys, Biased, 25.0f, nullptr);
    const float TEqUnbiased = TEqBiased - 5.0f;

    Subsys->AdvanceLevels(600.0);
    TestEqual(TEXT("cold start honours BulkTempOffset_C"),
              Subsys->GetLevel(KOff)->T_C, TEqBiased, 1e-3f);
    TestTrue(TEXT("the offset actually moved the result"),
             FMath::Abs(TEqBiased - TEqUnbiased) > 1.0f);

    return true;
}

// ----------------------------------------------------------------------------
// 4b — a fixed-temperature material HOLDS through an advance (F2a)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelFixedTemperatureTest,
    "RealisticSensors.Thermal.LevelRegistry.FixedTemperature",
    TestFlags)
bool FRSThermalLevelFixedTemperatureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // Skin in stencil mode, the sky LWIR background: no dynamics, no relaxation.
    const FThermalLevelKey K = TypeKey(TEXT("Skin"));
    FThermalLevel& L = Subsys->GetOrCreateLevel(K);
    L.Mat.bFixedTemperature  = true;
    L.Mat.FixedTemperature_C = 37.0f;

    float MaxDelta = -1.0f;
    TestEqual(TEXT("advance count"), Subsys->AdvanceLevels(100.0, &MaxDelta), 1);
    TestEqual(TEXT("holds the authored value"), Subsys->GetLevel(K)->T_C, 37.0f);
    TestEqual(TEXT("held state contributes no convergence delta"), MaxDelta, 0.0f);

    // ... and keeps holding it across a long span, rather than relaxing toward T_eq.
    Subsys->AdvanceLevels(100.0 + 100000.0, &MaxDelta);
    TestEqual(TEXT("still held after a long span"), Subsys->GetLevel(K)->T_C, 37.0f);
    TestEqual(TEXT("still no delta"), MaxDelta, 0.0f);
    TestEqual(TEXT("but the clock was consumed"),
              Subsys->GetLevel(K)->LastThermalSeconds, 100100.0, 1e-6);

    return true;
}

// ----------------------------------------------------------------------------
// 5 — a frozen clock changes nothing (dt 0 after the cold start)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelFrozenClockTest,
    "RealisticSensors.Thermal.LevelRegistry.FrozenClock",
    TestFlags)
bool FRSThermalLevelFrozenClockTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("Steel"));
    Subsys->GetOrCreateLevel(K);

    Subsys->AdvanceLevels(500.0);
    const float TAfterColdStart = Subsys->GetLevel(K)->T_C;

    // Same thermal seconds -> dt 0 -> the level must not move.
    Subsys->AdvanceLevels(500.0);
    TestEqual(TEXT("a frozen clock leaves the level unchanged"),
              Subsys->GetLevel(K)->T_C, TAfterColdStart);

    Subsys->AdvanceLevels(500.0);
    TestEqual(TEXT("still unchanged on a third frozen advance"),
              Subsys->GetLevel(K)->T_C, TAfterColdStart);

    return true;
}


// ----------------------------------------------------------------------------
// 7 — the KEY's authored SkyViewFactor is what AdvanceLevels uses for F_sky
//     (Task 8 / contract §4). Neutralization: hard-code In.FSky back to a
//     constant in AdvanceLevels and the "0.2 and 1.0 disagree" assertion fails.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelSkyViewFactorTest,
    "RealisticSensors.Thermal.LevelRegistry.SkyViewFactor",
    TestFlags)
bool FRSThermalLevelSkyViewFactorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // The whole effect needs a sky COLDER than the air — otherwise "how much sky this
    // surface sees" changes nothing and the test would pass vacuously.
    const FThermalEnvironment Env = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    TestTrue(*FString::Printf(TEXT("fixture sky is colder than air (sky %.1f < air %.1f)"),
                              Env.SkyTemperature_C, Env.AirTemperature_C),
             Env.SkyTemperature_C < Env.AirTemperature_C - 1.0f);

    // Two levels identical in every other respect.
    const FThermalLevelKey KLow  = TypeKey(TEXT("Sheltered"));
    const FThermalLevelKey KOpen = TypeKey(TEXT("OpenGround"));
    Subsys->GetOrCreateLevel(KLow).Mat.SkyViewFactor  = 0.2f;
    Subsys->GetOrCreateLevel(KOpen).Mat.SkyViewFactor = 1.0f;

    // Expectations from the SAME pure equilibrium the registry calls, iterated to the seed's
    // fixed point (a single evaluation from 25 C is a property of the path, not
    // of F_sky, and this pair's F_sky 1.0 row moved 2.87 C when the seed stopped being one).
    const float ExpLow  = ExpectedSeedTEq(*Subsys, *Subsys->GetLevel(KLow),  25.0f, nullptr);
    const float ExpOpen = ExpectedSeedTEq(*Subsys, *Subsys->GetLevel(KOpen), 25.0f, nullptr);

    TestEqual(TEXT("advance count"), Subsys->AdvanceLevels(100.0), 2);
    TestEqual(TEXT("F_sky 0.2 cold-starts at its own T_eq"),
              Subsys->GetLevel(KLow)->T_C, ExpLow, 1e-3f);
    TestEqual(TEXT("F_sky 1.0 cold-starts at its own T_eq"),
              Subsys->GetLevel(KOpen)->T_C, ExpOpen, 1e-3f);

    // The load-bearing half: the two DISAGREE, and the more sky-exposed one is colder.
    TestTrue(*FString::Printf(TEXT("more sky exposure -> colder (F_sky 1.0: %.3f < F_sky 0.2: %.3f)"),
                              Subsys->GetLevel(KOpen)->T_C, Subsys->GetLevel(KLow)->T_C),
             Subsys->GetLevel(KOpen)->T_C < Subsys->GetLevel(KLow)->T_C - 0.5f);

    return true;
}

// ----------------------------------------------------------------------------
// 8 — ColdStartLevels re-seeds RELEASED levels at T_eq and leaves pins alone
//     (Task 8 / contract §§5/6). Neutralization: drop the LastThermalSeconds = -1
//     line from ColdStartLevels and the released level stays at 200 °C, failing
//     the first assertion; skip the `bPinned` continue and the pin assertion fails.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelColdStartLevelsTest,
    "RealisticSensors.Thermal.LevelRegistry.ColdStartLevels",
    TestFlags)
bool FRSThermalLevelColdStartLevelsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey KFree = TypeKey(TEXT("Slab"));
    const FThermalLevelKey KHeld = TypeKey(TEXT("Engine"));

    // A released level parked far from any plausible T_eq, and WARM (already advanced)
    // so it is not sitting on the cold-start branch by accident.
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(KFree);
        L.Mat.ThermalInertia = EThermalInertia::Slow;      // tau 14400 s: it will not drift there on its own
        L.T_C                = 200.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }
    Subsys->PinLevel(KHeld, 90.0f);

    // The re-seed is the fixed point, iterated FROM the parked 200 °C because
    // that is where the seed starts. It is the same number the fixed point from 25 °C or
    // from any other path gives; the FixedPoint test below is what asserts that.
    const float ExpFree = ExpectedSeedTEq(*Subsys, *Subsys->GetLevel(KFree), 200.0f, nullptr);
    TestTrue(TEXT("T_eq is nowhere near the parked 200 C"), ExpFree < 150.0f);

    Subsys->ColdStartLevels();

    TestEqual(TEXT("the released level re-seeds at its path-free T_eq fixed point"),
              Subsys->GetLevel(KFree)->T_C, ExpFree, 1e-3f);
    TestEqual(TEXT("the pinned level keeps its pin"), Subsys->GetLevel(KHeld)->T_C, 90.0f);
    TestTrue(TEXT("the pinned level is still pinned"), Subsys->GetLevel(KHeld)->bPinned);
    TestEqual(TEXT("cold start stamped the clock"),
              Subsys->GetLevel(KFree)->LastThermalSeconds, Subsys->GetThermalSeconds(), 1e-9);

    return true;
}

// ----------------------------------------------------------------------------
// 8b — the cold start reaches a PATH-FREE fixed point.
//
//      The incident (2026-09-09): both seed sites evaluated the equilibrium ONCE, and
//      ComputeEquilibrium_C linearises h_r = 4·ε·σ·T_m³ about mean(T_self, T_air) — so the
//      seed depended on where the level happened to sit when someone asked. Measured on the
//      pre-fix build: 3.383 → 2.893 °C on a second cold start from the first's answer, 0.5 °C
//      between two 02:00 anchors in S07's hourly sweep, +0.738 °C on S14's Stone level when
//      only the sun RIG changed. `ColdStartLevels`' doc claimed "a clean steady snapshot for
//      that hour" throughout.
//
//      Neutralization: revert SeedLevelAtEquilibrium to a single pass (or set its cap to 1)
//      and (a) and (b) both go red — measured separations are printed in the messages so a
//      future reader can see the rig still has teeth.
//
//      UNRUN: the cap Warning is NOT exercised. Making it fire needs a
//      map with |dT_eq/dT_self| >= 1, and the last block below measures why no such stand-in
//      is cheap — the derivative carries a factor h_c·h_r/(h_c+h_r)² ≤ ¼ times the air/sky
//      gap over T_m in kelvin, so reaching 1 would need a ~800 K gap. The Warning's only
//      test is that block's argument; if it ever fires in a stage log, the argument is what
//      is wrong, not the level.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelColdStartFixedPointTest,
    "RealisticSensors.Thermal.LevelRegistry.ColdStartFixedPoint",
    TestFlags)
bool FRSThermalLevelColdStartFixedPointTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // ---- (a) two paths into the SAME physics land on the same seed -----------------
    // Two keys differing ONLY by name: same default FMaterialThermal, same (absent) probe,
    // so they resolve identical inputs and any difference in the seed is path, not physics.
    const FThermalLevelKey KCold = TypeKey(TEXT("SlabFrom25"));
    const FThermalLevelKey KWarm = TypeKey(TEXT("SlabFrom60"));
    Subsys->GetOrCreateLevel(KCold).T_C = 25.0f;
    {
        FThermalLevel& W = Subsys->GetOrCreateLevel(KWarm);
        W.T_C = 60.0f;
        W.LastThermalSeconds = -1.0;   // both are on the cold-start branch
    }

    // What the OLD one-shot would have produced from each, so the message can state the
    // spread this test closes. Computed, not pasted.
    const float OneShotFrom25 = ExpectedTEq(*Subsys, *Subsys->GetLevel(KCold), 25.0f, nullptr);
    const float OneShotFrom60 = ExpectedTEq(*Subsys, *Subsys->GetLevel(KWarm), 60.0f, nullptr);
    const float OldSpread     = FMath::Abs(OneShotFrom60 - OneShotFrom25);

    Subsys->AdvanceLevels(100.0);

    const float TCold = Subsys->GetLevel(KCold)->T_C;
    const float TWarm = Subsys->GetLevel(KWarm)->T_C;

    TestTrue(FString::Printf(
        TEXT("the rig separates the two paths under the OLD one-shot seed (%.4f from 25 C vs "
             "%.4f from 60 C, spread %.4f) — without that gap this assertion is vacuous"),
        OneShotFrom25, OneShotFrom60, OldSpread),
        OldSpread > 0.05f);
    TestEqual(FString::Printf(
        TEXT("a seed from 25 C and a seed from 60 C reach the SAME fixed point (%.5f vs %.5f)"),
        TCold, TWarm),
        TCold, TWarm, 1e-3f);

    // ...and it IS the fixed point the mirror computes, not merely a shared value.
    int32 Passes = 0;
    const float Expected = ExpectedSeedTEq(*Subsys, *Subsys->GetLevel(KCold), 25.0f, &Passes);
    TestEqual(FString::Printf(TEXT("...the fixed point itself (%d passes)"), Passes),
              TCold, Expected, 1e-3f);

    // ---- (b) a second cold start moves nothing (idempotent) ------------------------
    Subsys->ColdStartLevels();
    const float TAfterSecond = Subsys->GetLevel(KCold)->T_C;
    Subsys->ColdStartLevels();
    const float TAfterThird  = Subsys->GetLevel(KCold)->T_C;

    TestEqual(FString::Printf(
        TEXT("a second cold start leaves the level where it was (%.5f -> %.5f)"),
        TCold, TAfterSecond),
        TAfterSecond, TCold, 1e-3f);
    TestEqual(FString::Printf(
        TEXT("...and a third (%.5f -> %.5f)"), TAfterSecond, TAfterThird),
        TAfterThird, TAfterSecond, 1e-3f);

    // ---- (c) a pinned level is untouched by any of it ------------------------------
    const FThermalLevelKey KPin = TypeKey(TEXT("Engine"));
    Subsys->PinLevel(KPin, 90.0f);
    Subsys->ColdStartLevels();
    TestEqual(TEXT("a pinned level keeps its pin through a cold start"),
              Subsys->GetLevel(KPin)->T_C, 90.0f);
    TestTrue(TEXT("...and is still pinned"), Subsys->GetLevel(KPin)->bPinned);

    // NOTE: the pin fence lives in the CALLERS — ColdStartLevels skips pinned keys and
    // AdvanceLevels returns early on them. SeedLevelAtEquilibrium called directly on a
    // pinned level WOULD overwrite its T_C, deliberately: it is the seed, not the policy.

    // ---- (d') the contraction argument the helper's convergence rests on -----------
    // Measure dT_eq/dT_self at the seed. The helper's header argues this is well under 1 for
    // any physically-reachable air/sky pair; measuring it is what turns that argument into
    // something a build can lose.
    {
        const FThermalLevel& L = *Subsys->GetLevel(KCold);
        const float Hi = ExpectedTEq(*Subsys, L, TCold + 5.0f, nullptr);
        const float Lo = ExpectedTEq(*Subsys, L, TCold - 5.0f, nullptr);
        const float Slope = (Hi - Lo) / 10.0f;
        TestTrue(FString::Printf(
            TEXT("the equilibrium map is a contraction at the seed (dT_eq/dT_self = %+.5f, "
                 "i.e. each pass cuts the error ~%.0fx)"), Slope,
            FMath::Abs(Slope) > KINDA_SMALL_NUMBER ? 1.0f / FMath::Abs(Slope) : 0.0f),
            FMath::Abs(Slope) < 1.0f);
    }

    // ...and the same, on the PURE function, at the nastiest corner an inhabited scene can
    // reach: a −40 °C polar night under a cloudless sky, and a +40 °C desert noon. If either
    // of these ever approached 1, the 8-pass cap would be the thing standing between a stage
    // and a wrong level — which is exactly what its Warning says.
    {
        auto SlopeAt = [](float Air, float Sky, float DSolar) -> float
        {
            auto At = [&](float TSelf)
            {
                FThermalEqInputs In;
                In.TSelfC = TSelf; In.AirC = Air; In.SkyC = Sky; In.FSky = 1.0f;
                In.Eps = 0.95f; In.HcNaturalWPerM2K = 4.0f; In.VRelMps = 0.0f;
                In.DeltaSolarC = DSolar;
                return ComputeEquilibrium_C(In, nullptr);
            };
            return (At(Air + 20.0f) - At(Air - 20.0f)) / 40.0f;
        };
        const float SPolar  = SlopeAt(-40.0f, -60.0f, 0.0f);
        const float SDesert = SlopeAt(40.0f, 8.0f, 60.0f);
        TestTrue(FString::Printf(
            TEXT("polar night is a contraction (dT_eq/dT_self = %+.5f)"), SPolar),
            FMath::Abs(SPolar) < 0.25f);
        TestTrue(FString::Printf(
            TEXT("desert noon is a contraction (dT_eq/dT_self = %+.5f)"), SDesert),
            FMath::Abs(SDesert) < 0.25f);
    }

    return true;
}

// ----------------------------------------------------------------------------
// 9 — RemoveLevel forgets a key entirely (Task 8 / contract §5). Neutralization:
//     make RemoveLevel return true without removing and the count assertions fail.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelRemoveTest,
    "RealisticSensors.Thermal.LevelRegistry.RemoveLevel",
    TestFlags)
bool FRSThermalLevelRemoveTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey KA = TypeKey(TEXT("Asphalt"));
    const FThermalLevelKey KB = TypeKey(TEXT("Concrete"));
    Subsys->GetOrCreateLevel(KA);
    Subsys->GetOrCreateLevel(KB);
    TestEqual(TEXT("two levels registered"), Subsys->GetLevelCount(), 2);

    TestTrue(TEXT("removing a present key returns true"), Subsys->RemoveLevel(KA));
    TestEqual(TEXT("the count drops"), Subsys->GetLevelCount(), 1);
    TestNull(TEXT("the removed key no longer resolves"), Subsys->GetLevel(KA));
    TestNotNull(TEXT("the other key is untouched"), Subsys->GetLevel(KB));

    TestFalse(TEXT("removing an absent key returns false"), Subsys->RemoveLevel(KA));
    TestFalse(TEXT("removing a never-created key returns false"),
              Subsys->RemoveLevel(TypeKey(TEXT("NoSuchType"))));
    TestEqual(TEXT("a failed remove creates nothing"), Subsys->GetLevelCount(), 1);

    return true;
}


// ----------------------------------------------------------------------------
// 10 — RegisterLevel's RE-SEED rule (contract §5). A rescan is release-then-apply
//      and reaches any cosmetic tag edit, so a re-register PRESERVES the stored
//      temperature — unless the incoming material differs in a LEVEL-CONSUMED
//      field, in which case the stored value describes physics that no longer
//      applies and the next advance must seed at the NEW T_eq. A pin outranks
//      the edit either way.
//
//      Neutralization: drop the `!Level.Mat.LevelEquals(Mat)` branch from
//      UThermalWorldSubsystem::RegisterLevel and ONLY this test goes red — the
//      offset case keeps the stale 200 C.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelReRegisterReseedTest,
    "RealisticSensors.Thermal.LevelRegistry.ReRegisterReseed",
    TestFlags)
bool FRSThermalLevelReRegisterReseedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    FMaterialThermal Base;   // struct defaults; BulkTempOffset_C = 0

    // --- (a) a LEVEL-CONSUMED change re-seeds --------------------------------
    const FThermalLevelKey KOff = TypeKey(TEXT("Slab"));
    Subsys->RegisterLevel(KOff, Base, FVector::ZeroVector);
    {
        // Park it far from any plausible T_eq and mark it as already advanced, so
        // nothing but the re-seed rule can move it.
        FThermalLevel& L = Subsys->GetOrCreateLevel(KOff);
        L.T_C                = 200.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }

    FMaterialThermal Offset = Base;
    Offset.BulkTempOffset_C = 15.0f;
    TestFalse(TEXT("an offset change IS a level change"), Base.LevelEquals(Offset));

    Subsys->RegisterLevel(KOff, Offset, FVector::ZeroVector);
    TestEqual(TEXT("the re-seed sentinel is armed"),
              Subsys->GetLevel(KOff)->LastThermalSeconds, -1.0, 1e-9);

    // Iterated from the parked 200 C, which is where the re-seed starts.
    const float TEqNew = ExpectedSeedTEq(*Subsys, *Subsys->GetLevel(KOff), 200.0f, nullptr);
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + 1.0);
    TestEqual(TEXT("it seeds at the NEW material's T_eq, not the stale 200 C"),
              Subsys->GetLevel(KOff)->T_C, TEqNew, 1e-3f);
    TestTrue(TEXT("and the authored offset actually moved it off the old value"),
             FMath::Abs(Subsys->GetLevel(KOff)->T_C - 200.0f) > 100.0f);

    // --- (b) a micro-variation-only change PRESERVES the stored heat ---------
    const FThermalLevelKey KNoise = TypeKey(TEXT("Rock"));
    Subsys->RegisterLevel(KNoise, Base, FVector::ZeroVector);
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(KNoise);
        L.T_C                = 200.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }

    FMaterialThermal Noisy = Base;
    Noisy.NoiseAmplitude_C = 6.0f;   // per-pixel only — no level reads it
    Noisy.CurvatureGain    = 1.5f;
    TestTrue(TEXT("micro-variation is NOT a level change"), Base.LevelEquals(Noisy));

    Subsys->RegisterLevel(KNoise, Noisy, FVector::ZeroVector);
    TestNotEqual(TEXT("no re-seed sentinel"),
                 Subsys->GetLevel(KNoise)->LastThermalSeconds, -1.0);
    TestEqual(TEXT("its stored heat survives a curv/noise-only re-tag"),
              Subsys->GetLevel(KNoise)->T_C, 200.0f);
    TestEqual(TEXT("but the new material IS stored"),
              Subsys->GetLevel(KNoise)->Mat.NoiseAmplitude_C, 6.0f);

    // --- (c) a PIN outranks a level-consumed change --------------------------
    const FThermalLevelKey KPin = TypeKey(TEXT("Engine"));
    Subsys->PinLevel(KPin, 90.0f);
    Subsys->RegisterLevel(KPin, Offset, FVector::ZeroVector);
    TestTrue(TEXT("still pinned after a re-register"), Subsys->GetLevel(KPin)->bPinned);
    TestEqual(TEXT("still holding its pin"), Subsys->GetLevel(KPin)->T_C, 90.0f);
    TestNotEqual(TEXT("a pinned level is never re-seeded"),
                 Subsys->GetLevel(KPin)->LastThermalSeconds, -1.0);
    TestEqual(TEXT("its material was updated all the same"),
              Subsys->GetLevel(KPin)->Mat.BulkTempOffset_C, 15.0f);

    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + 3600.0);
    TestEqual(TEXT("and it keeps holding the pin across an advance"),
              Subsys->GetLevel(KPin)->T_C, 90.0f);

    return true;
}

// ----------------------------------------------------------------------------
// 10b — FixedTemperature_C is level identity only for a FIXED material (testbed 2.1i, FIXME
//       fix). AdvanceLevels reads it only under bFixedTemperature, so an edit of it on a
//       material that is not fixed must not cost the level its stored heat: LevelEquals is
//       true, LevelHash agrees (one pooled inline MID and one level), and RegisterLevel neither
//       arms the cold start nor clears the deep seed. Every OTHER level field stays identity
//       for a fixed material too: a held level still publishes its blend state (dilution, tau)
//       from eps, alpha, the sky-view factor, P and the air scale, and seeds its ground from them.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelUnusedFixedTemperatureTest,
    "RealisticSensors.Thermal.LevelRegistry.ReRegisterKeepsHeatOnUnusedFixedTemperature",
    TestFlags)
bool FRSThermalLevelUnusedFixedTemperatureTest::RunTest(const FString& Parameters)
{
    // --- (a) not fixed: FixedTemperature_C is not identity ---------------------
    FMaterialThermal Free;                       // struct defaults: not fixed, FixedTemperature_C 20
    FMaterialThermal FreeEdited = Free;
    FreeEdited.FixedTemperature_C = 55.0f;       // a field no level reads while not fixed
    TestTrue(TEXT("not fixed: an unused FixedTemperature_C edit is NOT a level change"),
             Free.LevelEquals(FreeEdited));
    TestTrue(TEXT("not fixed: ...and the two hash alike (one pooled MID, one level)"),
             Free.LevelHash() == FreeEdited.LevelHash());

    // --- (b) fixed: it is ----------------------------------------------------------
    FMaterialThermal Held = Free;
    Held.bFixedTemperature = true;
    Held.FixedTemperature_C = 37.0f;
    FMaterialThermal HeldEdited = Held;
    HeldEdited.FixedTemperature_C = 55.0f;
    TestFalse(TEXT("fixed: a FixedTemperature_C edit IS a level change"), Held.LevelEquals(HeldEdited));
    TestFalse(TEXT("fixed and not fixed are different levels"), Held.LevelEquals(Free));
    {
        // Fixed at the default temperature against not fixed at it: still bFixed apart.
        FMaterialThermal HeldAtDefault = Free;
        HeldAtDefault.bFixedTemperature = true;
        TestFalse(TEXT("fixed at 20 and not fixed (20 unused) are different levels"),
                  HeldAtDefault.LevelEquals(Free));
    }

    // --- (c) every other level field is identity for a fixed material too ------------
    {
        auto Differs = [&](const TCHAR* What, TFunctionRef<void(FMaterialThermal&)> Edit)
        {
            FMaterialThermal B = Held;
            Edit(B);
            TestFalse(*FString::Printf(TEXT("fixed: a %s edit is a level change"), What), Held.LevelEquals(B));
        };
        Differs(TEXT("Emissivity"),               [](FMaterialThermal& M) { M.Emissivity = 0.5f; });
        Differs(TEXT("SolarAbsorptivity"),        [](FMaterialThermal& M) { M.SolarAbsorptivity = 0.2f; });
        Differs(TEXT("ThermalInertia"),           [](FMaterialThermal& M) { M.ThermalInertia = EThermalInertia::Slow; });
        Differs(TEXT("BulkTempOffset_C"),         [](FMaterialThermal& M) { M.BulkTempOffset_C = 3.0f; });
        Differs(TEXT("SkyViewFactor"),            [](FMaterialThermal& M) { M.SkyViewFactor = 0.25f; });
        Differs(TEXT("GroundThermalInertia_tiu"), [](FMaterialThermal& M) { M.GroundThermalInertia_tiu = 1200.0f; });
        Differs(TEXT("AirCouplingScale"),         [](FMaterialThermal& M) { M.AirCouplingScale = 4.0f; });
    }

    // --- (d) the registry: the stored heat survives the unused edit ---------------
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("UnusedFixedT"));
    Subsys->RegisterLevel(K, Free, FVector::ZeroVector);
    {
        // Parked far from any T_eq, already advanced, ground seeded: only the re-seed rule moves it.
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.T_C                = 200.0f;
        L.T_deep_C           = 150.0f;
        L.bDeepSeeded        = true;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }
    Subsys->RegisterLevel(K, FreeEdited, FVector::ZeroVector);
    const FThermalLevel* L = Subsys->GetLevel(K);
    if (!TestNotNull(TEXT("the level exists"), L)) { return false; }
    TestNotEqual(TEXT("no cold-start sentinel"), L->LastThermalSeconds, -1.0);
    TestTrue(TEXT("the deep seed is kept"), L->bDeepSeeded);
    TestEqual(TEXT("the stored surface heat survives"), L->T_C, 200.0f);
    TestEqual(TEXT("the stored deep heat survives"), L->T_deep_C, 150.0f);
    TestEqual(TEXT("the new material IS stored"), L->Mat.FixedTemperature_C, 55.0f);

    // The control: the same edit on a FIXED level re-arms it (the held value changed).
    const FThermalLevelKey KHeld = TypeKey(TEXT("UsedFixedT"));
    Subsys->RegisterLevel(KHeld, Held, FVector::ZeroVector);
    Subsys->GetOrCreateLevel(KHeld).LastThermalSeconds = Subsys->GetThermalSeconds();
    Subsys->RegisterLevel(KHeld, HeldEdited, FVector::ZeroVector);
    TestEqual(TEXT("fixed: the edit arms the cold-start sentinel"),
              Subsys->GetLevel(KHeld)->LastThermalSeconds, -1.0, 1e-9);
    return true;
}

// ----------------------------------------------------------------------------
// 10c — the pooled inline MID reads only what its key carries (testbed 2.1i review of 10b). Since
//       10b, non-fixed inline overrides that differ only in FixedTemperature_C share one key and
//       one MID, built from the FIRST caller's material. Had that MID taken the caller's raw
//       FixedTemperature_C, a NaN or ±Inf in that unused field would render NaN on every valid
//       peer (`Lerp(a, NaN, 0)` is NaN, and so is `0·Inf`). It takes DefaultFixedTemperature_C
//       for a material that is not fixed, and the authored value for one that is.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalInlineMIDUnusedFixedTemperatureTest,
    "RealisticSensors.Thermal.LevelRegistry.InlineMIDIgnoresUnusedFixedTemperature",
    TestFlags)
bool FRSThermalInlineMIDUnusedFixedTemperatureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) -- "
                      "no MID can be minted, so this test would prove nothing."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    auto FixedTParam = [](UMaterialInstanceDynamic* MID)
    {
        return MID ? MID->K2_GetScalarParameterValue(TEXT("FixedTemperature_C")) : -999.0f;
    };

    struct FCase { const TCHAR* What; float Poison; float Emissivity; };
    const FCase Cases[] = {
        { TEXT("NaN"),  std::numeric_limits<float>::quiet_NaN(), 0.91f },
        { TEXT("+Inf"), std::numeric_limits<float>::infinity(),  0.92f },
        { TEXT("-Inf"), -std::numeric_limits<float>::infinity(), 0.93f },
    };
    for (const FCase& C : Cases)
    {
        // A distinct emissivity per case, so each case mints its own key with the poisoned
        // material FIRST.
        FMaterialThermal Poisoned;
        Poisoned.Emissivity = C.Emissivity;
        Poisoned.FixedTemperature_C = C.Poison;
        FMaterialThermal Valid = Poisoned;
        Valid.FixedTemperature_C = FMaterialThermal::DefaultFixedTemperature_C;
        TestTrue(*FString::Printf(TEXT("%s: the two share one key"), C.What), Poisoned.LevelHash() == Valid.LevelHash());

        UMaterialInstanceDynamic* First  = Sensor->GetOrCreateInlineMID(Poisoned);
        UMaterialInstanceDynamic* Second = Sensor->GetOrCreateInlineMID(Valid);
        if (!TestNotNull(*FString::Printf(TEXT("%s: a MID was minted"), C.What), First)) { return false; }
        TestTrue(*FString::Printf(TEXT("%s: ...and the valid peer shares it"), C.What), First == Second);
        const float P = FixedTParam(First);
        TestTrue(*FString::Printf(TEXT("%s first: the shared MID's FixedTemperature_C is the default 20, not %.9g"), C.What, P),
                 P == FMaterialThermal::DefaultFixedTemperature_C);
        TestEqual(*FString::Printf(TEXT("%s first: the shared MID is not fixed"), C.What),
                  First->K2_GetScalarParameterValue(TEXT("IsFixed")), 0.0f);
    }

    // A FIXED material keeps its own held temperature.
    {
        FMaterialThermal Held;
        Held.Emissivity = 0.94f;
        Held.bFixedTemperature = true;
        Held.FixedTemperature_C = 37.0f;
        UMaterialInstanceDynamic* MID = Sensor->GetOrCreateInlineMID(Held);
        if (!TestNotNull(TEXT("fixed: a MID was minted"), MID)) { return false; }
        TestEqual(TEXT("fixed: the MID holds the authored 37"), FixedTParam(MID), 37.0f);
        TestEqual(TEXT("fixed: the MID is fixed"), MID->K2_GetScalarParameterValue(TEXT("IsFixed")), 1.0f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 13 — pin_thermal_level refuses an actor_override key that nothing renders (H8d/H8e)
//
// The RPC creates a level for ANY actor_override key. On an actor carrying a
// non-directional UThermalObjectComponent that level is a pin on a number no pixel
// reads (H8b: the component owns the rendered temperature), and the next rescan
// deletes it — so the client's declared temperature vanishes with nothing tying the
// two events together. Refusing at pin time is the only place that can say WHY.
//
// H8e made the guard THE level-ownership predicate rather than half of it. The bind
// path owns a level iff no component AND no data texture that LOADS holds the
// temperature, so an actor bound to a working RS_ThermalTex= texture is refused too
// (case d) — before, its pin was accepted and silently deleted by the next rescan.
// Case (e) covers the owner lookup itself: a directional component (the sun) owns no
// surface, but it must not HIDE a non-directional one behind it.
// The refusals carry RS error code -32008 ThermalLevelOwnedElsewhere, not the generic
// -32602: the parameters were well formed, the WORLD said no (cf. -32005/-32007).
//
// This test calls the REAL handler through USensorApiSubsystem::InvokeMethod. A fence
// that re-implemented the predicate would pass even if the handler stopped consulting
// it (mind: a green check is a claim about the check).
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalActorOverridePinGuardTest,
    "RealisticSensors.Thermal.LevelRegistry.ActorOverridePinGuard",
    TestFlags)
bool FRSThermalActorOverridePinGuardTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api)
    {
        AddError(TEXT("USensorApiSubsystem not present on the transient test world "
                      "-- the pin RPC cannot be invoked, so this test proves nothing."));
        return false;
    }

    auto Pin = [Api](const FString& Name, double TempC, int32& OutCode, FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("actor_override"));
        P->SetStringField(TEXT("name"), Name);
        P->SetNumberField(TEXT("temp_c"), TempC);
        return Api->InvokeMethod(TEXT("pin_thermal_level"), P, OutCode, OutMsg);
    };

    auto ActorOverrideKey = [](const AActor* A)
    {
        return RS::Thermal::MakeActorOverrideKey(A);
    };

    // --- (a) POSITIVE CONTROL: a bare actor still takes a pin -----------------
    // Without this, "refused" below could just mean the guard refuses everything,
    // or that the key never resolved to an actor at all.
    AStaticMeshActor* Bare = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!Bare) { AddError(TEXT("Failed to spawn the bare AStaticMeshActor.")); return false; }
    {
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Pin(Bare->GetName(), 90.0, Code, Msg);
        TestTrue(TEXT("a: a component-less actor_override pin is accepted"), R.IsValid());
        TestEqual(TEXT("a: no error code"), Code, 0);
        TestTrue(TEXT("a: the level exists after the pin"),
                 Subsys->GetLevel(ActorOverrideKey(Bare)) != nullptr);
    }

    // --- (b) REFUSED: the actor's component owns the rendered temperature -----
    AStaticMeshActor* Owned = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!Owned) { AddError(TEXT("Failed to spawn the component-bearing AStaticMeshActor.")); return false; }
    {
        UThermalObjectComponent* Comp = NewObject<UThermalObjectComponent>(Owned);
        Comp->Temperature_C = 40.0f;
        Owned->AddInstanceComponent(Comp);
        Comp->RegisterComponent();
        TestTrue(TEXT("b: the component counts as a temperature owner"),
                 UThermalSensor::FindTemperatureOwningComponent(Owned) != nullptr);

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Pin(Owned->GetName(), 90.0, Code, Msg);
        TestFalse(TEXT("b: the pin is REFUSED"), R.IsValid());
        TestEqual(TEXT("b: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
        // The message must tell the caller what to do instead, by RPC name -- an error
        // that only says "no" sends the client back to the same call with a new number.
        TestTrue(TEXT("b: the refusal names the RPC that sets a component's temperature"),
                 Msg.Contains(TEXT("set_actor_tags")));
        TestTrue(TEXT("b: and the tag that carries it"),
                 Msg.Contains(TEXT("RS_ThermalSource=")));
        TestTrue(TEXT("b: no level was minted by the refused pin"),
                 Subsys->GetLevel(ActorOverrideKey(Owned)) == nullptr);
    }

    // --- (c) a key naming NO actor is still pinnable ---------------------------
    // Pinning ahead of a spawn is legal (contract section 5) and the guard must not
    // turn "I cannot find that actor" into a refusal.
    {
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Pin(TEXT("NoSuchActor_H8d"), 90.0, Code, Msg);
        TestTrue(TEXT("c: a pin on an absent actor is still accepted"), R.IsValid());
        TestEqual(TEXT("c: no error code"), Code, 0);
    }

    // --- (d) REFUSED: a data texture that LOADS owns the temperature (H8e) -----
    // The texels carry T per pixel, so the binding owns no level (H8c) and the next
    // rescan removes one exactly as it does for the component case. An engine texture
    // is used because the tag has to actually RESOLVE — a path that fails to load is
    // indistinguishable from no tag at pin time and is accepted by design.
    {
        const TCHAR* TexPath = TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture");
        if (!LoadObject<UTexture>(nullptr, TexPath))
        {
            AddError(FString::Printf(
                TEXT("[d] %s did not load -- the texture case would read as 'no texture tag' "
                     "and pass for the wrong reason."), TexPath));
            return false;
        }
        AStaticMeshActor* Textured = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!Textured) { AddError(TEXT("Failed to spawn the texture-tagged AStaticMeshActor.")); return false; }
        Textured->Tags.Add(FName(*FString::Printf(TEXT("RS_ThermalTex=%s"), TexPath)));

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Pin(Textured->GetName(), 90.0, Code, Msg);
        TestFalse(TEXT("d: the pin on a texture-bound actor is REFUSED"), R.IsValid());
        TestEqual(TEXT("d: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
        TestTrue(TEXT("d: the refusal names the texture, not a component"),
                 Msg.Contains(TEXT("thermal data texture")));
        TestTrue(TEXT("d: no level was minted by the refused pin"),
                 Subsys->GetLevel(ActorOverrideKey(Textured)) == nullptr);
    }

    // --- (e) a DIRECTIONAL component must not hide a non-directional one (H8e) --
    // FindComponentByClass returns whichever component the actor's OwnedComponents set
    // yields first, and the old test was "the first component, if it is non-directional"
    // — so an actor carrying the sun's shape AND a dynamic body could answer "no owner",
    // give itself an ActorOverride level, and render the component's bulk nowhere: the
    // double temperature H8b removed. Which order the set yields is not controllable from
    // here, which is exactly why the old form was a bug and not a choice; the contract
    // asserted below holds in either order.
    {
        AStaticMeshActor* Mixed = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!Mixed) { AddError(TEXT("Failed to spawn the mixed-component AStaticMeshActor.")); return false; }

        UThermalObjectComponent* Sunlike = NewObject<UThermalObjectComponent>(Mixed);
        Sunlike->Shape          = EThermalSourceShape::Directional;
        Sunlike->Temperature_C  = 5500.0f;
        Mixed->AddInstanceComponent(Sunlike);
        Sunlike->RegisterComponent();

        UThermalObjectComponent* Body = NewObject<UThermalObjectComponent>(Mixed);
        Body->Temperature_C = 37.0f;
        Mixed->AddInstanceComponent(Body);
        Body->RegisterComponent();

        TestTrue(TEXT("e: the directional component is directional"), Sunlike->IsDirectional());
        TestFalse(TEXT("e: the body component is not"), Body->IsDirectional());
        TestEqual(TEXT("e: the owner lookup finds the NON-directional component"),
                  UThermalSensor::FindTemperatureOwningComponent(Mixed),
                  static_cast<UThermalObjectComponent*>(Body));

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Pin(Mixed->GetName(), 90.0, Code, Msg);
        TestFalse(TEXT("e: so the pin is REFUSED"), R.IsValid());
        TestEqual(TEXT("e: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
    }

    return true;
}

// ----------------------------------------------------------------------------
// 14 — the SAME refusal for a class/type MEMBER key (ADR-0027 2b)
//
// A member key (`scope: type` + `actor:`) names an actor exactly as an
// actor_override key does — `FThermalLevelKey::Actor` instead of `Name` — and
// hits a wall of its own: the bind path WINS on a bound actor, so EnsureMemberMID
// mints no member MID for one, and a member level pinned on it is not deleted
// (there is no MemberMIDs entry to sweep, and a pin outranks the sweep anyway) —
// it SITS in get_levels, solved every tick, rendered by nothing. The guard was
// gated on `Scope == ActorOverride` when 2b landed, so such a pin came back
// { pinned: true } through the member door.
//
// The member test is WIDER than the actor_override one, deliberately: any binding
// disqualifies, not just a temperature OWNER. A DYNAMIC tag-only actor is the case
// that shows it — refused on a member key (d2) while its actor_override pin lands,
// because there `bUsesTier1` is true and the level is what the MID reads (H8e).
// A FIXED tag-only actor is refused on BOTH keys (d), for two different reasons:
// no member MID is minted for a bound actor, and a fixed binding reads no level at
// all (2026-09-20, owner-delegated — see ADR-0026 decision 5).
//
// RED before the fix, `Automation2bFixes_RED_memberpin.log` in the thermal host project's evidence folder
// (cases b/c) and `Automation2bFixes_RED2_tagbound.log` (case d): the pin returned
// code 0 with a level minted.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMemberPinGuardTest,
    "RealisticSensors.Thermal.LevelRegistry.MemberPinGuard",
    TestFlags)
bool FRSThermalMemberPinGuardTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api)
    {
        AddError(TEXT("USensorApiSubsystem not present on the transient test world "
                      "-- the pin RPC cannot be invoked, so this test proves nothing."));
        return false;
    }

    // The pooled type this member is a member OF. Its NAME is arbitrary here: the guard
    // is about the ACTOR the key names, not about the type resolving to a library entry.
    const TCHAR* TypeName = TEXT("Stone");

    auto PinMember = [Api, TypeName](const FString& ActorName, double TempC,
                                     int32& OutCode, FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("type"));
        P->SetStringField(TEXT("name"),  TypeName);
        P->SetStringField(TEXT("actor"), ActorName);
        P->SetNumberField(TEXT("temp_c"), TempC);
        return Api->InvokeMethod(TEXT("pin_thermal_level"), P, OutCode, OutMsg);
    };

    auto MemberKey = [TypeName](const AActor* A)
    {
        FThermalLevelKey Pooled;
        Pooled.Scope = EThermalLevelScope::Type;
        Pooled.Name  = FName(TypeName);
        return RS::Thermal::MakeMemberKey(Pooled, A);
    };

    // --- (a) POSITIVE CONTROL: a bare member actor still takes a pin -----------
    // A measurable, unbound actor is exactly who member levels are FOR, and pinning
    // one ahead of the capture walk that mints it is the point of pin-by-name.
    AStaticMeshActor* Bare = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!Bare) { AddError(TEXT("Failed to spawn the bare AStaticMeshActor.")); return false; }
    {
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = PinMember(Bare->GetName(), 70.0, Code, Msg);
        TestTrue(FString::Printf(TEXT("a: a member pin on an unbound actor is accepted "
                                      "(code %d: %s)"), Code, *Msg), R.IsValid());
        const FThermalLevel* L = Subsys->GetLevel(MemberKey(Bare));
        TestTrue(TEXT("a: the member level exists and holds the pin"),
                 L != nullptr && L->bPinned && FMath::IsNearlyEqual(L->PinnedT_C, 70.0f, 1.e-3f));
    }

    // --- (b) REFUSED: the member actor's component owns the temperature --------
    // The bind path wins on this actor (EnsureMemberMID returns null for a bound one),
    // so this level would render nowhere and the walk's sweep would take it away.
    AStaticMeshActor* Owned = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!Owned) { AddError(TEXT("Failed to spawn the component-bearing AStaticMeshActor.")); return false; }
    {
        UThermalObjectComponent* Comp = NewObject<UThermalObjectComponent>(Owned);
        Comp->Temperature_C = 40.0f;
        Owned->AddInstanceComponent(Comp);
        Comp->RegisterComponent();

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = PinMember(Owned->GetName(), 90.0, Code, Msg);
        TestFalse(TEXT("b: the member pin on a component-bound actor is REFUSED"), R.IsValid());
        TestEqual(TEXT("b: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
        TestTrue(TEXT("b: the refusal still tells the caller what to set instead"),
                 Msg.Contains(TEXT("RS_ThermalSource=")));
        TestTrue(TEXT("b: no member level was minted by the refused pin"),
                 Subsys->GetLevel(MemberKey(Owned)) == nullptr);
    }

    // --- (c) REFUSED: a data texture that LOADS owns it (the H8e half) ---------
    {
        const TCHAR* TexPath = TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture");
        if (!LoadObject<UTexture>(nullptr, TexPath))
        {
            AddError(FString::Printf(
                TEXT("[c] %s did not load -- the texture case would read as 'no texture tag' "
                     "and pass for the wrong reason."), TexPath));
            return false;
        }
        AStaticMeshActor* Textured = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!Textured) { AddError(TEXT("Failed to spawn the texture-tagged AStaticMeshActor.")); return false; }
        Textured->Tags.Add(FName(*FString::Printf(TEXT("RS_ThermalTex=%s"), TexPath)));

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = PinMember(Textured->GetName(), 90.0, Code, Msg);
        TestFalse(TEXT("c: the member pin on a texture-bound actor is REFUSED"), R.IsValid());
        TestEqual(TEXT("c: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
        TestTrue(TEXT("c: the refusal names the texture, not a component"),
                 Msg.Contains(TEXT("thermal data texture")));
        TestTrue(TEXT("c: no member level was minted by the refused pin"),
                 Subsys->GetLevel(MemberKey(Textured)) == nullptr);
    }

    // --- (d) REFUSED: a TAG-ONLY actor is bound, though it owns its temperature --
    // The case the first cut of this guard let through. `RS_Thermal=temp=40` mints a
    // per-actor MID and NO component and NO texture, so ActorOverrideLevelOwnsTemperature
    // says the actor_override level owns T — and it does. But the actor is BOUND, so the
    // capture walk never mints it a member MID, and a member level pinned here would never
    // be deleted (nothing to sweep, and a pin outranks the sweep): it would just sit there.
    // The refusal has to send the caller to the key that binding actually reads — and WHICH
    // key that is depends on the tag, which is why both forms are exercised below.
    {
        AStaticMeshActor* TagBound = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!TagBound) { AddError(TEXT("Failed to spawn the tag-bound AStaticMeshActor.")); return false; }
        TagBound->Tags.Add(FName(TEXT("RS_Thermal=temp=40")));

        // Through the PRODUCTION predicate, which is what the guard reads: this actor is BOUND
        // by a tag that FIXES the temperature, with no component and no texture. That triple is
        // the whole reason both its pins are refused, and each half fails for a different one.
        {
            UThermalObjectComponent* C = nullptr; UTexture* T = nullptr;
            bool bTagBinds = false, bTagFixes = false;
            const UThermalSensor* D = GetDefault<UThermalSensor>();
            const bool bBound = UThermalSensor::ActorHasThermalBinding(
                TagBound, D->Config.ThermalTagPrefix, D->Config.ThermalTexTagPrefix,
                D->Config.ThermalTexPatternTagPrefix, C, T, bTagBinds, bTagFixes);
            TestTrue(TEXT("d: the actor is BOUND, by a FIXED tag, with no component or texture"),
                     bBound && bTagBinds && bTagFixes && C == nullptr && T == nullptr);
        }

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = PinMember(TagBound->GetName(), 90.0, Code, Msg);
        TestFalse(TEXT("d: the member pin on a TAG-BOUND actor is still REFUSED"), R.IsValid());
        TestEqual(TEXT("d: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
        TestTrue(TEXT("d: no member level was minted by the refused pin"),
                 Subsys->GetLevel(MemberKey(TagBound)) == nullptr);

        // THE REMEDY MUST BE THE ONE THAT WORKS. `temp=40` FIXES the binding, so it renders
        // FixedTemperature_C and reads no level of any scope: telling the caller to pin the
        // actor_override level would have them accept a pin, see it in get_levels, and watch
        // the image keep showing 40. The tag is the only lever, so the message must say so.
        TestTrue(TEXT("d: the FIXED-tag refusal sends the caller to the TAG, not to a pin"),
                 Msg.Contains(TEXT("set_actor_tags")) && Msg.Contains(TEXT("RS_Thermal=temp=")));
        TestFalse(TEXT("d: ...and does NOT offer the actor_override pin, which cannot work here"),
                  Msg.Contains(TEXT("scope 'actor_override'")));

        // ...and since the 2026-09-20 refusal (owner-delegated) the SAME actor's actor_override pin
        // is REFUSED too, by its own clause: a FIXED binding renders FixedTemperature_C and
        // reads no level of any scope, so that pin would be STRANDED rather than deleted —
        // get_levels reporting 90 for ever while the image shows the tag's 40. (Before the
        // decision this was the FIXME at the guard, and this test asserted the acceptance.)
        // The DYNAMIC half of H8e — a tag-only actor whose level IS read, and whose pin must
        // still land — is case (d2) below; without it this clause could widen to every tagged
        // actor unnoticed.
        int32 AoCode = 0; FString AoMsg;
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("actor_override"));
        P->SetStringField(TEXT("name"),  TagBound->GetName());
        P->SetNumberField(TEXT("temp_c"), 90.0);
        const TSharedPtr<FJsonObject> AoR =
            Api->InvokeMethod(TEXT("pin_thermal_level"), P, AoCode, AoMsg);
        TestFalse(TEXT("d: the actor_override pin on a FIXED-tag actor is REFUSED"), AoR.IsValid());
        TestEqual(TEXT("d: refused with ThermalLevelOwnedElsewhere (-32008)"), AoCode, -32008);
        TestTrue(TEXT("d: the refusal says the level would be read by nothing, not deleted"),
                 AoMsg.Contains(TEXT("reads no level"))
                 && !AoMsg.Contains(TEXT("the next rescan would remove it")));
        TestTrue(TEXT("d: and sends the caller to the tag"),
                 AoMsg.Contains(TEXT("set_actor_tags")) && AoMsg.Contains(TEXT("RS_Thermal=temp=")));
        TestTrue(TEXT("d: no actor_override level was minted by the refused pin"),
                 Subsys->GetLevel(RS::Thermal::MakeActorOverrideKey(TagBound)) == nullptr);
    }

    // --- (d2) a DYNAMIC tag binds too, and there the actor_override pin IS the answer --------
    // Same refusal, opposite remedy. `eps=0.9` sets no temperature, so `bUsesTier1` stays true
    // and the binding reads this actor's actor_override LEVEL — the one place a pin does reach.
    // Without this case the fix could have been "always send them to the tag", which would be
    // wrong for every micro-variation / ε / α patch in the scenes.
    {
        AStaticMeshActor* DynBound = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!DynBound) { AddError(TEXT("Failed to spawn the dynamic-tag AStaticMeshActor.")); return false; }
        DynBound->Tags.Add(FName(TEXT("RS_Thermal=eps=0.9")));

        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = PinMember(DynBound->GetName(), 90.0, Code, Msg);
        TestFalse(TEXT("d2: the member pin on a DYNAMIC-tag actor is REFUSED too"), R.IsValid());
        TestEqual(TEXT("d2: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
        TestTrue(TEXT("d2: and THIS refusal does send the caller to the actor_override pin"),
                 Msg.Contains(TEXT("scope 'actor_override'")));
        TestTrue(TEXT("d2: no member level was minted by the refused pin"),
                 Subsys->GetLevel(MemberKey(DynBound)) == nullptr);

        // THE POSITIVE CONTROL for the 2026-09-20 refusal: the remedy it just gave must WORK.
        // A dynamic tag leaves bUsesTier1 true, so the actor_override level IS what the MID
        // reads — and the pin has to land. Without this the fixed-tag refusal could have been
        // widened to every tagged actor and nothing here would have noticed (H8e is the rule
        // that would have died quietly).
        int32 AoCode = 0; FString AoMsg;
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("actor_override"));
        P->SetStringField(TEXT("name"),  DynBound->GetName());
        P->SetNumberField(TEXT("temp_c"), 72.0);
        const TSharedPtr<FJsonObject> AoR =
            Api->InvokeMethod(TEXT("pin_thermal_level"), P, AoCode, AoMsg);
        TestTrue(FString::Printf(TEXT("d2: its actor_override pin is ACCEPTED (code %d: %s)"),
                                 AoCode, *AoMsg), AoR.IsValid());
        const FThermalLevel* AoL = Subsys->GetLevel(RS::Thermal::MakeActorOverrideKey(DynBound));
        TestTrue(TEXT("d2: and that level exists and holds the pin"),
                 AoL != nullptr && AoL->bPinned && FMath::IsNearlyEqual(AoL->PinnedT_C, 72.0f, 1.e-3f));
    }

    // --- (d3) the BARE-NUMBER spelling fixes the temperature just as `temp=` does ------------
    // `RS_Thermal=50` is the legacy leading-bare-number form and S07 authors it, so it is not a
    // curiosity. The guard catches it because it asks the tag PARSER, not the string — this case
    // pins that down, and it is the reason the remedy cannot say "drop the temp= field" (there
    // is no field here to drop; the same goes for a fixed preset name).
    {
        AStaticMeshActor* BareNum = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!BareNum) { AddError(TEXT("Failed to spawn the bare-number-tag AStaticMeshActor.")); return false; }
        BareNum->Tags.Add(FName(TEXT("RS_Thermal=50")));

        int32 Code = 0; FString Msg;
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("actor_override"));
        P->SetStringField(TEXT("name"),  BareNum->GetName());
        P->SetNumberField(TEXT("temp_c"), 90.0);
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("pin_thermal_level"), P, Code, Msg);
        TestFalse(TEXT("d3: the actor_override pin on a BARE-NUMBER fixed tag is REFUSED"), R.IsValid());
        TestEqual(TEXT("d3: refused with ThermalLevelOwnedElsewhere (-32008)"), Code, -32008);
        TestFalse(TEXT("d3: and the remedy does not tell them to drop a field this tag has not got"),
                  Msg.Contains(TEXT("drop the temp=")));
        TestTrue(TEXT("d3: no level was minted by the refused pin"),
                 Subsys->GetLevel(RS::Thermal::MakeActorOverrideKey(BareNum)) == nullptr);
    }

    // --- (e) a member key naming NO resolvable actor stays pinnable ------------
    // Pinning ahead of a SPAWN is legal for a member key for the same reason it is for
    // actor_override (contract section 5), and the guard must not turn "I cannot find
    // that actor" into a refusal.
    {
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = PinMember(TEXT("NoSuchMember_2b"), 65.0, Code, Msg);
        TestTrue(TEXT("e: a member pin on an absent actor is still accepted"), R.IsValid());
        TestEqual(TEXT("e: no error code"), Code, 0);
        FThermalLevelKey Pooled;
        Pooled.Scope = EThermalLevelScope::Type;
        Pooled.Name  = FName(TypeName);
        Pooled.Actor = FName(TEXT("NoSuchMember_2b"));
        const FThermalLevel* L = Subsys->GetLevel(Pooled);
        TestTrue(TEXT("e: the level was created and holds the pin"),
                 L != nullptr && L->bPinned && FMath::IsNearlyEqual(L->PinnedT_C, 65.0f, 1.e-3f));
    }

    // --- (f) the POOLED key of that type is untouched by any of it -------------
    // The pooled key carries no actor, so it names no actor to own anything and can
    // never be refused on these grounds.
    {
        int32 Code = 0; FString Msg;
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("type"));
        P->SetStringField(TEXT("name"),  TypeName);
        P->SetNumberField(TEXT("temp_c"), 50.0);
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("pin_thermal_level"), P, Code, Msg);
        TestTrue(TEXT("f: the pooled type pin is accepted"), R.IsValid());
        TestEqual(TEXT("f: no error code"), Code, 0);
        FThermalLevelKey Pooled;
        Pooled.Scope = EThermalLevelScope::Type;
        Pooled.Name  = FName(TypeName);
        const FThermalLevel* L = Subsys->GetLevel(Pooled);
        TestTrue(TEXT("f: the POOLED level holds the pin, and it is not the member's"),
                 L != nullptr && L->bPinned && FMath::IsNearlyEqual(L->PinnedT_C, 50.0f, 1.e-3f));
    }

    return true;
}

// ----------------------------------------------------------------------------
// 15 — the world's cold-start guard (UThermalWorldSubsystem::FThermalColdStartScope, testbed
//      2.1f B). While a scope is open in a world, RequestColdStart is OWED, not taken, and the
//      outermost close takes it. The world's own seed paths do not go through it, a sensor's
//      shutdown does not drop a seed the world owes, and a scope reaches only its own world.
//      The two-sensor capture case is RealisticSensors.Thermal.ColdStartScope.TwoSensorsOneWorld
//      (ThermalResizeLevelsTests.cpp).
// ----------------------------------------------------------------------------

namespace
{
    using FColdStartScope = UThermalWorldSubsystem::FThermalColdStartScope;

    /** True when the level exists and still carries the cold-start sentinel: it was never seeded. */
    bool IsUnseeded(const UThermalWorldSubsystem& Subsys, const FThermalLevelKey& Key)
    {
        const FThermalLevel* L = Subsys.GetLevel(Key);
        return L && L->LastThermalSeconds < 0.0;
    }

    /** The level exists, was seeded at the current thermal second, and does not hold the 25 C
     *  struct default. */
    void ExpectSeededNow(FAutomationTestBase& Test, const TCHAR* What, const UThermalWorldSubsystem& Subsys,
                         const FThermalLevelKey& Key)
    {
        const FThermalLevel* L = Subsys.GetLevel(Key);
        if (!Test.TestNotNull(FString::Printf(TEXT("%s: the level exists"), What), L)) { return; }
        Test.TestEqual(FString::Printf(TEXT("%s: seeded at the current thermal second"), What),
                       L->LastThermalSeconds, Subsys.GetThermalSeconds());
        Test.TestTrue(FString::Printf(TEXT("%s: not the 25 C struct default (T_C %.9g)"), What, (double)L->T_C),
                      L->T_C != FThermalLevel().T_C);
    }
}

// RED (planted 2026-10-27, testbed 2.1f B): a scope that never opens fails the first assertion (the
// request seeds at once).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalColdStartScopeColdStartLevelsTest,
    "RealisticSensors.Thermal.ColdStartScope.ColdStartLevelsSeedsInsideAScope",
    TestFlags)
bool FRSThermalColdStartScopeColdStartLevelsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    Subsys->SetTimeOfDayHours(10.0f);

    const FThermalLevelKey K = TypeKey(TEXT("ScopeSlab"));
    float SeededT_C = 0.0f;
    {
        FColdStartScope Scope(Subsys);
        Subsys->RegisterLevel(K, FMaterialThermal(), FVector::ZeroVector);
        Subsys->RequestColdStart();
        TestTrue(TEXT("inside a scope a request is owed, not taken: the new level is still unseeded"),
                 IsUnseeded(*Subsys, K));

        Subsys->ColdStartLevels();
        ExpectSeededNow(*this, TEXT("ColdStartLevels inside the open scope seeds at once"), *Subsys, K);
        const FThermalLevel* L = Subsys->GetLevel(K);
        SeededT_C = L ? L->T_C : 0.0f;
    }
    // The owed seed the close takes is the dt-0 advance: on a level ColdStartLevels just seeded at
    // this thermal second it moves nothing.
    const FThermalLevel* After = Subsys->GetLevel(K);
    if (TestNotNull(TEXT("the level survives the close"), After))
    {
        TestTrue(FString::Printf(TEXT("the close's owed seed leaves the seeded level bit for bit (%.9g -> %.9g)"),
                                 (double)SeededT_C, (double)After->T_C),
                 FMemory::Memcmp(&SeededT_C, &After->T_C, sizeof(float)) == 0);
    }
    return true;
}

// RED (planted 2026-10-27, testbed 2.1f B): a sensor shutdown that zeroes the WORLD's depth and owed
// flag (the per-sensor reset before 2.1f B) leaves the level unseeded after the close; a scope that
// never opens fails the "still unseeded" assertions.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalColdStartScopeSensorShutdownTest,
    "RealisticSensors.Thermal.ColdStartScope.SensorShutdownKeepsTheWorldsSeed",
    TestFlags)
bool FRSThermalColdStartScopeSensorShutdownTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    Subsys->SetTimeOfDayHours(10.0f);

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor, FName(TEXT("ScopeShutdown")));
    Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Sensor->GetCommonSettings().OutputPath = TEXT("RealisticSensorsTests/ThermalColdStartScope");
    Sensor->GetCommonSettings().bExportConfigMetadata = false;
    Sensor->GetCommonSettings().bExportFrameMetadata = false;
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->ImageWidth = 16;
    Sensor->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    static_cast<UCameraSensorBase*>(Sensor)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: the sensor initialized under this RHI"), Sensor->IsInitialized()))
    {
        return false;
    }

    const FThermalLevelKey K = TypeKey(TEXT("ScopeHeldElsewhere"));
    {
        // Held by someone other than the sensor (here: the test), so the sensor's own count is 0.
        FColdStartScope Held(Subsys);
        Subsys->RegisterLevel(K, FMaterialThermal(), FVector::ZeroVector);
        Subsys->RequestColdStart();
        TestTrue(TEXT("precondition: the request is owed while the scope is held"), IsUnseeded(*Subsys, K));

        Sensor->ShutdownSensor();
        TestFalse(TEXT("precondition: the sensor is shut down"), Sensor->IsInitialized());
        TestTrue(TEXT("the shutdown took no seed of its own"), IsUnseeded(*Subsys, K));
    }
    ExpectSeededNow(*this, TEXT("the world's owed seed survived the sensor's shutdown and the close took it"), *Subsys, K);
    return true;
}

// A scope reaches only the subsystem it was opened on, and does nothing once that world is gone.
// World A is torn down WITH its scope open, which is a stuck scope: the Deinitialize fence reports it
// (an ensure) and resets A's guard. That report is the fence doing its job, not this test's subject,
// so its lines are ignored here (an ensure fires once per process, so it is not counted either).
// NOTE: two worlds are alive at once, so whatever another plugin logs when a second world is created is
// logged here too (FRSJudgesOwnLogLinesTest). On that base the fence's ensure lines no longer reach the
// framework; WatchRsLines hands its "Ensure condition failed" line to the test as an Error, which the
// expected message below matches, so any OTHER ensure in RS's source still fails this test.
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(
    FRSThermalColdStartScopeGoneWorldTest,
    FRSJudgesOwnLogLinesTest,
    "RealisticSensors.Thermal.ColdStartScope.GoneWorldScopeDoesNothing",
    TestFlags)
bool FRSThermalColdStartScopeGoneWorldTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    RealisticSensorsTests::FControllerFixture FxB;
    UThermalWorldSubsystem* SubsysB = GetThermalSubsystemOrFail(*this, FxB.World);
    if (!SubsysB) { return false; }
    SubsysB->SetTimeOfDayHours(10.0f);

    TUniquePtr<RealisticSensorsTests::FControllerFixture> FxA = MakeUnique<RealisticSensorsTests::FControllerFixture>();
    UThermalWorldSubsystem* SubsysA = GetThermalSubsystemOrFail(*this, FxA->World);
    if (!SubsysA) { return false; }
    TestTrue(TEXT("precondition: two worlds, two subsystems"), SubsysA != SubsysB);

    const FThermalLevelKey KA     = TypeKey(TEXT("GoneWorldOwed"));
    const FThermalLevelKey KBNow  = TypeKey(TEXT("OtherWorldSeedsNow"));
    const FThermalLevelKey KBLater = TypeKey(TEXT("OtherWorldNotAsked"));

    TOptional<FColdStartScope> ScopeOnA;
    ScopeOnA.Emplace(SubsysA);
    SubsysA->RegisterLevel(KA, FMaterialThermal(), FVector::ZeroVector);
    SubsysA->RequestColdStart();
    TestTrue(TEXT("precondition: world A owes its seed while its scope is open"), IsUnseeded(*SubsysA, KA));

    // World A's open scope does not defer world B.
    SubsysB->RegisterLevel(KBNow, FMaterialThermal(), FVector::ZeroVector);
    SubsysB->RequestColdStart();
    ExpectSeededNow(*this, TEXT("world B, while world A's scope is open"), *SubsysB, KBNow);
    SubsysB->RegisterLevel(KBLater, FMaterialThermal(), FVector::ZeroVector);
    const FThermalLevel* Now = SubsysB->GetLevel(KBNow);
    const float NowT_C = Now ? Now->T_C : 0.0f;

    // World A goes away with its scope still open (Deinitialize zeroes the depth), then the scope closes on A's
    // deinitialized subsystem, still alive (KeepA holds it), and the depth stays 0 rather than going negative; a scope
    // opened there opens and closes the same way and seeds nothing. Then A's subsystem is freed: a scope on it, and
    // one on no subsystem, does nothing.
    for (const TCHAR* EnsureLine : { TEXT("deinitializing with 1 cold-start scope(s) still open"),
                                     TEXT("Ensure condition failed: ColdStartScopeDepth == 0"),
                                     TEXT("=== Handled ensure: ==="), TEXT("[Callstack]") })
    {
        AddExpectedMessagePlain(EnsureLine, ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, -1);
    }
    AddExpectedMessage(TEXT("^(Stack: )?$"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, -1);
    // NOTE: the fixture's teardown collects garbage (FreeDestroyedTestWorlds), so without KeepA A's subsystem would no
    // longer exist and SubsysA would dangle. KeepA also keeps its Outer, world A, until it is reset.
    TStrongObjectPtr<UThermalWorldSubsystem> KeepA(SubsysA);
    const TWeakObjectPtr<UThermalWorldSubsystem> GoneA(SubsysA);
    FxA.Reset();
    ScopeOnA.Reset();
    { FColdStartScope LateOnA(KeepA.Get()); }
    TestEqual(TEXT("closing scopes on a deinitialized subsystem leaves its depth at 0, not below"),
        KeepA->GetColdStartScopeDepth(), 0);
    TestTrue(TEXT("...and seeds nothing there"), IsUnseeded(*KeepA, KA));

    KeepA.Reset();
    RealisticSensorsTests::FreeDestroyedTestWorlds();
    TestFalse(TEXT("precondition: A's subsystem is freed"), GoneA.IsValid(/*bEvenIfGarbage*/ true));
    { FColdStartScope FreedA(GoneA.Get()); }
    { FColdStartScope OnNothing(nullptr); }

    TestTrue(TEXT("closing a gone world's scope seeded nothing in world B"), IsUnseeded(*SubsysB, KBLater));
    const FThermalLevel* NowAfter = SubsysB->GetLevel(KBNow);
    if (TestNotNull(TEXT("world B's seeded level is still there"), NowAfter))
    {
        TestTrue(TEXT("...and untouched, bit for bit"), FMemory::Memcmp(&NowT_C, &NowAfter->T_C, sizeof(float)) == 0);
    }
    // World B's own guard was never opened by any of that: a request there still seeds at once.
    SubsysB->RequestColdStart();
    ExpectSeededNow(*this, TEXT("world B's next request"), *SubsysB, KBLater);
    return true;
}

// ----------------------------------------------------------------------------
// NonFiniteHold — a thermal state value keeps its LAST value when a step would make it
// non-finite, and the subsystem logs ONE Error naming the bad input (testbed 2.1i, FIXME fix;
// the owner's decision, 2026-11-01). ComputeEquilibrium_C returns NaN for a NaN balance (the pure
// function is honest); before this fix every caller stored it: a level's T_C went NaN, spread to
// its T_deep_C and into every reader, the seed's cap warning was lost (a NaN residual is never
// >= the tolerance), and SolveSteadyState's `FMath::Max` fold dropped a NaN delta whenever a later
// finite one followed, so a solve could report converged over a NaN level.
//
// The poison is a NaN `BulkTempOffset_C`: it rides straight into the blend (FThermalEqInputs::
// BulkTempOffsetC, no sanitiser) and so makes T_eq NaN, and it is the field a person would find
// named in the Error.
// ----------------------------------------------------------------------------

namespace
{
    uint32 HoldBits(float V)
    {
        uint32 B;
        FMemory::Memcpy(&B, &V, sizeof(B));
        return B;
    }

    /** A climate profile as the forced-convection test builds one: 20 °C, no diurnal swing, a clear
     *  sky, a 40 °C solar gain, still air. Installed as the world's DefaultClimateProfile, so a test
     *  can poison one field of the ENVIRONMENT a level or a component reads. */
    UThermalClimateProfile* InstallProfile(UWorld* World, UThermalWorldSubsystem* Subsys)
    {
        UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(World);
        Profile->AirTemperatureMean_C            = 20.0f;
        Profile->AirTemperatureRange_C           = 0.0f;
        Profile->CloudCover_frac                 = 0.0f;
        Profile->SolarBulkGain_C                 = 40.0f;
        Profile->SolarSurfaceGain_C              = 40.0f;
        Profile->ConvectionCoefficient_W_per_m2K = 4.0f;
        Profile->WindVelocity_m_per_s            = FVector::ZeroVector;
        Subsys->DefaultClimateProfile = Profile;
        return Profile;
    }

    /** A directional sun straight overhead (no URsSunDriverComponent: the deep seed then samples a
     *  day with no solar, while the live solar term reads this sun). */
    void SpawnOverheadSun(UWorld* World)
    {
        AActor* SunActor = World->SpawnActor<AActor>();
        UThermalObjectComponent* Sun = NewObject<UThermalObjectComponent>(SunActor);
        Sun->Shape         = EThermalSourceShape::Directional;
        Sun->Temperature_C = 5500.0f;
        Sun->bSkipDynamics = true;
        SunActor->AddInstanceComponent(Sun);
        Sun->RegisterComponent();
        Sun->SetWorldRotation(FRotator(-90.0f, 0.0f, 0.0f));
    }

    /** An outside owner of the clock whose sun arc is NaN at one hour (03:00) and 30° at every other:
     *  the deep seed's 24 samples meet one non-finite hour, the live hour (12:00) is fine. */
    class FNaNHourTimeSource : public IThermalTimeSource
    {
    public:
        virtual FString GetSourceName() const override { return TEXT("NaNHourOwner"); }
        virtual FSample Sample() override { FSample S; S.TimeOfDayHours = 12.0f; return S; }
        virtual float SunElevationDegAtHour(float Hour) const override
        {
            return (bNaN && Hour == 3.0f) ? std::numeric_limits<float>::quiet_NaN() : 30.0f;
        }
        /** False: 30° at every hour, a healthy arc. */
        bool bNaN = true;
        virtual UThermalObjectComponent* GetSun() const override { return nullptr; }
    };

    /** The plain-text pattern of a level's hold Error: the key as the seed warning prints it, then
     *  what is held and the input. */
    FString LevelHoldError(const TCHAR* KeyName, const TCHAR* What, const TCHAR* Input)
    {
        return FString::Printf(TEXT("name=%s, class=0) %s is not finite (bad input: %s)"), KeyName, What, Input);
    }
}

// RED (2026-11-01, before the hold): T_C went NaN on the first poisoned advance, and no Error was logged.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldLevelAdvanceTest,
    "RealisticSensors.Thermal.NonFiniteHold.LevelAdvance",
    TestFlags)
bool FRSThermalNonFiniteHoldLevelAdvanceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("PoisonAdvance"));
    const double T0 = Subsys->GetThermalSeconds();
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.T_C = 30.0f;
        L.LastThermalSeconds = T0;   // warm: the released branch, not the seed
    }
    // One finite advance first, so the deep temperature, the dilution and the tau are real values.
    int32 Held = -1;
    Subsys->AdvanceLevels(T0 + 60.0, nullptr, EThermalDeepAdvance::Advance, &Held);
    TestEqual(TEXT("a finite advance holds nothing"), Held, 0);
    const FThermalLevel Before = *Subsys->GetLevel(K);
    if (!TestTrue(FString::Printf(TEXT("the finite advance left finite state (T %.4f, T_deep %.4f, dilution %.4f, tau %.1f)"),
                                  Before.T_C, Before.T_deep_C, Before.LastSolvedSolarDilution, Before.LastSolvedTau_s),
                  FMath::IsFinite(Before.T_C) && FMath::IsFinite(Before.T_deep_C) && Before.bDeepSeeded
                  && FMath::IsFinite(Before.LastSolvedSolarDilution) && Before.LastSolvedTau_s > 0.0f))
    {
        return false;
    }

    // Two episodes: three poisoned advances, a finite one, one more poisoned. One Error per episode.
    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonAdvance"), TEXT("T_C"), TEXT("BulkTempOffsetC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 2);

    Subsys->GetOrCreateLevel(K).Mat.BulkTempOffset_C = std::numeric_limits<float>::quiet_NaN();
    for (int32 i = 1; i <= 3; ++i)
    {
        float MaxDelta = -1.0f;
        Held = -1;
        Subsys->AdvanceLevels(T0 + 60.0 + 60.0 * i, &MaxDelta, EThermalDeepAdvance::Advance, &Held);
        const FThermalLevel& L = *Subsys->GetLevel(K);
        TestEqual(FString::Printf(TEXT("poisoned advance %d: one level held"), i), Held, 1);
        TestTrue(FString::Printf(TEXT("poisoned advance %d: T_C keeps its last value bit for bit (%.9g, was %.9g)"), i, L.T_C, Before.T_C),
                 HoldBits(L.T_C) == HoldBits(Before.T_C));
        TestTrue(FString::Printf(TEXT("poisoned advance %d: T_deep_C does not advance on a held surface (%.9g, was %.9g)"),
                                 i, L.T_deep_C, Before.T_deep_C),
                 HoldBits(L.T_deep_C) == HoldBits(Before.T_deep_C));
        // NOTE: no dilution / tau check here. A NaN offset is a SOURCE; it leaves the weights, and so
        // the dilution and the tau, finite and unchanged, so such a check passes without any hold.
        // The poisoned wind below makes the weights themselves non-finite.
        TestTrue(FString::Printf(TEXT("poisoned advance %d: the max delta is finite (%.9g)"), i, MaxDelta), FMath::IsFinite(MaxDelta));
        TestEqual(FString::Printf(TEXT("poisoned advance %d: the time is consumed"), i), L.LastThermalSeconds, T0 + 60.0 + 60.0 * i, 1e-9);
    }

    // Finite again: it steps, and the episode ends.
    Subsys->GetOrCreateLevel(K).Mat.BulkTempOffset_C = 5.0f;
    Held = -1;
    Subsys->AdvanceLevels(T0 + 600.0, nullptr, EThermalDeepAdvance::Advance, &Held);
    TestEqual(TEXT("finite again: nothing held"), Held, 0);
    TestTrue(FString::Printf(TEXT("finite again: T_C steps (%.4f, held at %.4f)"), Subsys->GetLevel(K)->T_C, Before.T_C),
             FMath::IsFinite(Subsys->GetLevel(K)->T_C) && HoldBits(Subsys->GetLevel(K)->T_C) != HoldBits(Before.T_C));

    // A second episode logs a second Error.
    const float LastFinite = Subsys->GetLevel(K)->T_C;
    Subsys->GetOrCreateLevel(K).Mat.BulkTempOffset_C = std::numeric_limits<float>::quiet_NaN();
    Subsys->AdvanceLevels(T0 + 660.0, nullptr, EThermalDeepAdvance::Advance, &Held);
    TestEqual(TEXT("second episode: held"), Held, 1);
    TestTrue(TEXT("second episode: T_C keeps the value it last stepped to"), HoldBits(Subsys->GetLevel(K)->T_C) == HoldBits(LastFinite));

    // A poison that reaches the WEIGHTS: an infinite wind makes h_c, and so H and W_env / H, not
    // finite. The published dilution and tau keep their last values only because of the hold.
    Subsys->GetOrCreateLevel(K).Mat.BulkTempOffset_C = 5.0f;
    UThermalClimateProfile* Profile = InstallProfile(Fx.World, Subsys);
    Subsys->AdvanceLevels(T0 + 720.0, nullptr, EThermalDeepAdvance::Advance, &Held);
    TestEqual(TEXT("under the profile, finite: nothing held"), Held, 0);
    const FThermalLevel BeforeWind = *Subsys->GetLevel(K);
    Profile->WindVelocity_m_per_s = FVector(std::numeric_limits<double>::infinity(), 0.0, 0.0);
    {
        float TauScale = 1.0f;
        FThermalEqDetail Detail;
        ComputeEquilibrium_C(Subsys->ResolveLevelInputs(K, BeforeWind), &TauScale, &Detail);
        if (!TestFalse(FString::Printf(TEXT("precondition: an infinite wind makes the blend's dilution non-finite (%.9g)"),
                                       Detail.SolarDilution), FMath::IsFinite(Detail.SolarDilution)))
        {
            return false;
        }
    }
    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonAdvance"), TEXT("T_C"), TEXT("VRelMps")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 1; i <= 2; ++i)
    {
        Subsys->AdvanceLevels(T0 + 720.0 + 60.0 * i, nullptr, EThermalDeepAdvance::Advance, &Held);
        const FThermalLevel& L = *Subsys->GetLevel(K);
        TestEqual(FString::Printf(TEXT("infinite wind, advance %d: held"), i), Held, 1);
        TestTrue(FString::Printf(TEXT("infinite wind, advance %d: T_C keeps its last value (%.9g)"), i, L.T_C),
                 HoldBits(L.T_C) == HoldBits(BeforeWind.T_C));
        TestTrue(FString::Printf(TEXT("infinite wind, advance %d: the dilution (%.9g, was %.9g) and the tau (%.9g, was %.9g) keep their last values"),
                                 i, L.LastSolvedSolarDilution, BeforeWind.LastSolvedSolarDilution, L.LastSolvedTau_s, BeforeWind.LastSolvedTau_s),
                 HoldBits(L.LastSolvedSolarDilution) == HoldBits(BeforeWind.LastSolvedSolarDilution)
                 && HoldBits(L.LastSolvedTau_s) == HoldBits(BeforeWind.LastSolvedTau_s));
    }
    return true;
}

// RED (2026-11-01, before the hold): no Error; the published dilution and tau came from a NaN blend.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldPinnedBlendStateTest,
    "RealisticSensors.Thermal.NonFiniteHold.PinnedBlendState",
    TestFlags)
bool FRSThermalNonFiniteHoldPinnedBlendStateTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("PoisonPinned"));
    Subsys->PinLevel(K, 40.0f);
    const double T0 = Subsys->GetThermalSeconds();
    Subsys->AdvanceLevels(T0 + 60.0);
    const FThermalLevel Before = *Subsys->GetLevel(K);
    TestTrue(TEXT("the pin published a tau"), Before.LastSolvedTau_s > 0.0f);

    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonPinned"), TEXT("the blend state"), TEXT("BulkTempOffsetC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    Subsys->GetOrCreateLevel(K).Mat.BulkTempOffset_C = std::numeric_limits<float>::quiet_NaN();
    for (int32 i = 1; i <= 3; ++i)
    {
        int32 Held = -1;
        Subsys->AdvanceLevels(T0 + 60.0 + 60.0 * i, nullptr, EThermalDeepAdvance::Advance, &Held);
        const FThermalLevel& L = *Subsys->GetLevel(K);
        TestEqual(FString::Printf(TEXT("advance %d: one level held"), i), Held, 1);
        TestEqual(FString::Printf(TEXT("advance %d: the pin still holds"), i), L.T_C, 40.0f);
        TestTrue(FString::Printf(TEXT("advance %d: the dilution and the tau keep their last values"), i),
                 HoldBits(L.LastSolvedSolarDilution) == HoldBits(Before.LastSolvedSolarDilution)
                 && HoldBits(L.LastSolvedTau_s) == HoldBits(Before.LastSolvedTau_s));
    }
    return true;
}

// A held SURFACE seed is retried (review fix, 2026-11-01). The poison is the live solar gain: a NaN
// SolarBulkGain_C under an overhead sun makes the surface's DeltaSolarC NaN, while the deep seed (no
// sun driver: a day with no solar) stays finite, so this is the surface seed alone.
// RED (2026-11-01, 47603f29): the held seed stamped the clock, so the level left its cold start: after
// the repair a dt-0 advance took the released branch and the level stayed at its pre-seed 31 °C.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldSeedTest,
    "RealisticSensors.Thermal.NonFiniteHold.Seed",
    TestFlags)
bool FRSThermalNonFiniteHoldSeedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    UThermalClimateProfile* Profile = InstallProfile(Fx.World, Subsys);
    SpawnOverheadSun(Fx.World);
    if (!TestTrue(TEXT("precondition: the sun is up"), Subsys->GetSolarElevationFactor() > 0.0f)) { return false; }
    Profile->SolarBulkGain_C = std::numeric_limits<float>::quiet_NaN();

    const FThermalLevelKey K = TypeKey(TEXT("PoisonSeed"));
    Subsys->GetOrCreateLevel(K).T_C = 31.0f;   // the pre-seed value the hold keeps
    const FThermalLevel Fresh = *Subsys->GetLevel(K);

    // One Error for the whole episode: the seed is retried on every advance, and the latch holds.
    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonSeed"), TEXT("T_C"), TEXT("DeltaSolarC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);

    const double T0 = Subsys->GetThermalSeconds();
    for (int32 i = 0; i < 3; ++i)
    {
        int32 Held = -1;
        Subsys->AdvanceLevels(T0, nullptr, EThermalDeepAdvance::Advance, &Held);
        const FThermalLevel& L = *Subsys->GetLevel(K);
        TestEqual(FString::Printf(TEXT("poisoned %d: one level held"), i), Held, 1);
        TestTrue(FString::Printf(TEXT("poisoned %d: T_C keeps its pre-seed value (%.9g)"), i, L.T_C),
                 HoldBits(L.T_C) == HoldBits(31.0f));
        TestTrue(FString::Printf(TEXT("poisoned %d: the deep seed was not the poisoned part (seeded %d, %.4f)"),
                                 i, (int32)L.bDeepSeeded, L.T_deep_C), L.bDeepSeeded && FMath::IsFinite(L.T_deep_C));
        TestTrue(FString::Printf(TEXT("poisoned %d: the cold-start sentinel is kept (last_thermal_seconds %.3f)"), i,
                                 L.LastThermalSeconds), L.LastThermalSeconds < 0.0);
        TestTrue(FString::Printf(TEXT("poisoned %d: the tau keeps its value (%.9g)"), i, L.LastSolvedTau_s),
                 HoldBits(L.LastSolvedTau_s) == HoldBits(Fresh.LastSolvedTau_s));
    }

    // Repaired, on a frozen clock (dt 0): the next advance SEEDS the level — the value a healthy level
    // created now, from the same start, seeds to, bit for bit.
    Profile->SolarBulkGain_C = 40.0f;
    const FThermalLevelKey KHealthy = TypeKey(TEXT("HealthySeed"));
    Subsys->GetOrCreateLevel(KHealthy).T_C = 31.0f;
    int32 Held = -1;
    Subsys->AdvanceLevels(T0, nullptr, EThermalDeepAdvance::Advance, &Held);
    const FThermalLevel& L = *Subsys->GetLevel(K);
    const FThermalLevel& H = *Subsys->GetLevel(KHealthy);
    TestEqual(TEXT("repaired: nothing held"), Held, 0);
    TestTrue(FString::Printf(TEXT("repaired: the level is seeded, off its pre-seed 31 (%.6f)"), L.T_C),
             FMath::IsFinite(L.T_C) && FMath::Abs(L.T_C - 31.0f) > 0.01f);
    TestTrue(FString::Printf(TEXT("repaired: ...to the healthy level's seed, bit for bit (%.9g vs %.9g)"), L.T_C, H.T_C),
             HoldBits(L.T_C) == HoldBits(H.T_C));
    TestTrue(FString::Printf(TEXT("repaired: LastSolvedTau_s is set (%.3f)"), L.LastSolvedTau_s), L.LastSolvedTau_s > 0.0f);
    TestEqual(TEXT("repaired: the clock is stamped"), L.LastThermalSeconds, T0, 1e-9);
    return true;
}

// RED (2026-11-01, before the hold): converged = true over a NaN level, because the level fold
// `FMath::Max(NaN-so-far, finite)` returns the finite delta of the level after it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldSolveNotConvergedTest,
    "RealisticSensors.Thermal.NonFiniteHold.SolveNotConverged",
    TestFlags)
bool FRSThermalNonFiniteHoldSolveNotConvergedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // The poisoned level FIRST, a healthy one after it: the order that hid a NaN delta.
    const FThermalLevelKey KBad = TypeKey(TEXT("PoisonSolve"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(KBad);
        L.T_C = 30.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
        L.Mat.BulkTempOffset_C = std::numeric_limits<float>::quiet_NaN();
    }
    const FThermalLevelKey KGood = TypeKey(TEXT("HealthySolve"));
    Subsys->GetOrCreateLevel(KGood);

    // The solve re-seeds every released level's ground (a NaN seed: held). This level has no ground
    // term, so its surface still steps — and holds on the same NaN offset: one Error for each value.
    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonSolve"), TEXT("T_deep_C"), TEXT("BulkTempOffsetC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonSolve"), TEXT("T_C"), TEXT("BulkTempOffsetC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("SolveSteadyState did NOT converge: 1 level(s) and 0 component(s) held"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

    const FThermalSolveReport R = Subsys->SolveSteadyState(/*MaxIterations*/ 200, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 60.0f);
    TestFalse(TEXT("a solve with a held level has not converged"), R.bConverged);
    TestTrue(FString::Printf(TEXT("the reported max delta is finite (%.9g)"), R.FinalMaxDelta_C), FMath::IsFinite(R.FinalMaxDelta_C));
    TestTrue(FString::Printf(TEXT("the poisoned level keeps its value (%.9g)"), Subsys->GetLevel(KBad)->T_C),
             HoldBits(Subsys->GetLevel(KBad)->T_C) == HoldBits(30.0f));
    TestTrue(FString::Printf(TEXT("the healthy level solved (%.4f)"), Subsys->GetLevel(KGood)->T_C),
             FMath::IsFinite(Subsys->GetLevel(KGood)->T_C));
    return true;
}

// RED (2026-11-01, before the hold): the Tier-1 body went NaN, the Tier-2 body's NaN Q_net was
// clamped to +50 K a step (Clamp(NaN, lo, hi) is hi), and neither logged an Error.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldComponentTest,
    "RealisticSensors.Thermal.NonFiniteHold.Component",
    TestFlags)
bool FRSThermalNonFiniteHoldComponentTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // A sun, as every thermal world has (without one the resolver warns).
    AActor* SunActor = Fx.World->SpawnActor<AActor>();
    UThermalObjectComponent* Sun = NewObject<UThermalObjectComponent>(SunActor);
    Sun->Shape         = EThermalSourceShape::Directional;
    Sun->Temperature_C = 5500.0f;
    Sun->bSkipDynamics = true;
    SunActor->AddInstanceComponent(Sun);
    Sun->RegisterComponent();
    Sun->SetWorldRotation(FRotator(-90.0f, 0.0f, 0.0f));

    int32 Spawned = 0;
    auto SpawnBody = [&](EThermalDynamicsMode Mode)
    {
        AActor* Host = Fx.World->SpawnActor<AActor>();
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Host);
        C->Shape          = EThermalSourceShape::Sphere;
        C->ShapeExtent    = 40.0f;
        C->Temperature_C  = 20.0f;
        C->ThermalInertia = EThermalInertia::Fast;
        C->DynamicsMode   = Mode;
        Host->AddInstanceComponent(C);
        C->RegisterComponent();   // registered finite: the Tier-1 heat-gen Warning is for a real value
        C->SetWorldLocation(FVector(100000.0f * static_cast<float>(++Spawned), 0.0f, 0.0f));
        C->CurrentT_bulk_C = 21.5f;
        C->HeatGenerationRate_W = std::numeric_limits<float>::quiet_NaN();
        return C;
    };
    UThermalObjectComponent* Tier1 = SpawnBody(EThermalDynamicsMode::Tier1Relaxation);
    UThermalObjectComponent* Tier2 = SpawnBody(EThermalDynamicsMode::Tier2Physics);

    AddExpectedMessagePlain(TEXT("CurrentT_bulk_C is not finite (bad input: QGenW)"),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("CurrentT_bulk_C is not finite (bad input: HeatGenerationRate_W)"),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);

    for (int32 i = 1; i <= 3; ++i)
    {
        Subsys->AdvanceSeconds(1.0, 1.0f);
        TestTrue(FString::Printf(TEXT("step %d: the Tier-1 body keeps its last value (%.9g)"), i, Tier1->CurrentT_bulk_C),
                 HoldBits(Tier1->CurrentT_bulk_C) == HoldBits(21.5f));
        TestTrue(FString::Printf(TEXT("step %d: the Tier-2 body keeps its last value (%.9g)"), i, Tier2->CurrentT_bulk_C),
                 HoldBits(Tier2->CurrentT_bulk_C) == HoldBits(21.5f));
    }

    // A held body is not a converged one.
    AddExpectedMessagePlain(TEXT("SolveSteadyState did NOT converge: 0 level(s) and 2 component(s) held"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestFalse(TEXT("a solve over held bodies has not converged"),
              Subsys->SolveSteadyState(/*MaxIterations*/ 50, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 1.0f).bConverged);

    // Finite again: both step.
    Tier1->HeatGenerationRate_W = 0.0f;
    Tier2->HeatGenerationRate_W = 0.0f;
    Subsys->AdvanceSeconds(1.0, 1.0f);
    TestTrue(FString::Printf(TEXT("finite again: both bodies step (T1 %.6f, T2 %.6f)"), Tier1->CurrentT_bulk_C, Tier2->CurrentT_bulk_C),
             FMath::IsFinite(Tier1->CurrentT_bulk_C) && FMath::IsFinite(Tier2->CurrentT_bulk_C)
             && HoldBits(Tier1->CurrentT_bulk_C) != HoldBits(21.5f) && HoldBits(Tier2->CurrentT_bulk_C) != HoldBits(21.5f));
    return true;
}

// A held DEEP seed holds the whole level when its surface reads the ground (review fix, 2026-11-01): one
// hourly sample of the deep seed is NaN (an outside owner's sun arc at 03:00), the current hour is fine.
// With the deep temperature still unseeded a ground-coupled surface must not step against the 0 °C default.
// RED (2026-11-01, 47603f29): the surface stepped (T_C moved off 30) against T_deep_C = 0.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldDeepSeedHoldsSurfaceTest,
    "RealisticSensors.Thermal.NonFiniteHold.DeepSeedHoldsSurface",
    TestFlags)
bool FRSThermalNonFiniteHoldDeepSeedHoldsSurfaceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    InstallProfile(Fx.World, Subsys);
    Subsys->SetTimeSource(MakeShared<FNaNHourTimeSource>());

    const FThermalLevelKey K = TypeKey(TEXT("DeepSeedHeld"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.Mat.GroundThermalInertia_tiu = 1000.0f;   // the surface reads T_deep_C
        L.T_C = 30.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }
    AddExpectedMessagePlain(LevelHoldError(TEXT("DeepSeedHeld"), TEXT("T_deep_C"), TEXT("DeltaSolarC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    const double T0 = Subsys->GetThermalSeconds();
    for (int32 i = 1; i <= 3; ++i)
    {
        int32 Held = -1;
        Subsys->AdvanceLevels(T0 + 60.0 * i, nullptr, EThermalDeepAdvance::Advance, &Held);
        const FThermalLevel& L = *Subsys->GetLevel(K);
        TestEqual(FString::Printf(TEXT("advance %d: the level counts as held"), i), Held, 1);
        TestTrue(FString::Printf(TEXT("advance %d: T_C unchanged bit for bit (%.9g)"), i, L.T_C), HoldBits(L.T_C) == HoldBits(30.0f));
        TestFalse(FString::Printf(TEXT("advance %d: still unseeded"), i), L.bDeepSeeded);
        TestTrue(FString::Printf(TEXT("advance %d: the deep latch stays set"), i), L.bDeepHoldingNonFinite);
    }
    Subsys->SetTimeSource(nullptr);
    return true;
}

namespace
{
    /** A Tier-1 / Tier-2 / skip-dynamics body a kilometre from the others, registered with finite
     *  values (registration warns about a Tier-1 heat generation it can see), at CurrentT_bulk_C 21.5. */
    UThermalObjectComponent* SpawnHoldBody(UWorld* World, int32& Spawned, EThermalDynamicsMode Mode, bool bSkipDynamics = false)
    {
        AActor* Host = World->SpawnActor<AActor>();
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Host);
        C->Shape          = EThermalSourceShape::Sphere;
        C->ShapeExtent    = 40.0f;
        C->Temperature_C  = 20.0f;
        C->ThermalInertia = EThermalInertia::Fast;
        C->DynamicsMode   = Mode;
        C->bSkipDynamics  = bSkipDynamics;
        Host->AddInstanceComponent(C);
        C->RegisterComponent();
        C->SetWorldLocation(FVector(100000.0f * static_cast<float>(++Spawned), 0.0f, 0.0f));
        C->CurrentT_bulk_C = 21.5f;
        return C;
    }
}

// An INFINITE input is held like a NaN one (review fix, 2026-11-01). ComputeEquilibrium_C returned early
// only on IsNaN, so `Min(+inf, TClampC)` gave the clamp: FLT_MAX °C with no snow, 0 °C under snow — a
// finite answer the hold could not see.
// RED (2026-11-01, 47603f29): the +inf bodies stepped toward 3.4e38 and toward 0 (snow), the +inf level
// toward 3.4e38, with no Error; the -inf ones were already held (-inf is past every clamp).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldInfiniteInputTest,
    "RealisticSensors.Thermal.NonFiniteHold.InfiniteInput",
    TestFlags)
bool FRSThermalNonFiniteHoldInfiniteInputTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    SpawnOverheadSun(Fx.World);

    struct FBody { const TCHAR* What; UThermalObjectComponent* C; };
    TArray<FBody> Bodies;
    int32 Spawned = 0;
    for (const float Q : { std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() })
    {
        for (const bool bSnow : { false, true })
        {
            UThermalObjectComponent* C = SpawnHoldBody(Fx.World, Spawned, EThermalDynamicsMode::Tier1Relaxation);
            if (bSnow)
            {
                FAuthoredSurfaceCondition Snow;
                Snow.Kind = FName(TEXT("Snow"));
                Snow.Coverage = 1.0f;
                C->AuthoredSurfaceConditions.Add(Snow);
            }
            C->HeatGenerationRate_W = Q;
            Bodies.Add({ Q > 0.0f ? (bSnow ? TEXT("+inf under snow") : TEXT("+inf")) : (bSnow ? TEXT("-inf under snow") : TEXT("-inf")), C });
        }
    }
    {
        FThermalInputsProvenance Prov;
        const FThermalEqInputs In = Subsys->ResolveComponentInputs(Bodies[1].C, Subsys->GetEnvironmentAt(Bodies[1].C->GetComponentLocation()), &Prov);
        if (!TestEqual(TEXT("precondition: the snow body resolves the 0 °C snow clamp"), In.TClampC, 0.0f)) { return false; }
    }

    const FThermalLevelKey K = TypeKey(TEXT("InfiniteOffset"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.T_C = 30.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }
    // Seed its ground first (a dt-0 advance), so the surface is what the +inf offset reaches.
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds());
    if (!TestTrue(TEXT("precondition: the level's ground is seeded"), Subsys->GetLevel(K)->bDeepSeeded)) { return false; }
    Subsys->GetOrCreateLevel(K).T_C = 30.0f;
    Subsys->GetOrCreateLevel(K).Mat.BulkTempOffset_C = std::numeric_limits<float>::infinity();

    AddExpectedMessagePlain(TEXT("CurrentT_bulk_C is not finite (bad input: QGenW)"),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 4);
    AddExpectedMessagePlain(LevelHoldError(TEXT("InfiniteOffset"), TEXT("T_C"), TEXT("BulkTempOffsetC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 1; i <= 2; ++i)
    {
        Subsys->AdvanceSeconds(1.0, 1.0f);
        for (const FBody& B : Bodies)
        {
            TestTrue(FString::Printf(TEXT("step %d, %s: held at 21.5 (%.9g)"), i, B.What, B.C->CurrentT_bulk_C),
                     HoldBits(B.C->CurrentT_bulk_C) == HoldBits(21.5f));
        }
        TestTrue(FString::Printf(TEXT("step %d, the +inf offset level: held at 30 (%.9g)"), i, Subsys->GetLevel(K)->T_C),
                 HoldBits(Subsys->GetLevel(K)->T_C) == HoldBits(30.0f));
    }
    return true;
}

// PinLevel refuses a non-finite pin (review fix, 2026-11-01): it stored it as T_C, a NaN on the wire and
// in every reader. One Error per refused call; the level is not created, and an existing pin stays.
// RED (2026-11-01, 47603f29 + a PinLevel that returns true): accepted, T_C NaN, no Error.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldPinRefusedTest,
    "RealisticSensors.Thermal.NonFiniteHold.PinRefused",
    TestFlags)
bool FRSThermalNonFiniteHoldPinRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    AddExpectedMessagePlain(TEXT("PinLevel: refused a non-finite pin"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 3);
    const FThermalLevelKey KNew = TypeKey(TEXT("PinNaNNew"));
    TestFalse(TEXT("a NaN pin is refused"), Subsys->PinLevel(KNew, std::numeric_limits<float>::quiet_NaN()));
    TestTrue(TEXT("...and creates no level"), Subsys->GetLevel(KNew) == nullptr);

    const FThermalLevelKey K = TypeKey(TEXT("PinNaNExisting"));
    TestTrue(TEXT("a finite pin is taken"), Subsys->PinLevel(K, 40.0f));
    TestFalse(TEXT("+inf is refused"), Subsys->PinLevel(K, std::numeric_limits<float>::infinity()));
    TestFalse(TEXT("-inf is refused"), Subsys->PinLevel(K, -std::numeric_limits<float>::infinity()));
    const FThermalLevel* L = Subsys->GetLevel(K);
    TestTrue(TEXT("the existing pin stays 40"), L && L->bPinned && L->PinnedT_C == 40.0f && L->T_C == 40.0f);
    return true;
}

// A non-finite FixedTemperature_C holds and logs like the released branch (review fix, 2026-11-01).
// RED (2026-11-01, 47603f29): T_C became NaN.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldFixedTemperatureTest,
    "RealisticSensors.Thermal.NonFiniteHold.FixedTemperature",
    TestFlags)
bool FRSThermalNonFiniteHoldFixedTemperatureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("FixedNaN"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.Mat.bFixedTemperature = true;
        L.Mat.FixedTemperature_C = 50.0f;
    }
    const double T0 = Subsys->GetThermalSeconds();
    Subsys->AdvanceLevels(T0 + 60.0);
    TestEqual(TEXT("the fixed level holds its authored 50"), Subsys->GetLevel(K)->T_C, 50.0f);

    AddExpectedMessagePlain(LevelHoldError(TEXT("FixedNaN"), TEXT("T_C"), TEXT("FixedTemperature_C")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    Subsys->GetOrCreateLevel(K).Mat.FixedTemperature_C = std::numeric_limits<float>::quiet_NaN();
    for (int32 i = 1; i <= 3; ++i)
    {
        int32 Held = -1;
        Subsys->AdvanceLevels(T0 + 60.0 + 60.0 * i, nullptr, EThermalDeepAdvance::Advance, &Held);
        TestEqual(FString::Printf(TEXT("advance %d: held"), i), Held, 1);
        TestTrue(FString::Printf(TEXT("advance %d: T_C keeps 50 (%.9g)"), i, Subsys->GetLevel(K)->T_C),
                 HoldBits(Subsys->GetLevel(K)->T_C) == HoldBits(50.0f));
    }
    return true;
}

// A latch that no CURRENT step set does not count as held (review fix, 2026-11-01). NaN pin, one tick, a
// finite re-pin, a solve: the deep latch the NaN tick set stayed set under EThermalDeepAdvance::Hold (the
// solve never steps the ground), and the solve could never converge.
// RED (2026-11-01, 47603f29): converged = false, both times.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldStaleLatchTest,
    "RealisticSensors.Thermal.NonFiniteHold.StaleLatchNotHeld",
    TestFlags)
bool FRSThermalNonFiniteHoldStaleLatchTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("StalePin"));
    TestTrue(TEXT("a finite pin"), Subsys->PinLevel(K, 40.0f));
    const double T0 = Subsys->GetThermalSeconds();
    Subsys->AdvanceLevels(T0 + 60.0);
    // A NaN pin, written past PinLevel (which refuses one): the state a Blueprint or an older build leaves.
    Subsys->GetOrCreateLevel(K).PinnedT_C = std::numeric_limits<float>::quiet_NaN();
    AddExpectedMessagePlain(LevelHoldError(TEXT("StalePin"), TEXT("T_C"), TEXT("PinnedT_C")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    int32 Held = -1;
    Subsys->AdvanceLevels(T0 + 120.0, nullptr, EThermalDeepAdvance::Advance, &Held);
    TestEqual(TEXT("the NaN pin is held"), Held, 1);
    TestTrue(TEXT("...at its last value 40"), HoldBits(Subsys->GetLevel(K)->T_C) == HoldBits(40.0f));

    TestTrue(TEXT("a finite re-pin"), Subsys->PinLevel(K, 40.0f));
    const FThermalSolveReport R = Subsys->SolveSteadyState(/*MaxIterations*/ 10, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 60.0f);
    TestTrue(TEXT("the solve after the re-pin converges"), R.bConverged);

    // A latch left from an earlier episode, set directly: under Hold no current step sets it.
    Subsys->GetOrCreateLevel(K).bDeepHoldingNonFinite = true;
    Subsys->GetOrCreateLevel(K).bHoldingNonFinite = true;
    TestTrue(TEXT("stale latches alone do not block convergence"),
             Subsys->SolveSteadyState(/*MaxIterations*/ 10, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 60.0f).bConverged);
    return true;
}

// DiurnalSpinup does not cold-start to a non-finite air temperature, and reports converged = false when
// anything was held (review fix, 2026-11-01).
// RED (2026-11-01, 47603f29): the cold start wrote NaN to the body and the level, and the spin-up
// reported converged = true.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldSpinupTest,
    "RealisticSensors.Thermal.NonFiniteHold.Spinup",
    TestFlags)
bool FRSThermalNonFiniteHoldSpinupTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    UThermalClimateProfile* Profile = InstallProfile(Fx.World, Subsys);
    int32 Spawned = 0;
    UThermalObjectComponent* Body = SpawnHoldBody(Fx.World, Spawned, EThermalDynamicsMode::Tier1Relaxation);
    const FThermalLevelKey K = TypeKey(TEXT("PoisonSpinup"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.T_C = 30.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }
    Profile->AirTemperatureMean_C     = std::numeric_limits<float>::quiet_NaN();

    AddExpectedMessagePlain(TEXT("CurrentT_bulk_C is not finite (bad input: the air temperature)"),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonSpinup"), TEXT("T_C"), TEXT("the air temperature")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    // Each deep sample starts T_self at the air temperature: the Error names the air, the bad input.
    AddExpectedMessagePlain(LevelHoldError(TEXT("PoisonSpinup"), TEXT("T_deep_C"), TEXT("AirC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("DiurnalSpinup: 1 level(s) and 1 component(s) were held"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    const FThermalSolveReport R = Subsys->DiurnalSpinup(/*TargetHour*/ 13.0f, /*FromHour*/ 12.0f, /*InternalStep_s*/ 600.0f);
    TestFalse(TEXT("a spin-up that held values has not converged"), R.bConverged);
    TestTrue(FString::Printf(TEXT("the body keeps its value (%.9g)"), Body->CurrentT_bulk_C), HoldBits(Body->CurrentT_bulk_C) == HoldBits(21.5f));
    TestTrue(FString::Printf(TEXT("the level keeps its value (%.9g)"), Subsys->GetLevel(K)->T_C), HoldBits(Subsys->GetLevel(K)->T_C) == HoldBits(30.0f));
    return true;
}

// The skip-dynamics hold (test gap, review 2026-11-01): a held-at-target body whose Temperature_C is NaN
// keeps its last value. Seen red on a planted build that applied the skip-dynamics update unchecked.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldSkipDynamicsTest,
    "RealisticSensors.Thermal.NonFiniteHold.SkipDynamics",
    TestFlags)
bool FRSThermalNonFiniteHoldSkipDynamicsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    SpawnOverheadSun(Fx.World);
    int32 Spawned = 0;
    // A dynamic body too: AdvanceSeconds steps nothing in a world with no dynamic component and no level.
    SpawnHoldBody(Fx.World, Spawned, EThermalDynamicsMode::Tier1Relaxation);
    UThermalObjectComponent* Fire = SpawnHoldBody(Fx.World, Spawned, EThermalDynamicsMode::Tier1Relaxation, /*bSkipDynamics*/ true);
    Fire->bSourceEnabled = true;
    Fire->Temperature_C = std::numeric_limits<float>::quiet_NaN();
    AddExpectedMessagePlain(TEXT("(skip-dynamics): CurrentT_bulk_C is not finite (bad input: Temperature_C)"),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 1; i <= 3; ++i)
    {
        Subsys->AdvanceSeconds(1.0, 1.0f);
        TestTrue(FString::Printf(TEXT("step %d: held at 21.5 (%.9g)"), i, Fire->CurrentT_bulk_C), HoldBits(Fire->CurrentT_bulk_C) == HoldBits(21.5f));
    }
    return true;
}

// The deep-step hold (test gap, review 2026-11-01). No input a running world reaches makes a deep step
// non-finite (both halves are finite and the restore factor is in [0, 1]), so the test writes the state:
// T_deep_C at -3e38 under a +3e38 pin overflows `T_d − T` to -inf. Seen red on a planted build that stored
// the deep step unchecked. The pin's blend overflows too (h_r = 4·ε·σ·T_m³), hence its own Error.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldDeepStepTest,
    "RealisticSensors.Thermal.NonFiniteHold.DeepStep",
    TestFlags)
bool FRSThermalNonFiniteHoldDeepStepTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const FThermalLevelKey K = TypeKey(TEXT("DeepOverflow"));
    TestTrue(TEXT("a finite (if absurd) pin is taken"), Subsys->PinLevel(K, 3.0e38f));
    const double T0 = Subsys->GetThermalSeconds();
    AddExpectedMessagePlain(LevelHoldError(TEXT("DeepOverflow"), TEXT("the blend state"), TEXT("the step")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    Subsys->AdvanceLevels(T0 + 60.0);   // seeds the ground (a no-ground, air-started sample: finite)
    if (!TestTrue(TEXT("precondition: the ground seeded"), Subsys->GetLevel(K)->bDeepSeeded)) { return false; }
    Subsys->GetOrCreateLevel(K).T_deep_C = -3.0e38f;

    AddExpectedMessagePlain(LevelHoldError(TEXT("DeepOverflow"), TEXT("T_deep_C"), TEXT("the step")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 1; i <= 3; ++i)
    {
        int32 Held = -1;
        Subsys->AdvanceLevels(T0 + 60.0 + 600.0 * i, nullptr, EThermalDeepAdvance::Advance, &Held);
        TestEqual(FString::Printf(TEXT("advance %d: held"), i), Held, 1);
        TestTrue(FString::Printf(TEXT("advance %d: T_deep_C keeps -3e38 (%.9g)"), i, Subsys->GetLevel(K)->T_deep_C),
                 HoldBits(Subsys->GetLevel(K)->T_deep_C) == HoldBits(-3.0e38f));
    }
    return true;
}

// A held GROUND RE-SEED is a held value (review fix, 2026-11-01). The level's ground was seeded; then one
// sampled hour of the arc goes NaN. SolveSteadyState re-seeds every released level's ground and ignored
// the refusal, so the solve stepped against the kept ground and reported converged; ColdStartLevels'
// seed re-seeds it too, and seeded the surface against it, leaving its cold start.
// RED (2026-11-01, 885b16c0): "a solve whose ground re-seed was held has not converged" (it converged),
// and "ColdStartLevels: the cold-start sentinel is kept" (it was stamped).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldGroundReseedHeldTest,
    "RealisticSensors.Thermal.NonFiniteHold.GroundReseedHeld",
    TestFlags)
bool FRSThermalNonFiniteHoldGroundReseedHeldTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    InstallProfile(Fx.World, Subsys);
    const TSharedPtr<FNaNHourTimeSource> Arc = MakeShared<FNaNHourTimeSource>();
    Arc->bNaN = false;
    Subsys->SetTimeSource(Arc);

    const FThermalLevelKey K = TypeKey(TEXT("GroundReseed"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.Mat.GroundThermalInertia_tiu = 1000.0f;   // the surface reads its ground
        L.T_C = 30.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + 60.0);
    if (!TestTrue(TEXT("precondition: the ground is seeded under a healthy arc"), Subsys->GetLevel(K)->bDeepSeeded))
    {
        return false;
    }
    const float Deep = Subsys->GetLevel(K)->T_deep_C;

    Arc->bNaN = true;
    AddExpectedMessagePlain(LevelHoldError(TEXT("GroundReseed"), TEXT("T_deep_C"), TEXT("DeltaSolarC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    // Twice: this solve, and the one after ColdStartLevels below, where the level's re-seed AND its loop
    // seed are both held — one level, counted once (review fix, 2026-11-01: it was counted twice).
    AddExpectedMessagePlain(TEXT("SolveSteadyState did NOT converge: 1 level(s) and 0 component(s) held"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    const FThermalSolveReport R = Subsys->SolveSteadyState(/*MaxIterations*/ 20000, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 600.0f);
    TestFalse(TEXT("a solve whose ground re-seed was held has not converged"), R.bConverged);
    TestEqual(TEXT("...and reports one held value"), R.Held, 1);
    TestTrue(TEXT("...and the kept ground is unchanged"), HoldBits(Subsys->GetLevel(K)->T_deep_C) == HoldBits(Deep));

    // ColdStartLevels re-seeds the ground inside the surface seed: held there, the surface is not seeded
    // against the kept ground, and the cold start stays owed.
    const float TBefore = Subsys->GetLevel(K)->T_C;
    Subsys->ColdStartLevels();
    const FThermalLevel& L = *Subsys->GetLevel(K);
    TestTrue(TEXT("ColdStartLevels: the cold-start sentinel is kept"), L.LastThermalSeconds < 0.0);
    TestTrue(FString::Printf(TEXT("ColdStartLevels: T_C unchanged bit for bit (%.9g, was %.9g)"), L.T_C, TBefore),
             HoldBits(L.T_C) == HoldBits(TBefore));

    // A solve now: the level's ground re-seed is held, and so is its cold-start seed in the loop.
    const FThermalSolveReport R2 = Subsys->SolveSteadyState(/*MaxIterations*/ 20000, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 600.0f);
    TestFalse(TEXT("re-seed and loop seed both held: not converged"), R2.bConverged);
    TestEqual(TEXT("...one level, counted once"), R2.Held, 1);
    Subsys->SetTimeSource(nullptr);
    return true;
}

// DiurnalSpinup counts a held ground re-seed as held (review fix, 2026-11-01), as the solve does: a seeded
// ground-coupled level, then one sampled hour of the arc goes NaN. The spin-up re-seeds every released
// level's ground and ignored the refusal, marching against the kept ground and reporting converged.
// RED (2026-11-01, 16bed306): "a spin-up whose ground re-seed was held has not converged" (it converged).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldSpinupReseedHeldTest,
    "RealisticSensors.Thermal.NonFiniteHold.SpinupReseedHeld",
    TestFlags)
bool FRSThermalNonFiniteHoldSpinupReseedHeldTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    InstallProfile(Fx.World, Subsys);
    const TSharedPtr<FNaNHourTimeSource> Arc = MakeShared<FNaNHourTimeSource>();
    Arc->bNaN = false;
    Subsys->SetTimeSource(Arc);

    const FThermalLevelKey K = TypeKey(TEXT("SpinupReseed"));
    {
        FThermalLevel& L = Subsys->GetOrCreateLevel(K);
        L.Mat.GroundThermalInertia_tiu = 1000.0f;
        L.T_C = 30.0f;
        L.LastThermalSeconds = Subsys->GetThermalSeconds();
    }
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + 60.0);
    if (!TestTrue(TEXT("precondition: the ground is seeded under a healthy arc"), Subsys->GetLevel(K)->bDeepSeeded))
    {
        return false;
    }

    Arc->bNaN = true;
    AddExpectedMessagePlain(LevelHoldError(TEXT("SpinupReseed"), TEXT("T_deep_C"), TEXT("DeltaSolarC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("DiurnalSpinup: 1 level(s) and 0 component(s) were held"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    // Under an outside owner the spin-up must end on the owner's hour (12:00).
    const FThermalSolveReport R = Subsys->DiurnalSpinup(/*TargetHour*/ 12.0f, /*FromHour*/ 11.0f, /*InternalStep_s*/ 600.0f);
    TestFalse(TEXT("a spin-up whose ground re-seed was held has not converged"), R.bConverged);
    TestEqual(TEXT("...one held value"), R.Held, 1);
    Subsys->SetTimeSource(nullptr);
    return true;
}

// A level with NO ground term steps exactly as it would have under a held deep seed (review fix,
// 2026-11-01): its blend never reads T_d, so freezing it was wrong. The same fresh level is cold-started
// and stepped in two worlds, one whose sun arc is NaN at 03:00 (its deep seed held) and one healthy;
// every T_C must match bit for bit.
// RED (2026-11-01, 885b16c0): the held world's level stayed at its pre-seed 31 °C.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonFiniteHoldNoGroundStepsTest,
    "RealisticSensors.Thermal.NonFiniteHold.NoGroundSteps",
    TestFlags)
bool FRSThermalNonFiniteHoldNoGroundStepsTest::RunTest(const FString& Parameters)
{
    struct FRun { TArray<float> T; TArray<int32> Held; bool bDeepSeeded = true; };
    auto Run = [this](bool bNaNHour) -> FRun
    {
        FRun Out;
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
        if (!Subsys) { return Out; }
        InstallProfile(Fx.World, Subsys);
        const TSharedPtr<FNaNHourTimeSource> Arc = MakeShared<FNaNHourTimeSource>();
        Arc->bNaN = bNaNHour;
        Subsys->SetTimeSource(Arc);
        const FThermalLevelKey K = TypeKey(TEXT("NoGround"));
        Subsys->GetOrCreateLevel(K).T_C = 31.0f;   // fresh: a cold start, then two steps
        const double T0 = Subsys->GetThermalSeconds();
        for (int32 i = 0; i < 3; ++i)
        {
            // After the seed, put the level back off its equilibrium (31 °C), so the steps relax and
            // MOVE it: a seeded level stepping at a fixed environment stays at its fixed point.
            if (i == 1) { Subsys->GetOrCreateLevel(K).T_C = 31.0f; }
            int32 Held = -1;
            Subsys->AdvanceLevels(T0 + 60.0 * i, nullptr, EThermalDeepAdvance::Advance, &Held);
            Out.T.Add(Subsys->GetLevel(K)->T_C);
            Out.Held.Add(Held);
        }
        Out.bDeepSeeded = Subsys->GetLevel(K)->bDeepSeeded;
        Subsys->SetTimeSource(nullptr);
        return Out;
    };

    const FRun Healthy = Run(false);
    AddExpectedMessagePlain(LevelHoldError(TEXT("NoGround"), TEXT("T_deep_C"), TEXT("DeltaSolarC")),
        ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    const FRun Held = Run(true);
    if (!TestEqual(TEXT("both worlds ran"), Held.T.Num(), Healthy.T.Num()) || Healthy.T.Num() != 3) { return false; }
    TestTrue(TEXT("precondition: the healthy world's ground seeded, the NaN-hour world's did not"),
             Healthy.bDeepSeeded && !Held.bDeepSeeded);
    TestTrue(FString::Printf(TEXT("precondition: the level seeds, then steps down from 31 (%.6f, %.6f, %.6f)"), Healthy.T[0], Healthy.T[1], Healthy.T[2]),
             HoldBits(Healthy.T[0]) != HoldBits(31.0f) && HoldBits(Healthy.T[1]) != HoldBits(31.0f)
             && HoldBits(Healthy.T[2]) != HoldBits(Healthy.T[1]));
    for (int32 i = 0; i < 3; ++i)
    {
        TestTrue(FString::Printf(TEXT("advance %d: T_C bit for bit as in the healthy world (%.9g vs %.9g)"), i, Held.T[i], Healthy.T[i]),
                 HoldBits(Held.T[i]) == HoldBits(Healthy.T[i]));
        TestEqual(FString::Printf(TEXT("advance %d: the healthy world holds nothing"), i), Healthy.Held[i], 0);
        TestEqual(FString::Printf(TEXT("advance %d: the held ground counts as held"), i), Held.Held[i], 1);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
