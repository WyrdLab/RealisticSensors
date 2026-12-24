// A camera frame is exported with the settings in force when it was CAPTURED, not with the ones in force
// when its readback lands and it is exported, ticks later.
//
// PURPOSE
// A camera sensor's frame is exported 3 to 4 ticks after its capture (RS AGENTS.md "Timing model"), and a
// setting can change in between: configure_sensor is not gated while a session runs, and a Manual sensor's
// settings are its caller's to write. The base and the RGB sensor read what a frame needs at export from a copy
// taken at its capture (UCameraSensorBase's per-frame settings, USceneCaptureSensor's per-frame Outputs), so a
// change applies from the frame captured after it (testbed plan perf 3d, decision 3).
//
//   CameraSensor.CaptureTimeSettings.Outputs
//       Frame 0 is captured with Outputs = EXR under "rgb_at_capture"; Outputs is then set to PNG under
//       "rgb_after"; frame 0 lands and is exported: an HDR EXR record under "rgb_at_capture". Frame 1, captured
//       after the change, is a PNG under "rgb_after".
//   CameraSensor.CaptureTimeSettings.FrameMetadata
//       Frame 0 is captured with frame metadata on, under "meta_at_capture"; the switch is then cleared: frame
//       0 still writes its metadata there. Frame 1 is captured with it off, and it is
//       turned on again (under "meta_after") before frame 1 exports: frame 1 writes none. Frame 2 writes
//       "meta_after".
//   CameraSensor.CaptureTimeSettings.SinksAndPath
//       Frame 0 is captured with the sink list [A] and export folder P1; the list is then set to [B] and the
//       folder to P2 (a direct write, which resets no readback): every record of frame 0 goes to A, stamped P1,
//       and none to B. Frame 1 goes to B, stamped P2, and none to A.
//   CameraSensor.CaptureTimeSettings.FlowFlo
//       Optical flow's .flo, a data record rather than an image: frame 0's settings
//       are recorded with the sink list [A] and folder P1 (what its capture records), then the list is set to [B]
//       and the folder to P2: frame 0's .flo and its metadata go to A stamped P1, none to B.
//   CameraSensor.CaptureTimeSettings.NoCopyRefused
//       A frame the rendezvous exports with no capture-time copy (landed in the fake queue by hand, never
//       captured) is not exported: one Error names the sensor and the frame, and no record of it is emitted; the
//       frame captured next exports as usual.
//
// WHAT IS DRIVEN
// The real capture (PerformCapture: the base's per-frame copy, the rendezvous) and the real export (the
// rendezvous's ExportDecidedFrame -> USceneCaptureSensor::GatherFrame, the frame worker, the delivery; the test
// delivers at once, FlushFrameWorker, as the next capture would). The seams are the readback
// QUEUE and its HDR POLL (UTestPolledRgbSensor, TestPolledSensors.h): under -nullrhi no readback lands, so the
// test says when a frame has landed. FlowFlo records and exports through the base's test seams instead
// (RecordFrame: what PerformCapture records; GatherAndSubmitFrame: what the rendezvous
// export runs) and the flow sensor's poll (UTestPolledFlowSensor). Every sink is a recording fake: nothing is
// written to disk.
//
// MUTATION THIS MUST FAIL: the export reading the live settings. The first three were red on RS 6dec481e, which
// did; FlowFlo and NoCopyRefused on RS 7e783241 (the .flo emitted with the live list; a frame with no copy
// exported with the settings now, without a word).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CameraSensor.CaptureTimeSettings;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "Core/SensorOutput.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 W = 8;
    constexpr int32 H = 6;

    /** An absolute export folder no sink in these tests writes to (only fakes are listed). */
    FString TestFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("CaptureTimeSettings") / Leaf);
    }

    /** A Manual HDR RGB sensor listing only SinkName, initialized, nothing captured yet. */
    UTestPolledRgbSensor* MakeRgb(RealisticSensorsTests::FControllerFixture& Fx, FName SinkName, const FString& Folder)
    {
        UTestPolledRgbSensor* Rgb = NewObject<UTestPolledRgbSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Rgb->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { SinkName };
        Common.OutputPath = Folder;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = false;
        Rgb->ImageWidth = W;
        Rgb->ImageHeight = H;
        Rgb->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;   // HDR: the poll the test sensor fakes
        Rgb->bEnableVisualizationRT = false;
        Fx.HostActor->AddInstanceComponent(Rgb);
        Rgb->RegisterComponent();
        Rgb->InitializeSensor();
        return Rgb;
    }

    FSensorTimingInfo Timing(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
    }

    /** Land Frame, then capture Next: the capture's rendezvous exports Frame. It is computed on the sensor's frame
     *  worker and delivered at once (FlushFrameWorker), as the capture after Next would deliver it. */
    void LandAndCapture(UTestPolledRgbSensor* Rgb, int64 Frame, int64 Next)
    {
        Rgb->Land(Frame);
        Rgb->PerformCapture(Timing(Next));
        Rgb->GetFramePipelineForTest().FlushFrameWorker();
    }

    /** Frame's image record in Sink (any channel), or null. */
    const FSensorOutputRecord* FindImage(const FRecordingSink& Sink, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Frame](const FSensorOutputRecord& R)
        {
            return R.FrameNumber == Frame
                && (R.GetKind() == ESensorRecordKind::LdrImage || R.GetKind() == ESensorRecordKind::HdrImage);
        });
    }

    /** Frame's metadata record in Sink (a json text record on any channel), or null. */
    const FSensorOutputRecord* FindMetadata(const FRecordingSink& Sink, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Frame](const FSensorOutputRecord& R)
        {
            return R.FrameNumber == Frame && R.Extension == TEXT("json") && R.GetKind() == ESensorRecordKind::Text;
        });
    }

    int32 CountFrame(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records) { N += R.FrameNumber == Frame ? 1 : 0; }
        return N;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeSettingsOutputsTest,
    "RealisticSensors.CameraSensor.CaptureTimeSettings.Outputs", TestFlags)

bool FRSCaptureTimeSettingsOutputsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_capture_time_outputs"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, Fake.Name, TestFolder(TEXT("Outputs")));
    if (!TestTrue(TEXT("precondition: initialized, HDR, under this RHI"), Rgb->IsInitialized() && Rgb->IsHDR()))
    {
        return false;
    }

    Rgb->Outputs.Subfolder = TEXT("rgb_at_capture");
    Rgb->Outputs.Format = EImageExportFormat::EXR;
    Rgb->PerformCapture(Timing(0));
    TestNull(TEXT("frame 0 is in flight: nothing exported yet"), FindImage(*Fake, 0));

    // Changed while frame 0 is in flight.
    Rgb->Outputs.Subfolder = TEXT("rgb_after");
    Rgb->Outputs.Format = EImageExportFormat::PNG;
    LandAndCapture(Rgb, 0, 1);   // captures frame 1 with the new Outputs, exports frame 0

    if (const FSensorOutputRecord* Zero = FindImage(*Fake, 0);
        TestNotNull(TEXT("frame 0 was exported after the change"), Zero))
    {
        TestEqual(TEXT("frame 0 goes under the subfolder it was captured with"), Zero->Channel, FString(TEXT("rgb_at_capture")));
        TestTrue(TEXT("frame 0 is the EXR it was captured as (an HDR record)"),
            Zero->GetKind() == ESensorRecordKind::HdrImage && Zero->ImageFormat == EImageExportFormat::EXR
            && Zero->Extension == TEXT("exr"));
    }

    LandAndCapture(Rgb, 1, 2);
    if (const FSensorOutputRecord* One = FindImage(*Fake, 1);
        TestNotNull(TEXT("frame 1 was exported"), One))
    {
        TestEqual(TEXT("frame 1, captured after the change, takes the new subfolder"), One->Channel, FString(TEXT("rgb_after")));
        TestTrue(TEXT("...and is a PNG (an LDR record)"),
            One->GetKind() == ESensorRecordKind::LdrImage && One->ImageFormat == EImageExportFormat::PNG
            && One->Extension == TEXT("png"));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeSettingsFrameMetadataTest,
    "RealisticSensors.CameraSensor.CaptureTimeSettings.FrameMetadata", TestFlags)

bool FRSCaptureTimeSettingsFrameMetadataTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_capture_time_metadata"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, Fake.Name, TestFolder(TEXT("FrameMetadata")));
    if (!TestTrue(TEXT("precondition: initialized, HDR, under this RHI"), Rgb->IsInitialized() && Rgb->IsHDR()))
    {
        return false;
    }
    Rgb->Outputs.Subfolder = TEXT("rgb");
    Rgb->Outputs.Format = EImageExportFormat::EXR;

    // Frame 0: metadata on at capture, off before it exports.
    Rgb->GetCommonSettings().bExportFrameMetadata = true;
    Rgb->GetCommonSettings().MetadataSubfolder = TEXT("meta_at_capture");
    Rgb->PerformCapture(Timing(0));
    Rgb->GetCommonSettings().bExportFrameMetadata = false;
    Rgb->GetCommonSettings().MetadataSubfolder = TEXT("meta_between");
    LandAndCapture(Rgb, 0, 1);   // frame 1 captured with metadata OFF; frame 0 exported

    if (const FSensorOutputRecord* Zero = FindMetadata(*Fake, 0);
        TestNotNull(TEXT("frame 0, captured with frame metadata on, writes it although the switch was cleared since"), Zero))
    {
        TestEqual(TEXT("...under the metadata subfolder it was captured with"), Zero->Channel, FString(TEXT("meta_at_capture")));
    }

    // Frame 1: metadata off at capture, on again before it exports.
    Rgb->GetCommonSettings().bExportFrameMetadata = true;
    Rgb->GetCommonSettings().MetadataSubfolder = TEXT("meta_after");
    LandAndCapture(Rgb, 1, 2);   // frame 2 captured with metadata ON under meta_after; frame 1 exported

    TestNotNull(TEXT("frame 1 itself was exported"), FindImage(*Fake, 1));
    TestNull(TEXT("frame 1, captured with frame metadata off, writes none although the switch was set since"),
        FindMetadata(*Fake, 1));

    LandAndCapture(Rgb, 2, 3);
    if (const FSensorOutputRecord* Two = FindMetadata(*Fake, 2);
        TestNotNull(TEXT("frame 2, captured with it on, writes its metadata"), Two))
    {
        TestEqual(TEXT("...under the subfolder in force at its capture"), Two->Channel, FString(TEXT("meta_after")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeSettingsSinksAndPathTest,
    "RealisticSensors.CameraSensor.CaptureTimeSettings.SinksAndPath", TestFlags)

bool FRSCaptureTimeSettingsSinksAndPathTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> SinkA(TEXT("rs_test_capture_time_sink_a"));
    TScopedSink<FRecordingSink> SinkB(TEXT("rs_test_capture_time_sink_b"));
    const FString P1 = TestFolder(TEXT("FolderAtCapture"));
    const FString P2 = TestFolder(TEXT("FolderAfter"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, SinkA.Name, P1);
    if (!TestTrue(TEXT("precondition: initialized, HDR, under this RHI"), Rgb->IsInitialized() && Rgb->IsHDR()))
    {
        return false;
    }
    Rgb->Outputs.Subfolder = TEXT("rgb");
    Rgb->Outputs.Format = EImageExportFormat::EXR;
    Rgb->GetCommonSettings().bExportFrameMetadata = true;   // two records a frame: the image and its metadata

    Rgb->PerformCapture(Timing(0));
    // A direct write of both: neither goes through OnExportPathChanged, so frame 0 stays in flight.
    Rgb->GetCommonSettings().Sinks = { SinkB.Name };
    Rgb->GetCommonSettings().OutputPath = P2;
    LandAndCapture(Rgb, 0, 1);

    TestEqual(TEXT("both of frame 0's records went to the list it was captured under (A)"), CountFrame(*SinkA, 0), 2);
    TestEqual(TEXT("...and none to the list set since (B)"), CountFrame(*SinkB, 0), 0);
    for (const FSensorOutputRecord& R : SinkA->Records)
    {
        if (R.FrameNumber == 0)
        {
            TestEqual(FString::Printf(TEXT("frame 0's '%s' record is stamped with the folder it was captured under"), *R.Channel),
                R.ExportBasePath, P1);
        }
    }

    LandAndCapture(Rgb, 1, 2);
    TestEqual(TEXT("frame 1, captured after the change, goes to B"), CountFrame(*SinkB, 1), 2);
    TestEqual(TEXT("...and not to A"), CountFrame(*SinkA, 1), 0);
    for (const FSensorOutputRecord& R : SinkB->Records)
    {
        if (R.FrameNumber == 1)
        {
            TestEqual(FString::Printf(TEXT("frame 1's '%s' record is stamped with the new folder"), *R.Channel),
                R.ExportBasePath, P2);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeSettingsFlowFloTest,
    "RealisticSensors.CameraSensor.CaptureTimeSettings.FlowFlo", TestFlags)

bool FRSCaptureTimeSettingsFlowFloTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> SinkA(TEXT("rs_test_capture_time_flo_a"));
    TScopedSink<FRecordingSink> SinkB(TEXT("rs_test_capture_time_flo_b"));
    const FString P1 = TestFolder(TEXT("FloAtCapture"));
    const FString P2 = TestFolder(TEXT("FloAfter"));

    UTestPolledFlowSensor* Flow = NewObject<UTestPolledFlowSensor>(Fx.HostActor);
    FSensorCommonSettings& Common = Flow->GetCommonSettings();
    Common.ControlMode = ESensorControlMode::Manual;
    Common.Sinks = { SinkA.Name };
    Common.OutputPath = P1;
    Common.bExportConfigMetadata = false;
    Common.bExportFrameMetadata = true;   // two records a frame: the .flo and the metadata
    Flow->ImageWidth = W;
    Flow->ImageHeight = H;
    Flow->Outputs = { FOpticalFlowOutputConfig(true, TEXT("flo"), EOpticalFlowOutputType::FlowFLO) };
    Fx.HostActor->AddInstanceComponent(Flow);
    Flow->RegisterComponent();
    static_cast<UCameraSensorBase*>(Flow)->InitializeSensor();   // public on the base
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Flow->IsInitialized() && Flow->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    Flow->GetFramePipelineForTest().RecordFrame(0);   // what frame 0's capture records (PerformCapture -> RecordFrameSettings)

    // Changed while frame 0 is in flight: both by a direct write (no readback reset).
    Common.Sinks = { SinkB.Name };
    Common.OutputPath = P2;

    Flow->Landed.Frame = 0;
    Flow->Landed.Pixels.Init(FLinearColor(0.5f, 0.5f, 0.0f, 1.0f), W * H);   // encoded: at rest
    Flow->Landed.Timing = Timing(0);
    FReadbackFrame Tick;
    Tick.Frame = 0;
    Tick.TimingInfo = Timing(3);
    TestTrue(TEXT("frame 0 was gathered"), Flow->GetFramePipelineForTest().GatherAndSubmitFrame(Tick));
    Flow->GetFramePipelineForTest().FlushFrameWorker();

    const FSensorOutputRecord* Flo = SinkA->Records.FindByPredicate([](const FSensorOutputRecord& R)
    {
        return R.FrameNumber == 0 && R.Extension == TEXT("flo");
    });
    if (TestNotNull(TEXT("frame 0's .flo went to the list it was captured under (A)"), Flo))
    {
        TestEqual(TEXT("...stamped with the folder it was captured under"), Flo->ExportBasePath, P1);
        TestTrue(TEXT("...a Middlebury .flo"), Flo->DataEncoding == ESensorDataEncoding::FlowMiddleburyFlo);
    }
    TestNotNull(TEXT("frame 0's metadata went to A too"), FindMetadata(*SinkA, 0));
    TestEqual(TEXT("none of frame 0's records went to the list set since (B)"), CountFrame(*SinkB, 0), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeSettingsNoCopyRefusedTest,
    "RealisticSensors.CameraSensor.CaptureTimeSettings.NoCopyRefused", TestFlags)

bool FRSCaptureTimeSettingsNoCopyRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_capture_time_no_copy"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, Fake.Name, TestFolder(TEXT("NoCopy")));
    if (!TestTrue(TEXT("precondition: initialized, HDR, under this RHI"), Rgb->IsInitialized() && Rgb->IsHDR()))
    {
        return false;
    }
    Rgb->Outputs.Subfolder = TEXT("rgb");
    Rgb->Outputs.Format = EImageExportFormat::EXR;
    Rgb->GetCommonSettings().bExportFrameMetadata = true;

    // Frame 5 is in the queue, landed, and no capture recorded it: its pixels are there, its settings are not.
    Rgb->FakeQueue.Add(5, /*bLanded*/ true);
    Rgb->CapturedTimings.Add(5, Timing(5));
    AddExpectedError(TEXT("frame 5 has no capture-time settings; not exported"), EAutomationExpectedErrorFlags::Contains, 1);
    Rgb->PerformCapture(Timing(6));   // the rendezvous decides frame 5
    Rgb->GetFramePipelineForTest().FlushFrameWorker();   // whatever it gathered is delivered

    TestEqual(TEXT("no record of frame 5 was emitted"), CountFrame(*Fake, 5), 0);
    TestFalse(TEXT("frame 5 left the queue all the same"),
        Rgb->FakeQueue.Entries.ContainsByPredicate([](const FReadbackEntrySnapshot& E) { return E.Frame == 5; }));

    LandAndCapture(Rgb, 6, 7);
    TestNotNull(TEXT("frame 6, captured, exports as usual"), FindImage(*Fake, 6));
    TestNotNull(TEXT("...with its metadata"), FindMetadata(*Fake, 6));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
