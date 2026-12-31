// ThermalLevelTupleTests.cpp — FMaterialThermal::GetLevelTuple, the quantised level identity that
// LevelEquals, LevelHash and the inline MID pool share (testbed 2.1i, FIXME fix).
//
// Two pure tests, no world:
//   NonFiniteAndOverflowAreDefined — each of the five raw-quantised fields (Emissivity,
//     SolarAbsorptivity, BulkTempOffset_C, FixedTemperature_C, SkyViewFactor) gives a DEFINED
//     value for NaN, ±Inf and a finite value whose scaled value is 2^30 or more in magnitude: from
//     2^30 to 2^31 it is exact, above the int32 range it saturates at MAX_int32, below it (and NaN)
//     at MIN_int32. Before the fix these went straight into RoundToInt, which on SSE converts
//     2x + 0.5 and so is undefined from 2^30 on (UnrealPlatformMathSSE.h); measured on the pre-fix
//     build, it gave -1073741824 for all of them.
//   ValidInputUnchanged — a sweep of finite, in-range materials gives exactly the tuple the
//     pre-fix function gave. The reference is a COPY of the old function (RS 0ebf45bc), kept below.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -nullrhi -unattended \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.LevelTuple;Quit"

#include "Misc/AutomationTest.h"
#include "Thermal/MaterialThermal.h"
#include "Math/RandomStream.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    struct FLevelTuple
    {
        int32 Eps = 0, Alpha = 0, Offset = 0, FixedT = 0, SkyView = 0, GroundP = 0, AirScale = 0;
        uint8 Inertia = 0;
        bool  bFixed = false;

        bool operator==(const FLevelTuple& O) const
        {
            return Eps == O.Eps && Alpha == O.Alpha && Offset == O.Offset && FixedT == O.FixedT
                && SkyView == O.SkyView && GroundP == O.GroundP && AirScale == O.AirScale
                && Inertia == O.Inertia && bFixed == O.bFixed;
        }

        FString ToString() const
        {
            return FString::Printf(TEXT("(eps %d, alpha %d, inertia %u, offset %d, fixed %d, fixedT %d, skyview %d, P %d, air %d)"),
                                   Eps, Alpha, Inertia, Offset, bFixed ? 1 : 0, FixedT, SkyView, GroundP, AirScale);
        }
    };

    FLevelTuple TupleOf(const FMaterialThermal& M)
    {
        FLevelTuple T;
        int32 WaterHold = 0;   // came later than the old function; RealisticSensors.Thermal.Wetness.WhatItHolds has it
        M.GetLevelTuple(T.Eps, T.Alpha, T.Inertia, T.Offset, T.bFixed, T.FixedT, T.SkyView, T.GroundP, T.AirScale, WaterHold);
        return T;
    }

    /** GetLevelTuple as it was before the fix (RS 0ebf45bc), verbatim but for the receiver. Defined
     *  only where every scaled field is below 2^30 in magnitude, which is all the sweep feeds it. */
    FLevelTuple OldTupleOf(const FMaterialThermal& M)
    {
        FLevelTuple T;
        T.Eps      = FMath::RoundToInt(M.Emissivity * 1000.f);
        T.Alpha    = FMath::RoundToInt(M.SolarAbsorptivity * 1000.f);
        T.Inertia  = (uint8)M.ThermalInertia;
        T.Offset   = FMath::RoundToInt(M.BulkTempOffset_C * 100.f);
        T.bFixed   = M.bFixedTemperature;
        T.FixedT   = FMath::RoundToInt(M.FixedTemperature_C * 100.f);
        T.SkyView  = FMath::RoundToInt(M.SkyViewFactor * 1000.f);
        T.GroundP  = FMath::RoundToInt(RS::Thermal::SanitizeGroundInertia_tiu(M.GroundThermalInertia_tiu));
        T.AirScale = FMath::RoundToInt(RS::Thermal::SanitizeAirCouplingScale(M.AirCouplingScale) * 100.f);
        return T;
    }

    /** The five raw-quantised fields, each with its scale. */
    struct FTupleField
    {
        const TCHAR* Name;
        float FMaterialThermal::* Member;
        float Scale;
        int32 FLevelTuple::* Slot;
    };

    const FTupleField Fields[] = {
        { TEXT("Emissivity"),         &FMaterialThermal::Emissivity,         1000.f, &FLevelTuple::Eps     },
        { TEXT("SolarAbsorptivity"),  &FMaterialThermal::SolarAbsorptivity,  1000.f, &FLevelTuple::Alpha   },
        { TEXT("BulkTempOffset_C"),   &FMaterialThermal::BulkTempOffset_C,   100.f,  &FLevelTuple::Offset  },
        { TEXT("FixedTemperature_C"), &FMaterialThermal::FixedTemperature_C, 100.f,  &FLevelTuple::FixedT  },
        { TEXT("SkyViewFactor"),      &FMaterialThermal::SkyViewFactor,      1000.f, &FLevelTuple::SkyView },
    };

    /** True when `V · Scale` (in float, as the tuple computes it) is inside [-2^30, 2^30): where
     *  RoundToInt, which converts 2x + 0.5 on SSE, is defined. */
    bool ScaledInRange(float V, float Scale)
    {
        const float S = V * Scale;
        return S >= -1073741824.0f && S < 1073741824.0f;
    }

    /** A finite value of either sign, magnitude log-uniform over [1e-6, MaxAbs]; 0 now and then. */
    float RandomFinite(FRandomStream& R, float MaxAbs)
    {
        if (R.RandRange(0, 15) == 0) { return 0.0f; }
        const float Mag = FMath::Pow(10.0f, R.FRandRange(-6.0f, FMath::LogX(10.0f, MaxAbs)));
        return R.FRand() < 0.5f ? -Mag : Mag;
    }
}

// ----------------------------------------------------------------------------
// 1. Non-finite and out-of-range fields quantise to DEFINED values.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelTupleNonFiniteTest,
    "RealisticSensors.Thermal.LevelTuple.NonFiniteAndOverflowAreDefined",
    TestFlags)
bool FRSThermalLevelTupleNonFiniteTest::RunTest(const FString& Parameters)
{
    const float NaN = std::numeric_limits<float>::quiet_NaN();
    const float Inf = std::numeric_limits<float>::infinity();

    struct FCase { const TCHAR* What; float Value; int32 Expected; };
    const FCase Cases[] = {
        { TEXT("+Inf"),               Inf,    MAX_int32 },
        { TEXT("1e30 (overflow)"),    1e30f,  MAX_int32 },
        { TEXT("-Inf"),               -Inf,   MIN_int32 },
        { TEXT("-1e30 (overflow)"),   -1e30f, MIN_int32 },
        { TEXT("NaN"),                NaN,    MIN_int32 },
    };

    // The quantiser itself at each boundary: 2^30 is where RoundToInt's 2x + 0.5 leaves the int32
    // range on SSE, 2^31 where int32 ends. Float spacing is 64 just below 2^30 and 128 from it up.
    {
        auto Bits = [](uint32 B) { float F; FMemory::Memcpy(&F, &B, sizeof(F)); return F; };
        struct FProbe { const TCHAR* What; float Scaled; int32 Expected; };
        const FProbe Probes[] = {
            { TEXT("2^30 - 64"),        1073741760.0f,  1073741760 },
            { TEXT("2^30"),             1073741824.0f,  1073741824 },
            { TEXT("-2^30"),           -1073741824.0f, -1073741824 },
            { TEXT("-2^30 - 128"),     -1073741952.0f, -1073741952 },
            { TEXT("-2^31"),           -2147483648.0f,  MIN_int32 },
            { TEXT("2^31 - 128"),       2147483520.0f,  2147483520 },
            { TEXT("2^31"),             2147483648.0f,  MAX_int32 },
            { TEXT("2.5 (half up)"),    2.5f,           3 },
            { TEXT("-2.5 (half up)"),  -2.5f,          -2 },
            { TEXT("quiet NaN"),        NaN,            MIN_int32 },
            { TEXT("negative NaN"),     -NaN,           MIN_int32 },
            { TEXT("NaN 0x7F800001"),   Bits(0x7F800001u), MIN_int32 },
            { TEXT("NaN 0xFFFFFFFF"),   Bits(0xFFFFFFFFu), MIN_int32 },
        };
        for (const FProbe& P : Probes)
        {
            TestEqual(*FString::Printf(TEXT("QuantizeLevelValue(%s) is %d"), P.What, P.Expected),
                      FMaterialThermal::QuantizeLevelValue(P.Scaled), P.Expected);
        }
    }

    for (const FTupleField& F : Fields)
    {
        for (const FCase& C : Cases)
        {
            FMaterialThermal M;
            // FixedTemperature_C is level identity only for a FIXED material (LevelEquals); fixed
            // here so the case reads the field itself.
            M.bFixedTemperature = true;
            M.*F.Member = C.Value;
            const FLevelTuple T = TupleOf(M);
            TestEqual(*FString::Printf(TEXT("%s = %s quantises to %d"), F.Name, C.What, C.Expected),
                      T.*F.Slot, C.Expected);
        }

        // From 2^30 to 2^31 a scaled float is a whole number and converts exactly.
        for (const float Scaled : { 1.5e9f, -1.5e9f, 1.2e9f, -2.0e9f })
        {
            FMaterialThermal M;
            M.bFixedTemperature = true;
            M.*F.Member = Scaled / F.Scale;
            const float S = M.*F.Member * F.Scale;   // what the tuple scales, in float
            TestEqual(*FString::Printf(TEXT("%s: scaled %.9g converts exactly"), F.Name, S),
                      TupleOf(M).*F.Slot, (int32)S);
        }

        // Past the top of the int32 range it saturates.
        {
            FMaterialThermal M;
            M.bFixedTemperature = true;
            M.*F.Member = 2147483648.0f / F.Scale * 2.0f;
            TestEqual(*FString::Printf(TEXT("%s: twice the range saturates high"), F.Name),
                      TupleOf(M).*F.Slot, MAX_int32);
        }

        // NaN and +Inf are not one level: the old code's undefined conversion read both alike.
        {
            FMaterialThermal A, B;
            A.bFixedTemperature = B.bFixedTemperature = true;
            A.*F.Member = NaN;
            B.*F.Member = Inf;
            TestFalse(*FString::Printf(TEXT("%s: NaN and +Inf are different levels"), F.Name), A.LevelEquals(B));
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// 2. Bit-identical for valid input: a sweep against a copy of the pre-fix function.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalLevelTupleValidUnchangedTest,
    "RealisticSensors.Thermal.LevelTuple.ValidInputUnchanged",
    TestFlags)
bool FRSThermalLevelTupleValidUnchangedTest::RunTest(const FString& Parameters)
{
    FRandomStream R(0x5EED2101);
    int32 Compared = 0, Mismatches = 0;

    auto Check = [&](const FMaterialThermal& M)
    {
        for (const FTupleField& F : Fields)
        {
            if (!ScaledInRange(M.*F.Member, F.Scale)) { return; }   // the old function's undefined case
        }
        ++Compared;
        const FLevelTuple New = TupleOf(M);
        const FLevelTuple Old = OldTupleOf(M);
        if (!(New == Old) && ++Mismatches <= 10)
        {
            AddError(FString::Printf(TEXT("tuple changed for eps %.9g alpha %.9g offset %.9g fixedT %.9g skyview %.9g: old %s new %s"),
                                     M.Emissivity, M.SolarAbsorptivity, M.BulkTempOffset_C, M.FixedTemperature_C,
                                     M.SkyViewFactor, *Old.ToString(), *New.ToString()));
        }
    };

    // The hand-picked values: the defaults, the rounding halves, and the last values inside the range.
    const float Edges[] = { 0.0f, -0.0f, 1.0f, -1.0f, 0.95f, 0.7f, 0.0005f, 0.0015f, -0.0005f, 0.005f, -0.005f,
                            37.0f, -40.0f, 20.0f, 1073741.75f, -1073741.75f, 10737417.0f, -10737417.0f };
    for (const FTupleField& F : Fields)
    {
        for (const float V : Edges)
        {
            for (const bool bFixed : { false, true })
            {
                FMaterialThermal M;
                M.bFixedTemperature = bFixed;
                M.*F.Member = V;
                // A non-fixed material keeps FixedTemperature_C at its default: that field is level
                // identity only when fixed (LevelEquals), and this test is about quantisation.
                if (!bFixed) { M.FixedTemperature_C = FMaterialThermal().FixedTemperature_C; }
                Check(M);
            }
        }
    }

    // The random sweep: every field at once, magnitudes from 1e-6 to past the end of the range (the
    // out-of-range ones are skipped above, so the in-range edge is well covered).
    for (int32 i = 0; i < 200000; ++i)
    {
        FMaterialThermal M;
        M.bFixedTemperature        = (i & 1) != 0;
        M.Emissivity               = RandomFinite(R, 3.0e6f);
        M.SolarAbsorptivity        = RandomFinite(R, 3.0e6f);
        M.BulkTempOffset_C         = RandomFinite(R, 3.0e7f);
        M.FixedTemperature_C       = M.bFixedTemperature ? RandomFinite(R, 3.0e7f) : FMaterialThermal().FixedTemperature_C;
        M.SkyViewFactor            = RandomFinite(R, 3.0e6f);
        M.ThermalInertia           = (EThermalInertia)R.RandRange(0, 2);
        M.GroundThermalInertia_tiu = R.FRandRange(-100.0f, 6000.0f);
        M.AirCouplingScale         = R.FRandRange(0.0f, 25.0f);
        Check(M);
    }

    AddInfo(FString::Printf(TEXT("%d in-range materials compared against the pre-fix tuple, %d mismatches"),
                            Compared, Mismatches));
    TestTrue(TEXT("the sweep compared enough materials"), Compared > 100000);
    TestEqual(TEXT("no in-range material's tuple changed"), Mismatches, 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
