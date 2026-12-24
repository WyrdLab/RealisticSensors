// A segmentation frame is exported with the settings in force when it was CAPTURED, not with the ones in force
// when its readback lands and it is exported, ticks later: its outputs list, the instance switches of its
// Config, and its record identity and sink list (testbed plan perf 3d, decision 3, step 2b).
//
// PURPOSE
// A frame is exported 3 to 4 ticks after its capture (RS AGENTS.md "Timing model"), and a Manual sensor's
// settings are its caller's to write at any time. Segmentation's export read Outputs and Config live, and
// emitted its images to the sinks resolved at export, while its metadata went through the base's per-frame
// copy (RS 949ad407): a change in flight split one frame across two settings. Each frame now carries a copy
// taken at its capture (USemanticSegmentationSensor's FSegCapturedFrame beside the base's
// FSensorFrameSettings).
//
//   Segmentation.CaptureTimeSettings.Outputs
//       Frame 0 is captured with the class output "raw" (PNG) and the colorized output on; the class output is
//       then renamed "raw_after" (BMP) and the colorized output switched off. Frame 0's images are "raw" PNG
//       and "raw_colorized", and its metadata lists exactly those files (and its instance file); frame 1,
//       captured after the change, is "raw_after" BMP with no colorized image.
//   Segmentation.CaptureTimeSettings.InstanceConfig
//       Part 1, a world drawn once: frame 0 captured with instance output on, switched off before its export: it
//       still has its instance image (its capture's copy is read, not the live switch), and frame 1, captured off,
//       has none. Part 2, a world that draws twice (RS ADR-0052, a fake second draw that lands): on -> instances off
//       -> on, each frame exported by its capture's copy: a frame captured on has its instance image (frame 0 too: no
//       warm-up since the swap went), one captured off has none, whatever the switch says at its export.
//   Segmentation.CaptureTimeSettings.DetachedTail
//       A World-mode sensor (the world's sink list [A]; its own list [B]) captures frame 0 under folder P1; it is
//       then detached (its mode written to Manual, as detach_sensor does before the sensor closes its session)
//       and its folder set to P2. Every record of frame 0, images and metadata, goes to A stamped P1, none to B.
//
// WHAT IS DRIVEN
// The real capture (PerformCapture: RecordFrameSettings, the rendezvous) and the real export (the rendezvous's
// ExportDecidedFrame -> GatherFrame, the frame worker's ComputeFrame, the delivery). The seams are the class pass's readback
// QUEUE and POLL (UTestQueuedSegSensor, TestPolledSensors.h): nothing renders, and the test says when a frame
// has landed. Every sink but the file sink of .Outputs is a recording fake.
//
// MUTATION THIS MUST FAIL: the export reading Outputs, Config or the sink list live. All three were red on the
// RS commit before the change (the refactor commit 7e783241).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Segmentation.CaptureTimeSettings;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 SegW = 8;
    constexpr int32 SegH = 4;

    /** An absolute export folder under Saved/RealisticSensorsTests. */
    FString SegTestFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("SegCaptureTimeSettings") / Leaf);
    }

    /** A Manual segmentation sensor with instance output, listing Sinks, initialized, nothing captured yet. Its
     *  outputs are the class defaults: raw (class id), raw_colorized, raw_instance, PNG. bFakeSecondDraw: a fake
     *  second draw (LandInstance), for a world that draws twice. */
    UTestQueuedSegSensor* MakeSeg(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks, const FString& Folder,
                                  bool bFakeSecondDraw = false)
    {
        UTestQueuedSegSensor* Seg = NewObject<UTestQueuedSegSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = Sinks;
        Common.OutputPath = Folder;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = false;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->bFakeInstancePass = bFakeSecondDraw;
        Seg->ImageWidth = SegW;
        Seg->ImageHeight = SegH;
        Seg->bEnableVisualizationRT = false;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();   // protected on the segmentation sensor
        return Seg;
    }

    FSensorTimingInfo SegTiming(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
    }

    /** Land Frame, then capture Next: the capture's rendezvous gathers Frame, and the frame worker's flush delivers it
     *  (what the capture after Next would do). */
    void LandAndCapture(UTestQueuedSegSensor* Seg, int64 Frame, int64 Next)
    {
        Seg->Land(Frame);
        Seg->PerformCapture(SegTiming(Next));
        Seg->GetFramePipelineForTest().FlushFrameWorker();
    }

    /** Frame's LDR image record on Channel in Sink, or null. */
    const FSensorOutputRecord* FindSegImage(const FRecordingSink& Sink, const TCHAR* Channel, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Channel, Frame](const FSensorOutputRecord& R)
        {
            return R.FrameNumber == Frame && R.Channel == Channel && R.GetKind() == ESensorRecordKind::LdrImage;
        });
    }

    /** Frame's metadata record in Sink (a json text record), or null. */
    const FSensorOutputRecord* FindSegMetadata(const FRecordingSink& Sink, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Frame](const FSensorOutputRecord& R)
        {
            return R.FrameNumber == Frame && R.Extension == TEXT("json") && R.GetKind() == ESensorRecordKind::Text;
        });
    }

    /** The image records of Frame in Sink. */
    int32 CountSegImages(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            N += (R.FrameNumber == Frame && R.GetKind() == ESensorRecordKind::LdrImage) ? 1 : 0;
        }
        return N;
    }

    int32 CountSegFrame(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records) { N += R.FrameNumber == Frame ? 1 : 0; }
        return N;
    }

    /** A metadata record's output_files, parsed; bOk false when it does not parse or has none. */
    TSet<FString> SegOutputFiles(const FSensorOutputRecord& Metadata, bool& bOk)
    {
        TSet<FString> Files;
        TSharedPtr<FJsonObject> Root;
        const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
        bOk = FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Metadata.Payload->GetText()), Root) && Root.IsValid()
            && Root->TryGetArrayField(TEXT("output_files"), Array);
        if (bOk)
        {
            for (const TSharedPtr<FJsonValue>& V : *Array) { Files.Add(V->AsString()); }
        }
        return Files;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegCaptureTimeOutputsTest,
    "RealisticSensors.Segmentation.CaptureTimeSettings.Outputs", TestFlags)

bool FRSSegCaptureTimeOutputsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_capture_time_outputs"));
    const FString Folder = SegTestFolder(TEXT("Outputs"));
    IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true);
    // The file sink too: a frame's metadata lists the files the file sink took (output_files).
    UTestQueuedSegSensor* Seg = MakeSeg(Fx, { Fake.Name, FName(RS::FileSinkName) }, Folder);
    if (!TestTrue(TEXT("precondition: initialized under this RHI"), Seg->IsInitialized())
        || !TestEqual(TEXT("precondition: the class default outputs (raw, raw_colorized, raw_instance)"), Seg->Outputs.Num(), 3))
    {
        return false;
    }
    Seg->GetCommonSettings().bExportFrameMetadata = true;

    Seg->PerformCapture(SegTiming(0));
    TestNull(TEXT("frame 0 is in flight: nothing exported yet"), FindSegImage(*Fake, TEXT("raw"), 0));

    // Changed while frame 0 is in flight: the class output renamed and re-encoded, the colorized one off.
    Seg->Outputs[0].Subfolder = TEXT("raw_after");
    Seg->Outputs[0].Format = EImageExportFormat::BMP;
    Seg->Outputs[1].bEnabled = false;
    LandAndCapture(Seg, 0, 1);   // captures frame 1 with the new outputs, exports frame 0

    if (const FSensorOutputRecord* Zero = FindSegImage(*Fake, TEXT("raw"), 0);
        TestNotNull(TEXT("frame 0's class image goes under the channel it was captured with (raw)"), Zero))
    {
        TestTrue(TEXT("...as the PNG it was captured as"), Zero->ImageFormat == EImageExportFormat::PNG && Zero->Extension == TEXT("png"));
    }
    TestNotNull(TEXT("frame 0, captured with the colorized output on, has its colorized image"),
        FindSegImage(*Fake, TEXT("raw_colorized"), 0));
    TestNull(TEXT("frame 0 has nothing under the channel set since (raw_after)"), FindSegImage(*Fake, TEXT("raw_after"), 0));
    if (const FSensorOutputRecord* Meta = FindSegMetadata(*Fake, 0);
        TestNotNull(TEXT("frame 0's metadata was emitted"), Meta))
    {
        bool bOk = false;
        const TSet<FString> Listed = SegOutputFiles(*Meta, bOk);
        const TSet<FString> Want = { TEXT("raw/000000.png"), TEXT("raw_colorized/000000.png"), TEXT("raw_instance/000000.png") };
        TestTrue(FString::Printf(TEXT("frame 0's metadata lists the files of its capture-time outputs (got: %s)"),
            *FString::Join(Listed.Array(), TEXT(", "))),
            bOk && Listed.Num() == Want.Num() && Listed.Difference(Want).Num() == 0);
    }

    LandAndCapture(Seg, 1, 2);
    if (const FSensorOutputRecord* One = FindSegImage(*Fake, TEXT("raw_after"), 1);
        TestNotNull(TEXT("frame 1, captured after the change, goes under raw_after"), One))
    {
        TestTrue(TEXT("...as a BMP"), One->ImageFormat == EImageExportFormat::BMP && One->Extension == TEXT("bmp"));
    }
    TestNull(TEXT("frame 1 has no colorized image"), FindSegImage(*Fake, TEXT("raw_colorized"), 1));
    TestNull(TEXT("frame 1 has nothing under raw"), FindSegImage(*Fake, TEXT("raw"), 1));

    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    TestTrue(TEXT("the export queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
    IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegCaptureTimeInstanceConfigTest,
    "RealisticSensors.Segmentation.CaptureTimeSettings.InstanceConfig", TestFlags)

bool FRSSegCaptureTimeInstanceConfigTest::RunTest(const FString& Parameters)
{
    // Part 1, a world drawn once: the switch written between a frame's capture and its export applies from the next
    // capture, and each frame is exported by its own capture's copy.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_capture_time_instance"));
        UTestQueuedSegSensor* Seg = MakeSeg(Fx, { Fake.Name }, SegTestFolder(TEXT("InstanceConfig")));
        if (!TestTrue(TEXT("precondition: initialized under this RHI"), Seg->IsInitialized())) { return false; }

        Seg->PerformCapture(SegTiming(0));            // frame 0: instance output on, one draw
        Seg->Config.bEnableInstanceOutput = false;   // written before frame 0's export
        LandAndCapture(Seg, 0, 1);                   // frame 1 captured off; frame 0 exported
        TestNotNull(TEXT("frame 0, captured with instance output on, has its instance image although it was switched off since"),
            FindSegImage(*Fake, TEXT("raw_instance"), 0));
        TestNotNull(TEXT("...and its class image"), FindSegImage(*Fake, TEXT("raw"), 0));
        TestFalse(TEXT("the switch stands"), Seg->Config.bEnableInstanceOutput);

        LandAndCapture(Seg, 1, 2);   // exports frame 1
        TestNotNull(TEXT("frame 1 itself was exported"), FindSegImage(*Fake, TEXT("raw"), 1));
        TestNull(TEXT("frame 1, captured off, has no instance image"), FindSegImage(*Fake, TEXT("raw_instance"), 1));
        static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    }

    // Part 2, a world that draws twice: on -> instances off -> on applies from the frame captured after each change,
    // and each frame is exported by its own capture's copy.
    RealisticSensorsTests::FControllerFixture Fx;
    if (USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>())
    {
        WS->bStartInstancesInTwoDraws = true;   // the world draws twice from its numbering's start (RS ADR-0052)
    }
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_capture_time_instance_twice"));
    UTestQueuedSegSensor* Seg = MakeSeg(Fx, { Fake.Name }, SegTestFolder(TEXT("InstanceConfigTwice")), /*bFakeSecondDraw*/ true);
    if (!TestTrue(TEXT("precondition: initialized, two draws"), Seg->IsInitialized())) { return false; }
    auto LandBothAndCapture = [Seg](int64 Frame, int64 Next)
    {
        Seg->LandInstance(Frame);
        LandAndCapture(Seg, Frame, Next);
    };

    Seg->PerformCapture(SegTiming(0));
    LandBothAndCapture(0, 1);   // frame 1 captured on; frame 0 exported
    TestNotNull(TEXT("frame 0, drawn twice, has its instance image (no warm-up)"), FindSegImage(*Fake, TEXT("raw_instance"), 0));
    Seg->Config.bEnableInstanceOutput = false;
    LandBothAndCapture(1, 2);   // frame 2 captured off; frame 1 exported
    TestNotNull(TEXT("frame 1, captured on, has its instance image although instances were switched off since"),
        FindSegImage(*Fake, TEXT("raw_instance"), 1));
    TestFalse(TEXT("the switch stands"), Seg->Config.bEnableInstanceOutput);
    Seg->Config.bEnableInstanceOutput = true;
    LandBothAndCapture(2, 3);   // frame 3 captured on; frame 2 exported
    TestNotNull(TEXT("frame 2 itself was exported"), FindSegImage(*Fake, TEXT("raw"), 2));
    TestNull(TEXT("frame 2, captured off, has no instance image although instances were switched on since (its pass landed)"),
        FindSegImage(*Fake, TEXT("raw_instance"), 2));
    LandBothAndCapture(3, 4);
    TestNotNull(TEXT("frame 3, captured on again, has its instance image"), FindSegImage(*Fake, TEXT("raw_instance"), 3));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegCaptureTimeDetachedTailTest,
    "RealisticSensors.Segmentation.CaptureTimeSettings.DetachedTail", TestFlags)

bool FRSSegCaptureTimeDetachedTailTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> SinkA(TEXT("rs_test_seg_capture_time_world_a"));
    TScopedSink<FRecordingSink> SinkB(TEXT("rs_test_seg_capture_time_own_b"));
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: the test world has a world subsystem"), WS)) { return false; }
    WS->Sinks = { SinkA.Name };

    const FString P1 = SegTestFolder(TEXT("FolderAtCapture"));
    const FString P2 = SegTestFolder(TEXT("FolderAfter"));
    UTestQueuedSegSensor* Seg = MakeSeg(Fx, { SinkB.Name }, P1);   // Manual while it registers and initializes
    if (!TestTrue(TEXT("precondition: initialized under this RHI"), Seg->IsInitialized())) { return false; }
    Seg->GetCommonSettings().bExportFrameMetadata = true;   // four records a frame: three images and the metadata

    // A World sensor (a direct write: no registration, no session) resolves the world's list.
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->PerformCapture(SegTiming(0));

    // Detached while frame 0 is in flight: the mode written to Manual (its own list [B] from now on), and a new
    // folder (a direct write, which resets no readback).
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Seg->GetCommonSettings().OutputPath = P2;
    LandAndCapture(Seg, 0, 1);

    TestEqual(TEXT("frame 0's three images went to the list it was captured under (the world's, A)"), CountSegImages(*SinkA, 0), 3);
    TestNotNull(TEXT("...and its metadata"), FindSegMetadata(*SinkA, 0));
    TestEqual(TEXT("none of frame 0's records went to the sensor's own list (B)"), CountSegFrame(*SinkB, 0), 0);
    for (const FSensorOutputRecord& R : SinkA->Records)
    {
        if (R.FrameNumber == 0)
        {
            TestEqual(FString::Printf(TEXT("frame 0's '%s' record is stamped with the folder it was captured under"), *R.Channel),
                R.ExportBasePath, P1);
        }
    }

    LandAndCapture(Seg, 1, 2);
    TestEqual(TEXT("frame 1, captured after the detach, goes wholly to B"), CountSegFrame(*SinkB, 1), 4);
    TestEqual(TEXT("...and nothing of it to A"), CountSegFrame(*SinkA, 1), 0);

    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
