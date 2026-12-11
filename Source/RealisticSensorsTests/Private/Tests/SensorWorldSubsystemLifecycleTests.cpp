// Tier 1 baseline tests for USensorWorldSubsystem lifecycle.
//
// PURPOSE
// Same shape as SensorControllerLifecycleTests but for the world-scoped subsystem.
// Documents current behavior of RegisterSensor / StartRecording / StopRecording so
// the Gap B fix in Phase 1 has a regression baseline.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.WorldSubsystem; Quit" \
//     -ReportOutputPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestSensor.h"
#include "../TestWorldHelpers.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorCoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    // EAutomationTestFlags is a scoped enum class in UE 5.7 — must hold the OR
    // result in the enum type, not int32.
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

// ----------------------------------------------------------------------------
// Register / Unregister bookkeeping
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSWorldSubsystemRegisterAddsSensorTest,
    "RealisticSensors.WorldSubsystem.Register.AddsSensor",
    TestFlags)

bool FRSWorldSubsystemRegisterAddsSensorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* Subsystem = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!Subsystem) { return false; }

    TestEqual(TEXT("subsystem starts with zero sensors"), Subsystem->GetSensorCount(), 0);

    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    Subsystem->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));

    TestEqual(TEXT("subsystem has one sensor after register"), Subsystem->GetSensorCount(), 1);
    return true;
}

// ----------------------------------------------------------------------------
// Recording lifecycle
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSWorldSubsystemStartRecordingInitializesRegisteredSensorsTest,
    "RealisticSensors.WorldSubsystem.StartRecording.InitializesRegisteredSensors",
    TestFlags)

bool FRSWorldSubsystemStartRecordingInitializesRegisteredSensorsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* Subsystem = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!Subsystem) { return false; }

    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    Subsystem->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));

    TestEqual(TEXT("not initialized before StartRecording"), Sensor->InitializeCount, 0);
    Subsystem->StartRecording(ERSRecordingMode::Manual, /*Timestep*/ 0.033f, /*SessionName*/ TEXT("UnitTest"), /*OutputPath*/ TEXT("RealisticSensorsTests"));
    TestEqual(TEXT("initialized exactly once during StartRecording"), Sensor->InitializeCount, 1);
    TestTrue(TEXT("session is active"), Subsystem->IsRecording());

    Subsystem->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// Gap B (Phase 1 fix, subsystem flavor)
//
// Mirror of the controller-side fix. USensorWorldSubsystem::RegisterSensor now
// detects "session is active" at register time and runs the same sequence
// StartRecording uses on initial registrants (FSensorCaptureDriver: the sensor is
// given its export path, then Sensor->InitializeSensor()). This makes the M2 PAS adapter's attach-on-spawn
// flow work identically whether the sensor lands before or after the session
// begins.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSWorldSubsystemGapB_PostStartRegisterAutoInitializesTest,
    "RealisticSensors.WorldSubsystem.GapB.PostStartRegister.AutoInitializes",
    TestFlags)

bool FRSWorldSubsystemGapB_PostStartRegisterAutoInitializesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* Subsystem = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!Subsystem) { return false; }

    Subsystem->StartRecording(ERSRecordingMode::Manual, 0.033f, TEXT("GapBFix"), TEXT("RealisticSensorsTests"));
    TestTrue(TEXT("session active"), Subsystem->IsRecording());

    UTestSensor* LateSensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    Subsystem->RegisterSensor(TScriptInterface<ISensorInterface>(LateSensor));

    TestEqual(
        TEXT("late-registered sensor is auto-initialized (Gap B fix)"),
        LateSensor->InitializeCount, 1);
    TestTrue(TEXT("late-registered sensor reports IsInitialized"), LateSensor->IsInitialized());

    Subsystem->StopRecording();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
