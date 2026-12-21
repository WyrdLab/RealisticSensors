// ThermalTrueDepthTests.cpp — material mode's twins of a pass instance (RS ADR-0055): a see-through slot draws through
// an UNCHECKED twin of its pass instance (UncheckedTwinOf), a depth-shifting slot through a depth-shift twin
// (DepthShiftTwinOf), and every write to a pass instance reaches its twins through one door (SetPassScalar /
// SetPassTexture).
//
// WHAT IS DRIVEN (all under -nullrhi)
//   .TwinTakesLaterWrites — a twin made from a pass instance reads the check off and the instance's values, and a
//     value written to the instance AFTER the twin was made reaches the twin. SEEN RED (2026-12-08): the twin's write
//     removed from SetPassScalar, the later value did not reach it.
//   .DepthShiftTwinTakesLaterWrites — the depth-shift twin is marked `bTrueDepthShift` 1, is another instance than the
//     checked one and the unchecked twin, and takes a value written to the instance after it was made. SEEN RED
//     (2026-12-09, UTC): the depth-shift twins left out of SetPassScalar, the later values did not reach it.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.TrueDepth; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestTrueDepthThermalSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Materials/MaterialInstanceDynamic.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A Manual material-mode test sensor of Size x Size on the fixture's host, registered, not started. */
    UTestTrueDepthThermalSensor* AddSensor(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, int32 Size = 16)
    {
        UTestTrueDepthThermalSensor* S = NewObject<UTestTrueDepthThermalSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = Size;
        S->ImageHeight = Size;
        S->Config.SourceMode = EThermalSourceMode::Material;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    bool Start(FAutomationTestBase& Test, UTestTrueDepthThermalSensor* S)
    {
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        return Test.TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())
            && Test.TestNotNull(TEXT("precondition: it has its pass material"), S->Config.ThermalPassMaterial.Get());
    }

    /** The scalar Name of MID, or -12345 when it has none. */
    float ScalarOf(const UMaterialInstanceDynamic* MID, const TCHAR* Name)
    {
        float V = 0.0f;
        return (MID && MID->GetScalarParameterValue(FName(Name), V)) ? V : -12345.0f;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthTwinTakesLaterWritesTest,
    "RealisticSensors.Thermal.TrueDepth.TwinTakesLaterWrites", TestFlags)

bool FRSThermalTrueDepthTwinTakesLaterWritesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthTwinWrites"));
    if (!Start(*this, S))
    {
        return false;
    }
    UMaterialInstanceDynamic* Checked = S->GetAmbientMID();
    if (!TestNotNull(TEXT("precondition: the ambient pass instance"), Checked))
    {
        return false;
    }
    S->WriteScalar(Checked, TEXT("BaseT_C"), 11.5f);
    UMaterialInstanceDynamic* Twin = S->MakeTwin(Checked);
    if (!TestNotNull(TEXT("the twin was made"), Twin))
    {
        return false;
    }
    TestTrue(TEXT("the twin is another instance"), Twin != Checked);
    TestTrue(TEXT("asked again, the same twin"), S->MakeTwin(Checked) == Twin);
    TestEqual(TEXT("the twin's check is off"), ScalarOf(Twin, TEXT("bTrueDepthCheck")), 0.0f);
    TestTrue(TEXT("the checked instance's check is not off"), ScalarOf(Checked, TEXT("bTrueDepthCheck")) != 0.0f);
    TestEqual(TEXT("the twin starts with the instance's values"), ScalarOf(Twin, TEXT("BaseT_C")), 11.5f);

    // The decisive part: a value written to the instance after the twin was made.
    S->WriteScalar(Checked, TEXT("BaseT_C"), 37.25f);
    S->WriteScalar(Checked, TEXT("bEmitMaterialId"), 1.0f);
    TestEqual(TEXT("a later BaseT_C reaches the twin"), ScalarOf(Twin, TEXT("BaseT_C")), 37.25f);
    TestEqual(TEXT("a later bEmitMaterialId reaches the twin"), ScalarOf(Twin, TEXT("bEmitMaterialId")), 1.0f);
    TestEqual(TEXT("and the twin's check stays off"), ScalarOf(Twin, TEXT("bTrueDepthCheck")), 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthDepthShiftTwinWritesTest,
    "RealisticSensors.Thermal.TrueDepth.DepthShiftTwinTakesLaterWrites", TestFlags)

bool FRSThermalTrueDepthDepthShiftTwinWritesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthShiftTwinWrites"));
    if (!Start(*this, S))
    {
        return false;
    }
    UMaterialInstanceDynamic* Checked = S->GetAmbientMID();
    if (!TestNotNull(TEXT("precondition: the ambient pass instance"), Checked))
    {
        return false;
    }
    S->WriteScalar(Checked, TEXT("BaseT_C"), 11.5f);
    UMaterialInstanceDynamic* Shift = S->MakeDepthShiftTwin(Checked);
    UMaterialInstanceDynamic* Unchecked = S->MakeTwin(Checked);
    if (!TestNotNull(TEXT("the depth-shift twin was made"), Shift) || !TestNotNull(TEXT("and the unchecked one"), Unchecked))
    {
        return false;
    }
    TestTrue(TEXT("three instances: checked, unchecked and depth-shifting never share one"),
        Shift != Checked && Shift != Unchecked && Unchecked != Checked);
    TestTrue(TEXT("asked again, the same depth-shift twin"), S->MakeDepthShiftTwin(Checked) == Shift);
    TestEqual(TEXT("the depth-shift twin is marked"), ScalarOf(Shift, TEXT("bTrueDepthShift")), 1.0f);
    TestTrue(TEXT("its check is not off"), ScalarOf(Shift, TEXT("bTrueDepthCheck")) != 0.0f);
    TestTrue(TEXT("the checked instance is not marked"), ScalarOf(Checked, TEXT("bTrueDepthShift")) != 1.0f);
    TestTrue(TEXT("nor the unchecked twin"), ScalarOf(Unchecked, TEXT("bTrueDepthShift")) != 1.0f);
    TestEqual(TEXT("the depth-shift twin starts with the instance's values"), ScalarOf(Shift, TEXT("BaseT_C")), 11.5f);

    // The decisive part: values written to the instance after the twins were made reach both.
    S->WriteScalar(Checked, TEXT("BaseT_C"), 37.25f);
    S->WriteScalar(Checked, TEXT("bEmitMaterialId"), 1.0f);
    TestEqual(TEXT("a later BaseT_C reaches the depth-shift twin"), ScalarOf(Shift, TEXT("BaseT_C")), 37.25f);
    TestEqual(TEXT("a later bEmitMaterialId reaches the depth-shift twin"), ScalarOf(Shift, TEXT("bEmitMaterialId")), 1.0f);
    TestEqual(TEXT("and the unchecked twin"), ScalarOf(Unchecked, TEXT("BaseT_C")), 37.25f);
    TestEqual(TEXT("and the depth-shift twin stays marked"), ScalarOf(Shift, TEXT("bTrueDepthShift")), 1.0f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
