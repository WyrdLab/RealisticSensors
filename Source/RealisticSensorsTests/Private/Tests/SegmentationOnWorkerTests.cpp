// The segmentation sensor's frames are computed on the camera base's frame worker (testbed perf 3d, step 5): the
// rendezvous's export GATHERS a frame on the game thread (its class pass polled raw, its instance pass polled when
// paired, its capture-time tables and settings taken out of their store), a pool thread COMPUTES its images
// (USemanticSegmentationSensor::ComputeFrame) and the game thread DELIVERS them one capture later, or wherever the
// worker is flushed.
//
// PURPOSE
// Moving the per-pixel work off the game thread must change nothing but WHEN a frame's records reach the sinks. Each
// frame keeps the tables and settings of its capture all the way to the sinks; every flush point delivers what is in
// flight; and instance_map.json comes out between the same frames as before. (The instance warm-up, state carried from
// frame to frame at the gather, went with the swap: RS ADR-0052, Segmentation.Lookup.FrameZeroHasAnInstancePicture.)
//
//   Segmentation.OnWorker.SameImagesInFrameOrder
//       Instances in one draw, the live view on. Frames 0 and 1 are gathered by one capture (frame 0's computing held), frame 2
//       by the next: nothing is emitted at their gather or while frame 0 is held; a later capture delivers 0, 1, 2 in
//       order, each frame's records in today's emit order (its images in the order of its outputs, then its
//       metadata). Every image equals a reference written out here (each number's class through the frame's instance
//       tables, class id, palette colour, instance), over numbers that are 0, held by meshes of two classes, and
//       held by none. The live view gets each frame's colorized payload
//       (the same payload, no copy); FramesExported counts each frame at its delivery. Then a 256x128 frame (two of
//       RS::ForEachPixelParallel's chunks) gathered and delivered by a Flush: its loops' ParallelFor runs on the pool
//       thread while the game thread waits in the Flush, and every pixel is the reference's.
//   Segmentation.OnWorker.TablesAfterGather
//       Frame 0 gathered and held mid-compute; then the tables (the world's instance tables; a class colour), the
//       outputs and the sink list change. Frame 0 is delivered with those of its capture.
//   Segmentation.OnWorker.ReleaseBetweenFrames
//       A tagged actor's frame 0 is captured, the actor released and another tagged actor spawned (both rescanned),
//       frame 1 captured; both frames are gathered, then delivered together: each with the tables of its own capture.
//   Segmentation.OnWorker.InstanceMapAfterGatheredFrames
//       A frame in the worker when an event writes instance_map.json (a Manual sensor writes it at once): the frame's
//       records come out first, then the map, as the in-tick export (which had emitted the frame at its gather) did.
//   Segmentation.OnWorker.TeardownDeliversBeforeTheMap
//       A frame in the worker when the sensor shuts down: its records, then the final instance_map.json.
//   Segmentation.OnWorker.SessionEndDeliversEverything
//       A controller session: one frame in the worker and two in the readback queue when it stops. All three are
//       emitted with the session's key, before the session-end sensor_config.json and instance_map.json and before
//       the sinks are told the session ended; session_stats count all three exported.
//   Segmentation.OnWorker.SynchronousDeliversInside
//       A synchronous capture's frame is emitted before PerformCapture returns.
//   Segmentation.OnWorker.PathChangeDeliversUnderOldPath
//       A frame in the worker when the export path changes is emitted by OnExportPathChanged, stamped with the folder
//       it was captured under.
//   Segmentation.OnWorker.DestroyedMidCompute
//       The sensor destroyed while its frame is mid-compute: no crash, nothing emitted.
//
// WHAT IS DRIVEN
// The real capture, gather, frame worker and delivery. The seams are UTestQueuedSegSensor's and
// UTestPolledSegSensor's (TestPolledSensors.h): their readback queues and polls (under -nullrhi nothing lands), a
// gate that holds one frame's computing, and the payloads their deliveries upload to the live view. A test waits for
// the worker by polling it (FRSFrameWorkerTestAccess::WaitUntilAllFinished), never by sleeping. Every sink is a
// recording fake.
//
// MUTATIONS THESE MUST FAIL (each checked red, then restored): the map write not delivering the worker first
// (InstanceMapAfterGatheredFrames, TeardownDeliversBeforeTheMap); the packing out of output order (SameImagesInFrameOrder); the tables rebuilt at the
// gather (ReleaseBetweenFrames); a delivery with the sensor's settings now (TablesAfterGather); the session-end,
// synchronous and path-change flushes removed (their tests).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Segmentation.OnWorker;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "../TestFrameWorkerOwner.h"
#include "../TestNullRhiReadback.h"
#include "Components/StaticMeshComponent.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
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
    constexpr int32 H = 4;
    /** Bounds only a broken run: a correct worker finishes these frames in microseconds. */
    constexpr double SafetySeconds = 10.0;

    /** One row of every frame's class pass, the low byte of each pixel's number (the pattern repeats each row): no
     *  number, a number no mesh holds, two numbers of one class, a third of another, and three more no mesh holds. */
    const TArray<uint8> Pattern = { 0, 7, 50, 51, 200, 3, 9, 77 };

    FString OnWorkerFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("SegOnWorker") / Leaf);
    }

    FSensorTimingInfo SegWorkerTiming(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
    }

    /** A segmentation sensor with instance output listing Sinks under Folder, in Mode, its class outputs the class
     *  defaults (raw, raw_colorized, raw_instance, PNG), frame metadata on under "metadata", no config; a world drawn
     *  once unless bFakeSecondDraw (then with the fake second-draw queue); the live view only when bLiveView;
     *  initialized unless Group (its session initializes it). */
    UTestQueuedSegSensor* MakeWorkerSeg(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks,
        const FString& Folder, bool bFakeSecondDraw = false, bool bLiveView = false, ESensorControlMode Mode = ESensorControlMode::Manual,
        FIntPoint Raster = FIntPoint(W, H))
    {
        UTestQueuedSegSensor* Seg = NewObject<UTestQueuedSegSensor>(Fx.HostActor);
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = Mode;
        Common.Sinks = Sinks;
        Common.OutputPath = Folder;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Common.MetadataSubfolder = TEXT("metadata");
        Seg->Config.bEnableInstanceOutput = true;
        Seg->bFakeInstancePass = bFakeSecondDraw;
        Seg->bEnableVisualizationRT = bLiveView;
        Seg->ImageWidth = Raster.X;
        Seg->ImageHeight = Raster.Y;
        Seg->StencilPattern = Pattern;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        if (Mode == ESensorControlMode::Manual)
        {
            static_cast<ISensorInterface*>(Seg)->InitializeSensor();   // protected on the segmentation sensor
        }
        return Seg;
    }

    bool WaitComputed(const UCameraSensorBase* Sensor)
    {
        const FSensorFrameWorker* Worker = Sensor->GetFramePipelineForTest().GetFrameWorkerForTest();
        return Worker && FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Worker, SafetySeconds);
    }

    bool IsImage(const FSensorOutputRecord& R)
    {
        return R.GetKind() == ESensorRecordKind::LdrImage;
    }

    const FSensorOutputRecord* FindImage(const FRecordingSink& Sink, const TCHAR* Channel, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Channel, Frame](const FSensorOutputRecord& R)
        {
            return R.FrameNumber == Frame && R.Channel == Channel && IsImage(R);
        });
    }

    int32 CountFrame(const FRecordingSink& Sink, int64 Frame)
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Sink.Records) { N += (R.HasFrame() && R.FrameNumber == Frame) ? 1 : 0; }
        return N;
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

    /** Frame's records in Sink, in arrival order, by channel, as "raw,raw_colorized,metadata". */
    FString RecordOrder(const FRecordingSink& Sink, int64 Frame)
    {
        TArray<FString> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame() && R.FrameNumber == Frame) { Out.Add(R.Channel); }
        }
        return FString::Join(Out, TEXT(","));
    }

    /** The index in Sink of the last record that is Frame's (any frame when Frame is INDEX_NONE); INDEX_NONE if none. */
    int32 LastFrameRecord(const FRecordingSink& Sink, int64 Frame = INDEX_NONE)
    {
        int32 Last = INDEX_NONE;
        for (int32 i = 0; i < Sink.Records.Num(); ++i)
        {
            const FSensorOutputRecord& R = Sink.Records[i];
            if (R.HasFrame() && (Frame == INDEX_NONE || R.FrameNumber == Frame)) { Last = i; }
        }
        return Last;
    }

    /** The index in Sink of the last sidecar record named Stem (sensor_config, instance_map); INDEX_NONE if none. */
    int32 LastSidecar(const FRecordingSink& Sink, const TCHAR* Stem)
    {
        int32 Last = INDEX_NONE;
        for (int32 i = 0; i < Sink.Records.Num(); ++i)
        {
            if (!Sink.Records[i].HasFrame() && Sink.Records[i].FileStem == Stem) { Last = i; }
        }
        return Last;
    }

    /** A distinct colour per palette entry, so a pixel coloured from the wrong class shows. */
    FColor RefLutColor(int32 ClassID)
    {
        return FColor(static_cast<uint8>(ClassID), static_cast<uint8>((ClassID * 37 + 11) & 0xFF),
            static_cast<uint8>(255 - ClassID), 255);
    }

    /** What each image's pixel of a number drawn once must be (RS ADR-0052): the class of the number in the world's
     *  instance tables, 0 for a number with no entry; the instance (class, 0, number), black with no class. */
    struct FSegReference
    {
        /** Each number's class, by number (256 entries: every number a frame drawn once can show). */
        TArray<uint8> ClassOfInstance;
        FColor Lut[256];

        FSegReference()
        {
            ClassOfInstance.SetNumZeroed(256);
            for (int32 i = 0; i < 256; ++i) { Lut[i] = RefLutColor(i); }
        }

        uint8 ClassOf(uint8 Number) const { return ClassOfInstance[Number]; }
        FColor ClassId(uint8 Number) const { const uint8 C = ClassOf(Number); return FColor(C, C, C, 255); }
        FColor Colorized(uint8 Number) const { return Lut[ClassOf(Number)]; }
        FColor Instance(uint8 Number) const
        {
            const uint8 C = ClassOf(Number);
            return C ? FColor(C, 0, Number, 255) : FColor(0, 0, 0, 255);
        }
        /** Make this reference's tables the world's instance tables, one draw (FRsLabelTablesTestAccess). */
        void SetAsTheWorlds(USensorWorldSubsystem& World) const
        {
            FRsLabelTablesTestAccess::SetInstanceTables(World, ClassOfInstance, /*Draws*/ 1);
        }
    };

    /** The reference these tests seed: two numbers of one class, a third of another. */
    FSegReference InstancesReference()
    {
        FSegReference Ref;
        Ref.ClassOfInstance[50] = 7;
        Ref.ClassOfInstance[51] = 7;
        Ref.ClassOfInstance[200] = 3;
        return Ref;
    }

    /** Check every pixel of Frame's image on Channel in Sink against Want(stencil of pixel i, i); "what" names it.
     *  NumPixels: the frame's raster (W x H unless the test made another). */
    void ExpectImage(FAutomationTestBase& Test, const FRecordingSink& Sink, const TCHAR* Channel, int64 Frame,
        TFunctionRef<FColor(uint8, int32)> Want, const FString& What, int32 NumPixels = W * H)
    {
        const FSensorOutputRecord* Rec = FindImage(Sink, Channel, Frame);
        if (!Test.TestTrue(FString::Printf(TEXT("%s: frame %lld's '%s' image was emitted, %d pixels"), *What, Frame, Channel, NumPixels),
            Rec && Rec->Payload->GetLdr().Num() == NumPixels))
        {
            return;
        }
        const TArray<FColor>& Px = Rec->Payload->GetLdr();
        int32 Wrong = 0;
        for (int32 i = 0; i < NumPixels; ++i)
        {
            const FColor Expected = Want(Pattern[i % Pattern.Num()], i);
            if (Px[i] != Expected)
            {
                if (Wrong == 0)
                {
                    Test.AddError(FString::Printf(TEXT("%s: frame %lld '%s' pixel %d (stencil %d) = %s, want %s"), *What, Frame,
                        Channel, i, Pattern[i % Pattern.Num()], *Px[i].ToString(), *Expected.ToString()));
                }
                ++Wrong;
            }
        }
        Test.TestEqual(FString::Printf(TEXT("%s: frame %lld wrong '%s' pixels"), *What, Frame, Channel), Wrong, 0);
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

    /** An actor whose one mesh is labeled class 7 by its RS_Seg tag. */
    AStaticMeshActor* SpawnTaggedSubject(UWorld* World, const TCHAR* Name)
    {
        AStaticMeshActor* Subject = World->SpawnActor<AStaticMeshActor>();
        if (Subject)
        {
            Subject->Tags.Add(FName(TEXT("RS_Seg=7")));
            Subject->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), Name)));
        }
        return Subject;
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerSameImagesTest,
    "RealisticSensors.Segmentation.OnWorker.SameImagesInFrameOrder", TestFlags)

bool FRSSegOnWorkerSameImagesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_worker_same"));
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, { Fake.Name }, OnWorkerFolder(TEXT("Same")), /*bFakeSecondDraw*/ false, /*bLiveView*/ true);
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker and a live view target"),
        Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest() && Seg->IsVisualizationEnabled())) { return false; }
    ON_SCOPE_EXIT { Seg->HoldRelease->Open(); };
    const FSegReference Ref = InstancesReference();
    Ref.SetAsTheWorlds(*Fx.World->GetSubsystem<USensorWorldSubsystem>());
    for (int32 i = 0; i < 256; ++i) { Seg->ClassColorLUT[i] = Ref.Lut[i]; }
    Fake->Records.Reset();
    const int64 ExportedBefore = Seg->FramesExported;

    for (int64 Frame = 0; Frame < 3; ++Frame) { Seg->PerformCapture(SegWorkerTiming(Frame)); }
    for (int64 Frame = 0; Frame < 3; ++Frame) { Seg->Land(Frame); }
    Seg->HoldFrame = 0;
    Seg->PerformCapture(SegWorkerTiming(3));   // three ready: a backlog, two gathered (0, 1)
    TestEqual(TEXT("frames 0 and 1 were gathered by one capture"), FString::JoinBy(Seg->Gathered, TEXT(","), [](int64 F) { return LexToString(F); }), FString(TEXT("0,1")));
    TestEqual(TEXT("nothing is emitted at a frame's gather"), Fake->Records.Num(), 0);
    if (!TestTrue(TEXT("frame 0's computing is held"), Seg->HoldStarted->Wait(SafetySeconds))) { return false; }
    Seg->PerformCapture(SegWorkerTiming(4));   // gathers frame 2, behind the held frame 0
    TestEqual(TEXT("frame 2 was gathered by the next capture"), Seg->Gathered.Num(), 3);
    TestEqual(TEXT("nothing is emitted while frame 0 is held"), Fake->Records.Num(), 0);
    TestEqual(TEXT("nothing is counted before a delivery"), Seg->FramesExported, ExportedBefore);

    Seg->HoldRelease->Open();
    if (!TestTrue(TEXT("the frames finished computing"), WaitComputed(Seg))) { return false; }
    TestEqual(TEXT("finished frames wait for the next capture"), Fake->Records.Num(), 0);
    Seg->PerformCapture(SegWorkerTiming(5));

    TestEqual(TEXT("the next capture delivers frames 0, 1, 2 in order, each wholly before the next"),
        FrameSequence(*Fake), FString(TEXT("0,0,0,0,1,1,1,1,2,2,2,2")));
    for (int64 Frame = 0; Frame < 3; ++Frame)
    {
        TestEqual(FString::Printf(TEXT("frame %lld: today's emit order (its images in output order, then its metadata)"), Frame),
            RecordOrder(*Fake, Frame), FString(TEXT("raw,raw_colorized,raw_instance,metadata")));
        const FString What = FString::Printf(TEXT("frame %lld"), Frame);
        ExpectImage(*this, *Fake, TEXT("raw"), Frame, [&Ref](uint8 S, int32) { return Ref.ClassId(S); }, What);
        ExpectImage(*this, *Fake, TEXT("raw_colorized"), Frame, [&Ref](uint8 S, int32) { return Ref.Colorized(S); }, What);
        ExpectImage(*this, *Fake, TEXT("raw_instance"), Frame, [&Ref](uint8 S, int32) { return Ref.Instance(S); }, What);
    }
    if (TestEqual(TEXT("the live view was uploaded once per frame"), Seg->Uploaded.Num(), 3))
    {
        for (int64 Frame = 0; Frame < 3; ++Frame)
        {
            const FSensorOutputRecord* Colorized = FindImage(*Fake, TEXT("raw_colorized"), Frame);
            TestTrue(FString::Printf(TEXT("frame %lld's live view is its colorized image's payload (no copy)"), Frame),
                Colorized && Colorized->Payload.Get() == &Seg->Uploaded[static_cast<int32>(Frame)].Get());
        }
    }
    TestEqual(TEXT("FramesExported counted each delivered frame"), Seg->FramesExported, ExportedBefore + 3);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();

    // A frame of two chunks (256x128: RS::ForEachPixelParallel's 16384 pixels each; the 8x4 frames above are one, where
    // ParallelFor takes its single-threaded path), gathered by a capture and delivered by a Flush: its loops' ParallelFor
    // runs from the pool thread while the game thread is blocked in the Flush. It must finish, with every pixel right.
    {
        constexpr int32 BigW = 256;
        constexpr int32 BigH = 128;
        TScopedSink<FRecordingSink> BigFake(TEXT("rs_test_seg_worker_two_chunks"));
        UTestQueuedSegSensor* Big = MakeWorkerSeg(Fx, { BigFake.Name }, OnWorkerFolder(TEXT("TwoChunks")), /*bFakeSecondDraw*/ false,
            /*bLiveView*/ false, ESensorControlMode::Manual, FIntPoint(BigW, BigH));
        if (!TestTrue(TEXT("[two chunks] precondition: initialized, with a frame worker"), Big->IsInitialized() && Big->GetFramePipelineForTest().GetFrameWorkerForTest()))
        {
            return false;
        }
        Ref.SetAsTheWorlds(*Fx.World->GetSubsystem<USensorWorldSubsystem>());
        for (int32 i = 0; i < 256; ++i) { Big->ClassColorLUT[i] = Ref.Lut[i]; }
        Big->PerformCapture(SegWorkerTiming(0));
        Big->Land(0);
        Big->PerformCapture(SegWorkerTiming(1));   // gathers frame 0
        TestEqual(TEXT("[two chunks] frame 0 was gathered"), Big->Gathered.Num(), 1);
        BigFake->Records.Reset();
        Big->GetFramePipelineForTest().FlushFrameWorker();
        const FString What = TEXT("[two chunks] frame 0");
        ExpectImage(*this, *BigFake, TEXT("raw"), 0, [&Ref](uint8 S, int32) { return Ref.ClassId(S); }, What, BigW * BigH);
        ExpectImage(*this, *BigFake, TEXT("raw_colorized"), 0, [&Ref](uint8 S, int32) { return Ref.Colorized(S); }, What, BigW * BigH);
        ExpectImage(*this, *BigFake, TEXT("raw_instance"), 0, [&Ref](uint8 S, int32) { return Ref.Instance(S); }, What, BigW * BigH);
        static_cast<ISensorInterface*>(Big)->ShutdownSensor();
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerTablesAfterGatherTest,
    "RealisticSensors.Segmentation.OnWorker.TablesAfterGather", TestFlags)

bool FRSSegOnWorkerTablesAfterGatherTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> SinkA(TEXT("rs_test_seg_worker_after_a"));
    TScopedSink<FRecordingSink> SinkB(TEXT("rs_test_seg_worker_after_b"));
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, { SinkA.Name }, OnWorkerFolder(TEXT("AfterGather")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    ON_SCOPE_EXIT { Seg->HoldRelease->Open(); };
    const FSegReference Ref = InstancesReference();
    Ref.SetAsTheWorlds(*Fx.World->GetSubsystem<USensorWorldSubsystem>());
    for (int32 i = 0; i < 256; ++i) { Seg->ClassColorLUT[i] = Ref.Lut[i]; }
    SinkA->Records.Reset();

    Seg->HoldFrame = 0;
    Seg->PerformCapture(SegWorkerTiming(0));
    Seg->Land(0);
    Seg->PerformCapture(SegWorkerTiming(1));   // gathers frame 0, held mid-compute
    if (!TestTrue(TEXT("frame 0 is mid-compute"), Seg->HoldStarted->Wait(SafetySeconds))) { return false; }

    // Changed while frame 0 computes: the tables, the outputs, the sinks (direct writes: nothing is flushed).
    FSegReference After;
    After.ClassOfInstance[50] = 9;
    After.SetAsTheWorlds(*Fx.World->GetSubsystem<USensorWorldSubsystem>());
    Seg->ClassColorLUT[7] = FColor(1, 2, 3, 255);
    Seg->Outputs[0].Subfolder = TEXT("raw_after");
    Seg->Outputs[1].bEnabled = false;
    Seg->GetCommonSettings().Sinks = { SinkB.Name };
    Seg->HoldRelease->Open();
    if (!TestTrue(TEXT("frame 0 finished computing"), WaitComputed(Seg))) { return false; }
    Seg->PerformCapture(SegWorkerTiming(2));   // delivers frame 0

    TestEqual(TEXT("frame 0's records went to the list it was captured under (A): three images and its metadata"), CountFrame(*SinkA, 0), 4);
    TestEqual(TEXT("...none to the list set since (B)"), CountFrame(*SinkB, 0), 0);
    TestEqual(TEXT("...under the outputs it was captured with"), RecordOrder(*SinkA, 0), FString(TEXT("raw,raw_colorized,raw_instance,metadata")));
    const FString What = TEXT("tables changed after the gather");
    ExpectImage(*this, *SinkA, TEXT("raw"), 0, [&Ref](uint8 S, int32) { return Ref.ClassId(S); }, What);
    ExpectImage(*this, *SinkA, TEXT("raw_colorized"), 0, [&Ref](uint8 S, int32) { return Ref.Colorized(S); }, What);
    ExpectImage(*this, *SinkA, TEXT("raw_instance"), 0, [&Ref](uint8 S, int32) { return Ref.Instance(S); }, What);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerReleaseBetweenFramesTest,
    "RealisticSensors.Segmentation.OnWorker.ReleaseBetweenFrames", TestFlags)

bool FRSSegOnWorkerReleaseBetweenFramesTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_worker_release"));

    AStaticMeshActor* First = SpawnTaggedSubject(Fx.World, TEXT("WorkerReleaseFirst"));
    if (!TestNotNull(TEXT("the first subject spawned"), First)) { return false; }
    UTestPolledSegSensor* Seg = NewObject<UTestPolledSegSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Seg->GetCommonSettings().Sinks = { Fake.Name };
    Seg->GetCommonSettings().OutputPath = OnWorkerFolder(TEXT("Release"));
    Seg->GetCommonSettings().bExportConfigMetadata = false;
    Seg->GetCommonSettings().bExportFrameMetadata = false;
    Seg->bEnableVisualizationRT = false;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->ImageWidth = W;
    Seg->ImageHeight = H;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    ISensorInterface* Lifecycle = Seg;
    Lifecycle->InitializeSensor();
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    USensorWorldSubsystem* Recorder = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    const uint32 FirstNumber = Recorder->InstanceIDOfMesh(First->GetStaticMeshComponent());
    if (!TestTrue(FString::Printf(TEXT("precondition: the first subject is numbered below 256 (got %u), one draw"), FirstNumber),
        FirstNumber != 0 && FirstNumber < 256 && Recorder->InstanceDraws() == 1))
    {
        Lifecycle->ShutdownSensor();
        return false;
    }
    const uint8 U = static_cast<uint8>(FirstNumber);

    // The class of each number in the world's instance tables now (RS ADR-0052).
    struct FSnap { uint8 Class[256]; };
    auto Snapshot = [Recorder]()
    {
        FSnap S;
        const TArray<uint8>& ClassOfInstance = Recorder->GetInstanceTables()->ClassOfInstance;
        for (int32 i = 0; i < 256; ++i) { S.Class[i] = ClassOfInstance.IsValidIndex(i) ? ClassOfInstance[i] : 0; }
        return S;
    };

    TestTrue(TEXT("frame 0 captured"), Seg->PerformCapture(FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE)));
    const FSnap AtCapture0 = Snapshot();

    // Between the two captures: the first subject released, a second one spawned and registered.
    First->Tags.RemoveAll([](const FName& T) { return T.ToString().StartsWith(TEXT("RS_Seg")); });
    Seg->RescanActor(First);
    AStaticMeshActor* Second = SpawnTaggedSubject(Fx.World, TEXT("WorkerReleaseSecond"));
    if (!TestNotNull(TEXT("the second subject spawned"), Second)) { Lifecycle->ShutdownSensor(); return false; }
    Seg->RescanActor(Second);
    const uint32 SecondNumber = Recorder->InstanceIDOfMesh(Second->GetStaticMeshComponent());
    TestTrue(FString::Printf(TEXT("precondition: the second subject is numbered below 256 (got %u)"), SecondNumber),
        SecondNumber != 0 && SecondNumber < 256 && SecondNumber != FirstNumber);
    const uint8 U2 = static_cast<uint8>(SecondNumber);
    TestTrue(TEXT("frame 1 captured"), Seg->PerformCapture(FSensorTimingInfo::AtCapture(1, 1.1, 1000000000)));
    const FSnap AtCapture1 = Snapshot();
    TestTrue(TEXT("precondition: the release and the spawn changed what U and U2 mean"),
        AtCapture0.Class[U] != AtCapture1.Class[U] && AtCapture0.Class[U2] != AtCapture1.Class[U2]);

    // Both frames land with the same pixels (half U, a quarter U2, the rest 0: the low bytes) and are gathered, then
    // delivered together.
    TArray<FLinearColor> Pixels;
    Pixels.SetNumUninitialized(W * H);
    for (int32 i = 0; i < W * H; ++i)
    {
        const uint8 S = i < W * H / 2 ? U : (i < 3 * W * H / 4 ? U2 : 0);
        Pixels[i] = FLinearColor(static_cast<float>(S) / 255.0f, 0.0f, 0.0f, 1.0f);
    }
    Fake->Records.Reset();
    for (int64 Frame = 0; Frame < 2; ++Frame)
    {
        Seg->Landed.Frame = Frame;
        Seg->Landed.Pixels = Pixels;
        Seg->Landed.Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000);
        FReadbackFrame Tick;
        Tick.Frame = Frame;
        Tick.TimingInfo = Seg->Landed.Timing;
        TestTrue(FString::Printf(TEXT("frame %lld gathered"), Frame), Seg->GetFramePipelineForTest().GatherAndSubmitFrame(Tick));
    }
    Seg->Landed.Frame = INDEX_NONE;
    TestEqual(TEXT("precondition: both frames in the worker, nothing emitted"), Fake->Records.Num(), 0);
    Seg->GetFramePipelineForTest().FlushFrameWorker();

    for (int64 Frame = 0; Frame < 2; ++Frame)
    {
        const FSnap& At = Frame == 0 ? AtCapture0 : AtCapture1;
        const FSensorOutputRecord* ClassRec = FindImage(*Fake, TEXT("raw"), Frame);
        const FSensorOutputRecord* InstRec = FindImage(*Fake, TEXT("raw_instance"), Frame);
        if (!TestTrue(FString::Printf(TEXT("frame %lld's class and instance images were emitted"), Frame),
            ClassRec && InstRec && ClassRec->Payload->GetLdr().Num() == W * H && InstRec->Payload->GetLdr().Num() == W * H)) { continue; }
        for (const uint8 S : { U, U2 })
        {
            const int32 i = S == U ? 0 : W * H / 2;
            const FColor WantClass(At.Class[S], At.Class[S], At.Class[S], 255);
            const FColor WantInst = At.Class[S] ? FColor(At.Class[S], 0, S, 255) : FColor(0, 0, 0, 255);
            TestEqual(FString::Printf(TEXT("frame %lld, number %d: the class of its own capture"), Frame, S),
                ClassRec->Payload->GetLdr()[i], WantClass);
            TestEqual(FString::Printf(TEXT("frame %lld, number %d: the instance of its own capture"), Frame, S),
                InstRec->Payload->GetLdr()[i], WantInst);
        }
    }
    Lifecycle->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerMapOrderTest,
    "RealisticSensors.Segmentation.OnWorker.InstanceMapAfterGatheredFrames", TestFlags)

bool FRSSegOnWorkerMapOrderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_worker_map_order"));
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, { Fake.Name }, OnWorkerFolder(TEXT("MapOrder")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Fake->Records.Reset();

    Seg->PerformCapture(SegWorkerTiming(0));
    Seg->Land(0);
    Seg->PerformCapture(SegWorkerTiming(1));   // gathers frame 0
    if (!TestTrue(TEXT("frame 0 finished computing"), WaitComputed(Seg))) { return false; }
    TestEqual(TEXT("precondition: frame 0 is in the worker, not emitted"), CountFrame(*Fake, 0), 0);

    // An event changes the records: a Manual sensor writes instance_map.json at once.
    AStaticMeshActor* Subject = SpawnTaggedSubject(Fx.World, TEXT("WorkerMapOrderSubject"));
    if (!TestNotNull(TEXT("the subject spawned"), Subject)) { return false; }
    Seg->RegisterInstanceActor(Subject);
    const int32 Map = LastSidecar(*Fake, TEXT("instance_map"));
    const int32 LastFrame0 = LastFrameRecord(*Fake, 0);
    TestTrue(TEXT("precondition: the event wrote instance_map.json"), Map != INDEX_NONE);
    TestEqual(TEXT("frame 0's four records were emitted"), CountFrame(*Fake, 0), 4);
    TestTrue(TEXT("...before the map, as the in-tick export had emitted them at the gather"), LastFrame0 != INDEX_NONE && LastFrame0 < Map);
    TestEqual(TEXT("nothing is left in the worker"), Seg->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerTeardownTest,
    "RealisticSensors.Segmentation.OnWorker.TeardownDeliversBeforeTheMap", TestFlags)

bool FRSSegOnWorkerTeardownTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_worker_teardown"));
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, { Fake.Name }, OnWorkerFolder(TEXT("Teardown")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Fake->Records.Reset();

    Seg->PerformCapture(SegWorkerTiming(0));
    Seg->Land(0);
    Seg->PerformCapture(SegWorkerTiming(1));   // gathers frame 0
    TestEqual(TEXT("precondition: frame 0 is in the worker, not emitted"), CountFrame(*Fake, 0), 0);

    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    TestFalse(TEXT("the sensor shut down"), Seg->IsInitialized());
    const int32 Map = LastSidecar(*Fake, TEXT("instance_map"));
    TestEqual(TEXT("its shutdown emitted frame 0's four records"), CountFrame(*Fake, 0), 4);
    TestTrue(TEXT("...before the final instance_map.json"), Map != INDEX_NONE && LastFrameRecord(*Fake, 0) < Map);
    TestEqual(TEXT("nothing is left in the worker"), Seg->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerSessionEndTest,
    "RealisticSensors.Segmentation.OnWorker.SessionEndDeliversEverything", TestFlags)

bool FRSSegOnWorkerSessionEndTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FEndCountingSink> Fake(TEXT("rs_test_seg_worker_session_end"));
    Fx.Controller->Sinks = { Fake.Name };
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, {}, FString(), /*bFakeSecondDraw*/ false, /*bLiveView*/ false, ESensorControlMode::Group);
    Seg->GetCommonSettings().bExportConfigMetadata = true;   // the session-end config, with its session_stats
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the session initialized the sensor, with a frame worker"),
        Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest() && Fake->Started.Num() == 1)) { return false; }
    const uint64 SessionKey = Fake->Started[0].SessionKey;

    Fx.Controller->CaptureNow();
    Fx.Controller->CaptureNow();
    TArray<int64> Frames;
    Seg->CapturedTimings.GetKeys(Frames);
    Frames.Sort();
    if (!TestEqual(TEXT("precondition: two frames captured"), Frames.Num(), 2)) { return false; }
    Seg->Land(Frames[0]);
    Fx.Controller->CaptureNow();   // gathers the first frame: it is in the worker
    Seg->CapturedTimings.GetKeys(Frames);
    Frames.Sort();
    TestEqual(TEXT("precondition: one frame gathered, still in the worker"), Seg->Gathered.Num(), 1);
    for (const int64 Frame : Frames) { Seg->Land(Frame); }   // the other two are still in the readback queue

    const int32 BeforeStop = Fake->Records.Num();
    Fx.Controller->StopCapturing();

    const int32 LastFrame = LastFrameRecord(*Fake);
    for (const int64 Frame : Frames)
    {
        const FSensorOutputRecord* Image = FindImage(*Fake, TEXT("raw"), Frame);
        if (TestNotNull(FString::Printf(TEXT("frame %lld was emitted"), Frame), Image))
        {
            TestEqual(FString::Printf(TEXT("frame %lld carries the session's key"), Frame), Image->SessionKey, SessionKey);
        }
    }
    // The session end's sidecars: the base's sensor_config.json (final session_stats), then segmentation's map and
    // its config restated with the map's counts. Every frame record comes before the FIRST of them, as the in-tick
    // export and the drain had emitted the frames before the base wrote its config.
    int32 FirstEndSidecar = INDEX_NONE;
    for (int32 i = BeforeStop; i < Fake->Records.Num() && FirstEndSidecar == INDEX_NONE; ++i)
    {
        if (!Fake->Records[i].HasFrame()) { FirstEndSidecar = i; }
    }
    const int32 Config = LastSidecar(*Fake, TEXT("sensor_config"));
    const int32 Map = LastSidecar(*Fake, TEXT("instance_map"));
    TestTrue(TEXT("precondition: the session has a key"), SessionKey != 0);
    TestTrue(TEXT("precondition: the session end wrote its config and its map"), Config >= BeforeStop && Map >= BeforeStop);
    TestTrue(TEXT("every frame record came before the session end's first sidecar (the base's sensor_config.json)"),
        LastFrame != INDEX_NONE && FirstEndSidecar > LastFrame);
    TestTrue(TEXT("...and before the sinks were told the session ended"), Fake->RecordsWhenEnded > LastFrame);
    if (Config != INDEX_NONE)
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        double Exported = -1.0;
        if (TestTrue(TEXT("the session-end config parses, with session_stats"),
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Fake->Records[Config].Payload->GetText()), Root)
            && Root.IsValid() && Root->TryGetObjectField(TEXT("session_stats"), Stats)))
        {
            (*Stats)->TryGetNumberField(TEXT("frames_exported"), Exported);
            TestEqual(TEXT("...counting all three frames exported"), static_cast<int64>(Exported), int64(3));
        }
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerSynchronousTest,
    "RealisticSensors.Segmentation.OnWorker.SynchronousDeliversInside", TestFlags)

bool FRSSegOnWorkerSynchronousTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_worker_sync"));
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, { Fake.Name }, OnWorkerFolder(TEXT("Synchronous")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Seg->bSynchronousFlushLands = true;
    Fake->Records.Reset();

    FSensorTimingInfo Timing = SegWorkerTiming(0);
    Timing.bSynchronous = true;
    Seg->PerformCapture(Timing);
    TestEqual(TEXT("the synchronous frame's four records are out when the capture returns"), CountFrame(*Fake, 0), 4);
    TestEqual(TEXT("nothing is left in the worker"), Seg->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerPathChangeTest,
    "RealisticSensors.Segmentation.OnWorker.PathChangeDeliversUnderOldPath", TestFlags)

bool FRSSegOnWorkerPathChangeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_worker_path"));
    const FString P1 = OnWorkerFolder(TEXT("PathBefore"));
    const FString P2 = OnWorkerFolder(TEXT("PathAfter"));
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, { Fake.Name }, P1);
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }
    Fake->Records.Reset();

    Seg->PerformCapture(SegWorkerTiming(0));
    Seg->Land(0);
    Seg->PerformCapture(SegWorkerTiming(1));   // gathers frame 0
    TestEqual(TEXT("precondition: frame 0 is in the worker, not emitted"), CountFrame(*Fake, 0), 0);

    Seg->GetCommonSettings().OutputPath = P2;
    Seg->OnExportPathChanged();
    TestEqual(TEXT("the path change emitted frame 0's four records first"), CountFrame(*Fake, 0), 4);
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        if (R.HasFrame() && R.FrameNumber == 0)
        {
            TestEqual(FString::Printf(TEXT("frame 0's '%s' record is stamped with the folder it was captured under"), *R.Channel),
                R.ExportBasePath, P1);
        }
    }
    TestEqual(TEXT("nothing is left in the worker"), Seg->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 0);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegOnWorkerDestroyedTest,
    "RealisticSensors.Segmentation.OnWorker.DestroyedMidCompute", TestFlags)

bool FRSSegOnWorkerDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_worker_destroyed"));
    UTestQueuedSegSensor* Seg = MakeWorkerSeg(Fx, { Fake.Name }, OnWorkerFolder(TEXT("Destroyed")));
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker, not begun play (no EndPlay at destruction)"),
        Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest() && !Seg->HasBegunPlay())) { return false; }
    const FRSFrameWorkerGateRef Release = Seg->HoldRelease;
    const FRSFrameWorkerGateRef Started = Seg->HoldStarted;
    const FRSFrameWorkerGateRef Finished = Seg->HoldFinished;
    ON_SCOPE_EXIT { Release->Open(); };
    Fake->Records.Reset();

    Seg->HoldFrame = 0;
    Seg->PerformCapture(SegWorkerTiming(0));
    Seg->Land(0);
    Seg->PerformCapture(SegWorkerTiming(1));   // gathers frame 0, held mid-compute
    if (!TestTrue(TEXT("frame 0 is mid-compute"), Started->Wait(SafetySeconds))) { return false; }

    TWeakObjectPtr<UTestQueuedSegSensor> Weak(Seg);
    Seg->DestroyComponent();
    Seg = nullptr;
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/ true);
    TestFalse(TEXT("the sensor was destroyed"), Weak.IsValid());
    TestEqual(TEXT("nothing of frame 0 was emitted"), CountFrame(*Fake, 0), 0);

    Release->Open();
    TestTrue(TEXT("the held computing finished on its own"), Finished->Wait(SafetySeconds));
    TestEqual(TEXT("still nothing emitted after it finished"), CountFrame(*Fake, 0), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
