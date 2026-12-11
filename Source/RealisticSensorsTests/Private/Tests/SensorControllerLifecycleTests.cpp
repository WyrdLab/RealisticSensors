// Tier 1 baseline tests for USensorController lifecycle.
//
// PURPOSE
// These tests document the *current* behavior of USensorController so that any
// future refactor must preserve it (or be an intentional, gated change). Several
// of these tests will change in Phase 1 (the Gap B fix); affected tests are
// flagged inline with `// GAP B (Phase 1):` comments.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Controller; Quit" \
//     -ReportOutputPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestSensor.h"
#include "../TestWorldHelpers.h"
#include "Control/SensorController.h"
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
    FRSControllerRegisterAddsSensorTest,
    "RealisticSensors.Controller.Register.AddsSensor",
    TestFlags)

bool FRSControllerRegisterAddsSensorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TestEqual(TEXT("controller starts with zero sensors"), Fx.Controller->GetSensorCount(), 0);

    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));

    TestEqual(TEXT("controller has one sensor after register"), Fx.Controller->GetSensorCount(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControllerRegisterDedupsTest,
    "RealisticSensors.Controller.Register.Dedups",
    TestFlags)

bool FRSControllerRegisterDedupsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    TScriptInterface<ISensorInterface> SensorIf(Sensor);

    Fx.Controller->RegisterSensor(SensorIf);
    Fx.Controller->RegisterSensor(SensorIf);  // duplicate registration

    TestEqual(TEXT("duplicate register is a no-op"), Fx.Controller->GetSensorCount(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControllerUnregisterRemovesSensorTest,
    "RealisticSensors.Controller.Unregister.RemovesSensor",
    TestFlags)

bool FRSControllerUnregisterRemovesSensorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    TScriptInterface<ISensorInterface> SensorIf(Sensor);

    Fx.Controller->RegisterSensor(SensorIf);
    Fx.Controller->UnregisterSensor(SensorIf);

    TestEqual(TEXT("controller has zero sensors after unregister"), Fx.Controller->GetSensorCount(), 0);
    return true;
}

// ----------------------------------------------------------------------------
// Capture-state machine
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControllerStartCapturingInitializesRegisteredSensorsTest,
    "RealisticSensors.Controller.StartCapturing.InitializesRegisteredSensors",
    TestFlags)

bool FRSControllerStartCapturingInitializesRegisteredSensorsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));

    TestEqual(TEXT("sensor not initialized before StartCapturing"), Sensor->InitializeCount, 0);
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("sensor initialized exactly once during StartCapturing"), Sensor->InitializeCount, 1);
    TestTrue(TEXT("controller transitions to Capturing"), Fx.Controller->IsCapturing());

    return true;
}

// StopCapturing ends the session and leaves the sensors initialized (RS ADR-0039, owner's
// decision 3: the world recorder's rule; shutdown is the sensor's own EndPlay or an explicit call).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControllerStopCapturingEndsSessionKeepsSensorsTest,
    "RealisticSensors.Controller.StopCapturing.EndsSessionKeepsSensors",
    TestFlags)

bool FRSControllerStopCapturingEndsSessionKeepsSensorsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
    Fx.Controller->StartCapturing();

    TestEqual(TEXT("session not yet closed while Capturing"), Sensor->SessionEndedCount, 0);
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("session closed in the sensor exactly once during StopCapturing"), Sensor->SessionEndedCount, 1);
    TestEqual(TEXT("sensor not shut down by StopCapturing"), Sensor->ShutdownCount, 0);
    TestFalse(TEXT("controller transitions out of Capturing"), Fx.Controller->IsCapturing());

    return true;
}

// ----------------------------------------------------------------------------
// Gap B (Phase 1 fix): post-StartCapturing registration auto-initializes sensors.
//
// PRE-FIX BEHAVIOR (recorded in commit history; baseline test was inverted):
//   USensorController::RegisterSensor only added the sensor to ControlledSensors
//   and assigned an export path. It did NOT call InitializeSensor(), so sensors
//   registered after StartCapturing silently produced no output.
//
// POST-FIX BEHAVIOR (this test asserts):
//   When `CaptureState == ESensorCaptureState::Capturing` at register time, the
//   controller now calls Sensor->InitializeSensor() automatically. This is the
//   prerequisite that makes mid-game sensor attachment (M2 PAS adapter, M3 Tempo
//   adapter) work without each host having to remember to (re)start capturing.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSControllerGapB_PostStartRegisterAutoInitializesTest,
    "RealisticSensors.Controller.GapB.PostStartRegister.AutoInitializes",
    TestFlags)

bool FRSControllerGapB_PostStartRegisterAutoInitializesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("controller is Capturing"), Fx.Controller->IsCapturing());

    // Register a sensor AFTER StartCapturing — this is the mid-game-attach case
    // every host adapter (PAS, Tempo) will hit.
    UTestSensor* LateSensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(LateSensor));

    TestEqual(
        TEXT("late-registered sensor is auto-initialized (Gap B fix)"),
        LateSensor->InitializeCount, 1);
    TestTrue(TEXT("late-registered sensor reports IsInitialized"), LateSensor->IsInitialized());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
