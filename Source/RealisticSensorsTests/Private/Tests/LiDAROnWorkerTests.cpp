// The LiDAR's frames go through the pipeline every sensor shares (FSensorFramePipeline, RS ADR-0049): the rays are cast
// inside the capture, the contents of its point files built on the frame worker, and the frame delivered at the start of
// the sensor's next capture, or wherever the worker is flushed. The LiDAR is a USensorBase with no readback queue: its
// capture hands the frame over itself, so TestOnWorkerChecks.h's checks, which land readbacks, do not fit it as they are.
//
// PURPOSE
// Building the files off the game thread must change nothing but WHEN a frame's records reach the sinks.
//
//   RealisticSensors.LiDAR.OnWorker.DeliveredInOrder
//       Three captures, the first held in the worker: nothing is emitted until the capture after it is let go, then all
//       three whole, each output in the order of Outputs, metadata last. LastPointCount is the last capture's at once.
//   RealisticSensors.LiDAR.OnWorker.SynchronousDeliversInside
//       A synchronous capture delivers its frame, and the one before it, before it returns.
//   RealisticSensors.LiDAR.OnWorker.SessionEndDeliversEverything
//       A controller's session: the frames still in the worker at its stop are emitted before the final config.
//   RealisticSensors.LiDAR.OnWorker.FullWorkerLosesNothing
//       A capture that finds the worker full waits for the oldest frame (counted), and every frame is written.
//   RealisticSensors.LiDAR.OnWorker.DropLeavesTheOtherFramesAsTheyWere
//       Under "drop" the frames a full worker has no room for are not written and are counted; every other frame of the
//       session is, to the byte, the one a session without a drop writes: the scan, the noise and the instance ids went
//       on over the dropped frames, one of which was the only one to see a box.
//   RealisticSensors.LiDAR.OnWorker.SynchronousIsNeverDropped
//       Under "drop", a synchronous capture that finds the worker full waits, and its frame is written.
//   RealisticSensors.LiDAR.OnWorker.SettingsChangedInFlightDoNotReachTheFrame
//       Outputs, sinks, metadata folder, scan settings and the sensor's place change while two frames are in the worker:
//       both go out as they were captured, the next one with the new settings.
//   RealisticSensors.LiDAR.OnWorker.MetadataSweepIsTheCaptures
//       Frames delivered after the sweep moved on: each one's sweep number, sweep_complete, start angle and accumulated
//       time are its capture's. Rotating and NonRepetitive.
//   RealisticSensors.LiDAR.OnWorker.ZeroPointFrameIsWritten
//       A frame with no point: an empty .bin and .label, a CSV that is its header, and the metadata, which lists them.
//       Two outputs of one type are two records.
//   RealisticSensors.LiDAR.OnWorker.SaturationSaidOncePerSession
//       Instance ids too large for the .label: one Warning a session, and the frames still in the worker at a session's
//       start are the earlier session's.
//   RealisticSensors.LiDAR.OnWorker.AccountAddsUp
//       One refused frame and two dropped ones among twelve: every capture is in exactly one count, in the pipeline and
//       in the final session_stats, and every one returned true.
//   RealisticSensors.LiDAR.OnWorker.SessionStatsHoldTheTenKeys
//       session_stats is the seven keys of a sensor without readback queues, in their order, then the frame worker's three.
//   RealisticSensors.LiDAR.OnWorker.FlushPointsDeliver
//       A frame in the worker at a counter set, a path change, a session start, a second init and a shutdown is delivered
//       there, under the folder it was captured for.
//
// The seams are UTestLiDARSensor's (TestLiDARSensor.h).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.LiDAR.OnWorker;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestLiDARSensor.h"
#include "../TestOnWorkerChecks.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "HAL/FileManager.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace LiDAROnWorker
{
    using namespace OnWorkerChecks;
    using RealisticSensorsTests::FBoxScene;

    struct FLiDARKit
    {
        using FSensor = UTestLiDARSensor;
        static const TCHAR* Name() { return TEXT("LiDAR"); }

        /** A quarter turn a frame of Timing's 0.1 s, 1600 rays each. */
        static void Configure(FSensor& S)
        {
            S.Outputs = {
                FLiDAROutputConfig(true, TEXT("raw"), ELiDAROutputType::PointCloudCSV),
                FLiDAROutputConfig(true, TEXT("points_bin"), ELiDAROutputType::PointCloudBin),
                FLiDAROutputConfig(true, TEXT("raw_labeled"), ELiDAROutputType::SemanticLabels),
            };
            S.bShowScanPreview = false;
            S.ScanConfig.ScanMode = EScanMode::Rotating;
            S.ScanConfig.Channels = 8;
            S.ScanConfig.UpperFOV = 10.0f;
            S.ScanConfig.LowerFOV = -10.0f;
            S.ScanConfig.HorizontalFOV = 360.0f;
            S.ScanConfig.RotationFrequency = 2.5f;
            S.ScanConfig.PointsPerSecond = 16000;
        }
    };

    int32 NumInFlight(const UTestLiDARSensor& S) { return S.GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(); }

    /** Captures frames First to Last, asynchronous. @return Whether every capture returned true. */
    bool CaptureFrames(UTestLiDARSensor& S, int64 First, int64 Last)
    {
        bool bAll = true;
        for (int64 Frame = First; Frame <= Last; ++Frame) { bAll &= S.PerformCapture(Timing(Frame)); }
        return bAll;
    }

    /** The `lidar` object of Frame's metadata; null when there is none. */
    TSharedPtr<FJsonObject> LidarOf(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel = TEXT("metadata"))
    {
        const FSensorOutputRecord* R = Find(Sink, Frame, Channel);
        const TSharedPtr<FJsonObject> Root = R ? ParseJson(*R) : nullptr;
        const TSharedPtr<FJsonObject>* Out = nullptr;
        return Root.IsValid() && Root->TryGetObjectField(TEXT("lidar"), Out) ? *Out : nullptr;
    }

    /** The session_stats of the last sensor_config Sink recorded; null when there is none. */
    TSharedPtr<FJsonObject> LastStats(const FRecordingSink& Sink)
    {
        const int32 Last = Sink.Records.FindLastByPredicate(
            [](const FSensorOutputRecord& R) { return !R.HasFrame() && R.FileStem == TEXT("sensor_config"); });
        const TSharedPtr<FJsonObject> Root = Last != INDEX_NONE ? ParseJson(Sink.Records[Last]) : nullptr;
        const TSharedPtr<FJsonObject>* Out = nullptr;
        return Root.IsValid() && Root->TryGetObjectField(TEXT("session_stats"), Out) ? *Out : nullptr;
    }

    bool DeliveredInOrder(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        FBoxScene Scene(Fx.World);
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_order"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, TEXT("Order"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->HoldRelease->Open(); };

        S->HoldFrame = 0;
        CaptureFrames(*S, 0, 2);
        if (!Test.TestTrue(TEXT("frame 0's computing is held, on the worker"), S->HoldStarted->Wait(SafetySeconds))) { return false; }
        Test.TestEqual(TEXT("nothing is emitted while frame 0 is held"), Fake->Records.Num(), 0);
        Test.TestEqual(TEXT("three frames are in the worker"), NumInFlight(*S), 3);
        Test.TestTrue(TEXT("...so the sensor holds frames not yet delivered"), S->GetFramePipelineForTest().HoldsUndeliveredFrame());
        Test.TestTrue(TEXT("LastPointCount is the last capture's, delivered or not"),
            S->LastPointCount > 0 && S->LastPointCount == S->HandedOver.Num());

        S->HoldRelease->Open();
        if (!Test.TestTrue(TEXT("the frames finished computing"), WaitComputed(*S))) { return false; }
        Test.TestEqual(TEXT("finished frames wait for the next capture"), Fake->Records.Num(), 0);
        Test.TestEqual(TEXT("...and are not counted as exported to Blueprint before it"), S->FramesExported, int64(0));
        CaptureFrames(*S, 3, 3);
        Test.TestEqual(TEXT("the next capture delivers them in order, each output in the order of Outputs, metadata last"),
            FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2 }));
        Test.TestEqual(TEXT("FramesExported counts the three deliveries"), S->FramesExported, int64(3));
        S->GetFramePipelineForTest().FlushFrameWorker();
        Test.TestFalse(TEXT("after a flush the sensor holds none"), S->GetFramePipelineForTest().HoldsUndeliveredFrame());
        return true;
    }

    bool SynchronousDeliversInside(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_sync"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, TEXT("Synchronous"));
        if (!Ready(Test, *S)) { return false; }
        CaptureFrames(*S, 0, 0);
        Test.TestEqual(TEXT("precondition: the asynchronous frame is not out"), Fake->Records.Num(), 0);
        S->PerformCapture(Timing(1, /*bSynchronous*/ true));
        Test.TestEqual(TEXT("the synchronous frame is out, whole and after the one before it, when the capture returns"),
            FrameRecords(*Fake), WholeFrames(*S, { 0, 1 }));
        Test.TestEqual(TEXT("nothing is left in the worker"), NumInFlight(*S), 0);
        return true;
    }

    bool SessionEndDeliversEverything(FAutomationTestBase& Test)
    {
        // The controller's three captures are made at one world time: frames 1 and 2 have no interval, said once.
        Test.AddExpectedMessagePlain(TEXT("has no points: no world time passed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_session_end"));
        Fx.Controller->Sinks = { Fake.Name };
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, {}, TEXT("SessionEnd"), ESensorControlMode::Group);
        ON_SCOPE_EXIT { S->HoldRelease->Open(); };
        S->GetCommonSettings().bExportConfigMetadata = true;   // the session-end config, with its session_stats
        S->HoldFrame = 0;
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        Fx.Controller->StartCapturing();
        if (!Ready(Test, *S) || !Test.TestEqual(TEXT("precondition: one session started"), Fake->Started.Num(), 1)) { return false; }
        const uint64 SessionKey = Fake->Started[0].SessionKey;

        for (int32 i = 0; i < 3; ++i) { Fx.Controller->CaptureNow(); }
        Test.TestEqual(TEXT("precondition: no frame record yet, frame 0 is held"), FrameRecords(*Fake), FString());
        S->HoldRelease->Open();
        Fx.Controller->StopCapturing();

        Test.TestEqual(TEXT("all three frames were emitted whole, in order"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2 }));
        int32 LastFrameRecord = INDEX_NONE;
        int32 LastConfig = INDEX_NONE;
        for (int32 i = 0; i < Fake->Records.Num(); ++i)
        {
            const FSensorOutputRecord& R = Fake->Records[i];
            if (R.HasFrame())
            {
                LastFrameRecord = i;
                Test.TestTrue(FString::Printf(TEXT("%s carries the session's key"), *R.GetRelativeFilePath()),
                    SessionKey != 0 && R.SessionKey == SessionKey);
            }
            else if (R.FileStem == TEXT("sensor_config")) { LastConfig = i; }
        }
        Test.TestTrue(TEXT("every frame record came before the session-end sensor_config.json"), LastConfig > LastFrameRecord);
        const TSharedPtr<FJsonObject> Stats = LastStats(*Fake);
        Test.TestEqual(TEXT("session_stats frames_exported"), NumberOr(Stats, TEXT("frames_exported")), 3.0);
        Test.TestEqual(TEXT("session_stats frames_unaccounted"), NumberOr(Stats, TEXT("frames_unaccounted")), 0.0);
        static_cast<ISensorInterface*>(S)->ShutdownSensor();
        return true;
    }

    /** Lets S's held frame go from a helper thread, once the game thread is seen waiting for the worker or after
     *  SafetySeconds, so a broken run fails instead of hanging. @return Whether the wait was seen. */
    TFuture<bool> OpenOnceTheGameThreadWaits(const UTestLiDARSensor& S)
    {
        const FSensorFrameWorker* Worker = S.GetFramePipelineForTest().GetFrameWorkerForTest();
        return Async(EAsyncExecution::Thread, [Worker, Gate = S.HoldRelease]()
        {
            const double GiveUp = FPlatformTime::Seconds() + SafetySeconds;
            bool bSaw = false;
            while (!(bSaw = FRSFrameWorkerTestAccess::IsGameThreadWaiting(*Worker)) && FPlatformTime::Seconds() < GiveUp)
            {
                FPlatformProcess::Sleep(0.001f);   // polls a condition; the condition is the mechanism
            }
            Gate->Open();
            return bSaw;
        });
    }

    bool FullWorkerLosesNothing(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_cap"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, TEXT("Cap"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->HoldRelease->Open(); };
        S->HoldFrame = 0;
        CaptureFrames(*S, 0, 7);
        if (!Test.TestEqual(TEXT("precondition: the worker is full"), NumInFlight(*S), 8)) { return false; }
        Test.TestEqual(TEXT("nothing emitted yet"), Fake->Records.Num(), 0);

        // Frame 8 finds the worker full: the game thread waits for frame 0.
        TFuture<bool> Opener = OpenOnceTheGameThreadWaits(*S);
        CaptureFrames(*S, 8, 8);
        Test.TestTrue(TEXT("the capture waited for the oldest frame"), Opener.Get());
        Test.TestEqual(TEXT("one wait counted"), S->GetFramePipelineForTest().GetFrameWorkerWaitStats().Waits, int64(1));

        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("all nine frames emitted whole, in order"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2, 3, 4, 5, 6, 7, 8 }));
        Test.TestEqual(TEXT("nine exported"), S->GetRendezvous().GetStats().FramesExported, int64(9));
        Test.TestEqual(TEXT("none dropped"), S->GetFramesDroppedByBacklogPolicy(), int64(0));
        Test.TestEqual(TEXT("none unaccounted"), S->GetRendezvous().FramesUnaccounted(), int64(0));
        return true;
    }

    /** One frame's records in Sink as bytes, by channel: its files and its metadata text. */
    TMap<FString, TArray<uint8>> BytesOfFrame(const FRecordingSink& Sink, int64 Frame)
    {
        TMap<FString, TArray<uint8>> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (!R.HasFrame() || R.FrameNumber != Frame) { continue; }
            TArray<uint8>& Bytes = Out.Add(R.Channel);
            if (R.GetKind() == ESensorRecordKind::Text)
            {
                const FString& Text = R.Payload->GetText();
                Bytes.Append(reinterpret_cast<const uint8*>(*Text), Text.Len() * sizeof(TCHAR));
            }
            else { Bytes = R.Payload->GetBinary(); }
        }
        return Out;
    }

    /** The instance ids of Frame's .label record. */
    TSet<uint32> InstancesOf(const FRecordingSink& Sink, int64 Frame)
    {
        TSet<uint32> Out;
        const FSensorOutputRecord* R = Find(Sink, Frame, TEXT("raw_labeled"));
        if (!R) { return Out; }
        const TArray<uint8>& Bytes = R->Payload->GetBinary();
        const uint32* Labels = reinterpret_cast<const uint32*>(Bytes.GetData());
        for (int32 i = 0; i < Bytes.Num() / 4; ++i) { Out.Add(Labels[i] >> 16); }
        return Out;
    }

    bool DropLeavesTheOtherFramesAsTheyWere(FAutomationTestBase& Test)
    {
        Test.AddExpectedMessagePlain(TEXT("dropped 2 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        FBoxScene Scene(Fx.World);
        // 32.4 degrees a frame: frames 8 and 9 look at 226.8 to 291.6. The -Y box is made narrow (257 to 283 degrees), so
        // they alone see it, and the +X box is moved to 326 to 350, so it is first seen after them, in frame 11: its id is
        // the fourth only when the dropped frames gave the third.
        Scene.Boxes[3]->SetWorldScale3D(FVector(2.0, 1.0, 6.0));
        Scene.Boxes[0]->SetWorldLocation(FVector(500.0, -200.0, 0.0));
        Scene.Boxes[0]->SetWorldScale3D(FVector(1.0, 2.0, 6.0));
        TScopedSink<FRecordingSink> Reference(TEXT("rs_test_lidar_drop_reference"));
        TScopedSink<FRecordingSink> Dropped(TEXT("rs_test_lidar_drop"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Reference.Name }, TEXT("Drop"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->HoldRelease->Open(); };
        S->LabelConfig.bEnableSemanticLabels = true;
        S->ScanConfig.RotationFrequency = 0.9f;
        S->NoiseConfig.RangeNoiseSigma = 5.0f;
        S->NoiseConfig.DropOffRate = 0.1f;
        S->NoiseConfig.NoiseSeed = 777;
        ISensorInterface* Sensor = S;
        constexpr int64 LastFrame = 13;

        Sensor->OnRecordingSessionStarted();
        CaptureFrames(*S, 0, LastFrame);
        S->OnRecordingSessionEnded();
        const TSet<uint32> Third = InstancesOf(*Reference, 9);
        const TSet<uint32> Fourth = InstancesOf(*Reference, 11);
        if (!Test.TestTrue(TEXT("precondition: without a drop, frame 9 sees the third component and frame 11 the fourth"),
                Third.Contains(3) && Fourth.Num() == 1 && Fourth.Contains(4))) { return false; }

        S->GetCommonSettings().Sinks = { Dropped.Name };
        Sensor->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);   // as a session's driver does
        Sensor->OnRecordingSessionStarted();
        S->HoldFrame = 0;
        CaptureFrames(*S, 0, 7);
        if (!Test.TestEqual(TEXT("precondition: the worker is full"), NumInFlight(*S), 8)) { return false; }
        Test.TestTrue(TEXT("a dropped frame's capture is made: it returns true"), CaptureFrames(*S, 8, 9));
        Test.TestTrue(TEXT("...and LastPointCount is its scan's"), S->LastPointCount > 0);
        Test.TestEqual(TEXT("two frames dropped by the policy"), S->GetFramesDroppedByBacklogPolicy(), int64(2));
        Test.TestFalse(TEXT("the pipeline's capture-time copy of frame 8 is released"), S->GetFramePipelineForTest().HoldsFrameSettingsForTest(8));
        S->HoldRelease->Open();
        if (!Test.TestTrue(TEXT("the held frames finished"), WaitComputed(*S))) { return false; }
        CaptureFrames(*S, 10, LastFrame);
        S->OnRecordingSessionEnded();

        Test.TestEqual(TEXT("every frame but 8 and 9 is written whole, in order"), FrameRecords(*Dropped),
            WholeFrames(*S, { 0, 1, 2, 3, 4, 5, 6, 7, 10, 11, 12, 13 }));
        for (int64 Frame = 0; Frame <= LastFrame; ++Frame)
        {
            if (Frame == 8 || Frame == 9) { continue; }
            const TMap<FString, TArray<uint8>> Want = BytesOfFrame(*Reference, Frame);
            const TMap<FString, TArray<uint8>> Got = BytesOfFrame(*Dropped, Frame);
            Test.TestTrue(FString::Printf(TEXT("frame %lld: every file and the metadata are the bytes of the session without a drop"), Frame),
                Want.Num() == 4 && Got.OrderIndependentCompareEqual(Want));
        }
        return true;
    }

    bool SynchronousIsNeverDropped(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_sync_drop"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, TEXT("SyncDrop"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->HoldRelease->Open(); };
        static_cast<ISensorInterface*>(S)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
        S->HoldFrame = 0;
        CaptureFrames(*S, 0, 7);
        if (!Test.TestEqual(TEXT("precondition: the worker is full"), NumInFlight(*S), 8)) { return false; }

        TFuture<bool> Opener = OpenOnceTheGameThreadWaits(*S);
        S->PerformCapture(Timing(8, /*bSynchronous*/ true));
        Test.TestEqual(TEXT("the synchronous frame is out when the capture returns, after the eight before it"),
            FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2, 3, 4, 5, 6, 7, 8 }));
        Test.TestEqual(TEXT("none dropped"), S->GetFramesDroppedByBacklogPolicy(), int64(0));
        Test.TestTrue(TEXT("the capture waited for the worker"), Opener.Get());
        return true;
    }

    bool SettingsChangedInFlightDoNotReachTheFrame(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Before(TEXT("rs_test_lidar_settings_before"));
        TScopedSink<FRecordingSink> After(TEXT("rs_test_lidar_settings_after"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Before.Name }, TEXT("Settings"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->HoldRelease->Open(); };
        S->HoldFrame = 0;
        CaptureFrames(*S, 0, 1);
        const FString Old = WholeFrames(*S, { 0, 1 });
        if (!Test.TestEqual(TEXT("precondition: both frames are in the worker"), NumInFlight(*S), 2)) { return false; }

        S->Outputs = { FLiDAROutputConfig(true, TEXT("other"), ELiDAROutputType::PointCloudBin) };
        S->GetCommonSettings().Sinks = { After.Name };
        S->GetCommonSettings().MetadataSubfolder = TEXT("metadata_after");
        S->ScanConfig.ScanMode = EScanMode::NonRepetitive;
        S->ScanConfig.Channels = 16;
        S->ScanConfig.MaxRange = 5000.0f;
        S->ScanConfig.RotationFrequency = 5.0f;
        S->ScanConfig.IntegrationPeriod = 0.5f;
        S->SetWorldLocation(FVector(700.0, 0.0, 0.0));
        CaptureFrames(*S, 2, 2);
        S->HoldRelease->Open();
        S->OnRecordingSessionEnded();

        Test.TestEqual(TEXT("frames 0 and 1 went to the sink and folders of their capture"), FrameRecords(*Before), Old);
        Test.TestEqual(TEXT("frame 2 to the new ones"), FrameRecords(*After), FString(TEXT("2:other 2:metadata_after")));

        auto PositionX = [](const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel)
        {
            const FSensorOutputRecord* R = Find(Sink, Frame, Channel);
            const TSharedPtr<FJsonObject> Root = R ? ParseJson(*R) : nullptr;
            const TSharedPtr<FJsonObject>* Extrinsics = nullptr;
            const TArray<TSharedPtr<FJsonValue>>* Position = nullptr;
            return Root.IsValid() && Root->TryGetObjectField(TEXT("extrinsics"), Extrinsics)
                && (*Extrinsics)->TryGetArrayField(TEXT("position"), Position) && Position->Num() == 3 ? (*Position)[0]->AsNumber() : -999.0;
        };
        const TSharedPtr<FJsonObject> Frame1 = LidarOf(*Before, 1);
        Test.TestEqual(TEXT("frame 1's metadata: its channels"), NumberOr(Frame1, TEXT("channels")), 8.0);
        Test.TestEqual(TEXT("...its range"), NumberOr(Frame1, TEXT("max_range_m")), 100.0);
        Test.TestEqual(TEXT("...its rotation rate"), NumberOr(Frame1, TEXT("rotation_frequency_hz")), 2.5);
        Test.TestEqual(TEXT("...the end of its slice"), NumberOr(Frame1, TEXT("rotation_angle_end_deg")), 90.0, 1e-3);
        Test.TestFalse(TEXT("...and nothing of the new scan mode"), Frame1.IsValid() && Frame1->HasField(TEXT("integration_period_s")));
        Test.TestEqual(TEXT("...where the sensor was"), PositionX(*Before, 1, TEXT("metadata")), 0.0);
        const TSharedPtr<FJsonObject> Frame2 = LidarOf(*After, 2, TEXT("metadata_after"));
        Test.TestEqual(TEXT("frame 2's metadata: the new channels"), NumberOr(Frame2, TEXT("channels")), 16.0);
        Test.TestEqual(TEXT("...the new range"), NumberOr(Frame2, TEXT("max_range_m")), 50.0);
        Test.TestEqual(TEXT("...the new mode's period"), NumberOr(Frame2, TEXT("integration_period_s")), 0.5);
        Test.TestEqual(TEXT("...where the sensor is now"), PositionX(*After, 2, TEXT("metadata_after")), 700.0);
        return true;
    }

    bool MetadataSweepIsTheCaptures(FAutomationTestBase& Test)
    {
        struct FWant { int32 Sweep; bool bComplete; double Value; };
        struct FMode { const TCHAR* Name; EScanMode Mode; const TCHAR* Key; TArray<FWant> Frames; };
        const FMode Modes[] = {
            // 108 degrees a frame: frame 4 crosses 360, so frame 5 opens the next sweep, from 72 degrees.
            { TEXT("Rotating"), EScanMode::Rotating, TEXT("rotation_angle_start_deg"),
                { { 0, false, 0.0 }, { 0, false, 0.0 }, { 0, false, 108.0 }, { 0, false, 216.0 }, { 0, true, 324.0 }, { 1, false, 72.0 }, { 1, false, 180.0 } } },
            // A sweep of 0.25 s from slices of 0.1 s: frame 3 completes it, with 0.3 s accumulated.
            { TEXT("NonRepetitive"), EScanMode::NonRepetitive, TEXT("integration_elapsed_s"),
                { { 0, false, 0.0 }, { 0, false, 0.1 }, { 0, false, 0.2 }, { 0, true, 0.3 }, { 1, false, 0.1 }, { 1, false, 0.2 }, { 1, true, 0.3 } } },
        };
        for (const FMode& Mode : Modes)
        {
            FControllerFixture Fx;
            TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_sweep"));
            UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, Mode.Name);
            if (!Ready(Test, *S)) { return false; }
            ON_SCOPE_EXIT { S->HoldRelease->Open(); };
            S->ScanConfig.ScanMode = Mode.Mode;
            S->ScanConfig.RotationFrequency = 3.0f;
            S->ScanConfig.IntegrationPeriod = 0.25f;
            S->HoldFrame = 0;   // so every frame is delivered after the last capture
            CaptureFrames(*S, 0, Mode.Frames.Num() - 1);
            Test.TestEqual(FString::Printf(TEXT("%s: precondition: nothing delivered yet"), Mode.Name), Fake->Records.Num(), 0);
            S->HoldRelease->Open();
            S->OnRecordingSessionEnded();
            for (int32 Frame = 0; Frame < Mode.Frames.Num(); ++Frame)
            {
                const TSharedPtr<FJsonObject> L = LidarOf(*Fake, Frame);
                const FString What = FString::Printf(TEXT("%s, frame %d"), Mode.Name, Frame);
                if (!Test.TestTrue(What + TEXT(": its metadata"), L.IsValid())) { continue; }
                const FWant& Want = Mode.Frames[Frame];
                Test.TestEqual(What + TEXT(": sweep_id"), NumberOr(L, TEXT("sweep_id")), double(Want.Sweep));
                Test.TestEqual(What + TEXT(": sweep_complete"), L->GetBoolField(TEXT("sweep_complete")), Want.bComplete);
                Test.TestEqual(What + TEXT(": ") + Mode.Key, NumberOr(L, Mode.Key), Want.Value, 1e-3);
            }
        }
        return true;
    }

    bool ZeroPointFrameIsWritten(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_zero"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name, FName(RS::FileSinkName) }, TEXT("Zero"));
        const FString Dir = Folder(FLiDARKit::Name(), TEXT("Zero"));
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        if (!Ready(Test, *S)) { return false; }
        S->Outputs.Add(FLiDAROutputConfig(true, TEXT("second_bin"), ELiDAROutputType::PointCloudBin));
        CaptureFrames(*S, 0, 0);   // no interval: no slice, no points
        Test.TestEqual(TEXT("precondition: handed over, not delivered"), Fake->Records.Num(), 0);
        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("every output and the metadata; two of one type are two records"), FrameRecords(*Fake), WholeFrames(*S, { 0 }));
        for (const TCHAR* Channel : { TEXT("points_bin"), TEXT("raw_labeled"), TEXT("second_bin") })
        {
            const FSensorOutputRecord* R = Find(*Fake, 0, Channel);
            Test.TestTrue(FString::Printf(TEXT("%s: no bytes, and that is its data"), Channel), R && R->Payload->Num() == 0 && R->bAllowEmpty);
        }
        const FSensorOutputRecord* Csv = Find(*Fake, 0, TEXT("raw"));
        Test.TestEqual(TEXT("the CSV is its header"), Csv ? Csv->Payload->GetText() : FString(),
            FString(TEXT("x,y,z,nx,ny,nz,intensity,incidence_angle,class_id,instance_id,channel_id,r,g,b,a\n")));
        const FSensorOutputRecord* Metadata = Find(*Fake, 0, TEXT("metadata"));
        TArray<FString> Files;
        if (const TSharedPtr<FJsonObject> Root = Metadata ? ParseJson(*Metadata) : nullptr) { Root->TryGetStringArrayField(TEXT("output_files"), Files); }
        Test.TestEqual(TEXT("the metadata lists the four files"), FString::Join(Files, TEXT(" ")),
            FString(TEXT("raw/000000.csv points_bin/000000.bin raw_labeled/000000.label second_bin/000000.bin")));
        Test.TestTrue(TEXT("the export queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        Test.TestEqual(TEXT("the .bin on disk is empty"), IFileManager::Get().FileSize(*(Dir / TEXT("points_bin/000000.bin"))), int64(0));
        Test.TestEqual(TEXT("the .label on disk is empty"), IFileManager::Get().FileSize(*(Dir / TEXT("raw_labeled/000000.label"))), int64(0));
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        return true;
    }

    bool SaturationSaidOncePerSession(FAutomationTestBase& Test)
    {
        // Two sessions, two saturated frames each: one Warning a session.
        Test.AddExpectedMessagePlain(TEXT("frame 0 has instance ids above 65535"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_saturated"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, TEXT("Saturated"));
        if (!Ready(Test, *S)) { return false; }
        FLiDARPoint Point;
        Point.ClassID = 7;
        Point.InstanceID = 70000;
        S->SeedPoints = TArray<FLiDARPoint>{ Point };
        ISensorInterface* Sensor = S;
        Sensor->OnRecordingSessionStarted();
        CaptureFrames(*S, 0, 1);
        // The first session was never ended: its frames in the worker go out at the next one's start, with its Warning.
        Sensor->OnRecordingSessionStarted();
        Test.TestEqual(TEXT("the first session's frames were delivered at the second's start"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1 }));
        CaptureFrames(*S, 0, 1);
        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("the second session's two frames after them"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 0, 1 }));
        for (const FSensorOutputRecord* R : Fake->Frames(TEXT("raw_labeled")))
        {
            const uint32 Want = 0xFFFF0007u;
            Test.TestTrue(TEXT("the .label holds the class and 65535"),
                R->Payload->GetBinary() == TArray<uint8>(reinterpret_cast<const uint8*>(&Want), sizeof(Want)));
        }
        return true;
    }

    bool AccountAddsUp(FAutomationTestBase& Test)
    {
        Test.AddExpectedErrorPlain(TEXT("frame 2 has no capture-time settings; not exported"), EAutomationExpectedErrorFlags::Contains, 1);
        Test.AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        Test.AddExpectedMessagePlain(TEXT("dropped 2 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_account"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, TEXT("Account"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->HoldRelease->Open(); };
        S->GetCommonSettings().bExportConfigMetadata = true;
        ISensorInterface* Sensor = S;
        Sensor->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
        Sensor->OnRecordingSessionStarted();
        S->LoseCopyOf = { 2 };
        S->HoldFrame = 0;
        bool bAllMade = CaptureFrames(*S, 0, 8);   // frame 2 refused: the other eight fill the worker
        if (!Test.TestEqual(TEXT("precondition: the worker is full"), NumInFlight(*S), 8)) { return false; }
        bAllMade &= CaptureFrames(*S, 9, 10);      // no room: dropped
        S->HoldRelease->Open();
        if (!Test.TestTrue(TEXT("the held frames finished"), WaitComputed(*S))) { return false; }
        bAllMade &= CaptureFrames(*S, 11, 11);
        S->OnRecordingSessionEnded();

        Test.TestTrue(TEXT("every capture was made, the refused and the dropped ones too"), bAllMade);
        Test.TestEqual(TEXT("the frames written"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 3, 4, 5, 6, 7, 8, 11 }));
        Test.TestEqual(TEXT("...and delivered, as Blueprint counts them"), S->FramesExported, int64(9));
        const TSharedPtr<FJsonObject> Stats = LastStats(*Fake);
        Test.TestTrue(TEXT("the final session_stats"), Stats.IsValid() && Stats->GetBoolField(TEXT("final")));
        Test.TestEqual(TEXT("frames_captured"), NumberOr(Stats, TEXT("frames_captured")), 12.0);
        Test.TestEqual(TEXT("frames_exported: the frames handed over"), NumberOr(Stats, TEXT("frames_exported")), 9.0);
        Test.TestEqual(TEXT("frames_unaccounted: the refused one"), NumberOr(Stats, TEXT("frames_unaccounted")), 1.0);
        Test.TestEqual(TEXT("frames_dropped_by_policy: the dropped ones"), NumberOr(Stats, TEXT("frames_dropped_by_policy")), 2.0);
        return true;
    }

    bool SessionStatsHoldTheTenKeys(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_stats"));
        UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, TEXT("Stats"));
        if (!Ready(Test, *S)) { return false; }
        S->GetCommonSettings().bExportConfigMetadata = true;
        const FString Want = TEXT("final frames_captured frames_exported frames_unaccounted files_skipped export_waits export_wait_ms ")
            TEXT("frame_worker_waits frame_worker_wait_ms frames_dropped_by_policy");
        auto CheckKeys = [&Test, &Fake, &Want](const TCHAR* When, bool bFinal, double Captured)
        {
            const TSharedPtr<FJsonObject> Stats = LastStats(*Fake);
            if (!Test.TestTrue(FString::Printf(TEXT("%s: session_stats is written"), When), Stats.IsValid())) { return; }
            TArray<FString> Keys;
            for (const auto& Pair : Stats->Values) { Keys.Add(FString(*Pair.Key)); }   // in the order they were read
            Test.TestEqual(FString::Printf(TEXT("%s: exactly the seven keys, then the frame worker's three"), When),
                FString::Join(Keys, TEXT(" ")), Want);
            Test.TestEqual(FString::Printf(TEXT("%s: final"), When), Stats->GetBoolField(TEXT("final")), bFinal);
            Test.TestEqual(FString::Printf(TEXT("%s: frames_captured"), When), NumberOr(Stats, TEXT("frames_captured")), Captured);
            Test.TestEqual(FString::Printf(TEXT("%s: frames_exported"), When), NumberOr(Stats, TEXT("frames_exported")), Captured);
        };
        static_cast<ISensorInterface*>(S)->OnRecordingSessionStarted();
        CheckKeys(TEXT("at the start"), false, 0.0);
        CaptureFrames(*S, 0, 1);
        S->OnRecordingSessionEnded();
        CheckKeys(TEXT("at the end"), true, 2.0);
        return true;
    }

    bool FlushPointsDeliver(FAutomationTestBase& Test)
    {
        struct FPoint { const TCHAR* Name; TFunction<void(ISensorInterface&)> Run; };
        const FPoint Points[] = {
            { TEXT("SetFrameCounter"), [](ISensorInterface& S) { S.SetFrameCounter(0); } },
            { TEXT("PathChange"), [](ISensorInterface& S)
                {
                    S.GetCommonSettings().OutputPath = Folder(FLiDARKit::Name(), TEXT("NewPath"));
                    S.OnExportPathChanged();
                } },
            { TEXT("SessionStart"), [](ISensorInterface& S) { S.OnRecordingSessionStarted(); } },
            { TEXT("SecondInit"), [](ISensorInterface& S) { S.InitializeSensor(); } },
            { TEXT("Shutdown"), [](ISensorInterface& S) { S.ShutdownSensor(); } },
        };
        for (const FPoint& Point : Points)
        {
            FControllerFixture Fx;
            TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar_flush_points"));
            UTestLiDARSensor* S = Make<FLiDARKit>(Fx, { Fake.Name }, Point.Name);
            if (!Ready(Test, *S)) { return false; }
            CaptureFrames(*S, 0, 0);
            const FString What(Point.Name);
            Test.TestEqual(What + TEXT(": precondition: nothing delivered yet"), Fake->Records.Num(), 0);
            Point.Run(*S);
            Test.TestEqual(What + TEXT(": the frame in the worker was delivered, whole"), FrameRecords(*Fake), WholeFrames(*S, { 0 }));
            for (const FSensorOutputRecord& R : Fake->Records)
            {
                Test.TestEqual(What + TEXT(": under the folder it was captured for"), R.ExportBasePath, Folder(FLiDARKit::Name(), Point.Name));
            }
        }
        return true;
    }
}

// ----------------------------------------------------------------------------

#define RS_LIDAR_TEST(Leaf) \
    IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDAROnWorker##Leaf##Test, "RealisticSensors.LiDAR.OnWorker." #Leaf, LiDAROnWorker::TestFlags) \
    bool FRSLiDAROnWorker##Leaf##Test::RunTest(const FString& Parameters) { return LiDAROnWorker::Leaf(*this); }

RS_LIDAR_TEST(DeliveredInOrder)
RS_LIDAR_TEST(SynchronousDeliversInside)
RS_LIDAR_TEST(SessionEndDeliversEverything)
RS_LIDAR_TEST(FullWorkerLosesNothing)
RS_LIDAR_TEST(DropLeavesTheOtherFramesAsTheyWere)
RS_LIDAR_TEST(SynchronousIsNeverDropped)
RS_LIDAR_TEST(SettingsChangedInFlightDoNotReachTheFrame)
RS_LIDAR_TEST(MetadataSweepIsTheCaptures)
RS_LIDAR_TEST(ZeroPointFrameIsWritten)
RS_LIDAR_TEST(SaturationSaidOncePerSession)
RS_LIDAR_TEST(AccountAddsUp)
RS_LIDAR_TEST(SessionStatsHoldTheTenKeys)
RS_LIDAR_TEST(FlushPointsDeliver)

#undef RS_LIDAR_TEST

#endif // WITH_DEV_AUTOMATION_TESTS
