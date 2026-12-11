// DVSSetConfigTests.cpp — UDVSSensor::SetConfig refuses a generator rebuild mid-session (owner,
// testbed 2.1i).
//
//   DVS.SetConfig.ModeChangeRefusedMidSession   while a running session records the sensor, a
//                                               SetConfig that changes ProcessingMode or
//                                               ReadbackMode is refused whole: one Warning naming
//                                               the field and the recorder, and no field of the
//                                               call is applied. A call that changes neither still
//                                               applies mid-session, and a mode change between
//                                               sessions applies. The rebuild it refuses dropped
//                                               the events pending in the old generator.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.SetConfig;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "Control/SensorController.h"
#include "Core/SensorInterfaceUtils.h"
#include "HAL/FileManager.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FString SetConfigTestDir()
    {
        return FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/DVSSetConfig"));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSetConfigModeRefusedTest,
    "RealisticSensors.DVS.SetConfig.ModeChangeRefusedMidSession", TestFlags)

bool FRSDVSSetConfigModeRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    IFileManager::Get().DeleteDirectory(*SetConfigTestDir(), /*RequireExists*/ false, /*Tree*/ true);
    AddExpectedMessagePlain(TEXT("SetConfig refused: 'ProcessingMode' rebuilds the event generator"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("SetConfig refused: 'ReadbackMode' rebuilds the event generator"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor, FName(TEXT("DvsSetConfig")));
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Dvs->GetCommonSettings().bExportFrameMetadata = false;
    Dvs->Outputs.Reset();
    Dvs->bEnableVisualizationRT = false;
    Dvs->Config.bEnableDiagnosticLog = false;
    Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;
    Dvs->Config.ReadbackMode = EDVSReadbackMode::Async;
    Dvs->ImageWidth = 32;
    Dvs->ImageHeight = 24;
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Dvs));
    Fx.Controller->OutputPath = SetConfigTestDir();
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    Fx.Controller->StartCapturing();
    if (!Dvs->IsInitialized())
    {
        AddError(TEXT("the DVS did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }
    const float ThresholdBefore = Dvs->Config.PositiveThreshold;
    const float NewThreshold = ThresholdBefore > 0.5f ? 0.3f : 0.7f;

    // A ProcessingMode change, beside a threshold: refused whole.
    FDVSConfig Mode = Dvs->Config;
    Mode.ProcessingMode = EDVSProcessingMode::GPU;
    Mode.PositiveThreshold = NewThreshold;
    Dvs->SetConfig(Mode);
    TestEqual(TEXT("mid-session: ProcessingMode is unchanged"), static_cast<int32>(Dvs->Config.ProcessingMode), static_cast<int32>(EDVSProcessingMode::CPU));
    TestEqual(TEXT("...and the call's other field is not applied"), Dvs->Config.PositiveThreshold, ThresholdBefore);

    // A ReadbackMode change: refused too.
    FDVSConfig Readback = Dvs->Config;
    Readback.ReadbackMode = EDVSReadbackMode::Blocking;
    Dvs->SetConfig(Readback);
    TestEqual(TEXT("mid-session: ReadbackMode is unchanged"), static_cast<int32>(Dvs->Config.ReadbackMode), static_cast<int32>(EDVSReadbackMode::Async));

    // Neither mode: applies mid-session.
    FDVSConfig Threshold = Dvs->Config;
    Threshold.PositiveThreshold = NewThreshold;
    Dvs->SetConfig(Threshold);
    TestEqual(TEXT("mid-session: a call that changes no mode applies"), Dvs->Config.PositiveThreshold, NewThreshold);

    // Between sessions: the mode change applies.
    Fx.Controller->StopCapturing();
    FDVSConfig Between = Dvs->Config;
    Between.ReadbackMode = EDVSReadbackMode::Blocking;
    Dvs->SetConfig(Between);
    TestEqual(TEXT("between sessions: the ReadbackMode change applies"), static_cast<int32>(Dvs->Config.ReadbackMode), static_cast<int32>(EDVSReadbackMode::Blocking));

    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*SetConfigTestDir(), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
