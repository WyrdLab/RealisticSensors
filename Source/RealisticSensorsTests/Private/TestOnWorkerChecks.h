// The checks every sensor on the shared frame pipeline passes the same way (RS ADR-0049): its frames computed by a pool
// thread and delivered at its next capture change nothing but WHEN a frame's records reach the sinks. Each is a template
// over a KIT, what differs between the sensors, and is run as one automation test per sensor
// (Tests/DepthFlowOnWorkerTests.cpp, Tests/ThermalOnWorkerTests.cpp, Tests/FramePipelineTests.cpp,
// Tests/CubeOnWorkerTests.cpp, whose headers say what each check pins).
//
// A kit gives:
//   FSensor          the sensor, with FTestQueuedCapture's seams as `Queued` (TestPolledSensors.h), GetRendezvous(),
//                    GetFramePipelineForTest() and HoldsOwnCopy(Frame). A camera sensor, or a USensorBase
//   Name()           its folder; NoCopyError() what its gather logs for frame 1 without the sensor's own copy
//   Configure(S)     its settings before the initialization (a sensor that is no camera: its raster too)
// and for LiveViewSamePixels and UnderPoisonedRecycler, which are a camera sensor's alone:
//   Configure(S)     at least the outputs "raw_colorized" (first; the live view's very pixels, with pixel 0 apart from
//                    the rest) and "raw"; DropColorized(S) removes the first
//   AllOutputs(S)    every output type, for the recycler check, and how many whole-picture arrays of each type that
//                    frame takes at most (LdrArrays, HdrArrays, FloatArrays)
#pragma once

#include <type_traits>
#include "CoreMinimal.h"
#include "Async/Async.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "TestFrameWorkerOwner.h"
#include "TestPolledSensors.h"
#include "TestRecycledArrays.h"
#include "TestSinkFakes.h"
#include "TestWorldHelpers.h"

namespace OnWorkerChecks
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

    inline FSensorTimingInfo Timing(int64 Frame, bool bSynchronous = false)
    {
        FSensorTimingInfo T = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
        T.bSynchronous = bSynchronous;
        return T;
    }

    inline FString Folder(const TCHAR* Sensor, const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("OnWorker") / Sensor / Leaf);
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
        if constexpr (std::is_base_of_v<UCameraSensorBase, typename Kit::FSensor>)
        {
            S->ImageWidth = Width;
            S->ImageHeight = Height;
            S->bEnableVisualizationRT = bLiveView;
        }
        Kit::Configure(*S);
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        if (Mode == ESensorControlMode::Manual)
        {
            static_cast<ISensorInterface*>(S)->InitializeSensor();   // public there; the flow sensor's is not
        }
        return S;
    }

    template <typename SensorType>
    bool Ready(FAutomationTestBase& Test, const SensorType& S)
    {
        return Test.TestTrue(TEXT("precondition: initialized, with a frame worker"), S.IsInitialized() && S.GetFramePipelineForTest().GetFrameWorkerForTest());
    }

    template <typename SensorType>
    bool WaitComputed(const SensorType& S)
    {
        const FSensorFrameWorker* Worker = S.GetFramePipelineForTest().GetFrameWorkerForTest();
        return Worker && FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Worker, SafetySeconds);
    }

    inline TSharedPtr<FJsonObject> ParseJson(const FSensorOutputRecord& R)
    {
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(R.Payload->GetText()), Root);
        return Root;
    }

    inline const FSensorOutputRecord* Find(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel)
    {
        return Sink.Records.FindByPredicate([Frame, Channel](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == Channel;
        });
    }

    /** Sink's per-frame records in arrival order, as "0:raw 0:metadata 1:raw". */
    inline FString FrameRecords(const FRecordingSink& Sink)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame()) { Out.Add(FString::Printf(TEXT("%lld:%s"), R.FrameNumber, *R.Channel)); }
        }
        return FString::Join(Out, TEXT(" "));
    }

    /** The image channels of one frame of S, in the order they are written: its Outputs'. */
    template <typename SensorType>
    TArray<FString> ChannelsOf(const SensorType& S)
    {
        TArray<FString> Out;
        if constexpr (std::is_base_of_v<USceneCaptureCubeSensor, SensorType>)
        {
            for (const TCHAR* Face : { TEXT("PosX"), TEXT("NegX"), TEXT("PosY"), TEXT("NegY"), TEXT("PosZ"), TEXT("NegZ") })
            {
                Out.Add(FString::Printf(TEXT("%s_%s"), *S.Outputs.Subfolder, Face));
            }
        }
        else
        {
            for (const auto& Output : S.Outputs) { Out.Add(Output.Subfolder); }
        }
        return Out;
    }

    /** What FrameRecords gives for Frames written whole, in order, with S's Outputs as they are. */
    template <typename SensorType>
    FString WholeFrames(const SensorType& S, const TArray<int64>& Frames)
    {
        TArray<FString> Out;
        for (const int64 Frame : Frames)
        {
            for (const FString& Channel : ChannelsOf(S)) { Out.Add(FString::Printf(TEXT("%lld:%s"), Frame, *Channel)); }
            Out.Add(FString::Printf(TEXT("%lld:metadata"), Frame));
        }
        return FString::Join(Out, TEXT(" "));
    }

    inline double NumberOr(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, double Missing = -999.0)
    {
        double V = Missing;
        if (Obj.IsValid()) { Obj->TryGetNumberField(Key, V); }
        return V;
    }

    /** The first pixel of Frame's 8-bit image in Channel; transparent black when there is none. */
    inline FColor LdrPixel(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel, int32 Index = 0)
    {
        const FSensorOutputRecord* R = Find(Sink, Frame, Channel);
        return R && R->GetKind() == ESensorRecordKind::LdrImage && R->Payload->GetLdr().IsValidIndex(Index)
            ? R->Payload->GetLdr()[Index] : FColor(0, 0, 0, 0);
    }

    /** As LdrPixel, of a float image; (-999, ...) when there is none. */
    inline FLinearColor HdrPixel(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel, int32 Index = 0)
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
        return S.GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight() == 8 && S.Queued.Gathered.Num() == 8;
    }

    template <typename Kit>
    bool DeliveredInOrder(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_order"));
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
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_sync"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Synchronous"));
        if (!Ready(Test, *S)) { return false; }
        S->Queued.bSynchronousFlushLands = true;
        S->PerformCapture(Timing(0, /*bSynchronous*/ true));
        Test.TestEqual(TEXT("the synchronous frame is out, whole, when the capture returns"), FrameRecords(*Fake), WholeFrames(*S, { 0 }));
        Test.TestEqual(TEXT("nothing is left in the worker"), S->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
        return true;
    }

    template <typename Kit>
    bool SessionEndDeliversEverything(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_session_end"));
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
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_cap"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Cap"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };
        if (!Test.TestTrue(TEXT("precondition: the worker is full"), FillWorker(*S))) { return false; }
        Test.TestEqual(TEXT("nothing emitted yet"), Fake->Records.Num(), 0);

        // Frame 8's gather finds the worker full: the game thread waits for frame 0, which a helper lets go once it sees
        // the wait, or after SafetySeconds, so a broken run fails instead of hanging.
        S->Queued.Land(8);
        const FSensorFrameWorker* Worker = S->GetFramePipelineForTest().GetFrameWorkerForTest();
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
        Test.TestEqual(TEXT("one wait counted"), S->GetFramePipelineForTest().GetFrameWorkerWaitStats().Waits, int64(1));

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
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_drop"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Drop"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };
        static_cast<ISensorInterface*>(S)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);   // as a session's driver does
        if (!Test.TestTrue(TEXT("precondition: the worker is full"), FillWorker(*S))) { return false; }

        S->Queued.Land(8);
        S->PerformCapture(Timing(9));   // decides frame 8 while the worker is full
        Test.TestEqual(TEXT("frame 8 was not gathered"), S->Queued.Gathered.Num(), 8);
        Test.TestEqual(TEXT("counted as dropped by the policy"), S->GetRendezvous().GetStats().FramesDroppedByPolicy, int64(1));
        Test.TestFalse(TEXT("the pipeline's capture-time copy of frame 8 is released"), S->GetFramePipelineForTest().HoldsFrameSettingsForTest(8));
        Test.TestFalse(TEXT("...and the sensor's own"), S->HoldsOwnCopy(8));
        Test.TestTrue(TEXT("frame 9, captured and not decided, keeps both"), S->GetFramePipelineForTest().HoldsFrameSettingsForTest(9) && S->HoldsOwnCopy(9));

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

    template <typename Kit>
    bool NoCopyIsLost(FAutomationTestBase& Test)
    {
        Test.AddExpectedErrorPlain(Kit::NoCopyError(), EAutomationExpectedErrorFlags::Contains, 1);
        Test.AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_no_copy"));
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
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_live_view"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("LiveView"), ESensorControlMode::Manual, /*bLiveView*/ true);
        if (!Ready(Test, *S) || !Test.TestTrue(TEXT("precondition: a live view target"), S->IsVisualizationEnabled())) { return false; }

        S->PerformCapture(Timing(0));
        S->Queued.Land(0);
        S->PerformCapture(Timing(1));   // gathers frame 0
        S->GetFramePipelineForTest().FlushFrameWorker();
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
        S->GetFramePipelineForTest().FlushFrameWorker();
        S->PerformCapture(Timing(4));
        S->GetFramePipelineForTest().FlushFrameWorker();
        Test.TestNull(TEXT("precondition: frame 2 has no colorized image"), Find(*Fake, 2, TEXT("raw_colorized")));
        Test.TestNotNull(TEXT("precondition: frame 2 was delivered"), Find(*Fake, 2, TEXT("raw")));
        if (Test.TestEqual(TEXT("frames 1 and 2 uploaded the live view too"), S->Queued.Uploaded.Num(), 3))
        {
            Test.TestTrue(TEXT("...the same pixels without the colorized output"), S->Queued.Uploaded[2]->GetLdr() == Expected);
        }

        S->bEnableVisualizationRT = false;
        S->Queued.Land(3);
        S->PerformCapture(Timing(5));
        S->GetFramePipelineForTest().FlushFrameWorker();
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
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_on_worker_poison"));
        auto* S = Make<Kit>(Fx, { Fake.Name }, TEXT("Poison"), ESensorControlMode::Manual, /*bLiveView*/ true, Side, Side);
        if (!Ready(Test, *S)) { return false; }
        Kit::AllOutputs(*S);

        /** One frame written whole; each output's payload bytes, then the live view's. */
        auto Run = [S, &Fake](int64 Frame)
        {
            S->PerformCapture(Timing(Frame));
            S->Queued.Land(Frame);
            S->OnRecordingSessionEnded();   // gathers it with every pass that landed, and delivers it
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
            RealisticSensorsTests::PreloadRecyclerZeroed<FColor>(N, Kit::LdrArrays);
            RealisticSensorsTests::PreloadRecyclerZeroed<FLinearColor>(N, Kit::HdrArrays);
            RealisticSensorsTests::PreloadRecyclerZeroed<float>(N, Kit::FloatArrays);
            RealisticSensorsTests::PreloadRecyclerZeroed<uint8>(FloBytes, 1);
            Want = Run(0);
            Test.TestTrue(TEXT("[zeroed] recycled arrays were taken (else this proves nothing)"), TakesReused() >= 4);
        }
        Test.TestEqual(TEXT("[zeroed] every output and the live view"), Want.Num(), S->Outputs.Num() + 1);
        {
            RealisticSensorsTests::FScopedRecycler Poisoned(/*bPoison*/ true);
            if (!Test.TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays is 1"), Poisoned.bPoisonFound)) { return false; }
            RealisticSensorsTests::PreloadRecycler<FColor>(N, Kit::LdrArrays);
            RealisticSensorsTests::PreloadRecycler<FLinearColor>(N, Kit::HdrArrays);
            RealisticSensorsTests::PreloadRecycler<float>(N, Kit::FloatArrays);
            RealisticSensorsTests::PreloadRecycler<uint8>(FloBytes, 1);
            const TArray<TArray<uint8>> Got = Run(1);
            Test.TestTrue(TEXT("[poisoned] recycled arrays were taken (else this proves nothing)"), TakesReused() >= 4);
            Test.TestTrue(TEXT("[poisoned] every payload's bytes as with the recycler zeroed"), Got == Want);
        }
        return true;
    }
}
