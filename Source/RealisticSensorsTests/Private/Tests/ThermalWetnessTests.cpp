// ThermalWetnessTests.cpp — a film of rain on a level's surface (RS ADR-0066).
//
//   .FiveShowers — a summer shower on asphalt, on concrete and into a 5 mm puddle, an evening shower and a cool damp day: the
//     temperatures dry and wet, the film and the minutes until it is gone are those of the model the scheme was chosen with,
//     and of a second model that has StepFilm's own long-wave exchange and optics. Both were written apart from this code, in
//     Python; their numbers are fixed here. Only the puddle's film is 0.001 mm more than they gave: they took a step's loss at the
//     mean of its two ends, StepFilm takes it at the mean of the whole step.
//   .LeafSettles — a warm leaf in light rain comes to rest near its wet bulb and stays there, whatever the step.
//   .OneStep — a drop on a hot road, which the step dries, and a wet leaf in the wind: the heat of evaporation with what limits it,
//     the wind and the leaf's own exchange with the air in it.
//   .PuddleAtTheClocksStep — an hour in steps of 1/30 s takes from a 5 mm puddle what it should.
//   .DrizzleShare — in a drizzle that dries as it falls the surface reads wet, with long steps as with short ones.
//   .WhatWaterChanges — asphalt darkens to 0.94 and bare metal keeps its absorptivity and the sun it takes up; a dry share
//     leaves the balance as it was, bit for bit; a share held by hand neither dries nor fills, and is there in a step of 0 s.
//   .WhatItHolds — two materials that hold unlike water are two levels; one that says nothing is the level it was, and one saved
//     before the field takes its preset's, in a component's slot override too.
//   .RainOnALevel — in a world: no twin without rain; with it one that is colder, dries and goes; and the level itself is what it
//     is without the rain, bit for bit.
//   .OneHourOrTwelveSteps — an hour of rain and an hour of drying, each in one step of the clock, are twelve of five minutes.
//   .SeededInRain — a cold start in rain has the whole film and is colder; one without has none. A pinned level's film fills at
//     the pin's temperature.
//   .SolvedInRain — a steady-state solve from a warm wet surface gives the one a cold start gives.
//   .PinOnAWetLevel — a pin takes the wet surface along at once, its film stays, and then dries at the pin's temperature.
//   .ShadeKeepsPace — a shower of 11 minutes on asphalt in the sun and on the same asphalt in the shade: the sun factor at four times,
//     and the shade as the picture has it, which stays within 3.5 C of the shade solved by itself.
//   .SettledSunFactors — where the factors come to rest: half-wet concrete, a smooth surface, one that takes up no sun, asphalt
//     settled in rain.
//   .SunFactorsOnALevel — in a world: with the clock standing they stay, ten hours of rain bring them where a cold start puts them.
//   .GoesWithItsPattern — a twin that is as warm as its level stays until its sun pattern is the level's too.
//   .SlopeKeepsPace — the absorption slope of a wet level is the difference between two levels of unlike absorptivity, from the first
//     step of the rain on.
//   .NotFinite — a humidity that is not a number holds the twin, with one Error, and the level steps on.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Wetness; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"   // GetThermalPresetProperties, FillWaterHoldFromPreset
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/MaterialThermal.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "Thermal/ThermalWetness.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace RsWetnessTest
{
    namespace Wet = RS::Thermal::Wet;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    uint32 BitsOfFilm(const float F)
    {
        uint32 U = 0;
        FMemory::Memcpy(&U, &F, sizeof(U));
        return U;
    }

    // ---- .FiveShowers: the models' weather and ground ----

    /** What the models give: an hour after the rain and two, wet less dry; minutes until less than 0.003 mm is left. */
    struct FAnswer { float DryC, WetC, Water_mm, AfterOneHourC, AfterTwoHoursC, DryAfterMin; };

    struct FShower
    {
        const TCHAR* Name;
        double Inertia, Alpha, AlphaWet, Eps, Hold_mm;       // the ground
        double MeanC, SwingC, Humidity_pct, Peak_W;          // the day
        double RainFrom_h, RainTo_h, CloudFrom_h, CloudTo_h;
        FAnswer Scheme;                                      // the model the scheme was chosen with
        FAnswer Whole;                                       // the one with StepFilm's exchange and optics
    };

    const FShower Showers[] = {
        { TEXT("summer asphalt"),  1414.2136, 0.90, 0.95, 0.95, 0.25, 25, 6, 55, 800, 13, 14, 12.5, 14.5,
          { 44.332f, 35.202f, 0.2232f, -7.400f,  -3.898f,  52.5f },  { 42.975f, 34.855f, 0.2239f, -6.714f,  -3.377f,  52.5f } },
        { TEXT("summer concrete"), 1774.8239, 0.65, 0.80, 0.93, 0.40, 25, 6, 55, 800, 13, 14, 12.5, 14.5,
          { 37.951f, 33.665f, 0.3762f, -5.884f,  -3.496f,  82.5f },  { 37.254f, 33.350f, 0.3768f, -5.735f,  -3.355f,  87.5f } },
        { TEXT("5 mm puddle"),     1414.2136, 0.90, 0.95, 0.95, 5.00, 25, 6, 55, 800, 13, 14, 12.5, 14.5,
          { 44.332f, 35.202f, 4.4247f, -12.315f, -14.009f, 597.5f }, { 42.975f, 34.855f, 4.4777f, -11.468f, -13.092f, 597.5f } },
        { TEXT("evening asphalt"), 1414.2136, 0.90, 0.95, 0.95, 0.25, 25, 6, 55, 800, 20, 21, 19.5, 21.5,
          { 30.141f, 27.279f, 0.2369f, -4.144f,  -2.670f,  177.5f }, { 29.333f, 26.989f, 0.2373f, -3.798f,  -2.459f,  177.5f } },
        { TEXT("cool damp day"),   1414.2136, 0.90, 0.95, 0.95, 0.25, 8,  4, 75, 500, 5,  6,  99,   99,
          { 3.830f,  3.720f,  0.2500f, -0.087f,  -0.412f,  327.5f }, { 3.384f,  3.470f,  0.2500f, -0.011f,  -0.396f,  337.5f } },
    };

    struct FSample { double Hour = 0.0, T_C = 0.0, Water_mm = 0.0; };

    /** Six days in steps of 300 s, the last with the shower and its cloud; the samples are the last day's.
     *  bWhole: with StepFilm. Else its pieces, put together with the first model's exchange and optics. */
    TArray<FSample> MarchShower(const FShower& S, const bool bRain, const bool bWhole)
    {
        constexpr float Dt_s = 300.0f;
        const float Inertia = static_cast<float>(S.Inertia);
        float T_C = static_cast<float>(S.MeanC + 5.0), TDeep_C = T_C;
        double Water_mm = 0.0;
        TArray<FSample> Out;
        for (int32 i = 0; i < 6 * 288; ++i)
        {
            const double Hour = (i % 288 + 0.5) / 12.0;
            const bool bLastDay = i >= 5 * 288;
            const float Rain = bRain && bLastDay && Hour >= S.RainFrom_h && Hour < S.RainTo_h ? 5.0f : 0.0f;
            const double Cloud = bLastDay && Hour > S.CloudFrom_h && Hour < S.CloudTo_h ? 1.0 : 0.0;
            const float AirC = static_cast<float>(S.MeanC + S.SwingC * FMath::Cos(UE_DOUBLE_TWO_PI * (Hour - 15.0) / 24.0));
            const float Sun_W = Hour > 6.0 && Hour < 18.0
                ? static_cast<float>(S.Peak_W * FMath::Sin(UE_DOUBLE_PI * (Hour - 6.0) / 12.0) * (1.0 - 0.75 * Cloud)) : 0.0f;
            const double Magnus = FMath::Exp(17.62 * S.MeanC / (243.12 + S.MeanC) - 17.62 * AirC / (243.12 + AirC));
            const float Humidity = Rain > 0.0f ? 95.0f : static_cast<float>(FMath::Min(98.0, S.Humidity_pct * Magnus));

            FThermalEqInputs In;
            In.AirC             = AirC;
            In.SkyC             = AirC - static_cast<float>(18.0 * (1.0 - 0.85 * Cloud));
            In.FSky             = 1.0f;
            In.Eps              = static_cast<float>(S.Eps);
            In.HcNaturalWPerM2K = 8.0f;
            In.GroundHWPerM2K   = RS::Thermal::GroundConductance_W_per_m2K(Inertia);
            In.TDeepC           = TDeep_C;
            // The first model takes its long-wave exchange 5 C below the air: the blend's mean of the two temperatures there.
            In.TSelfC           = bWhole ? T_C : AirC - 10.0f;
            FThermalEqDetail Detail;
            ComputeEquilibrium_C(In, nullptr, &Detail);
            const float PerAlphaC = Sun_W / (Detail.SolarDilution * Detail.WeightTotalWPerM2K);

            if (bWhole)
            {
                In.DeltaSolarC = static_cast<float>(S.Alpha) * PerAlphaC;
                const Wet::FSurface Surface{ static_cast<float>(S.Hold_mm), static_cast<float>(S.Alpha), PerAlphaC, Inertia, 1800.0f };
                const Wet::FWeather Weather{ Rain, Humidity, Wet::WetBulb_C(AirC, Humidity), -1.0f };
                const Wet::FResult Step = Wet::StepFilm(In, Surface, Weather, Water_mm, T_C, TDeep_C, Dt_s);
                T_C      = Step.T_C;
                Water_mm = Step.Water_mm;
            }
            else
            {
                const float Hold_mm  = static_cast<float>(S.Hold_mm);
                const double There_mm = Water_mm + Rain * Dt_s / 3600.0;
                const float Share    = Wet::WetShare(FMath::Min(There_mm, S.Hold_mm));
                const Wet::FEvaporation Evaporation = Wet::Evaporate(T_C, AirC, Humidity, 8.0f, Share);
                In.DeltaSolarC    = static_cast<float>(FMath::Lerp(S.Alpha, S.AlphaWet, static_cast<double>(Share))) * PerAlphaC;
                In.EvapHWPerM2K   = Evaporation.HWPerM2K;
                In.EvapTC         = Evaporation.TowardC;
                In.RainHWPerM2K   = Rain / 3600.0f * Wet::WaterHeat_J_per_kgK;
                In.RainTC         = AirC - 2.0f;
                float TEq_C = ComputeEquilibrium_C(In, nullptr, &Detail);
                float Tau_s = RS::Thermal::GroundCapacity_J_per_m2K(Inertia) / Detail.WeightTotalWPerM2K;
                float Heat_W = Evaporation.HeatAt_W_per_m2(Wet::MeanOverStep_C(T_C, TEq_C, Tau_s, Dt_s));
                const float Most_W = static_cast<float>(There_mm * Wet::LatentHeat_J_per_kg / Dt_s);
                if (Heat_W > Most_W)   // all the water there is
                {
                    Heat_W            = Most_W;
                    In.EvapHWPerM2K   = 0.0f;
                    In.SurfFluxWPerM2 = -Most_W;
                    TEq_C = ComputeEquilibrium_C(In, nullptr, &Detail);
                    Tau_s = RS::Thermal::GroundCapacity_J_per_m2K(Inertia) / Detail.WeightTotalWPerM2K;
                }
                T_C      = StepLevel_C(T_C, TEq_C, Tau_s, 1.0f, Dt_s);
                Water_mm = Wet::StepWater_mm(Water_mm, Rain, Heat_W, Hold_mm, Dt_s);
            }
            TDeep_C = RS::Thermal::StepDeep_C(TDeep_C, T_C, Dt_s);
            if (bLastDay) { Out.Add({ Hour, T_C, Water_mm }); }
        }
        return Out;
    }

    /** A sample at an hour, on the line between its neighbours. */
    double SampleAt(const TArray<FSample>& Run, const double Hour, double FSample::* Value)
    {
        for (int32 i = 1; i < Run.Num(); ++i)
        {
            if (Run[i].Hour >= Hour)
            {
                const double Part = (Hour - Run[i - 1].Hour) / (Run[i].Hour - Run[i - 1].Hour);
                return FMath::Lerp(Run[i - 1].*Value, Run[i].*Value, Part);
            }
        }
        return Run.Last().*Value;
    }

    // ---- single surfaces under still weather ----

    /** A surface, its air and its weather, as StepFilm takes them. */
    struct FCase
    {
        FThermalEqInputs In;
        Wet::FSurface Surface;
        Wet::FWeather Weather;
    };

    /** The Vegetation preset's leaf with no sun in the balance unless the rise is given, half of it under a sky 3 C below the air. */
    FCase Leaf(const float AirC, const float Wind_mps, const float SunRiseC, const float OffsetC, const float Rain_mm_per_h)
    {
        FCase C;
        C.In.AirC = AirC; C.In.SkyC = AirC - 3.0f; C.In.FSky = 0.5f; C.In.Eps = 0.97f;
        C.In.HcNaturalWPerM2K = 4.0f; C.In.VRelMps = Wind_mps; C.In.AirCouplingScale = 4.0f;
        C.In.DeltaSolarC = 0.75f * SunRiseC; C.In.BulkTempOffsetC = OffsetC;
        C.Surface = Wet::FSurface{ 0.4f, 0.75f, SunRiseC, 0.0f, 120.0f };
        C.Weather = Wet::FWeather{ Rain_mm_per_h, 50.0f, Wet::WetBulb_C(AirC, 50.0f), -1.0f };
        return C;
    }

    /** Bare ground of 1200 tiu with no rain and no wetness set by hand. */
    FCase Ground(const float AirC, const float SkyC, const float Wind_mps, const float SunRiseC, const float Humidity_pct,
                 const float TDeep_C, const float Hold_mm)
    {
        FCase C;
        C.In.AirC = AirC; C.In.SkyC = SkyC; C.In.FSky = 1.0f; C.In.Eps = 0.95f;
        C.In.HcNaturalWPerM2K = 8.0f; C.In.VRelMps = Wind_mps; C.In.DeltaSolarC = 0.9f * SunRiseC;
        C.In.GroundHWPerM2K = RS::Thermal::GroundConductance_W_per_m2K(1200.0f); C.In.TDeepC = TDeep_C;
        C.Surface = Wet::FSurface{ Hold_mm, 0.9f, SunRiseC, 1200.0f, 1800.0f };
        C.Weather = Wet::FWeather{ 0.0f, Humidity_pct, Wet::WetBulb_C(AirC, Humidity_pct), -1.0f };
        return C;
    }

    /** The surface with no film, settled. */
    float DryAt_C(const FCase& C)
    {
        FThermalEqInputs In = C.In;
        In.TSelfC = In.AirC;
        for (int32 i = 0; i < 50; ++i) { In.TSelfC = ComputeEquilibrium_C(In); }
        return In.TSelfC;
    }

    /** Equal steps from the dry surface, its ground (if any) held; the state after each. */
    TArray<Wet::FResult> March(const FCase& C, const float Dt_s, const float Hours)
    {
        float T_C = DryAt_C(C);
        double Water_mm = 0.0;
        TArray<Wet::FResult> Out;
        for (int32 i = 0, Steps = FMath::RoundToInt32(Hours * 3600.0f / Dt_s); i < Steps; ++i)
        {
            Out.Add(Wet::StepFilm(C.In, C.Surface, C.Weather, Water_mm, T_C, C.In.TDeepC, Dt_s));
            T_C      = Out.Last().T_C;
            Water_mm = Out.Last().Water_mm;
        }
        return Out;
    }

    /** The Asphalt preset under a clear summer sky, 28 C and 60 %, its ground held at 28 C; in the shade there is no sun at all. */
    FCase SummerRoad(const bool bShade, const float Rain_mm_per_h)
    {
        constexpr float SunRiseC = 40.0f;
        FCase C;
        C.In.AirC = 28.0f; C.In.SkyC = 13.0f; C.In.FSky = 0.5f; C.In.Eps = 0.93f;
        C.In.HcNaturalWPerM2K = 4.0f; C.In.VRelMps = 1.5f; C.In.DeltaSolarC = bShade ? 0.0f : 0.85f * SunRiseC;
        C.In.GroundHWPerM2K = RS::Thermal::GroundConductance_W_per_m2K(1205.0f); C.In.TDeepC = 28.0f;
        C.Surface = Wet::FSurface{ 0.25f, 0.85f, bShade ? 0.0f : SunRiseC, 1205.0f, 14400.0f };
        C.Weather = Wet::FWeather{ Rain_mm_per_h, 60.0f, Wet::WetBulb_C(28.0f, 60.0f), -1.0f };
        return C;
    }

    /** What the dry surface keeps of a solar rise. */
    float DryDilution(const FCase& C)
    {
        FThermalEqInputs In = C.In;
        In.TSelfC = DryAt_C(C);
        FThermalEqDetail Detail;
        ComputeEquilibrium_C(In, nullptr, &Detail);
        return Detail.SolarDilution;
    }

    // ---- the tests in a world ----

    /** A sunny noon under a closed cloud, so that rain changes nothing in the sky a dry surface sees: the sky of any rain is closed.
     *  The sun stands still at 13:00. */
    UThermalClimateProfile* BuildNoon(UWorld* World, UThermalWorldSubsystem& Subsys)
    {
        UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(World);
        Profile->AirTemperatureMean_C            = 22.0f;
        Profile->AirTemperatureRange_C           = 12.0f;
        Profile->CloudCover_frac                 = 1.0f;
        Profile->SolarBulkGain_C                 = 30.0f;
        Profile->ConvectionCoefficient_W_per_m2K = 10.9f;
        Profile->Humidity_pct                    = 60.0f;
        Profile->PrecipitationRate_mm_per_h      = 0.0f;
        Subsys.DefaultClimateProfile = Profile;
        AActor* Rig = World->SpawnActor<AActor>();
        UThermalObjectComponent* Source = NewObject<UThermalObjectComponent>(Rig);
        Source->Shape         = EThermalSourceShape::Directional;
        Source->Temperature_C = 5500.0f;
        Source->bSkipDynamics = true;
        Rig->AddInstanceComponent(Source);
        Source->RegisterComponent();
        URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>(Rig);
        Driver->bEnabled = true;
        Rig->AddInstanceComponent(Driver);
        Driver->RegisterComponent();
        Subsys.SetTimeOfDayHours(13.0f);
        Driver->ApplyHour(13.0f);
        return Profile;
    }

    /** The numbers of a level that its reader, its next step and its pattern take. */
    TArray<uint32> DryBits(const FThermalLevel& L)
    {
        return { BitsOfFilm(L.T_C), BitsOfFilm(L.T_deep_C), BitsOfFilm(L.LastSolvedSolarDilution), BitsOfFilm(L.LastSolvedTau_s), BitsOfFilm(L.AbsorptionSlope_C),
                 BitsOfFilm(L.DeepAbsorptionSlope_C) };
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessFiveShowersTest, "RealisticSensors.Thermal.Wetness.FiveShowers", RsWetnessTest::TestFlags)
bool FRSThermalWetnessFiveShowersTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // 0.03 C, 0.001 mm and half a step. The first model lets the last of the film fade below 0.001 mm, which is 0.014 C of the
    // 0.03 two hours after a summer shower; everything else agrees to 0.002.
    constexpr float ToleranceC = 0.03f, Tolerance_mm = 0.001f, ToleranceMin = 2.5f;
    for (const FShower& S : Showers)
    {
        for (const bool bWhole : { false, true })
        {
            const FAnswer& Want = bWhole ? S.Whole : S.Scheme;
            const TArray<FSample> Dry = MarchShower(S, false, bWhole), Rained = MarchShower(S, true, bWhole);
            const double Stop = S.RainTo_h;
            const FString What = FString::Printf(TEXT("%s, %s"), S.Name, bWhole ? TEXT("StepFilm") : TEXT("its pieces"));
            auto Below = [&Dry, &Rained](const double Hour)
            {
                return static_cast<float>(SampleAt(Rained, Hour, &FSample::T_C) - SampleAt(Dry, Hour, &FSample::T_C));
            };
            double LastWet_h = Stop;
            for (const FSample& Sample : Rained)
            {
                if (Sample.Hour > Stop && Sample.Water_mm > 0.003) { LastWet_h = Sample.Hour; }
            }
            TestEqual(What + TEXT(": dry, as the rain stops"), static_cast<float>(SampleAt(Dry, Stop, &FSample::T_C)), Want.DryC, ToleranceC);
            TestEqual(What + TEXT(": wet, as the rain stops"), static_cast<float>(SampleAt(Rained, Stop, &FSample::T_C)), Want.WetC, ToleranceC);
            TestEqual(What + TEXT(": the film then"), static_cast<float>(SampleAt(Rained, Stop, &FSample::Water_mm)), Want.Water_mm, Tolerance_mm);
            TestEqual(What + TEXT(": below the dry one an hour later"), Below(Stop + 1.0), Want.AfterOneHourC, ToleranceC);
            TestEqual(What + TEXT(": two hours later"), Below(Stop + 2.0), Want.AfterTwoHoursC, ToleranceC);
            TestEqual(What + TEXT(": minutes to dry"), static_cast<float>((LastWet_h - Stop) * 60.0), Want.DryAfterMin, ToleranceMin);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessLeafSettlesTest, "RealisticSensors.Thermal.Wetness.LeafSettles", RsWetnessTest::TestFlags)
bool FRSThermalWetnessLeafSettlesTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // 30 C, 50 %, 2 m/s, 1 mm/h, no sun: dry it is at 29.2 C, and one step of its evaporation there would take more than fell.
    const FCase C = Leaf(30.0f, 2.0f, 0.0f, -2.0f, 1.0f);
    const TArray<Wet::FResult> Long = March(C, 300.0f, 2.0f), Short = March(C, 60.0f, 2.0f);
    TestEqual(TEXT("steps of 300 s: the temperature"), Long.Last().T_C, 21.882f, 0.03f);
    TestEqual(TEXT("and all the water it holds"), Long.Last().Water_mm, 0.4, 1.0e-6);
    float Largest_C = 0.0f;
    for (int32 i = 7; i < Long.Num(); ++i) { Largest_C = FMath::Max(Largest_C, FMath::Abs(Long[i].T_C - Long[i - 1].T_C)); }
    TestEqual(TEXT("no swing from one step to the next after half an hour"), Largest_C, 0.0f, 0.05f);
    TestEqual(TEXT("steps of 60 s: the same temperature"), Short.Last().T_C, Long.Last().T_C, 0.5f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessOneStepTest, "RealisticSensors.Thermal.Wetness.OneStep", RsWetnessTest::TestFlags)
bool FRSThermalWetnessOneStepTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // At 60 C the air would take 627 W/m2 from the drop, and evaporating its 0.02 mm within the step is 163: it takes those and no
    // more. Without that limit the road ends at 56.6 C, with the sign of it turned round at 58.7.
    const FCase Road = Ground(30.0f, 10.0f, 3.0f, 20.0f, 40.0f, 40.0f, 0.25f);
    const Wet::FResult Dried = Wet::StepFilm(Road.In, Road.Surface, Road.Weather, 0.02, 60.0f, 40.0f, 300.0f);
    TestEqual(TEXT("a drop on a hot road: the temperature"), Dried.T_C, 57.797f, 0.02f);
    TestEqual(TEXT("and it is dry"), Dried.Water_mm, 0.0, 0.0);

    // Vapour leaves the leaf as heat does: with the wind, and four times as fast as from a flat surface.
    const FCase Windy = Leaf(30.0f, 5.0f, 0.0f, 0.0f, 0.0f);
    const Wet::FResult Cooled = Wet::StepFilm(Windy.In, Windy.Surface, Windy.Weather, 0.4, 29.0f, 30.0f, 60.0f);
    TestEqual(TEXT("a wet leaf in the wind: the temperature"), Cooled.T_C, 22.790f, 0.02f);
    TestEqual(TEXT("and its film"), Cooled.Water_mm, 0.3812, 2.0e-4);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessPuddleAtTheClocksStepTest, "RealisticSensors.Thermal.Wetness.PuddleAtTheClocksStep",
                                 RsWetnessTest::TestFlags)
bool FRSThermalWetnessPuddleAtTheClocksStepTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // 14 W/m2 on a mild night: 0.0206 mm in the hour, and 1.9e-7 mm in a step, less than half of what a float of 5 mm can show.
    const FCase C = Ground(15.0f, 5.0f, 0.0f, 0.0f, 75.0f, 15.0f, 5.0f);
    Wet::FResult Now = Wet::SettleFilm(C.In, C.Surface, C.Weather, 15.0f, 15.0f);
    TestEqual(TEXT("precondition: the whole puddle"), Now.Water_mm, 5.0, 0.0);
    for (int32 i = 0; i < 108000; ++i)
    {
        Now = Wet::StepFilm(C.In, C.Surface, C.Weather, Now.Water_mm, Now.T_C, 15.0f, 1.0f / 30.0f);
    }
    TestEqual(TEXT("what is left after an hour"), Now.Water_mm, 4.97937, 2.0e-4);
    TestEqual(TEXT("at a steady temperature"), Now.T_C, 11.758f, 0.03f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessDrizzleShareTest, "RealisticSensors.Thermal.Wetness.DrizzleShare", RsWetnessTest::TestFlags)
bool FRSThermalWetnessDrizzleShareTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // 0.5 mm/h on a leaf in the sun: all of it dries as it falls, so after a step of 300 s nothing is left.
    const FCase C = Leaf(25.0f, 3.0f, 30.0f, 0.0f, 0.5f);
    const Wet::FResult Long = March(C, 300.0f, 4.0f).Last(), Short = March(C, 1.0f, 4.0f).Last();
    TestEqual(TEXT("precondition: a step of 300 s ends dry"), Long.Water_mm, 0.0, 1.0e-6);
    TestEqual(TEXT("the share that was wet in it"), Long.Share, 0.2778f, 1.0e-3f);
    TestEqual(TEXT("with steps of 1 s"), Short.Share, 0.1851f, 1.0e-3f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessWhatWaterChangesTest, "RealisticSensors.Thermal.Wetness.WhatWaterChanges",
                                 RsWetnessTest::TestFlags)
bool FRSThermalWetnessWhatWaterChangesTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    TestEqual(TEXT("asphalt of 0.90 is 0.94 wet"), Wet::WetAbsorptivity(0.90f, 0.25f), 0.941f, 0.001f);
    TestEqual(TEXT("concrete of 0.65 is 0.77 wet"), Wet::WetAbsorptivity(0.65f, 0.40f), 0.767f, 0.001f);
    TestEqual(TEXT("bare metal keeps its own"), Wet::WetAbsorptivity(0.40f, 0.05f), 0.40f, 0.0f);

    FThermalEqInputs Metal;
    Metal.TSelfC = 30.0f; Metal.AirC = 25.0f; Metal.SkyC = 10.0f; Metal.FSky = 0.5f; Metal.Eps = 0.10f;
    Metal.HcNaturalWPerM2K = 10.0f; Metal.DeltaSolarC = 16.0f;
    const Wet::FSurface Sheet{ 0.05f, 0.40f, 40.0f, 0.0f, 1800.0f };
    const Wet::FWeather Dry{ 0.0f, 60.0f, 19.0f, -1.0f };

    // W_env times the solar rise is the sun's heat; W_env is the total's share that SolarDilution names.
    auto SunHeat_W = [](const FThermalEqInputs& In)
    {
        FThermalEqDetail Detail;
        ComputeEquilibrium_C(In, nullptr, &Detail);
        return In.DeltaSolarC * Detail.SolarDilution * Detail.WeightTotalWPerM2K;
    };
    const Wet::FBalance Third = Wet::BalanceOf(Metal, Sheet, Dry, 30.0f, 20.0f, 1.0f / 3.0f);
    // By hand: h_r = 4 * 0.10 * 5.670374e-8 * 300.65^3 = 0.6164, so 10.6164 * 16 C.
    TestEqual(TEXT("the sun's heat in bare metal, W/m2, dry"), SunHeat_W(Metal), 169.86f, 0.05f);
    TestEqual(TEXT("and wet, though it sends out more long-wave"), SunHeat_W(Third.In), 169.86f, 0.05f);
    TestEqual(TEXT("a third of it wet is a third of the way to water's emissivity"), Third.In.Eps, 0.393f, 0.001f);

    // No water: the balance is the dry one, and the two new conductances add nothing whatever they lead to.
    const FThermalEqInputs Same = Wet::BalanceOf(Metal, Sheet, Dry, Metal.TSelfC, Metal.TDeepC, 0.0f).In;
    TestTrue(TEXT("no wet share: the dry equilibrium, bit for bit"), BitsOfFilm(ComputeEquilibrium_C(Same)) == BitsOfFilm(ComputeEquilibrium_C(Metal)));
    FThermalEqInputs Pointed = Metal;
    Pointed.EvapTC = -500.0f;
    Pointed.RainTC = 900.0f;
    TestTrue(TEXT("conductances of 0: the same bits"), BitsOfFilm(ComputeEquilibrium_C(Pointed)) == BitsOfFilm(ComputeEquilibrium_C(Metal)));

    // Held by hand: ten hours of sun do not dry it, and at 0 no rain wets it.
    const Wet::FSurface Road{ 0.25f, 0.90f, 40.0f, 1200.0f, 1800.0f };
    const Wet::FWeather Half{ 0.0f, 40.0f, 15.0f, 0.5f }, KeptDry{ 5.0f, 95.0f, 24.0f, 0.0f };
    float T_C = 30.0f, Share = 0.0f;
    double Water_mm = 0.0;
    for (int32 i = 0; i < 120; ++i)
    {
        const Wet::FResult Step = Wet::StepFilm(Metal, Road, Half, Water_mm, T_C, 25.0f, 300.0f);
        T_C = Step.T_C; Water_mm = Step.Water_mm; Share = Step.Share;
    }
    TestEqual(TEXT("half wet by hand stays half wet"), Share, 0.5f, 0.0f);
    TestEqual(TEXT("which is 0.075 mm"), Water_mm, 0.075, 1e-6);
    TestEqual(TEXT("dry by hand stays dry in rain"), Wet::StepFilm(Metal, Road, KeptDry, 0.1, 30.0f, 25.0f, 300.0f).Water_mm, 0.0, 0.0);
    const Wet::FResult AtOnce = Wet::StepFilm(Metal, Road, Half, 0.0, 30.0f, 25.0f, 0.0f);
    TestEqual(TEXT("half wet by hand with the clock standing still"), AtOnce.Share, 0.5f, 0.0f);
    TestEqual(TEXT("and its water"), AtOnce.Water_mm, 0.075, 1e-6);
    TestEqual(TEXT("at the temperature it had"), AtOnce.T_C, 30.0f, 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessWhatItHoldsTest, "RealisticSensors.Thermal.Wetness.WhatItHolds", RsWetnessTest::TestFlags)
bool FRSThermalWetnessWhatItHoldsTest::RunTest(const FString& Parameters)
{
    FMaterialThermal Unsaid = GetThermalPresetProperties(EThermalMaterialPreset::Asphalt);
    Unsaid.WaterHold_mm = -1.0f;
    FMaterialThermal Masonry = Unsaid, Puddle = Unsaid;
    Masonry.WaterHold_mm = 0.4f;
    Puddle.WaterHold_mm  = 5.0f;
    TestTrue(TEXT("a ground that says nothing holds 0.4 mm: one level with one that says so"),
             Unsaid.LevelEquals(Masonry) && Unsaid.LevelHash() == Masonry.LevelHash());
    TestFalse(TEXT("a puddle on the same ground is another level"), Unsaid.LevelEquals(Puddle));
    TestTrue(TEXT("with another name"), Unsaid.LevelHash() != Puddle.LevelHash());

    FMaterialThermal Skin = GetThermalPresetProperties(EThermalMaterialPreset::Skin);
    Skin.WaterHold_mm = -1.0f;
    TestEqual(TEXT("a surface of given temperature that says nothing does not get wet"), Skin.GetWaterHold_mm(), 0.0f, 0.0f);

    // As a library saved before the field is loaded.
    FMaterialThermal Said = Puddle, Own = Unsaid;
    FillWaterHoldFromPreset(Unsaid, EThermalMaterialPreset::Asphalt);
    FillWaterHoldFromPreset(Said, EThermalMaterialPreset::Asphalt);
    FillWaterHoldFromPreset(Own, EThermalMaterialPreset::Custom);
    TestEqual(TEXT("an old entry takes its preset's"), Unsaid.WaterHold_mm, 0.25f, 0.0f);
    TestEqual(TEXT("one that says it keeps it"), Said.WaterHold_mm, 5.0f, 0.0f);
    TestEqual(TEXT("one of no preset still says nothing"), Own.WaterHold_mm, -1.0f, 0.0f);

    // And as a component saved before it is loaded.
    UThermalObjectComponent* Saved = NewObject<UThermalObjectComponent>();
    FThermalSlotOverride& Leaf = Saved->SlotOverrides.AddDefaulted_GetRef();
    Leaf.ThermalPreset = EThermalMaterialPreset::Vegetation;
    Leaf.InlineThermal = GetThermalPresetProperties(EThermalMaterialPreset::Vegetation);
    Leaf.InlineThermal.WaterHold_mm = -1.0f;
    FThermalSlotOverride& Pool = Saved->SlotOverrides.AddDefaulted_GetRef();
    Pool.ThermalPreset = EThermalMaterialPreset::Asphalt;
    Pool.InlineThermal.WaterHold_mm = 5.0f;
    Saved->SlotOverrides.AddDefaulted();   // Custom
    Saved->PostLoad();
    TestEqual(TEXT("an old slot override takes its preset's"), Saved->SlotOverrides[0].InlineThermal.WaterHold_mm, 0.4f, 0.0f);
    TestEqual(TEXT("one that says it keeps it"), Saved->SlotOverrides[1].InlineThermal.WaterHold_mm, 5.0f, 0.0f);
    TestEqual(TEXT("one of no preset still says nothing"), Saved->SlotOverrides[2].InlineThermal.WaterHold_mm, -1.0f, 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessRainOnALevelTest, "RealisticSensors.Thermal.Wetness.RainOnALevel", RsWetnessTest::TestFlags)
bool FRSThermalWetnessRainOnALevelTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // Wood has no ground under it, so its twin comes back to it within hours; asphalt keeps the cold in its ground for days.
    const EThermalMaterialPreset Presets[] = { EThermalMaterialPreset::Asphalt, EThermalMaterialPreset::Wood };
    TArray<TArray<uint32>> Runs[2];   // without rain, with: each level's numbers at each step
    for (int32 Run = 0; Run < 2; ++Run)
    {
        const bool bRain = Run == 1;
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
        UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
        FThermalLevelKey Keys[2];
        for (int32 k = 0; k < 2; ++k)
        {
            Keys[k] = RS::Thermal::MakeTypeKey(FName(*FString::Printf(TEXT("Rained%d"), k)));
            Subsys->RegisterLevel(Keys[k], GetThermalPresetProperties(Presets[k]), FVector::ZeroVector);
        }
        Subsys->ColdStartLevels();

        double Now = Subsys->GetThermalSeconds();
        for (int32 i = 0; i < 24 * 12; ++i)   // an hour of rain in the second run, then sun
        {
            Profile->PrecipitationRate_mm_per_h = bRain && i < 12 ? 5.0f : 0.0f;
            Now += 300.0;
            Subsys->AdvanceLevels(Now);
            for (int32 k = 0; k < 2; ++k)
            {
                const FThermalLevel* L = Subsys->GetLevel(Keys[k]);
                if (!TestNotNull(TEXT("the level"), L)) { return false; }
                Runs[Run].Add(DryBits(*L));
                if (!bRain)
                {
                    if (L->WetTwin.IsSet()) { AddError(FString::Printf(TEXT("a twin without rain, step %d, level %d"), i, k)); return false; }
                }
                else if (i == 11)
                {
                    if (!TestTrue(TEXT("rained on: a twin"), L->WetTwin.IsSet())) { return false; }
                    AddInfo(FString::Printf(TEXT("level %d after the rain: dry %.3f C, wet %.3f C with %.3f mm"), k, L->T_C, L->WetTwin->T_C, L->WetTwin->Water_mm));
                    TestTrue(TEXT("colder than the level by more than 3 C"), L->WetTwin->T_C < L->T_C - 3.0f);
                    TestTrue(TEXT("and no colder than the air's wet bulb"), L->WetTwin->T_C > Wet::WetBulb_C(16.0f, 60.0f));
                    TestEqual(TEXT("wet all over"), L->WetTwin->WetShare, 1.0f, 0.0f);
                }
            }
        }
        if (bRain)
        {
            const FThermalLevel* Road = Subsys->GetLevel(Keys[0]);
            TestFalse(TEXT("a day later the wood is dry and its twin is gone"), Subsys->GetLevel(Keys[1])->WetTwin.IsSet());
            if (TestTrue(TEXT("the asphalt's is still there for its cold ground"), Road->WetTwin.IsSet()))
            {
                TestEqual(TEXT("but it is dry"), Road->WetTwin->Water_mm, 0.0, 0.0);
                TestTrue(TEXT("and less than 1 C below the level"), Road->WetTwin->T_C > Road->T_C - 1.0f);
            }
        }
    }
    TestTrue(TEXT("the levels are bit for bit what they are without the rain, at every step"), Runs[0] == Runs[1]);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessOneHourOrTwelveStepsTest, "RealisticSensors.Thermal.Wetness.OneHourOrTwelveSteps",
                                 RsWetnessTest::TestFlags)
bool FRSThermalWetnessOneHourOrTwelveStepsTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    FThermalWetTwin Rained[2], Drying[2];
    for (int32 Run = 0; Run < 2; ++Run)
    {
        const int32 Steps = Run == 0 ? 1 : 12;
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
        UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
        const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("Hourly")));
        Subsys->RegisterLevel(Key, GetThermalPresetProperties(EThermalMaterialPreset::Concrete), FVector::ZeroVector);
        Subsys->ColdStartLevels();
        double Now = Subsys->GetThermalSeconds();
        auto Hour = [&](const float Rain, FThermalWetTwin& Out)
        {
            Profile->PrecipitationRate_mm_per_h = Rain;
            for (int32 i = 0; i < Steps; ++i) { Now += 3600.0 / Steps; Subsys->AdvanceLevels(Now); }
            const FThermalLevel* L = Subsys->GetLevel(Key);
            if (TestTrue(TEXT("a twin"), L && L->WetTwin.IsSet())) { Out = L->WetTwin.GetValue(); }
        };
        Hour(5.0f, Rained[Run]);
        Hour(0.0f, Drying[Run]);
    }
    AddInfo(FString::Printf(TEXT("rained %.4f C / %.4f C; an hour later %.4f C and %.4f mm / %.4f C and %.4f mm"),
        Rained[0].T_C, Rained[1].T_C, Drying[0].T_C, Drying[0].Water_mm, Drying[1].T_C, Drying[1].Water_mm));
    TestEqual(TEXT("an hour of rain: the temperature"), Rained[0].T_C, Rained[1].T_C, 0.01f);
    TestEqual(TEXT("the ground's"), Rained[0].T_deep_C, Rained[1].T_deep_C, 0.01f);
    TestEqual(TEXT("an hour of drying: the temperature"), Drying[0].T_C, Drying[1].T_C, 0.01f);
    TestEqual(TEXT("the film"), Drying[0].Water_mm, Drying[1].Water_mm, 0.001);
    const FThermalWetTwin* const Hours[] = { Rained, Drying };
    for (const FThermalWetTwin* const Runs : Hours)
    {
        const TCHAR* const When = Runs == Rained ? TEXT("rain") : TEXT("drying");
        TestEqual(FString::Printf(TEXT("an hour of %s: the sun factor"), When), Runs[0].Sun.Gain, Runs[1].Sun.Gain, 0.002f);
        TestEqual(FString::Printf(TEXT("an hour of %s: the colour's"), When), Runs[0].Sun.Colour, Runs[1].Sun.Colour, 0.002f);
    }
    TestTrue(TEXT("which the rain has moved"), Rained[1].Sun.Gain < 0.8f);
    TestTrue(TEXT("which has shrunk"), Drying[1].Water_mm < Rained[1].Water_mm);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessSeededInRainTest, "RealisticSensors.Thermal.Wetness.SeededInRain", RsWetnessTest::TestFlags)
bool FRSThermalWetnessSeededInRainTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
    const FThermalLevelKey Free = RS::Thermal::MakeTypeKey(FName(TEXT("Seeded"))), Pinned = RS::Thermal::MakeTypeKey(FName(TEXT("Pinned")));
    for (const FThermalLevelKey& Key : { Free, Pinned })
    {
        Subsys->RegisterLevel(Key, GetThermalPresetProperties(EThermalMaterialPreset::Asphalt), FVector::ZeroVector);
    }
    Subsys->PinLevel(Pinned, 60.0f);

    Profile->PrecipitationRate_mm_per_h = 5.0f;
    Subsys->ColdStartLevels();
    const FThermalLevel* L = Subsys->GetLevel(Free);
    if (!TestTrue(TEXT("seeded in rain: a twin"), L && L->WetTwin.IsSet())) { return false; }
    TestEqual(TEXT("with all the water asphalt holds"), L->WetTwin->Water_mm, 0.25, 0.0);
    TestTrue(TEXT("and colder than the level by more than 3 C"), L->WetTwin->T_C < L->T_C - 3.0f);

    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + 600.0);   // 5 mm/h leaves 0.83 mm, and it holds 0.25
    const FThermalLevel* P = Subsys->GetLevel(Pinned);
    if (!TestTrue(TEXT("a pinned level gets wet too"), P && P->WetTwin.IsSet())) { return false; }
    TestEqual(TEXT("at the pin's temperature"), P->WetTwin->T_C, 60.0f, 0.0f);
    TestEqual(TEXT("wet all over"), P->WetTwin->WetShare, 1.0f, 0.0f);

    Profile->PrecipitationRate_mm_per_h = 0.0f;
    Subsys->ColdStartLevels();
    TestFalse(TEXT("seeded without rain: none"), Subsys->GetLevel(Free)->WetTwin.IsSet());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessSolvedInRainTest, "RealisticSensors.Thermal.Wetness.SolvedInRain", RsWetnessTest::TestFlags)
bool FRSThermalWetnessSolvedInRainTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("Solved")));
    Subsys->RegisterLevel(Key, GetThermalPresetProperties(EThermalMaterialPreset::Asphalt), FVector::ZeroVector);

    Profile->PrecipitationRate_mm_per_h = 5.0f;
    Subsys->ColdStartLevels();
    const FThermalLevel* L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("precondition: a twin from the cold start"), L && L->WetTwin.IsSet())) { return false; }
    const float Seeded_C = L->WetTwin->T_C;

    // Six hours without rain dry it and warm it; then it rains again and the scene is solved.
    constexpr float Dry_s = 21600.0f;
    Profile->PrecipitationRate_mm_per_h = 0.0f;
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + Dry_s);
    L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("precondition: dry, and warmer by more than 2 C"),
                  L->WetTwin.IsSet() && L->WetTwin->T_C > Seeded_C + 2.0f && L->WetTwin->Water_mm == 0.0)) { return false; }
    Profile->PrecipitationRate_mm_per_h = 5.0f;
    // The solve counts from the subsystem's own clock, which those hours did not move: its steps are longer than they were.
    TestTrue(TEXT("the solve converges"),
             Subsys->SolveSteadyState(/*MaxIterations*/ 100, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 2.0f * Dry_s).bConverged);
    L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("solved in rain: a twin"), L->WetTwin.IsSet())) { return false; }
    TestEqual(TEXT("as warm as the cold start's"), L->WetTwin->T_C, Seeded_C, 0.01f);
    TestEqual(TEXT("with all the water asphalt holds"), L->WetTwin->Water_mm, 0.25, 0.0);
    TestEqual(TEXT("wet all over"), L->WetTwin->WetShare, 1.0f, 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessPinOnAWetLevelTest, "RealisticSensors.Thermal.Wetness.PinOnAWetLevel", RsWetnessTest::TestFlags)
bool FRSThermalWetnessPinOnAWetLevelTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("PinnedWet")));
    Subsys->RegisterLevel(Key, GetThermalPresetProperties(EThermalMaterialPreset::Asphalt), FVector::ZeroVector);
    Profile->PrecipitationRate_mm_per_h = 5.0f;
    Subsys->ColdStartLevels();
    const FThermalLevel* L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("precondition: a wet level"), L && L->WetTwin.IsSet() && L->WetTwin->AbsorptionSlope_C > 0.0f && L->WetTwin->Sun.Gain < 0.8f)) { return false; }

    Subsys->PinLevel(Key, 60.0f);
    L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("pinned: still a twin"), L && L->WetTwin.IsSet())) { return false; }
    TestEqual(TEXT("at the pin's temperature at once"), L->WetTwin->T_C, 60.0f, 0.0f);
    TestEqual(TEXT("whatever it absorbs"), L->WetTwin->AbsorptionSlope_C, 0.0f, 0.0f);
    TestEqual(TEXT("with the level's own sun pattern"), L->WetTwin->Sun.Gain, 1.0f, 0.0f);
    TestEqual(TEXT("and its colour's"), L->WetTwin->Sun.Colour, 1.0f, 0.0f);
    TestEqual(TEXT("with its film"), L->WetTwin->Water_mm, 0.25, 0.0);

    // At 60 C the 0.25 mm are gone within the first 300 s. The pin gives both surfaces one temperature, so then they are the same.
    Profile->PrecipitationRate_mm_per_h = 0.0f;
    Subsys->AdvanceLevels(Subsys->GetThermalSeconds() + 600.0);
    L = Subsys->GetLevel(Key);
    TestFalse(TEXT("dry ten minutes later: no twin"), L->WetTwin.IsSet());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessShadeKeepsPaceTest, "RealisticSensors.Thermal.Wetness.ShadeKeepsPace", RsWetnessTest::TestFlags)
bool FRSThermalWetnessShadeKeepsPaceTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // The picture has one temperature for the level, the sunlit one here, and takes the dry sun's rise times the factor off it in the
    // shade. With the settled factor from the first drop the shade reads 43.0 C after two minutes and 19.2 C after 45.
    constexpr float Dt_s = 30.0f;
    struct FRow { int32 Step; float Gain, Colour, Shown_C, Shade_C; };
    const FRow Rows[] = {
        { 4,   0.93569f, 0.92830f, 26.548f, 26.038f },
        { 22,  0.64997f, 0.60245f, 27.382f, 25.129f },
        { 90,  0.62088f, 0.55860f, 26.868f, 23.561f },
        { 240, 0.87147f, 0.85061f, 26.450f, 23.860f },
    };
    const float DrySun_C = DryAt_C(SummerRoad(false, 0.0f)), DryShade_C = DryAt_C(SummerRoad(true, 0.0f)), Dilution = DryDilution(SummerRoad(false, 0.0f));
    float Sun_C = DrySun_C, Shade_C = DryShade_C, Furthest_C = 0.0f;
    double SunWater_mm = 0.0, ShadeWater_mm = 0.0;
    Wet::FSunFactors Factors;
    for (int32 i = 1; i <= 240; ++i)
    {
        const float Rain = i <= 22 ? 5.0f : 0.0f;
        const FCase Sunlit = SummerRoad(false, Rain), Shaded = SummerRoad(true, Rain);
        const Wet::FResult InSun   = Wet::StepFilm(Sunlit.In, Sunlit.Surface, Sunlit.Weather, SunWater_mm, Sun_C, 28.0f, Dt_s);
        const Wet::FResult InShade = Wet::StepFilm(Shaded.In, Shaded.Surface, Shaded.Weather, ShadeWater_mm, Shade_C, 28.0f, Dt_s);
        Factors = Wet::StepSunFactors(Factors, Wet::SettledSunFactors(Sunlit.Surface, InSun, Dilution), InSun.Tau_s, Dt_s);
        Sun_C = InSun.T_C; SunWater_mm = InSun.Water_mm; Shade_C = InShade.T_C; ShadeWater_mm = InShade.Water_mm;
        const float Shown_C = Sun_C - (DrySun_C - DryShade_C) * Factors.Gain;
        Furthest_C = FMath::Max(Furthest_C, FMath::Abs(Shown_C - Shade_C));
        for (const FRow& Row : Rows)
        {
            if (Row.Step != i) { continue; }
            const FString When = FString::Printf(TEXT("after %.0f min: "), i * Dt_s / 60.0f);
            TestEqual(When + TEXT("the sun factor"), Factors.Gain, Row.Gain, 0.001f);
            TestEqual(When + TEXT("the colour's"), Factors.Colour, Row.Colour, 0.001f);
            TestEqual(When + TEXT("the shade as shown"), Shown_C, Row.Shown_C, 0.03f);
            TestEqual(When + TEXT("the shade by itself"), Shade_C, Row.Shade_C, 0.03f);
        }
    }
    TestTrue(FString::Printf(TEXT("never more than 3.5 C off (%.2f)"), Furthest_C), Furthest_C < 3.5f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessSettledSunFactorsTest, "RealisticSensors.Thermal.Wetness.SettledSunFactors",
                                 RsWetnessTest::TestFlags)
bool FRSThermalWetnessSettledSunFactorsTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    // Concrete goes from 0.65 to 0.76663 wholly wet, so to 0.70832 half wet; 0.70832 x 0.6 over 0.65 x 0.8. A dry pixel that absorbs
    // 0.01 more absorbs 0.0089320 more half wet, and 0.75 of the sun's rise is kept.
    Wet::FResult Half;
    Half.Balance.Share = 0.5f;
    Half.SolarDilution = 0.6f;
    const Wet::FSunFactors Concrete = Wet::SettledSunFactors(Wet::FSurface{ 0.4f, 0.65f, 40.0f, 0.0f, 1800.0f }, Half, 0.8f);
    TestEqual(TEXT("half-wet concrete"), Concrete.Gain, 0.8172884f, 1.0e-5f);
    TestEqual(TEXT("its colour"), Concrete.Colour, 0.6699012f, 1.0e-5f);
    const Wet::FSunFactors Smooth = Wet::SettledSunFactors(Wet::FSurface{ 0.05f, 0.65f, 40.0f, 0.0f, 1800.0f }, Half, 0.8f);
    TestEqual(TEXT("a smooth surface does not darken: what it keeps of the sun alone"), Smooth.Gain, 0.75f, 1.0e-5f);
    TestEqual(TEXT("and as much of a colour"), Smooth.Colour, 0.75f, 1.0e-5f);
    TestEqual(TEXT("one that takes up no sun: 1, and no 0 / 0"),
              Wet::SettledSunFactors(Wet::FSurface{ 0.05f, 0.0f, 40.0f, 0.0f, 1800.0f }, Half, 0.8f).Gain, 1.0f);

    const FCase Rained = SummerRoad(false, 5.0f);
    const Wet::FResult Settled = Wet::SettleFilm(Rained.In, Rained.Surface, Rained.Weather, DryAt_C(Rained), 28.0f);
    const Wet::FSunFactors Asphalt = Wet::SettledSunFactors(Rained.Surface, Settled, DryDilution(Rained));
    TestEqual(TEXT("asphalt settled in rain"), Asphalt.Gain, 0.36439f, 0.001f);
    TestEqual(TEXT("its colour's"), Asphalt.Colour, 0.22037f, 0.001f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessSunFactorsOnALevelTest, "RealisticSensors.Thermal.Wetness.SunFactorsOnALevel",
                                 RsWetnessTest::TestFlags)
bool FRSThermalWetnessSunFactorsOnALevelTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("Patterned")));
    Subsys->RegisterLevel(Key, GetThermalPresetProperties(EThermalMaterialPreset::Wood), FVector::ZeroVector);
    Subsys->ColdStartLevels();
    double Now = Subsys->GetThermalSeconds();
    FThermalWetTwin Twin;
    auto Advance = [&](const double Dt_s)
    {
        Now += Dt_s;
        Subsys->AdvanceLevels(Now);
        const FThermalLevel* L = Subsys->GetLevel(Key);
        if (!TestTrue(TEXT("a twin"), L && L->WetTwin.IsSet())) { return false; }
        Twin = L->WetTwin.GetValue();
        return true;
    };

    // Wetted by hand while the clock stands.
    Profile->Wetness_frac = 1.0f;
    if (!Advance(0.0)) { return false; }
    TestEqual(TEXT("wet at once"), Twin.WetShare, 1.0f, 0.0f);
    TestEqual(TEXT("with the dry surface's sun pattern"), Twin.Sun.Gain, 1.0f, 0.0f);
    TestEqual(TEXT("and its colour's"), Twin.Sun.Colour, 1.0f, 0.0f);
    if (!Advance(300.0)) { return false; }
    const Wet::FSunFactors Moved = Twin.Sun;
    TestTrue(TEXT("five minutes later it has begun to go"), Moved.Gain < 0.99f && Moved.Gain > 0.45f);
    if (!Advance(0.0)) { return false; }
    TestTrue(TEXT("and stands with the clock"), Twin.Sun.Gain == Moved.Gain && Twin.Sun.Colour == Moved.Colour);

    // Wood has no ground, so ten hours of rain are as good as for ever.
    Profile->Wetness_frac = -1.0f;
    Profile->PrecipitationRate_mm_per_h = 5.0f;
    for (int32 i = 0; i < 120; ++i) { if (!Advance(300.0)) { return false; } }
    const Wet::FSunFactors Rained = Twin.Sun;
    Subsys->ColdStartLevels();
    const FThermalLevel* L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("a cold start in rain: a twin"), L && L->WetTwin.IsSet())) { return false; }
    TestTrue(TEXT("its sun pattern is settled at once"), L->WetTwin->Sun.Gain < 0.7f);
    TestEqual(TEXT("where ten hours of rain bring it"), L->WetTwin->Sun.Gain, Rained.Gain, 0.003f);
    TestEqual(TEXT("and its colour's"), L->WetTwin->Sun.Colour, Rained.Colour, 0.003f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessGoesWithItsPatternTest, "RealisticSensors.Thermal.Wetness.GoesWithItsPattern",
                                 RsWetnessTest::TestFlags)
bool FRSThermalWetnessGoesWithItsPatternTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
    // Without sun, and in air that takes up no vapour, a wet surface is nearly as warm as a dry one, but it is darker all the same.
    Profile->SolarBulkGain_C = 0.0f;
    Profile->Humidity_pct    = 100.0f;
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("Dusk")));
    Subsys->RegisterLevel(Key, GetThermalPresetProperties(EThermalMaterialPreset::Wood), FVector::ZeroVector);
    Subsys->ColdStartLevels();
    double Now = Subsys->GetThermalSeconds();
    auto Step = [&]() { Now += 300.0; Subsys->AdvanceLevels(Now); return Subsys->GetLevel(Key); };

    Profile->Wetness_frac = 1.0f;
    for (int32 i = 0; i < 60; ++i) { Step(); }
    const FThermalLevel* L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("precondition: a twin whose sun pattern is another"), L && L->WetTwin.IsSet() && FMath::Abs(L->WetTwin->Sun.Gain - 1.0f) > 0.1f)) { return false; }

    Profile->Wetness_frac = 0.0f;
    bool bStayedAsWarm = false;
    Wet::FSunFactors Last;
    for (int32 i = 0; i < 288 && L->WetTwin.IsSet(); ++i)
    {
        Last = L->WetTwin->Sun;
        L = Step();
        bStayedAsWarm |= L->WetTwin.IsSet() && FMath::Abs(L->WetTwin->T_C - L->T_C) < 0.01f;
    }
    TestTrue(TEXT("dry and as warm as the level, it is still there"), bStayedAsWarm);
    TestFalse(TEXT("within a day it is gone"), L->WetTwin.IsSet());
    TestTrue(TEXT("and what it leaves of its pattern is no step to see"), FMath::Abs(Last.Gain - 1.0f) < 0.004f && FMath::Abs(Last.Colour - 1.0f) < 0.004f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessSlopeKeepsPaceTest, "RealisticSensors.Thermal.Wetness.SlopeKeepsPace", RsWetnessTest::TestFlags)
bool FRSThermalWetnessSlopeKeepsPaceTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    constexpr float More = 0.05f;   // of the sun the second level takes up
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
    const FThermalLevelKey Keys[] = { RS::Thermal::MakeTypeKey(FName(TEXT("Grey"))), RS::Thermal::MakeTypeKey(FName(TEXT("Darker"))) };
    FMaterialThermal Mat = GetThermalPresetProperties(EThermalMaterialPreset::Concrete);
    for (const FThermalLevelKey& Key : Keys)
    {
        Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);
        Mat.SolarAbsorptivity += More;
    }
    Subsys->ColdStartLevels();
    double Now = Subsys->GetThermalSeconds();
    Profile->PrecipitationRate_mm_per_h = 5.0f;
    for (int32 i = 0; i < 12; ++i)
    {
        Now += 300.0;
        Subsys->AdvanceLevels(Now);
        const FThermalLevel* Grey = Subsys->GetLevel(Keys[0]);
        const FThermalLevel* Darker = Subsys->GetLevel(Keys[1]);
        if (!TestTrue(TEXT("two twins"), Grey && Darker && Grey->WetTwin.IsSet() && Darker->WetTwin.IsSet())) { return false; }
        const float Apart_C = (Darker->WetTwin->T_C - Grey->WetTwin->T_C) / More;
        if (!TestTrue(TEXT("precondition: the sun tells them apart"), Apart_C > 1.0f)) { return false; }
        // Not darkened, the slope is 12 % too steep after the hour; darkened at once, 20 % too flat after the first step.
        TestEqual(FString::Printf(TEXT("after %d min: the slope over the difference of the two"), 5 * (i + 1)), Grey->WetTwin->AbsorptionSlope_C / Apart_C, 1.0f, 0.04f);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetnessNotFiniteTest, "RealisticSensors.Thermal.Wetness.NotFinite", RsWetnessTest::TestFlags)
bool FRSThermalWetnessNotFiniteTest::RunTest(const FString& Parameters)
{
    using namespace RsWetnessTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = BuildNoon(Fx.World, *Subsys);
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("Damp")));
    Subsys->RegisterLevel(Key, GetThermalPresetProperties(EThermalMaterialPreset::Concrete), FVector::ZeroVector);
    Subsys->ColdStartLevels();
    double Now = Subsys->GetThermalSeconds();
    int32 Held = 0;
    auto Step = [&]() { Now += 300.0; Held = 0; Subsys->AdvanceLevels(Now, nullptr, EThermalDeepAdvance::Advance, &Held); };

    Profile->PrecipitationRate_mm_per_h = 2.0f;
    Step();
    const FThermalLevel* L = Subsys->GetLevel(Key);
    if (!TestTrue(TEXT("precondition: a twin"), L && L->WetTwin.IsSet())) { return false; }
    const float  Before_C       = L->WetTwin->T_C;
    const double BeforeWater_mm = L->WetTwin->Water_mm;

    AddExpectedErrorPlain(TEXT("the wet surface is not finite (bad input: Humidity_pct)"), EAutomationExpectedErrorFlags::Contains, 1);
    Profile->Humidity_pct = std::numeric_limits<float>::quiet_NaN();
    Step();
    Step();
    L = Subsys->GetLevel(Key);
    TestTrue(TEXT("the twin keeps its values"), L->WetTwin->T_C == Before_C && L->WetTwin->Water_mm == BeforeWater_mm);
    TestEqual(TEXT("and is counted as held"), Held, 1);
    TestTrue(TEXT("the level itself is not held"), !L->bHoldingNonFinite && FMath::IsFinite(L->T_C));

    Profile->Humidity_pct = 60.0f;
    Step();
    L = Subsys->GetLevel(Key);
    TestTrue(TEXT("then it steps on"), Held == 0 && L->WetTwin->Water_mm > BeforeWater_mm);
    return true;
}

#endif  // WITH_DEV_AUTOMATION_TESTS
