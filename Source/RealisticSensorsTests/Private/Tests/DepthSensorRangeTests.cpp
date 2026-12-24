// DepthSensorRangeTests.cpp — a depth range that is not one is caught where it is used (testbed 2.1i).
//
//   Depth.Range.DegenerateSkipsNormalizedOutputs
//       With Config.MinDepth >= Config.MaxDepth, or either one not finite, the outputs that map depth
//       through the range (16-bit, 8-bit and colorized PNG, and the visualization) are skipped, with
//       ONE Error per session naming both values; the raw outputs (the EXR) are still written. The
//       check runs for each frame, on the range it was captured with, so it sees a range set at any time: here a sensor records a
//       session with a good range, gets its range inverted between sessions (it stays initialized:
//       a session end does not shut it down, and the next session does not initialize it again),
//       and the next session catches it. Before, FDepthNormalizer wrote every normalized output flat
//       with no log line.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Depth;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestPolledSensors.h"
#include "CameraSensors/DepthSensor.h"
#include "Control/SensorController.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "HAL/FileManager.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FString DepthTestDir()
    {
        return FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/DepthRange"));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDepthRangeDegenerateTest,
    "RealisticSensors.Depth.Range.DegenerateSkipsNormalizedOutputs", TestFlags)

bool FRSDepthRangeDegenerateTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    IFileManager::Get().DeleteDirectory(*DepthTestDir(), /*RequireExists*/ false, /*Tree*/ true);
    // One per session that met a degenerate range, naming both values as %g prints them.
    AddExpectedErrorPlain(TEXT("Config.MinDepth = 500 and Config.MaxDepth = 100"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("Config.MinDepth = 0 and Config.MaxDepth = nan"), EAutomationExpectedErrorFlags::Contains, 1);

    constexpr int32 W = 6, H = 4;
    UTestPolledDepthSensor* Depth = NewObject<UTestPolledDepthSensor>(Fx.HostActor, FName(TEXT("DepthRange")));
    Depth->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Depth->GetCommonSettings().bExportFrameMetadata = false;
    Depth->bEnableVisualizationRT = false;
    Depth->ImageWidth = W;
    Depth->ImageHeight = H;
    Depth->Config.MinDepth = 0.0f;
    Depth->Config.MaxDepth = 1000.0f;
    Depth->Outputs = {
        FDepthSensorOutputConfig(true, TEXT("raw"), EDepthSensorOutputType::DepthRawEXR),
        FDepthSensorOutputConfig(true, TEXT("norm16"), EDepthSensorOutputType::DepthNormalized16),
        FDepthSensorOutputConfig(true, TEXT("norm8"), EDepthSensorOutputType::DepthNormalized8),
        FDepthSensorOutputConfig(true, TEXT("colorized"), EDepthSensorOutputType::DepthColorized),
    };
    Fx.HostActor->AddInstanceComponent(Depth);
    Depth->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Depth);
    Fx.Controller->OutputPath = DepthTestDir();
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    // One landed frame, flat at 400 cm, gathered with the settings as they are now, computed and delivered.
    auto ExportFrame = [this, Depth](int64 Frame)
    {
        FReadbackFrame Tick;
        Tick.Frame = Frame;
        Tick.TimingInfo = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, INDEX_NONE);
        Tick.TimingInfo.CameraIntrinsics = Depth->DescribeCamera();
        Depth->Landed.Frame = Frame;
        Depth->Landed.Timing = Tick.TimingInfo;
        Depth->Landed.Pixels.Init(FLinearColor(0.1f, 0.2f, 0.3f, 400.0f), W * H);
        TestTrue(FString::Printf(TEXT("frame %lld was gathered"), Frame), RealisticSensorsTests::ExportThroughFrameWorker(*Depth, Tick));
    };
    auto OnDisk = [Depth](const TCHAR* Subfolder, int64 Frame, const TCHAR* Ext)
    {
        return IFileManager::Get().FileExists(*Depth->GetExportPath(Subfolder, Frame, Ext));
    };

    // Session 1, a good range: every output.
    Fx.Controller->StartCapturing();
    if (!Depth->IsInitialized())
    {
        AddError(TEXT("the depth sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }
    ExportFrame(0);
    FSensorExportUtils::FlushPendingExports(10.0f);
    TestTrue(TEXT("session 1: the raw EXR is written"), OnDisk(TEXT("raw"), 0, TEXT("exr")));
    TestTrue(TEXT("session 1: the 16-bit PNG is written"), OnDisk(TEXT("norm16"), 0, TEXT("png")));
    TestTrue(TEXT("session 1: the 8-bit PNG is written"), OnDisk(TEXT("norm8"), 0, TEXT("png")));
    TestTrue(TEXT("session 1: the colorized PNG is written"), OnDisk(TEXT("colorized"), 0, TEXT("png")));
    Fx.Controller->StopCapturing();

    // Between sessions the range is inverted; the sensor stays initialized.
    Depth->Config.MinDepth = 500.0f;
    Depth->Config.MaxDepth = 100.0f;
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("precondition: the sensor was not initialized again"), Depth->IsInitialized());
    ExportFrame(1);
    ExportFrame(2);   // the same session: no second Error
    FSensorExportUtils::FlushPendingExports(10.0f);
    TestTrue(TEXT("inverted: the raw EXR is still written"), OnDisk(TEXT("raw"), 1, TEXT("exr")) && OnDisk(TEXT("raw"), 2, TEXT("exr")));
    TestFalse(TEXT("inverted: no 16-bit PNG"), OnDisk(TEXT("norm16"), 1, TEXT("png")) || OnDisk(TEXT("norm16"), 2, TEXT("png")));
    TestFalse(TEXT("inverted: no 8-bit PNG"), OnDisk(TEXT("norm8"), 1, TEXT("png")) || OnDisk(TEXT("norm8"), 2, TEXT("png")));
    TestFalse(TEXT("inverted: no colorized PNG"), OnDisk(TEXT("colorized"), 1, TEXT("png")) || OnDisk(TEXT("colorized"), 2, TEXT("png")));
    Fx.Controller->StopCapturing();

    // The next session meets another degenerate range (not finite): its own Error.
    Depth->Config.MinDepth = 0.0f;
    Depth->Config.MaxDepth = std::numeric_limits<float>::quiet_NaN();
    Fx.Controller->StartCapturing();
    ExportFrame(3);
    FSensorExportUtils::FlushPendingExports(10.0f);
    TestTrue(TEXT("NaN: the raw EXR is still written"), OnDisk(TEXT("raw"), 3, TEXT("exr")));
    TestFalse(TEXT("NaN: no normalized output"), OnDisk(TEXT("norm16"), 3, TEXT("png")) || OnDisk(TEXT("norm8"), 3, TEXT("png")) || OnDisk(TEXT("colorized"), 3, TEXT("png")));
    Fx.Controller->StopCapturing();

    static_cast<ISensorInterface*>(Depth)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*DepthTestDir(), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
