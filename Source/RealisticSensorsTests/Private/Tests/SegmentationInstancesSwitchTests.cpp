// SegmentationInstancesSwitchTests.cpp — a segmentation sensor's files and records follow whether it READS instances
// (decided at its start: started with Config.bEnableInstanceOutput on), not its live switch (RS ADR-0052). The live
// switch decides only whether a frame is drawn with instances and its instance image written.
//
//   Segmentation.Instances.StartedOffSwitchedOnWritesNoMapAndSaysOff
//       a sensor started with instances off whose switch configure_sensor turns on (applied: code 0) draws at rest,
//       writes no instance image and no instance_map.json over a session's start and end, and its sensor_config.json
//       says instance_output_enabled false.
//   Segmentation.Instances.StartedOnSwitchedOffStillWritesItsFinalMap
//       a sensor started with instances on whose switch is turned off before its session ends still closes its records
//       and writes the session's final map (instance_method "stencil_draws"); its config says false then. Shut down
//       with the switch turned off after its last capture, its final map is written and its config states the switch
//       as last recorded (true), not the live one (false).
//   Segmentation.Instances.SpawnWhileSwitchedOffIsInTheMapWhenSwitchedOnAgain
//       a sensor started with instances on, switch off, an actor spawned and told of: switched on again, the next
//       frame's instance picture carries that actor's number, and the sensor's map holds every id of the picture.
//
// WHAT IS DRIVEN
// The real lifecycle (InitializeSensor, the session hooks called as a driver calls them, ShutdownSensor), the real
// capture and export; the class pass is UTestQueuedSegSensor's fake queue (TestPolledSensors.h). Every sink is a
// recording fake.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Segmentation.Instances;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "Api/SensorApiSubsystem.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 W = 8;
    constexpr int32 H = 2;

    FSensorTimingInfo SwitchTiming(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
    }

    /** A labelled actor (Tag) with one mesh. */
    UStaticMeshComponent* SpawnTagged(UWorld* World, const TCHAR* Tag)
    {
        AStaticMeshActor* A = World->SpawnActor<AStaticMeshActor>();
        if (!A) { return nullptr; }
        A->Tags.Add(FName(Tag));
        return A->GetStaticMeshComponent();
    }

    /** A Manual segmentation sensor on the fixture's host, its records to Sink only, config metadata on, frame metadata
     *  off, started with instance output bInstances; initialized. */
    UTestQueuedSegSensor* MakeSwitchSeg(RealisticSensorsTests::FControllerFixture& Fx, FName Sink, const TCHAR* Name, bool bInstances)
    {
        UTestQueuedSegSensor* Seg = NewObject<UTestQueuedSegSensor>(Fx.HostActor, FName(Name));
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { Sink };
        Common.OutputPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("SegInstancesSwitch") / Name);
        Common.bExportConfigMetadata = true;
        Common.bExportFrameMetadata = false;
        Seg->Config.bEnableInstanceOutput = bInstances;
        Seg->bFakeInstancePass = true;
        Seg->bEnableVisualizationRT = false;
        Seg->ImageWidth = W;
        Seg->ImageHeight = H;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();
        return Seg;
    }

    /** Land Frame, capture Next (its rendezvous gathers Frame), deliver. */
    void Deliver(UTestQueuedSegSensor* Seg, int64 Frame, int64 Next)
    {
        Seg->Land(Frame);
        Seg->PerformCapture(SwitchTiming(Next));
        Seg->GetFramePipelineForTest().FlushFrameWorker();
    }

    /** The sidecar records named Stem (instance_map, sensor_config) in Sink, in arrival order. */
    TArray<const FSensorOutputRecord*> Sidecars(const FRecordingSink& Sink, const TCHAR* Stem)
    {
        TArray<const FSensorOutputRecord*> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (!R.HasFrame() && R.FileStem == Stem) { Out.Add(&R); }
        }
        return Out;
    }

    TSharedPtr<FJsonObject> ParseText(const FSensorOutputRecord& R)
    {
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(R.Payload->GetText()), Root);
        return Root;
    }

    /** semantic_config.instance_output_enabled of the last sensor_config record in Sink: "true", "false" or "<none>". */
    FString LastInstanceOutputEnabled(const FRecordingSink& Sink)
    {
        const TArray<const FSensorOutputRecord*> Configs = Sidecars(Sink, TEXT("sensor_config"));
        if (Configs.Num() == 0) { return TEXT("<none>"); }
        const TSharedPtr<FJsonObject> Root = ParseText(*Configs.Last());
        const TSharedPtr<FJsonObject>* Semantic = nullptr;
        bool bValue = false;
        if (!Root.IsValid() || !Root->TryGetObjectField(TEXT("semantic_config"), Semantic)
            || !(*Semantic)->TryGetBoolField(TEXT("instance_output_enabled"), bValue))
        {
            return TEXT("<none>");
        }
        return bValue ? TEXT("true") : TEXT("false");
    }

    const FSensorOutputRecord* FindImage(const FRecordingSink& Sink, const TCHAR* Channel, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Channel, Frame](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == Channel && R.GetKind() == ESensorRecordKind::LdrImage;
        });
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInstancesStartedOffSwitchedOnTest,
    "RealisticSensors.Segmentation.Instances.StartedOffSwitchedOnWritesNoMapAndSaysOff", TestFlags)

bool FRSSegInstancesStartedOffSwitchedOnTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_switch_off_on"));
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api || !SpawnTagged(Fx.World, TEXT("RS_Seg=7"))) { AddError(TEXT("rig setup failed")); return false; }
    UTestQueuedSegSensor* Seg = MakeSwitchSeg(Fx, Fake.Name, TEXT("SegOffOn"), /*bInstances*/ false);
    if (!TestTrue(TEXT("precondition: started with instances off"), Seg->IsInitialized() && !Seg->Config.bEnableInstanceOutput)) { return false; }
    Fake->Records.Reset();

    // configure_sensor of the switch on a started sensor is applied (code 0).
    TSharedPtr<FJsonObject> Cfg = MakeShared<FJsonObject>();
    Cfg->SetBoolField(TEXT("Config.bEnableInstanceOutput"), true);
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("sensor_id"), FString::Printf(TEXT("%s::%s"), *Seg->GetOwner()->GetName(), *Seg->GetName()));
    P->SetObjectField(TEXT("config"), Cfg);
    int32 Code = -1;
    FString Msg;
    Api->InvokeMethod(TEXT("configure_sensor"), P, Code, Msg);
    TestEqual(FString::Printf(TEXT("configure_sensor of Config.bEnableInstanceOutput is applied (%s)"), *Msg), Code, 0);
    TestTrue(TEXT("...the switch is on"), Seg->Config.bEnableInstanceOutput);

    ISensorInterface* Life = Seg;
    Seg->PerformCapture(SwitchTiming(0));
    Life->OnRecordingSessionStarted();
    Deliver(Seg, 0, 1);
    Life->OnRecordingSessionEnded();

    TestEqual(TEXT("no instance_map.json over the session's start and end: it reads no instances"),
        Sidecars(*Fake, TEXT("instance_map")).Num(), 0);
    TestNotNull(TEXT("precondition: frame 0 was exported"), FindImage(*Fake, TEXT("raw"), 0));
    TestNull(TEXT("frame 0 has no instance image: drawn at rest"), FindImage(*Fake, TEXT("raw_instance"), 0));
    TestEqual(TEXT("sensor_config.json says instance_output_enabled false"), LastInstanceOutputEnabled(*Fake), FString(TEXT("false")));
    Life->ShutdownSensor();
    TestEqual(TEXT("...nor at its shutdown"), Sidecars(*Fake, TEXT("instance_map")).Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInstancesStartedOnSwitchedOffTest,
    "RealisticSensors.Segmentation.Instances.StartedOnSwitchedOffStillWritesItsFinalMap", TestFlags)

bool FRSSegInstancesStartedOnSwitchedOffTest::RunTest(const FString& Parameters)
{
    // A session's end with the switch off.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_switch_on_off"));
        if (!SpawnTagged(Fx.World, TEXT("RS_Seg=7"))) { AddError(TEXT("rig setup failed")); return false; }
        UTestQueuedSegSensor* Seg = MakeSwitchSeg(Fx, Fake.Name, TEXT("SegOnOff"), /*bInstances*/ true);
        if (!TestTrue(TEXT("precondition: started with instances on, one record"),
            Seg->IsInitialized() && Seg->GetInstanceMap().Num() == 1)) { return false; }
        ISensorInterface* Life = Seg;
        Life->OnRecordingSessionStarted();
        Seg->PerformCapture(SwitchTiming(0));
        Deliver(Seg, 0, 1);
        Seg->Config.bEnableInstanceOutput = false;   // a plain write, before the session's end
        Fake->Records.Reset();
        Life->OnRecordingSessionEnded();

        const TArray<const FSensorOutputRecord*> Maps = Sidecars(*Fake, TEXT("instance_map"));
        if (TestEqual(TEXT("the session's end writes its final map, the switch off"), Maps.Num(), 1))
        {
            const TSharedPtr<FJsonObject> Map = ParseText(*Maps[0]);
            FString Method;
            TestTrue(TEXT("...instance_method stencil_draws"),
                Map.IsValid() && Map->TryGetStringField(TEXT("instance_method"), Method) && Method == TEXT("stencil_draws"));
            const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
            bool bClosed = false;
            if (Map.IsValid() && Map->TryGetArrayField(TEXT("actors"), Actors) && Actors->Num() == 1)
            {
                const TArray<TSharedPtr<FJsonValue>>& Periods = (*Actors)[0]->AsObject()->GetArrayField(TEXT("periods"));
                double End = -1.0;
                bClosed = Periods.Num() == 1 && Periods[0]->AsObject()->TryGetNumberField(TEXT("end_frame"), End);
            }
            TestTrue(TEXT("...its actor's period closed (end_frame set)"), bClosed);
        }
        TestEqual(TEXT("its sensor_config.json at the end says instance_output_enabled false (the switch, recorded then)"),
            LastInstanceOutputEnabled(*Fake), FString(TEXT("false")));
        Life->ShutdownSensor();
    }

    // A shutdown with the switch turned off after the last capture: the switch as last recorded, not the live one.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_switch_on_off_teardown"));
        if (!SpawnTagged(Fx.World, TEXT("RS_Seg=7"))) { AddError(TEXT("rig setup failed")); return false; }
        UTestQueuedSegSensor* Seg = MakeSwitchSeg(Fx, Fake.Name, TEXT("SegOnOffTeardown"), /*bInstances*/ true);
        if (!TestTrue(TEXT("precondition: started with instances on"), Seg->IsInitialized())) { return false; }
        Seg->PerformCapture(SwitchTiming(0));   // records the switch: on
        Seg->Config.bEnableInstanceOutput = false;   // after the last capture
        Fake->Records.Reset();
        static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
        TestEqual(TEXT("the shutdown writes the final map"), Sidecars(*Fake, TEXT("instance_map")).Num(), 1);
        TestEqual(TEXT("...and sensor_config.json states the switch as last recorded (true), not the live one (false)"),
            LastInstanceOutputEnabled(*Fake), FString(TEXT("true")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInstancesSpawnWhileOffTest,
    "RealisticSensors.Segmentation.Instances.SpawnWhileSwitchedOffIsInTheMapWhenSwitchedOnAgain", TestFlags)

bool FRSSegInstancesSpawnWhileOffTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_switch_spawn"));
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    UStaticMeshComponent* First = Fx.World ? SpawnTagged(Fx.World, TEXT("RS_Seg=7")) : nullptr;
    if (!WS || !First) { AddError(TEXT("rig setup failed")); return false; }
    UTestQueuedSegSensor* Seg = MakeSwitchSeg(Fx, Fake.Name, TEXT("SegSpawn"), /*bInstances*/ true);
    if (!TestTrue(TEXT("precondition: started with instances on"), Seg->IsInitialized())) { return false; }

    Seg->Config.bEnableInstanceOutput = false;
    UStaticMeshComponent* Late = SpawnTagged(Fx.World, TEXT("RS_Seg=8"));
    if (!Late) { AddError(TEXT("could not spawn")); return false; }
    Seg->RescanActor(Late->GetOwner());   // the route the world's spawn dispatch takes
    Seg->Config.bEnableInstanceOutput = true;

    const uint32 FirstNumber = WS->InstanceIDOfMesh(First);
    const uint32 LateNumber = WS->InstanceIDOfMesh(Late);
    if (!TestTrue(FString::Printf(TEXT("precondition: the world numbered both meshes below 256 (%u, %u), one draw"), FirstNumber, LateNumber),
        FirstNumber != 0 && LateNumber != 0 && FirstNumber < 256 && LateNumber < 256 && WS->InstanceDraws() == 1)) { return false; }
    Seg->StencilPattern = { 0, static_cast<uint8>(FirstNumber), static_cast<uint8>(LateNumber) };
    Fake->Records.Reset();
    Seg->PerformCapture(SwitchTiming(0));
    Deliver(Seg, 0, 1);

    const FSensorOutputRecord* Inst = FindImage(*Fake, TEXT("raw_instance"), 0);
    if (!TestTrue(TEXT("the frame after the switch-on has its instance image"), Inst && Inst->Payload->GetLdr().Num() == W * H)) { return false; }
    TSet<uint32> Ids;
    for (const FColor& Px : Inst->Payload->GetLdr())
    {
        const uint32 Id = static_cast<uint32>(Px.G) * 256 + Px.B;
        if (Id != 0) { Ids.Add(Id); }
    }
    TestTrue(TEXT("precondition: the picture carries the late actor's number"), Ids.Contains(LateNumber));
    for (const uint32 Id : Ids)
    {
        TestTrue(FString::Printf(TEXT("id %u of the picture is in the sensor's map"), Id), Seg->GetInstanceMap().Contains(Id));
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
