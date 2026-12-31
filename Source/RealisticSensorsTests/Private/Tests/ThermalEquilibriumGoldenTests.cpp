// ThermalEquilibriumGoldenTests.cpp — golden-scenario parity for the one pure Tier-1
// equilibrium (surface-state contract §4). Ports S1-S7 from §9 of
// docs/references/RESEARCH_tier1_reference_model.md (the thermal host project), whose values
// are independently verified by that document's Python cross-check. If one of these
// misses, the PORT is wrong — never the expectation.
//
// Scenario spec: a 1 × 1 × 0.1 m plate, A_surf = 2.4 m², ε = 0.95, α_solar = 0.7,
// τ_preset = 1800 s, T_air = 25 °C, T_self starts at 60 °C, K = 5.0 in the forced fit.
#include "Misc/AutomationTest.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Math/RandomStream.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    // The plate, before any scenario-specific forcing is applied.
    FThermalEqInputs MakePlate()
    {
        FThermalEqInputs In;
        In.TSelfC           = 60.0f;
        In.AirC             = 25.0f;
        In.SkyC             = -10.0f;   // only reached when FSky > 0
        In.FSky             = 0.0f;
        In.Eps              = 0.95f;
        In.HcNaturalWPerM2K = 4.0f;
        In.ASurfM2          = 2.4f;
        return In;
    }

    constexpr float kTauPreset_s = 1800.0f;
    constexpr float kTeqTol      = 0.01f;    // the reference table rounds T_eq to 2 dp
    constexpr float kTauTol      = 0.002f;   // ... and τ_eff to whole seconds
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalEqGoldenScenariosTest,
    "RealisticSensors.Thermal.Equilibrium.GoldenScenarios",
    TestFlags)
bool FRSThermalEqGoldenScenariosTest::RunTest(const FString& Parameters)
{
    auto Check = [this](const TCHAR* Name, const FThermalEqInputs& In,
                        float ExpectedTeq_C, float ExpectedTauScale)
    {
        float TauScale = -1.0f;
        const float Teq = ComputeEquilibrium_C(In, &TauScale);
        TestEqual(*FString::Printf(TEXT("%s T_eq"), Name), Teq, ExpectedTeq_C, kTeqTol);
        TestEqual(*FString::Printf(TEXT("%s tauScale"), Name), TauScale, ExpectedTauScale, kTauTol);
    };

    // S1 — indoor calm, no sky. The plate relaxes to air; τ untouched.
    {
        FThermalEqInputs In = MakePlate();
        Check(TEXT("S1 indoor calm"), In, 25.00f, 1.0f);
    }

    // S2 — outdoor noon, clear sky (F_sky = 1, T_sky = −10 °C), ΔSolar = +12 °C.
    {
        FThermalEqInputs In = MakePlate();
        In.FSky        = 1.0f;
        In.DeltaSolarC = 12.0f;
        Check(TEXT("S2 outdoor noon"), In, 14.99f, 1.0f);
    }

    // S3 — S2 plus 5 m/s wind: h_c 4 → 4 + 5·5^0.8 ≈ 22.1, so the air term dominates
    // and τ_eff falls to 671 s.
    {
        FThermalEqInputs In = MakePlate();
        In.FSky        = 1.0f;
        In.DeltaSolarC = 12.0f;
        In.VRelMps     = 5.0f;
        Check(TEXT("S3 outdoor noon + wind"), In, 28.79f, 671.0f / kTauPreset_s);
    }

    // S4 — indoor plus an 80 °C source at 1 m (Coupling·Vis = 0.05 m², fully visible).
    {
        FThermalEqInputs In = MakePlate();
        In.SourceCouplingSumM2   = 0.05f;
        In.SourceCouplingTSumM2C = 0.05f * 80.0f;
        Check(TEXT("S4 indoor + hot source"), In, 25.71f, 1777.0f / kTauPreset_s);
    }

    // S5 — the same coupling to a −20 °C sink: same τ (conductance is sign-blind),
    // T_eq pulled the other way.
    {
        FThermalEqInputs In = MakePlate();
        In.SourceCouplingSumM2   = 0.05f;
        In.SourceCouplingTSumM2C = 0.05f * -20.0f;
        Check(TEXT("S5 indoor + cold sink"), In, 24.42f, 1777.0f / kTauPreset_s);
    }

    // S6 — everything at once: sky, solar, wind and the 80 °C source.
    {
        FThermalEqInputs In = MakePlate();
        In.FSky                  = 1.0f;
        In.DeltaSolarC           = 12.0f;
        In.VRelMps               = 5.0f;
        In.SourceCouplingSumM2   = 0.05f;
        In.SourceCouplingTSumM2C = 0.05f * 80.0f;
        Check(TEXT("S6 outdoor + wind + source"), In, 29.04f, 668.0f / kTauPreset_s);
    }

    // S7 — indoor calm with 100 W of internal generation: Q/(W_env·A) ≈ +3.87 K on S1,
    // and τ is untouched (a zeroth-order input, not a conductance).
    {
        FThermalEqInputs In = MakePlate();
        In.QGenW = 100.0f;
        Check(TEXT("S7 indoor + Q_gen"), In, 28.87f, 1.0f);
    }

    return true;
}

// StepLevel_C — the relaxation step (reference model eq. 11) and its τ floor.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalEqStepLevelTest,
    "RealisticSensors.Thermal.Equilibrium.StepLevel",
    TestFlags)
bool FRSThermalEqStepLevelTest::RunTest(const FString& Parameters)
{
    const float T0 = 60.0f;
    const float Teq = 25.0f;
    const float Tau = 1800.0f;

    // One τ of elapsed time closes 1 − e⁻¹ ≈ 0.632 of the gap (§7 f(τ)).
    {
        const float T = StepLevel_C(T0, Teq, Tau, /*TauScale=*/1.0f, /*Dt=*/Tau);
        const float Fraction = (T0 - T) / (T0 - Teq);
        TestEqual(TEXT("f(tau) = 0.632"), Fraction, 0.6321206f, 1e-3f);
    }

    // Dt = 0 is a no-op regardless of the other terms.
    {
        const float T = StepLevel_C(T0, Teq, Tau, /*TauScale=*/0.01f, /*Dt=*/0.0f);
        TestEqual(TEXT("dt=0 leaves the level unchanged"), T, T0, 1e-4f);
    }

    // The 0.1 s floor: a τ_preset·τ_scale below it is raised to exactly 0.1 s, so a 1 s
    // step is 10 τ and lands 35·e⁻¹⁰ ≈ 0.0016 °C short of T_eq — and a zero preset
    // cannot produce a NaN. Asserting the floored value (not "== T_eq") is what makes
    // this a test of the floor rather than of the exponential.
    {
        const float TFloored = Teq + (T0 - Teq) * FMath::Exp(-1.0f / 0.1f);

        const float T = StepLevel_C(T0, Teq, /*TauPreset=*/1.0f, /*TauScale=*/0.001f, /*Dt=*/1.0f);
        TestEqual(TEXT("tau floor pins a tiny tau at 0.1 s"), T, TFloored, 1e-4f);

        const float TZero = StepLevel_C(T0, Teq, /*TauPreset=*/0.0f, /*TauScale=*/1.0f, /*Dt=*/1.0f);
        TestEqual(TEXT("zero preset is floored, not NaN"), TZero, TFloored, 1e-4f);
    }

    return true;
}

// ----------------------------------------------------------------------------
// A NaN equilibrium stays NaN (testbed 2.1i, FIXME fix). The final snow clamp was
// `FMath::Min(T_eq, TClampC)`, and `Min(NaN, x)` is x: a NaN T_eq came back as FLT_MAX °C with
// no clamp set, and as the clamp itself (0 °C, a valid-looking answer) under snow. NaN is the
// sensor's own "no data" (thermal marks no-hit as NaN), so it is the honest answer here. It is the
// pure function's answer only: UThermalWorldSubsystem never stores it (the hold, NonFiniteHold.*).
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalEqNaNStaysNaNTest,
    "RealisticSensors.Thermal.Equilibrium.NaNStaysNaN",
    TestFlags)
bool FRSThermalEqNaNStaysNaNTest::RunTest(const FString& Parameters)
{
    // bNaN: the case must come back NaN exactly; otherwise (an infinity) it must come back not finite.
    struct FCase { const TCHAR* What; void (*Poison)(FThermalEqInputs&); bool bNaN = true; };
    const FCase Cases[] = {
        { TEXT("a NaN solar rise"),        [](FThermalEqInputs& In) { In.DeltaSolarC = std::numeric_limits<float>::quiet_NaN(); } },
        { TEXT("a NaN air temperature"),   [](FThermalEqInputs& In) { In.AirC = std::numeric_limits<float>::quiet_NaN(); } },
        { TEXT("a NaN authored offset"),   [](FThermalEqInputs& In) { In.BulkTempOffsetC = std::numeric_limits<float>::quiet_NaN(); } },
        { TEXT("a NaN deep temperature"),  [](FThermalEqInputs& In) { In.GroundHWPerM2K = 2.0f; In.TDeepC = std::numeric_limits<float>::quiet_NaN(); } },
        // An infinity is not clamped either (review fix, 2026-11-01): `Min(+inf, TClampC)` is the clamp.
        // RED (47603f29): "a +inf authored offset, snow clamp 0 °C: T_eq is not finite (got 0)".
        { TEXT("a +inf authored offset"),  [](FThermalEqInputs& In) { In.BulkTempOffsetC = std::numeric_limits<float>::infinity(); }, false },
        { TEXT("a -inf authored offset"),  [](FThermalEqInputs& In) { In.BulkTempOffsetC = -std::numeric_limits<float>::infinity(); }, false },
        { TEXT("a +inf heat generation"),  [](FThermalEqInputs& In) { In.QGenW = std::numeric_limits<float>::infinity(); }, false },
    };
    for (const FCase& C : Cases)
    {
        for (const float Clamp : { TNumericLimits<float>::Max(), 0.0f })
        {
            FThermalEqInputs In = MakePlate();
            In.TClampC = Clamp;
            C.Poison(In);
            const float Teq = ComputeEquilibrium_C(In);
            TestTrue(*FString::Printf(TEXT("%s, %s: T_eq is %s (got %.9g)"), C.What,
                                      Clamp == 0.0f ? TEXT("snow clamp 0 °C") : TEXT("no clamp"),
                                      C.bNaN ? TEXT("NaN") : TEXT("not finite"), Teq),
                     C.bNaN ? FMath::IsNaN(Teq) : !FMath::IsFinite(Teq));
        }
    }
    // The clamp itself still holds for a finite answer.
    {
        FThermalEqInputs In = MakePlate();
        In.DeltaSolarC = 12.0f;
        In.TClampC = 0.0f;
        TestEqual(TEXT("a finite T_eq above the snow clamp is the clamp"), ComputeEquilibrium_C(In), 0.0f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Bit-identical for valid input (testbed 2.1i, FIXME fix): a deterministic sweep of finite,
// physically valid inputs, half of them under a snow clamp, against OldComputeEquilibrium_C — a
// COPY of the pre-fix function (RS 0ebf45bc), comments dropped — bit for bit over T_eq, the tau
// scale and the whole FThermalEqDetail. A copy, not a recorded hash: both run on this machine's
// CRT (FMath::Pow), so a CPU that takes another powf path moves both alike. Every T_eq in the sweep
// must be finite, which is what makes it valid input.
// ----------------------------------------------------------------------------
namespace
{
    /** ComputeEquilibrium_C as it was at RS 0ebf45bc, comments dropped. Keep it verbatim: it is the
     *  reference the sweep below holds the live function to. */
    float OldComputeEquilibrium_C(const FThermalEqInputs& In, float* OutTauScale, FThermalEqDetail* OutDetail)
    {
        constexpr float OldForcedConvectionK = 5.0f;   // GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 at 0ebf45bc
        constexpr float SigmaSB = 5.670374419e-8f;
        constexpr float TC2K = 273.15f;
        const float Eps_A    = FMath::Clamp(In.Eps, 0.0f, 1.0f);
        const float T_self_K = In.TSelfC + TC2K;
        const float T_air_K  = In.AirC + TC2K;
        const float T_m_K    = 0.5f * (T_self_K + T_air_K);
        const float h_c_natural = In.HcNaturalWPerM2K;
        const float ForcedMultiplier = RS::Thermal::SanitizeForcedConvectionMultiplier(In.ForcedConvectionMultiplier);
        const float h_c      = h_c_natural
            + OldForcedConvectionK * ForcedMultiplier * FMath::Pow(In.VRelMps, 0.8f);
        const float h_r      = 4.0f * Eps_A * SigmaSB * T_m_K * T_m_K * T_m_K;
        const float W_env    = FMath::Max(h_c + h_r, (float)KINDA_SMALL_NUMBER);
        const float A_self_m2  = FMath::Max(In.ASurfM2, 1e-3f);
        const float W_baseline = FMath::Max(h_c_natural + h_r, (float)KINDA_SMALL_NUMBER);
        const float T_env_C = (h_c * In.AirC
                               + h_r * In.FSky * In.SkyC
                               + h_r * (1.0f - In.FSky) * In.AirC) / W_env;
        float DeltaHeatGen_C = 0.0f;
        if (!FMath::IsNearlyZero(In.QGenW))
        {
            DeltaHeatGen_C = In.QGenW / (W_env * A_self_m2);
        }
        const float DeltaEvap_C = In.SurfFluxWPerM2 / W_env;
        double WeightTotal = (double)W_env;
        double WeightedSum = WeightTotal * (double)(T_env_C + In.DeltaSolarC + DeltaHeatGen_C + DeltaEvap_C
                                                    + In.BulkTempOffsetC);
        const float w_pa_sum  = h_r * In.SourceCouplingSumM2 / A_self_m2;
        const float wT_pa_sum = h_r * In.SourceCouplingTSumM2C / A_self_m2;
        WeightedSum += (double)wT_pa_sum;
        WeightTotal += (double)w_pa_sum;
        const float h_g = FMath::Max(In.GroundHWPerM2K, 0.0f);
        if (h_g > 0.0f)
        {
            WeightedSum += (double)h_g * (double)In.TDeepC;
            WeightTotal += (double)h_g;
        }
        const float AirScale = RS::Thermal::SanitizeAirCouplingScale(In.AirCouplingScale);
        const float h_x = (AirScale - 1.0f) * h_c;
        if (h_x > 0.0f)
        {
            WeightedSum += (double)h_x * (double)In.AirC;
            WeightTotal += (double)h_x;
        }
        if (OutDetail)
        {
            const double H = FMath::Max((float)WeightTotal, (float)KINDA_SMALL_NUMBER);
            OutDetail->WeightTotalWPerM2K = (float)WeightTotal;
            OutDetail->SolarDilution      = (float)((double)W_env / H);
            OutDetail->SolarRiseC         = In.DeltaSolarC * OutDetail->SolarDilution;
            OutDetail->AirExtraHWPerM2K   = h_x;
        }
        if (OutTauScale)
        {
            const double W_actual = FMath::Max((float)WeightTotal, (float)KINDA_SMALL_NUMBER);
            *OutTauScale = (float)FMath::Clamp((double)W_baseline / W_actual, 0.01, 1.0);
        }
        const float T_eq_raw = (WeightTotal > (double)KINDA_SMALL_NUMBER)
            ? (float)(WeightedSum / WeightTotal)
            : (T_env_C + In.DeltaSolarC + DeltaHeatGen_C + DeltaEvap_C + In.BulkTempOffsetC);
        return FMath::Min(T_eq_raw, In.TClampC);
    }

    bool SameBits(float A, float B)
    {
        uint32 BA, BB;
        FMemory::Memcpy(&BA, &A, sizeof(BA));
        FMemory::Memcpy(&BB, &B, sizeof(BB));
        return BA == BB;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalEqFiniteUnchangedTest,
    "RealisticSensors.Thermal.Equilibrium.FiniteUnchanged",
    TestFlags)
bool FRSThermalEqFiniteUnchangedTest::RunTest(const FString& Parameters)
{
    constexpr int32 kSweep = 100000;

    FRandomStream R(0x5EED2104);
    int32 NonFinite = 0, Clamped = 0, Mismatches = 0;
    for (int32 i = 0; i < kSweep; ++i)
    {
        FThermalEqInputs In;
        In.TSelfC                     = R.FRandRange(-40.0f, 90.0f);
        In.AirC                       = R.FRandRange(-40.0f, 50.0f);
        In.SkyC                       = R.FRandRange(-80.0f, 30.0f);
        In.FSky                       = R.FRand();
        In.Eps                        = R.FRand();
        In.HcNaturalWPerM2K           = R.FRandRange(0.0f, 20.0f);
        In.VRelMps                    = R.FRandRange(0.0f, 20.0f);
        In.ForcedConvectionMultiplier = R.FRandRange(0.0f, 3.0f);
        In.DeltaSolarC                = R.FRandRange(0.0f, 30.0f);
        In.QGenW                      = R.FRand() < 0.2f ? R.FRandRange(0.0f, 500.0f) : 0.0f;
        In.ASurfM2                    = R.FRandRange(0.01f, 10.0f);
        In.SurfFluxWPerM2             = R.FRand() < 0.2f ? R.FRandRange(-200.0f, 200.0f) : 0.0f;
        In.SourceCouplingSumM2        = R.FRand() < 0.2f ? R.FRandRange(0.0f, 0.2f) : 0.0f;
        In.SourceCouplingTSumM2C      = In.SourceCouplingSumM2 * R.FRandRange(-20.0f, 200.0f);
        In.TClampC                    = (i & 1) ? R.FRandRange(-10.0f, 40.0f) : TNumericLimits<float>::Max();
        In.GroundHWPerM2K             = R.FRand() < 0.5f ? R.FRandRange(0.0f, 20.0f) : 0.0f;
        In.TDeepC                     = R.FRandRange(-20.0f, 40.0f);
        In.AirCouplingScale           = R.FRandRange(0.5f, 25.0f);
        In.BulkTempOffsetC            = R.FRandRange(-5.0f, 15.0f);

        float TauNew = -1.0f, TauOld = -1.0f;
        FThermalEqDetail DNew, DOld;
        const float New = ComputeEquilibrium_C(In, &TauNew, &DNew);
        const float Old = OldComputeEquilibrium_C(In, &TauOld, &DOld);
        if (!FMath::IsFinite(New)) { ++NonFinite; }
        if (New == In.TClampC)     { ++Clamped; }
        const bool bSame = SameBits(New, Old) && SameBits(TauNew, TauOld)
            && SameBits(DNew.WeightTotalWPerM2K, DOld.WeightTotalWPerM2K)
            && SameBits(DNew.SolarDilution, DOld.SolarDilution)
            && SameBits(DNew.SolarRiseC, DOld.SolarRiseC)
            && SameBits(DNew.AirExtraHWPerM2K, DOld.AirExtraHWPerM2K);
        if (!bSame && ++Mismatches <= 10)
        {
            AddError(FString::Printf(TEXT("input %d: T_eq old %.9g new %.9g, tau scale old %.9g new %.9g"),
                                     i, Old, New, TauOld, TauNew));
        }
    }
    AddInfo(FString::Printf(TEXT("equilibrium sweep: %d inputs against the pre-fix copy, %d at the snow clamp, %d non-finite, %d mismatches"),
                            kSweep, Clamped, NonFinite, Mismatches));
    TestEqual(TEXT("every T_eq in the sweep is finite (valid input)"), NonFinite, 0);
    TestTrue(TEXT("the sweep reaches the snow clamp"), Clamped > 1000);
    TestEqual(TEXT("no output of any input changed"), Mismatches, 0);
    return true;
}

// ----------------------------------------------------------------------------
// The name of the bad input (testbed 2.1i, FIXME fix, owner's decision 2026-11-01). The subsystem
// holds a level or a component at its last value when a step would make it non-finite, and its one
// Error names the input through RS::Thermal::FirstNonFiniteInput. Every float field of
// FThermalEqInputs, NaN and both infinities; all finite is nullptr; the earlier field wins. The
// size check is the fence for a field added later and not added here.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalEqFirstNonFiniteInputTest,
    "RealisticSensors.Thermal.Equilibrium.FirstNonFiniteInput",
    TestFlags)
bool FRSThermalEqFirstNonFiniteInputTest::RunTest(const FString& Parameters)
{
    struct FField { float FThermalEqInputs::* Member; const TCHAR* Name; };
    const FField Fields[] = {
        { &FThermalEqInputs::TSelfC,                     TEXT("TSelfC") },
        { &FThermalEqInputs::AirC,                       TEXT("AirC") },
        { &FThermalEqInputs::SkyC,                       TEXT("SkyC") },
        { &FThermalEqInputs::FSky,                       TEXT("FSky") },
        { &FThermalEqInputs::Eps,                        TEXT("Eps") },
        { &FThermalEqInputs::HcNaturalWPerM2K,           TEXT("HcNaturalWPerM2K") },
        { &FThermalEqInputs::VRelMps,                    TEXT("VRelMps") },
        { &FThermalEqInputs::ForcedConvectionMultiplier, TEXT("ForcedConvectionMultiplier") },
        { &FThermalEqInputs::DeltaSolarC,                TEXT("DeltaSolarC") },
        { &FThermalEqInputs::QGenW,                      TEXT("QGenW") },
        { &FThermalEqInputs::ASurfM2,                    TEXT("ASurfM2") },
        { &FThermalEqInputs::SurfFluxWPerM2,             TEXT("SurfFluxWPerM2") },
        { &FThermalEqInputs::SourceCouplingSumM2,        TEXT("SourceCouplingSumM2") },
        { &FThermalEqInputs::SourceCouplingTSumM2C,      TEXT("SourceCouplingTSumM2C") },
        { &FThermalEqInputs::TClampC,                    TEXT("TClampC") },
        { &FThermalEqInputs::GroundHWPerM2K,             TEXT("GroundHWPerM2K") },
        { &FThermalEqInputs::TDeepC,                     TEXT("TDeepC") },
        { &FThermalEqInputs::AirCouplingScale,           TEXT("AirCouplingScale") },
        { &FThermalEqInputs::BulkTempOffsetC,            TEXT("BulkTempOffsetC") },
        { &FThermalEqInputs::EvapHWPerM2K,               TEXT("EvapHWPerM2K") },
        { &FThermalEqInputs::EvapTC,                     TEXT("EvapTC") },
        { &FThermalEqInputs::RainHWPerM2K,               TEXT("RainHWPerM2K") },
        { &FThermalEqInputs::RainTC,                     TEXT("RainTC") },
    };
    TestEqual(TEXT("FThermalEqInputs is exactly these float fields (a new field must join this test and the helper)"),
              (int32)sizeof(FThermalEqInputs), (int32)(UE_ARRAY_COUNT(Fields) * sizeof(float)));

    const TCHAR* AllFinite = RS::Thermal::FirstNonFiniteInput(MakePlate());
    TestTrue(FString::Printf(TEXT("all finite (the plate, TClampC at FLT_MAX): nullptr (got %s)"),
                             AllFinite ? AllFinite : TEXT("nullptr")), AllFinite == nullptr);

    const float Bad[] = { std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity() };
    for (const FField& F : Fields)
    {
        for (const float V : Bad)
        {
            FThermalEqInputs In = MakePlate();
            In.*F.Member = V;
            const TCHAR* Got = RS::Thermal::FirstNonFiniteInput(In);
            TestTrue(FString::Printf(TEXT("%s = %g names %s (got %s)"), F.Name, V, F.Name, Got ? Got : TEXT("nullptr")),
                     Got != nullptr && FCString::Strcmp(Got, F.Name) == 0);
        }
    }

    // Two bad inputs: the one declared first is named.
    {
        FThermalEqInputs In = MakePlate();
        In.BulkTempOffsetC = std::numeric_limits<float>::quiet_NaN();
        In.AirC            = std::numeric_limits<float>::infinity();
        const TCHAR* Got = RS::Thermal::FirstNonFiniteInput(In);
        TestTrue(FString::Printf(TEXT("AirC and BulkTempOffsetC both bad: AirC (got %s)"), Got ? Got : TEXT("nullptr")),
                 Got != nullptr && FCString::Strcmp(Got, TEXT("AirC")) == 0);
    }
    return true;
}

#endif  // WITH_DEV_AUTOMATION_TESTS
