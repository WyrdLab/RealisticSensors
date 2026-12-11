// WeatherVolumeWeightTests.cpp — a weather volume's soft-edge weight with a NaN (testbed 2.1i).
//
//   Thermal.WeatherVolume.NaNBlendIsNoInfluence   AWeatherEnvironmentVolume's soft edge gives a point
//                                                 OUTSIDE the brush weight 0 (no influence, the hard
//                                                 edge) when BlendRadius_cm or the distance is NaN.
//                                                 A NaN radius used to pass the `<= 0` hard-edge test,
//                                                 and FMath::Clamp(NaN, 0, 1) is 1, so a bounded volume
//                                                 had full weight everywhere outside its brush. Inside
//                                                 the brush the weight is 1 whatever the radius, and
//                                                 every finite case is as before.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.WeatherVolume;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/WeatherEnvironmentVolume.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSWeatherVolumeNaNBlendTest,
    "RealisticSensors.Thermal.WeatherVolume.NaNBlendIsNoInfluence", TestFlags)

bool FRSWeatherVolumeNaNBlendTest::RunTest(const FString& Parameters)
{
    const float NaN = std::numeric_limits<float>::quiet_NaN();
    const float Inf = std::numeric_limits<float>::infinity();

    // The pure ramp. Exact values: the ramp's arithmetic is exact at these points.
    TestTrue(TEXT("a NaN radius is no influence"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(10.0f, NaN) == 0.0f);
    TestTrue(TEXT("a NaN distance is no influence"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(NaN, 100.0f) == 0.0f);
    TestTrue(TEXT("both NaN is no influence"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(NaN, NaN) == 0.0f);
    TestTrue(TEXT("an infinite distance is no influence"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(Inf, 100.0f) == 0.0f);
    TestTrue(TEXT("halfway out: 0.5 (as before)"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(50.0f, 100.0f) == 0.5f);
    TestTrue(TEXT("at the surface: 1 (as before)"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(0.0f, 100.0f) == 1.0f);
    TestTrue(TEXT("a negative distance: 1 (as before)"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(-5.0f, 100.0f) == 1.0f);
    TestTrue(TEXT("beyond the skirt: 0 (as before)"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(200.0f, 100.0f) == 0.0f);
    TestTrue(TEXT("radius 0 is a hard edge (as before)"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(10.0f, 0.0f) == 0.0f);
    TestTrue(TEXT("a negative radius is a hard edge (as before)"), AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(10.0f, -5.0f) == 0.0f);

    // A placed bounded volume.
    RealisticSensorsTests::FControllerFixture Fx;
    AWeatherEnvironmentVolume* V = Fx.World ? Fx.World->SpawnActor<AWeatherEnvironmentVolume>() : nullptr;
    if (!V) { AddError(TEXT("could not spawn a weather volume")); return false; }
    V->bUnbound = false;
    const FVector Inside = FVector::ZeroVector;
    const FVector Outside(1.0e5, 0.0, 0.0);   // 1 km out

    V->BlendRadius_cm = 0.0f;
    TestTrue(TEXT("PRECONDITION: the brush contains the origin"), V->GetSpatialWeight(Inside) == 1.0f);
    TestTrue(TEXT("PRECONDITION: a hard edge gives the outside point 0"), V->GetSpatialWeight(Outside) == 0.0f);
    V->BlendRadius_cm = 1.0e7f;
    const float Ramped = V->GetSpatialWeight(Outside);
    TestTrue(FString::Printf(TEXT("PRECONDITION: a 100 km skirt reaches the outside point (%.6f in (0,1))"), Ramped),
             Ramped > 0.0f && Ramped < 1.0f);
    TestTrue(TEXT("a NaN point gets no influence from a finite skirt"), V->GetSpatialWeight(FVector(NaN, 0.0, 0.0)) == 0.0f);

    V->BlendRadius_cm = NaN;
    TestTrue(TEXT("a NaN radius gives the outside point no influence"), V->GetSpatialWeight(Outside) == 0.0f);
    TestTrue(TEXT("...and the inside point still full weight"), V->GetSpatialWeight(Inside) == 1.0f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
