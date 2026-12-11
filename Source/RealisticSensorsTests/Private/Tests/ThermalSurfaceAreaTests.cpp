// ThermalSurfaceAreaTests.cpp — a thermal object's surface area keeps its documented floor (testbed 2.1i).
//
//   Thermal.SurfaceArea.OverrideFloor   UThermalObjectComponent::GetSurfaceArea_m2 is never below 1e-4 m²,
//                                       a SurfaceAreaOverride_m2 in (0, 1e-4) included (it was returned as
//                                       set). An override at or above the floor is used exactly; 0 means
//                                       the shape's area, as before.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.SurfaceArea;Quit"

#include "Misc/AutomationTest.h"
#include "Control/ThermalObjectComponent.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalSurfaceAreaOverrideFloorTest,
    "RealisticSensors.Thermal.SurfaceArea.OverrideFloor", TestFlags)

bool FRSThermalSurfaceAreaOverrideFloorTest::RunTest(const FString& Parameters)
{
    UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(GetTransientPackage());
    C->Shape = EThermalSourceShape::Sphere;
    C->ShapeExtent = 50.0f;   // r = 0.5 m: 4·pi·0.25 = pi m²

    auto AreaWith = [C](float Override) { C->SurfaceAreaOverride_m2 = Override; return C->GetSurfaceArea_m2(); };

    // TestEqual's default float tolerance is 1e-4, the size of the floor itself: say the tolerance.
    TestEqual(TEXT("an override of 5e-5 m² is floored at 1e-4"), AreaWith(5.0e-5f), 1.0e-4f, 1.0e-10f);
    TestEqual(TEXT("an override of 1e-9 m² is floored at 1e-4"), AreaWith(1.0e-9f), 1.0e-4f, 1.0e-10f);
    TestEqual(TEXT("the smallest normal float is floored at 1e-4"), AreaWith(TNumericLimits<float>::Min()), 1.0e-4f, 1.0e-10f);
    // Exact equality: an override at or above the floor is the authored value, bit for bit.
    TestTrue(TEXT("an override at the floor is used as set"), AreaWith(1.0e-4f) == 1.0e-4f);
    TestTrue(TEXT("an override of 2.5 m² is used as set"), AreaWith(2.5f) == 2.5f);
    TestEqual(TEXT("override 0: the sphere's own area"), AreaWith(0.0f), PI, 1.0e-5f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
