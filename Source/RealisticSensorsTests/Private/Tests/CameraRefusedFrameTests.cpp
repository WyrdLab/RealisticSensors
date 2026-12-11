// A camera frame its export REFUSES (its capture-time settings copy is missing) is lost, and the session's
// account says so: it is not counted as exported or complete, so it is frames_unaccounted, and the session-end
// line says LOST DATA and names it.
//
// PURPOSE
// A frame is exported with the settings copies its capture recorded (RS AGENTS.md "Timing model"); one whose
// copy is gone is not exported, with an Error. Until RS 3a4239c3 the rendezvous still counted such a frame as
// exported and complete (the export callback returned nothing), so session_stats read as a whole session
// while a frame was missing from disk.
//
//   CameraSensor.RefusedFrameIsLost.BaseCopy
//       An RGB sensor captures frames 0, 1 and 2; frame 1's capture records no settings copy at all. At the
//       session end all three have landed: 0 and 2 are written, 1 is refused (the base's Error). session_stats:
//       3 captured, 2 exported, 2 complete, 1 unaccounted; LostAnything; the summary line says UNACCOUNTED 1 and
//       why; the LOST DATA Warning is logged.
//   CameraSensor.RefusedFrameIsLost.RgbOutputs
//       The same with frame 1's base copy recorded and only the RGB sensor's own copy (its Outputs) missing: the
//       RGB sensor's Error, the same account.
//   Segmentation.RefusedFrameIsLost
//       The same for a segmentation sensor whose frame 1 lost its tables and settings copy.
// (The DVS's refusal, in its batch export, is held by DVS.CaptureTimeSettings.NoCopyRefused.)
//
// WHAT IS DRIVEN
// The real capture and the real session-end drain (OnRecordingSessionEnded). The seams are the readback QUEUE and
// POLL of UTestPolledRgbSensor / UTestQueuedSegSensor (TestPolledSensors.h) and their capture-time recording,
// which loses the named frame's copy. Every sink is a recording fake.
//
// MUTATION THIS MUST FAIL: the rendezvous counting a refused frame as exported (as before this change): red,
// exported 3 and unaccounted 0.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CameraSensor.RefusedFrameIsLost+RealisticSensors.Segmentation.RefusedFrameIsLost;Quit" \
//     -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 W = 8;
    constexpr int32 H = 4;

    FString RefusedTestFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("RefusedFrame") / Leaf);
    }

    FSensorTimingInfo RefusedTiming(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
    }

    /** A Manual sensor of type T listing SinkName and writing under Folder: no config, frame metadata on, no live
     *  view. */
    template <typename T>
    T* MakeSensor(RealisticSensorsTests::FControllerFixture& Fx, FName SinkName, const FString& Folder)
    {
        T* Sensor = NewObject<T>(Fx.HostActor);
        FSensorCommonSettings& Common = Sensor->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { SinkName };
        Common.OutputPath = Folder;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Sensor->ImageWidth = W;
        Sensor->ImageHeight = H;
        Sensor->bEnableVisualizationRT = false;
        return Sensor;
    }

    int32 CountFrame(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records) { N += (R.HasFrame() && R.FrameNumber == Frame) ? 1 : 0; }
        return N;
    }

    /** Capture frames 0, 1 and 2, land them all, then end the session (the drain exports what landed). */
    template <typename T>
    void CaptureThreeAndEnd(T* Sensor)
    {
        for (int64 Frame = 0; Frame < 3; ++Frame)
        {
            Sensor->PerformCapture(RefusedTiming(Frame));
        }
        for (int64 Frame = 0; Frame < 3; ++Frame)
        {
            Sensor->Land(Frame);
        }
        static_cast<ISensorInterface*>(Sensor)->OnRecordingSessionEnded();   // protected on the segmentation sensor
    }

    /** The account a session of three captures with frame 1 refused must give, and frame 1 written nowhere. */
    void CheckRefusedOneOfThree(FAutomationTestBase& Test, const FReadbackRendezvous& Rendezvous, const FRecordingSink& Sink,
        const TCHAR* What)
    {
        const FReadbackRendezvous::FStats& Stats = Rendezvous.GetStats();
        Test.TestEqual(FString::Printf(TEXT("[%s] three captured"), What), Stats.FramesCaptured, int64(3));
        Test.TestEqual(FString::Printf(TEXT("[%s] two exported: the refused frame is not"), What), Stats.FramesExported, int64(2));
        Test.TestEqual(FString::Printf(TEXT("[%s] two complete"), What), Stats.FramesComplete, int64(2));
        Test.TestEqual(FString::Printf(TEXT("[%s] the refused frame is unaccounted"), What), Rendezvous.FramesUnaccounted(), int64(1));
        Test.TestEqual(FString::Printf(TEXT("[%s] ...and counted as refused at export"), What), Stats.FramesRefusedAtExport, int64(1));
        Test.TestTrue(FString::Printf(TEXT("[%s] the session lost something"), What), Rendezvous.LostAnything());

        const TSharedRef<FJsonObject> Json = Rendezvous.StatsToJson(/*bFinal*/ true);
        Test.TestEqual(FString::Printf(TEXT("[%s] session_stats frames_exported"), What),
            static_cast<int64>(Json->GetNumberField(TEXT("frames_exported"))), int64(2));
        Test.TestEqual(FString::Printf(TEXT("[%s] session_stats frames_unaccounted"), What),
            static_cast<int64>(Json->GetNumberField(TEXT("frames_unaccounted"))), int64(1));
        const FString Line = Rendezvous.SummaryLine();
        Test.TestTrue(FString::Printf(TEXT("[%s] the summary line says UNACCOUNTED 1 (%s)"), What, *Line), Line.Contains(TEXT("UNACCOUNTED 1")));
        Test.TestTrue(FString::Printf(TEXT("[%s] ...and why"), What), Line.Contains(TEXT("refused at export (no capture-time settings, or not computed: the Error at the refusal says which) 1")));

        Test.TestTrue(FString::Printf(TEXT("[%s] frame 0 was written"), What), CountFrame(Sink, 0) > 0);
        Test.TestEqual(FString::Printf(TEXT("[%s] nothing of frame 1 was written"), What), CountFrame(Sink, 1), 0);
        Test.TestTrue(FString::Printf(TEXT("[%s] frame 2 was written"), What), CountFrame(Sink, 2) > 0);
    }

    /** An HDR RGB sensor (only the HDR poll is a seam) writing an EXR, initialized. */
    UTestPolledRgbSensor* MakeRgb(RealisticSensorsTests::FControllerFixture& Fx, FName SinkName, const FString& Folder)
    {
        UTestPolledRgbSensor* Rgb = MakeSensor<UTestPolledRgbSensor>(Fx, SinkName, Folder);
        Rgb->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
        Rgb->Outputs.Format = EImageExportFormat::EXR;
        Fx.HostActor->AddInstanceComponent(Rgb);
        Rgb->RegisterComponent();
        Rgb->InitializeSensor();
        return Rgb;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRefusedFrameBaseCopyTest,
    "RealisticSensors.CameraSensor.RefusedFrameIsLost.BaseCopy", TestFlags)

bool FRSRefusedFrameBaseCopyTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_refused_base_copy"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, Fake.Name, RefusedTestFolder(TEXT("BaseCopy")));
    if (!TestTrue(TEXT("precondition: initialized, HDR, under this RHI"), Rgb->IsInitialized() && Rgb->IsHDR())) { return false; }

    Rgb->LoseAllCopiesOf = { 1 };
    AddExpectedError(TEXT("frame 1 has no capture-time settings; not exported"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    CaptureThreeAndEnd(Rgb);
    CheckRefusedOneOfThree(*this, Rgb->GetRendezvous(), *Fake, TEXT("base copy"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRefusedFrameRgbOutputsTest,
    "RealisticSensors.CameraSensor.RefusedFrameIsLost.RgbOutputs", TestFlags)

bool FRSRefusedFrameRgbOutputsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_refused_rgb_outputs"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, Fake.Name, RefusedTestFolder(TEXT("RgbOutputs")));
    if (!TestTrue(TEXT("precondition: initialized, HDR, under this RHI"), Rgb->IsInitialized() && Rgb->IsHDR())) { return false; }

    Rgb->LoseOutputsCopyOf = { 1 };
    AddExpectedError(TEXT("frame 1 has no capture-time Outputs; not exported"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    CaptureThreeAndEnd(Rgb);
    CheckRefusedOneOfThree(*this, Rgb->GetRendezvous(), *Fake, TEXT("RGB Outputs copy"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRefusedFrameSegmentationTest,
    "RealisticSensors.Segmentation.RefusedFrameIsLost", TestFlags)

bool FRSRefusedFrameSegmentationTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_refused_seg_tables"));
    UTestQueuedSegSensor* Seg = MakeSensor<UTestQueuedSegSensor>(Fx, Fake.Name, RefusedTestFolder(TEXT("Segmentation")));
    Seg->Config.bEnableInstanceOutput = false;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    static_cast<ISensorInterface*>(Seg)->InitializeSensor();   // protected on the segmentation sensor
    if (!TestTrue(TEXT("precondition: initialized under this RHI"), Seg->IsInitialized())) { return false; }

    Seg->LoseTablesCopyOf = { 1 };
    AddExpectedError(TEXT("frame 1 has no capture-time tables and settings; not exported"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    CaptureThreeAndEnd(Seg);
    CheckRefusedOneOfThree(*this, Seg->GetRendezvous(), *Fake, TEXT("segmentation tables copy"));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
