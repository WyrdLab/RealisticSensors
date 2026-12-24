// The DVS's per-pixel work runs on the camera base's frame worker (testbed perf 3d, step 6): per frame the game
// thread lands and polls the source RGB raw, runs the hold and order decisions, takes the frame's settings and hands
// each step to the worker (UDVSSensor::GatherSourceRgb, ExportBatch); a pool thread computes it (the widen,
// auto-exposure and tonemap; the event visualization, the batch's counts and records: ComputeSourceRgb,
// ComputeBatch); the game thread delivers it one capture later, or wherever the worker is flushed.
//
// PURPOSE
// The move must change nothing but WHEN a frame's records reach the sinks: the same records in the same order (each
// step's in the order the in-tick export emitted them), the same hold-until-RGB and give-up rules and counts, each
// frame with the settings of its capture, and the same pipeline_latency_frames.
//
//   DVS.OnWorker.DeliveredInOrder
//       Async readback, a generator with one capture of latency, the source RGB landed between captures. Nothing is
//       emitted at a step's gather or once it is computed; the next capture delivers, per frame, its source RGB, then
//       its batch's records in the order of its outputs (events, visualization), then its metadata, and frame N
//       wholly before frame N+1. The source RGB is the reference tonemap of the landed pixels, the visualization the
//       reference paint with the frame's palette, the event file the reference CSV, and the metadata's dvs_stats and
//       output_files are the frame's (its source RGB's files first). The live view gets the visualization's payload
//       (no copy). A frame whose raster is not the visualization buffer's is not painted: it emits and shows the last
//       painted one, as the one buffer the sensor repainted did.
//   DVS.OnWorker.HeldForSourceRgb
//       A batch handed back while its source RGB is in flight is held (nothing of it is submitted); when the source
//       RGB lands, both are submitted, source RGB first, and the frame's metadata lists the source RGB. At the session
//       end the drain lands every source RGB in flight before it exports the batches, so a later frame's source RGB
//       comes out before an earlier frame's batch, as the in-tick drain emitted them.
//   DVS.OnWorker.FileNamesKeptWhileBatchComputes
//       A frame's source RGB delivered while its batch is still computing (held): the capture in between forgets
//       nothing of it, and the batch's metadata, delivered later, still lists the source RGB's files.
//   DVS.OnWorker.FileNamesKeptThroughCapWaits
//       Six frames held for their source RGB with no capture's delivery between them (the frame worker fills up), then
//       the session end: the drain hands every source RGB and then every batch over, and the worker's cap waits
//       deliver steps inside that gather. Every frame's metadata still lists its source RGB (a delivery inside a
//       gather forgot a frame whose batch was in hand: frames 2-5 of the GPU output-pin run, 2026-11-14).
//   DVS.OnWorker.TableClosesAfterHandedOverFrames
//       A session end with frame 0's steps in the worker and frame 1 in the generator: the diagnostic table's closing
//       record comes after frame 0's records and before the drained frame 1's, as the in-tick export emitted them.
//   DVS.OnWorker.FileNamesKeptThroughSourceRgbCapWait
//       A source RGB handed over OUTSIDE a batch gather (LandSourceRgb) finds the worker full: its cap wait delivers
//       earlier frames' batches, which forget what is no longer held, while two later frames have their source RGB
//       delivered and their batches still in the generator. Every frame's metadata still lists its source RGB.
//   DVS.OnWorker.FlushPendingEventsDeliversThenDiscards
//       FlushPendingEvents with a frame's steps in the worker, a batch held for its source RGB and a frame in the
//       generator: the worker's frame is delivered whole first (its metadata lists its source RGB), then the held
//       batch and the generator's frame are discarded, counted in generator_frames_dropped_incomplete.
//   DVS.OnWorker.TeardownListsSourceRgb
//       A shutdown with the last frames' steps in the worker: their metadata, written at the teardown, lists their
//       source RGB.
//   DVS.OnWorker.SourceRgbNeverLands
//       A source RGB that never lands is given up (missed: a later frame's landed) once, the frame's batch is still
//       delivered without it, marked dvs_stats.source_rgb_lost, and session_stats channels.source_rgb counts it once.
//   DVS.OnWorker.SynchronousDeliversInside
//       A synchronous capture's frame, and every earlier one in flight, are emitted before PerformCapture returns.
//   DVS.OnWorker.FlushPointsDeliverFirst
//       A step computed and not yet delivered is delivered first by each flush point: a path change (stamped with the
//       folder it was captured under), SetFrameCounter (its own number), a session start, the session end (before
//       its session-end sensor_config.json), FlushPendingEvents, and teardown.
//   DVS.OnWorker.SettingsAfterSubmit
//       Frame 0's batch held mid-compute; then the outputs, the palette, the metadata folder and the sink list change.
//       Frame 0 is delivered with those of its capture; the frame captured after the change with the new ones.
//   DVS.OnWorker.AutoExposurePerFrame
//       A 256x128 raster (two of RS::ForEachPixelParallel's chunks), three frames of very different brightness: each
//       frame's source RGB equals a serial reference tonemap of its own pixels, in order (auto-exposure carries
//       nothing from frame to frame; the computing must not either).
//   DVS.OnWorker.DestroyedMidCompute
//       The sensor destroyed while a step is mid-compute: no crash, nothing emitted.
//   DVS.OnWorker.LatencyAsBefore
//       A scripted session (a generator with two captures of latency, asynchronous captures, a synchronous one, the
//       session end): every frame's pipeline_latency_frames is what the in-tick export wrote, measured when the
//       generator hands the batch over, not at the delivery a capture later.
//   DVS.OnWorker.VisualizationUnderPoisonedRecycler
//       The batch step's event visualization (UDVSSensor::ComputeBatch) painted at 512x512 with the recycler holding
//       arrays of its size filled with the poison byte (rs.Debug.PoisonRecycledArrays): every pixel is the background
//       or its event's colour, as a plain paint of the same events gives, and a recycled array was taken.
//
// WHAT IS DRIVEN
// The real PerformCapture, ProcessCapturedData, LandSourceRgb with the sensor's real source RGB readback queue, the
// frame worker and the delivery. The seams are UTestWorkerDvsSensor's (TestWorkerDvsSensor.h): no render
// (CapturePasses), a source RGB queued without a texture and landed by the test (under -nullrhi nothing lands), a
// fake generator, a gate on one step's computing. A test waits for the worker by polling it
// (FRSFrameWorkerTestAccess::WaitUntilAllFinished), never by sleeping. Every sink is a recording fake, beside the
// file sink where a test reads output_files.
//
// MUTATIONS THESE MUST FAIL (each checked red, then restored, 2026-11-14): the batch's records in reverse output
// order (DeliveredInOrder, HeldForSourceRgb, SettingsAfterSubmit, SourceRgbNeverLands); auto-exposure carried from
// the frame before (AutoExposurePerFrame, DeliveredInOrder); a frame not painted emitting no visualization instead of
// the last painted one (DeliveredInOrder); a batch not held for its source RGB (HeldForSourceRgb, SourceRgbNeverLands,
// AutoExposurePerFrame, DestroyedMidCompute); a batch in the worker not counted when frames are forgotten
// (FileNamesKeptWhileBatchComputes); a delivery inside a gather forgetting (FileNamesKeptThroughCapWaits);
// FlushPendingEvents not delivering the worker first (FlushPointsDeliverFirst); the
// synchronous capture's flush removed (SynchronousDeliversInside); latency measured at the delivery (LatencyAsBefore).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.OnWorker;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestWorkerDvsSensor.h"
#include "../TestRecycledArrays.h"
#include "Core/PixelProcessingUtils.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Math/RandomStream.h"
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
    using RealisticSensorsTests::FWorkerDvsGenerator;

    constexpr int32 W = 16;
    constexpr int32 H = 8;
    /** Bounds only a broken run: a correct worker finishes these frames in milliseconds. */
    constexpr double SafetySeconds = 10.0;

    FString DvsWorkerFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("DVSOnWorker") / Leaf);
    }

    FSensorTimingInfo DvsTiming(int64 Frame, bool bSynchronous = false)
    {
        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.25 * static_cast<double>(Frame), INDEX_NONE);
        Timing.bSynchronous = bSynchronous;
        return Timing;
    }

    /** An initialized Manual DVS listing Sinks under Folder, with the CPU generator replaced by a fake of Latency:
     *  outputs raw (event CSV), viz (visualization PNG), rgb (source RGB PNG), in that order, Async readback, frame
     *  metadata under "metadata", no config unless bConfig, the live view only when bLiveView. */
    UTestWorkerDvsSensor* MakeWorkerDvs(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks,
        const FString& Folder, int32 Latency, bool bLiveView = false, FIntPoint Raster = FIntPoint(W, H), bool bConfig = false)
    {
        IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true);
        UTestWorkerDvsSensor* Dvs = NewObject<UTestWorkerDvsSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Dvs->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = Sinks;
        Common.OutputPath = Folder;
        Common.bExportConfigMetadata = bConfig;
        Common.bExportFrameMetadata = true;
        Common.MetadataSubfolder = TEXT("metadata");
        Dvs->ImageWidth = Raster.X;
        Dvs->ImageHeight = Raster.Y;
        Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;
        Dvs->Config.ReadbackMode = EDVSReadbackMode::Async;
        Dvs->Config.bEnableDiagnosticLog = false;
        Dvs->Config.BackgroundColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
        Dvs->Config.PositiveColor = FLinearColor(1.0f, 0.0f, 0.0f, 1.0f);
        Dvs->Config.NegativeColor = FLinearColor(0.0f, 0.0f, 1.0f, 1.0f);
        Dvs->Outputs.Reset();
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("raw"), EDVSOutputType::EventsCSV));
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("viz"), EDVSOutputType::Visualization));
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB));
        Dvs->bEnableVisualizationRT = bLiveView;
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        static_cast<ISensorInterface*>(Dvs)->InitializeSensor();
        Dvs->InstallGenerator(new FWorkerDvsGenerator(Latency, Raster.X, Raster.Y));
        return Dvs;
    }

    bool WaitComputed(const UCameraSensorBase* Sensor)
    {
        const FSensorFrameWorker* Worker = Sensor->GetFramePipelineForTest().GetFrameWorkerForTest();
        return Worker && FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Worker, SafetySeconds);
    }

    /** Frame's source RGB: a pattern of its own, brightness Scale. */
    TArray<FLinearColor> RgbPixels(int64 Frame, int32 Num, float Scale = 1.0f)
    {
        TArray<FLinearColor> Out;
        Out.SetNumUninitialized(Num);
        for (int32 i = 0; i < Num; ++i)
        {
            Out[i] = FLinearColor(Scale * (0.05f + 0.01f * static_cast<float>((i + Frame) % 37)),
                Scale * (0.2f + 0.003f * static_cast<float>((i * 7 + Frame) % 101)), Scale * 0.5f, 1.0f);
        }
        return Out;
    }

    /** FPixelProcessingUtils::ComputeAutoExposure and ExtractRGBFromHDR written out serially (as
     *  DVSSourceRgbToneMapTests' reference: RS 36e2091a's, before the loops ran in chunks). */
    TArray<FColor> ReferenceToneMap(const TArray<FLinearColor>& Hdr)
    {
        constexpr float Epsilon = 0.0001f;
        double SumLog = 0.0;
        int32 Valid = 0;
        for (const FLinearColor& LC : Hdr)
        {
            const float L = 0.2126f * LC.R + 0.7152f * LC.G + 0.0722f * LC.B;
            if (L > Epsilon) { SumLog += FMath::Loge(L); ++Valid; }
        }
        float Exposure = 1.0f;
        if (Valid > 0)
        {
            const float Mean = FMath::Exp(static_cast<float>(SumLog / Valid));
            Exposure = FMath::Clamp(0.18f / (Mean * (1.0f - 0.18f)), 0.001f, 100.0f);
        }
        TArray<FColor> Out;
        Out.SetNumUninitialized(Hdr.Num());
        for (int32 i = 0; i < Hdr.Num(); ++i)
        {
            float R = Hdr[i].R * Exposure, G = Hdr[i].G * Exposure, B = Hdr[i].B * Exposure;
            R = FMath::Pow(R / (1.0f + R), 1.0f / 2.2f);
            G = FMath::Pow(G / (1.0f + G), 1.0f / 2.2f);
            B = FMath::Pow(B / (1.0f + B), 1.0f / 2.2f);
            Out[i] = FColor(static_cast<uint8>(FMath::Clamp(R * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8>(FMath::Clamp(G * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8>(FMath::Clamp(B * 255.0f, 0.0f, 255.0f)), 255);
        }
        return Out;
    }

    /** The visualization the old in-tick paint gave FWorkerDvsGenerator's frame (a non-empty window): background,
     *  the positive event, the negative event. */
    TArray<FColor> ReferenceViz(int64 Frame, int32 Width, int32 Height, FColor Bg, FColor Pos, FColor Neg)
    {
        TArray<FColor> Out;
        Out.Init(Bg, Width * Height);
        Out[1 * Width + static_cast<int32>(Frame % Width)] = Pos;
        Out[static_cast<int32>(Frame % Height) * Width + 2] = Neg;
        return Out;
    }

    const FSensorOutputRecord* FindRecord(const FRecordingSink& Sink, const TCHAR* Channel, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Channel, Frame](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == Channel;
        });
    }

    /** The frame numbers of Sink's frame records, in arrival order, as "0,0,1". */
    FString FrameSequence(const FRecordingSink& Sink)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame()) { Out.Add(LexToString(R.FrameNumber)); }
        }
        return FString::Join(Out, TEXT(","));
    }

    /** Frame's records in Sink, in arrival order, by channel, as "rgb,raw,viz,metadata". */
    FString RecordOrder(const FRecordingSink& Sink, int64 Frame)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame() && R.FrameNumber == Frame) { Out.Add(R.Channel); }
        }
        return FString::Join(Out, TEXT(","));
    }

    int32 CountFrame(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records) { N += (R.HasFrame() && R.FrameNumber == Frame) ? 1 : 0; }
        return N;
    }

    TSharedPtr<FJsonObject> MetadataOf(const FRecordingSink& Sink, int64 Frame)
    {
        const FSensorOutputRecord* Meta = FindRecord(Sink, TEXT("metadata"), Frame);
        TSharedPtr<FJsonObject> Root;
        if (Meta && Meta->GetKind() == ESensorRecordKind::Text)
        {
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Meta->Payload->GetText()), Root);
        }
        return Root;
    }

    /** Frame's metadata output_files, joined; "<none>" when there is no metadata. */
    FString OutputFilesOf(const FRecordingSink& Sink, int64 Frame)
    {
        const TSharedPtr<FJsonObject> Root = MetadataOf(Sink, Frame);
        const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
        if (!Root.IsValid() || !Root->TryGetArrayField(TEXT("output_files"), Files))
        {
            return TEXT("<none>");
        }
        TArray<FString> Out;
        for (const TSharedPtr<FJsonValue>& V : *Files) { Out.Add(V->AsString()); }
        return FString::Join(Out, TEXT(","));
    }

    /** dvs_stats.<Key> of Frame's metadata (a bool as 1 or 0); -999 when absent. */
    double DvsStat(const FRecordingSink& Sink, int64 Frame, const TCHAR* Key)
    {
        const TSharedPtr<FJsonObject> Root = MetadataOf(Sink, Frame);
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        if (!Root.IsValid() || !Root->TryGetObjectField(TEXT("dvs_stats"), Stats))
        {
            return -999.0;
        }
        const TSharedPtr<FJsonValue> Value = (*Stats)->TryGetField(Key);
        if (!Value.IsValid())
        {
            return -999.0;
        }
        return Value->Type == EJson::Boolean ? (Value->AsBool() ? 1.0 : 0.0) : Value->AsNumber();
    }

    bool SamePixels(const FSensorOutputRecord* Record, const TArray<FColor>& Want)
    {
        return Record && Record->GetKind() == ESensorRecordKind::LdrImage && Record->Payload->GetLdr() == Want;
    }

    FString CsvOf(int64 Frame, const FSensorTimingInfo& Window)
    {
        return FString::Printf(TEXT("x,y,t,p\n%lld,1,%lld,1\n2,%lld,%lld,0\n"), Frame % W, Window.CaptureStartNs + 1,
            Frame % H, Window.CaptureStartNs + 2);
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerOrderTest,
    "RealisticSensors.DVS.OnWorker.DeliveredInOrder", TestFlags)

bool FRSDVSOnWorkerOrderTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("discarded 1 frame(s) whose events were not exported"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);   // the shutdown at the end: frame 4 is still in the generator
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_order"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("Order")),
        /*Latency*/ 1, /*bLiveView*/ true);
    if (!TestTrue(TEXT("precondition: initialized, with a live view target"), Dvs->IsInitialized() && Dvs->IsVisualizationEnabled()))
    {
        return false;
    }
    Fake->Records.Reset();
    const FColor Bg(0, 0, 0, 255), Pos(255, 0, 0, 255), Neg(0, 0, 255, 255);

    Dvs->PerformCapture(DvsTiming(0));
    TestTrue(TEXT("frame 0's source RGB was queued, not read"), Dvs->QueuedRgb.Contains(0));
    TestTrue(TEXT("its source RGB lands"), Dvs->LandRgb(0, RgbPixels(0, W * H)));
    Dvs->PerformCapture(DvsTiming(1));   // lands frame 0's source RGB, takes frame 0's batch: both gathered
    TestEqual(TEXT("frame 0's steps were handed over, source RGB first"), FString::Join(Dvs->Submitted, TEXT(",")),
        FString(TEXT("rgb 0,batch 0")));
    TestEqual(TEXT("nothing is emitted at a step's gather"), Fake->Records.Num(), 0);
    if (!TestTrue(TEXT("frame 0's steps finished computing"), WaitComputed(Dvs))) { return false; }
    TestEqual(TEXT("finished steps wait for the next capture"), Fake->Records.Num(), 0);

    for (int64 Frame = 1; Frame < 3; ++Frame)
    {
        TestTrue(FString::Printf(TEXT("frame %lld's source RGB lands"), Frame), Dvs->LandRgb(Frame, RgbPixels(Frame, W * H)));
        TestTrue(TEXT("computed"), WaitComputed(Dvs));
        Dvs->PerformCapture(DvsTiming(Frame + 1));   // delivers what earlier captures gathered, gathers this frame's
    }
    Dvs->GetFramePipelineForTest().FlushFrameWorker();

    // Frame 0's window is empty ([this render, this render]): no events, so no event file.
    TestEqual(TEXT("frames 0, 1, 2 delivered in order, each wholly before the next"), FrameSequence(*Fake),
        FString(TEXT("0,0,0,1,1,1,1,2,2,2,2")));
    for (int64 Frame = 0; Frame < 3; ++Frame)
    {
        const FString F = FString::Printf(TEXT("frame %lld"), Frame);
        TestEqual(FString::Printf(TEXT("%s: its source RGB, then its batch's records in output order, then its metadata"), *F),
            RecordOrder(*Fake, Frame), FString(Frame == 0 ? TEXT("rgb,viz,metadata") : TEXT("rgb,raw,viz,metadata")));
        TestTrue(FString::Printf(TEXT("%s: the source RGB is the reference tonemap of the landed pixels"), *F),
            SamePixels(FindRecord(*Fake, TEXT("rgb"), Frame), ReferenceToneMap(RgbPixels(Frame, W * H))));
        FSensorTimingInfo Window = DvsTiming(Frame);
        Window.CaptureStartNs = Frame == 0 ? Window.CaptureEndNs : DvsTiming(Frame - 1).CaptureEndNs;
        if (Frame > 0)
        {
            TestTrue(FString::Printf(TEXT("%s: the visualization is the reference paint"), *F),
                SamePixels(FindRecord(*Fake, TEXT("viz"), Frame), ReferenceViz(Frame, W, H, Bg, Pos, Neg)));
            const FSensorOutputRecord* Csv = FindRecord(*Fake, TEXT("raw"), Frame);
            TestTrue(FString::Printf(TEXT("%s: the event file is the reference CSV"), *F),
                Csv && Csv->Payload->IsDeferred() && Csv->Payload->GetText() == CsvOf(Frame, Window));
            TestEqual(FString::Printf(TEXT("%s: dvs_stats.event_count"), *F), DvsStat(*Fake, Frame, TEXT("event_count")), 2.0);
            TestEqual(FString::Printf(TEXT("%s: dvs_stats.positive_events"), *F), DvsStat(*Fake, Frame, TEXT("positive_events")), 1.0);
            TestEqual(FString::Printf(TEXT("%s: dvs_stats.negative_events"), *F), DvsStat(*Fake, Frame, TEXT("negative_events")), 1.0);
            TestEqual(FString::Printf(TEXT("%s: dvs_stats.positive_ratio"), *F), DvsStat(*Fake, Frame, TEXT("positive_ratio")), 0.5);
        }
        else
        {
            TArray<FColor> Background;
            Background.Init(Bg, W * H);
            TestTrue(TEXT("frame 0 (an empty window, no events): the visualization is the background"),
                SamePixels(FindRecord(*Fake, TEXT("viz"), 0), Background));
            TestEqual(TEXT("frame 0: dvs_stats.positive_ratio of an empty batch"), DvsStat(*Fake, 0, TEXT("positive_ratio")), 0.5);
        }
        TestEqual(FString::Printf(TEXT("%s: dvs_stats.pipeline_latency_frames"), *F), DvsStat(*Fake, Frame, TEXT("pipeline_latency_frames")), 1.0);
        TestEqual(FString::Printf(TEXT("%s: output_files, its source RGB's first"), *F), OutputFilesOf(*Fake, Frame), Frame == 0
            ? FString(TEXT("rgb/000000.png,viz/000000.png"))
            : FString::Printf(TEXT("rgb/%06lld.png,raw/%06lld.csv,viz/%06lld.png"), Frame, Frame, Frame));
    }
    if (TestEqual(TEXT("the live view was uploaded once per frame"), Dvs->Uploaded.Num(), 3))
    {
        for (int64 Frame = 0; Frame < 3; ++Frame)
        {
            const FSensorOutputRecord* Viz = FindRecord(*Fake, TEXT("viz"), Frame);
            TestTrue(FString::Printf(TEXT("frame %lld's live view is its visualization's payload (no copy)"), Frame),
                Viz && Viz->Payload.Get() == &Dvs->Uploaded[static_cast<int32>(Frame)].Get());
        }
    }

    // A frame whose raster is not the visualization buffer's is not painted: it emits, and shows, the last painted one.
    Dvs->SetVisualizationBufferNum(W * H + 1);
    TestTrue(TEXT("frame 3's source RGB lands"), Dvs->LandRgb(3, RgbPixels(3, W * H)));
    Dvs->PerformCapture(DvsTiming(4));
    Dvs->GetFramePipelineForTest().FlushFrameWorker();
    const FSensorOutputRecord* Viz2 = FindRecord(*Fake, TEXT("viz"), 2);
    const FSensorOutputRecord* Viz3 = FindRecord(*Fake, TEXT("viz"), 3);
    TestTrue(TEXT("frame 3, not painted, emits frame 2's painting"), Viz2 && Viz3 && Viz3->Payload.Get() == Viz2->Payload.Get());
    TestTrue(TEXT("...and its live view shows it"), Dvs->Uploaded.Num() == 4 && Viz2 && &Dvs->Uploaded[3].Get() == Viz2->Payload.Get());

    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerHeldTest,
    "RealisticSensors.DVS.OnWorker.HeldForSourceRgb", TestFlags)

bool FRSDVSOnWorkerHeldTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_held"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("Held")), /*Latency*/ 1);
    Fake->Records.Reset();

    Dvs->PerformCapture(DvsTiming(0));
    Dvs->PerformCapture(DvsTiming(1));   // frame 0's batch comes back; its source RGB has not landed
    TestEqual(TEXT("frame 0's batch is held for its source RGB"), Dvs->NumHeldBatches(), 1);
    TestEqual(TEXT("...and nothing of it was handed to the worker"), Dvs->Submitted.Num(), 0);
    Dvs->GetFramePipelineForTest().FlushFrameWorker();
    TestEqual(TEXT("...so nothing of it is emitted"), CountFrame(*Fake, 0), 0);

    TestTrue(TEXT("frame 0's source RGB lands"), Dvs->LandRgb(0, RgbPixels(0, W * H)));
    Dvs->PerformCapture(DvsTiming(2));
    TestEqual(TEXT("then its source RGB and its held batch are handed over, in that order; frame 1's batch is held"),
        FString::Join(Dvs->Submitted, TEXT(",")), FString(TEXT("rgb 0,batch 0")));
    TestEqual(TEXT("frame 1's batch is held"), Dvs->NumHeldBatches(), 1);
    Dvs->GetFramePipelineForTest().FlushFrameWorker();
    TestEqual(TEXT("frame 0 (an empty window): source RGB, visualization, metadata"), RecordOrder(*Fake, 0), FString(TEXT("rgb,viz,metadata")));
    TestEqual(TEXT("frame 0's metadata lists its source RGB"), OutputFilesOf(*Fake, 0), FString(TEXT("rgb/000000.png,viz/000000.png")));
    TestEqual(TEXT("frame 1 waits"), CountFrame(*Fake, 1), 0);

    TestTrue(TEXT("frame 1's source RGB lands"), Dvs->LandRgb(1, RgbPixels(1, W * H)));
    TestTrue(TEXT("frame 2's source RGB lands"), Dvs->LandRgb(2, RgbPixels(2, W * H)));
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();   // the drain: lands, exports, delivers
    // NOTE: the drain lands every source RGB in flight first, then exports the batches (ExportFlushedBatches), so frame
    // 2's source RGB comes out before frame 1's batch: the order the in-tick drain emitted them in, kept.
    TestEqual(TEXT("frames 1 and 2 at the session end: both source RGB, then both batches, as the in-tick drain"),
        FrameSequence(*Fake), FString(TEXT("0,0,0,1,2,1,1,1,2,2,2")));
    TestEqual(TEXT("frame 1: source RGB, records, metadata"), RecordOrder(*Fake, 1), FString(TEXT("rgb,raw,viz,metadata")));
    TestEqual(TEXT("frame 1's metadata lists its source RGB"), OutputFilesOf(*Fake, 1), FString(TEXT("rgb/000001.png,raw/000001.csv,viz/000001.png")));
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerNamesKeptTest,
    "RealisticSensors.DVS.OnWorker.FileNamesKeptWhileBatchComputes", TestFlags)

bool FRSDVSOnWorkerNamesKeptTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_names"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("Names")), /*Latency*/ 1);
    const FRSFrameWorkerGateRef Release = Dvs->HoldRelease;
    ON_SCOPE_EXIT { Release->Open(); };
    Fake->Records.Reset();

    Dvs->HoldFrame = 0;
    Dvs->HoldKind = FDVSFrameStep::EKind::Batch;
    Dvs->PerformCapture(DvsTiming(0));
    Dvs->LandRgb(0, RgbPixels(0, W * H));
    Dvs->PerformCapture(DvsTiming(1));   // gathers frame 0's source RGB and batch; the batch is held mid-compute
    if (!TestTrue(TEXT("frame 0's batch is mid-compute (its source RGB, ahead of it, has finished)"), Dvs->HoldStarted->Wait(SafetySeconds)))
    {
        return false;
    }
    Dvs->LandRgb(1, RgbPixels(1, W * H));
    Dvs->PerformCapture(DvsTiming(2));   // delivers frame 0's source RGB only; the generator then holds nothing older than 2
    TestEqual(TEXT("frame 0's source RGB was delivered, its batch not"), RecordOrder(*Fake, 0), FString(TEXT("rgb")));
    Release->Open();
    Dvs->GetFramePipelineForTest().FlushFrameWorker();
    TestEqual(TEXT("frame 0's batch, delivered later, lists its source RGB"), OutputFilesOf(*Fake, 0),
        FString(TEXT("rgb/000000.png,viz/000000.png")));
    TestEqual(TEXT("...and frame 1's"), OutputFilesOf(*Fake, 1), FString(TEXT("rgb/000001.png,raw/000001.csv,viz/000001.png")));
    AddExpectedMessagePlain(TEXT("discarded 1 frame(s) whose events were not exported"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);   // the shutdown: frame 2 is still in the generator
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerCapWaitNamesTest,
    "RealisticSensors.DVS.OnWorker.FileNamesKeptThroughCapWaits", TestFlags)

bool FRSDVSOnWorkerCapWaitNamesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_capwait"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("CapWait")), /*Latency*/ 0);
    Dvs->bSettleBeforeSubmit = true;
    Fake->Records.Reset();

    constexpr int32 NumFrames = 6;
    for (int64 Frame = 0; Frame < NumFrames; ++Frame)
    {
        FSensorTimingInfo Timing = DvsTiming(Frame);
        Timing.CameraIntrinsics = Dvs->DescribeCamera();
        Dvs->CaptureWithoutDelivery(Timing);   // its batch comes back at once and is held: its source RGB is in flight
    }
    TestEqual(TEXT("precondition: every batch is held for its source RGB"), Dvs->NumHeldBatches(), NumFrames);
    for (int64 Frame = 0; Frame < NumFrames; ++Frame)
    {
        TestTrue(FString::Printf(TEXT("frame %lld's source RGB lands"), Frame), Dvs->LandRgb(Frame, RgbPixels(Frame, W * H)));
    }
    // The drain: six source RGB steps, then the six held batches; the worker holds 8, so from the third batch on each
    // hand-over waits, and the wait delivers every step ahead of it.
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();

    for (int64 Frame = 0; Frame < NumFrames; ++Frame)
    {
        TestEqual(FString::Printf(TEXT("frame %lld's metadata lists its source RGB first"), Frame), OutputFilesOf(*Fake, Frame),
            Frame == 0 ? FString(TEXT("rgb/000000.png,viz/000000.png"))
                       : FString::Printf(TEXT("rgb/%06lld.png,raw/%06lld.csv,viz/%06lld.png"), Frame, Frame, Frame));
    }
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerTableCloseTest,
    "RealisticSensors.DVS.OnWorker.TableClosesAfterHandedOverFrames", TestFlags)

bool FRSDVSOnWorkerTableCloseTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_table_close"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name }, DvsWorkerFolder(TEXT("TableClose")), /*Latency*/ 1);
    FRSDVSWorkerTestAccess::OpenDiagnosticTable(Dvs);   // as the first diagnostic row would
    Fake->Records.Reset();

    // Frame 0's two steps are handed to the worker (computed, not delivered); frame 1 is still in the generator.
    Dvs->PerformCapture(DvsTiming(0));
    Dvs->LandRgb(0, RgbPixels(0, W * H));
    Dvs->PerformCapture(DvsTiming(1));
    if (!TestTrue(TEXT("frame 0's steps finished computing"), WaitComputed(Dvs))) { return false; }
    TestEqual(TEXT("precondition: nothing delivered yet"), CountFrame(*Fake, 0), 0);
    Dvs->LandRgb(1, RgbPixels(1, W * H));

    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();

    // The order the in-tick export gave: frame 0 (handed over before the end) emitted, the table closed, then the
    // drained tail (frame 1).
    TArray<FString> Order;
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        if (R.Table == ESensorRowTable::DvsDiagnostic && R.bClosesTable) { Order.Add(TEXT("close")); }
        else if (R.HasFrame() && R.Channel == TEXT("metadata")) { Order.Add(FString::Printf(TEXT("frame %lld"), R.FrameNumber)); }
    }
    TestEqual(TEXT("the table closes after the frames handed over before the end, before the drained tail"),
        FString::Join(Order, TEXT(",")), FString(TEXT("frame 0,close,frame 1")));
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerRgbCapWaitNamesTest,
    "RealisticSensors.DVS.OnWorker.FileNamesKeptThroughSourceRgbCapWait", TestFlags)

bool FRSDVSOnWorkerRgbCapWaitNamesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_rgb_capwait"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("RgbCapWait")),
        /*Latency*/ 3);
    Dvs->bSettleBeforeSubmit = true;
    Fake->Records.Reset();

    // Each frame's source RGB lands right after its capture; its batch comes back three captures later. With no
    // capture's delivery between them, the worker fills: frames 0-4's source RGB and frames 0-2's batches.
    for (int64 Frame = 0; Frame < 6; ++Frame)
    {
        FSensorTimingInfo Timing = DvsTiming(Frame);
        Timing.CameraIntrinsics = Dvs->DescribeCamera();
        Dvs->CaptureWithoutDelivery(Timing);
        TestTrue(FString::Printf(TEXT("frame %lld's source RGB lands"), Frame), Dvs->LandRgb(Frame, RgbPixels(Frame, W * H)));
    }
    TestEqual(TEXT("precondition: the worker is full"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 8);
    TestEqual(TEXT("precondition: nothing delivered yet"), CountFrame(*Fake, 0), 0);

    // Frame 6's capture gathers frame 5's source RGB OUTSIDE a batch gather (LandSourceRgb): the worker is full, so
    // the hand-over delivers what is ahead of it, frame 0-2's batches among it, while frames 3 and 4 have their source
    // RGB delivered and their batches still in the generator.
    FSensorTimingInfo Timing6 = DvsTiming(6);
    Timing6.CameraIntrinsics = Dvs->DescribeCamera();
    Dvs->CaptureWithoutDelivery(Timing6);
    TestTrue(TEXT("the cap wait inside the source RGB's gather delivered frame 0"), CountFrame(*Fake, 0) > 0);
    TestEqual(TEXT("...and frame 4's source RGB"), RecordOrder(*Fake, 4), FString(TEXT("rgb")));

    Dvs->LandRgb(6, RgbPixels(6, W * H));
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
    for (int64 Frame = 0; Frame < 7; ++Frame)
    {
        TestEqual(FString::Printf(TEXT("frame %lld's metadata lists its source RGB first"), Frame), OutputFilesOf(*Fake, Frame),
            Frame == 0 ? FString(TEXT("rgb/000000.png,viz/000000.png"))
                       : FString::Printf(TEXT("rgb/%06lld.png,raw/%06lld.csv,viz/%06lld.png"), Frame, Frame, Frame));
    }
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerFlushPendingTest,
    "RealisticSensors.DVS.OnWorker.FlushPendingEventsDeliversThenDiscards", TestFlags)

bool FRSDVSOnWorkerFlushPendingTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("discarded 2 frame(s) whose events were not exported"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("discarded 1 frame(s) whose events were not exported"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);   // the shutdown: the fake still holds frame 2
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_flush_pending"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("FlushPending")),
        /*Latency*/ 1);
    Fake->Records.Reset();

    // Frame 0's two steps in the worker, frame 1's batch held for its source RGB, frame 2 in the generator.
    Dvs->CaptureWithoutDelivery(DvsTiming(0));
    Dvs->LandRgb(0, RgbPixels(0, W * H));
    Dvs->CaptureWithoutDelivery(DvsTiming(1));
    Dvs->CaptureWithoutDelivery(DvsTiming(2));
    TestEqual(TEXT("precondition: frame 0's steps are in the worker"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 2);
    TestEqual(TEXT("precondition: frame 1's batch is held"), Dvs->NumHeldBatches(), 1);
    const double LostBefore = Dvs->SessionStats()->GetNumberField(TEXT("generator_frames_dropped_incomplete"));

    Dvs->FlushPendingEvents();
    TestEqual(TEXT("frame 0, in the worker, was delivered whole first"), RecordOrder(*Fake, 0), FString(TEXT("rgb,viz,metadata")));
    TestEqual(TEXT("...its metadata lists its source RGB"), OutputFilesOf(*Fake, 0), FString(TEXT("rgb/000000.png,viz/000000.png")));
    TestEqual(TEXT("nothing is left in the worker"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    TestEqual(TEXT("the held batch and the generator's frame are discarded"), CountFrame(*Fake, 1) + CountFrame(*Fake, 2), 0);
    TestEqual(TEXT("...and counted as the generator's loss"),
        Dvs->SessionStats()->GetNumberField(TEXT("generator_frames_dropped_incomplete")) - LostBefore, 2.0);
    TestEqual(TEXT("GetLastBatch is the held batch it discarded last"), Dvs->GetLastBatch().FrameNumber, int64(1));
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerTeardownNamesTest,
    "RealisticSensors.DVS.OnWorker.TeardownListsSourceRgb", TestFlags)

bool FRSDVSOnWorkerTeardownNamesTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("discarded 1 frame(s) whose events were not exported"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);   // frame 2's batch, held for its source RGB
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_teardown_names"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("TeardownNames")),
        /*Latency*/ 0);
    Fake->Records.Reset();

    // Frames 0 and 1: both steps in the worker, not delivered; frame 2's batch held for its source RGB.
    Dvs->CaptureWithoutDelivery(DvsTiming(0));
    Dvs->LandRgb(0, RgbPixels(0, W * H));
    Dvs->CaptureWithoutDelivery(DvsTiming(1));
    Dvs->LandRgb(1, RgbPixels(1, W * H));
    Dvs->CaptureWithoutDelivery(DvsTiming(2));
    TestEqual(TEXT("precondition: four steps in the worker"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 4);

    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    TestEqual(TEXT("frame 0's metadata, written at teardown, lists its source RGB"), OutputFilesOf(*Fake, 0),
        FString(TEXT("rgb/000000.png,viz/000000.png")));
    TestEqual(TEXT("frame 1's, the last frame, too"), OutputFilesOf(*Fake, 1),
        FString(TEXT("rgb/000001.png,raw/000001.csv,viz/000001.png")));
    TestEqual(TEXT("frame 2, held, is discarded"), CountFrame(*Fake, 2), 0);
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerRgbLostTest,
    "RealisticSensors.DVS.OnWorker.SourceRgbNeverLands", TestFlags)

bool FRSDVSOnWorkerRgbLostTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("source RGB of frame 1 was not read back (dropped by its queue)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_lost"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name, FName(RS::FileSinkName) }, DvsWorkerFolder(TEXT("Lost")), /*Latency*/ 1);
    Fake->Records.Reset();

    Dvs->PerformCapture(DvsTiming(0));
    Dvs->LandRgb(0, RgbPixels(0, W * H));
    Dvs->PerformCapture(DvsTiming(1));
    Dvs->PerformCapture(DvsTiming(2));   // frame 1's batch held: its source RGB is in flight
    Dvs->LandRgb(2, RgbPixels(2, W * H));   // frame 1's never lands; a later one did, so it never can
    Dvs->PerformCapture(DvsTiming(3));
    Dvs->LandRgb(3, RgbPixels(3, W * H));
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();

    TestEqual(TEXT("frame 1 is delivered without its source RGB"), RecordOrder(*Fake, 1), FString(TEXT("raw,viz,metadata")));
    TestEqual(TEXT("...marked so"), DvsStat(*Fake, 1, TEXT("source_rgb_lost")), 1.0);
    TestEqual(TEXT("...its metadata lists no source RGB"), OutputFilesOf(*Fake, 1), FString(TEXT("raw/000001.csv,viz/000001.png")));
    TestEqual(TEXT("frame 2 has its own"), RecordOrder(*Fake, 2), FString(TEXT("rgb,raw,viz,metadata")));
    TestEqual(TEXT("frame 2 is not marked"), DvsStat(*Fake, 2, TEXT("source_rgb_lost")), -999.0);
    const TSharedRef<FJsonObject> Stats = Dvs->SessionStats();
    const TSharedPtr<FJsonObject>* Channels = nullptr;
    const TSharedPtr<FJsonObject>* Channel = nullptr;
    if (TestTrue(TEXT("session_stats channels.source_rgb"), Stats->TryGetObjectField(TEXT("channels"), Channels)
        && (*Channels)->TryGetObjectField(TEXT("source_rgb"), Channel)))
    {
        TestEqual(TEXT("one frame exported without its source RGB"), (*Channel)->GetNumberField(TEXT("exported_without")), 1.0);
        TestEqual(TEXT("...missed"), (*Channel)->GetNumberField(TEXT("missed")), 1.0);
        TestEqual(TEXT("...none timed out"), (*Channel)->GetNumberField(TEXT("timed_out")), 0.0);
    }
    TestEqual(TEXT("every frame exported, frame 3 at the session end"), Stats->GetNumberField(TEXT("frames_exported")), 4.0);
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    FSensorExportUtils::FlushPendingExports(5.0f);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerSynchronousTest,
    "RealisticSensors.DVS.OnWorker.SynchronousDeliversInside", TestFlags)

bool FRSDVSOnWorkerSynchronousTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_sync"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name }, DvsWorkerFolder(TEXT("Sync")), /*Latency*/ 2);
    Dvs->Outputs.RemoveAll([](const FDVSOutputConfig& O) { return O.OutputType == EDVSOutputType::SourceRGB; });   // under -nullrhi a capture reads none
    Fake->Records.Reset();

    Dvs->PerformCapture(DvsTiming(0));
    Dvs->PerformCapture(DvsTiming(1));
    TestEqual(TEXT("asynchronous: both frames are still in the generator"), Fake->Records.Num(), 0);
    Dvs->PerformCapture(DvsTiming(2, /*bSynchronous*/ true));
    TestEqual(TEXT("a synchronous capture emits its frame and the two in flight before it returns"), FrameSequence(*Fake),
        FString(TEXT("0,0,1,1,1,2,2,2")));
    TestEqual(TEXT("nothing is left in the worker"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    TestEqual(TEXT("its own frame: latency 0"), DvsStat(*Fake, 2, TEXT("pipeline_latency_frames")), 0.0);
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerFlushPointsTest,
    "RealisticSensors.DVS.OnWorker.FlushPointsDeliverFirst", TestFlags)

bool FRSDVSOnWorkerFlushPointsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_flush"));
    const FString P1 = DvsWorkerFolder(TEXT("FlushBefore"));
    const FString P2 = DvsWorkerFolder(TEXT("FlushAfter"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name }, P1, /*Latency*/ 0, /*bLiveView*/ false, FIntPoint(W, H), /*bConfig*/ true);
    Dvs->Outputs.RemoveAll([](const FDVSOutputConfig& O) { return O.OutputType == EDVSOutputType::SourceRGB; });   // no hold
    UCameraSensorBase* Base = Dvs;
    ISensorInterface* Sensor = Dvs;

    // One batch gathered and computed, not delivered: the capture's own (latency 0), handed over in it.
    int64 Frame = 0;
    auto InWorker = [this, Dvs, &Fake, &Frame]() -> bool
    {
        Fake->Records.Reset();
        Dvs->PerformCapture(DvsTiming(Frame));
        return TestTrue(FString::Printf(TEXT("precondition: frame %lld computed, not delivered"), Frame),
            WaitComputed(Dvs) && Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight() == 1 && CountFrame(*Fake, Frame) == 0);
    };

    if (!InWorker()) { return false; }
    Dvs->GetCommonSettings().OutputPath = P2;
    Base->OnExportPathChanged();
    const FSensorOutputRecord* Meta = FindRecord(*Fake, TEXT("metadata"), Frame);
    TestTrue(TEXT("a path change delivers the frame first, under the folder it was captured under"),
        Meta && Meta->ExportBasePath.StartsWith(P1));

    ++Frame;
    if (!InWorker()) { return false; }
    Base->SetFrameCounter(0);
    TestNotNull(TEXT("SetFrameCounter delivers the frame first, under its own number"), FindRecord(*Fake, TEXT("metadata"), Frame));

    Frame = 5;
    if (!InWorker()) { return false; }
    Sensor->OnRecordingSessionStarted();
    TestNotNull(TEXT("a session start delivers the frame first"), FindRecord(*Fake, TEXT("metadata"), Frame));

    ++Frame;
    if (!InWorker()) { return false; }
    Sensor->OnRecordingSessionEnded();
    const int32 FrameAt = Fake->Records.IndexOfByPredicate([Frame](const FSensorOutputRecord& R) { return R.HasFrame() && R.FrameNumber == Frame && R.Channel == TEXT("metadata"); });
    const int32 ConfigAt = Fake->Records.FindLastByPredicate([](const FSensorOutputRecord& R) { return !R.HasFrame() && R.FileStem == TEXT("sensor_config"); });
    TestTrue(TEXT("the session end delivers the frame before its session-end sensor_config.json"), FrameAt != INDEX_NONE && ConfigAt > FrameAt);

    ++Frame;
    if (!InWorker()) { return false; }
    Dvs->FlushPendingEvents();
    TestNotNull(TEXT("FlushPendingEvents delivers the frame first"), FindRecord(*Fake, TEXT("metadata"), Frame));

    ++Frame;
    if (!InWorker()) { return false; }
    Sensor->ShutdownSensor();
    TestNotNull(TEXT("teardown delivers the frame first"), FindRecord(*Fake, TEXT("metadata"), Frame));
    TestEqual(TEXT("nothing is left in the worker"), Dvs->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerSettingsTest,
    "RealisticSensors.DVS.OnWorker.SettingsAfterSubmit", TestFlags)

bool FRSDVSOnWorkerSettingsTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("discarded 1 frame(s) whose events were not exported"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);   // the shutdown at the end: frame 4 is still in the generator
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Before(TEXT("rs_test_dvs_worker_settings_before"));
    TScopedSink<FRecordingSink> After(TEXT("rs_test_dvs_worker_settings_after"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Before.Name }, DvsWorkerFolder(TEXT("Settings")), /*Latency*/ 1);
    const FRSFrameWorkerGateRef Release = Dvs->HoldRelease;
    ON_SCOPE_EXIT { Release->Open(); };
    Before->Records.Reset();

    Dvs->HoldFrame = 1;
    Dvs->HoldKind = FDVSFrameStep::EKind::Batch;
    Dvs->PerformCapture(DvsTiming(0));
    Dvs->LandRgb(0, RgbPixels(0, W * H));
    Dvs->PerformCapture(DvsTiming(1));
    Dvs->LandRgb(1, RgbPixels(1, W * H));
    Dvs->PerformCapture(DvsTiming(2));   // gathers frame 1's steps; its batch is held mid-compute
    if (!TestTrue(TEXT("frame 1's batch is mid-compute"), Dvs->HoldStarted->Wait(SafetySeconds))) { return false; }

    Dvs->Outputs[0].Subfolder = TEXT("raw_after");
    Dvs->Outputs[1].Subfolder = TEXT("viz_after");
    Dvs->Config.PositiveColor = FLinearColor(0.0f, 1.0f, 0.0f, 1.0f);
    Dvs->Config.BackgroundColor = FLinearColor(1.0f, 1.0f, 1.0f, 1.0f);
    Dvs->GetCommonSettings().MetadataSubfolder = TEXT("meta_after");
    Dvs->GetCommonSettings().Sinks = { After.Name };
    Release->Open();
    Dvs->LandRgb(2, RgbPixels(2, W * H));
    Dvs->PerformCapture(DvsTiming(3));   // delivers frame 1; gathers frame 2 (captured before the change)
    Dvs->LandRgb(3, RgbPixels(3, W * H));
    Dvs->PerformCapture(DvsTiming(4));   // gathers frame 3, the first captured after the change
    Dvs->GetFramePipelineForTest().FlushFrameWorker();

    TestEqual(TEXT("frame 1: its capture's sinks, outputs and metadata folder"), RecordOrder(*Before, 1), FString(TEXT("rgb,raw,viz,metadata")));
    TestTrue(TEXT("frame 1: its capture's palette"), SamePixels(FindRecord(*Before, TEXT("viz"), 1),
        ReferenceViz(1, W, H, FColor(0, 0, 0, 255), FColor(255, 0, 0, 255), FColor(0, 0, 255, 255))));
    TestEqual(TEXT("frame 1 went to no sink of the change"), CountFrame(*After, 1), 0);
    TestEqual(TEXT("frame 3, captured after the change: the new sinks, outputs and metadata folder"), RecordOrder(*After, 3),
        FString(TEXT("rgb,raw_after,viz_after,meta_after")));
    TestTrue(TEXT("frame 3: the new palette"), SamePixels(FindRecord(*After, TEXT("viz_after"), 3),
        ReferenceViz(3, W, H, FColor(255, 255, 255, 255), FColor(0, 255, 0, 255), FColor(0, 0, 255, 255))));
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerExposureTest,
    "RealisticSensors.DVS.OnWorker.AutoExposurePerFrame", TestFlags)

bool FRSDVSOnWorkerExposureTest::RunTest(const FString& Parameters)
{
    constexpr int32 BigW = 256;
    constexpr int32 BigH = 128;   // 32768 pixels: two chunks
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_exposure"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name }, DvsWorkerFolder(TEXT("Exposure")), /*Latency*/ 0,
        /*bLiveView*/ false, FIntPoint(BigW, BigH));
    Fake->Records.Reset();
    const float Scales[] = { 1.0f, 40.0f, 0.002f, 1.0f };
    constexpr int32 NumFrames = UE_ARRAY_COUNT(Scales);

    for (int32 Frame = 0; Frame < NumFrames; ++Frame)
    {
        Dvs->PerformCapture(DvsTiming(Frame));
        Dvs->LandRgb(Frame, RgbPixels(Frame, BigW * BigH, Scales[Frame]));
    }
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();   // lands the last, delivers everything

    // The reference: each frame's own pixels, tonemapped in frame order, serially.
    TArray<TArray<FColor>> Reference;
    for (int32 Frame = 0; Frame < NumFrames; ++Frame)
    {
        Reference.Add(ReferenceToneMap(RgbPixels(Frame, BigW * BigH, Scales[Frame])));
    }
    TestTrue(TEXT("precondition: the frames' exposures differ (frames 0 and 1 tonemap differently)"), Reference[0] != Reference[1]);
    for (int32 Frame = 0; Frame < NumFrames; ++Frame)
    {
        TestTrue(FString::Printf(TEXT("frame %d (brightness x%g): the serial reference's pixels"), Frame, Scales[Frame]),
            SamePixels(FindRecord(*Fake, TEXT("rgb"), Frame), Reference[Frame]));
    }
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerDestroyedTest,
    "RealisticSensors.DVS.OnWorker.DestroyedMidCompute", TestFlags)

bool FRSDVSOnWorkerDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_destroyed"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name }, DvsWorkerFolder(TEXT("Destroyed")), /*Latency*/ 0);
    if (!TestTrue(TEXT("precondition: initialized, not begun play (no EndPlay at destruction)"),
        Dvs->IsInitialized() && !Dvs->HasBegunPlay())) { return false; }
    const FRSFrameWorkerGateRef Release = Dvs->HoldRelease;
    const FRSFrameWorkerGateRef Started = Dvs->HoldStarted;
    const FRSFrameWorkerGateRef Finished = Dvs->HoldFinished;
    ON_SCOPE_EXIT { Release->Open(); };
    Fake->Records.Reset();

    Dvs->HoldFrame = 0;
    Dvs->HoldKind = FDVSFrameStep::EKind::SourceRgb;
    Dvs->PerformCapture(DvsTiming(0));
    Dvs->LandRgb(0, RgbPixels(0, W * H));
    Dvs->PerformCapture(DvsTiming(1));   // frame 0's source RGB held mid-compute, its batch behind it
    if (!TestTrue(TEXT("frame 0's source RGB is mid-compute"), Started->Wait(SafetySeconds))) { return false; }

    TWeakObjectPtr<UTestWorkerDvsSensor> Weak(Dvs);
    Dvs->DestroyComponent();
    Dvs = nullptr;
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/ true);
    TestFalse(TEXT("the sensor was destroyed"), Weak.IsValid());
    TestEqual(TEXT("nothing of frame 0 was emitted"), CountFrame(*Fake, 0), 0);

    Release->Open();
    TestTrue(TEXT("the held computing finished on its own"), Finished->Wait(SafetySeconds));
    TestEqual(TEXT("still nothing emitted after it finished"), CountFrame(*Fake, 0), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOnWorkerLatencyTest,
    "RealisticSensors.DVS.OnWorker.LatencyAsBefore", TestFlags)

bool FRSDVSOnWorkerLatencyTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_worker_latency"));
    UTestWorkerDvsSensor* Dvs = MakeWorkerDvs(Fx, { Fake.Name }, DvsWorkerFolder(TEXT("Latency")), /*Latency*/ 2);
    Dvs->Outputs.RemoveAll([](const FDVSOutputConfig& O) { return O.OutputType == EDVSOutputType::SourceRGB; });   // no hold
    Fake->Records.Reset();

    const FRSFrameWorkerGateRef Release = Dvs->HoldRelease;
    ON_SCOPE_EXIT { Release->Open(); };

    // Frames 0-5 asynchronous (each handed over two captures after its own, delivered at the capture after that;
    // frame 1's batch held mid-compute until capture 5, so it and frame 2's are delivered after frame 4 was
    // submitted), 6 synchronous (4, 5 and 6 handed over inside it), 7 and 8 asynchronous, then the session end.
    Dvs->HoldFrame = 1;
    Dvs->HoldKind = FDVSFrameStep::EKind::Batch;
    for (int64 Frame = 0; Frame <= 8; ++Frame)
    {
        if (Frame == 5)
        {
            Release->Open();
        }
        if (Frame != 4)
        {
            TestTrue(TEXT("computed"), WaitComputed(Dvs));   // so each capture's start delivers what the one before gathered
        }
        Dvs->PerformCapture(DvsTiming(Frame, /*bSynchronous*/ Frame == 6));
        if (Frame == 4)
        {
            TestEqual(TEXT("frame 1 is not delivered while it is held"), CountFrame(*Fake, 1), 0);
        }
    }
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();

    // What the in-tick export wrote: captures between the frame's own and the one that handed its batch over.
    const int32 Want[] = { 2, 2, 2, 2, 2, 1, 0, 1, 0 };
    for (int64 Frame = 0; Frame <= 8; ++Frame)
    {
        TestEqual(FString::Printf(TEXT("frame %lld: pipeline_latency_frames"), Frame),
            DvsStat(*Fake, Frame, TEXT("pipeline_latency_frames")), static_cast<double>(Want[Frame]));
    }
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSWorkerVisualizationUnderPoisonTest,
    "RealisticSensors.DVS.OnWorker.VisualizationUnderPoisonedRecycler", TestFlags)

bool FRSDVSWorkerVisualizationUnderPoisonTest::RunTest(const FString& Parameters)
{
    const FIntPoint Raster(512, 512);
    const int32 N = Raster.X * Raster.Y;
    const FColor Background(10, 20, 30, 255);
    const FColor Positive(250, 240, 230, 255);
    const FColor Negative(1, 2, 3, 255);
    FDVSEventBatch Batch;
    Batch.FrameNumber = 4;
    FRandomStream Rng(11);
    for (int32 e = 0; e < 5000; ++e)
    {
        // Some events off the raster (skipped by the paint), some on the same pixel (the last one wins).
        const int32 X = Rng.RandRange(0, Raster.X + 4);
        const int32 Y = e % 50 == 0 ? Raster.Y + 1 : Rng.RandRange(0, Raster.Y - 1);
        Batch.Events.Add(FDVSEvent(static_cast<uint16>(X), static_cast<uint16>(Y), 1000 + e, static_cast<uint8>(e % 2)));
    }
    // The paint written out: the background, then each event in order.
    TArray<FColor> Want;
    Want.Init(Background, N);
    for (const FDVSEvent& E : Batch.Events)
    {
        const int32 Idx = E.Y * Raster.X + E.X;
        if (Idx >= 0 && Idx < N) { Want[Idx] = E.IsPositive() ? Positive : Negative; }
    }

    RealisticSensorsTests::FScopedRecycler Poisoned(/*bPoison*/ true);
    if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays exists"), Poisoned.bPoisonFound)) { return false; }
    RealisticSensorsTests::PreloadRecycler<FColor>(N, 2);
    const TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> Painted =
        FRSDVSWorkerTestAccess::PaintVisualization(Batch, Raster, Background, Positive, Negative);
    if (!TestTrue(TEXT("a visualization was painted"), Painted.IsValid())) { return false; }
    TestTrue(TEXT("every pixel is the background or its event's colour, as the plain paint gives"), Painted->GetLdr() == Want);
    TestTrue(TEXT("a recycled array was taken (else this proves nothing)"), RS::RecycledArrays::GetStats().TakesReused >= 1);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
