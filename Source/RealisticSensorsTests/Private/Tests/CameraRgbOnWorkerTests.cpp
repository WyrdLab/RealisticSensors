// The RGB sensor's frames are computed on the camera base's frame worker (testbed perf 3d, step 4): the rendezvous's
// export GATHERS a frame on the game thread (its readback polled, its settings copies taken), a pool thread computes
// its image and live-view pixels, and the game thread DELIVERS it (emits, live view, metadata) at the start of the
// sensor's next capture, or wherever the worker is flushed.
//
// PURPOSE
// Moving the per-pixel work off the game thread must change nothing but WHEN a frame's records reach the sinks: one
// capture later. Every place the old in-tick export relied on "a polled frame is already out" now flushes the
// worker first, and the frame keeps the settings and identity of its capture all the way to the sinks.
//
//   CameraSensor.RgbOnWorker.DeliveredInOrder
//       Frames 0 and 1 are gathered by one capture (frame 0's computing held), frame 2 by the next: nothing is
//       emitted at their gather, nor while frame 0 is held (1 and 2 wait behind it); the capture after they finished
//       delivers 0, 1, 2 in that order, each image before its metadata.
//   CameraSensor.RgbOnWorker.SynchronousDeliversInside
//       A synchronous capture's frame is emitted before PerformCapture returns, and nothing is left in the worker.
//   CameraSensor.RgbOnWorker.SessionEndDeliversEverything
//       A controller session (Group): one frame in the worker and two still in the readback queue when it stops.
//       All three are emitted with the session's key, before the session-end sensor_config.json and before the
//       sinks are told the session ended; that config's session_stats count all three exported.
//   CameraSensor.RgbOnWorker.PathChangeDeliversUnderOldPath
//       A frame in the worker when the export path changes is emitted by OnExportPathChanged, stamped with the
//       folder it was captured under.
//   CameraSensor.RgbOnWorker.FrameCounterDeliversOldNumbers
//       A frame in the worker when SetFrameCounter resets the numbering is emitted by that call, under its own
//       frame number.
//   CameraSensor.RgbOnWorker.TeardownDelivers
//       A frame in the worker when the sensor shuts down is emitted by ShutdownSensor.
//   CameraSensor.RgbOnWorker.SessionStartDeliversFirst
//       A frame in the worker when a session opens (gathered outside it) is emitted by OnRecordingSessionStarted
//       before the session's sensor_config.json, and before the account it was counted in is zeroed.
//   CameraSensor.RgbOnWorker.NothingLandedCountsExported
//       A frame the rendezvous decides whose poll finds nothing is gathered with no computing: nothing is submitted
//       or emitted, and it counts as exported, as the in-tick export that found no data always did.
//   CameraSensor.RgbOnWorker.CapWaitLosesNothing
//       Eight frames fill the worker (frame 0 held); the ninth gather waits (the game thread blocks until frame 0
//       finishes, delivers it, counts one wait) instead of losing a frame. All ten frames are emitted, in order;
//       nothing dropped, nothing unaccounted.
//   CameraSensor.RgbOnWorker.SettingChangedAfterGather
//       Frame 0 is gathered, then its sinks, folder, Outputs and metadata switch change before its delivery: it is
//       still written with the ones of its capture.
//   CameraSensor.RgbOnWorker.DestroyedMidCompute
//       The sensor destroyed (garbage-collected) while its frame is mid-compute: no crash, nothing emitted, the
//       computing finishes on its own once released.
//   CameraSensor.RgbOnWorker.LiveViewSamePixels
//       An HDR capture written as EXR with the live view on: the live view gets the frame's tonemap
//       (FPixelProcessingUtils::ExtractRGBFromHDR at auto exposure), the
//       image the HDR pixels (the landed RGBA16f bytes, widened on the worker). With the live view switched off between gather and delivery, nothing is uploaded.
//   CameraSensor.RgbOnWorker.HdrToneMapOnce
//       An HDR capture written as PNG with the live view on: the image and the live view are ONE payload (one
//       tonemap, where the export and the live view each ran it), and its bytes are the tonemap's.
//   CameraSensor.RgbOnWorker.ComputeLdr
//       USceneCaptureSensor::ComputeFrame on landed LDR bytes: the image is the pixels as they came back, and the live view
//       shares its payload; with the live view off there is none; with the output off there is no image but the live
//       view. An HDR frame with the output off and the live view on gets the tonemap.
//   CameraSensor.RgbOnWorker.UnderPoisonedRecycler
//       USceneCaptureSensor::ComputeFrame at 512x512 (every array it takes big enough to be recycled): an LDR frame
//       written with the live view, and RGBA16f frames written as PNG with the live view, as EXR with the live view,
//       and not written with the live view on. With the recycler holding arrays of every size the frame takes, filled
//       with the poison byte (rs.Debug.PoisonRecycledArrays), every record's and the live view's bytes equal those
//       made with it holding the same arrays filled with zeros (what fresh pages gave), and recycled arrays were
//       taken in both runs (else it proves nothing).
//
// WHAT IS DRIVEN
// The real capture, gather, frame worker and delivery. The seams are UTestPolledRgbSensor's (TestPolledSensors.h):
// its readback queue and raw poll (under -nullrhi nothing lands), a gate that holds one frame's computing, and the
// payloads its deliveries upload to the live view. A test waits for the worker to finish by polling it
// (FRSFrameWorkerTestAccess::WaitUntilAllFinished), never by sleeping a fixed time. Every sink is a recording fake.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CameraSensor.RgbOnWorker;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "../TestFrameWorkerOwner.h"
#include "../TestRecycledArrays.h"
#include "Async/Async.h"
#include "Core/PixelProcessingUtils.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 W = 8;
    constexpr int32 H = 6;
    /** Bounds only a broken run: a correct worker finishes these frames in microseconds. */
    constexpr double SafetySeconds = 10.0;

    FString WorkerTestFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("RgbOnWorker") / Leaf);
    }

    FSensorTimingInfo WorkerTiming(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
    }

    /** An HDR RGB sensor listing Sinks under Folder, in Mode, writing EXR under "rgb", frame metadata on under
     *  "metadata", no config, no live view; initialized unless Group (its session initializes it). */
    UTestPolledRgbSensor* MakeWorkerRgb(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks,
        const FString& Folder, ESensorControlMode Mode = ESensorControlMode::Manual)
    {
        UTestPolledRgbSensor* Rgb = NewObject<UTestPolledRgbSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Rgb->GetCommonSettings();
        Common.ControlMode = Mode;
        Common.Sinks = Sinks;
        Common.OutputPath = Folder;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Common.MetadataSubfolder = TEXT("metadata");
        Rgb->ImageWidth = W;
        Rgb->ImageHeight = H;
        Rgb->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;   // HDR: the poll the test sensor fakes
        Rgb->Outputs.Subfolder = TEXT("rgb");
        Rgb->Outputs.Format = EImageExportFormat::EXR;
        Rgb->bEnableVisualizationRT = false;
        Fx.HostActor->AddInstanceComponent(Rgb);
        Rgb->RegisterComponent();
        if (Mode == ESensorControlMode::Manual)
        {
            Rgb->InitializeSensor();
        }
        return Rgb;
    }

    /** Wait until every frame in Rgb's worker has finished computing (not delivered). */
    bool WaitComputed(UTestPolledRgbSensor* Rgb)
    {
        const FSensorFrameWorker* Worker = Rgb->GetFramePipelineForTest().GetFrameWorkerForTest();
        return Worker && FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Worker, SafetySeconds);
    }

    bool IsImage(const FSensorOutputRecord& R)
    {
        return R.GetKind() == ESensorRecordKind::LdrImage || R.GetKind() == ESensorRecordKind::HdrImage;
    }

    bool IsFrameMetadata(const FSensorOutputRecord& R)
    {
        return R.HasFrame() && R.Extension == TEXT("json") && R.GetKind() == ESensorRecordKind::Text;
    }

    /** The frame numbers of Sink's image records, in arrival order, as "0,1,2". */
    FString ImageFrames(const FRecordingSink& Sink)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (IsImage(R)) { Out.Add(LexToString(R.FrameNumber)); }
        }
        return FString::Join(Out, TEXT(","));
    }

    const FSensorOutputRecord* FindImage(const FRecordingSink& Sink, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Frame](const FSensorOutputRecord& R) { return R.FrameNumber == Frame && IsImage(R); });
    }

    const FSensorOutputRecord* FindMetadata(const FRecordingSink& Sink, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Frame](const FSensorOutputRecord& R) { return R.FrameNumber == Frame && IsFrameMetadata(R); });
    }

    int32 CountFrame(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records) { N += (R.HasFrame() && R.FrameNumber == Frame) ? 1 : 0; }
        return N;
    }

    /** The tonemap the export and the live view each ran on an HDR frame before the worker. */
    TArray<FColor> ToneMapped(const FLinearColor& Pixel)
    {
        TArray<FLinearColor> Hdr;
        Hdr.Init(Pixel, W * H);
        TArray<FColor> Ldr;
        FPixelProcessingUtils::ExtractRGBFromHDR(Hdr, Ldr, 0.0f);
        return Ldr;
    }

    /** Keeps how many records it held when the sinks were told the session ended. */
    class FEndCountingSink : public FRecordingSink
    {
    public:
        explicit FEndCountingSink(FName InName) : FRecordingSink(InName) {}
        virtual void OnSessionEnded(const FSensorSinkSession& Session) override
        {
            RecordsWhenEnded = Records.Num();
            FRecordingSink::OnSessionEnded(Session);
        }
        int32 RecordsWhenEnded = INDEX_NONE;
    };

    /** Opens Gate from another thread once the game thread is blocked in Worker, watching from when Entered opens
     *  (the test opens it right before the call) for SafetySeconds; then it opens Gate anyway, so a broken run fails
     *  instead of hanging. Get() is true when it saw the wait. */
    TFuture<bool> OpenWhenWaiting(const FSensorFrameWorker* Worker, const FRSFrameWorkerGateRef& Gate,
        const FRSFrameWorkerGateRef& Entered)
    {
        return Async(EAsyncExecution::Thread, [Worker, Gate, Entered]()
        {
            Entered->WaitUnbounded();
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
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerOrderTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.DeliveredInOrder", TestFlags)

bool FRSRgbOnWorkerOrderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_order"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("Order")));
    if (!TestTrue(TEXT("precondition: initialized, HDR, with a frame worker"),
        Rgb->IsInitialized() && Rgb->IsHDR() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    ON_SCOPE_EXIT { Rgb->HoldRelease->Open(); };

    for (int64 Frame = 0; Frame < 3; ++Frame) { Rgb->PerformCapture(WorkerTiming(Frame)); }
    for (int64 Frame = 0; Frame < 3; ++Frame) { Rgb->Land(Frame); }
    Rgb->HoldFrame = 0;
    Rgb->PerformCapture(WorkerTiming(3));   // three ready: a backlog, two gathered (0, 1)
    TestEqual(TEXT("frames 0 and 1 were gathered by one capture"), FString::JoinBy(Rgb->Gathered, TEXT(","), [](int64 F) { return LexToString(F); }), FString(TEXT("0,1")));
    TestEqual(TEXT("nothing is emitted at a frame's gather"), Fake->Records.Num(), 0);
    if (!TestTrue(TEXT("frame 0's computing is held"), Rgb->HoldStarted->Wait(SafetySeconds))) { return false; }

    Rgb->PerformCapture(WorkerTiming(4));   // gathers frame 2, behind the held frame 0
    TestEqual(TEXT("frame 2 was gathered by the next capture"), Rgb->Gathered.Num(), 3);
    TestEqual(TEXT("nothing is emitted while frame 0 is held: 1 and 2 wait behind it"), Fake->Records.Num(), 0);

    Rgb->HoldRelease->Open();
    if (!TestTrue(TEXT("the frames finished computing"), WaitComputed(Rgb))) { return false; }
    TestEqual(TEXT("finished frames wait for the next capture"), Fake->Records.Num(), 0);
    Rgb->PerformCapture(WorkerTiming(5));
    TestEqual(TEXT("the next capture delivers them in frame order"), ImageFrames(*Fake), FString(TEXT("0,1,2")));
    for (int64 Frame = 0; Frame < 3; ++Frame)
    {
        const int32 Image = Fake->Records.IndexOfByPredicate([Frame](const FSensorOutputRecord& R) { return R.FrameNumber == Frame && IsImage(R); });
        const int32 Meta = Fake->Records.IndexOfByPredicate([Frame](const FSensorOutputRecord& R) { return R.FrameNumber == Frame && IsFrameMetadata(R); });
        TestTrue(FString::Printf(TEXT("frame %lld: its image, then its metadata"), Frame), Image != INDEX_NONE && Meta > Image);
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerSynchronousTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.SynchronousDeliversInside", TestFlags)

bool FRSRgbOnWorkerSynchronousTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_sync"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("Synchronous")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Rgb->bSynchronousFlushLands = true;

    FSensorTimingInfo Timing = WorkerTiming(0);
    Timing.bSynchronous = true;
    Rgb->PerformCapture(Timing);
    TestNotNull(TEXT("the synchronous frame's image is out when the capture returns"), FindImage(*Fake, 0));
    TestNotNull(TEXT("...and its metadata"), FindMetadata(*Fake, 0));
    TestEqual(TEXT("nothing is left in the worker"), Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerSessionEndTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.SessionEndDeliversEverything", TestFlags)

bool FRSRgbOnWorkerSessionEndTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FEndCountingSink> Fake(TEXT("rs_test_rgb_worker_session_end"));
    Fx.Controller->Sinks = { Fake.Name };
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, {}, FString(), ESensorControlMode::Group);
    Rgb->GetCommonSettings().bExportConfigMetadata = true;   // the session-end config, with its session_stats
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Rgb));
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the session initialized the sensor, with a frame worker"),
        Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest() && Fake->Started.Num() == 1)) { return false; }
    const uint64 SessionKey = Fake->Started[0].SessionKey;

    Fx.Controller->CaptureNow();
    Fx.Controller->CaptureNow();
    TArray<int64> Frames;
    Rgb->CapturedTimings.GetKeys(Frames);
    Frames.Sort();
    if (!TestEqual(TEXT("precondition: two frames captured"), Frames.Num(), 2)) { return false; }
    Rgb->Land(Frames[0]);
    Fx.Controller->CaptureNow();   // gathers the first frame: it is in the worker
    Rgb->CapturedTimings.GetKeys(Frames);
    Frames.Sort();
    TestEqual(TEXT("precondition: one frame gathered, still in the worker"), Rgb->Gathered.Num(), 1);
    for (const int64 Frame : Frames) { Rgb->Land(Frame); }   // the other two are still in the readback queue

    Fx.Controller->StopCapturing();

    int32 LastFrameRecord = INDEX_NONE;
    int32 LastConfig = INDEX_NONE;
    for (int32 i = 0; i < Fake->Records.Num(); ++i)
    {
        const FSensorOutputRecord& R = Fake->Records[i];
        if (R.HasFrame()) { LastFrameRecord = i; }
        if (!R.HasFrame() && R.FileStem == TEXT("sensor_config")) { LastConfig = i; }
    }
    for (const int64 Frame : Frames)
    {
        const FSensorOutputRecord* Image = FindImage(*Fake, Frame);
        if (TestNotNull(FString::Printf(TEXT("frame %lld was emitted"), Frame), Image))
        {
            TestEqual(FString::Printf(TEXT("frame %lld carries the session's key"), Frame), Image->SessionKey, SessionKey);
            TestFalse(FString::Printf(TEXT("frame %lld carries its host's name"), Frame), Image->HostName.IsEmpty());
        }
    }
    TestTrue(TEXT("precondition: the session has a key"), SessionKey != 0);
    TestTrue(TEXT("every frame record came before the session-end sensor_config.json"),
        LastFrameRecord != INDEX_NONE && LastConfig > LastFrameRecord);
    TestTrue(TEXT("...and before the sinks were told the session ended"), Fake->RecordsWhenEnded > LastFrameRecord);

    if (LastConfig != INDEX_NONE)
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        double Exported = -1.0;
        bool bFinal = false;
        if (TestTrue(TEXT("the session-end config parses, with session_stats"),
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Fake->Records[LastConfig].Payload->GetText()), Root)
            && Root.IsValid() && Root->TryGetObjectField(TEXT("session_stats"), Stats)))
        {
            (*Stats)->TryGetBoolField(TEXT("final"), bFinal);
            (*Stats)->TryGetNumberField(TEXT("frames_exported"), Exported);
            TestTrue(TEXT("its session_stats are final"), bFinal);
            TestEqual(TEXT("...and count all three frames exported"), static_cast<int64>(Exported), int64(3));
        }
    }
    static_cast<ISensorInterface*>(Rgb)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerPathChangeTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.PathChangeDeliversUnderOldPath", TestFlags)

bool FRSRgbOnWorkerPathChangeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_path"));
    const FString P1 = WorkerTestFolder(TEXT("PathBefore"));
    const FString P2 = WorkerTestFolder(TEXT("PathAfter"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, P1);
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);
    Rgb->PerformCapture(WorkerTiming(1));   // gathers frame 0
    TestEqual(TEXT("precondition: frame 0 is in the worker, not emitted"), CountFrame(*Fake, 0), 0);

    Rgb->GetCommonSettings().OutputPath = P2;
    Rgb->OnExportPathChanged();
    const FSensorOutputRecord* Image = FindImage(*Fake, 0);
    if (TestNotNull(TEXT("the path change emitted frame 0 first"), Image))
    {
        TestEqual(TEXT("...stamped with the folder it was captured under"), Image->ExportBasePath, P1);
    }
    TestNotNull(TEXT("...with its metadata"), FindMetadata(*Fake, 0));
    TestEqual(TEXT("nothing is left in the worker"), Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerFrameCounterTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.FrameCounterDeliversOldNumbers", TestFlags)

bool FRSRgbOnWorkerFrameCounterTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_counter"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("FrameCounter")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    Rgb->PerformCapture(WorkerTiming(5));
    Rgb->Land(5);
    Rgb->PerformCapture(WorkerTiming(6));   // gathers frame 5
    TestEqual(TEXT("precondition: frame 5 is in the worker, not emitted"), CountFrame(*Fake, 5), 0);

    Rgb->SetFrameCounter(0);
    TestNotNull(TEXT("SetFrameCounter emitted frame 5 first, under its own number"), FindImage(*Fake, 5));
    TestNotNull(TEXT("...with its metadata"), FindMetadata(*Fake, 5));
    TestEqual(TEXT("nothing is left in the worker"), Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerTeardownTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.TeardownDelivers", TestFlags)

bool FRSRgbOnWorkerTeardownTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_teardown"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("Teardown")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);
    Rgb->PerformCapture(WorkerTiming(1));   // gathers frame 0
    TestEqual(TEXT("precondition: frame 0 is in the worker, not emitted"), CountFrame(*Fake, 0), 0);

    static_cast<ISensorInterface*>(Rgb)->ShutdownSensor();
    TestFalse(TEXT("the sensor shut down"), Rgb->IsInitialized());
    TestNotNull(TEXT("its shutdown emitted frame 0"), FindImage(*Fake, 0));
    TestNotNull(TEXT("...with its metadata"), FindMetadata(*Fake, 0));
    TestEqual(TEXT("nothing is left in the worker"), Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerSessionStartTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.SessionStartDeliversFirst", TestFlags)

bool FRSRgbOnWorkerSessionStartTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_session_start"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("SessionStart")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Rgb->GetCommonSettings().bExportConfigMetadata = true;   // the session start restates sensor_config.json

    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);
    Rgb->PerformCapture(WorkerTiming(1));   // gathers frame 0, outside any session
    TestEqual(TEXT("precondition: frame 0 is in the worker, not emitted"), CountFrame(*Fake, 0), 0);
    TestEqual(TEXT("precondition: the closing account counted it exported"), Rgb->GetRendezvous().GetStats().FramesExported, int64(1));

    Rgb->OnRecordingSessionStarted();
    const int32 Image = Fake->Records.IndexOfByPredicate([](const FSensorOutputRecord& R) { return R.FrameNumber == 0 && IsImage(R); });
    const int32 Meta = Fake->Records.IndexOfByPredicate([](const FSensorOutputRecord& R) { return R.FrameNumber == 0 && IsFrameMetadata(R); });
    const int32 Config = Fake->Records.IndexOfByPredicate([](const FSensorOutputRecord& R) { return !R.HasFrame() && R.FileStem == TEXT("sensor_config"); });
    TestTrue(TEXT("the session start emitted frame 0's image and metadata"), Image != INDEX_NONE && Meta != INDEX_NONE);
    TestTrue(TEXT("...before the session's sensor_config.json"), Config != INDEX_NONE && Config > Image && Config > Meta);
    TestEqual(TEXT("nothing is left in the worker"), Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    TestEqual(TEXT("the new session's account starts at zero"), Rgb->GetRendezvous().GetStats().FramesExported, int64(0));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerNothingLandedTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.NothingLandedCountsExported", TestFlags)

bool FRSRgbOnWorkerNothingLandedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_nothing_landed"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("NothingLanded")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Rgb->NotLanded = { 0 };

    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);   // the rendezvous decides it; its poll finds nothing
    Rgb->PerformCapture(WorkerTiming(1));
    TestEqual(TEXT("frame 0 was gathered"), Rgb->Gathered.Num(), 1);
    TestEqual(TEXT("...with nothing to compute: nothing submitted"), Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    Rgb->GetFramePipelineForTest().FlushFrameWorker();
    TestEqual(TEXT("nothing of frame 0 was emitted"), CountFrame(*Fake, 0), 0);
    const FReadbackRendezvous::FStats& Stats = Rgb->GetRendezvous().GetStats();
    TestEqual(TEXT("it counts as exported, as an export that found no data did"), Stats.FramesExported, int64(1));
    TestEqual(TEXT("...not refused"), Stats.FramesRefusedAtExport, int64(0));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerCapTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.CapWaitLosesNothing", TestFlags)

bool FRSRgbOnWorkerCapTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_cap"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("Cap")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    const FSensorFrameWorker* Worker = Rgb->GetFramePipelineForTest().GetFrameWorkerForTest();
    TestEqual(TEXT("precondition: the worker's cap is the readback queues' depth"), Worker->GetMaxInFlight(), FSensorAsyncReadback::MaxPendingRequests);
    ON_SCOPE_EXIT { Rgb->HoldRelease->Open(); };

    // Eight frames fill the readback queue; the ninth capture's room-making export gathers all eight, which fills
    // the worker while frame 0 is held.
    Rgb->HoldFrame = 0;
    for (int64 Frame = 0; Frame < 8; ++Frame) { Rgb->PerformCapture(WorkerTiming(Frame)); }
    for (int64 Frame = 0; Frame < 8; ++Frame) { Rgb->Land(Frame); }
    Rgb->PerformCapture(WorkerTiming(8));
    TestEqual(TEXT("eight frames gathered"), Rgb->Gathered.Num(), 8);
    TestEqual(TEXT("the worker is full"), Worker->NumInFlight(), 8);
    TestEqual(TEXT("nothing emitted yet"), Fake->Records.Num(), 0);
    TestEqual(TEXT("no wait so far"), Rgb->GetFramePipelineForTest().GetFrameWorkerWaitStats().Waits, int64(0));

    // Frame 8's gather finds the worker full: the game thread waits for frame 0, which a helper lets go only once it
    // sees the wait.
    Rgb->Land(8);
    FRSFrameWorkerGateRef InCapture = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    TFuture<bool> Opener = OpenWhenWaiting(Worker, Rgb->HoldRelease, InCapture);
    InCapture->Open();
    Rgb->PerformCapture(WorkerTiming(9));
    TestTrue(TEXT("the gather waited for the oldest frame"), Opener.Get());
    TestEqual(TEXT("one wait counted"), Rgb->GetFramePipelineForTest().GetFrameWorkerWaitStats().Waits, int64(1));
    TestNotNull(TEXT("the wait delivered frame 0"), FindImage(*Fake, 0));
    TestEqual(TEXT("frame 8 was taken after it"), Rgb->Gathered.Num(), 9);

    Rgb->Land(9);
    Rgb->OnRecordingSessionEnded();
    TestEqual(TEXT("all ten frames emitted, in order"), ImageFrames(*Fake), FString(TEXT("0,1,2,3,4,5,6,7,8,9")));
    const FReadbackRendezvous::FStats& Stats = Rgb->GetRendezvous().GetStats();
    TestEqual(TEXT("ten exported"), Stats.FramesExported, int64(10));
    TestEqual(TEXT("none dropped"), Stats.FramesDroppedOverflow + Stats.FramesDroppedIncomplete, int64(0));
    TestEqual(TEXT("none unaccounted"), Rgb->GetRendezvous().FramesUnaccounted(), int64(0));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerSettingAfterGatherTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.SettingChangedAfterGather", TestFlags)

bool FRSRgbOnWorkerSettingAfterGatherTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> SinkA(TEXT("rs_test_rgb_worker_after_a"));
    TScopedSink<FRecordingSink> SinkB(TEXT("rs_test_rgb_worker_after_b"));
    const FString P1 = WorkerTestFolder(TEXT("AfterGatherAtCapture"));
    const FString P2 = WorkerTestFolder(TEXT("AfterGatherChanged"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { SinkA.Name }, P1);
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Rgb->Outputs.Subfolder = TEXT("rgb_at_capture");
    Rgb->GetCommonSettings().MetadataSubfolder = TEXT("meta_at_capture");

    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);
    Rgb->PerformCapture(WorkerTiming(1));   // gathers frame 0
    // Changed between the gather and the delivery (direct writes: nothing is flushed).
    Rgb->GetCommonSettings().Sinks = { SinkB.Name };
    Rgb->GetCommonSettings().OutputPath = P2;
    Rgb->GetCommonSettings().MetadataSubfolder = TEXT("meta_after");
    Rgb->GetCommonSettings().bExportFrameMetadata = false;
    Rgb->Outputs.Subfolder = TEXT("rgb_after");
    Rgb->Outputs.Format = EImageExportFormat::PNG;
    if (!TestTrue(TEXT("frame 0 finished computing"), WaitComputed(Rgb))) { return false; }
    Rgb->PerformCapture(WorkerTiming(2));   // delivers frame 0

    TestEqual(TEXT("both of frame 0's records went to the list it was captured under (A)"), CountFrame(*SinkA, 0), 2);
    TestEqual(TEXT("...none to the list set since (B)"), CountFrame(*SinkB, 0), 0);
    if (const FSensorOutputRecord* Image = FindImage(*SinkA, 0); TestNotNull(TEXT("frame 0's image"), Image))
    {
        TestEqual(TEXT("...under the subfolder it was captured with"), Image->Channel, FString(TEXT("rgb_at_capture")));
        TestTrue(TEXT("...the EXR it was captured as"), Image->GetKind() == ESensorRecordKind::HdrImage && Image->Extension == TEXT("exr"));
        TestEqual(TEXT("...stamped with its capture's folder"), Image->ExportBasePath, P1);
    }
    if (const FSensorOutputRecord* Meta = FindMetadata(*SinkA, 0); TestNotNull(TEXT("frame 0's metadata, though the switch was cleared since"), Meta))
    {
        TestEqual(TEXT("...under its capture's metadata subfolder"), Meta->Channel, FString(TEXT("meta_at_capture")));
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerDestroyedTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.DestroyedMidCompute", TestFlags)

bool FRSRgbOnWorkerDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_destroyed"));
    UTestPolledRgbSensor* Rgb = MakeWorkerRgb(Fx, { Fake.Name }, WorkerTestFolder(TEXT("Destroyed")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker, not begun play (no EndPlay at destruction)"),
        Rgb->IsInitialized() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest() && !Rgb->HasBegunPlay())) { return false; }
    const FRSFrameWorkerGateRef Release = Rgb->HoldRelease;
    const FRSFrameWorkerGateRef Started = Rgb->HoldStarted;
    const FRSFrameWorkerGateRef Finished = Rgb->HoldFinished;
    ON_SCOPE_EXIT { Release->Open(); };

    Rgb->HoldFrame = 0;
    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);
    Rgb->PerformCapture(WorkerTiming(1));   // gathers frame 0, held mid-compute
    if (!TestTrue(TEXT("frame 0 is mid-compute"), Started->Wait(SafetySeconds))) { return false; }

    TWeakObjectPtr<UTestPolledRgbSensor> Weak(Rgb);
    Rgb->DestroyComponent();
    Rgb = nullptr;
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/ true);
    TestFalse(TEXT("the sensor was destroyed"), Weak.IsValid());
    TestEqual(TEXT("nothing of frame 0 was emitted"), CountFrame(*Fake, 0), 0);

    // The computing finishes on its own; its result has no one to go to.
    Release->Open();
    TestTrue(TEXT("the held computing finished on its own"), Finished->Wait(SafetySeconds));
    TestEqual(TEXT("still nothing emitted after it finished"), CountFrame(*Fake, 0), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerLiveViewTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.LiveViewSamePixels", TestFlags)

bool FRSRgbOnWorkerLiveViewTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_live_view"));
    UTestPolledRgbSensor* Rgb = NewObject<UTestPolledRgbSensor>(Fx.HostActor);
    Rgb->bEnableVisualizationRT = true;   // the rest as MakeWorkerRgb, with the live view on
    Rgb->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Rgb->GetCommonSettings().Sinks = { Fake.Name };
    Rgb->GetCommonSettings().OutputPath = WorkerTestFolder(TEXT("LiveView"));
    Rgb->GetCommonSettings().bExportConfigMetadata = false;
    Rgb->GetCommonSettings().bExportFrameMetadata = false;
    Rgb->ImageWidth = W;
    Rgb->ImageHeight = H;
    Rgb->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
    Rgb->Outputs.Format = EImageExportFormat::EXR;
    Rgb->HdrPixel = FLinearColor(0.6f, 0.3f, 0.1f, 1.0f);
    Fx.HostActor->AddInstanceComponent(Rgb);
    Rgb->RegisterComponent();
    Rgb->InitializeSensor();
    if (!TestTrue(TEXT("precondition: initialized, HDR, with a live view target and a frame worker"),
        Rgb->IsInitialized() && Rgb->IsHDR() && Rgb->IsVisualizationEnabled() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);
    Rgb->PerformCapture(WorkerTiming(1));
    Rgb->GetFramePipelineForTest().FlushFrameWorker();
    const FLinearColor Landed = RealisticSensorsTests::AsLandedHdr16(Rgb->HdrPixel);   // the RGBA16f bytes, widened
    const TArray<FColor> Expected = ToneMapped(Landed);
    if (TestEqual(TEXT("frame 0's delivery uploaded the live view once"), Rgb->Uploaded.Num(), 1))
    {
        TestTrue(TEXT("...with the frame's tonemap"),
            Rgb->Uploaded[0]->GetKind() == ESensorRecordKind::LdrImage && Rgb->Uploaded[0]->GetLdr() == Expected);
    }
    if (const FSensorOutputRecord* Image = FindImage(*Fake, 0); TestNotNull(TEXT("frame 0's image"), Image))
    {
        TArray<FLinearColor> Hdr;
        Hdr.Init(Landed, W * H);
        TestTrue(TEXT("...is the HDR pixels as they came back"), Image->GetKind() == ESensorRecordKind::HdrImage && Image->Payload->GetHdr() == Hdr);
    }

    // The live view switched off between the gather and the delivery: it stops updating.
    Rgb->Land(1);
    Rgb->PerformCapture(WorkerTiming(2));   // gathers frame 1 with the live view on
    Rgb->bEnableVisualizationRT = false;
    Rgb->GetFramePipelineForTest().FlushFrameWorker();
    TestNotNull(TEXT("frame 1 was delivered"), FindImage(*Fake, 1));
    TestEqual(TEXT("...and uploaded nothing: the live view was off at its delivery"), Rgb->Uploaded.Num(), 1);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerHdrToneMapOnceTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.HdrToneMapOnce", TestFlags)

bool FRSRgbOnWorkerHdrToneMapOnceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb_worker_tonemap"));
    UTestPolledRgbSensor* Rgb = NewObject<UTestPolledRgbSensor>(Fx.HostActor);
    Rgb->bEnableVisualizationRT = true;
    Rgb->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Rgb->GetCommonSettings().Sinks = { Fake.Name };
    Rgb->GetCommonSettings().OutputPath = WorkerTestFolder(TEXT("ToneMapOnce"));
    Rgb->GetCommonSettings().bExportConfigMetadata = false;
    Rgb->GetCommonSettings().bExportFrameMetadata = false;
    Rgb->ImageWidth = W;
    Rgb->ImageHeight = H;
    Rgb->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
    Rgb->Outputs.Format = EImageExportFormat::PNG;
    Rgb->HdrPixel = FLinearColor(1.7f, 0.4f, 0.05f, 1.0f);
    Fx.HostActor->AddInstanceComponent(Rgb);
    Rgb->RegisterComponent();
    Rgb->InitializeSensor();
    if (!TestTrue(TEXT("precondition: initialized, HDR, with a live view target and a frame worker"),
        Rgb->IsInitialized() && Rgb->IsHDR() && Rgb->IsVisualizationEnabled() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    Rgb->PerformCapture(WorkerTiming(0));
    Rgb->Land(0);
    Rgb->PerformCapture(WorkerTiming(1));
    Rgb->GetFramePipelineForTest().FlushFrameWorker();

    const FSensorOutputRecord* Image = FindImage(*Fake, 0);
    if (!TestNotNull(TEXT("frame 0's image"), Image) || !TestEqual(TEXT("one live-view upload"), Rgb->Uploaded.Num(), 1))
    {
        return false;
    }
    TestTrue(TEXT("the image and the live view are ONE payload: the tonemap ran once"), Image->Payload.Get() == &Rgb->Uploaded[0].Get());
    TestTrue(TEXT("a PNG, LDR, scene colour"), Image->GetKind() == ESensorRecordKind::LdrImage && Image->ImageFormat == EImageExportFormat::PNG
        && Image->Encoding == ESensorPixelEncoding::Bgra8Color && Image->Extension == TEXT("png"));
    TestTrue(TEXT("its bytes are the tonemap the export and the live view each computed before"), Image->Payload->GetLdr() == ToneMapped(RealisticSensorsTests::AsLandedHdr16(Rgb->HdrPixel)));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerComputeLdrTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.ComputeLdr", TestFlags)

bool FRSRgbOnWorkerComputeLdrTest::RunTest(const FString& Parameters)
{
    TArray<FColor> Pixels;
    for (int32 i = 0; i < W * H; ++i) { Pixels.Add(FColor(uint8(i), uint8(3 * i), uint8(255 - i), 0)); }
    FSensorTimingInfo Timing = WorkerTiming(4);
    FSensorCameraIntrinsics Camera;
    Camera.ImageWidth = W;
    Camera.ImageHeight = H;
    Timing.CameraIntrinsics = Camera;

    auto Input = [&](bool bWrite, bool bVisualize)
    {
        USceneCaptureSensor::FRgbFrameInput In;
        In.Timing = Timing;
        In.Outputs.bEnabled = bWrite;
        In.Outputs.Subfolder = TEXT("rgb");
        In.Outputs.Format = EImageExportFormat::JPG;
        In.Outputs.Quality = 77;
        In.Raster = FIntPoint(W, H);
        In.bVisualize = bVisualize;
        In.Pixels = RealisticSensorsTests::MakeLdrReadbackFrame(Pixels, W, H);
        return In;
    };

    {
        const FSensorFrameOutput Out = USceneCaptureSensor::ComputeFrame(Input(true, true));
        if (TestEqual(TEXT("[output, live view] one image"), Out.Records.Num(), 1))
        {
            const FSensorFrameRecord& Image = Out.Records[0];
            TestTrue(TEXT("[output, live view] the image is the pixels as they came back"), Image.Payload->GetLdr() == Pixels);
            TestTrue(TEXT("[output, live view] the live view shares its payload (no copy)"), Out.Visualization.Get() == &Image.Payload.Get());
            TestTrue(TEXT("[output, live view] channel, extension, encoding, format and quality of the Outputs"),
                Image.Channel == TEXT("rgb") && Image.Extension == TEXT("jpg") && Image.Encoding == ESensorPixelEncoding::Bgra8Color
                && Image.Format == EImageExportFormat::JPG && Image.Quality == 77);
            TestTrue(TEXT("[output, live view] the frame's raster and camera"), Image.Raster == FIntPoint(W, H)
                && Image.Camera.IsSet() && Image.Camera->ImageWidth == W);
        }
        TestEqual(TEXT("[output, live view] the frame's own timing"), Out.Timing.FrameNumber, int64(4));
    }
    {
        const FSensorFrameOutput Out = USceneCaptureSensor::ComputeFrame(Input(true, false));
        TestEqual(TEXT("[output, no live view] one image"), Out.Records.Num(), 1);
        TestFalse(TEXT("[output, no live view] no live-view pixels"), Out.Visualization.IsValid());
    }
    {
        const FSensorFrameOutput Out = USceneCaptureSensor::ComputeFrame(Input(false, true));
        TestEqual(TEXT("[no output, live view] no image"), Out.Records.Num(), 0);
        TestTrue(TEXT("[no output, live view] the live view gets the pixels"), Out.Visualization.IsValid() && Out.Visualization->GetLdr() == Pixels);
    }
    {
        USceneCaptureSensor::FRgbFrameInput In = Input(false, true);
        In.bIsHDR = true;
        TArray<FLinearColor> Hdr;
        Hdr.Init(FLinearColor(0.2f, 0.9f, 0.4f, 1.0f), W * H);
        In.Pixels = RealisticSensorsTests::MakeHdr32ReadbackFrame(Hdr, W, H);   // exact floats: the tonemap's input as given
        const FSensorFrameOutput Out = USceneCaptureSensor::ComputeFrame(MoveTemp(In));
        TestEqual(TEXT("[HDR, no output, live view] no image"), Out.Records.Num(), 0);
        TestTrue(TEXT("[HDR, no output, live view] the live view gets the tonemap"), Out.Visualization.IsValid()
            && Out.Visualization->GetLdr() == ToneMapped(FLinearColor(0.2f, 0.9f, 0.4f, 1.0f)));
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRgbOnWorkerUnderPoisonTest,
    "RealisticSensors.CameraSensor.RgbOnWorker.UnderPoisonedRecycler", TestFlags)

bool FRSRgbOnWorkerUnderPoisonTest::RunTest(const FString& Parameters)
{
    constexpr int32 BigW = 512;
    constexpr int32 BigH = 512;
    constexpr int32 N = BigW * BigH;
    TArray<FColor> Ldr;
    Ldr.SetNumUninitialized(N);
    TArray<FLinearColor> Hdr;
    Hdr.SetNumUninitialized(N);
    for (int32 i = 0; i < N; ++i)
    {
        Ldr[i] = FColor(uint8(i), uint8(7 * i), uint8(255 - i), uint8(i >> 8));
        const float X = static_cast<float>(i % BigW) / BigW;
        const float Y = static_cast<float>(i / BigW) / BigH;
        Hdr[i] = FLinearColor(0.01f + 40.0f * X * X, 0.2f + 3.0f * Y, i % 97 == 3 ? 0.0f : 1.5f * (1.0f - X), 1.0f);
    }
    struct FCase
    {
        const TCHAR* Name;
        bool bHdr;
        bool bWrite;
        EImageExportFormat Format;
    };
    const FCase Cases[] = {
        { TEXT("LDR, written, live view"), false, true, EImageExportFormat::PNG },
        { TEXT("RGBA16f, PNG, live view"), true, true, EImageExportFormat::PNG },
        { TEXT("RGBA16f, EXR, live view"), true, true, EImageExportFormat::EXR },
        { TEXT("RGBA16f, not written, live view"), true, false, EImageExportFormat::PNG },
    };
    auto Input = [&](const FCase& C)
    {
        USceneCaptureSensor::FRgbFrameInput In;
        In.Timing = WorkerTiming(2);
        In.Outputs.bEnabled = C.bWrite;
        In.Outputs.Subfolder = TEXT("rgb");
        In.Outputs.Format = C.Format;
        In.Raster = FIntPoint(BigW, BigH);
        In.bVisualize = true;
        In.bIsHDR = C.bHdr;
        In.Pixels = C.bHdr ? RealisticSensorsTests::MakeHdr16ReadbackFrame(Hdr, BigW, BigH)
            : RealisticSensorsTests::MakeLdrReadbackFrame(Ldr, BigW, BigH);
        return In;
    };
    /** The takes of the frame's three array sizes served by reuse. */
    auto TakesReused = [](int32 Num)
    {
        return RS::RecycledArrays::GetKeyStats<FColor>(Num).TakesReused + RS::RecycledArrays::GetKeyStats<FLinearColor>(Num).TakesReused
            + RS::RecycledArrays::GetKeyStats<float>(Num).TakesReused;
    };
    /** Each record's payload bytes, then the live view's, as one byte string per payload. */
    auto Bytes = [](const FSensorFrameOutput& Out)
    {
        TArray<TArray<uint8>> All;
        auto Add = [&All](const FSensorPayload& P)
        {
            TArray<uint8>& B = All.AddDefaulted_GetRef();
            if (P.GetKind() == ESensorRecordKind::LdrImage)
            {
                B.Append(reinterpret_cast<const uint8*>(P.GetLdr().GetData()), P.GetLdr().Num() * sizeof(FColor));
            }
            else if (P.GetKind() == ESensorRecordKind::HdrImage)
            {
                B.Append(reinterpret_cast<const uint8*>(P.GetHdr().GetData()), P.GetHdr().Num() * sizeof(FLinearColor));
            }
        };
        for (const FSensorFrameRecord& R : Out.Records) { Add(R.Payload.Get()); }
        if (Out.Visualization.IsValid()) { Add(*Out.Visualization); }
        return All;
    };

    for (const FCase& C : Cases)
    {
        TArray<TArray<uint8>> Want;
        {
            // NOTE: the reference takes ZERO-FILLED arrays, what fresh pages gave a taker before the recycler: an
            // element the frame does not write reads 0 here and the poison byte below, so the outputs differ. With the
            // recycler empty instead, the allocator may hand back the very blocks the reset before it freed, poison
            // and all, and an unwritten element would read the poison byte in both runs and pass.
            RealisticSensorsTests::FScopedRecycler Zeroed(/*bPoison*/ false);
            if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays is 0"), Zeroed.bPoisonFound)) { return false; }
            RealisticSensorsTests::PreloadRecyclerZeroed<FColor>(N, 2);
            RealisticSensorsTests::PreloadRecyclerZeroed<FLinearColor>(N, 2);
            RealisticSensorsTests::PreloadRecyclerZeroed<float>(N, 2);
            const FSensorFrameOutput Got = USceneCaptureSensor::ComputeFrame(Input(C));
            const int64 Reused = TakesReused(N);
            Want = Bytes(Got);
            TestEqual(FString::Printf(TEXT("[%s, recycler zeroed] an image when written, and the live view"), C.Name), Want.Num(),
                C.bWrite ? 2 : 1);
            if (!C.bHdr && Want.Num() > 0)
            {
                TestTrue(FString::Printf(TEXT("[%s, recycler zeroed] the image is the pixels as they came back"), C.Name),
                    Got.Records.Num() == 1 && Got.Records[0].Payload->GetLdr() == Ldr);
            }
            TestTrue(FString::Printf(TEXT("[%s, recycler zeroed] recycled arrays were taken (%lld; else this proves nothing)"), C.Name, Reused),
                Reused >= (C.bHdr ? 3 : 1));
        }
        {
            RealisticSensorsTests::FScopedRecycler Poisoned(/*bPoison*/ true);
            if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays is 1"), Poisoned.bPoisonFound)) { return false; }
            RealisticSensorsTests::PreloadRecycler<FColor>(N, 2);         // the LDR copy, the tonemap
            RealisticSensorsTests::PreloadRecycler<FLinearColor>(N, 2);   // the widen
            RealisticSensorsTests::PreloadRecycler<float>(N, 2);          // the auto-exposure's logs
            const FSensorFrameOutput Got = USceneCaptureSensor::ComputeFrame(Input(C));
            const int64 Reused = TakesReused(N);
            TestTrue(FString::Printf(TEXT("[%s, recycler poisoned] every record's and the live view's bytes as with it zeroed"), C.Name),
                Bytes(Got) == Want);
            TestTrue(FString::Printf(TEXT("[%s, recycler poisoned] recycled arrays were taken (%lld; else this proves nothing)"), C.Name, Reused),
                Reused >= (C.bHdr ? 3 : 1));
        }
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
