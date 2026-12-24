// SegmentationFrameTablesTests.cpp — a segmentation frame is decoded with the lookup tables in force when it
// was CAPTURED, not with the ones in force when its readback lands and it is exported, ticks later.
//
// PURPOSE
// A frame drawn with instances (RS ADR-0052) holds in its class pass the low byte of each pixel's instance number. The
// frame's tables turn it into the frame's images: the world's instance tables (each number's class,
// USensorWorldSubsystem::GetInstanceTables) and the palette colour of each class (ClassColorLUT). A tracked actor's
// release (untag, destroy, reclassify) and its registration (a spawn) change the numbers, while frames rendered before
// the change are still in flight in the readback queue (3 to 4 ticks measured, RS AGENTS.md "Timing model"). Read at
// export, those tables would decode such a frame with the meanings the scene had AFTER it was rendered: a released
// actor's pixels would read as unlabelled — plausible output, wrong data (testbed plan perf 3d, step 1: "segmentation
// table timing").
//
//   Segmentation.FrameTables.ReleaseInFlight
//       An actor tagged class 7 is registered (instance number N, one draw); frame 0 is CAPTURED (PerformCapture);
//       the actor is then untagged and rescanned (its number given back) and the palette colour of class 7 is
//       changed by hand; then frame 0 lands and is exported (gathered, computed on the frame worker, delivered). Its N
//       pixels must decode as at capture: class 7, the colour class 7 had at capture, instance (7, 0, N).
//       The colour change is made by hand: today only InitializeSensor rebuilds that table (the FIXME on
//       USemanticSegmentationSensor::Config), so it is the pin for the day a palette can change mid-session.
//   Segmentation.FrameTables.SpawnInFlight
//       Frame 0 is CAPTURED with no tagged actor; then an actor tagged class 7 spawns and is rescanned (the
//       subsystem's spawn path), which hands out number N; then frame 0 is exported with N in its pixels. They must
//       decode with the capture-time tables, where N named nothing: class 0, class 0's colour, no instance.
//
// WHAT IS DRIVEN
// The real capture (PerformCapture on an initialized sensor, which runs RecordFrameSettings and the passes)
// and the real export (the gather, run through the base's test seam GatherAndSubmitFrame, which takes the
// frame's capture-time settings as the rendezvous export does, then the frame worker and the delivery). The one seam is the class pass's POLL
// (UTestPolledSegSensor, TestPolledSensors.h): under -nullrhi no readback lands, so the test hands back frame
// 0's pixels itself, after the change. The release and the spawn go through RescanActor, the path the world
// subsystem's tag-change and deferred spawn dispatch take.
//
// MUTATION THIS MUST FAIL: the tables read at export instead of taken at capture. Both tests were red on RS
// 330c4042, which read them there (then on the one-draw kind's per-actor numbers, deleted by RS ADR-0052).
//
// Under -nullrhi every capture's readback enqueue is refused ("No render target resource"): the fixture's,
// not a finding (TestNullRhiReadback.h). The frame is exported through the seam regardless.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp. Substitute the filter
//   RealisticSensors.Segmentation.FrameTables.

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "../TestNullRhiReadback.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Core/SensorOutput.h"
#include "Engine/StaticMeshActor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 TablesW = 16, TablesH = 16;
    constexpr uint8 TablesClass = 7;

    /** A segmentation sensor with instances on the fixture's host, Manual, its outputs to Sink only. Not
     *  initialized: the caller decides what is in the world first. */
    UTestPolledSegSensor* MakeTablesSensor(RealisticSensorsTests::FControllerFixture& Fx, FName Sink)
    {
        UTestPolledSegSensor* Seg = NewObject<UTestPolledSegSensor>(Fx.HostActor);
        Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Seg->GetCommonSettings().Sinks = { Sink };
        Seg->GetCommonSettings().OutputPath = TEXT("RealisticSensorsTests/SegFrameTables");
        Seg->GetCommonSettings().bExportConfigMetadata = false;
        Seg->GetCommonSettings().bExportFrameMetadata = false;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->ImageWidth = TablesW;
        Seg->ImageHeight = TablesH;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        return Seg;
    }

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

    /** The class pass of a frame: the first half of the pixels hold stencil A, the next quarter stencil B,
     *  the rest 0 (the material writes stencil / 255 to R; with instances, the low byte of each number). */
    TArray<FLinearColor> TablesPixels(uint8 A, uint8 B)
    {
        TArray<FLinearColor> Pixels;
        Pixels.SetNumUninitialized(TablesW * TablesH);
        for (int32 i = 0; i < Pixels.Num(); ++i)
        {
            const uint8 S = i < 128 ? A : (i < 192 ? B : 0);
            Pixels[i] = FLinearColor(static_cast<float>(S) / 255.0f, 0.0f, 0.0f, 1.0f);
        }
        return Pixels;
    }

    /** The one LDR image record of Channel for Frame, or null. */
    const FSensorOutputRecord* FindTablesImage(const RealisticSensorsTests::FRecordingSink& Sink, const FString& Channel, int64 Frame)
    {
        for (const FSensorOutputRecord* R : Sink.Frames(Channel))
        {
            if (R->FrameNumber == Frame && R->GetKind() == ESensorRecordKind::LdrImage) { return R; }
        }
        return nullptr;
    }

    /** What the frame's pixels [Begin, End) of Channel must be: Want. Errors name the first mismatch;
     *  the count is tested to be 0. */
    void ExpectPixels(FAutomationTestBase& Test, const RealisticSensorsTests::FRecordingSink& Sink, const TCHAR* Channel,
        int32 Begin, int32 End, const FColor& Want, const TCHAR* What)
    {
        const FSensorOutputRecord* Rec = FindTablesImage(Sink, Channel, 0);
        if (!Test.TestTrue(FString::Printf(TEXT("frame 0's '%s' record was emitted"), Channel),
                Rec && Rec->Payload->GetLdr().Num() == TablesW * TablesH))
        {
            return;
        }
        const TArray<FColor>& Px = Rec->Payload->GetLdr();
        int32 Wrong = 0;
        for (int32 i = Begin; i < End; ++i)
        {
            if (Px[i] != Want)
            {
                if (Wrong == 0)
                {
                    Test.AddError(FString::Printf(TEXT("%s: '%s' pixel %d = %s, want %s"), What, Channel, i,
                        *Px[i].ToString(), *Want.ToString()));
                }
                ++Wrong;
            }
        }
        Test.TestEqual(FString::Printf(TEXT("%s: wrong '%s' pixels"), What, Channel), Wrong, 0);
    }

    /** Frame 0 lands now (the seam) and the rendezvous's callback gathers it on a later tick (frame 3); the frame
     *  worker computes it and it is delivered. */
    void ExportFrame0Now(UTestPolledSegSensor* Seg, const FSensorTimingInfo& CaptureTiming, uint8 A, uint8 B)
    {
        Seg->Landed.Frame = 0;
        Seg->Landed.Pixels = TablesPixels(A, B);
        Seg->Landed.Timing = CaptureTiming;
        FReadbackFrame Tick;
        Tick.Frame = 0;
        Tick.TimingInfo = FSensorTimingInfo::AtCapture(3, 1.1, CaptureTiming.CaptureEndNs);
        // With the settings its capture recorded, as the rendezvous export takes them (the base's test seam).
        Seg->GetFramePipelineForTest().GatherAndSubmitFrame(Tick);
        Seg->GetFramePipelineForTest().FlushFrameWorker();
        // Nothing else may land frame 0 again (a real readback on a GPU, a drain at shutdown).
        Seg->Landed.Frame = INDEX_NONE;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegFrameTablesReleaseInFlightTest,
    "RealisticSensors.Segmentation.FrameTables.ReleaseInFlight",
    TestFlags)

bool FRSSegFrameTablesReleaseInFlightTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_tables_release"));

    AStaticMeshActor* Subject = SpawnTaggedSubject(Fx.World, TEXT("TablesReleaseSubject"));
    if (!TestNotNull(TEXT("the subject spawned"), Subject)) { return false; }
    UStaticMeshComponent* Mesh = Subject->GetStaticMeshComponent();
    UTestPolledSegSensor* Seg = MakeTablesSensor(Fx, Fake.Name);
    ISensorInterface* Lifecycle = Seg;
    Lifecycle->InitializeSensor();
    if (!TestTrue(TEXT("precondition: initialized under this RHI"), Seg->IsInitialized())) { return false; }

    USensorWorldSubsystem* Recorder = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    const uint32 Instance = Recorder->InstanceIDOfMesh(Mesh);
    if (!TestTrue(FString::Printf(TEXT("precondition: numbered (got %u) below 256, one draw"), Instance),
            Instance != 0 && Instance < 256 && Recorder->InstanceDraws() == 1))
    {
        Lifecycle->ShutdownSensor();
        return false;
    }
    const uint8 N = static_cast<uint8>(Instance);
    const FColor ColourAtCapture = Seg->ClassColorLUT[TablesClass];

    // Frame 0 is captured while the actor is registered: its pixels carry N.
    const FSensorTimingInfo Capture0 = FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE);
    TestTrue(TEXT("frame 0 captured"), Seg->PerformCapture(Capture0));

    // While frame 0 is in flight: the actor is released, and the colour of its class changes.
    Subject->Tags.RemoveAll([](const FName& T) { return T.ToString().StartsWith(TEXT("RS_Seg")); });
    Seg->RescanActor(Subject);
    TestEqual(TEXT("precondition: the release gave N back in the live tables"),
        static_cast<int32>(Recorder->GetInstanceTables()->ClassOfInstance.IsValidIndex(N) ? Recorder->GetInstanceTables()->ClassOfInstance[N] : 0), 0);
    const FColor ColourAfter(ColourAtCapture.R ^ 0x55, ColourAtCapture.G ^ 0x55, ColourAtCapture.B ^ 0x55, 255);
    Seg->ClassColorLUT[TablesClass] = ColourAfter;

    Fake->Records.Reset();
    ExportFrame0Now(Seg, Capture0, /*A*/ N, /*B*/ 0);

    const FColor Class7(TablesClass, TablesClass, TablesClass, 255);
    const FColor Instance7(TablesClass, 0, N, 255);
    ExpectPixels(*this, *Fake, TEXT("raw"), 0, 128, Class7, TEXT("the released actor's pixels: its class at capture"));
    ExpectPixels(*this, *Fake, TEXT("raw_instance"), 0, 128, Instance7, TEXT("the released actor's pixels: its instance at capture"));
    ExpectPixels(*this, *Fake, TEXT("raw_colorized"), 0, 128, ColourAtCapture, TEXT("the released actor's pixels: the class colour at capture"));
    ExpectPixels(*this, *Fake, TEXT("raw"), 128, TablesW * TablesH, FColor(0, 0, 0, 255), TEXT("unlabelled pixels: class 0"));

    Lifecycle->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegFrameTablesSpawnInFlightTest,
    "RealisticSensors.Segmentation.FrameTables.SpawnInFlight",
    TestFlags)

bool FRSSegFrameTablesSpawnInFlightTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_tables_spawn"));

    UTestPolledSegSensor* Seg = MakeTablesSensor(Fx, Fake.Name);
    ISensorInterface* Lifecycle = Seg;
    Lifecycle->InitializeSensor();
    if (!TestTrue(TEXT("precondition: initialized under this RHI"), Seg->IsInitialized())) { return false; }
    USensorWorldSubsystem* Recorder = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    TestEqual(TEXT("precondition: no instance numbered at capture"), Recorder->GetInstanceTables()->ClassOfInstance.Num(), 1);

    // Frame 0 is captured before the actor exists.
    const FSensorTimingInfo Capture0 = FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE);
    TestTrue(TEXT("frame 0 captured"), Seg->PerformCapture(Capture0));
    const FColor CaptureColourOf[2] = { Seg->ClassColorLUT[0], Seg->ClassColorLUT[TablesClass] };

    // While frame 0 is in flight the actor spawns and is registered (the subsystem's deferred spawn path).
    AStaticMeshActor* Subject = SpawnTaggedSubject(Fx.World, TEXT("TablesSpawnSubject"));
    if (!TestNotNull(TEXT("the subject spawned"), Subject))
    {
        Lifecycle->ShutdownSensor();
        return false;
    }
    Seg->RescanActor(Subject);
    const uint32 Instance = Recorder->InstanceIDOfMesh(Subject->GetStaticMeshComponent());
    if (!TestTrue(FString::Printf(TEXT("precondition: numbered (got %u) below 256"), Instance), Instance != 0 && Instance < 256))
    {
        Lifecycle->ShutdownSensor();
        return false;
    }
    const uint8 N = static_cast<uint8>(Instance);

    Fake->Records.Reset();
    ExportFrame0Now(Seg, Capture0, /*A*/ N, /*B*/ 0);

    // At capture N named no mesh: it decodes as unlabelled, with no instance, coloured as class 0.
    ExpectPixels(*this, *Fake, TEXT("raw"), 0, 128, FColor(0, 0, 0, 255), TEXT("N's pixels: unlabelled at capture"));
    ExpectPixels(*this, *Fake, TEXT("raw_instance"), 0, 128, FColor(0, 0, 0, 255), TEXT("N's pixels: no instance at capture"));
    ExpectPixels(*this, *Fake, TEXT("raw_colorized"), 0, 128, CaptureColourOf[0], TEXT("N's pixels: class 0's colour"));
    ExpectPixels(*this, *Fake, TEXT("raw_colorized"), 192, TablesW * TablesH, CaptureColourOf[0], TEXT("unlabeled pixels: class 0's colour"));

    Lifecycle->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
