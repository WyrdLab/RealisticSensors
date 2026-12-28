// ThermalShadowMemoryTests.cpp — shadows that fade with the surface's own lag (RS ADR-0059).
//
//   .Kernel — how much of its answer a surface has given after a time, on ground and without, against numbers computed
//     outside the engine (scipy's scaled erfc).
//   .Weights — the kept times' weights against numbers of the same origin, checked there by quadrature; with the time before
//     the oldest map they sum to 1; the live map's share never falls while a new map comes in and ages, so what moves
//     keeps its shadow, and a map that enters at age 0 weighs nothing; that earlier time has the mean sun of its own hours.
//   .Thinning — which map goes: 200 new maps of 5 minutes each leave the ages the scheme was measured with.
//   .Clock — a clock that ran against one that was set: small steps of the hour add up, a day of small steps of a running
//     clock never does, at 30 and at 100 a second; a sun turned by hand in small steps is noticed too; an outside owner's
//     hour beside a physics on world seconds is no clock that was set.
//   .Table — the remembered pattern read back out of the packed floats as ThermalSide.ush reads it: a pixel lit now and
//     shaded before is colder than one that was always lit and warmer than one still shaded; a sun that never moved gives
//     the pattern of the instant; the time before the oldest map is shaded only where every map with a sun shows shade;
//     where a map says nothing the live shadow stands for it, no deeper than the instant one; the past suns' rows put a world position on the texel the capture drew it on; a fixed or textured line and a value that
//     is not finite leave the line alone.
//   .ShaderNumbers — the positions and sizes ThermalSide.ush names again are the C++ constants.
//   .AssumedPast — the first capture and a set clock build the past along the sun driver's path; a running clock keeps
//     it, and takes a new map every 5 minutes; a night time has no map; without a driver, or turned by hand while the clock
//     stands, the sun stood still.
//   .Movers — an object that moved since the last map, and an animated one always, stays out of a new map; a parked one is
//     in it; one that was taken for parked and drives off at once is taken out of the assumed past; one of a hidden actor
//     stands nowhere, and arrives when it is shown.
//   .MovedReceiver — a surface that moved within the kept times has no memory, and one at rest has; it gets it back when
//     its move is older than the oldest map.
//   .FoldsIntoLive — a map whose sun stands where the sun stands now is read from the live one, until something that is drawn
//     moves.
//   .Lifetime — the history goes with the last sensor that uses it, and with its world.
//   .ConfigNamesIt — sensor_config.json carries shadow_memory always, true only while it is in force: on, with the sun's
//     shadow map, and with the room for its maps not in another world's hands.
// What a picture shows of it needs a GPU: read off the testbed's street scene (Content/Scratch/ThermalStreet).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.ShadowMemory; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"   // GetThermalPresetProperties
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalShadowHistory.h"
#include "Control/ThermalTimeSource.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Engine/StaticMesh.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Thermal/ThermalShadowMemory.h"

#include <cmath>   // std::remainder

#if WITH_DEV_AUTOMATION_TESTS

namespace RsShadowMemoryTest
{
    using namespace RS::Thermal::ShadowMemory;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    TArray<double> AimedAges_s()
    {
        TArray<double> Ages;
        for (const double A : MapAges_min) { Ages.Add(A * 60.0); }
        return Ages;
    }

    /** The weights of some kept times, and last the time before them. */
    TArray<double> WeightsAt(const FAnswer& Answer, const TArray<double>& Ages)
    {
        TArray<double> W;
        W.SetNum(Ages.Num());
        const double Tail = MapWeights(Answer, Ages, W);
        W.Add(Tail);
        return W;
    }

    /** A world with a driven sun, a sensor's view, and the components a history follows. */
    struct FStreet
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = nullptr;
        URsSunDriverComponent* Sun = nullptr;
        USceneCaptureComponent2D* View = nullptr;
        URsThermalShadowHistory* History = nullptr;
        TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>> Components;

        explicit FStreet(const float Hour)
        {
            Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
            Subsys->DefaultClimateProfile = NewObject<UThermalClimateProfile>(Fx.World);
            AActor* const Rig = Fx.World->SpawnActor<AActor>();
            UThermalObjectComponent* const Source = NewObject<UThermalObjectComponent>(Rig);
            Source->Shape = EThermalSourceShape::Directional;
            Source->Temperature_C = 5500.0f;
            Source->bSkipDynamics = true;
            Rig->AddInstanceComponent(Source);
            Source->RegisterComponent();
            Sun = NewObject<URsSunDriverComponent>(Rig);
            Sun->bEnabled = true;
            Rig->AddInstanceComponent(Sun);
            Sun->RegisterComponent();
            View = NewObject<USceneCaptureComponent2D>(Fx.HostActor);
            View->bCaptureEveryFrame = false;
            View->RegisterComponent();
            View->SetWorldLocationAndRotation(FVector(0, 0, 500), FRotator(-90, 0, 0));
            SetHour(Hour);
            // The clock runs only where there is something for it to change.
            Subsys->RegisterLevel(RS::Thermal::MakeTypeKey(FName(TEXT("ShadowMemoryGround"))),
                                  GetThermalPresetProperties(EThermalMaterialPreset::Concrete), FVector::ZeroVector);
            Subsys->ColdStartLevels();
            History = Subsys->JoinShadowHistory(*View);
        }

        void SetHour(const float Hour) { Subsys->SetTimeOfDayHours(Hour); Sun->ApplyHour(Hour); }

        /** The simulated clock runs on. */
        void Run(const double Minutes)
        {
            Subsys->AdvanceSeconds(Minutes * 60.0, 30.0f);
            Sun->ApplyHour(Subsys->GetTimeOfDayHours());
        }

        /** One capture's part in the history. */
        void Capture()
        {
            History->Follow(*Subsys, Components);
            History->Keep(*Subsys, *View, nullptr);
        }

        template <class TMesh>
        TMesh* Add(const FVector& At)
        {
            AActor* const Actor = Fx.World->SpawnActor<AActor>();
            TMesh* const Mesh = NewObject<TMesh>(Actor);
            Mesh->SetMobility(EComponentMobility::Movable);
            Actor->SetRootComponent(Mesh);
            Mesh->RegisterComponent();
            Mesh->SetWorldLocation(At);
            Components.Add(Mesh, Mesh);
            return Mesh;
        }
    };

    /** An outside owner of the time of day (IThermalTimeSource). */
    class FOwner final : public IThermalTimeSource
    {
    public:
        double Hour = 8.0;
        TWeakObjectPtr<UThermalObjectComponent> Sun;
        virtual FString GetSourceName() const override { return TEXT("ShadowMemoryOwner"); }
        virtual FSample Sample() override { FSample S; S.TimeOfDayHours = static_cast<float>(Hour); return S; }
        virtual float SunElevationDegAtHour(float) const override { return 30.0f; }
        virtual UThermalObjectComponent* GetSun() const override { return Sun.Get(); }
    };

    /** A shadow of ReadPattern's that is not there: the point lies outside that map's footprint. */
    constexpr double Outside = -1.0;

    /** The sun pattern a packed line remembers, per unit of absorptivity: RsThermalSunMemory's sum (ThermalSide.ush), with
     *  the shadows given, the live one first. The live one stands in for a past map that says nothing (no square, or
     *  Outside), no deeper than the instant shadow: SolarNow is this instant's whole gain. */
    double ReadPattern(const RS::Thermal::Branch::FLine& Line, const RS::Thermal::Branch::FLine& Scene, const FVector& N,
                       const FVector& SunNow, const TArray<double>& Lit, const double SolarNow)
    {
        auto At = [](const RS::Thermal::Branch::FLine& L, int32 Texel, int32 Channel) { return (double)L.V[Texel * 4 + Channel]; };
        double Sum = At(Line, 72, 1) * FMath::Max(0.0, FVector::DotProduct(N, SunNow)) * Lit[0];
        double Facing = 0.0, MostLit = -1.0, Unseen = 0.0, Shaded = 0.0;
        bool bAnyUnseen = false;
        for (int32 k = 1; k <= (int32)At(Scene, 11, 0); ++k)
        {
            const int32 T = 12 + 4 * (k - 1) + 3;
            const FVector Sun(At(Scene, T, 0), At(Scene, T, 1), At(Scene, T, 2));
            Facing = FMath::Max(0.0, FVector::DotProduct(N, Sun));
            const double Slot = At(Scene, T, 3), Gain = At(Line, 72 + k / 3, 1 + k % 3);
            const bool bRead = Slot >= 0.0 && Lit[k] != Outside;
            const double Shadow = bRead ? Lit[k] : Lit[0];
            Sum += Gain * Facing * Shadow;
            if (!bRead && Slot > -1.5 && (Slot >= 0.0 || Gain != 0.0) && Facing > 0.0)
            {
                Unseen += Gain * Facing * (1.0 - Lit[0]);
                bAnyUnseen = true;
            }
            else { Shaded += Gain * Facing * (1.0 - Shadow); }
            if (Slot > -1.5 && Facing > 0.0) { MostLit = FMath::Max(MostLit, Shadow); }
        }
        const double Tail = At(Line, 6, 3) * Facing, TailLit = MostLit < 0.0 ? 1.0 : MostLit;
        const double Left = (SolarNow - At(Line, 72, 1)) * FMath::Max(0.0, FVector::DotProduct(N, SunNow)) * (1.0 - Lit[0]);
        const double Back = bAnyUnseen ? FMath::Max(Unseen + Tail * (1.0 - TailLit) - FMath::Max(Left - Shaded, 0.0), 0.0) : 0.0;
        return Sum + Tail * TailLit - At(Line, 6, 2) + Back;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryKernelTest,
    "RealisticSensors.Thermal.ShadowMemory.Kernel", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryKernelTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    // scipy.special.erfcx.
    const double X[] = { 0.0, 0.5, 3.0, 9.99, 10.01, 40.0 };
    const double Want[] = { 1.0, 0.615690344193, 0.179001151181, 0.056196640707, 0.056085454355, 0.014100335983 };
    for (int32 i = 0; i < 6; ++i)
    {
        TestEqual(*FString::Printf(TEXT("exp(x2)erfc(x) at %g"), X[i]), ErfcScaled(X[i]), Want[i], 1.0e-9);
    }
    TestTrue(TEXT("a huge argument stays finite"), FMath::IsFinite(ErfcScaled(1.0e6)) && ErfcScaled(1.0e6) > 0.0);

    // 1 - erfcx(sqrt(t (H/P)^2)) for asphalt (P 1200, H 20), dry soil (700, 30), concrete (1700, 12), whose time constants
    // P / (sqrt(2 omega) H) are given here; and 1 - exp(-t / 1800).
    const double Times_s[] = { 60, 600, 3600, 28800, 864000 };
    struct FRow { FAnswer Answer; double R[5]; };
    const FRow Rows[] = {
        { { 4975.115758, true },  { 0.130496226, 0.334063755, 0.572416424, 0.811178717, 0.963657121 } },
        { { 1934.767239, true },  { 0.286855194, 0.585644266, 0.794379779, 0.923141245, 0.985841793 } },
        { { 11746.801095, true }, { 0.058825874, 0.168690457, 0.342898976, 0.621005174, 0.914978149 } },
        { { 1800.0, false },      { 0.032783900, 0.283468689, 0.864664717, 0.999999887, 1.000000000 } } };
    for (const FRow& Row : Rows)
    {
        for (int32 i = 0; i < 5; ++i)
        {
            TestEqual(*FString::Printf(TEXT("tau %.0f s, ground %d: the answer after %.0f s"), Row.Answer.Tau_s,
                Row.Answer.bGround, Times_s[i]), AnsweredShare(Row.Answer, Times_s[i]), Row.R[i], 2.0e-7);
        }
        // The integral against the function itself, by the trapezium rule on fine steps.
        double Sum = 0.0;
        for (int32 i = 0; i < 36000; ++i)
        {
            Sum += 0.05 * (AnsweredShare(Row.Answer, 0.1 * i) + AnsweredShare(Row.Answer, 0.1 * (i + 1)));
        }
        TestEqual(TEXT("the integral over an hour, s"), AnsweredShareIntegral(Row.Answer, 3600.0), Sum, 0.05);
        TestEqual(TEXT("nothing before the step"), AnsweredShare(Row.Answer, -5.0), 0.0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryWeightsTest,
    "RealisticSensors.Thermal.ShadowMemory.Weights", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryWeightsTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    // Computed with scipy from the closed form, and for asphalt again by quadrature of R' times the hat functions.
    struct FRow { FAnswer Answer; double W[MaxMaps + 1]; };   // the last: the time before them
    const FRow Rows[] = {
        { { 4975.115758, true }, { 0.181722221, 0.130635252, 0.086475086, 0.069838516, 0.062995276, 0.055924859,
                                   0.048884553, 0.045598374, 0.041836173, 0.037068856, 0.032441391, 0.014103935, 0.192475509 } },
        { { 11746.801095, true }, { 0.085013089, 0.070939381, 0.054221689, 0.048974529, 0.049187634, 0.048396955,
                                    0.046855195, 0.048279673, 0.048931328, 0.047752974, 0.045768719, 0.021051808, 0.384627025 } },
        { { 1800.0, false }, { 0.078890349, 0.166131027, 0.184934389, 0.180270211, 0.162488807, 0.118809663,
                               0.067464628, 0.030480567, 0.008948730, 0.001461756, 0.000116070, 0.000003584, 0.000000219 } } };
    const TArray<double> Ages = AimedAges_s();
    for (const FRow& Row : Rows)
    {
        const TArray<double> W = WeightsAt(Row.Answer, Ages);
        double Sum = 0.0;
        for (int32 k = 0; k <= MaxMaps; ++k)
        {
            TestEqual(*FString::Printf(TEXT("tau %.0f s: weight %d"), Row.Answer.Tau_s, k), W[k], Row.W[k], 5.0e-7);
            Sum += W[k];
        }
        TestEqual(TEXT("the weights sum to 1"), Sum, 1.0, 1.0e-12);

        // A map of this instant comes in, 5 minutes after the last, and grows older. The live map's weight is what a thing
        // that moves is drawn by (it is in no past map): it stays. The new map starts at nothing, every other weight stays.
        TArray<double> With = Ages;
        With.Insert(0.0, 1);
        const TArray<double> After = WeightsAt(Row.Answer, With);
        TestEqual(TEXT("a new map weighs nothing"), After[1], 0.0, 1.0e-12);
        for (int32 k = 1; k <= MaxMaps; ++k) { TestEqual(TEXT("an older weight stays"), After[k + 1], W[k], 1.0e-12); }
        for (int32 Minute = 0; Minute <= 5; ++Minute)
        {
            TArray<double> Later = With;
            for (int32 k = 1; k < Later.Num(); ++k) { Later[k] += Minute * 60.0; }
            const TArray<double> Then = WeightsAt(Row.Answer, Later);
            TestEqual(*FString::Printf(TEXT("the live map after %d minutes"), Minute), Then[0], W[0], 1.0e-12);
            double Total = 0.0;
            for (const double V : Then) { TestTrue(TEXT("no weight below 0"), V >= 0.0); Total += V; }
            TestEqual(TEXT("they still sum to 1"), Total, 1.0, 1.0e-12);
        }
    }
    // The live map takes no more than the newest past one has: after 10 minutes there is more in it than the floor.
    const TArray<double> Between = WeightsAt({ 4975.115758, true }, { 0.0, 120.0, 420.0, 840.0, 1440.0 });
    const double WantBetween[] = { 0.181722221, 0.061487299, 0.094865899, 0.075664161, 0.032654167, 0.553606254 };
    for (int32 k = 0; k < 6; ++k) { TestEqual(TEXT("a map 2 minutes old"), Between[k], WantBetween[k], 5.0e-7); }
    TestTrue(TEXT("over the floor it keeps its own"), WeightsAt({ 4975.115758, true }, { 0.0, 600.0, 1200.0 })[0] > 0.2);
    TestEqual(TEXT("without a past map all of it is before the oldest"), WeightsAt({ 1800.0, false }, { 0.0 })[1], 1.0);
    const TArray<double> Quick = WeightsAt({ 0.0, false }, Ages);
    TestEqual(TEXT("a surface with no lag follows the instant"), Quick[0] + Quick[1], 1.0, 1.0e-12);

    // The time before the oldest map, one of 09:00 on a day of 12 hours of sun: numbers of the same origin.
    TArray<double> Before;
    for (int32 h = 0; h < 24; ++h) { Before.Add(FMath::Max(FMath::Sin(UE_DOUBLE_PI * (2.5 - h) / 12.0), 0.0)); }
    const double Oldest_s = Ages.Last(), Sun = FMath::Sin(UE_DOUBLE_PI / 4.0);
    TestEqual(TEXT("ground: the mean sun before it"), SunBeforeOldest({ 5000.0, true }, Oldest_s, Sun, Before), 0.398352672, 1.0e-5);
    TestEqual(TEXT("no ground"), SunBeforeOldest({ 14400.0, false }, Oldest_s, Sun, Before), 0.326365705, 1.0e-5);
    TestEqual(TEXT("no more than its own"), SunBeforeOldest({ 5000.0, true }, Oldest_s, 0.01, Before), 1.0);
    TArray<double> Still;
    Still.Init(Sun, 24);
    TestEqual(TEXT("a sun that stood still"), SunBeforeOldest({ 5000.0, true }, Oldest_s, Sun, Still), 1.0, 1.0e-12);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryThinningTest,
    "RealisticSensors.Thermal.ShadowMemory.Thinning", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryThinningTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    TArray<double> Past = AimedAges_s();
    Past.RemoveAt(0);
    for (int32 i = 0; i < 200; ++i)
    {
        for (double& A : Past) { A += MapInterval_s; }
        Past.Insert(0.0, 0);
        while (Past.Num() > MaxPastMaps) { Past.RemoveAt(MapToDrop(Past)); }
    }
    // The ages the scheme's error was measured with (a model outside the engine, the same rule).
    const double Want[] = { 0, 5, 15, 25, 45, 65, 105, 185, 265, 345, 505 };
    for (int32 k = 0; k < MaxPastMaps; ++k)
    {
        TestEqual(*FString::Printf(TEXT("age %d, minutes"), k), Past[k] / 60.0, Want[k], 1.0e-9);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryClockTest,
    "RealisticSensors.Thermal.ShadowMemory.Clock", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryClockTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    TestTrue(TEXT("a running clock"), ClockRan(300.0, 300.0, 300.0 / 3600.0));
    TestTrue(TEXT("a clock at rest"), ClockRan(0.0, 0.0, 0.0));
    TestTrue(TEXT("over midnight"), ClockRan(600.0, 600.0, 600.0 / 3600.0 - 24.0));
    TestFalse(TEXT("the hour was set"), ClockRan(0.0, 0.0, 2.0));
    TestFalse(TEXT("a solve moved the thermal clock alone"), ClockRan(1800.0, 1800.0, 0.0));
    TestFalse(TEXT("a march of a whole day ends at the same hour"), ClockRan(86400.0, 86400.0, 0.0));
    TestFalse(TEXT("hours went by unseen"), ClockRan(3.0 * 3600.0, 3.0 * 3600.0, 3.0));
    TestTrue(TEXT("an hour's step after a wait of 4 minutes"), ClockRan(3600.0, 3840.0, 3840.0 / 3600.0));

    TestFalse(TEXT("an hour set by a quarter while 5 minutes ran"), ClockRan(300.0, 300.0, 0.25 + 300.0 / 3600.0));

    // The world's own tick: steps of 0.0333 s, and of 0.01, which an hour of 32 bits cannot hold after 16:00, for a day, the
    // past settled every 5 minutes.
    for (const float Step_s : { 0.0333f, 0.01f })
    {
        double Seconds = 0.0, Settled = 0.0;
        float Hour = 0.0f, SettledHour = 0.0f;
        int32 Refused = 0;
        double MostOff_s = 0.0;
        while (Seconds <= 90000.0)
        {
            Seconds += Step_s;
            Hour = FMath::Fmod(Hour + Step_s / 3600.0f, 24.0f);
            MostOff_s = FMath::Max(MostOff_s, FMath::Abs(std::remainder(Seconds - Settled - (static_cast<double>(Hour) - SettledHour) * 3600.0, 86400.0)));
            Refused += ClockRan(Step_s, Seconds - Settled, static_cast<double>(Hour) - SettledHour) ? 0 : 1;
            if (Seconds - Settled >= MapInterval_s) { Settled = Seconds; SettledHour = Hour; }
        }
        TestEqual(*FString::Printf(TEXT("steps of %g s: a running clock is never taken for one that was set"), Step_s), Refused, 0);
        if (Step_s == 0.01f) { TestTrue(TEXT("though its hour is more than a minute off between two maps"), MostOff_s > 60.0); }
    }

    // The same through a history: a day in steps of 2 minutes. An assumed past takes new numbers for all its maps.
    {
        FStreet S(6.0f);
        S.Capture();
        auto Given = [&S]() { return FMath::Max(S.History->GetMaps()[0].Id, S.History->GetMaps().Last().Id); };   // so far
        uint32 Newest = Given();
        int32 Taken = 0;
        bool bAssumedAgain = false;
        for (int32 i = 0; i < 720; ++i)
        {
            S.Run(2.0);
            S.Capture();
            const uint32 Now = Given();
            bAssumedAgain |= Now > Newest + 1;
            Taken += Now == Newest + 1 ? 1 : 0;
            Newest = Now;
        }
        TestFalse(TEXT("a day in small steps: the past is not assumed again"), bAssumedAgain);
        TestEqual(TEXT("a new map every 6 minutes"), Taken, 240);

        // The clock at rest just after a map, the hour set on by 30 s at a time: under a minute in all is nothing, more is a
        // clock that was set.
        S.Run(2.0);
        S.Capture();
        TestEqual(TEXT("a map was just taken"), S.History->GetMaps()[0].Seconds, S.Subsys->GetThermalSeconds());
        Newest = Given();
        const double Hour0 = S.Subsys->GetTimeOfDayHours();
        auto SetOn = [&S, Hour0](double Steps)
        {
            S.SetHour(static_cast<float>(FMath::Fmod(Hour0 + Steps * 30.0 / 3600.0, 24.0)));
            S.Capture();
        };
        SetOn(1);
        TestEqual(TEXT("30 s: the past stays"), Given(), Newest);
        SetOn(2);
        SetOn(3);
        TestEqual(TEXT("90 s in small steps: it is assumed again"), Given(), Newest + MaxPastMaps);
        SetOn(4);
        TestEqual(TEXT("and counted from there"), Given(), Newest + MaxPastMaps);
    }

    // An outside owner's day runs 60 times as fast as the physics, which takes world seconds: 10 s of the hour a capture.
    {
        FStreet S(8.0f);
        const TSharedRef<FOwner> Owner = MakeShared<FOwner>();
        Owner->Sun = S.Subsys->FindDirectionalSource();
        S.Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);
        S.Subsys->SetTimeSource(Owner);
        auto Step = [&S, &Owner](double Hours, float Seconds)
        {
            Owner->Hour += Hours;
            S.Subsys->Tick(Seconds);
            S.Capture();
        };
        Step(0.0, 0.0f);
        const uint32 Assumed = S.History->GetMaps()[0].Id;
        const double Seconds0 = S.Subsys->GetThermalSeconds();
        for (int32 i = 0; i < 100; ++i) { Step(10.0 / 3600.0, 10.0f / 60.0f); }
        TestTrue(TEXT("the owner's hour ran, the physics by world seconds"), S.Subsys->GetTimeOfDayHours() > 8.2f
                 && FMath::IsNearlyEqual(S.Subsys->GetThermalSeconds() - Seconds0, 100.0 * 10.0 / 60.0, 1.0));
        TestTrue(TEXT("two clocks: one map since, the past is not assumed again"), S.History->GetMaps()[0].Id == Assumed + MaxPastMaps);
        Step(2.0, 0.1f);
        TestTrue(TEXT("a leap of the owner's hour is noticed"), S.History->GetMaps()[0].Id > Assumed + MaxPastMaps);
        S.Subsys->SetTimeSource(nullptr);
    }

    // The sun turned by hand, half a degree at a time.
    FStreet H(12.0f);
    H.Sun->bEnabled = false;
    H.Capture();
    const uint32 First = H.History->GetMaps()[0].Id;
    H.Sun->bEnabled = true;
    H.Sun->ApplyHour(12.02f);
    H.Capture();
    TestEqual(TEXT("a small turn"), H.History->GetMaps()[0].Id, First);
    for (int32 i = 2; i <= 6; ++i) { H.Sun->ApplyHour(12.0f + 0.02f * i); H.Capture(); }
    TestTrue(TEXT("small turns add up"), H.History->GetMaps()[0].Id > First);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryTableTest,
    "RealisticSensors.Thermal.ShadowMemory.Table", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryTableTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    using namespace RS::Thermal::Branch;
    auto LineWith = [](const TCHAR* Set)
    {
        return PackSurfaceLine([Set](FName Name) { return Set && Name == FName(Set) ? 1.0f : 0.0f; });
    };
    auto SameFloats = [](const FLine& A, const FLine& B) { return FMemory::Memcmp(A.V, B.V, sizeof(A.V)) == 0; };

    // Every sun a little different, a flat pavement facing up, a gain of 40 C at every time.
    const TArray<double> W = WeightsAt({ 4975.115758, true }, AimedAges_s());
    constexpr double Gain = 40.0;
    TArray<float> Gains;
    TArray<FPastSun> Suns;
    TArray<double> Lit;
    double MeanSum = 0.0;
    const FVector SunNow = FVector(0.0, 0.0, 1.0), Up = FVector::UpVector;
    const double TailGain = W[MaxMaps] * Gain * 0.5;   // the time before: a mean sun of half the oldest's
    for (int32 k = 0; k < MaxMaps; ++k)
    {
        FPastSun S;
        S.SunToward = FVector(FMath::Sin(0.05 * k), 0.0, FMath::Cos(0.05 * k));
        S.Slot = k;
        S.Center = FVector(100.0 * k, -50.0, 0.0);
        if (k > 0) { Suns.Add(S); }
        Gains.Add(static_cast<float>(W[k] * Gain));
        MeanSum += W[k] * Gain * S.SunToward.Z;
        Lit.Add(1.0);
    }
    FLine Line = LineWith(nullptr), Scene;
    MeanSum += TailGain * Suns.Last().SunToward.Z;
    PackSunMemory(Line, Gains, static_cast<float>(TailGain), static_cast<float>(MeanSum));
    PackPastSuns(Scene, Suns, 21000.0, 60500.0, 1024);
    TestEqual(TEXT("the line says it has a memory"), Line.V[25], 1.0f);
    const double AlwaysLit = ReadPattern(Line, Scene, Up, SunNow, Lit, Gain);
    TestEqual(TEXT("always lit and flat: the mean itself"), AlwaysLit, 0.0, 1.0e-4);
    // A car stood here from 5 minutes ago back to an hour and a half ago, and is gone.
    TArray<double> Past = Lit;
    double Hidden = 0.0;
    for (int32 k = 1; k <= 6; ++k) { Past[k] = 0.0; Hidden += W[k] * Gain * Suns[k - 1].SunToward.Z; }
    const double WasShaded = ReadPattern(Line, Scene, Up, SunNow, Past, Gain);
    TestEqual(TEXT("lit now, shaded before: colder by what those times weigh"), WasShaded, AlwaysLit - Hidden, 1.0e-3);
    Past[0] = 0.0;
    TestTrue(TEXT("still shaded: colder yet"), ReadPattern(Line, Scene, Up, SunNow, Past, Gain) < WasShaded - 1.0);

    // The time before the oldest map: in shade only where every map with a sun shows shade.
    const double Tail = TailGain * Suns.Last().SunToward.Z;
    TArray<double> AllShaded, OldestShaded = Lit;
    AllShaded.Init(0.0, MaxMaps);
    OldestShaded.Last() = 0.0;
    TestEqual(TEXT("one shaded map, the oldest: its own weight alone"), ReadPattern(Line, Scene, Up, SunNow, OldestShaded, Gain),
              AlwaysLit - W[MaxMaps - 1] * Gain * Suns.Last().SunToward.Z, 1.0e-3);
    TestEqual(TEXT("shaded in all of them: before them too"), ReadPattern(Line, Scene, Up, SunNow, AllShaded, Gain), -MeanSum, 1.0e-3);
    TArray<double> OneLit = AllShaded;
    OneLit[4] = 1.0;
    TestEqual(TEXT("one lit map: the time before is lit"), ReadPattern(Line, Scene, Up, SunNow, OneLit, Gain),
              -MeanSum + W[4] * Gain * Suns[3].SunToward.Z + Tail, 1.0e-3);
    {
        // The live map stands for one, and it is lit now; and one of the night, whose shadow says nothing.
        TArray<FPastSun> Some = Suns;
        Some[2].Slot = LiveSlot;
        FLine WithLive, WithNight;
        PackPastSuns(WithLive, Some, 21000.0, 60500.0, 1024);
        TArray<double> LitNow = AllShaded;
        LitNow[0] = 1.0;
        TestEqual(TEXT("lit in the live map that stands for one"), ReadPattern(Line, WithLive, Up, SunNow, LitNow, Gain),
                  -MeanSum + W[0] * Gain + W[3] * Gain * Suns[2].SunToward.Z + Tail, 1.0e-3);
        Some[2].Slot = NoSunSlot;
        PackPastSuns(WithNight, Some, 21000.0, 60500.0, 1024);
        TArray<float> NightGains = Gains;
        NightGains[3] = 0.0f;
        FLine Night = LineWith(nullptr);
        PackSunMemory(Night, NightGains, static_cast<float>(TailGain), 0.0f);
        TestEqual(TEXT("a sun that was down does not count"), ReadPattern(Night, WithNight, Up, SunNow, LitNow, Gain), W[0] * Gain, 1.0e-3);
    }

    {
        // 17:00 on a day of 12 hours of sun, on asphalt: a shadow came 10 minutes ago. Where the maps say so it is shallow.
        // Where they say nothing the live shadow stands for them: as deep as the instant one, never deeper, though the
        // noon sun it would take away is four times the present one.
        auto Height = [](double Hour) { return FMath::Max(FMath::Sin(UE_DOUBLE_PI * (Hour - 6.0) / 12.0), 0.0); };
        auto Toward = [&Height](double Hour) { return FVector(FMath::Sqrt(1.0 - FMath::Square(Height(Hour))), 0.0, Height(Hour)); };
        const TArray<double> Ages = AimedAges_s();
        const FVector Low = Toward(17.0);
        const double Full = Gain * Low.Z, EveningTail = W[MaxMaps] * Gain * 0.5;
        TArray<FPastSun> Day;
        TArray<double> Recent = { 0.0 }, NoneSeen = { 0.0 }, HalfSeen = { 0.0 }, Open;
        double Mean = W[0] * Full, Noons = Mean;
        for (int32 k = 1; k < MaxMaps; ++k)
        {
            FPastSun S;
            S.SunToward = Toward(17.0 - Ages[k] / 3600.0);
            S.Slot = k;
            Day.Add(S);
            Recent.Add(Ages[k] < 600.0 ? 0.0 : 1.0);
            NoneSeen.Add(Outside);
            HalfSeen.Add(k < 6 ? Recent.Last() : Outside);
            Mean += W[k] * Gain * S.SunToward.Z;
            Noons += W[k] * Gain * S.SunToward.Z;
        }
        Mean += EveningTail * Day.Last().SunToward.Z;
        FLine Evening = LineWith(nullptr), Suns17;
        PackSunMemory(Evening, Gains, static_cast<float>(EveningTail), static_cast<float>(Mean));
        PackPastSuns(Suns17, Day, 21000.0, 60500.0, 1024);
        Open.Init(1.0, MaxMaps);
        auto Shade = [&](const TArray<double>& Shadows)
        {
            return ReadPattern(Evening, Suns17, Up, Low, Open, Gain) - ReadPattern(Evening, Suns17, Up, Low, Shadows, Gain);
        };
        TestTrue(TEXT("at each past sun its own share: a third deeper than the instant shadow"), Noons > 1.33 * Full);
        TestEqual(TEXT("every map seen: what the shaded ones weigh"), Shade(Recent),
                  W[0] * Full + W[1] * Gain * Day[0].SunToward.Z, 1.0e-3);
        TestEqual(TEXT("no map seen: the instant shadow"), Shade(NoneSeen), Full, 1.0e-3);
        TestTrue(TEXT("some seen: not deeper than the instant one"), Shade(HalfSeen) <= Full + 1.0e-3 && Shade(HalfSeen) > Shade(Recent));
        // The maps from First on hold the place, and show shade: a low sun's footprint reaches farther than the live one's.
        auto HeldFrom = [&](int32 First, double& OutHeld)
        {
            TArray<double> Shadows = NoneSeen;
            OutHeld = W[0] * Full;
            for (int32 k = First; k < MaxMaps; ++k) { Shadows[k] = 0.0; OutHeld += W[k] * Gain * Day[k - 1].SunToward.Z; }
            return Shade(Shadows);
        };
        double Held = 0.0;
        const double Few = HeldFrom(9, Held);
        TestTrue(TEXT("a few maps hold shade, less than the instant shadow"), Held > W[0] * Full + 0.1 && Held < Full);
        TestEqual(TEXT("their shade is not added on top of the instant one"), Few, Full, 1.0e-3);
        const double Most = HeldFrom(2, Held);
        TestTrue(TEXT("most maps hold more shade than the instant shadow"), Held > Full + 0.1);
        TestEqual(TEXT("theirs alone, nothing for the unseen ones"), Most, Held, 1.0e-3);
        TArray<double> LitNow = NoneSeen;
        LitNow[0] = 1.0;
        TestEqual(TEXT("lit now and no map seen: lit"), Shade(LitNow), 0.0, 1.0e-3);
        // A map that was never rendered though its sun was up is the same as one that ends before the point.
        for (FPastSun& S : Day) { S.Slot = LiveSlot; }
        FLine NoSquares;
        PackPastSuns(NoSquares, Day, 21000.0, 60500.0, 1024);
        TestEqual(TEXT("no square: the same"), ReadPattern(Evening, NoSquares, Up, Low, Recent, Gain),
                  ReadPattern(Evening, Suns17, Up, Low, NoneSeen, Gain), 1.0e-6);
        // The sun goes down: its shadow goes with it, whatever the past suns were.
        TArray<float> Dusk = Gains;
        Dusk[0] = 0.0f;
        FLine Set = LineWith(nullptr);
        PackSunMemory(Set, Dusk, static_cast<float>(EveningTail), static_cast<float>(Mean));
        TestEqual(TEXT("no sun now: no unseen shade"), ReadPattern(Set, Suns17, Up, Low, NoneSeen, 0.0),
                  ReadPattern(Set, Suns17, Up, Low, Open, 0.0), 1.0e-3);
    }

    // The rows put a point where the capture drew it: right of the middle by a quarter of the footprint is texel 768,
    // up is a lower v, and its depth is its distance from the capture's place, less one texel.
    FPastSun Down;
    Down.SunToward = FVector::UpVector;
    Down.Slot = 5;
    Down.Center = FVector(1000.0, 2000.0, 300.0);
    Down.Right = FVector::RightVector; Down.Up = FVector::ForwardVector; Down.Forward = -FVector::UpVector;
    FPastSun Elsewhere = Down;
    Elsewhere.Center = FVector(-4000.0, 0.0, 0.0);
    FLine Rows;
    PackPastSuns(Rows, { Elsewhere, Down }, 21000.0, 60500.0, 1024);
    const FVector P(1000.0 + 2100.0, 2000.0 + 5250.0, 300.0 + 700.0);
    auto Row = [&Rows](int32 Texel, const FVector& At)
    {
        const float* const V = Rows.V + Texel * 4;
        const FVector Rel = At - FVector(Rows.V[45], Rows.V[46], Rows.V[47]);
        return V[0] * Rel.X + V[1] * Rel.Y + V[2] * Rel.Z + V[3];
    };
    TestEqual(TEXT("two past suns"), Rows.V[44], 2.0f);
    TestEqual(TEXT("texel x"), Row(16, P), 768.0, 1.0e-2);
    TestEqual(TEXT("texel y"), Row(17, P), 512.0 - 102.4, 1.0e-2);
    TestEqual(TEXT("depth, cm"), Row(18, P), 60500.0 - 700.0 - 21000.0 / 1024.0, 0.05);
    TestEqual(TEXT("its square of the table"), Rows.V[19 * 4 + 3], 5.0f);

    for (const TCHAR* const Given : { TEXT("IsFixed"), TEXT("bUseThermalTexture") })
    {
        const FLine Before = LineWith(Given);
        FLine After = Before;
        PackSunMemory(After, Gains, 0.0f, 1.0f);
        TestTrue(*FString::Printf(TEXT("%s: no memory"), Given), SameFloats(Before, After));
    }
    const FLine Plain = LineWith(nullptr);
    FLine Bad = Plain;
    PackSunMemory(Bad, Gains, NAN, 1.0f);
    TestTrue(TEXT("the gain of the time before is not finite: no memory"), SameFloats(Plain, Bad));
    Gains[3] = NAN;
    PackSunMemory(Bad, Gains, 0.0f, 1.0f);
    TestTrue(TEXT("a gain that is not finite: no memory"), SameFloats(Plain, Bad));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryShaderNumbersTest,
    "RealisticSensors.Thermal.ShadowMemory.ShaderNumbers", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryShaderNumbersTest::RunTest(const FString& Parameters)
{
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    FString Shader;
    if (!TestTrue(TEXT("ThermalSide.ush was read"), Plugin.IsValid()
            && FFileHelper::LoadFileToString(Shader, *(Plugin->GetBaseDir() / TEXT("Shaders/Private/ThermalSide.ush")))))
    {
        return false;
    }
    const TPair<const TCHAR*, int32> Named[] = {
        { TEXT("GainTexel"), RS::Thermal::Branch::SunGainTexel }, { TEXT("PastTexel"), RS::Thermal::Branch::PastSunTexel },
        { TEXT("Tile"), URsThermalShadowHistory::TileTexels }, { TEXT("TilesX"), URsThermalShadowHistory::TilesX },
        { TEXT("PastColumn"), RS::Thermal::Branch::TableColumns }, { TEXT("IndexTexel"), RS::Thermal::Branch::FirstIndexTexel } };
    for (const TPair<const TCHAR*, int32>& Number : Named)
    {
        const FString Want = FString::Printf(TEXT("const int %s = %d;"), Number.Key, Number.Value);
        TestTrue(*FString::Printf(TEXT("the shader says '%s'"), *Want), Shader.Contains(Want, ESearchCase::CaseSensitive));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryAssumedPastTest,
    "RealisticSensors.Thermal.ShadowMemory.AssumedPast", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryAssumedPastTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    FStreet S(9.0f);
    S.Capture();
    auto CheckPath = [&](const float Hour)
    {
        const TArray<FThermalPastMap>& Maps = S.History->GetMaps();
        if (!TestEqual(TEXT("a whole past"), Maps.Num(), MaxPastMaps)) { return; }
        for (int32 k = 0; k < Maps.Num(); ++k)
        {
            const float Then = Hour - static_cast<float>(MapAges_min[k + 1] / 60.0);
            const FVector Want = -S.Sun->RotationAtHour(Then).Vector();
            TestTrue(*FString::Printf(TEXT("the sun of %.2f h"), Then), Maps[k].SunToward.Equals(Want, 1.0e-4));
            TestEqual(TEXT("a map only for a sun that is up"), Maps[k].Slot >= 0, Want.Z > 0.01);
        }
    };
    CheckPath(9.0f);   // 7.7 hours back: the older ones before sunrise
    TestTrue(TEXT("one of them is a night time"), S.History->GetMaps().Last().Slot < 0);

    const TArray<double, TInlineAllocator<24>> Heights = S.History->SunHeightsBefore(*S.Subsys, S.History->GetMaps().Last());
    TestEqual(TEXT("the sun of the hours before it, the driver's too"), Heights[12],
              -S.Sun->RotationAtHour(static_cast<float>(24.0 + 9.0 - MapAges_min[MaxMaps - 1] / 60.0 - 12.5)).Vector().Z, 1.0e-4);

    // The clock runs: a new map of this instant's sun once the newest is 5 minutes old, as the newest assumed one is from the
    // start, and the past stays the one it was.
    const uint32 Assumed = S.History->GetMaps()[0].Id;
    S.Capture();
    TestEqual(TEXT("a clock at rest: nothing new"), S.History->GetMaps()[0].Id, Assumed);
    S.Run(3.0);
    S.Capture();
    const uint32 Newest = S.History->GetMaps()[0].Id;
    TestTrue(TEXT("the first after an assumed past"), Newest == Assumed + MaxPastMaps && S.History->GetMaps()[1].Id == Assumed);
    S.Run(3.0);
    S.Capture();
    TestEqual(TEXT("3 minutes later: nothing new"), S.History->GetMaps()[0].Id, Newest);
    S.Run(3.0);
    S.Capture();
    {
        const TArray<FThermalPastMap>& Maps = S.History->GetMaps();
        TestEqual(TEXT("still full"), Maps.Num(), MaxPastMaps);
        TestTrue(TEXT("6 minutes: a new one"), Maps[0].Id == Newest + 1);
        TestTrue(TEXT("the one before is kept"), Maps[1].Id == Newest);
        TestEqual(TEXT("at this time"), Maps[0].Seconds, S.Subsys->GetThermalSeconds());
        TSet<int32> Slots;
        for (const FThermalPastMap& M : Maps)
        {
            if (M.Slot >= 0) { TestFalse(TEXT("a square of its own"), Slots.Contains(M.Slot)); Slots.Add(M.Slot); }
        }
    }
    // The clock is set: all of it is assumed again.
    S.SetHour(14.0f);
    S.Capture();
    CheckPath(14.0f);

    // Nothing aims the sun: it stood where it stands.
    S.Sun->bEnabled = false;
    S.Subsys->SetTimeOfDayHours(16.0f);
    S.Capture();
    for (const FThermalPastMap& M : S.History->GetMaps())
    {
        TestTrue(TEXT("a sun that stood still"), M.SunToward.Equals(-S.Sun->RotationAtHour(14.0f).Vector(), 1.0e-4));
    }
    // Turned by hand while the clock stands: it is taken to have stood there.
    S.Sun->bEnabled = true;
    S.Sun->ApplyHour(10.0f);
    S.Capture();
    for (const FThermalPastMap& M : S.History->GetMaps())
    {
        TestTrue(TEXT("a sun turned by hand"), M.SunToward.Equals(-S.Sun->RotationAtHour(10.0f).Vector(), 1.0e-4));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryMoversTest,
    "RealisticSensors.Thermal.ShadowMemory.Movers", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryMoversTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    FStreet S(12.0f);
    UStaticMeshComponent* const Parked = S.Add<UStaticMeshComponent>(FVector(0, 0, 0));
    USkeletalMeshComponent* const Jointed = S.Add<USkeletalMeshComponent>(FVector(0, 700, 0));
    UStaticMeshComponent* const Passing = S.Add<UStaticMeshComponent>(FVector(500, 0, 0));
    USkeletalMeshComponent* const Walker = S.Add<USkeletalMeshComponent>(FVector(900, 0, 0));
    Walker->AnimScriptInstance = NewObject<UAnimSingleNodeInstance>(Walker);
    S.Capture();
    for (const FThermalPastMap& M : S.History->GetMaps()) { TestEqual(TEXT("only the animated one is left out"), M.NumHidden, 1); }

    // Taken for parked, and off at once: out of the assumed past.
    const uint32 First = S.History->GetMaps()[0].Id;
    S.Run(0.5);
    Passing->SetWorldLocation(FVector(700, 0, 0));
    S.Capture();
    TestTrue(TEXT("the past is assumed again"), S.History->GetMaps()[0].Id == First + MaxPastMaps);
    for (const FThermalPastMap& M : S.History->GetMaps()) { TestEqual(TEXT("without the one that drives"), M.NumHidden, 2); }
    const uint32 Second = S.History->GetMaps()[0].Id;
    Passing->SetWorldLocation(FVector(900, 0, 0));
    S.Capture();
    TestEqual(TEXT("driving on asks for nothing new"), S.History->GetMaps()[0].Id, Second);

    // A new map of a running clock: the driver is out, the parked car is in, the walker is out.
    S.Run(5.5);
    Passing->SetWorldLocation(FVector(1500, 0, 0));
    S.History->Follow(*S.Subsys, S.Components);
    TestTrue(TEXT("one that moved since the last map is hidden"), S.History->IsHiddenFromNewMap(*Passing));
    TestFalse(TEXT("a parked one is drawn"), S.History->IsHiddenFromNewMap(*Parked));
    TestTrue(TEXT("an animated one is always hidden"), S.History->IsHiddenFromNewMap(*Walker));
    TestFalse(TEXT("a skinned one that nothing moves is drawn"), S.History->IsHiddenFromNewMap(*Jointed));
    S.History->Keep(*S.Subsys, *S.View, nullptr);
    TestEqual(TEXT("two left out of the new map"), S.History->GetMaps()[0].NumHidden, 2);

    // It parks: the next map holds it, where it has stood since the last one.
    S.Run(5.5);
    S.Capture();
    TestEqual(TEXT("parked since the last map"), S.History->GetMaps()[0].NumHidden, 1);

    // The parked car leaves: the maps that hold it stay.
    const TArray<FThermalPastMap> Before = S.History->GetMaps();
    Parked->SetWorldLocation(FVector(0, 9000, 0));
    S.Run(1.0);
    S.Capture();
    for (int32 k = 0; k < Before.Num(); ++k)
    {
        TestEqual(TEXT("a kept map stays"), S.History->GetMaps()[k].Id, Before[k].Id);
        TestEqual(TEXT("as it was drawn"), S.History->GetMaps()[k].Scene, Before[k].Scene);
    }

    // A car that begins to drive off a minute after the past was assumed, at 1 m/s2: it is in no map, though it has moved less
    // than a centimetre since the past was assumed again when the next one comes.
    {
        S.SetHour(15.0f);
        S.Capture();
        S.Run(1.0);
        S.Capture();
        TestEqual(TEXT("still parked: in the map"), S.History->GetMaps()[0].NumHidden, 1);
        const FVector Place = Passing->GetComponentLocation();
        const uint32 Held = S.History->GetMaps()[0].Id;
        double T = 0.0;
        for (int32 i = 1; i <= 200; ++i)
        {
            T = 0.05 * i;
            Passing->SetWorldLocation(Place + FVector(50.0 * T * T, 0.0, 0.0));
            S.Run(0.05 / 60.0);
            S.Capture();
            const FThermalPastMap& New = S.History->GetMaps()[0];
            if (New.Id > Held) { TestEqual(*FString::Printf(TEXT("%.2f s after it began: out of the newest map"), T), New.NumHidden, 2); }
        }
        TestTrue(TEXT("the past was assumed again, once, and one map taken since"),
                 S.History->GetMaps()[0].Id == Held + MaxPastMaps + 1);
        for (const FThermalPastMap& M : S.History->GetMaps()) { TestEqual(TEXT("in none of them"), M.NumHidden, 2); }
    }

    // A hidden actor's things stand nowhere, animated ones too; shown again, they arrive.
    for (int32 i = 0; i < 2; ++i) { S.Run(5.5); S.Capture(); }
    TestEqual(TEXT("at rest again: the walker alone"), S.History->GetMaps()[0].NumHidden, 1);
    Walker->GetOwner()->SetActorHiddenInGame(true);
    Jointed->GetOwner()->SetActorHiddenInGame(true);
    S.Run(1.0);
    S.Capture();
    for (int32 i = 0; i < 2; ++i) { S.Run(5.5); S.Capture(); }
    TestEqual(TEXT("nothing hidden is left out"), S.History->GetMaps()[0].NumHidden, 0);
    Jointed->GetOwner()->SetActorHiddenInGame(false);
    S.Run(5.5);
    S.Capture();
    TestEqual(TEXT("shown again: it has just come"), S.History->GetMaps()[0].NumHidden, 1);
    TestTrue(TEXT("and was not there before"), S.History->IsMovedReceiver(*Jointed));

    // An animated one of static mobility, hidden: it goes on being followed, and is gone.
    USkeletalMeshComponent* const Fixed = S.Add<USkeletalMeshComponent>(FVector(0, 1500, 0));
    Fixed->AnimScriptInstance = NewObject<UAnimSingleNodeInstance>(Fixed);
    Fixed->SetMobility(EComponentMobility::Static);
    S.Capture();
    TestTrue(TEXT("animated: out of a new map"), S.History->IsHiddenFromNewMap(*Fixed));
    Fixed->GetOwner()->SetActorHiddenInGame(true);
    for (int32 i = 0; i < 3; ++i) { S.Run(5.5); S.Capture(); }
    TestFalse(TEXT("hidden: no longer counted as moving"), S.History->IsHiddenFromNewMap(*Fixed));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryMovedReceiverTest,
    "RealisticSensors.Thermal.ShadowMemory.MovedReceiver", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryMovedReceiverTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    FStreet S(12.0f);
    UStaticMeshComponent* const Car = S.Add<UStaticMeshComponent>(FVector(0, 0, 0));
    UStaticMeshComponent* const Wall = S.Add<UStaticMeshComponent>(FVector(500, 0, 0));
    USkeletalMeshComponent* const Walker = S.Add<USkeletalMeshComponent>(FVector(900, 0, 0));
    Walker->AnimScriptInstance = NewObject<UAnimSingleNodeInstance>(Walker);
    S.Capture();
    TestFalse(TEXT("at rest: it remembers"), S.History->IsMovedReceiver(*Car));
    TestTrue(TEXT("animated: it does not"), S.History->IsMovedReceiver(*Walker));
    for (int32 i = 0; i < 3; ++i) { S.Run(5.0); S.Capture(); }
    Car->SetWorldLocation(FVector(300, 0, 0));
    S.Run(5.0);
    S.Capture();
    TestTrue(TEXT("moved: the maps know nothing of it"), S.History->IsMovedReceiver(*Car));
    TestFalse(TEXT("the wall still remembers"), S.History->IsMovedReceiver(*Wall));
    // Until the oldest map is younger than its move.
    int32 Steps = 0;
    while (S.History->IsMovedReceiver(*Car) && Steps < 400) { S.Run(5.0); S.Capture(); ++Steps; }
    TestTrue(*FString::Printf(TEXT("it remembers again after %d minutes"), 5 * Steps), Steps * 5 >= 460 && Steps * 5 < 900);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryFoldsTest,
    "RealisticSensors.Thermal.ShadowMemory.FoldsIntoLive", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryFoldsTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    FStreet S(12.0f);
    S.Sun->bEnabled = false;   // the sun stands still
    UStaticMeshComponent* const Car = S.Add<UStaticMeshComponent>(FVector(0, 0, 0));
    S.Capture();
    const FVector Now = -S.Sun->RotationAtHour(12.0f).Vector();
    for (const FThermalPastMap& M : S.History->GetMaps()) { TestTrue(TEXT("read from the live map"), S.History->IsLive(M, Now)); }
    TestFalse(TEXT("not under another sun"), S.History->IsLive(S.History->GetMaps()[0], FVector(0.6, 0.0, 0.8)));
    // What is not drawn (a sensor's own proxy mesh) comes and goes unnoticed.
    UStaticMeshComponent* const Proxy = S.Add<UStaticMeshComponent>(FVector(50, 0, 0));
    Proxy->SetVisibility(false);
    S.Capture();
    Proxy->SetWorldLocation(FVector(900, 0, 0));
    S.Capture();
    S.Capture();
    for (const FThermalPastMap& M : S.History->GetMaps()) { TestEqual(TEXT("nothing hidden"), M.NumHidden, 0); }
    S.Subsys->AdvanceSeconds(600.0, 30.0f);
    S.Capture();
    TestTrue(TEXT("the invisible one does not count"), S.History->IsLive(S.History->GetMaps()[0], Now));
    Car->SetWorldLocation(FVector(300, 0, 0));
    S.Capture();
    for (const FThermalPastMap& M : S.History->GetMaps()) { TestFalse(TEXT("not once something moved"), S.History->IsLive(M, Now)); }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryLifetimeTest,
    "RealisticSensors.Thermal.ShadowMemory.Lifetime", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryLifetimeTest::RunTest(const FString& Parameters)
{
    using namespace RsShadowMemoryTest;
    using namespace RS::Thermal::Branch;
    UTextureRenderTarget2D* const Table = LoadObject<UTextureRenderTarget2D>(nullptr, ValuesPath);
    if (!TestNotNull(TEXT("the table asset"), Table)) { return false; }
    {
        FStreet S(12.0f);
        S.Capture();
        TestEqual(TEXT("the table with room for the maps"), Table->SizeX, URsThermalShadowHistory::WideColumns);
        USceneCaptureComponent2D* const Other = NewObject<USceneCaptureComponent2D>(S.Fx.HostActor);
        TestTrue(TEXT("the world's sensors share one history"), S.Subsys->JoinShadowHistory(*Other) == S.History);
        S.Subsys->LeaveShadowHistory(*S.View);
        TestTrue(TEXT("one still uses it"), S.Subsys->GetShadowHistory() == S.History);
        S.Subsys->LeaveShadowHistory(*Other);
        TestNull(TEXT("the last one gone: no history"), S.Subsys->GetShadowHistory());
        TestEqual(TEXT("and its memory given back"), Table->SizeX, TableColumns);
        S.History = S.Subsys->JoinShadowHistory(*S.View);
        S.Capture();
        TestEqual(TEXT("in use again"), Table->SizeX, URsThermalShadowHistory::WideColumns);
    }
    TestEqual(TEXT("the world gone: given back"), Table->SizeX, TableColumns);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShadowMemoryConfigTest,
    "RealisticSensors.Thermal.ShadowMemory.ConfigNamesIt", RsShadowMemoryTest::TestFlags)
bool FRSThermalShadowMemoryConfigTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* const Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    auto ConfigText = [Sensor]()
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase*>(Sensor)->PopulateConfigMetadata(Builder);
        return Builder.ToJSON();
    };
    const FString Off = TEXT("\"shadow_memory\": false");
    TestTrue(TEXT("off by default, and said"), !Sensor->Config.bShadowMemory && ConfigText().Contains(Off));
    Sensor->Config.bShadowMemory = true;
    TestTrue(TEXT("on without the sun's shadow map: not in force"), ConfigText().Contains(Off));
    Sensor->bThermalUsesSunShadowDepthMap = true;
    TestTrue(TEXT("on: named"), ConfigText().Contains(TEXT("\"shadow_memory\": true")));
    {
        RsShadowMemoryTest::FStreet Other(12.0f);
        Other.Capture();
        TestTrue(TEXT("another world has the room: not in force"), ConfigText().Contains(Off));
    }
    TestTrue(TEXT("and named again when it is free"), ConfigText().Contains(TEXT("\"shadow_memory\": true")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
