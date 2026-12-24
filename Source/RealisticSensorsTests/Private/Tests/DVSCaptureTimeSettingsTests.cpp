// A DVS frame is exported with the settings in force when it was CAPTURED, not with the ones in force when its
// source RGB lands and its batch comes back from the generator, captures later.
//
// PURPOSE
// The DVS exports a frame in two steps after its capture: the source RGB when its readback lands (LandSourceRgb),
// then the event files, the event visualization and the metadata when the generator hands the frame's batch back
// (ExportBatch). A setting can change in between (configure_sensor is not gated while a session runs, and a Manual
// sensor's settings are its caller's to write). Both steps read a copy taken at the capture: the base's per-frame
// settings (record identity, sink list, raster, the metadata switch and folder) and the DVS's own (its Outputs and
// the visualization palette, with the frame's camera and optics). A change applies from the frame captured after
// it (testbed plan perf 3d, decision 3; step 2c).
//
//   DVS.CaptureTimeSettings.Outputs
//       Frame 0 is captured with Outputs = events CSV under "raw", the visualization under "viz", the source RGB
//       under "rgb"; then the CSV moves to "raw_after", the visualization is disabled and the source RGB moves to
//       "rgb_after". Frame 0's source RGB, events, visualization and metadata (its output_files) all follow the
//       capture-time Outputs. Frame 1, captured after the change, follows the new ones (no visualization).
//   DVS.CaptureTimeSettings.ConfigAndMetadata
//       Frame 0 is captured with a black background in the visualization palette (Config.BackgroundColor, read
//       only by the export) and frame metadata on under "meta_at_capture"; then the background turns green and
//       metadata is switched off. Frame 0's visualization is black where no event fell, and its metadata is
//       written under "meta_at_capture". Frame 1: a green background and no metadata.
//   DVS.CaptureTimeSettings.SinksAndPath
//       Frame 0 is captured with the sink list [A] and export folder P1; the list is then set to [B] and the
//       folder to P2 (a direct write, which drops nothing in flight): every record of frame 0 (source RGB, event
//       file, visualization, metadata) goes to A stamped P1, none to B. Frame 1 goes to B stamped P2.
//   DVS.CaptureTimeSettings.NoCopyRefused
//       A frame whose capture recorded no base copy (the capture-time settings PerformCapture records) is not
//       exported when its batch comes back: one Error names the sensor and the frame, and no record of it is
//       emitted. The frame captured next exports as usual. The refused frame is lost in session_stats: not
//       exported, unaccounted (it once counted as exported).
//   DVS.CpuQueue.EmptyWindowBurstWaitsForRoom
//       The real CPU generator, Async readback: frame 100's input readback has not landed, and 20 more captures
//       come at the same world instant (empty windows; a CaptureNow burst), each with its own visualization and
//       metadata folder. The generator never holds more than its limit (MaxQueuedFrames): the capture that would
//       exceed it waits for room, as a non-empty one does, and the frame that did not land in that bounded wait is
//       given up (its loss counted, generator_frames_dropped_incomplete). No frame is refused for want of its
//       capture-time copy, and each of the 20 is exported with its own settings. Before the empty-window path
//       waited, the queue grew without limit, the two 16-entry stores dropped the oldest copies and those frames
//       were refused.
//   DVS.CpuQueue.PendingCountIncludesReadyBatches
//       The real CPU generator's GetPendingCount counts its READY batches (computed, not yet polled) as well as its
//       queued frames, while its own limit (HasRoomForFrame, MaxQueuedFrames) counts the queued frames only. A "drop"
//       session's bound on the frames a DVS took and has not handed over (UDVSSensor::MaxFramesTakenAhead) reads
//       GetPendingCount, and holds only because of this. Driven with empty windows (computed in the call, no pixel
//       read) and one frame whose readback has not landed.
//
// WHAT IS DRIVEN
// No renderer under -nullrhi: the generator is a fake that holds every frame until the flush (as the GPU
// generator's FlushAllPending), and a capture is what UCameraSensorBase::PerformCapture runs for a DVS after the
// scene capture: the base's per-frame copy (RecordFrame), then ProcessCapturedData. The render
// target is never read, so the capture itself emits no source RGB; the source RGB is then emitted with hand-fed
// HDR pixels through EmitCaptureOutputs, what a source RGB that lands later goes through (LandSourceRgb). The
// batches come back through ExportFlushedBatches (a synchronous capture's delivery and the session-end drain,
// the same per-frame export as the per-tick poll). These tests run in the fast lane (-nullrhi).
//
// MUTATION THIS MUST FAIL: the export reading the live settings. The first four were red on RS d778b073, which did;
// EmptyWindowBurstWaitsForRoom on RS a920bb85, whose CPU generator queued empty windows without limit.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.CaptureTimeSettings;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestDvsGeneratorFakes.h"
#include "CameraSensors/DVS/DVSEventGenerator_CPU.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

/** UDVSSensor's automation fence for these tests (its friend). */
struct FRSDVSCaptureTimeTestAccess
{
    /** As InitializeSensor leaves the sensor, without rendering: Generator, a render target that is handed to it
     *  and never read, the visualization buffer OnRenderTargetCreated sizes, and PreviousRenderNs as the render
     *  before the first capture (so frame 0's window is not empty and carries events). */
    static void Install(UDVSSensor* Dvs, IDVSEventGenerator* Generator, int64 PreviousRenderNs)
    {
        Dvs->Generator = TUniquePtr<IDVSEventGenerator>(Generator);
        Dvs->RenderTarget = NewObject<UTextureRenderTarget2D>(Dvs);
        Dvs->PreviousRenderNs = PreviousRenderNs;
        Dvs->VisualizationBufferNum = Dvs->ImageWidth * Dvs->ImageHeight;
    }

    /** One capture as PerformCapture runs it for a DVS after the scene capture: the account's tick, the base's
     *  per-frame copy unless bRecordBaseCopy is false, then ProcessCapturedData. */
    static void Capture(UDVSSensor* Dvs, const FSensorTimingInfo& Timing, bool bRecordBaseCopy = true)
    {
        Dvs->Pipeline.GetRendezvous().BeginTick();
        if (bRecordBaseCopy)
        {
            Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);
        }
        Dvs->ProcessCapturedData(Timing);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();   // its delivery: the next capture's, made now (DVS on the frame worker)
    }

    /** Frame's source RGB emitted from Hdr, as when its readback lands (LandSourceRgb); its window starts at
     *  WindowStartNs. */
    static void LandSourceRgb(UDVSSensor* Dvs, const FSensorTimingInfo& Capture, int64 WindowStartNs, const TArray<FLinearColor>& Hdr)
    {
        TArray<FLinearColor> Pixels = Hdr;   // the capture's read: the source RGB takes it
        Dvs->EmitCaptureOutputs(Capture, WindowStartNs, &Pixels);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();   // its delivery: the next capture's, made now (DVS on the frame worker)
    }

    /** Every batch the generator holds, exported in frame order. */
    static void ExportHeld(UDVSSensor* Dvs) { Dvs->ExportFlushedBatches(/*bAtSessionEnd*/ false); Dvs->GetFramePipelineForTest().FlushFrameWorker(); }

    /** Drop the generator, as TeardownSensor does (the sensor was never initialized here). */
    static void RemoveGenerator(UDVSSensor* Dvs) { Dvs->Generator.Reset(); }

    /** The real CPU generator, installed with the sensor's config, its target in the format its Async readback
     *  reads (RGBA32f). */
    static FDVSEventGenerator_CPU* InstallCpuGenerator(UDVSSensor* Dvs, int64 PreviousRenderNs)
    {
        FDVSEventGenerator_CPU* Gen = new FDVSEventGenerator_CPU();
        Gen->Initialize(Dvs->ImageWidth, Dvs->ImageHeight, Dvs->Config);
        Install(Dvs, Gen, PreviousRenderNs);
        Dvs->RenderTarget->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA32f;
        return Gen;
    }
    /** Frame's capture as the sensor runs it when the generator takes the frame into its queue and its readback
     *  never comes back in time (no readback lands under -nullrhi): both copies recorded, the frame queued, the
     *  window start moved to its render. */
    static void CaptureFrameInFlight(UDVSSensor* Dvs, FDVSEventGenerator_CPU& Gen, const FSensorTimingInfo& Timing,
        int64 WindowStartNs)
    {
        Dvs->Pipeline.GetRendezvous().BeginTick();
        Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);
        Dvs->RecordDvsFrameSettings(Timing);
        FDVSEventGenerator_CPU::FQueuedFrame Q;
        Q.FrameNumber = Timing.FrameNumber;
        Q.CaptureStartNs = WindowStartNs;
        Q.CaptureEndNs = Timing.CaptureEndNs;
        Q.Config = Dvs->Config;
        Gen.QueuedFrames.Add(Q);
        Gen.bIsFirstFrame = false;
        Dvs->PreviousRenderNs = Timing.CaptureEndNs;
        Dvs->LastSubmittedFrameNumber = Timing.FrameNumber;
    }
    /** A new session's account, as the sensor starts one. */
    static void ResetSessionStats(UDVSSensor* Dvs) { Dvs->ResetRendezvousSession(); }
    /** Gen's next submitted frame is not its first (the first takes the reference: no empty window). */
    static void PastFirstFrame(FDVSEventGenerator_CPU& Gen) { Gen.bIsFirstFrame = false; }
    /** Queue Frame in Gen as ProcessFrame queues an asynchronous one, its readback never enqueued (none lands under
     *  -nullrhi): it stays queued, not computed. */
    static void QueueFrameInFlight(FDVSEventGenerator_CPU& Gen, int64 Frame, int64 StartNs, int64 EndNs)
    {
        FDVSEventGenerator_CPU::FQueuedFrame Q;
        Q.FrameNumber = Frame;
        Q.CaptureStartNs = StartNs;
        Q.CaptureEndNs = EndNs;
        Q.Config = Gen.Config;
        Gen.QueuedFrames.Add(Q);
    }
    /** How many frames the CPU generator holds queued (read back, not yet computed). */
    static int32 CpuQueued(const FDVSEventGenerator_CPU& Gen) { return Gen.QueuedFrames.Num(); }
    static int32 CpuQueueLimit() { return FDVSEventGenerator_CPU::MaxQueuedFrames; }
    /** The `session_stats` key Key; -999 when absent. */
    static int64 SessionStat(UDVSSensor* Dvs, const TCHAR* Key)
    {
        double V = -999.0;
        return Dvs->SessionStatsToJson(/*bFinal*/ true)->TryGetNumberField(Key, V) ? static_cast<int64>(V) : -999;
    }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 W = 6;
    constexpr int32 H = 4;
    constexpr int64 RenderBeforeFrame0Ns = 900000000;   // 0.9 s: frame 0 (1.0 s) has a window, and events

    /**
     * Holds every submitted frame until FlushAllPending hands them all back, in frame order (as the GPU
     * generator's flush does after waiting for the GPU). A frame whose window is not empty carries two events: a
     * positive one at pixel (1, 1) and a negative one at (2, 3).
     */
    class FHoldingGenerator : public RealisticSensorsTests::FTestDvsGeneratorBase
    {
    public:
        TArray<FDVSEventBatch> Held;

        virtual bool ProcessFrame(UTextureRenderTarget2D*, int64 FrameNumber, int64 CaptureStartNs, int64 CaptureEndNs,
            const FTransform& CaptureTransform, bool) override
        {
            FDVSEventBatch& B = AddBatch(Held, FrameNumber, CaptureStartNs, CaptureEndNs, CaptureTransform, W, H);
            if (CaptureEndNs > CaptureStartNs)
            {
                B.Add(1, 1, CaptureStartNs + 1, DVSPolarity::Positive);
                B.Add(2, 3, CaptureStartNs + 2, DVSPolarity::Negative);
            }
            return true;
        }
        virtual bool PollResults(FDVSEventBatch&) override { return false; }
        virtual bool HasPendingResults() const override { return false; }
        virtual int32 GetPendingCount() const override { return Held.Num(); }
        virtual int64 GetOldestPendingFrame() const override { return OldestFrameOf(Held); }
        virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) override { OutBatches = MoveTemp(Held); Held.Reset(); }
        virtual void Reset() override { Held.Reset(); }
        virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::GPU; }
        virtual int32 GetTypicalLatencyFrames() const override { return 2; }
        virtual int32 GetMaxRequestsInFlight() const override { return 4; }
    };

    FString TestFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("DVSCaptureTimeSettings") / Leaf);
    }

    /** A Manual DVS listing Sinks and writing under Folder, with a holding generator installed: events CSV under
     *  "raw", the visualization under "viz", the source RGB under "rgb"; frame metadata on, config metadata off. */
    UDVSSensor* MakeDvs(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks, const FString& Folder)
    {
        IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true);
        UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Dvs->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = Sinks;
        Common.OutputPath = Folder;   // absolute: used as-is
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Dvs->ImageWidth = W;
        Dvs->ImageHeight = H;
        Dvs->bEnableVisualizationRT = false;
        Dvs->Config.bEnableDiagnosticLog = false;
        Dvs->Config.BackgroundColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
        Dvs->Config.PositiveColor = FLinearColor(1.0f, 0.0f, 0.0f, 1.0f);
        Dvs->Config.NegativeColor = FLinearColor(0.0f, 0.0f, 1.0f, 1.0f);
        Dvs->Outputs = {
            FDVSOutputConfig(true, TEXT("raw"), EDVSOutputType::EventsCSV),
            FDVSOutputConfig(true, TEXT("viz"), EDVSOutputType::Visualization),
            FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB),
        };
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        FRSDVSCaptureTimeTestAccess::Install(Dvs, new FHoldingGenerator(), RenderBeforeFrame0Ns);
        return Dvs;
    }

    /** Frame's capture as the driver hands it over (an instant), stamped with the camera of the moment. */
    FSensorTimingInfo Stamped(UDVSSensor* Dvs, int64 Frame)
    {
        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, INDEX_NONE);
        Timing.CameraIntrinsics = Dvs->DescribeCamera();
        return Timing;
    }

    TArray<FLinearColor> SourceHdr()
    {
        TArray<FLinearColor> Hdr;
        Hdr.Init(FLinearColor(0.2f, 0.4f, 0.6f, 1.0f), W * H);
        return Hdr;
    }

    /** The two-frame recipe every test runs: capture frame 0, Change, land frame 0's source RGB, capture frame 1
     *  (with the changed settings), land its source RGB, then the generator hands both batches back. */
    void RunTwoFrames(UDVSSensor* Dvs, TFunctionRef<void()> Change, bool bRecordFrame0BaseCopy = true)
    {
        const TArray<FLinearColor> Hdr = SourceHdr();
        const FSensorTimingInfo Capture0 = Stamped(Dvs, 0);
        FRSDVSCaptureTimeTestAccess::Capture(Dvs, Capture0, bRecordFrame0BaseCopy);
        Change();
        FRSDVSCaptureTimeTestAccess::LandSourceRgb(Dvs, Capture0, RenderBeforeFrame0Ns, Hdr);
        const FSensorTimingInfo Capture1 = Stamped(Dvs, 1);
        FRSDVSCaptureTimeTestAccess::Capture(Dvs, Capture1);
        FRSDVSCaptureTimeTestAccess::LandSourceRgb(Dvs, Capture1, Capture0.CaptureEndNs, Hdr);
        FRSDVSCaptureTimeTestAccess::ExportHeld(Dvs);
    }

    /** Frame's records in Sink, as "channel.ext" sorted and joined with ",". */
    FString ChannelsOf(const FRecordingSink& Sink, int64 Frame)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame() && R.FrameNumber == Frame)
            {
                Out.Add(R.Channel + TEXT(".") + R.Extension);
            }
        }
        Out.Sort();
        return FString::Join(Out, TEXT(","));
    }

    const FSensorOutputRecord* FindChannel(const FRecordingSink& Sink, int64 Frame, const FString& Channel)
    {
        return Sink.Records.FindByPredicate([Frame, &Channel](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == Channel;
        });
    }

    /** output_files of Frame's metadata record (channel MetaChannel), joined with ","; "<none>" without one. */
    FString OutputFilesOf(const FRecordingSink& Sink, int64 Frame, const FString& MetaChannel)
    {
        const FSensorOutputRecord* Meta = FindChannel(Sink, Frame, MetaChannel);
        TSharedPtr<FJsonObject> Root;
        const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
        if (!Meta || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Meta->Payload->GetText()), Root)
            || !Root.IsValid() || !Root->TryGetArrayField(TEXT("output_files"), Files))
        {
            return TEXT("<none>");
        }
        TArray<FString> Listed;
        for (const TSharedPtr<FJsonValue>& V : *Files) { Listed.Add(V->AsString()); }
        return FString::Join(Listed, TEXT(","));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSCaptureTimeOutputsTest,
    "RealisticSensors.DVS.CaptureTimeSettings.Outputs", TestFlags)

bool FRSDVSCaptureTimeOutputsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_capture_time_outputs"));
    const FString Folder = TestFolder(TEXT("Outputs"));
    // With the file sink too: the metadata's output_files names what the file sink took.
    UDVSSensor* Dvs = MakeDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, Folder);

    RunTwoFrames(Dvs, [Dvs]()
    {
        Dvs->Outputs[0].Subfolder = TEXT("raw_after");
        Dvs->Outputs[1].bEnabled = false;
        Dvs->Outputs[2].Subfolder = TEXT("rgb_after");
    });

    TestEqual(TEXT("frame 0: the source RGB, events, visualization and metadata of the Outputs it was captured with"),
        ChannelsOf(*Fake, 0), FString(TEXT("metadata.json,raw.csv,rgb.png,viz.png")));
    TestEqual(TEXT("frame 0's metadata lists the capture-time files: source RGB first, then the outputs in order"),
        OutputFilesOf(*Fake, 0, TEXT("metadata")), FString(TEXT("rgb/000000.png,raw/000000.csv,viz/000000.png")));
    TestEqual(TEXT("frame 1, captured after the change: the new folders, no visualization"),
        ChannelsOf(*Fake, 1), FString(TEXT("metadata.json,raw_after.csv,rgb_after.png")));
    TestEqual(TEXT("frame 1's metadata lists its own files"),
        OutputFilesOf(*Fake, 1, TEXT("metadata")), FString(TEXT("rgb_after/000001.png,raw_after/000001.csv")));

    TestTrue(TEXT("the export queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
    for (const TCHAR* Rel : { TEXT("rgb/000000.png"), TEXT("raw/000000.csv"), TEXT("viz/000000.png"), TEXT("metadata/000000.json"),
                              TEXT("rgb_after/000001.png"), TEXT("raw_after/000001.csv"), TEXT("metadata/000001.json") })
    {
        TestTrue(FString::Printf(TEXT("%s is on disk"), Rel), IFileManager::Get().FileSize(*(Dvs->GetExportBasePath() / Rel)) > 0);
    }
    TestFalse(TEXT("no frame-0 file under a folder set after its capture"),
        IFileManager::Get().FileExists(*(Dvs->GetExportBasePath() / TEXT("raw_after/000000.csv"))));

    FRSDVSCaptureTimeTestAccess::RemoveGenerator(Dvs);
    IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSCaptureTimeConfigAndMetadataTest,
    "RealisticSensors.DVS.CaptureTimeSettings.ConfigAndMetadata", TestFlags)

bool FRSDVSCaptureTimeConfigAndMetadataTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_capture_time_config"));
    const FString Folder = TestFolder(TEXT("ConfigAndMetadata"));
    UDVSSensor* Dvs = MakeDvs(Fx, { Fake.Name }, Folder);
    Dvs->GetCommonSettings().MetadataSubfolder = TEXT("meta_at_capture");

    RunTwoFrames(Dvs, [Dvs]()
    {
        Dvs->Config.BackgroundColor = FLinearColor(0.0f, 1.0f, 0.0f, 1.0f);
        Dvs->GetCommonSettings().bExportFrameMetadata = false;
        Dvs->GetCommonSettings().MetadataSubfolder = TEXT("meta_after");
    });

    const FColor Black(0, 0, 0, 255), Green(0, 255, 0, 255), Red(255, 0, 0, 255);
    if (const FSensorOutputRecord* Viz0 = FindChannel(*Fake, 0, TEXT("viz")); TestNotNull(TEXT("frame 0's visualization"), Viz0))
    {
        const TArray<FColor>& Px = Viz0->Payload->GetLdr();
        TestTrue(TEXT("frame 0: the capture-time background (black) where no event fell, its positive event red"),
            Px.Num() == W * H && Px[0] == Black && Px[1 * W + 1] == Red);
    }
    TestNotNull(TEXT("frame 0 writes its metadata (on at its capture) under the capture-time folder"),
        FindChannel(*Fake, 0, TEXT("meta_at_capture")));
    TestNull(TEXT("...and none under the folder set after"), FindChannel(*Fake, 0, TEXT("meta_after")));

    if (const FSensorOutputRecord* Viz1 = FindChannel(*Fake, 1, TEXT("viz")); TestNotNull(TEXT("frame 1's visualization"), Viz1))
    {
        const TArray<FColor>& Px = Viz1->Payload->GetLdr();
        TestTrue(TEXT("frame 1, captured after the change: a green background"), Px.Num() == W * H && Px[0] == Green);
    }
    TestEqual(TEXT("frame 1, captured with metadata off, writes none"), ChannelsOf(*Fake, 1),
        FString(TEXT("raw.csv,rgb.png,viz.png")));

    FSensorExportUtils::FlushPendingExports(10.0f);
    FRSDVSCaptureTimeTestAccess::RemoveGenerator(Dvs);
    IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSCaptureTimeSinksAndPathTest,
    "RealisticSensors.DVS.CaptureTimeSettings.SinksAndPath", TestFlags)

bool FRSDVSCaptureTimeSinksAndPathTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> A(TEXT("rs_test_dvs_capture_time_a"));
    TScopedSink<FRecordingSink> B(TEXT("rs_test_dvs_capture_time_b"));
    UDVSSensor* Dvs = MakeDvs(Fx, { A.Name }, TestFolder(TEXT("P1")));
    const FString P1 = Dvs->GetExportBasePath();
    FString P2;

    RunTwoFrames(Dvs, [Dvs, &B, &P2]()
    {
        Dvs->GetCommonSettings().Sinks = { B.Name };
        Dvs->GetCommonSettings().OutputPath = TestFolder(TEXT("P2"));   // a direct write: nothing in flight is dropped
        P2 = Dvs->GetExportBasePath();
    });
    TestNotEqual(TEXT("precondition: the two folders differ"), P1, P2);

    const FString Frame0All = TEXT("metadata.json,raw.csv,rgb.png,viz.png");
    TestEqual(TEXT("every record of frame 0 goes to the list it was captured under"), ChannelsOf(*A, 0), Frame0All);
    TestEqual(TEXT("...and none to the list set after its capture"), ChannelsOf(*B, 0), FString());
    TestEqual(TEXT("frame 1, captured after the change, goes to the new list"), ChannelsOf(*B, 1), Frame0All);
    TestEqual(TEXT("...and none to the old one"), ChannelsOf(*A, 1), FString());
    for (const FSensorOutputRecord& R : A->Records)
    {
        TestEqual(FString::Printf(TEXT("[A] %s of frame %lld is stamped with the folder at its capture"), *R.Channel, R.FrameNumber),
            R.ExportBasePath, P1);
    }
    for (const FSensorOutputRecord& R : B->Records)
    {
        TestEqual(FString::Printf(TEXT("[B] %s of frame %lld is stamped with the new folder"), *R.Channel, R.FrameNumber),
            R.ExportBasePath, P2);
    }

    FSensorExportUtils::FlushPendingExports(10.0f);
    FRSDVSCaptureTimeTestAccess::RemoveGenerator(Dvs);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSCaptureTimeNoCopyRefusedTest,
    "RealisticSensors.DVS.CaptureTimeSettings.NoCopyRefused", TestFlags)

bool FRSDVSCaptureTimeNoCopyRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_capture_time_refused"));
    UDVSSensor* Dvs = MakeDvs(Fx, { Fake.Name }, TestFolder(TEXT("NoCopy")));
    // Frame 0 is captured with no base copy. Its source RGB does not land (a frame with no copy has no settings to
    // emit it with either): only its batch comes back.
    const FSensorTimingInfo Capture0 = Stamped(Dvs, 0);
    AddExpectedError(FString::Printf(TEXT("%s: frame 0 has no capture-time settings; not exported"), *Dvs->GetSensorName()),
        EAutomationExpectedErrorFlags::Contains, 1);
    FRSDVSCaptureTimeTestAccess::Capture(Dvs, Capture0, /*bRecordBaseCopy*/ false);
    const FSensorTimingInfo Capture1 = Stamped(Dvs, 1);
    FRSDVSCaptureTimeTestAccess::Capture(Dvs, Capture1);
    FRSDVSCaptureTimeTestAccess::LandSourceRgb(Dvs, Capture1, Capture0.CaptureEndNs, SourceHdr());
    FRSDVSCaptureTimeTestAccess::ExportHeld(Dvs);

    TestEqual(TEXT("no record of frame 0, which has no capture-time settings"), ChannelsOf(*Fake, 0), FString());
    TestEqual(TEXT("frame 1, captured with its copy, exports as usual"), ChannelsOf(*Fake, 1),
        FString(TEXT("metadata.json,raw.csv,rgb.png,viz.png")));
    // The refused frame is lost, not exported: session_stats count only frame 1, and frame 0 is unaccounted.
    TestEqual(TEXT("session_stats: two captured"), FRSDVSCaptureTimeTestAccess::SessionStat(Dvs, TEXT("frames_captured")), int64(2));
    TestEqual(TEXT("session_stats: only frame 1 exported"), FRSDVSCaptureTimeTestAccess::SessionStat(Dvs, TEXT("frames_exported")), int64(1));
    TestEqual(TEXT("session_stats: the refused frame 0 is unaccounted"), FRSDVSCaptureTimeTestAccess::SessionStat(Dvs, TEXT("frames_unaccounted")), int64(1));

    FSensorExportUtils::FlushPendingExports(10.0f);
    FRSDVSCaptureTimeTestAccess::RemoveGenerator(Dvs);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSCpuEmptyWindowBurstTest,
    "RealisticSensors.DVS.CpuQueue.EmptyWindowBurstWaitsForRoom", TestFlags)

bool FRSDVSCpuEmptyWindowBurstTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_cpu_burst"));
    UDVSSensor* Dvs = MakeDvs(Fx, { Fake.Name }, TestFolder(TEXT("CpuBurst")));
    Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;
    Dvs->Config.ReadbackMode = EDVSReadbackMode::Async;
    // No SourceRGB output: nothing else bounds the frames in flight (a capture waits at 7 source RGB in flight).
    Dvs->Outputs = { FDVSOutputConfig(true, TEXT("viz"), EDVSOutputType::Visualization) };
    FDVSEventGenerator_CPU* Gen = FRSDVSCaptureTimeTestAccess::InstallCpuGenerator(Dvs, RenderBeforeFrame0Ns);
    FRSDVSCaptureTimeTestAccess::ResetSessionStats(Dvs);

    // Frame 100: taken into the generator's queue, its readback not landed.
    constexpr int64 First = 100;
    constexpr int32 Burst = 20;   // more than the stores' 16 entries
    const FSensorTimingInfo Capture0 = FSensorTimingInfo::AtCapture(First, 1.0, INDEX_NONE);
    Dvs->GetCommonSettings().MetadataSubfolder = FString::Printf(TEXT("meta_%lld"), First);
    FRSDVSCaptureTimeTestAccess::CaptureFrameInFlight(Dvs, *Gen, Capture0, RenderBeforeFrame0Ns);
    // It is given up once, by the capture that waits for room: nothing lands under -nullrhi.
    AddExpectedMessagePlain(FString::Printf(TEXT("frame %lld could not be read back"), First), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    // The burst: every capture at the same world instant (an empty window), each with folders of its own.
    int32 MostQueued = 0;
    for (int64 Frame = First + 1; Frame <= First + Burst; ++Frame)
    {
        Dvs->Outputs[0].Subfolder = FString::Printf(TEXT("viz_%lld"), Frame);
        Dvs->GetCommonSettings().MetadataSubfolder = FString::Printf(TEXT("meta_%lld"), Frame);
        FRSDVSCaptureTimeTestAccess::Capture(Dvs, FSensorTimingInfo::AtCapture(Frame, 1.0, INDEX_NONE));
        MostQueued = FMath::Max(MostQueued, FRSDVSCaptureTimeTestAccess::CpuQueued(*Gen));
    }
    FRSDVSCaptureTimeTestAccess::ExportHeld(Dvs);   // the drain: whatever is still held

    TestTrue(FString::Printf(TEXT("the generator never held more than its limit (%d; held at most %d)"),
        FRSDVSCaptureTimeTestAccess::CpuQueueLimit(), MostQueued), MostQueued <= FRSDVSCaptureTimeTestAccess::CpuQueueLimit());
    int32 WithOwnSettings = 0;
    for (int64 Frame = First + 1; Frame <= First + Burst; ++Frame)
    {
        const FString Want = FString::Printf(TEXT("meta_%lld.json,viz_%lld.png"), Frame, Frame);
        const FString Got = ChannelsOf(*Fake, Frame);
        WithOwnSettings += Got == Want ? 1 : 0;
        TestEqual(FString::Printf(TEXT("frame %lld is exported with its own capture-time folders"), Frame), Got, Want);
    }
    TestEqual(TEXT("every frame of the burst exported, none refused"), WithOwnSettings, Burst);
    TestEqual(TEXT("frame 100, given up in the wait, has no record"), ChannelsOf(*Fake, First), FString());
    TestEqual(TEXT("...and is the generator's loss"),
        FRSDVSCaptureTimeTestAccess::SessionStat(Dvs, TEXT("generator_frames_dropped_incomplete")), (int64)1);

    FSensorExportUtils::FlushPendingExports(10.0f);
    FRSDVSCaptureTimeTestAccess::RemoveGenerator(Dvs);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSCpuPendingCountTest,
    "RealisticSensors.DVS.CpuQueue.PendingCountIncludesReadyBatches", TestFlags)

bool FRSDVSCpuPendingCountTest::RunTest(const FString& Parameters)
{
    // The frame left queued is given up by the generator's shutdown flush: nothing lands under -nullrhi.
    AddExpectedMessagePlain(TEXT("frame 3 could not be read back"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FDVSConfig Config;
    Config.ProcessingMode = EDVSProcessingMode::CPU;
    Config.ReadbackMode = EDVSReadbackMode::Async;
    FDVSEventGenerator_CPU Gen;
    if (!TestTrue(TEXT("precondition: the generator initialized"), Gen.Initialize(4, 2, Config))) { return false; }
    UTextureRenderTarget2D* Target = NewObject<UTextureRenderTarget2D>();   // the format its Async path reads; never read
    Target->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA32f;
    FRSDVSCaptureTimeTestAccess::PastFirstFrame(Gen);

    // Two empty windows with nothing queued ahead: computed in the call, their batches READY and not polled.
    Gen.ProcessFrame(Target, 1, 1000, 1000, FTransform::Identity, /*bBlockingReadback*/ false);
    Gen.ProcessFrame(Target, 2, 1000, 1000, FTransform::Identity, /*bBlockingReadback*/ false);
    TestEqual(TEXT("nothing queued"), FRSDVSCaptureTimeTestAccess::CpuQueued(Gen), 0);
    TestEqual(TEXT("two ready batches are pending"), Gen.GetPendingCount(), 2);

    // A frame whose readback has not landed, and an empty window behind it: both queued, neither computed.
    FRSDVSCaptureTimeTestAccess::QueueFrameInFlight(Gen, 3, 1000, 2000);
    Gen.ProcessFrame(Target, 4, 2000, 2000, FTransform::Identity, /*bBlockingReadback*/ false);
    TestEqual(TEXT("two queued"), FRSDVSCaptureTimeTestAccess::CpuQueued(Gen), 2);
    TestEqual(TEXT("pending: the two ready batches AND the two queued frames"), Gen.GetPendingCount(), 4);
    TestEqual(TEXT("the oldest pending is the oldest ready batch"), Gen.GetOldestPendingFrame(), int64(1));
    TestTrue(TEXT("its own limit counts the queued frames only: room"),
        Gen.HasRoomForFrame(Target, 2000, 3000, /*bBlockingReadback*/ false));

    // Polling the ready batches leaves the queued frames.
    FDVSEventBatch Batch;
    TestTrue(TEXT("frame 1's batch polled"), Gen.PollResults(Batch) && Batch.FrameNumber == 1);
    TestTrue(TEXT("frame 2's batch polled"), Gen.PollResults(Batch) && Batch.FrameNumber == 2);
    TestEqual(TEXT("then pending: the two queued frames"), Gen.GetPendingCount(), 2);
    Gen.Shutdown();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
