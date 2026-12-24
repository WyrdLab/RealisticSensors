// The one frame pipeline every sensor owns (FSensorFramePipeline, RS ADR-0049), held on a sensor that is NOT a camera
// sensor: a frame is copied at its capture, gathered on the game thread, computed on the frame worker and delivered at
// the sensor's next capture, or wherever the pipeline is flushed.
//
// PURPOSE
// The pipeline was a part of the camera base; a sensor of any base owns one now. These checks hold what it promises to
// its owner, whatever the owner is. The camera sensors run the same checks through their own code
// (DepthFlowOnWorkerTests.cpp, ThermalOnWorkerTests.cpp), which would not show a promise the camera base keeps in the
// pipeline's place.
//
//   RealisticSensors.FramePipeline.DeliveredInOrder
//       Frame 0's computing is held: nothing is emitted while it is, nor when the frames have finished; the next
//       capture delivers 0, 1, 2 in order, each with its records in the order of its outputs and its metadata last.
//   RealisticSensors.FramePipeline.SynchronousDeliversInside
//       A synchronous capture's frame is emitted before PerformCapture returns, and nothing is left in the worker.
//   RealisticSensors.FramePipeline.SessionEndDeliversEverything
//       A controller session: one frame in the worker and two in the readback queue when it stops. All three are emitted
//       before the session-end sensor_config.json, whose session_stats count them and hold the worker's counters.
//   RealisticSensors.FramePipeline.FullWorkerLosesNothing
//       Eight frames fill the worker; the ninth gather waits. All ten are emitted, in order; one wait counted.
//   RealisticSensors.FramePipeline.DropReleasesTheCopy
//       Under the session policy "drop" with the worker full: the frame is dropped whole and counted, and neither the
//       pipeline's capture-time copy of it nor the sensor's own is left behind.
//   RealisticSensors.FramePipeline.NoCopyIsLost
//       A frame whose capture-time copy the PIPELINE does not hold is refused with an Error: not exported, unaccounted.
//   RealisticSensors.FramePipeline.HandedOverWithoutAQueue
//       A sensor that lists no readback queue and hands its computings over itself (a LiDAR's case): the same delivery
//       and order, with its capture's value; a synchronous one delivered inside; the last one by the session's end; the
//       account whole.
//
// The seams are FTestQueuedCapture's (TestPolledSensors.h); the shared checks are TestOnWorkerChecks.h's.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.FramePipeline;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestOnWorkerChecks.h"
#include "../TestPipelineSensor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace FramePipelineTests
{
    using namespace OnWorkerChecks;

    struct FPipelineKit
    {
        using FSensor = UTestPipelineSensor;
        static const TCHAR* Name() { return TEXT("Pipeline"); }
        static const TCHAR* NoCopyError() { return TEXT("frame 1 has no capture-time settings; not exported"); }

        static void Configure(FSensor& S)
        {
            S.Outputs = { FImageOutputConfig(true, TEXT("first"), EImageExportFormat::PNG),
                          FImageOutputConfig(true, TEXT("second"), EImageExportFormat::PNG) };
            S.Queued.LandedRaster = FIntPoint(W, H);   // no camera says it
            S.Queued.PixelAt = [](int64, int32) { return FLinearColor::Black; };
        }
    };

    bool HandedOverWithoutAQueue(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_pipeline_no_queue"));
        UTestPipelineSensor* S = NewObject<UTestPipelineSensor>(Fx.HostActor);
        S->bHandsOverItself = true;
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().Sinks = { Fake.Name };
        S->GetCommonSettings().OutputPath = Folder(FPipelineKit::Name(), TEXT("NoQueue"));
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().MetadataSubfolder = TEXT("metadata");
        FPipelineKit::Configure(*S);
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        S->InitializeSensor();
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };

        S->Queued.HoldFrame = 0;
        for (int64 Frame = 0; Frame < 3; ++Frame)
        {
            S->Value = static_cast<uint8>(10 + Frame);
            S->PerformCapture(Timing(Frame));   // gathered and handed over inside its own capture
        }
        Test.TestEqual(TEXT("precondition: three computings handed over"), S->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 3);
        Test.TestTrue(TEXT("the pipeline says it holds undelivered frames"), S->GetFramePipelineForTest().HoldsUndeliveredFrame());
        Test.TestEqual(TEXT("nothing is emitted while frame 0 is held"), Fake->Records.Num(), 0);
        S->Queued.HoldRelease->Open();
        if (!Test.TestTrue(TEXT("the frames finished computing"), WaitComputed(*S))) { return false; }
        Test.TestEqual(TEXT("finished frames wait for the next capture"), Fake->Records.Num(), 0);

        S->Value = 13;
        S->PerformCapture(Timing(3));
        Test.TestEqual(TEXT("the next capture delivers them in order, whole"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2 }));
        S->Value = 14;
        S->PerformCapture(Timing(4, /*bSynchronous*/ true));
        Test.TestEqual(TEXT("a synchronous capture delivers its own frame inside, after frame 3"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2, 3, 4 }));
        S->Value = 15;
        S->PerformCapture(Timing(5));
        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("the session's end delivers the last one"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2, 3, 4, 5 }));
        for (int64 Frame = 0; Frame < 6; ++Frame)
        {
            Test.TestEqual(FString::Printf(TEXT("frame %lld holds the value of its capture"), Frame),
                int32(LdrPixel(*Fake, Frame, TEXT("first")).R), int32(10 + Frame));
        }
        Test.TestFalse(TEXT("nothing is held any more"), S->GetFramePipelineForTest().HoldsUndeliveredFrame());
        const FReadbackRendezvous::FStats& Stats = S->GetRendezvous().GetStats();
        Test.TestEqual(TEXT("six captured"), Stats.FramesCaptured, int64(6));
        Test.TestEqual(TEXT("six exported"), Stats.FramesExported, int64(6));
        Test.TestEqual(TEXT("none unaccounted"), S->GetRendezvous().FramesUnaccounted(), int64(0));
        return true;
    }
}

// ----------------------------------------------------------------------------

#define RS_PIPELINE_TEST(Leaf, Run) \
    IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFramePipeline##Leaf##Test, "RealisticSensors.FramePipeline." #Leaf, FramePipelineTests::TestFlags) \
    bool FRSFramePipeline##Leaf##Test::RunTest(const FString& Parameters) { return FramePipelineTests::Run(*this); }

RS_PIPELINE_TEST(DeliveredInOrder, DeliveredInOrder<FramePipelineTests::FPipelineKit>)
RS_PIPELINE_TEST(SynchronousDeliversInside, SynchronousDeliversInside<FramePipelineTests::FPipelineKit>)
RS_PIPELINE_TEST(SessionEndDeliversEverything, SessionEndDeliversEverything<FramePipelineTests::FPipelineKit>)
RS_PIPELINE_TEST(FullWorkerLosesNothing, FullWorkerLosesNothing<FramePipelineTests::FPipelineKit>)
RS_PIPELINE_TEST(DropReleasesTheCopy, DropReleasesTheCopy<FramePipelineTests::FPipelineKit>)
RS_PIPELINE_TEST(NoCopyIsLost, NoCopyIsLost<FramePipelineTests::FPipelineKit>)
RS_PIPELINE_TEST(HandedOverWithoutAQueue, HandedOverWithoutAQueue)

#undef RS_PIPELINE_TEST

#endif // WITH_DEV_AUTOMATION_TESTS
