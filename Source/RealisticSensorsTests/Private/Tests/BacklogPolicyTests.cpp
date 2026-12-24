// The session's backlog policy (testbed perf 3d step 7, owner's decision 4): one setting per recording session,
// "wait" (the default: a full stage makes the capture wait, nothing is lost) or "drop" (capture keeps its rate: where a
// frame would wait, the WHOLE frame is dropped before it is computed, and counted). The capture driver hands it to
// every sensor it records; every sensor_config.json states it; it governs the frame worker stage (RGB, segmentation,
// depth, optical flow, the DVS) and the DVS's own full queues. Depth's and optical flow's dropped frame:
// Depth.OnWorker.DropReleasesTheCopy and OpticalFlow.OnWorker.DropReleasesTheCopy (DepthFlowOnWorkerTests.cpp).
//
// PURPOSE
//
//   BacklogPolicy.InEveryConfig
//       A world session started with Drop: every sensor type (RGB, depth, segmentation, DVS, the cube, LiDAR, IMU) holds
//       Drop while it runs, and every sensor_config.json it writes (init, session start, session end) says
//       "backlog_policy": "drop"; after the stop each holds Wait. A session started with the default writes "wait".
//   BacklogPolicy.ReachesEverySessionSensor
//       A controller session reads its BacklogPolicy at StartCapturing: its sensors, and one that joins mid-session,
//       hold it and state it; a change of the property mid-session reaches the NEXT session only; a stop gives every
//       sensor Wait back; a Manual sensor no session holds states "wait".
//   BacklogPolicy.Wait.WorkerWaitsCounted
//       Under the default, the RGB sensor's worker held full: the ninth gather WAITS (as before), nothing is lost, and
//       session_stats counts it: frame_worker_waits 1, frame_worker_wait_ms > 0, frames_dropped_by_policy 0.
//   BacklogPolicy.Drop.RgbWholeFrame
//       Under Drop with the worker held full: the frame being gathered is not gathered, polled or computed; its
//       landed readback is discarded with it; its capture-time copies (the base's and the RGB Outputs) are released;
//       it is counted in frames_dropped_by_policy (1), not exported, not unaccounted, not a readback queue's drop; no
//       record of it reaches a sink; the frames after it are delivered in order and its number is skipped.
//   BacklogPolicy.Drop.SynchronousCaptureWaits
//       Under Drop with the worker held full, a SYNCHRONOUS capture never drops: its gather waits for room and the
//       frame is delivered inside the call.
//   BacklogPolicy.Drop.SegmentationWholeFrame
//       The same for a segmentation sensor with instances in a world that draws twice (RS ADR-0052): the dropped
//       frame's second picture is discarded with its class pass (neither is polled), its copies (the base's,
//       segmentation's tables and settings) are released, and nothing of the frame is emitted.
//   BacklogPolicy.Drop.DvsGeneratorFull
//       A DVS under Drop whose generator's queue is at its limit: the frame is dropped at its capture, before the
//       generator takes it (no source RGB, no batch, no metadata); the next frame's window starts at the last render
//       the generator took, so it covers the dropped frame's; frames_dropped_by_policy 1; nothing unaccounted.
//   BacklogPolicy.Drop.DvsWorkerFull
//       A DVS under Drop whose frame worker has no room for the frame's two steps once an earlier source RGB went first:
//       the frame is dropped at its capture, nothing waits, and every taken frame is delivered whole, in order. A
//       watchdog opens the held step if a capture ever waits, so a regression fails instead of hanging.
//   BacklogPolicy.Drop.DvsTakenFrameOutlivesDrops
//       Two frames TAKEN, then twenty captures dropped with the worker held full: each drop releases its capture-time
//       copy, so the taken frames keep theirs and are delivered whole, with their own settings; nothing is refused.
//       The same watchdog.
//   BacklogPolicy.Drop.DvsCollectsBeforeDropping
//       A DVS under Drop whose worker reads full of FINISHED steps while six landed source RGB wait: the finished steps
//       are delivered and the source RGB handed over before the frame is judged, so it is taken ("wait" would not have
//       blocked), not dropped as "source RGB at its limit".
//   BacklogPolicy.Drop.DvsSustainedOverloadFakeGeneratorGpuLimits, .DvsSustainedOverloadFakeGeneratorCpuLimits
//       Eighty captures, the worker freeing one step per capture, a FAKE generator whose own limit counts only frames
//       not yet ready (as the GPU one's, 4, and the CPU one's, 7): every taken frame delivered whole, nothing
//       unaccounted, the frames taken and not handed over, and the generator's list, never above
//       UDVSSensor::MaxFramesTakenAhead. That the REAL generators count ready batches in GetPendingCount (what the
//       bound reads) is pinned by DVS.CpuQueue.PendingCountIncludesReadyBatches and
//       DVS.GpuFlush.PendingCountIncludesReadyRequests.
//   BacklogPolicy.Drop.DvsSlowGeneratorStaysBounded
//       A generator 20 captures behind, with room everywhere else: the frames taken and not handed over stop at the
//       bound (later captures dropped), every taken frame keeps its copy and is delivered, nothing unaccounted.
//   BacklogPolicy.Drop.CollectsBeforeDropping
//       The worker reads full of FINISHED frames: they are delivered first and the frame is gathered, not dropped.
//   BacklogPolicy.WaitBackForUninitializedSensors
//       A sensor whose InitializeSensor failed gives the session's Drop back when it leaves and at the session's stop.
//   BacklogPolicy.Drop.DvsSourceRgbFull
//       A DVS under Drop whose source RGB readbacks in flight are at their limit: the frame is dropped before the
//       generator takes it.
//   BacklogPolicy.Wait.DvsWaitsCounted
//       A DVS under the default whose generator's queue is full: the frame waits (is taken), counted in
//       generator_waits / generator_wait_ms; a source RGB queue at its limit waits, counted in source_rgb_waits.
//   BacklogPolicy.DvsEventsAcrossADroppedFrame (in DVSSynchronousCaptureTests.cpp, beside the CPU generator's fence)
//       The real CPU generator, a frame left out as "drop" leaves it: the next frame's events are the change from the
//       last frame taken, inside the widened window; their count equals the no-drop pair's for a monotonic change;
//       for monotonic pixels the stream after the gap is the no-drop stream's (not in general).
//   BacklogPolicy.StopReplyTotalsDrops
//       A world session started over the RPC with backlog_policy "DROP" (any case): get_recording_status reports the
//       policy and the drops so far, stop_recording's reply totals the session's drops, the sensor's session end
//       logs one Warning (not the LOST DATA line).
//
// WHAT IS DRIVEN
// The real capture driver, PerformCapture, the rendezvous, the frame worker, the DVS's capture path and the RPC route.
// The seams: UTestPolledRgbSensor's and UTestQueuedSegSensor's fake readback queues and a gate on one frame's computing
// (TestPolledSensors.h), UTestWorkerDvsSensor's fake generator and source RGB landing (TestWorkerDvsSensor.h). Waits
// are observed by polling the worker (FRSFrameWorkerTestAccess), never by sleeping a fixed time.
//
// MUTATIONS THESE MUST FAIL (checked red, then restored, 2026-11-14): see the mutation table in the merge notes'
// entry for perf 3d step 7. Step 8 (2026-11-14), each red, then restored: the base's ReleaseFrameSettings a no-op →
// Drop.RgbWholeFrame, .SegmentationWholeFrame, .DvsTakenFrameOutlivesDrops, .DvsSlowGeneratorStaysBounded; the
// RGB / segmentation override not releasing its own copy → .RgbWholeFrame / .SegmentationWholeFrame; the DVS
// holding a step back while the worker merely reads full → .DvsCollectsBeforeDropping; the DVS asking the worker for
// one place where its frame needs two (land-first kept) → .DvsWorkerFull.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.BacklogPolicy;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "../TestWorkerDvsSensor.h"
#include "../TestFrameWorkerOwner.h"
#include "../TestCameraSensor.h"
#include "../TestRpcHelpers.h"
#include "../TestSensor.h"
#include "Api/SensorApiSubsystem.h"
#include "Async/Async.h"
#include "CameraSensors/DepthSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "CameraSensors/SceneCaptureSensor.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "InertialSensors/IMUSensor.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

/** USceneCaptureSensor's automation fence for these tests (its friend). */
struct FRSBacklogPolicyTestAccess
{
    /** @return Whether the RGB sensor's own store still holds Frame's capture-time Outputs. */
    static bool HoldsOutputs(const USceneCaptureSensor& Rgb, int64 Frame) { return Rgb.CapturedOutputs.Contains(Frame); }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;
    using RealisticSensorsTests::FWorkerDvsGenerator;

    /** Bounds only a broken run: a correct worker finishes these frames in milliseconds. */
    constexpr double SafetySeconds = 10.0;

    /** Relative to ProjectSavedDir. */
    const TCHAR* OutputRoot = TEXT("RealisticSensorsTests/BacklogPolicy");

    FString Folder(const TCHAR* Leaf)
    {
        return FSensorInterfaceUtils::ResolveOutputPath(FString(OutputRoot) / Leaf);
    }

    FSensorTimingInfo Timing(int64 Frame, bool bSynchronous = false)
    {
        FSensorTimingInfo T = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.25 * static_cast<double>(Frame), INDEX_NONE);
        T.bSynchronous = bSynchronous;
        return T;
    }

    TSharedPtr<FJsonObject> ParseJson(const FString& Text)
    {
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root);
        return Root;
    }

    /** Every sensor_config record in Sink, as "<sensor>=<backlog_policy>" in arrival order ("<absent>" for none). */
    TArray<FString> PoliciesOfConfigs(const FRecordingSink& Sink)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.FileStem != TEXT("sensor_config")) { continue; }
            const TSharedPtr<FJsonObject> Root = ParseJson(R.Payload->GetText());
            FString Policy = TEXT("<absent>");
            if (Root.IsValid()) { Root->TryGetStringField(TEXT("backlog_policy"), Policy); }
            Out.Add(R.SensorName + TEXT("=") + Policy);
        }
        return Out;
    }

    /** The session_stats of Sensor's last sensor_config record in Sink; null when there is none. */
    TSharedPtr<FJsonObject> LastSessionStats(const FRecordingSink& Sink, const FString& Sensor)
    {
        for (int32 i = Sink.Records.Num() - 1; i >= 0; --i)
        {
            const FSensorOutputRecord& R = Sink.Records[i];
            if (R.FileStem != TEXT("sensor_config") || R.SensorName != Sensor) { continue; }
            const TSharedPtr<FJsonObject> Root = ParseJson(R.Payload->GetText());
            const TSharedPtr<FJsonObject>* Stats = nullptr;
            return Root.IsValid() && Root->TryGetObjectField(TEXT("session_stats"), Stats) ? *Stats : nullptr;
        }
        return nullptr;
    }

    double NumberOr(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, double Missing = -999.0)
    {
        double V = Missing;
        if (Obj.IsValid()) { Obj->TryGetNumberField(Key, V); }
        return V;
    }

    /** The frame numbers of Sink's image records, in arrival order, as "0,1,2". */
    FString ImageFrames(const FRecordingSink& Sink, const TCHAR* Channel = nullptr)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            const bool bImage = R.GetKind() == ESensorRecordKind::LdrImage || R.GetKind() == ESensorRecordKind::HdrImage;
            if (bImage && R.HasFrame() && (!Channel || R.Channel == Channel)) { Out.Add(LexToString(R.FrameNumber)); }
        }
        return FString::Join(Out, TEXT(","));
    }

    int32 CountFrame(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records) { N += (R.HasFrame() && R.FrameNumber == Frame) ? 1 : 0; }
        return N;
    }

    /** Frame's metadata record's JSON in Sink; null when there is none. */
    TSharedPtr<FJsonObject> MetadataOf(const FRecordingSink& Sink, int64 Frame)
    {
        const FSensorOutputRecord* Meta = Sink.Records.FindByPredicate([Frame](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == TEXT("metadata");
        });
        return Meta ? ParseJson(Meta->Payload->GetText()) : nullptr;
    }

    bool WaitComputed(const UCameraSensorBase* Sensor)
    {
        const FSensorFrameWorker* Worker = Sensor->GetFramePipelineForTest().GetFrameWorkerForTest();
        return Worker && FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Worker, SafetySeconds);
    }

    /** Opens Gate from another thread once the game thread is blocked in Worker, watching from when Entered opens for
     *  SafetySeconds; then it opens Gate anyway, so a broken run fails instead of hanging. Get() is true when it saw
     *  the wait. */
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

    /** A watchdog for a test that holds a frame behind an unbounded gate while it expects NO capture to wait: if the game
     *  thread ever blocks in Worker while it watches (a regression that makes a capture wait for the held frame), it
     *  opens Gate, so the run fails on the test's checks instead of hanging. Stop() ends the watch; true when it had to
     *  open the gate. */
    class FOpenIfGameThreadWaits
    {
    public:
        FOpenIfGameThreadWaits(const FSensorFrameWorker* Worker, const FRSFrameWorkerGateRef& Gate)
        {
            check(Worker);
            Watch = Async(EAsyncExecution::Thread, [Worker, Gate, Stopped = Stopped]()
            {
                while (!Stopped->IsOpen())
                {
                    if (FRSFrameWorkerTestAccess::IsGameThreadWaiting(*Worker))
                    {
                        Gate->Open();
                        return true;
                    }
                    FPlatformProcess::Sleep(0.001f);   // polls a condition; the condition is the mechanism
                }
                return false;
            });
        }
        ~FOpenIfGameThreadWaits() { Stop(); }

        bool Stop()
        {
            Stopped->Open();
            if (Watch.IsValid())
            {
                bOpened = Watch.Get();
                Watch = TFuture<bool>();
            }
            return bOpened;
        }

    private:
        FRSFrameWorkerGateRef Stopped = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
        TFuture<bool> Watch;
        bool bOpened = false;
    };

    constexpr int32 RgbW = 8;
    constexpr int32 RgbH = 6;

    /** An HDR RGB sensor on the frame worker listing Sinks under Path: Manual, EXR under "rgb", frame metadata under
     *  "metadata", no live view, initialized. */
    UTestPolledRgbSensor* MakeRgb(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks, const FString& Path,
        ESensorControlMode Mode = ESensorControlMode::Manual)
    {
        UTestPolledRgbSensor* Rgb = NewObject<UTestPolledRgbSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Rgb->GetCommonSettings();
        Common.ControlMode = Mode;
        Common.Sinks = Sinks;
        Common.OutputPath = Path;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Common.MetadataSubfolder = TEXT("metadata");
        Rgb->ImageWidth = RgbW;
        Rgb->ImageHeight = RgbH;
        Rgb->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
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

    /** Eight frames fill Rgb's readback queue; the ninth capture's room-making export gathers all eight, which fills
     *  the worker while frame 0 is held (Rgb->HoldFrame = 0). Returns whether the worker is full. */
    bool FillRgbWorker(UTestPolledRgbSensor* Rgb)
    {
        Rgb->HoldFrame = 0;
        for (int64 Frame = 0; Frame < 8; ++Frame) { Rgb->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 8; ++Frame) { Rgb->Land(Frame); }
        Rgb->PerformCapture(Timing(8));
        return Rgb->GetFramePipelineForTest().GetFrameWorkerForTest() && Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight() == 8 && Rgb->Gathered.Num() == 8;
    }

    /** The session_stats Rgb would write now (its config, emitted to its sinks). */
    TSharedPtr<FJsonObject> StatsNow(UCameraSensorBase* Sensor, FRecordingSink& Sink)
    {
        Sensor->ExportConfigMetadata();
        return LastSessionStats(Sink, Sensor->GetSensorName());
    }

    constexpr int32 DvsW = 16;
    constexpr int32 DvsH = 8;

    /** An initialized Manual DVS on the frame worker (as DVS.OnWorker's): raw (event CSV), viz, rgb (source RGB), Async
     *  readback, frame metadata, its generator a fake of Latency. */
    UTestWorkerDvsSensor* MakeDvs(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks, const FString& Path,
        int32 Latency, FWorkerDvsGenerator*& OutGen)
    {
        IFileManager::Get().DeleteDirectory(*Path, /*RequireExists*/ false, /*Tree*/ true);
        UTestWorkerDvsSensor* Dvs = NewObject<UTestWorkerDvsSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Dvs->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = Sinks;
        Common.OutputPath = Path;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Common.MetadataSubfolder = TEXT("metadata");
        Dvs->ImageWidth = DvsW;
        Dvs->ImageHeight = DvsH;
        Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;
        Dvs->Config.ReadbackMode = EDVSReadbackMode::Async;
        Dvs->Config.bEnableDiagnosticLog = false;
        Dvs->Outputs.Reset();
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("raw"), EDVSOutputType::EventsCSV));
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("viz"), EDVSOutputType::Visualization));
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB));
        Dvs->bEnableVisualizationRT = false;
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        static_cast<ISensorInterface*>(Dvs)->InitializeSensor();
        OutGen = new FWorkerDvsGenerator(Latency, DvsW, DvsH);
        Dvs->InstallGenerator(OutGen);
        return Dvs;
    }

    TArray<FLinearColor> DvsPixels(int64 Frame)
    {
        TArray<FLinearColor> Out;
        Out.Init(FLinearColor(0.1f + 0.01f * static_cast<float>(Frame), 0.2f, 0.3f, 1.0f), DvsW * DvsH);
        return Out;
    }

    /** "frame:start" for every batch-step metadata record in Sink, in arrival order (capture_start_ns). */
    FString DvsWindows(const FRecordingSink& Sink)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (!R.HasFrame() || R.Channel != TEXT("metadata")) { continue; }
            const TSharedPtr<FJsonObject> Root = ParseJson(R.Payload->GetText());
            double Start = -1.0;
            if (Root.IsValid()) { Root->TryGetNumberField(TEXT("capture_start_ns"), Start); }
            Out.Add(FString::Printf(TEXT("%lld:%lld"), R.FrameNumber, static_cast<int64>(Start)));
        }
        return FString::Join(Out, TEXT(","));
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyInEveryConfigTest,
    "RealisticSensors.BacklogPolicy.InEveryConfig", TestFlags)

bool FRSBacklogPolicyInEveryConfigTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("the world subsystem exists"), WS)) { return false; }
    TScopedSink<FRecordingSink> Recorder(TEXT("rs_test_backlog_every_config"));
    WS->Sinks = { Recorder.Name };

    TArray<ISensorInterface*> Sensors;
    auto Add = [&](USceneComponent* Comp)
    {
        ISensorInterface* S = Cast<ISensorInterface>(Comp);
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        S->GetCommonSettings().bExportConfigMetadata = true;
        S->GetCommonSettings().bExportFrameMetadata = false;
        Fx.HostActor->AddInstanceComponent(Comp);
        Comp->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Comp));
        Sensors.Add(S);
    };
    USceneCaptureSensor* Rgb = NewObject<USceneCaptureSensor>(Fx.HostActor, TEXT("BpRgb"));
    Rgb->ImageWidth = 16; Rgb->ImageHeight = 16;
    Add(Rgb);
    UDepthSensor* Depth = NewObject<UDepthSensor>(Fx.HostActor, TEXT("BpDepth"));
    Depth->ImageWidth = 16; Depth->ImageHeight = 16;
    Add(Depth);
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor, TEXT("BpSeg"));
    Seg->ImageWidth = 16; Seg->ImageHeight = 16;
    Seg->Config.bEnableInstanceOutput = true;   // its default outputs include the instance image
    Add(Seg);
    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor, TEXT("BpDvs"));
    Dvs->ImageWidth = 16; Dvs->ImageHeight = 16;
    Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;
    Dvs->Config.bEnableDiagnosticLog = false;
    Add(Dvs);
    USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor, TEXT("BpCube"));
    Cube->FaceResolution = 16;
    Add(Cube);
    Add(NewObject<ULiDARSensor>(Fx.HostActor, TEXT("BpLidar")));
    Add(NewObject<UIMUSensor>(Fx.HostActor, TEXT("BpImu")));

    auto Check = [&](const TCHAR* What, const FString& Want)
    {
        const TArray<FString> Policies = PoliciesOfConfigs(*Recorder);
        for (ISensorInterface* S : Sensors)
        {
            const FString Name = S->GetSensorName();
            const int32 Configs = Policies.FilterByPredicate([&Name](const FString& P) { return P.StartsWith(Name + TEXT("=")); }).Num();
            TestTrue(FString::Printf(TEXT("%s: %s wrote a sensor_config.json"), What, *Name), Configs > 0);
        }
        for (const FString& P : Policies)
        {
            TestTrue(FString::Printf(TEXT("%s: %s"), What, *P), P.EndsWith(TEXT("=") + Want));
        }
    };

    // A session that drops: every sensor holds it and states it, init, start and end alike.
    if (!TestTrue(TEXT("StartRecording(Drop)"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("BacklogDrop"),
            OutputRoot, ERSLandscapeGrassMode::Engine, ESensorBacklogPolicy::Drop)))
    {
        return false;
    }
    TestEqual(TEXT("the session reports its policy"), WS->GetCurrentSession().BacklogPolicy, ESensorBacklogPolicy::Drop);
    for (ISensorInterface* S : Sensors)
    {
        TestEqual(FString::Printf(TEXT("%s holds the session's policy"), *S->GetSensorName()),
            S->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Drop);
    }
    const FString DropRoot = WS->GetCurrentSession().OutputPath;
    WS->StopRecording();
    Check(TEXT("drop session"), TEXT("drop"));
    for (ISensorInterface* S : Sensors)
    {
        TestEqual(FString::Printf(TEXT("%s: after the stop, Wait"), *S->GetSensorName()), S->GetSessionBacklogPolicy(),
            ESensorBacklogPolicy::Wait);
    }

    // The default.
    Recorder->Records.Reset();
    if (!TestTrue(TEXT("StartRecording(default)"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("BacklogWait"), OutputRoot)))
    {
        return false;
    }
    const FString WaitRoot = WS->GetCurrentSession().OutputPath;
    WS->StopRecording();
    Check(TEXT("default session"), TEXT("wait"));

    FSensorExportUtils::FlushPendingExports(5.0f);
    IFileManager::Get().DeleteDirectory(*DropRoot, /*RequireExists*/ false, /*Tree*/ true);
    IFileManager::Get().DeleteDirectory(*WaitRoot, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyReachesSessionSensorsTest,
    "RealisticSensors.BacklogPolicy.ReachesEverySessionSensor", TestFlags)

bool FRSBacklogPolicyReachesSessionSensorsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Recorder(TEXT("rs_test_backlog_controller"));
    const FString Path = Folder(TEXT("Controller"));
    IFileManager::Get().DeleteDirectory(*Path, /*RequireExists*/ false, /*Tree*/ true);
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = Path;
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    TestEqual(TEXT("a controller's policy defaults to Wait"), Fx.Controller->BacklogPolicy, ESensorBacklogPolicy::Wait);

    auto AddGroup = [&Fx](USceneComponent* Comp)
    {
        ISensorInterface* S = Cast<ISensorInterface>(Comp);
        S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        S->GetCommonSettings().bExportConfigMetadata = true;
        Fx.HostActor->AddInstanceComponent(Comp);
        Comp->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Comp));
        return S;
    };
    UTestCameraSensor* CamComp = NewObject<UTestCameraSensor>(Fx.HostActor, TEXT("BpCtlCam"));
    CamComp->ImageWidth = 16; CamComp->ImageHeight = 16;
    ISensorInterface* Cam = AddGroup(CamComp);
    ISensorInterface* Imu = AddGroup(NewObject<UIMUSensor>(Fx.HostActor, TEXT("BpCtlImu")));

    Fx.Controller->BacklogPolicy = ESensorBacklogPolicy::Drop;
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("the camera holds the session's Drop"), Cam->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Drop);
    TestEqual(TEXT("the IMU holds it"), Imu->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Drop);
    TestEqual(TEXT("the driver reports it"), Fx.Controller->GetCaptureDriver().GetBacklogPolicy(), ESensorBacklogPolicy::Drop);

    // A sensor that joins the running session gets it before its init writes a config.
    ISensorInterface* Late = AddGroup(NewObject<UIMUSensor>(Fx.HostActor, TEXT("BpCtlLate")));
    TestEqual(TEXT("a sensor joining mid-session holds it"), Late->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Drop);

    // A change of the property mid-session is the next session's.
    Fx.Controller->BacklogPolicy = ESensorBacklogPolicy::Wait;
    TestEqual(TEXT("a mid-session change does not reach the running session"), Cam->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Drop);
    Fx.Controller->StopCapturing();
    for (const FString& P : PoliciesOfConfigs(*Recorder))
    {
        TestTrue(FString::Printf(TEXT("drop session config: %s"), *P), P.EndsWith(TEXT("=drop")));
    }
    TestTrue(TEXT("the late sensor wrote its config"), PoliciesOfConfigs(*Recorder).Contains(Late->GetSensorName() + TEXT("=drop")));
    for (ISensorInterface* S : { Cam, Imu, Late })
    {
        TestEqual(FString::Printf(TEXT("%s: after the stop, Wait"), *S->GetSensorName()), S->GetSessionBacklogPolicy(),
            ESensorBacklogPolicy::Wait);
    }

    Recorder->Records.Reset();
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("the next session takes the property as it is now"), Cam->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Wait);
    Fx.Controller->StopCapturing();
    for (const FString& P : PoliciesOfConfigs(*Recorder))
    {
        TestTrue(FString::Printf(TEXT("wait session config: %s"), *P), P.EndsWith(TEXT("=wait")));
    }

    // A sensor no session holds states the default.
    UIMUSensor* Loose = NewObject<UIMUSensor>(Fx.HostActor, TEXT("BpLoose"));
    Loose->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Loose->GetCommonSettings().Sinks = { Recorder.Name };
    Fx.HostActor->AddInstanceComponent(Loose);
    Loose->RegisterComponent();
    Recorder->Records.Reset();
    Loose->ExportConfigMetadata();
    TestEqual(TEXT("a Manual sensor outside any session: wait"), FString::Join(PoliciesOfConfigs(*Recorder), TEXT(",")),
        Loose->GetSensorName() + TEXT("=wait"));

    FSensorExportUtils::FlushPendingExports(5.0f);
    IFileManager::Get().DeleteDirectory(*Path, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyWaitCountedTest,
    "RealisticSensors.BacklogPolicy.Wait.WorkerWaitsCounted", TestFlags)

bool FRSBacklogPolicyWaitCountedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_wait"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, { Fake.Name }, Folder(TEXT("Wait")));
    ON_SCOPE_EXIT { Rgb->HoldRelease->Open(); };
    TestEqual(TEXT("precondition: the default policy"), Rgb->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Wait);
    if (!TestTrue(TEXT("precondition: the worker is full"), FillRgbWorker(Rgb))) { return false; }
    const TSharedPtr<FJsonObject> Before = StatsNow(Rgb, *Fake);
    TestEqual(TEXT("frame_worker_waits written, 0 so far"), NumberOr(Before, TEXT("frame_worker_waits")), 0.0);
    TestEqual(TEXT("frame_worker_wait_ms written, 0 so far"), NumberOr(Before, TEXT("frame_worker_wait_ms")), 0.0);
    TestEqual(TEXT("frames_dropped_by_policy written, 0"), NumberOr(Before, TEXT("frames_dropped_by_policy")), 0.0);

    Rgb->Land(8);
    FRSFrameWorkerGateRef InCapture = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    TFuture<bool> Opener = OpenWhenWaiting(Rgb->GetFramePipelineForTest().GetFrameWorkerForTest(), Rgb->HoldRelease, InCapture);
    InCapture->Open();
    Rgb->PerformCapture(Timing(9));
    TestTrue(TEXT("the gather waited for the oldest frame"), Opener.Get());
    TestEqual(TEXT("frame 8 was gathered after the wait"), Rgb->Gathered.Num(), 9);

    // The frames behind the released one finish before the session end, so its drain finds room without a wait of
    // its own (it would wait, and count, while they still computed: the count is timing-dependent by nature).
    if (!TestTrue(TEXT("the frames finished computing"), WaitComputed(Rgb))) { return false; }
    Rgb->Land(9);
    Rgb->OnRecordingSessionEnded();
    TestEqual(TEXT("all ten frames emitted, in order"), ImageFrames(*Fake), FString(TEXT("0,1,2,3,4,5,6,7,8,9")));
    const TSharedPtr<FJsonObject> After = StatsNow(Rgb, *Fake);
    TestEqual(TEXT("one wait counted"), NumberOr(After, TEXT("frame_worker_waits")), 1.0);
    TestTrue(TEXT("...with its wall time"), NumberOr(After, TEXT("frame_worker_wait_ms")) > 0.0);
    TestEqual(TEXT("nothing dropped by the policy"), NumberOr(After, TEXT("frames_dropped_by_policy")), 0.0);
    TestEqual(TEXT("ten exported"), NumberOr(After, TEXT("frames_exported")), 10.0);
    TestEqual(TEXT("none unaccounted"), NumberOr(After, TEXT("frames_unaccounted")), 0.0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDropRgbTest,
    "RealisticSensors.BacklogPolicy.Drop.RgbWholeFrame", TestFlags)

bool FRSBacklogPolicyDropRgbTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("dropped 1 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_drop_rgb"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, { Fake.Name }, Folder(TEXT("DropRgb")));
    ON_SCOPE_EXIT { Rgb->HoldRelease->Open(); };
    static_cast<ISensorInterface*>(Rgb)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);   // as a session's driver does
    if (!TestTrue(TEXT("precondition: the worker is full"), FillRgbWorker(Rgb))) { return false; }

    // Frame 8 lands; frame 9's capture decides it while the worker is full: dropped whole, not waited for.
    Rgb->Land(8);
    Rgb->PerformCapture(Timing(9));
    TestEqual(TEXT("frame 8 was not gathered (nothing of it polled or computed)"), Rgb->Gathered.Num(), 8);
    TestFalse(TEXT("...its landed readback was discarded with it"),
        Rgb->FakeQueue.Entries.ContainsByPredicate([](const FReadbackEntrySnapshot& E) { return E.Frame == 8; }));
    TestEqual(TEXT("no cap wait was made"), Rgb->GetFramePipelineForTest().GetFrameWorkerWaitStats().Waits, int64(0));
    const FReadbackRendezvous::FStats& Stats = Rgb->GetRendezvous().GetStats();
    TestEqual(TEXT("counted as dropped by the policy"), Stats.FramesDroppedByPolicy, int64(1));
    TestEqual(TEXT("...not as a readback queue's drop"), Stats.FramesDroppedOverflow + Stats.FramesDroppedIncomplete, int64(0));
    TestEqual(TEXT("...not as refused"), Stats.FramesRefusedAtExport, int64(0));
    TestEqual(TEXT("...and not unaccounted"), Rgb->GetRendezvous().FramesUnaccounted(), int64(1));   // frame 9 is in flight
    TestEqual(TEXT("the interface reports it"), static_cast<ISensorInterface*>(Rgb)->GetFramesDroppedByBacklogPolicy(), int64(1));
    TestFalse(TEXT("its base capture-time copy was released (ReleaseFrame)"), Rgb->HoldsFrameSettings(8));
    TestFalse(TEXT("...and its Outputs copy (the RGB sensor's override)"), FRSBacklogPolicyTestAccess::HoldsOutputs(*Rgb, 8));
    TestTrue(TEXT("frame 9, captured and not decided, keeps both"),
        Rgb->HoldsFrameSettings(9) && FRSBacklogPolicyTestAccess::HoldsOutputs(*Rgb, 9));

    // The worker drains; the frames after the dropped one are gathered and delivered in order.
    Rgb->HoldRelease->Open();
    if (!TestTrue(TEXT("the held frames finished"), WaitComputed(Rgb))) { return false; }
    Rgb->Land(9);
    Rgb->PerformCapture(Timing(10));
    Rgb->Land(10);
    Rgb->OnRecordingSessionEnded();
    TestEqual(TEXT("frames 0-7, 9 and 10 emitted in order; frame 8's number skipped"), ImageFrames(*Fake),
        FString(TEXT("0,1,2,3,4,5,6,7,9,10")));
    TestEqual(TEXT("no record of frame 8 reached the sink"), CountFrame(*Fake, 8), 0);
    const TSharedPtr<FJsonObject> Final = StatsNow(Rgb, *Fake);
    TestEqual(TEXT("session_stats frames_dropped_by_policy"), NumberOr(Final, TEXT("frames_dropped_by_policy")), 1.0);
    TestEqual(TEXT("session_stats frames_exported"), NumberOr(Final, TEXT("frames_exported")), 10.0);
    TestEqual(TEXT("session_stats frames_unaccounted"), NumberOr(Final, TEXT("frames_unaccounted")), 0.0);
    TestEqual(TEXT("session_stats frames_dropped_overflow"), NumberOr(Final, TEXT("frames_dropped_overflow")), 0.0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicySynchronousTest,
    "RealisticSensors.BacklogPolicy.Drop.SynchronousCaptureWaits", TestFlags)

bool FRSBacklogPolicySynchronousTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_sync"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, { Fake.Name }, Folder(TEXT("Sync")));
    ON_SCOPE_EXIT { Rgb->HoldRelease->Open(); };
    static_cast<ISensorInterface*>(Rgb)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
    if (!TestTrue(TEXT("precondition: the worker is full"), FillRgbWorker(Rgb))) { return false; }

    // A synchronous capture with the worker full: its frames (8, landed, and its own 9) wait for room, and are
    // delivered before it returns.
    Rgb->Land(8);
    Rgb->bSynchronousFlushLands = true;
    FRSFrameWorkerGateRef InCapture = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    TFuture<bool> Opener = OpenWhenWaiting(Rgb->GetFramePipelineForTest().GetFrameWorkerForTest(), Rgb->HoldRelease, InCapture);
    InCapture->Open();
    Rgb->PerformCapture(Timing(9, /*bSynchronous*/ true));
    TestTrue(TEXT("the synchronous capture's gather waited"), Opener.Get());
    TestEqual(TEXT("every frame emitted before the capture returned, its own included"), ImageFrames(*Fake),
        FString(TEXT("0,1,2,3,4,5,6,7,8,9")));
    TestEqual(TEXT("nothing dropped"), Rgb->GetRendezvous().GetStats().FramesDroppedByPolicy, int64(0));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDropSegTest,
    "RealisticSensors.BacklogPolicy.Drop.SegmentationWholeFrame", TestFlags)

bool FRSBacklogPolicyDropSegTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("dropped 1 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    Fx.World->GetSubsystem<USensorWorldSubsystem>()->bStartInstancesInTwoDraws = true;   // every frame drawn twice
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_drop_seg"));
    UTestQueuedSegSensor* Seg = NewObject<UTestQueuedSegSensor>(Fx.HostActor);
    FSensorCommonSettings& Common = Seg->GetCommonSettings();
    Common.ControlMode = ESensorControlMode::Manual;
    Common.Sinks = { Fake.Name };
    Common.OutputPath = Folder(TEXT("DropSeg"));
    Common.bExportConfigMetadata = false;
    Common.bExportFrameMetadata = true;
    Common.MetadataSubfolder = TEXT("metadata");
    Seg->Config.bEnableInstanceOutput = true;
    Seg->bFakeInstancePass = true;
    Seg->bEnableVisualizationRT = false;
    Seg->ImageWidth = 8;
    Seg->ImageHeight = 4;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    static_cast<ISensorInterface*>(Seg)->InitializeSensor();
    ON_SCOPE_EXIT { Seg->HoldRelease->Open(); };
    static_cast<ISensorInterface*>(Seg)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);

    // Eight frames, both passes landed, fill the worker (frame 0 held).
    Seg->HoldFrame = 0;
    for (int64 Frame = 0; Frame < 8; ++Frame) { Seg->PerformCapture(Timing(Frame)); }
    for (int64 Frame = 0; Frame < 8; ++Frame) { Seg->Land(Frame); Seg->LandInstance(Frame); }
    Seg->PerformCapture(Timing(8));
    if (!TestEqual(TEXT("precondition: eight frames gathered, the worker full"), Seg->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 8))
    {
        return false;
    }

    // Frame 8, both passes landed, is decided while the worker is full: dropped whole.
    Seg->Land(8);
    Seg->LandInstance(8);
    Seg->PerformCapture(Timing(9));
    TestFalse(TEXT("frame 8 was not gathered"), Seg->Gathered.Contains(8));
    TestFalse(TEXT("its instance pass was not polled"), Seg->InstancePolled.Contains(8));
    TestFalse(TEXT("its class pass was discarded"),
        Seg->FakeQueue.Entries.ContainsByPredicate([](const FReadbackEntrySnapshot& E) { return E.Frame == 8; }));
    TestFalse(TEXT("its second picture was discarded with it"),
        Seg->FakeInstanceQueue.Entries.ContainsByPredicate([](const FReadbackEntrySnapshot& E) { return E.Frame == 8; }));
    TestEqual(TEXT("counted as dropped by the policy"), Seg->GetRendezvous().GetStats().FramesDroppedByPolicy, int64(1));
    TestFalse(TEXT("its base capture-time copy was released (ReleaseFrame)"), Seg->GetFramePipelineForTest().HoldsFrameSettingsForTest(8));
    TestFalse(TEXT("...and its tables and settings (segmentation's override)"), Seg->HoldsCapturedFrame(8));
    TestTrue(TEXT("frame 9, captured and not decided, keeps both"),
        Seg->GetFramePipelineForTest().HoldsFrameSettingsForTest(9) && Seg->HoldsCapturedFrame(9));

    Seg->HoldRelease->Open();
    if (!TestTrue(TEXT("the held frames finished"), WaitComputed(Seg))) { return false; }
    Seg->Land(9);
    Seg->LandInstance(9);
    Seg->PerformCapture(Timing(10));
    Seg->GetFramePipelineForTest().FlushFrameWorker();
    TestEqual(TEXT("class images of frames 0-7 and 9, in order; nothing of frame 8"), ImageFrames(*Fake, TEXT("raw")),
        FString(TEXT("0,1,2,3,4,5,6,7,9")));
    TestEqual(TEXT("no record of frame 8 reached the sink"), CountFrame(*Fake, 8), 0);
    TestNotNull(TEXT("frame 9 has its instance image"), Fake->Records.FindByPredicate([](const FSensorOutputRecord& R)
        { return R.HasFrame() && R.FrameNumber == 9 && R.Channel == TEXT("raw_instance"); }));
    Seg->Land(10);
    Seg->LandInstance(10);
    static_cast<ISensorInterface*>(Seg)->OnRecordingSessionEnded();
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDropDvsGeneratorTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsGeneratorFull", TestFlags)

bool FRSBacklogPolicyDropDvsGeneratorTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("dropped 1 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_dvs_gen"));
    FWorkerDvsGenerator* Gen = nullptr;
    UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name }, Folder(TEXT("DvsGen")), /*Latency*/ 0, Gen);
    static_cast<ISensorInterface*>(Dvs)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
    Fake->Records.Reset();

    Dvs->PerformCapture(Timing(0));
    Dvs->LandRgb(0, DvsPixels(0));
    Dvs->PerformCapture(Timing(1));
    Dvs->LandRgb(1, DvsPixels(1));

    // Frame 2: the generator's queue is at its limit. Dropped at its capture: the generator never sees it.
    Gen->bHasRoom = false;
    Dvs->PerformCapture(Timing(2));
    Gen->bHasRoom = true;
    TestEqual(TEXT("the generator never took frame 2"), Gen->LastSubmitted, int64(1));
    TestFalse(TEXT("frame 2's source RGB was not queued"), Dvs->QueuedRgb.Contains(2));
    TestEqual(TEXT("no wait was counted for it"), Gen->RoomWaits.Waits, int64(0));

    Dvs->PerformCapture(Timing(3));
    Dvs->LandRgb(3, DvsPixels(3));
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();

    // Frame 3's window starts at frame 1's render, the last the generator took: it covers frame 2's.
    const int64 Render1 = Timing(1).CaptureEndNs;
    TestEqual(TEXT("windows: 0 empty, 1 from 0, 3 from 1 (covering the dropped 2)"), DvsWindows(*Fake),
        FString::Printf(TEXT("0:%lld,1:%lld,3:%lld"), Timing(0).CaptureEndNs, Timing(0).CaptureEndNs, Render1));
    TestEqual(TEXT("nothing of frame 2 reached the sink"), CountFrame(*Fake, 2), 0);
    const TSharedPtr<FJsonObject> Meta3 = MetadataOf(*Fake, 3);
    double End3 = 0.0;
    TestTrue(TEXT("frame 3 ends at its own render"), Meta3.IsValid() && Meta3->TryGetNumberField(TEXT("capture_end_ns"), End3)
        && static_cast<int64>(End3) == Timing(3).CaptureEndNs);
    const TSharedRef<FJsonObject> Stats = Dvs->SessionStats();
    TestEqual(TEXT("frames_dropped_by_policy"), Stats->GetNumberField(TEXT("frames_dropped_by_policy")), 1.0);
    TestEqual(TEXT("frames_exported"), Stats->GetNumberField(TEXT("frames_exported")), 3.0);
    TestEqual(TEXT("frames_unaccounted"), Stats->GetNumberField(TEXT("frames_unaccounted")), 0.0);
    TestEqual(TEXT("generator_frames_dropped_incomplete"), Stats->GetNumberField(TEXT("generator_frames_dropped_incomplete")), 0.0);
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDropDvsWorkerTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsWorkerFull", TestFlags)

bool FRSBacklogPolicyDropDvsWorkerTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("dropped 1 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_dvs_worker"));
    FWorkerDvsGenerator* Gen = nullptr;
    UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name }, Folder(TEXT("DvsWorker")), /*Latency*/ 0, Gen);
    static_cast<ISensorInterface*>(Dvs)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
    const FRSFrameWorkerGateRef Release = Dvs->HoldRelease;
    ON_SCOPE_EXIT { Release->Open(); };
    Dvs->HoldFrame = 0;
    Dvs->HoldKind = FDVSFrameStep::EKind::SourceRgb;   // the worker cannot drain: nothing finished to collect
    Fake->Records.Reset();
    if (!TestNotNull(TEXT("precondition: the DVS has its frame worker"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    FOpenIfGameThreadWaits Watchdog(Dvs->GetFramePipelineForTest().GetFrameWorkerForTest(), Release);   // a capture that waits fails, not hangs

    // Frames 0-3 taken, each source RGB landing right after its capture: frames 0-2's two steps and frame 3's source RGB
    // fill seven of the worker's eight places.
    for (int64 Frame = 0; Frame < 4; ++Frame)
    {
        Dvs->PerformCapture(Timing(Frame));
        Dvs->LandRgb(Frame, DvsPixels(Frame));
    }
    const int32 SubmittedBefore = Dvs->Submitted.Num();

    // Frame 4: frame 3's source RGB goes first, which leaves no room for frame 4's two steps: frame 4 is dropped before
    // it is taken; frame 3's batch takes the last place, nothing waits.
    Dvs->PerformCapture(Timing(4));
    TestEqual(TEXT("the generator never took frame 4"), Gen->LastSubmitted, int64(3));
    TestFalse(TEXT("frame 4's source RGB was not queued"), Dvs->QueuedRgb.Contains(4));
    TestEqual(TEXT("frame 3's source RGB and batch were handed over"), Dvs->Submitted.Num(), SubmittedBefore + 2);
    TestEqual(TEXT("the worker is full"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 8);
    TestEqual(TEXT("no cap wait"), Dvs->GetFramePipelineForTest().GetFrameWorkerWaitStats().Waits, int64(0));
    TestFalse(TEXT("no capture waited for the held step (the watchdog did not have to open it)"), Watchdog.Stop());

    Release->Open();
    if (!TestTrue(TEXT("computed"), WaitComputed(Dvs))) { return false; }
    Dvs->PerformCapture(Timing(5));
    Dvs->LandRgb(5, DvsPixels(5));
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
    TestEqual(TEXT("frames 0-3 and 5 whole, in order; nothing of 4; 5's window from 3's render"), DvsWindows(*Fake),
        FString::Printf(TEXT("0:%lld,1:%lld,2:%lld,3:%lld,5:%lld"), Timing(0).CaptureEndNs, Timing(0).CaptureEndNs,
            Timing(1).CaptureEndNs, Timing(2).CaptureEndNs, Timing(3).CaptureEndNs));
    for (const int64 Frame : { 0, 1, 2, 3, 5 })
    {
        TestNotNull(FString::Printf(TEXT("frame %lld's source RGB was emitted"), Frame), Fake->Records.FindByPredicate(
            [Frame](const FSensorOutputRecord& R) { return R.HasFrame() && R.FrameNumber == Frame && R.Channel == TEXT("rgb"); }));
    }
    TestEqual(TEXT("nothing of frame 4"), CountFrame(*Fake, 4), 0);
    TestEqual(TEXT("frames_dropped_by_policy"), Dvs->SessionStats()->GetNumberField(TEXT("frames_dropped_by_policy")), 1.0);
    TestEqual(TEXT("frames_unaccounted"), Dvs->SessionStats()->GetNumberField(TEXT("frames_unaccounted")), 0.0);
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDropDvsRgbTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsSourceRgbFull", TestFlags)

bool FRSBacklogPolicyDropDvsRgbTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_dvs_rgb"));
    FWorkerDvsGenerator* Gen = nullptr;
    UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name }, Folder(TEXT("DvsRgb")), /*Latency*/ 20, Gen);
    static_cast<ISensorInterface*>(Dvs)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);

    // Six source RGB in flight, none landed: a seventh would bring the queue to its limit.
    for (int64 Frame = 0; Frame < 6; ++Frame) { Dvs->PerformCapture(Timing(Frame)); }
    TestEqual(TEXT("precondition: six in flight"), Dvs->NumRgbInFlight(), 6);
    Dvs->PerformCapture(Timing(6));
    TestEqual(TEXT("frame 6 dropped: the generator never took it"), Gen->LastSubmitted, int64(5));
    TestEqual(TEXT("...its source RGB not queued"), Dvs->NumRgbInFlight(), 6);
    TestEqual(TEXT("counted"), Dvs->SessionStats()->GetNumberField(TEXT("frames_dropped_by_policy")), 1.0);
    TestEqual(TEXT("no source RGB wait"), Dvs->SessionStats()->GetNumberField(TEXT("source_rgb_waits")), 0.0);

    // Once one lands, the next capture is taken.
    Dvs->LandRgb(0, DvsPixels(0));
    Dvs->PerformCapture(Timing(7));
    TestEqual(TEXT("frame 7 taken"), Gen->LastSubmitted, int64(7));
    for (int64 Frame = 1; Frame < 8; ++Frame) { Dvs->LandRgb(Frame, DvsPixels(Frame)); }
    AddExpectedMessagePlain(TEXT("dropped 1 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
    TestEqual(TEXT("nothing of frame 6"), CountFrame(*Fake, 6), 0);
    TestEqual(TEXT("frames_unaccounted"), Dvs->SessionStats()->GetNumberField(TEXT("frames_unaccounted")), 0.0);
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDvsCollectsFirstTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsCollectsBeforeDropping", TestFlags)

bool FRSBacklogPolicyDvsCollectsFirstTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_dvs_collects"));
    FWorkerDvsGenerator* Gen = nullptr;
    UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, Folder(TEXT("DvsCollects")), /*Latency*/ 0, Gen);
    static_cast<ISensorInterface*>(Dvs)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
    const FRSFrameWorkerGateRef Release = Dvs->HoldRelease;
    ON_SCOPE_EXIT { Release->Open(); };
    Dvs->HoldFrame = 0;
    Dvs->HoldKind = FDVSFrameStep::EKind::Batch;   // nothing is delivered while the worker fills
    Gen->Clock = 0;                                 // a batch is ready once Clock reaches its frame
    Fake->Records.Reset();
    // Every capture below is made WITHOUT the delivery a capture's start makes: the state where steps finished
    // between that delivery and the drop decision.
    auto Capture = [Dvs, Gen](int64 Frame, int64 Clock) { Gen->Clock = Clock; Dvs->CaptureWithoutDelivery(Timing(Frame)); };

    // Frames 0-7 with no SourceRGB output (one step each): 0-5 handed over at once (six steps in the worker); 6 and 7
    // taken, their batches not ready yet.
    const FDVSOutputConfig RgbOutput(true, TEXT("rgb"), EDVSOutputType::SourceRGB);
    Dvs->Outputs.RemoveAll([](const FDVSOutputConfig& O) { return O.OutputType == EDVSOutputType::SourceRGB; });
    for (int64 Frame = 0; Frame < 6; ++Frame) { Capture(Frame, Frame); }
    Capture(6, 5);
    Capture(7, 5);
    // Frames 8-13 with a SourceRGB output, their source RGB in flight; at frame 13 the batches of 6 and 7 come back and
    // take the worker's last two places.
    Dvs->Outputs.Add(RgbOutput);
    for (int64 Frame = 8; Frame < 13; ++Frame) { Capture(Frame, 5); }
    Capture(13, 7);
    if (!TestEqual(TEXT("precondition: frames 0-13 taken"), Gen->Taken.Num(), 14)
        || !TestEqual(TEXT("precondition: the worker reads full"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 8)
        || !TestEqual(TEXT("precondition: six source RGB in flight"), Dvs->NumRgbInFlight(), 6))
    {
        return false;
    }
    // Every step in the worker FINISHES, nothing collects it; then the six source RGB land.
    Release->Open();
    if (!TestTrue(TEXT("precondition: every step finished"), WaitComputed(Dvs))) { return false; }
    for (int64 Frame = 8; Frame < 14; ++Frame) { Dvs->LandRgb(Frame, DvsPixels(Frame)); }

    // Frame 14: "wait" would not block (the worker's steps are finished, the source RGB landed), so it is taken: the
    // finished steps are delivered, the landed source RGB handed over, and only then is the frame judged.
    Capture(14, 7);
    TestEqual(TEXT("frame 14 taken, not dropped as \"source RGB at its limit\""), Gen->LastSubmitted, int64(14));
    TestEqual(TEXT("nothing dropped"), Dvs->SessionStats()->GetNumberField(TEXT("frames_dropped_by_policy")), 0.0);
    TestEqual(TEXT("its source RGB is the only one in flight"), Dvs->NumRgbInFlight(), 1);
    TestEqual(TEXT("no cap wait"), Dvs->GetFramePipelineForTest().GetFrameWorkerWaitStats().Waits, int64(0));

    Gen->Clock = 100;
    Dvs->LandRgb(14, DvsPixels(14));
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
    for (int64 Frame = 0; Frame < 15; ++Frame)
    {
        const TSharedPtr<FJsonObject> Meta = MetadataOf(*Fake, Frame);
        const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
        const bool bListed = Meta.IsValid() && Meta->TryGetArrayField(TEXT("output_files"), Files);
        TestTrue(FString::Printf(TEXT("frame %lld delivered whole"), Frame), Frame < 8 ? bListed
            : bListed && Files->Num() > 0 && (*Files)[0]->AsString() == FString::Printf(TEXT("rgb/%06lld.png"), Frame));
    }
    TestEqual(TEXT("frames_unaccounted"), Dvs->SessionStats()->GetNumberField(TEXT("frames_unaccounted")), 0.0);
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyWaitDvsTest,
    "RealisticSensors.BacklogPolicy.Wait.DvsWaitsCounted", TestFlags)

bool FRSBacklogPolicyWaitDvsTest::RunTest(const FString& Parameters)
{
    // The source RGB of the frame that reaches the limit is in no real readback queue (the test sensor queues none): the
    // wait's flush has nothing to wait for, and the frame's source RGB is given up, as a queue that dropped it would be.
    AddExpectedMessagePlain(TEXT("source RGB of frame 6 was not read back"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_dvs_wait"));
    FWorkerDvsGenerator* Gen = nullptr;
    UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name }, Folder(TEXT("DvsWait")), /*Latency*/ 20, Gen);
    TestEqual(TEXT("precondition: the default policy"), Dvs->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Wait);
    const TSharedRef<FJsonObject> Zero = Dvs->SessionStats();
    for (const TCHAR* Key : { TEXT("generator_waits"), TEXT("generator_wait_ms"), TEXT("source_rgb_waits"), TEXT("source_rgb_wait_ms"),
                              TEXT("frame_worker_waits"), TEXT("frame_worker_wait_ms"), TEXT("frames_dropped_by_policy") })
    {
        TestEqual(FString::Printf(TEXT("%s written, 0"), Key), NumberOr(Zero, Key), 0.0);
    }

    // The generator's queue is full at frame 0: the frame is taken after the wait, and the wait is counted.
    Gen->bHasRoom = false;
    Dvs->PerformCapture(Timing(0));
    Gen->bHasRoom = true;
    TestEqual(TEXT("frame 0 taken"), Gen->LastSubmitted, int64(0));
    TestEqual(TEXT("generator_waits"), Dvs->SessionStats()->GetNumberField(TEXT("generator_waits")), 1.0);
    TestEqual(TEXT("generator_wait_ms"), Dvs->SessionStats()->GetNumberField(TEXT("generator_wait_ms")),
        Gen->SimulatedWaitSeconds * 1000.0, 1e-9);

    // Frames 1-6: the seventh source RGB in flight makes the capture wait for them.
    for (int64 Frame = 1; Frame < 6; ++Frame) { Dvs->PerformCapture(Timing(Frame)); }
    for (int64 Frame = 0; Frame < 6; ++Frame) { Dvs->LandRgb(Frame, DvsPixels(Frame)); }
    Dvs->PerformCapture(Timing(6));
    TestEqual(TEXT("source_rgb_waits"), Dvs->SessionStats()->GetNumberField(TEXT("source_rgb_waits")), 1.0);
    TestTrue(TEXT("source_rgb_wait_ms is written"), Dvs->SessionStats()->HasField(TEXT("source_rgb_wait_ms")));
    TestEqual(TEXT("nothing dropped"), Dvs->SessionStats()->GetNumberField(TEXT("frames_dropped_by_policy")), 0.0);
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyStopReplyTest,
    "RealisticSensors.BacklogPolicy.StopReplyTotalsDrops", TestFlags)

bool FRSBacklogPolicyStopReplyTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("dropped 1 whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("the API subsystem"), Api) || !TestNotNull(TEXT("the world subsystem"), WS)) { return false; }
    Api->ApiToken.Reset();
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_rpc"));
    WS->Sinks = { Fake.Name };
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, {}, FString(), ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Rgb));
    ON_SCOPE_EXIT { Rgb->HoldRelease->Open(); };

    auto Call = [Api](const TCHAR* Method, const TCHAR* ParamsJson)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), Method, ParamsJson));
    };
    auto Result = [](const RealisticSensorsTests::FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Res = nullptr;
        return R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Res) ? *Res : TSharedPtr<FJsonObject>();
    };

    const RealisticSensorsTests::FRpcReply Start = Call(TEXT("start_recording"),
        TEXT(R"({"mode": "Manual", "session_name": "BacklogRpc", "output_path": "RealisticSensorsTests", "backlog_policy": "DROP"})"));
    if (!TestEqual(FString::Printf(TEXT("start_recording accepted (%s)"), *Start.ErrorMessage()), Start.ErrorCode(), 0)) { return false; }
    TestEqual(TEXT("the session's policy, read ignoring case"), WS->GetCurrentSession().BacklogPolicy, ESensorBacklogPolicy::Drop);
    // A guard, not only a check: with Wait the held worker below would make the capture wait for good.
    if (!TestEqual(TEXT("the sensor holds it"), Rgb->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Drop)) { return false; }
    const FString Root = WS->GetCurrentSession().OutputPath;

    // The session's sensor drops one frame (its worker held full), driven directly: a Manual session's own capture is
    // synchronous and never drops.
    if (!TestTrue(TEXT("precondition: the worker is full"), FillRgbWorker(Rgb))) { return false; }
    Rgb->Land(8);
    Rgb->PerformCapture(Timing(9));
    const TSharedPtr<FJsonObject> Status = Result(Call(TEXT("get_recording_status"), TEXT("{}")));
    FString StatusPolicy;
    TestTrue(TEXT("get_recording_status reports the policy"), Status.IsValid() && Status->TryGetStringField(TEXT("backlog_policy"), StatusPolicy)
        && StatusPolicy == TEXT("drop"));
    TestEqual(TEXT("...and the drops so far"), NumberOr(Status, TEXT("frames_dropped_by_policy")), 1.0);

    Rgb->HoldRelease->Open();
    Rgb->Land(9);
    const TSharedPtr<FJsonObject> Stop = Result(Call(TEXT("stop_recording"), TEXT("{}")));
    TestEqual(TEXT("stop_recording totals the session's drops"), NumberOr(Stop, TEXT("frames_dropped_by_policy")), 1.0);
    TestEqual(TEXT("...beside exports_skipped"), NumberOr(Stop, TEXT("exports_skipped")), 0.0);
    bool bExportsFlushed = false;
    TestTrue(TEXT("a clean stop flushed its exports (exports_flushed true)"),
        Stop.IsValid() && Stop->TryGetBoolField(TEXT("exports_flushed"), bExportsFlushed) && bExportsFlushed);
    TestEqual(TEXT("the stopped session keeps its total"), WS->GetCurrentSession().TotalFramesDroppedByPolicy, int64(1));
    TestEqual(TEXT("the sensor is back to Wait"), Rgb->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Wait);

    const TSharedPtr<FJsonObject> Idle = Result(Call(TEXT("get_recording_status"), TEXT("{}")));
    TestEqual(TEXT("not recording: frames_dropped_by_policy 0"), NumberOr(Idle, TEXT("frames_dropped_by_policy")), 0.0);
    TestFalse(TEXT("not recording: no backlog_policy"), Idle.IsValid() && Idle->HasField(TEXT("backlog_policy")));

    FSensorExportUtils::FlushPendingExports(5.0f);
    IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// A frame the generator took is always delivered whole under "drop" (review of step 7)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDvsTakenOutlivesDropsTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsTakenFrameOutlivesDrops", TestFlags)

bool FRSBacklogPolicyDvsTakenOutlivesDropsTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_dvs_outlives"));
    FWorkerDvsGenerator* Gen = nullptr;
    UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, Folder(TEXT("DvsOutlives")), /*Latency*/ 0, Gen);
    static_cast<ISensorInterface*>(Dvs)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
    const FRSFrameWorkerGateRef Release = Dvs->HoldRelease;
    ON_SCOPE_EXIT { Release->Open(); };
    Dvs->HoldFrame = 0;
    Dvs->HoldKind = FDVSFrameStep::EKind::SourceRgb;   // frame 0's source RGB never finishes: the worker cannot drain
    Fake->Records.Reset();
    if (!TestNotNull(TEXT("precondition: the DVS has its frame worker"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    FOpenIfGameThreadWaits Watchdog(Dvs->GetFramePipelineForTest().GetFrameWorkerForTest(), Release);   // a capture that waits fails, not hangs

    // Frames 0-2 handed over whole (six steps, the first held); frames 3 and 4 TAKEN, their source RGB still in flight.
    for (int64 Frame = 0; Frame < 3; ++Frame)
    {
        Dvs->PerformCapture(Timing(Frame));
        Dvs->LandRgb(Frame, DvsPixels(Frame));
    }
    Dvs->PerformCapture(Timing(3));
    Dvs->PerformCapture(Timing(4));
    if (!TestEqual(TEXT("precondition: frames 0-4 taken"), Gen->Taken.Num(), 5)) { return false; }
    Dvs->LandRgb(3, DvsPixels(3));
    Dvs->LandRgb(4, DvsPixels(4));
    // A setting changed now is for the frames captured after it: frames 3 and 4 keep their own.
    Dvs->GetCommonSettings().MetadataSubfolder = TEXT("metadata2");

    // Twenty captures with the worker full: each is dropped before it is taken, and releases its copy at once.
    for (int64 Frame = 5; Frame < 25; ++Frame)
    {
        Dvs->PerformCapture(Timing(Frame));
    }
    TestEqual(TEXT("no capture was taken while the worker was full"), Gen->Taken.Num(), 5);
    TestTrue(TEXT("frame 3's copy is still held"), Dvs->GetFramePipelineForTest().HoldsFrameSettingsForTest(3));
    TestTrue(TEXT("frame 4's copy is still held"), Dvs->GetFramePipelineForTest().HoldsFrameSettingsForTest(4));
    TestFalse(TEXT("a dropped frame's copy was released"), Dvs->GetFramePipelineForTest().HoldsFrameSettingsForTest(10));
    TestFalse(TEXT("no capture waited for the held step (the watchdog did not have to open it)"), Watchdog.Stop());

    Release->Open();
    if (!TestTrue(TEXT("the held steps finished"), WaitComputed(Dvs))) { return false; }
    Dvs->PerformCapture(Timing(25));
    Dvs->LandRgb(25, DvsPixels(25));
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();

    for (const int64 Frame : { 3, 4 })
    {
        TestNotNull(FString::Printf(TEXT("frame %lld delivered, with the metadata folder of its capture"), Frame),
            Fake->Records.FindByPredicate([Frame](const FSensorOutputRecord& R)
            { return R.HasFrame() && R.FrameNumber == Frame && R.Channel == TEXT("metadata"); }));
        const TSharedPtr<FJsonObject> Meta = MetadataOf(*Fake, Frame);
        const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
        TestTrue(FString::Printf(TEXT("frame %lld whole: its metadata lists its source RGB first"), Frame),
            Meta.IsValid() && Meta->TryGetArrayField(TEXT("output_files"), Files) && Files->Num() > 0
            && (*Files)[0]->AsString() == FString::Printf(TEXT("rgb/%06lld.png"), Frame));
    }
    TestNotNull(TEXT("frame 25, captured after the change, uses the new folder"),
        Fake->Records.FindByPredicate([](const FSensorOutputRecord& R) { return R.HasFrame() && R.FrameNumber == 25 && R.Channel == TEXT("metadata2"); }));
    const TSharedRef<FJsonObject> Stats = Dvs->SessionStats();
    TestEqual(TEXT("frames_unaccounted"), Stats->GetNumberField(TEXT("frames_unaccounted")), 0.0);
    TestEqual(TEXT("frames_exported: the six taken"), Stats->GetNumberField(TEXT("frames_exported")), 6.0);
    TestEqual(TEXT("frames_dropped_by_policy: the twenty"), Stats->GetNumberField(TEXT("frames_dropped_by_policy")), 20.0);
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

namespace
{
    /** A "drop" DVS (a SourceRGB output) under sustained overload: the frame worker frees ONE step per capture (metered
     *  steps), each frame's source RGB lands right after its capture, and the generator behaves as a real one of
     *  NotReadyLimit / Latency (its own limit counts frames not yet ready, never ready ones). Every taken frame must be
     *  delivered whole, nothing refused, and the frames taken and not handed over, and the generator's list, stay
     *  within MaxFramesTakenAhead. */
    bool RunSustainedOverload(FAutomationTestBase& T, const TCHAR* Leaf, int32 Latency, int32 NotReadyLimit)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(*FString::Printf(TEXT("rs_test_backlog_overload_%s"), Leaf));
        FWorkerDvsGenerator* Gen = nullptr;
        UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, Folder(Leaf), Latency, Gen);
        Gen->NotReadyLimit = NotReadyLimit;
        static_cast<ISensorInterface*>(Dvs)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
        Dvs->bMeterSteps = true;
        const TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> Allowed = Dvs->StepsAllowed;
        ON_SCOPE_EXIT { Allowed->store(1 << 30); };
        Fake->Records.Reset();

        constexpr int64 NumCaptures = 80;
        int32 MaxTakenAhead = 0;
        for (int64 Frame = 0; Frame < NumCaptures; ++Frame)
        {
            // One more step may finish; wait until it has (or until nothing is left to finish). No credit is banked:
            // the allowance never runs ahead of the steps handed over, so the worker frees at most one place a capture.
            Allowed->store(FMath::Min(Allowed->load() + 1, Dvs->NextMeteredStep));
            const double GiveUp = FPlatformTime::Seconds() + SafetySeconds;
            while (Dvs->StepsFinished->load() < FMath::Min(Allowed->load(), Dvs->NextMeteredStep) && FPlatformTime::Seconds() < GiveUp)
            {
                FPlatformProcess::Sleep(0.0005f);   // polls the worker; the meter is the mechanism
            }
            Dvs->PerformCapture(Timing(Frame));
            Dvs->LandRgb(Frame, DvsPixels(Frame));
            MaxTakenAhead = FMath::Max(MaxTakenAhead, Dvs->TakenAhead());
        }
        Allowed->store(1 << 30);
        T.AddInfo(FString::Printf(TEXT("%s: %d of %lld captures taken; most taken ahead %d; most in the generator %d"), Leaf,
            Gen->Taken.Num(), NumCaptures, MaxTakenAhead, Gen->MaxInFlight));
        if (Gen->Taken.Num() < NumCaptures)
        {
            T.AddExpectedMessagePlain(TEXT("whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
                EAutomationExpectedMessageFlags::Contains, 1);
        }
        static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();

        T.TestTrue(FString::Printf(TEXT("%s: the overload dropped frames (%d of %lld taken)"), Leaf, Gen->Taken.Num(), NumCaptures),
            Gen->Taken.Num() < NumCaptures && Gen->Taken.Num() > 4);
        T.TestTrue(FString::Printf(TEXT("%s: taken and not handed over stayed within the bound (max %d)"), Leaf, MaxTakenAhead),
            MaxTakenAhead <= UDVSSensor::MaxFramesTakenAhead);
        T.TestTrue(FString::Printf(TEXT("%s: the generator's list stayed within the bound (max %d)"), Leaf, Gen->MaxInFlight),
            Gen->MaxInFlight <= UDVSSensor::MaxFramesTakenAhead);
        int32 Whole = 0;
        for (const int64 Frame : Gen->Taken)
        {
            const TSharedPtr<FJsonObject> Meta = MetadataOf(*Fake, Frame);
            const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
            Whole += Meta.IsValid() && Meta->TryGetArrayField(TEXT("output_files"), Files) && Files->Num() > 0
                && (*Files)[0]->AsString() == FString::Printf(TEXT("rgb/%06lld.png"), Frame) ? 1 : 0;
        }
        T.TestEqual(FString::Printf(TEXT("%s: every taken frame delivered whole (source RGB, batch, metadata listing it)"), Leaf),
            Whole, Gen->Taken.Num());
        for (int64 Frame = 0; Frame < NumCaptures; ++Frame)
        {
            if (!Gen->Taken.Contains(Frame) && CountFrame(*Fake, Frame) > 0)
            {
                T.AddError(FString::Printf(TEXT("%s: dropped frame %lld has records"), Leaf, Frame));
            }
        }
        const TSharedRef<FJsonObject> Stats = Dvs->SessionStats();
        T.TestEqual(FString::Printf(TEXT("%s: frames_unaccounted"), Leaf), Stats->GetNumberField(TEXT("frames_unaccounted")), 0.0);
        T.TestEqual(FString::Printf(TEXT("%s: frames_exported"), Leaf), Stats->GetNumberField(TEXT("frames_exported")),
            static_cast<double>(Gen->Taken.Num()));
        T.TestEqual(FString::Printf(TEXT("%s: frames_dropped_by_policy"), Leaf), Stats->GetNumberField(TEXT("frames_dropped_by_policy")),
            static_cast<double>(NumCaptures - Gen->Taken.Num()));
        static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
        FSensorExportUtils::FlushPendingExports(5.0f);
        return true;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyOverloadGpuTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsSustainedOverloadFakeGeneratorGpuLimits", TestFlags)

bool FRSBacklogPolicyOverloadGpuTest::RunTest(const FString& Parameters)
{
    // A fake generator with the GPU generator's limits: 4 readbacks not yet ready at most, ready requests uncounted, two
    // captures of latency.
    return RunSustainedOverload(*this, TEXT("OverloadGpu"), /*Latency*/ 2, /*NotReadyLimit*/ 4);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyOverloadCpuTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsSustainedOverloadFakeGeneratorCpuLimits", TestFlags)

bool FRSBacklogPolicyOverloadCpuTest::RunTest(const FString& Parameters)
{
    // A fake generator with the CPU generator's limits under Async readback: 7 frames not yet computed at most, computed
    // batches uncounted.
    return RunSustainedOverload(*this, TEXT("OverloadCpu"), /*Latency*/ 3, /*NotReadyLimit*/ 7);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicySlowGeneratorTest,
    "RealisticSensors.BacklogPolicy.Drop.DvsSlowGeneratorStaysBounded", TestFlags)

bool FRSBacklogPolicySlowGeneratorTest::RunTest(const FString& Parameters)
{
    // A generator whose batches come back 20 captures after their own (a GPU far behind), with room in its own queue
    // and in the worker throughout: the frames taken and not handed over are what grows. The bound stops it at
    // MaxFramesTakenAhead: later captures are dropped until batches come back, every taken frame keeps its copy and
    // is delivered whole.
    AddExpectedMessagePlain(TEXT("whole frame(s) this session under its backlog policy"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_slow_gen"));
    FWorkerDvsGenerator* Gen = nullptr;
    UTestWorkerDvsSensor* Dvs = MakeDvs(Fx, { Fake.Name }, Folder(TEXT("SlowGen")), /*Latency*/ 20, Gen);
    Dvs->Outputs.RemoveAll([](const FDVSOutputConfig& O) { return O.OutputType == EDVSOutputType::SourceRGB; });
    static_cast<ISensorInterface*>(Dvs)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);
    Fake->Records.Reset();

    constexpr int64 NumCaptures = 60;
    int32 MaxTakenAhead = 0;
    for (int64 Frame = 0; Frame < NumCaptures; ++Frame)
    {
        Gen->Clock = Frame;
        Dvs->PerformCapture(Timing(Frame));
        MaxTakenAhead = FMath::Max(MaxTakenAhead, Dvs->TakenAhead());
    }
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
    AddInfo(FString::Printf(TEXT("%d of %lld captures taken; most taken ahead %d; most in the generator %d"),
        Gen->Taken.Num(), NumCaptures, MaxTakenAhead, Gen->MaxInFlight));
    TestTrue(TEXT("taken and not handed over stayed within the bound"), MaxTakenAhead <= UDVSSensor::MaxFramesTakenAhead);
    TestTrue(TEXT("the generator's list stayed within the bound"), Gen->MaxInFlight <= UDVSSensor::MaxFramesTakenAhead);
    int32 Delivered = 0;
    for (const int64 Frame : Gen->Taken) { Delivered += MetadataOf(*Fake, Frame).IsValid() ? 1 : 0; }
    TestEqual(TEXT("every taken frame delivered"), Delivered, Gen->Taken.Num());
    const TSharedRef<FJsonObject> Stats = Dvs->SessionStats();
    TestEqual(TEXT("frames_unaccounted"), Stats->GetNumberField(TEXT("frames_unaccounted")), 0.0);
    TestEqual(TEXT("frames_dropped_by_policy"), Stats->GetNumberField(TEXT("frames_dropped_by_policy")),
        static_cast<double>(NumCaptures - Gen->Taken.Num()));
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyCollectsFirstTest,
    "RealisticSensors.BacklogPolicy.Drop.CollectsBeforeDropping", TestFlags)

bool FRSBacklogPolicyCollectsFirstTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_backlog_collects"));
    UTestPolledRgbSensor* Rgb = MakeRgb(Fx, { Fake.Name }, Folder(TEXT("Collects")));
    static_cast<ISensorInterface*>(Rgb)->SetSessionBacklogPolicy(ESensorBacklogPolicy::Drop);

    // Eight frames gathered by one capture fill the worker; they all FINISH, and nothing collects them yet.
    for (int64 Frame = 0; Frame < 8; ++Frame) { Rgb->PerformCapture(Timing(Frame)); }
    for (int64 Frame = 0; Frame < 8; ++Frame) { Rgb->Land(Frame); }
    Rgb->PerformCapture(Timing(8));
    if (!TestEqual(TEXT("precondition: the worker reads full"), Rgb->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 8)
        || !TestTrue(TEXT("precondition: every frame in it finished"), WaitComputed(Rgb)))
    {
        return false;
    }

    // Frame 8 is decided with the worker reading full of FINISHED frames: "wait" would not have blocked, so it is not
    // dropped: the finished frames are delivered first and frame 8 is gathered.
    Rgb->Land(8);
    Rgb->DecideWithoutCollect(Timing(9));
    TestTrue(TEXT("frame 8 was gathered"), Rgb->Gathered.Contains(8));
    TestEqual(TEXT("nothing dropped"), Rgb->GetRendezvous().GetStats().FramesDroppedByPolicy, int64(0));
    TestEqual(TEXT("the finished frames were delivered first"), ImageFrames(*Fake), FString(TEXT("0,1,2,3,4,5,6,7")));
    Rgb->GetFramePipelineForTest().FlushFrameWorker();
    TestEqual(TEXT("then frame 8"), ImageFrames(*Fake), FString(TEXT("0,1,2,3,4,5,6,7,8")));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyWaitBackTest,
    "RealisticSensors.BacklogPolicy.WaitBackForUninitializedSensors", TestFlags)

bool FRSBacklogPolicyWaitBackTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("Started capturing, but the session holds NO sensor"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);   // both sensors fail their init, by design
    RealisticSensorsTests::FControllerFixture Fx;
    const FString Path = Folder(TEXT("WaitBack"));
    Fx.Controller->OutputPath = Path;
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->BacklogPolicy = ESensorBacklogPolicy::Drop;
    auto AddFailing = [&Fx](const TCHAR* Name)
    {
        UTestSensor* S = NewObject<UTestSensor>(Fx.HostActor, Name);
        S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->bInitializeFails = true;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    };
    UTestSensor* Stays = AddFailing(TEXT("BpFailsStays"));
    UTestSensor* Leaves = AddFailing(TEXT("BpFailsLeaves"));

    Fx.Controller->StartCapturing();
    TestTrue(TEXT("precondition: neither initialized"), !Stays->IsInitialized() && !Leaves->IsInitialized());
    TestEqual(TEXT("precondition: handed the session's Drop before its init"), Stays->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Drop);

    Fx.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(Leaves));
    TestEqual(TEXT("an uninitialized sensor that leaves gives Drop back"), Leaves->GetSessionBacklogPolicy(), ESensorBacklogPolicy::Wait);
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("an uninitialized sensor the session held gives Drop back at the stop"), Stays->GetSessionBacklogPolicy(),
        ESensorBacklogPolicy::Wait);
    IFileManager::Get().DeleteDirectory(*Path, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
