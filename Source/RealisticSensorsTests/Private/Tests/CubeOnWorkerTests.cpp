// The cube sensor's frames go through the pipeline every sensor shares (FSensorFramePipeline, RS ADR-0049): its six faces
// are polled on the game thread, their images made on the frame worker, and the frame delivered at the start of the
// sensor's next capture, or wherever the worker is flushed. The cube is a USensorBase, not a camera sensor.
//
// PURPOSE
// One frame is six faces or nothing, and moving the images off the game thread must change nothing but WHEN a frame's
// records reach the sinks. The checks every sensor on the pipeline passes are TestOnWorkerChecks.h's
// (DepthFlowOnWorkerTests.cpp says what each pins): RealisticSensors.CubeSensor.OnWorker.DeliveredInOrder,
// .SynchronousDeliversInside, .SessionEndDeliversEverything, .FullWorkerLosesNothing, .DropReleasesTheCopy, .NoCopyIsLost.
// The cube's own:
//
//   RealisticSensors.CubeSensor.OnWorker.OneFaceMissingLosesTheFrame
//       A decided frame whose fourth face does not poll: a Warning, no face of it and no metadata emitted, and it counts
//       as lost (refused, unaccounted), not as exported. The same for a frame of which one face landed short of bytes.
//       A frame of which one face's copy failed: dropped whole.
//   RealisticSensors.CubeSensor.OnWorker.SettingsAreTheCaptures
//       One frame in the worker and one in readback; then FaceResolution, Outputs, the sink list and the metadata folder
//       change: both frames go out as they were captured, the next one with the new settings. A face's raster is the one
//       its pixels landed at, never FaceResolution now.
//   RealisticSensors.CubeSensor.OnWorker.FlushPointsDeliver
//       One frame in the worker and one in readback at a counter set, a path change, a session start and a shutdown: the
//       first is delivered there, under the folder it was captured for; the second's copies are dropped with its
//       readbacks (a session start keeps them, as a camera sensor's does).
//
// The seams are FTestQueuedFaces' (TestPolledSensors.h): under -nullrhi nothing renders and nothing lands.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CubeSensor;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestOnWorkerChecks.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace CubeOnWorker
{
    using namespace OnWorkerChecks;

    constexpr int32 Side = 8;

    struct FCubeKit
    {
        using FSensor = UTestQueuedCubeSensor;
        static const TCHAR* Name() { return TEXT("Cube"); }
        static const TCHAR* NoCopyError() { return TEXT("frame 1 has no capture-time Outputs; not exported"); }

        static void Configure(FSensor& S)
        {
            S.FaceResolution = Side;
            S.Queued.LandedSide = Side;
            S.Outputs = FImageOutputConfig(true, TEXT("cube"), EImageExportFormat::PNG);
        }
    };

    /** The six channels of Subfolder, in the order the faces are written. */
    TArray<FString> Channels(const TCHAR* Subfolder)
    {
        TArray<FString> Out;
        for (const TCHAR* Face : { TEXT("PosX"), TEXT("NegX"), TEXT("PosY"), TEXT("NegY"), TEXT("PosZ"), TEXT("NegZ") })
        {
            Out.Add(FString::Printf(TEXT("%s_%s"), Subfolder, Face));
        }
        return Out;
    }

    bool OneFaceMissingLosesTheFrame(FAutomationTestBase& Test)
    {
        Test.AddExpectedMessagePlain(TEXT("face 3 did not poll decided frame 1"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        Test.AddExpectedMessagePlain(TEXT("face 2 of frame 4 landed 128 bytes, expected 256"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        Test.AddExpectedMessagePlain(TEXT("face 2 did not poll decided frame 4"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        Test.AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_cube_face_missing"));
        UTestQueuedCubeSensor* S = Make<FCubeKit>(Fx, { Fake.Name }, TEXT("FaceMissing"));
        if (!Ready(Test, *S)) { return false; }
        S->Queued.DoesNotPoll = { TPair<int32, int64>(3, 1) };
        S->Queued.LandsShort = { TPair<int32, int64>(2, 4) };
        for (int64 Frame = 0; Frame < 5; ++Frame) { S->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 5; ++Frame) { S->Queued.Land(Frame); }
        S->Queued.FailFace(5, 2);   // frame 2: the sixth face's copy failed
        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("frames 0 and 3 are written whole, nothing of frames 1, 2 and 4"), FrameRecords(*Fake), WholeFrames(*S, { 0, 3 }));
        const FReadbackRendezvous::FStats& Stats = S->GetRendezvous().GetStats();
        Test.TestEqual(TEXT("two exported"), Stats.FramesExported, int64(2));
        Test.TestEqual(TEXT("...and delivered, as Blueprint counts them"), int64(S->FramesExported), int64(2));
        Test.TestEqual(TEXT("frames 1 and 4 are refused at their export"), Stats.FramesRefusedAtExport, int64(2));
        Test.TestEqual(TEXT("...and unaccounted"), S->GetRendezvous().FramesUnaccounted(), int64(2));
        Test.TestEqual(TEXT("frame 2 is dropped as incomplete"), Stats.FramesDroppedIncomplete, int64(1));
        return true;
    }

    bool SettingsAreTheCaptures(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Before(TEXT("rs_test_cube_settings_before"));
        TScopedSink<FRecordingSink> After(TEXT("rs_test_cube_settings_after"));
        UTestQueuedCubeSensor* S = Make<FCubeKit>(Fx, { Before.Name }, TEXT("Settings"));
        if (!Ready(Test, *S)) { return false; }
        S->Outputs = FImageOutputConfig(true, TEXT("cube"), EImageExportFormat::JPG, 83);
        ChangeWhileInFlight(*S, [&After](UTestQueuedCubeSensor& C)
        {
            C.FaceResolution = 2 * Side;   // written directly: the targets and the queues stay as they are
            C.Outputs = FImageOutputConfig(true, TEXT("other"), EImageExportFormat::BMP);
            C.GetCommonSettings().Sinks = { After.Name };
            C.GetCommonSettings().MetadataSubfolder = TEXT("metadata_after");
        });
        FString Old;
        for (const int64 Frame : { 0, 1 })
        {
            for (const FString& Channel : Channels(TEXT("cube"))) { Old += FString::Printf(TEXT("%lld:%s "), Frame, *Channel); }
            Old += FString::Printf(TEXT("%lld:metadata "), Frame);
        }
        Test.TestEqual(TEXT("frames 0 and 1 went to the sink and folders of their capture"), FrameRecords(*Before), Old.TrimEnd());
        FString New;
        for (const FString& Channel : Channels(TEXT("other"))) { New += FString::Printf(TEXT("2:%s "), *Channel); }
        Test.TestEqual(TEXT("frame 2 to the new ones"), FrameRecords(*After), New + TEXT("2:metadata_after"));

        auto CheckFaces = [&Test](const FRecordingSink& Sink, int64 Frame, const TCHAR* Subfolder, const TCHAR* Extension,
            EImageExportFormat Format, int32 Quality)
        {
            const TArray<FString> Names = Channels(Subfolder);
            for (int32 Face = 0; Face < Names.Num(); ++Face)
            {
                const FSensorOutputRecord* R = Find(Sink, Frame, *Names[Face]);
                const FString What = FString::Printf(TEXT("frame %lld %s"), Frame, *Names[Face]);
                if (!Test.TestNotNull(What, R)) { continue; }
                Test.TestTrue(What + TEXT(": the format of its capture"), R->Extension == Extension && R->ImageFormat == Format && R->Quality == Quality);
                Test.TestTrue(What + TEXT(": the raster its pixels landed at"), R->Width == Side && R->Height == Side && R->Payload->Num() == Side * Side);
                Test.TestTrue(What + TEXT(": its own face's and frame's pixels"), LdrPixel(Sink, Frame, *Names[Face]) == UTestQueuedCubeSensor::PixelOf(Face, Frame));
                Test.TestFalse(What + TEXT(": no camera"), R->CameraIntrinsics.IsSet());
            }
        };
        CheckFaces(*Before, 0, TEXT("cube"), TEXT("jpg"), EImageExportFormat::JPG, 83);
        CheckFaces(*Before, 1, TEXT("cube"), TEXT("jpg"), EImageExportFormat::JPG, 83);
        CheckFaces(*After, 2, TEXT("other"), TEXT("bmp"), EImageExportFormat::BMP, 90);
        return true;
    }

    bool FlushPointsDeliver(FAutomationTestBase& Test)
    {
        struct FPoint { const TCHAR* Name; bool bDropsReadbacks; TFunction<void(UTestQueuedCubeSensor&)> Run; };
        const FPoint Points[] = {
            { TEXT("SetFrameCounter"), true, [](UTestQueuedCubeSensor& S) { static_cast<ISensorInterface&>(S).SetFrameCounter(0); } },
            { TEXT("PathChange"), true, [](UTestQueuedCubeSensor& S)
                {
                    S.GetCommonSettings().OutputPath = Folder(FCubeKit::Name(), TEXT("NewPath"));
                    static_cast<ISensorInterface&>(S).OnExportPathChanged();
                } },
            { TEXT("SessionStart"), false, [](UTestQueuedCubeSensor& S) { static_cast<ISensorInterface&>(S).OnRecordingSessionStarted(); } },
            { TEXT("Shutdown"), true, [](UTestQueuedCubeSensor& S) { static_cast<ISensorInterface&>(S).ShutdownSensor(); } },
        };
        for (const FPoint& Point : Points)
        {
            FControllerFixture Fx;
            TScopedSink<FRecordingSink> Fake(TEXT("rs_test_cube_flush_points"));
            UTestQueuedCubeSensor* S = Make<FCubeKit>(Fx, { Fake.Name }, Point.Name);
            if (!Ready(Test, *S)) { return false; }
            S->PerformCapture(Timing(0));
            S->Queued.Land(0);
            S->PerformCapture(Timing(1));   // gathers frame 0; frame 1 is in readback
            const FString What(Point.Name);
            Test.TestEqual(What + TEXT(": precondition: nothing delivered yet"), Fake->Records.Num(), 0);
            Test.TestTrue(What + TEXT(": precondition: frame 1's copies are held"), S->GetFramePipelineForTest().HoldsFrameSettingsForTest(1) && S->HoldsOwnCopy(1));

            Point.Run(*S);
            Test.TestEqual(What + TEXT(": the frame in the worker was delivered, whole"), FrameRecords(*Fake), WholeFrames(*S, { 0 }));
            for (const FSensorOutputRecord& R : Fake->Records)
            {
                if (R.HasFrame())
                {
                    Test.TestEqual(What + TEXT(": under the folder it was captured for"), R.ExportBasePath, Folder(FCubeKit::Name(), Point.Name));
                }
            }
            Test.TestEqual(What + TEXT(": frame 1's copies"),
                S->GetFramePipelineForTest().HoldsFrameSettingsForTest(1) || S->HoldsOwnCopy(1), !Point.bDropsReadbacks);
        }
        return true;
    }
}

// ----------------------------------------------------------------------------

#define RS_CUBE_TEST(Leaf, Run) \
    IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCubeOnWorker##Leaf##Test, "RealisticSensors.CubeSensor.OnWorker." #Leaf, CubeOnWorker::TestFlags) \
    bool FRSCubeOnWorker##Leaf##Test::RunTest(const FString& Parameters) { return CubeOnWorker::Run(*this); }

RS_CUBE_TEST(DeliveredInOrder, DeliveredInOrder<CubeOnWorker::FCubeKit>)
RS_CUBE_TEST(SynchronousDeliversInside, SynchronousDeliversInside<CubeOnWorker::FCubeKit>)
RS_CUBE_TEST(SessionEndDeliversEverything, SessionEndDeliversEverything<CubeOnWorker::FCubeKit>)
RS_CUBE_TEST(FullWorkerLosesNothing, FullWorkerLosesNothing<CubeOnWorker::FCubeKit>)
RS_CUBE_TEST(DropReleasesTheCopy, DropReleasesTheCopy<CubeOnWorker::FCubeKit>)
RS_CUBE_TEST(NoCopyIsLost, NoCopyIsLost<CubeOnWorker::FCubeKit>)
RS_CUBE_TEST(OneFaceMissingLosesTheFrame, OneFaceMissingLosesTheFrame)
RS_CUBE_TEST(SettingsAreTheCaptures, SettingsAreTheCaptures)
RS_CUBE_TEST(FlushPointsDeliver, FlushPointsDeliver)

#undef RS_CUBE_TEST

#endif // WITH_DEV_AUTOMATION_TESTS
