// The depth and optical-flow sensors' frames are computed on the camera base's frame worker (RS ADR-0049), as the RGB
// sensor's are (CameraRgbOnWorkerTests.cpp, which also holds what the base alone does: export path changes, the frame
// counter, teardown, a session start). The rendezvous's export GATHERS a frame on the game thread (its readback
// polled, its capture-time copies taken), a pool thread computes it, and the game thread DELIVERS it at the start of
// the sensor's next capture, or wherever the worker is flushed.
//
// PURPOSE
// Moving the per-pixel work off the game thread must change nothing but WHEN a frame's records reach the sinks. Each
// check below runs once per sensor: RealisticSensors.Depth.OnWorker.<name> and RealisticSensors.OpticalFlow.OnWorker.<name>.
//
//   DeliveredInOrder
//       Frames 0 and 1 are gathered by one capture (frame 0's computing held), frame 2 by the next: nothing is
//       emitted while frame 0 is held; the capture after they finished delivers 0, 1, 2, each with its records in the
//       order of its Outputs and its metadata last. The Blueprint counter moves at the delivery.
//   SynchronousDeliversInside
//       A synchronous capture's frame is emitted before PerformCapture returns, and nothing is left in the worker.
//   SessionEndDeliversEverything
//       A controller session: one frame in the worker and two still in the readback queue when it stops. All three
//       are emitted with the session's key before the session-end sensor_config.json, whose session_stats count all
//       three exported and hold the frame worker's three counters.
//   FullWorkerLosesNothing
//       Eight frames fill the worker (frame 0 held); the ninth gather waits instead of losing a frame. All ten frames
//       are emitted, in order; nothing dropped, nothing unaccounted.
//   DropReleasesTheCopy
//       Under the session policy "drop" with the worker full: the frame is dropped whole and counted, no record of it is
//       emitted, and neither the base's capture-time copy of it nor the sensor's own is left behind.
//   SettingsAreTheCaptures
//       Two frames captured, one gathered; then Outputs and every setting the computing reads change: both frames are
//       still written with the ones of their capture, the frame captured next with the new ones. Depth: Config's range
//       and colours, RGBExposure. Flow: Config.MaxFlow, and the raster, whose size the .flo header states (also when the
//       camera was given another size than the pixels landed at).
//   NoCopyIsLost
//       A frame whose own capture-time copy is missing is refused with an Error: not exported, unaccounted.
//   LiveViewSamePixels
//       With the live view on, a delivery uploads the colorized output's very payload; with no colorized output, a
//       picture of the same bytes; with the live view off, nothing.
//   UnderPoisonedRecycler
//       A 512x512 frame of every output and the live view: with the recycler holding arrays filled with the poison byte
//       (rs.Debug.PoisonRecycledArrays), every payload's bytes equal those made with it holding zeroed arrays, and
//       recycled arrays were taken in both runs (else it proves nothing).
//
// Depth alone:
//   RealisticSensors.Depth.OnWorker.KeptRangeCrossesFramesInOrder
//       Four frames computed one after another with the first held: a frame of one depth writes the detected range of
//       the frame before it, never a later one's nor the last delivered frame's, and the range lives on through a
//       shutdown and a new initialization, as the properties do.
//   RealisticSensors.Depth.OnWorker.RangeErrorOncePerSession
//       A frame with a range that is not usable, gathered before a session and delivered by its start, says its Error
//       then; the session's first such frame says its own, with the range it was CAPTURED with (Config is good again by
//       its delivery), the second says nothing; the next session says it again.
//
// WHAT IS DRIVEN
// The real capture, gather, frame worker and delivery. The seams are FTestQueuedCapture's (TestPolledSensors.h): the
// readback queue and raw poll (under -nullrhi nothing lands) and a gate that holds one frame's computing. A test waits
// for the worker by polling it (FRSFrameWorkerTestAccess::WaitUntilAllFinished), never by sleeping a fixed time.
// Every sink is a recording fake.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Depth.OnWorker+RealisticSensors.OpticalFlow.OnWorker;Quit" \
//     -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "../TestFrameWorkerOwner.h"
#include "../TestRecycledArrays.h"
#include "Async/Async.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace DepthFlowOnWorker
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FControllerFixture;
    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 W = 8;
    constexpr int32 H = 4;
    /** Bounds only a broken run: a correct worker finishes these frames in microseconds. */
    constexpr double SafetySeconds = 10.0;

    FSensorTimingInfo Timing(int64 Frame, bool bSynchronous = false)
    {
        FSensorTimingInfo T = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
        T.bSynchronous = bSynchronous;
        return T;
    }

    // ------------------------------------------------------------------------
    // What differs between the two sensors
    // ------------------------------------------------------------------------

    /** Depth: scene colour (0.125, 0.25, 0.5), depth 500 cm but 250 cm at pixel 0, in a 0..1000 cm range. */
    struct FDepthKit
    {
        using FSensor = UTestQueuedDepthSensor;
        static const TCHAR* Name() { return TEXT("Depth"); }
        static const TCHAR* NoCopyError() { return TEXT("frame 1 has no capture-time Outputs, Config and RGBExposure; not exported"); }

        static void Configure(FSensor& S)
        {
            S.Config.MinDepth = 0.0f;
            S.Config.MaxDepth = 1000.0f;
            S.Config.ScaleMode = EDepthScaleMode::Linear;
            S.Config.NearColor = FColor(200, 0, 0);
            S.Config.FarColor = FColor(0, 0, 100);
            S.RGBExposure = 2.0f;
            S.Outputs = {
                FDepthSensorOutputConfig(true, TEXT("raw_colorized"), EDepthSensorOutputType::DepthColorized),
                FDepthSensorOutputConfig(true, TEXT("raw"), EDepthSensorOutputType::DepthRawEXR),
            };
            S.Queued.PixelAt = [](int64, int32 Index) { return FLinearColor(0.125f, 0.25f, 0.5f, Index == 0 ? 250.0f : 500.0f); };
        }
        static void DropColorized(FSensor& S) { S.Outputs.RemoveAt(0); }
        /** Every output type, two of them with the same pixels. */
        static void AllOutputs(FSensor& S)
        {
            S.RGBExposure = 0.0f;   // the auto-exposure, which takes an array of its own
            S.Outputs = {
                FDepthSensorOutputConfig(true, TEXT("raw"), EDepthSensorOutputType::DepthRawEXR),
                FDepthSensorOutputConfig(true, TEXT("norm16"), EDepthSensorOutputType::DepthNormalized16),
                FDepthSensorOutputConfig(true, TEXT("norm8"), EDepthSensorOutputType::DepthNormalized8),
                FDepthSensorOutputConfig(true, TEXT("colorized"), EDepthSensorOutputType::DepthColorized),
                FDepthSensorOutputConfig(true, TEXT("rgb"), EDepthSensorOutputType::RGB),
                FDepthSensorOutputConfig(true, TEXT("rgb_exr"), EDepthSensorOutputType::RGB, EImageExportFormat::EXR),
            };
            S.Queued.PixelAt = [](int64, int32 Index)
            {
                return FLinearColor(0.01f * (Index % 97), 0.2f, 0.003f * (Index % 211), 1.0f + (Index % 997));
            };
        }
    };

    /** Flow at a MaxFlow of half the image (dx = (R - 0.5) * 8 px, dy = (0.5 - G) * 4 px): pixel 0 moved (2, 1) px, the
     *  rest at rest. */
    struct FFlowKit
    {
        using FSensor = UTestQueuedFlowSensor;
        static const TCHAR* Name() { return TEXT("OpticalFlow"); }
        static const TCHAR* NoCopyError() { return TEXT("frame 1 has no capture-time Outputs and MaxFlow; not exported"); }

        static void Configure(FSensor& S)
        {
            S.Config.MaxFlow = 0.5f;
            S.Outputs = {
                FOpticalFlowOutputConfig(true, TEXT("raw_colorized"), EOpticalFlowOutputType::FlowColorized),
                FOpticalFlowOutputConfig(true, TEXT("raw"), EOpticalFlowOutputType::FlowRawEXR),
                FOpticalFlowOutputConfig(true, TEXT("flo"), EOpticalFlowOutputType::FlowFLO),
            };
            S.Queued.PixelAt = [](int64, int32 Index)
            {
                return Index == 0 ? FLinearColor(0.75f, 0.25f, 0.0f, 1.0f) : FLinearColor(0.5f, 0.5f, 0.0f, 1.0f);
            };
        }
        static void DropColorized(FSensor& S) { S.Outputs.RemoveAt(0); }
        static void AllOutputs(FSensor& S)
        {
            S.Queued.PixelAt = [](int64, int32 Index)
            {
                return FLinearColor(0.01f * (Index % 97), 0.004f * (Index % 211), 0.0f, 1.0f);
            };
        }
    };

    FString Folder(const TCHAR* Sensor, const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("DepthFlowOnWorker") / Sensor / Leaf);
    }

    /** Kit's sensor, configured, listing Sinks: frame metadata under "metadata", no config, no live view; initialized
     *  unless Group (its session initializes it). */
    template <typename Kit>
    typename Kit::FSensor* Make(FControllerFixture& Fx, const TArray<FName>& Sinks, const TCHAR* Leaf,
        ESensorControlMode Mode = ESensorControlMode::Manual, bool bLiveView = false, int32 Width = W, int32 Height = H)
    {
        typename Kit::FSensor* S = NewObject<typename Kit::FSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = S->GetCommonSettings();
        Common.ControlMode = Mode;
        Common.Sinks = Sinks;
        Common.OutputPath = Mode == ESensorControlMode::Manual ? Folder(Kit::Name(), Leaf) : FString();
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Common.MetadataSubfolder = TEXT("metadata");
        S->ImageWidth = Width;
        S->ImageHeight = Height;
        S->bEnableVisualizationRT = bLiveView;
        Kit::Configure(*S);
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        if (Mode == ESensorControlMode::Manual)
        {
            static_cast<UCameraSensorBase*>(S)->InitializeSensor();   // public on the base; the flow sensor's is not
        }
        return S;
    }

    bool Ready(FAutomationTestBase& Test, const UCameraSensorBase& S)
    {
        return Test.TestTrue(TEXT("precondition: initialized, with a frame worker"), S.IsInitialized() && S.GetFrameWorkerForTest());
    }

    bool WaitComputed(const UCameraSensorBase& S)
    {
        const FSensorFrameWorker* Worker = S.GetFrameWorkerForTest();
        return Worker && FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Worker, SafetySeconds);
    }

    TSharedPtr<FJsonObject> ParseJson(const FSensorOutputRecord& R)
    {
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(R.Payload->GetText()), Root);
        return Root;
    }

    const FSensorOutputRecord* Find(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel)
    {
        return Sink.Records.FindByPredicate([Frame, Channel](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == Channel;
        });
    }

    /** Sink's per-frame records in arrival order, as "0:raw 0:metadata 1:raw". */
    FString FrameRecords(const FRecordingSink& Sink)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame()) { Out.Add(FString::Printf(TEXT("%lld:%s"), R.FrameNumber, *R.Channel)); }
        }
        return FString::Join(Out, TEXT(" "));
    }

    /** What FrameRecords gives for Frames written whole, in order, with S's Outputs as they are. */
    template <typename SensorType>
    FString WholeFrames(const SensorType& S, const TArray<int64>& Frames)
    {
        TArray<FString> Out;
        for (const int64 Frame : Frames)
        {
            for (const auto& Output : S.Outputs) { Out.Add(FString::Printf(TEXT("%lld:%s"), Frame, *Output.Subfolder)); }
            Out.Add(FString::Printf(TEXT("%lld:metadata"), Frame));
        }
        return FString::Join(Out, TEXT(" "));
    }

    double NumberOr(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, double Missing = -999.0)
    {
        double V = Missing;
        if (Obj.IsValid()) { Obj->TryGetNumberField(Key, V); }
        return V;
    }

    /** The first pixel of Frame's 8-bit image in Channel; transparent black when there is none. */
    FColor LdrPixel(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel, int32 Index = 0)
    {
        const FSensorOutputRecord* R = Find(Sink, Frame, Channel);
        return R && R->GetKind() == ESensorRecordKind::LdrImage && R->Payload->GetLdr().IsValidIndex(Index)
            ? R->Payload->GetLdr()[Index] : FColor(0, 0, 0, 0);
    }

    /** As LdrPixel, of a float image; (-999, ...) when there is none. */
    FLinearColor HdrPixel(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel, int32 Index = 0)
    {
        const FSensorOutputRecord* R = Find(Sink, Frame, Channel);
        return R && R->GetKind() == ESensorRecordKind::HdrImage && R->Payload->GetHdr().IsValidIndex(Index)
            ? R->Payload->GetHdr()[Index] : FLinearColor(-999.0f, -999.0f, -999.0f, -999.0f);
    }

    /** Eight frames fill S's readback queue; the ninth capture's room-making export gathers all eight, which fills the
     *  worker while frame 0 is held. @return Whether the worker is full. */
    template <typename SensorType>
    bool FillWorker(SensorType& S)
    {
        S.Queued.HoldFrame = 0;
        for (int64 Frame = 0; Frame < 8; ++Frame) { S.PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 8; ++Frame) { S.Queued.Land(Frame); }
        S.PerformCapture(Timing(8));
        return S.GetFrameWorkerForTest()->NumInFlight() == 8 && S.Queued.Gathered.Num() == 8;
    }

    // ------------------------------------------------------------------------
    // The checks, each for either sensor
    // ------------------------------------------------------------------------

    template <typename Kit>
    bool DeliveredInOrder(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_order"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Order"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };

        for (int64 Frame = 0; Frame < 3; ++Frame) { S->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 3; ++Frame) { S->Queued.Land(Frame); }
        S->Queued.HoldFrame = 0;
        S->PerformCapture(Timing(3));   // three ready: a backlog, two gathered (0, 1)
        Test.TestEqual(TEXT("frames 0 and 1 were gathered by one capture"), S->Queued.Gathered.Num(), 2);
        if (!Test.TestTrue(TEXT("frame 0's computing is held, on the worker"), S->Queued.HoldStarted->Wait(SafetySeconds))) { return false; }
        S->PerformCapture(Timing(4));   // gathers frame 2, behind the held frame 0
        Test.TestEqual(TEXT("frame 2 was gathered by the next capture"), S->Queued.Gathered.Num(), 3);
        Test.TestEqual(TEXT("nothing is emitted while frame 0 is held"), Fake->Records.Num(), 0);

        S->Queued.HoldRelease->Open();
        if (!Test.TestTrue(TEXT("the frames finished computing"), WaitComputed(*S))) { return false; }
        Test.TestEqual(TEXT("finished frames wait for the next capture"), Fake->Records.Num(), 0);
        Test.TestEqual(TEXT("...and are not counted as exported to Blueprint before it"), int64(S->FramesExported), int64(0));
        S->PerformCapture(Timing(5));
        Test.TestEqual(TEXT("the next capture delivers them in order, each output in the order of Outputs, metadata last"),
            FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2 }));
        Test.TestEqual(TEXT("FramesExported counts the three deliveries"), int64(S->FramesExported), int64(3));
        return true;
    }

    template <typename Kit>
    bool SynchronousDeliversInside(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_sync"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Synchronous"));
        if (!Ready(Test, *S)) { return false; }
        S->Queued.bSynchronousFlushLands = true;
        S->PerformCapture(Timing(0, /*bSynchronous*/ true));
        Test.TestEqual(TEXT("the synchronous frame is out, whole, when the capture returns"), FrameRecords(*Fake), WholeFrames(*S, { 0 }));
        Test.TestEqual(TEXT("nothing is left in the worker"), S->GetFrameWorkerForTest()->NumInFlight(), 0);
        return true;
    }

    template <typename Kit>
    bool SessionEndDeliversEverything(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_session_end"));
        Fx.Controller->Sinks = { Fake.Name };
        auto* S = Make<Kit>(Fx, {}, TEXT("SessionEnd"), ESensorControlMode::Group);
        S->GetCommonSettings().bExportConfigMetadata = true;   // the session-end config, with its session_stats
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        Fx.Controller->StartCapturing();
        if (!Ready(Test, *S) || !Test.TestEqual(TEXT("precondition: one session started"), Fake->Started.Num(), 1)) { return false; }
        const uint64 SessionKey = Fake->Started[0].SessionKey;

        Fx.Controller->CaptureNow();
        Fx.Controller->CaptureNow();
        TArray<int64> Frames;
        S->Queued.CapturedTimings.GetKeys(Frames);
        Frames.Sort();
        if (!Test.TestEqual(TEXT("precondition: two frames captured"), Frames.Num(), 2)) { return false; }
        S->Queued.Land(Frames[0]);
        Fx.Controller->CaptureNow();   // gathers the first frame: it is in the worker
        S->Queued.CapturedTimings.GetKeys(Frames);
        Frames.Sort();
        Test.TestEqual(TEXT("precondition: one frame gathered, still in the worker"), S->Queued.Gathered.Num(), 1);
        for (const int64 Frame : Frames) { S->Queued.Land(Frame); }   // the other two are still in the readback queue
        Fx.Controller->StopCapturing();

        Test.TestEqual(TEXT("all three frames were emitted whole, in order"), FrameRecords(*Fake), WholeFrames(*S, Frames));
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
        if (Test.TestTrue(TEXT("every frame record came before the session-end sensor_config.json"), LastConfig > LastFrameRecord))
        {
            const TSharedPtr<FJsonObject> Root = ParseJson(Fake->Records[LastConfig]);
            const TSharedPtr<FJsonObject>* Stats = nullptr;
            if (Test.TestTrue(TEXT("...which holds session_stats"), Root.IsValid() && Root->TryGetObjectField(TEXT("session_stats"), Stats)))
            {
                Test.TestEqual(TEXT("session_stats frames_exported"), NumberOr(*Stats, TEXT("frames_exported")), 3.0);
                Test.TestEqual(TEXT("session_stats frames_unaccounted"), NumberOr(*Stats, TEXT("frames_unaccounted")), 0.0);
                for (const TCHAR* Counter : { TEXT("frame_worker_waits"), TEXT("frame_worker_wait_ms"), TEXT("frames_dropped_by_policy") })
                {
                    Test.TestTrue(FString::Printf(TEXT("session_stats has the frame worker's %s"), Counter), (*Stats)->HasField(Counter));
                }
            }
        }
        static_cast<ISensorInterface*>(S)->ShutdownSensor();
        return true;
    }

    template <typename Kit>
    bool FullWorkerLosesNothing(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_cap"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Cap"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };
        if (!Test.TestTrue(TEXT("precondition: the worker is full"), FillWorker(*S))) { return false; }
        Test.TestEqual(TEXT("nothing emitted yet"), Fake->Records.Num(), 0);

        // Frame 8's gather finds the worker full: the game thread waits for frame 0, which a helper lets go once it sees
        // the wait, or after SafetySeconds, so a broken run fails instead of hanging.
        S->Queued.Land(8);
        const FSensorFrameWorker* Worker = S->GetFrameWorkerForTest();
        FRSFrameWorkerGateRef InCapture = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
        TFuture<bool> Opener = Async(EAsyncExecution::Thread, [Worker, Gate = S->Queued.HoldRelease, InCapture]()
        {
            InCapture->WaitUnbounded();
            const double GiveUp = FPlatformTime::Seconds() + SafetySeconds;
            bool bSaw = false;
            while (!(bSaw = FRSFrameWorkerTestAccess::IsGameThreadWaiting(*Worker)) && FPlatformTime::Seconds() < GiveUp)
            {
                FPlatformProcess::Sleep(0.001f);   // polls a condition; the condition is the mechanism
            }
            Gate->Open();
            return bSaw;
        });
        InCapture->Open();
        S->PerformCapture(Timing(9));
        Test.TestTrue(TEXT("the gather waited for the oldest frame"), Opener.Get());
        Test.TestEqual(TEXT("one wait counted"), S->GetFrameWorkerWaitStats().Waits, int64(1));

        S->Queued.Land(9);
        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("all ten frames emitted whole, in order"), FrameRecords(*Fake), WholeFrames(*S, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 }));
        const FReadbackRendezvous::FStats& Stats = S->GetRendezvous().GetStats();
        Test.TestEqual(TEXT("ten exported"), Stats.FramesExported, int64(10));
        Test.TestEqual(TEXT("none dropped"), Stats.FramesDroppedOverflow + Stats.FramesDroppedIncomplete + Stats.FramesDroppedByPolicy, int64(0));
        Test.TestEqual(TEXT("none unaccounted"), S->GetRendezvous().FramesUnaccounted(), int64(0));
        return true;
    }

    template <typename Kit>
    bool DropReleasesTheCopy(FAutomationTestBase& Test)
    {
        Test.AddExpectedMessagePlain(TEXT("dropped 1 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_drop"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Drop"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };
        static_cast<ISensorInterface*>(S)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);   // as a session's driver does
        if (!Test.TestTrue(TEXT("precondition: the worker is full"), FillWorker(*S))) { return false; }

        S->Queued.Land(8);
        S->PerformCapture(Timing(9));   // decides frame 8 while the worker is full
        Test.TestEqual(TEXT("frame 8 was not gathered"), S->Queued.Gathered.Num(), 8);
        Test.TestEqual(TEXT("counted as dropped by the policy"), S->GetRendezvous().GetStats().FramesDroppedByPolicy, int64(1));
        Test.TestFalse(TEXT("the base's capture-time copy of frame 8 is released"), S->HoldsCapturedFrameSettingsForTest(8));
        Test.TestFalse(TEXT("...and the sensor's own"), S->HoldsOwnCopy(8));
        Test.TestTrue(TEXT("frame 9, captured and not decided, keeps both"), S->HoldsCapturedFrameSettingsForTest(9) && S->HoldsOwnCopy(9));

        S->Queued.HoldRelease->Open();
        if (!Test.TestTrue(TEXT("the held frames finished"), WaitComputed(*S))) { return false; }
        S->Queued.Land(9);
        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("the other frames emitted whole, in order; frame 8 not at all"), FrameRecords(*Fake),
            WholeFrames(*S, { 0, 1, 2, 3, 4, 5, 6, 7, 9 }));
        Test.TestEqual(TEXT("none unaccounted: the dropped frame is counted as one"), S->GetRendezvous().FramesUnaccounted(), int64(0));
        return true;
    }

    /** Frames 0 and 1 captured, frame 0 gathered, then Change(S), then frame 2 captured; all three delivered. */
    template <typename SensorType, typename ChangeType>
    void ChangeWhileInFlight(SensorType& S, ChangeType Change)
    {
        S.PerformCapture(Timing(0));
        S.Queued.Land(0);
        S.PerformCapture(Timing(1));   // gathers frame 0; frame 1 is in readback
        Change(S);
        S.PerformCapture(Timing(2));
        S.Queued.Land(1);
        S.Queued.Land(2);
        S.OnRecordingSessionEnded();
    }

    bool DepthSettingsAreTheCaptures(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_settings"));
        UTestQueuedDepthSensor* S = Make<FDepthKit>(Fx, { Fake.Name }, TEXT("Settings"));
        if (!Ready(Test, *S)) { return false; }
        S->Outputs = {
            FDepthSensorOutputConfig(true, TEXT("norm8"), EDepthSensorOutputType::DepthNormalized8),
            FDepthSensorOutputConfig(true, TEXT("colorized"), EDepthSensorOutputType::DepthColorized),
            FDepthSensorOutputConfig(true, TEXT("rgb"), EDepthSensorOutputType::RGB, EImageExportFormat::EXR),
        };
        ChangeWhileInFlight(*S, [](UTestQueuedDepthSensor& D)
        {
            for (FDepthSensorOutputConfig& Output : D.Outputs) { Output.Subfolder += TEXT("_after"); }
            D.Config.MaxDepth = 500.0f;
            D.Config.NearColor = FColor(0, 40, 0);
            D.Config.FarColor = FColor(0, 80, 0);
            D.RGBExposure = 4.0f;
        });
        Test.TestEqual(TEXT("frames 0 and 1 under the folders of their capture, frame 2 under the new ones"), FrameRecords(*Fake),
            FString(TEXT("0:norm8 0:colorized 0:rgb 0:metadata 1:norm8 1:colorized 1:rgb 1:metadata ")
                TEXT("2:norm8_after 2:colorized_after 2:rgb_after 2:metadata")));
        // Pixel 0 is at 250 cm: a quarter of 0..1000 cm, half of 0..500 cm.
        for (const int64 Frame : { 0, 1 })
        {
            Test.TestTrue(FString::Printf(TEXT("frame %lld: normalized with its capture's range"), Frame),
                LdrPixel(*Fake, Frame, TEXT("norm8")) == FColor(63, 63, 63, 255));
            Test.TestTrue(FString::Printf(TEXT("frame %lld: its capture's colours"), Frame),
                LdrPixel(*Fake, Frame, TEXT("colorized")) == FColor(150, 0, 25, 255));
            Test.TestTrue(FString::Printf(TEXT("frame %lld: its capture's exposure"), Frame),
                HdrPixel(*Fake, Frame, TEXT("rgb")) == FLinearColor(0.25f, 0.5f, 1.0f, 1.0f));
        }
        Test.TestTrue(TEXT("frame 2: the new range, colours and exposure"),
            LdrPixel(*Fake, 2, TEXT("norm8_after")) == FColor(127, 127, 127, 255)
            && LdrPixel(*Fake, 2, TEXT("colorized_after")) == FColor(0, 60, 0, 255)
            && HdrPixel(*Fake, 2, TEXT("rgb_after")) == FLinearColor(0.5f, 1.0f, 2.0f, 1.0f));
        return true;
    }

    bool FlowSettingsAreTheCaptures(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_settings"));
        UTestQueuedFlowSensor* S = Make<FFlowKit>(Fx, { Fake.Name }, TEXT("Settings"));
        if (!Ready(Test, *S)) { return false; }
        S->Outputs = { FOpticalFlowOutputConfig(true, TEXT("raw"), EOpticalFlowOutputType::FlowRawEXR) };
        ChangeWhileInFlight(*S, [](UTestQueuedFlowSensor& F)
        {
            F.Outputs[0].Subfolder = TEXT("raw_after");
            F.Config.MaxFlow = 1.0f;   // the material has the old one until the next initialization, so every frame does
        });
        Test.TestEqual(TEXT("frames 0 and 1 under the folder of their capture, frame 2 under the new one"), FrameRecords(*Fake),
            FString(TEXT("0:raw 0:metadata 1:raw 1:metadata 2:raw_after 2:metadata")));
        Test.TestTrue(TEXT("every frame decoded with the MaxFlow its material had"),
            HdrPixel(*Fake, 0, TEXT("raw")) == FLinearColor(2.0f, 1.0f, 0.0f, 1.0f)
            && HdrPixel(*Fake, 1, TEXT("raw")) == FLinearColor(2.0f, 1.0f, 0.0f, 1.0f)
            && HdrPixel(*Fake, 2, TEXT("raw_after")) == FLinearColor(2.0f, 1.0f, 0.0f, 1.0f));

        // The raster: frame 3 is captured at W x H, and the properties then say another size at its gather.
        S->Outputs = { FOpticalFlowOutputConfig(true, TEXT("flo"), EOpticalFlowOutputType::FlowFLO) };
        S->PerformCapture(Timing(3));
        S->ImageWidth = 2 * W;
        S->ImageHeight = 2 * H;
        FReadbackFrame Tick;
        Tick.Frame = 3;
        Tick.TimingInfo = Timing(4);
        Test.TestTrue(TEXT("frame 3 was gathered"), S->GatherAndSubmitFrameForTest(Tick));
        S->FlushFrameWorkerForTest();
        S->ImageWidth = W;
        S->ImageHeight = H;
        const FSensorOutputRecord* Flo = Find(*Fake, 3, TEXT("flo"));
        if (Test.TestNotNull(TEXT("frame 3's .flo"), Flo) && Test.TestTrue(TEXT("...is a binary record"), Flo->GetKind() == ESensorRecordKind::Binary))
        {
            TArray<float> FlowX, FlowY;
            FlowX.Init(0.0f, W * H);
            FlowY.Init(0.0f, W * H);
            FlowX[0] = 2.0f;
            FlowY[0] = 1.0f;
            Test.TestTrue(TEXT("...with the header and the pixels of the raster it was captured at"),
                Flo->Payload->GetBinary() == UOpticalFlowSensor::EncodeFlo(FlowX, FlowY, W, H));
        }

        // Frame 4 is CAPTURED with another size written on the running sensor: its camera says that size, its pixels
        // land at the render target's. The file holds what landed, and reads nothing past it.
        S->ImageWidth = 2 * W;
        S->ImageHeight = 2 * H;
        S->Queued.LandedRaster = FIntPoint(W, H);
        S->PerformCapture(Timing(4));
        Tick.Frame = 4;
        Tick.TimingInfo = Timing(5);
        Test.TestTrue(TEXT("frame 4 was gathered"), S->GatherAndSubmitFrameForTest(Tick));
        S->FlushFrameWorkerForTest();
        S->ImageWidth = W;
        S->ImageHeight = H;
        const FSensorOutputRecord* Landed = Find(*Fake, 4, TEXT("flo"));
        if (Test.TestNotNull(TEXT("frame 4's .flo"), Landed) && Landed->GetKind() == ESensorRecordKind::Binary)
        {
            constexpr int32 HeaderBytes = 12;
            constexpr int32 BytesPerPixel = 2 * sizeof(float);
            const TArray<uint8>& Bytes = Landed->Payload->GetBinary();
            int32 Header[3] = {};
            if (Test.TestEqual(TEXT("...as many bytes as pixels landed"), Bytes.Num(), HeaderBytes + W * H * BytesPerPixel))
            {
                FMemory::Memcpy(Header, Bytes.GetData(), HeaderBytes);
                Test.TestTrue(TEXT("...its header the landed raster"), Header[1] == W && Header[2] == H);
            }
        }
        return true;
    }

    template <typename Kit>
    bool NoCopyIsLost(FAutomationTestBase& Test)
    {
        Test.AddExpectedErrorPlain(Kit::NoCopyError(), EAutomationExpectedErrorFlags::Contains, 1);
        Test.AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_no_copy"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("NoCopy"));
        if (!Ready(Test, *S)) { return false; }
        S->Queued.LoseOwnCopyOf = { 1 };
        for (int64 Frame = 0; Frame < 3; ++Frame) { S->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 3; ++Frame) { S->Queued.Land(Frame); }
        S->OnRecordingSessionEnded();
        Test.TestEqual(TEXT("frames 0 and 2 are written, nothing of frame 1"), FrameRecords(*Fake), WholeFrames(*S, { 0, 2 }));
        const FReadbackRendezvous::FStats& Stats = S->GetRendezvous().GetStats();
        Test.TestEqual(TEXT("two exported"), Stats.FramesExported, int64(2));
        Test.TestEqual(TEXT("one refused"), Stats.FramesRefusedAtExport, int64(1));
        Test.TestEqual(TEXT("...and unaccounted"), S->GetRendezvous().FramesUnaccounted(), int64(1));
        return true;
    }

    template <typename Kit>
    bool LiveViewSamePixels(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_live_view"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("LiveView"), ESensorControlMode::Manual, /*bLiveView*/ true);
        if (!Ready(Test, *S) || !Test.TestTrue(TEXT("precondition: a live view target"), S->IsVisualizationEnabled())) { return false; }

        S->PerformCapture(Timing(0));
        S->Queued.Land(0);
        S->PerformCapture(Timing(1));   // gathers frame 0
        S->FlushFrameWorkerForTest();
        const FSensorOutputRecord* Colorized = Find(*Fake, 0, TEXT("raw_colorized"));
        if (!Test.TestNotNull(TEXT("frame 0's colorized image"), Colorized)
            || !Test.TestEqual(TEXT("frame 0's delivery uploaded the live view once"), S->Queued.Uploaded.Num(), 1)) { return false; }
        Test.TestTrue(TEXT("...the colorized output's payload itself: made once"), &S->Queued.Uploaded[0].Get() == Colorized->Payload.Get());
        const TArray<FColor> Expected = Colorized->Payload->GetLdr();
        Test.TestTrue(TEXT("...a picture with its moving or near pixel apart from the rest"), Expected.Num() == W * H && Expected[0] != Expected[1]);

        Kit::DropColorized(*S);
        S->PerformCapture(Timing(2));   // the first capture without the colorized output
        S->Queued.Land(1);
        S->Queued.Land(2);
        S->PerformCapture(Timing(3));
        S->FlushFrameWorkerForTest();
        S->PerformCapture(Timing(4));
        S->FlushFrameWorkerForTest();
        Test.TestNull(TEXT("precondition: frame 2 has no colorized image"), Find(*Fake, 2, TEXT("raw_colorized")));
        Test.TestNotNull(TEXT("precondition: frame 2 was delivered"), Find(*Fake, 2, TEXT("raw")));
        if (Test.TestEqual(TEXT("frames 1 and 2 uploaded the live view too"), S->Queued.Uploaded.Num(), 3))
        {
            Test.TestTrue(TEXT("...the same pixels without the colorized output"), S->Queued.Uploaded[2]->GetLdr() == Expected);
        }

        S->bEnableVisualizationRT = false;
        S->Queued.Land(3);
        S->PerformCapture(Timing(5));
        S->FlushFrameWorkerForTest();
        Test.TestNotNull(TEXT("frame 3 was delivered"), Find(*Fake, 3, TEXT("raw")));
        Test.TestEqual(TEXT("...and uploaded nothing: the live view is off"), S->Queued.Uploaded.Num(), 3);
        return true;
    }

    template <typename Kit>
    bool UnderPoisonedRecycler(FAutomationTestBase& Test)
    {
        constexpr int32 Side = 512;
        constexpr int32 N = Side * Side;
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_flow_poison"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Poison"), ESensorControlMode::Manual, /*bLiveView*/ true, Side, Side);
        if (!Ready(Test, *S)) { return false; }
        Kit::AllOutputs(*S);

        /** One frame written whole; each output's payload bytes, then the live view's. */
        auto Run = [S, &Fake](int64 Frame)
        {
            S->PerformCapture(Timing(Frame));
            FReadbackFrame Tick;
            Tick.Frame = Frame;
            Tick.TimingInfo = Timing(Frame);
            S->GatherAndSubmitFrameForTest(Tick);
            S->FlushFrameWorkerForTest();
            TArray<TArray<uint8>> All;
            auto Add = [&All](const FSensorPayload& P)
            {
                TArray<uint8>& B = All.AddDefaulted_GetRef();
                switch (P.GetKind())
                {
                    case ESensorRecordKind::LdrImage: B.Append(reinterpret_cast<const uint8*>(P.GetLdr().GetData()), P.GetLdr().Num() * sizeof(FColor)); break;
                    case ESensorRecordKind::HdrImage: B.Append(reinterpret_cast<const uint8*>(P.GetHdr().GetData()), P.GetHdr().Num() * sizeof(FLinearColor)); break;
                    case ESensorRecordKind::Binary: B = P.GetBinary(); break;
                    default: break;
                }
            };
            for (const FSensorOutputRecord& R : Fake->Records)
            {
                if (R.Channel != TEXT("metadata")) { Add(*R.Payload); }
            }
            if (S->Queued.Uploaded.Num() > 0) { Add(S->Queued.Uploaded.Last().Get()); }
            Fake->Records.Reset();
            S->Queued.Uploaded.Reset();
            return All;
        };
        auto TakesReused = []()
        {
            return RS::RecycledArrays::GetKeyStats<FColor>(N).TakesReused + RS::RecycledArrays::GetKeyStats<FLinearColor>(N).TakesReused
                + RS::RecycledArrays::GetKeyStats<float>(N).TakesReused;
        };
        constexpr int32 FloBytes = 12 + N * 8;

        TArray<TArray<uint8>> Want;
        {
            // NOTE: the reference takes ZERO-FILLED arrays, not an empty recycler, whose allocator may hand back poisoned
            // blocks freed by an earlier reset (CameraRgbOnWorkerTests.cpp, UnderPoisonedRecycler, says it in full).
            RealisticSensorsTests::FScopedRecycler Zeroed(/*bPoison*/ false);
            if (!Test.TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays is 0"), Zeroed.bPoisonFound)) { return false; }
            RealisticSensorsTests::PreloadRecyclerZeroed<FColor>(N, 5);
            RealisticSensorsTests::PreloadRecyclerZeroed<FLinearColor>(N, 4);
            RealisticSensorsTests::PreloadRecyclerZeroed<float>(N, 3);
            RealisticSensorsTests::PreloadRecyclerZeroed<uint8>(FloBytes, 1);
            Want = Run(0);
            Test.TestTrue(TEXT("[zeroed] recycled arrays were taken (else this proves nothing)"), TakesReused() >= 4);
        }
        Test.TestEqual(TEXT("[zeroed] every output and the live view"), Want.Num(), S->Outputs.Num() + 1);
        {
            RealisticSensorsTests::FScopedRecycler Poisoned(/*bPoison*/ true);
            if (!Test.TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays is 1"), Poisoned.bPoisonFound)) { return false; }
            RealisticSensorsTests::PreloadRecycler<FColor>(N, 5);
            RealisticSensorsTests::PreloadRecycler<FLinearColor>(N, 4);
            RealisticSensorsTests::PreloadRecycler<float>(N, 3);
            RealisticSensorsTests::PreloadRecycler<uint8>(FloBytes, 1);
            const TArray<TArray<uint8>> Got = Run(1);
            Test.TestTrue(TEXT("[poisoned] recycled arrays were taken (else this proves nothing)"), TakesReused() >= 4);
            Test.TestTrue(TEXT("[poisoned] every payload's bytes as with the recycler zeroed"), Got == Want);
        }
        return true;
    }

    // ------------------------------------------------------------------------
    // Depth alone
    // ------------------------------------------------------------------------

    /** Frame's depth_stats in Sink, as "min..max"; "<none>" without them. */
    FString DepthStatsOf(const FRecordingSink& Sink, int64 Frame)
    {
        const FSensorOutputRecord* Meta = Find(Sink, Frame, TEXT("metadata"));
        const TSharedPtr<FJsonObject> Root = Meta ? ParseJson(*Meta) : nullptr;
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        if (!Root.IsValid() || !Root->TryGetObjectField(TEXT("depth_stats"), Stats)) { return TEXT("<none>"); }
        return FString::Printf(TEXT("%g..%g"), NumberOr(*Stats, TEXT("detected_min_depth")), NumberOr(*Stats, TEXT("detected_max_depth")));
    }

    bool KeptRangeCrossesFramesInOrder(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_kept_range"));
        UTestQueuedDepthSensor* S = Make<FDepthKit>(Fx, { Fake.Name }, TEXT("KeptRange"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };
        // Frame 0 spans 200..400 cm, frame 2 100..900 cm; every other frame is flat at 300 cm.
        S->Queued.PixelAt = [](int64 Frame, int32 Index)
        {
            const float Depth = Frame == 0 ? (Index == 0 ? 200.0f : 400.0f) : Frame == 2 ? (Index == 0 ? 100.0f : 900.0f) : 300.0f;
            return FLinearColor(0.1f, 0.1f, 0.1f, Depth);
        };

        for (int64 Frame = 0; Frame < 4; ++Frame) { S->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 4; ++Frame) { S->Queued.Land(Frame); }
        S->Queued.HoldFrame = 0;
        for (int64 Frame = 4; S->Queued.Gathered.Num() < 4 && Frame < 8; ++Frame) { S->PerformCapture(Timing(Frame)); }
        if (!Test.TestEqual(TEXT("precondition: four frames in the worker, the first held"), S->GetFrameWorkerForTest()->NumInFlight(), 4)) { return false; }
        S->Queued.HoldRelease->Open();
        if (!Test.TestTrue(TEXT("the frames finished computing"), WaitComputed(*S))) { return false; }
        Test.TestTrue(TEXT("the Blueprint values do not move before the delivery"), S->LastDetectedMinDepth == 0.0f && S->LastDetectedMaxDepth == 0.0f);
        S->FlushFrameWorkerForTest();

        Test.TestEqual(TEXT("frame 0: its own range"), DepthStatsOf(*Fake, 0), FString(TEXT("200..400")));
        Test.TestEqual(TEXT("frame 1, flat: frame 0's range"), DepthStatsOf(*Fake, 1), FString(TEXT("200..400")));
        Test.TestEqual(TEXT("frame 2: its own range"), DepthStatsOf(*Fake, 2), FString(TEXT("100..900")));
        Test.TestEqual(TEXT("frame 3, flat: frame 2's range"), DepthStatsOf(*Fake, 3), FString(TEXT("100..900")));
        Test.TestTrue(TEXT("the Blueprint values are the last delivered frame's"), S->LastDetectedMinDepth == 100.0f && S->LastDetectedMaxDepth == 900.0f);

        // Neither a shutdown nor an initialization resets the range (nor the two properties).
        static_cast<ISensorInterface*>(S)->ShutdownSensor();
        S->InitializeSensor();
        if (!Ready(Test, *S)) { return false; }
        S->Queued.FakeQueue.Entries.Reset();
        S->PerformCapture(Timing(20));
        S->Queued.Land(20);
        S->PerformCapture(Timing(21));
        S->FlushFrameWorkerForTest();
        Test.TestEqual(TEXT("a flat first frame after a new initialization: still frame 2's range"), DepthStatsOf(*Fake, 20), FString(TEXT("100..900")));
        return true;
    }

    bool RangeErrorOncePerSession(FAutomationTestBase& Test)
    {
        // Each with the range its frame was captured with; exactly one of each.
        for (const TCHAR* Said : { TEXT("Config.MinDepth = 500 and Config.MaxDepth = 100"), TEXT("Config.MinDepth = 600 and Config.MaxDepth = 100"),
            TEXT("Config.MinDepth = 700 and Config.MaxDepth = 100") })
        {
            Test.AddExpectedErrorPlain(Said, EAutomationExpectedErrorFlags::Contains, 1);
        }
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth_range_error"));
        UTestQueuedDepthSensor* S = Make<FDepthKit>(Fx, { Fake.Name }, TEXT("RangeError"));
        if (!Ready(Test, *S)) { return false; }
        const float GoodMax = S->Config.MaxDepth;
        auto SetRange = [S](float Min, float Max) { S->Config.MinDepth = Min; S->Config.MaxDepth = Max; };

        // Before any session: gathered, and delivered by the session's start.
        SetRange(500.0f, 100.0f);
        S->PerformCapture(Timing(0));
        S->Queued.Land(0);
        SetRange(0.0f, GoodMax);
        S->PerformCapture(Timing(1));
        S->OnRecordingSessionStarted();
        Test.TestEqual(TEXT("the session's start delivered frame 0 without its colorized image"), FrameRecords(*Fake), FString(TEXT("0:raw 0:metadata")));
        S->Queued.FakeQueue.Entries.Reset();   // frame 1 belongs to no session

        auto Session = [S, &SetRange, GoodMax](int64 First, float Min)
        {
            SetRange(Min, 100.0f);
            S->PerformCapture(Timing(First));
            S->PerformCapture(Timing(First + 1));
            SetRange(0.0f, GoodMax);   // good again before either is gathered
            S->Queued.Land(First);
            S->Queued.Land(First + 1);
            S->OnRecordingSessionEnded();
        };
        Fake->Records.Reset();
        Session(10, 600.0f);   // two frames, one Error
        Test.TestEqual(TEXT("both frames written raw, neither colorized"), FrameRecords(*Fake), FString(TEXT("10:raw 10:metadata 11:raw 11:metadata")));
        S->OnRecordingSessionStarted();
        Session(20, 700.0f);
        return true;
    }
}

// ----------------------------------------------------------------------------

/** One check of both sensors: RealisticSensors.Depth.OnWorker.<Leaf> and RealisticSensors.OpticalFlow.OnWorker.<Leaf>. */
#define RS_DEPTH_FLOW_TEST(Leaf, DepthRun, FlowRun) \
    IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDepthOnWorker##Leaf##Test, "RealisticSensors.Depth.OnWorker." #Leaf, DepthFlowOnWorker::TestFlags) \
    bool FRSDepthOnWorker##Leaf##Test::RunTest(const FString& Parameters) { return DepthFlowOnWorker::DepthRun(*this); } \
    IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowOnWorker##Leaf##Test, "RealisticSensors.OpticalFlow.OnWorker." #Leaf, DepthFlowOnWorker::TestFlags) \
    bool FRSFlowOnWorker##Leaf##Test::RunTest(const FString& Parameters) { return DepthFlowOnWorker::FlowRun(*this); }

#define RS_DEPTH_FLOW_TEST_SHARED(Leaf) RS_DEPTH_FLOW_TEST(Leaf, Leaf<DepthFlowOnWorker::FDepthKit>, Leaf<DepthFlowOnWorker::FFlowKit>)

RS_DEPTH_FLOW_TEST_SHARED(DeliveredInOrder)
RS_DEPTH_FLOW_TEST_SHARED(SynchronousDeliversInside)
RS_DEPTH_FLOW_TEST_SHARED(SessionEndDeliversEverything)
RS_DEPTH_FLOW_TEST_SHARED(FullWorkerLosesNothing)
RS_DEPTH_FLOW_TEST_SHARED(DropReleasesTheCopy)
RS_DEPTH_FLOW_TEST(SettingsAreTheCaptures, DepthSettingsAreTheCaptures, FlowSettingsAreTheCaptures)
RS_DEPTH_FLOW_TEST_SHARED(NoCopyIsLost)
RS_DEPTH_FLOW_TEST_SHARED(LiveViewSamePixels)
RS_DEPTH_FLOW_TEST_SHARED(UnderPoisonedRecycler)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDepthOnWorkerKeptRangeTest, "RealisticSensors.Depth.OnWorker.KeptRangeCrossesFramesInOrder", DepthFlowOnWorker::TestFlags)
bool FRSDepthOnWorkerKeptRangeTest::RunTest(const FString& Parameters) { return DepthFlowOnWorker::KeptRangeCrossesFramesInOrder(*this); }

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDepthOnWorkerRangeErrorTest, "RealisticSensors.Depth.OnWorker.RangeErrorOncePerSession", DepthFlowOnWorker::TestFlags)
bool FRSDepthOnWorkerRangeErrorTest::RunTest(const FString& Parameters) { return DepthFlowOnWorker::RangeErrorOncePerSession(*this); }

#undef RS_DEPTH_FLOW_TEST_SHARED
#undef RS_DEPTH_FLOW_TEST

#endif // WITH_DEV_AUTOMATION_TESTS
