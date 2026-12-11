// Lifecycle dispatch reaches every sensor that has begun play, whichever mode drives its
// captures.
//
// PURPOSE
// USensorWorldSubsystem tells tag-aware sensors about a late spawn (RescanActor, deferred one
// tick), a tag mutation (RescanActor, synchronous) and a destroyed actor (OnActorRemoved). It
// told only the sensors it DRIVES (World): a Group sensor (a USensorController's)
// and a Manual one never register with it, so a late spawn's RS_* tags were never read by them.
// The subsystem now keeps a list of every sensor in the world (WorldSensors), entered at BeginPlay
// through FSensorInterfaceUtils::RegisterSensorWithControllers and nowhere else (testbed 2.1c D1);
// ERescanPolicy is the one opt-out.
//
//   Lifecycle.Dispatch.SpawnReachesGroupSensor      a Group sensor is rescanned for a late spawn
//   Lifecycle.Dispatch.SpawnReachesManualSensor     a Manual one too
//   Lifecycle.Dispatch.WorldSensorExactlyOnce       a World sensor: once, not twice; the
//                                                   recorder's own RegisterSensor / UnregisterSensor
//                                                   neither enter nor leave the world's list
//   Lifecycle.Dispatch.ManualPolicyOptsOut          RescanPolicy Manual: nothing, in any mode
//   Lifecycle.Dispatch.DestroyReachesGroupSensor    OnActorRemoved reaches a Group sensor
//   Lifecycle.Dispatch.EndPlayLeavesList            after EndPlay's unregister, or destruction:
//                                                   no dispatch, no stale pointer
//   Lifecycle.Dispatch.ModeChangeKeepsOneEntry      SetControlMode neither drops nor duplicates
//   Lifecycle.Dispatch.UninitializedIsDispatched    initialized or not, as World sensors always were
//
// The explicit whole-world rescans do the whole job too, for every sensor:
//
//   Lifecycle.Rescan.WorldReachesEverySensor        rescan_world: Rescan() on a Group and a Manual
//                                                   sensor, on a World one exactly
//                                                   once, whatever the RescanPolicy; the RPC reply
//                                                   counts what was rescanned
//   Lifecycle.Rescan.ControllerRunsThermalTagPass   rescan_controller: the thermal tag pass runs
//                                                   before the controller's sensors are rescanned
//
// The -nullrhi fixture world never begins play, so each test runs what a sensor's BeginPlay /
// EndPlay run: FSensorInterfaceUtils::RegisterSensorWithControllers / UnregisterSensorFromControllers.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Lifecycle.Dispatch; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalObjectComponent.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A sensor on the fixture's host that has "begun play" in Mode and is initialized. */
    UTestSensor* BegunSensor(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name,
                             ESensorControlMode Mode, ERescanPolicy Policy = ERescanPolicy::Subsystem,
                             bool bInitialize = true)
    {
        UTestSensor* S = NewObject<UTestSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().RescanPolicy = Policy;
        S->GetCommonSettings().bExportConfigMetadata = false;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        FSensorInterfaceUtils::RegisterSensorWithControllers(S);
        if (bInitialize) { S->InitializeSensor(); }
        return S;
    }

    int32 CountOf(const TArray<const AActor*>& Seen, const AActor* Actor)
    {
        int32 N = 0;
        for (const AActor* A : Seen) { N += (A == Actor) ? 1 : 0; }
        return N;
    }

    /** Spawn an actor and run the tick that dispatches its deferred rescan. */
    AActor* SpawnLate(RealisticSensorsTests::FControllerFixture& Fx)
    {
        AActor* Late = Fx.World->SpawnActor<AActor>();
        RealisticSensorsTests::TickWorld(Fx.World, 0.016f);
        return Late;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleSpawnReachesGroupTest,
    "RealisticSensors.Lifecycle.Dispatch.SpawnReachesGroupSensor", TestFlags)

bool FRSLifecycleSpawnReachesGroupTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = BegunSensor(Fx, TEXT("GroupCam"), ESensorControlMode::Group);
    TestEqual(TEXT("precondition: its controller holds it"), Fx.Controller->GetSensorCount(), 1);
    const AActor* Late = SpawnLate(Fx);
    TestEqual(TEXT("a Group sensor is rescanned for an actor spawned after BeginPlay"),
        CountOf(S->RescannedActors, Late), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleSpawnReachesManualTest,
    "RealisticSensors.Lifecycle.Dispatch.SpawnReachesManualSensor", TestFlags)

bool FRSLifecycleSpawnReachesManualTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = BegunSensor(Fx, TEXT("ManualCam"), ESensorControlMode::Manual);
    const AActor* Late = SpawnLate(Fx);
    TestEqual(TEXT("a Manual sensor is rescanned for an actor spawned after BeginPlay"),
        CountOf(S->RescannedActors, Late), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleWorldExactlyOnceTest,
    "RealisticSensors.Lifecycle.Dispatch.WorldSensorExactlyOnce", TestFlags)

bool FRSLifecycleWorldExactlyOnceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    UTestSensor* W = BegunSensor(Fx, TEXT("WorldCam"), ESensorControlMode::World);
    // Registered a second time with the recorder, directly: still one entry.
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(W));
    TestEqual(TEXT("precondition: the world subsystem drives it"), WS->GetSensorCount(), 1);
    TestEqual(TEXT("one entry in the world's list"), WS->GetWorldSensorCount(), 1);

    // ONE way in (testbed 2.1c D1): the recorder's RegisterSensor joins the recorder only, and its
    // UnregisterSensor leaves the recorder only — the world's list is RegisterSensorWithControllers'.
    {
        UTestSensor* Direct = Fx.SpawnSensorOnHost(ESensorControlMode::World);
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Direct));
        TestEqual(TEXT("registered with the recorder directly: a member"), WS->GetSensorCount(), 2);
        TestEqual(TEXT("...but not in the world's list"), WS->GetWorldSensorCount(), 1);
        WS->UnregisterSensor(TScriptInterface<ISensorInterface>(W));
        TestEqual(TEXT("unregistered from the recorder directly: still in the world's list"), WS->GetWorldSensorCount(), 1);
        WS->UnregisterSensor(TScriptInterface<ISensorInterface>(Direct));
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(W));
        TestEqual(TEXT("precondition: the recorder holds the World sensor again, alone"), WS->GetSensorCount(), 1);
    }

    AActor* Late = SpawnLate(Fx);
    TestEqual(TEXT("a World sensor is rescanned exactly once"), CountOf(W->RescannedActors, Late), 1);

    WS->NotifyActorMutated(Late);   // what set_actor_tags does
    TestEqual(TEXT("a tag mutation rescans it once more"), CountOf(W->RescannedActors, Late), 2);
    Late->Destroy();
    TestEqual(TEXT("its destruction is dispatched exactly once"), CountOf(W->RemovedActors, Late), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleManualPolicyOptsOutTest,
    "RealisticSensors.Lifecycle.Dispatch.ManualPolicyOptsOut", TestFlags)

bool FRSLifecycleManualPolicyOptsOutTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    UTestSensor* Out[] = {
        BegunSensor(Fx, TEXT("OutWorld"),  ESensorControlMode::World,  ERescanPolicy::Manual),
        BegunSensor(Fx, TEXT("OutGroup"),  ESensorControlMode::Group,  ERescanPolicy::Manual),
        BegunSensor(Fx, TEXT("OutManual"), ESensorControlMode::Manual, ERescanPolicy::Manual),
    };
    // Positive control: the same events DO reach a Subsystem-policy sensor in this world.
    UTestSensor* In = BegunSensor(Fx, TEXT("In"), ESensorControlMode::Group);

    AActor* Late = SpawnLate(Fx);
    WS->NotifyActorMutated(Late);
    Late->Destroy();
    TestEqual(TEXT("control: the Subsystem-policy sensor was rescanned (spawn + mutation)"),
        CountOf(In->RescannedActors, Late), 2);
    TestEqual(TEXT("control: ...and told of the destruction"), CountOf(In->RemovedActors, Late), 1);
    for (const UTestSensor* S : Out)
    {
        TestEqual(FString::Printf(TEXT("%s: RescanPolicy Manual receives no rescan"), *S->GetName()),
            S->RescannedActors.Num(), 0);
        TestEqual(FString::Printf(TEXT("%s: ...and no removal"), *S->GetName()), S->RemovedActors.Num(), 0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleDestroyReachesGroupTest,
    "RealisticSensors.Lifecycle.Dispatch.DestroyReachesGroupSensor", TestFlags)

bool FRSLifecycleDestroyReachesGroupTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = BegunSensor(Fx, TEXT("GroupCam"), ESensorControlMode::Group);
    AActor* Late = SpawnLate(Fx);
    Late->Destroy();
    TestEqual(TEXT("a Group sensor is told an actor was destroyed"), CountOf(S->RemovedActors, Late), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleEndPlayLeavesListTest,
    "RealisticSensors.Lifecycle.Dispatch.EndPlayLeavesList", TestFlags)

bool FRSLifecycleEndPlayLeavesListTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    UTestSensor* Ended = BegunSensor(Fx, TEXT("Ended"), ESensorControlMode::Group);
    UTestSensor* Gone  = BegunSensor(Fx, TEXT("Gone"),  ESensorControlMode::Manual);
    UTestSensor* Stays = BegunSensor(Fx, TEXT("Stays"), ESensorControlMode::Manual);
    TestEqual(TEXT("precondition: three entries in the world's list"), WS->GetWorldSensorCount(), 3);

    FSensorInterfaceUtils::UnregisterSensorFromControllers(Ended);   // what its EndPlay does
    // Destroyed with NO EndPlay (the fixture world never began play, so DestroyComponent runs
    // none): only the weak reference can drop it.
    Gone->DestroyComponent();
    Gone->MarkAsGarbage();
    TestEqual(TEXT("the ended and the destroyed sensor are no longer counted"), WS->GetWorldSensorCount(), 1);

    AActor* Late = SpawnLate(Fx);
    Late->Destroy();
    TestEqual(TEXT("no rescan after EndPlay"), Ended->RescannedActors.Num(), 0);
    TestEqual(TEXT("no removal after EndPlay"), Ended->RemovedActors.Num(), 0);
    TestEqual(TEXT("the surviving sensor was still rescanned"), CountOf(Stays->RescannedActors, Late), 1);
    TestEqual(TEXT("...and told of the destruction"), CountOf(Stays->RemovedActors, Late), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleModeChangeTest,
    "RealisticSensors.Lifecycle.Dispatch.ModeChangeKeepsOneEntry", TestFlags)

bool FRSLifecycleModeChangeTest::RunTest(const FString& Parameters)
{
    // SetControlMode re-registers only a sensor that HasBegunPlay, which the fixture world's
    // never has — so this runs the sequence it runs: unregister, set the mode, register.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    UTestSensor* S = BegunSensor(Fx, TEXT("Switching"), ESensorControlMode::World);
    const ESensorControlMode Modes[] = { ESensorControlMode::Group, ESensorControlMode::Manual,
                                         ESensorControlMode::World };
    for (const ESensorControlMode Mode : Modes)
    {
        FSensorInterfaceUtils::UnregisterSensorFromControllers(S);
        TestEqual(TEXT("unregistered: not in the world's list"), WS->GetWorldSensorCount(), 0);
        S->GetCommonSettings().ControlMode = Mode;
        FSensorInterfaceUtils::RegisterSensorWithControllers(S);
        TestEqual(FString::Printf(TEXT("%s: one entry in the world's list"), *UEnum::GetValueAsString(Mode)),
            WS->GetWorldSensorCount(), 1);
        const AActor* Late = SpawnLate(Fx);
        TestEqual(FString::Printf(TEXT("%s: rescanned exactly once"), *UEnum::GetValueAsString(Mode)),
            CountOf(S->RescannedActors, Late), 1);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleUninitializedDispatchedTest,
    "RealisticSensors.Lifecycle.Dispatch.UninitializedIsDispatched", TestFlags)

bool FRSLifecycleUninitializedDispatchedTest::RunTest(const FString& Parameters)
{
    // A World sensor was always dispatched to whether initialized or not, and its init scan is
    // not a substitute (thermal scans only when its bAutoLabelOnInit is set; thermal's
    // OnActorRemoved removes the actor's level unconditionally). Group and Manual get the same.
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Sensors[] = {
        BegunSensor(Fx, TEXT("NotYetWorld"),  ESensorControlMode::World,  ERescanPolicy::Subsystem, /*bInitialize*/ false),
        BegunSensor(Fx, TEXT("NotYetGroup"),  ESensorControlMode::Group,  ERescanPolicy::Subsystem, /*bInitialize*/ false),
        BegunSensor(Fx, TEXT("NotYetManual"), ESensorControlMode::Manual, ERescanPolicy::Subsystem, /*bInitialize*/ false),
    };
    AActor* Late = SpawnLate(Fx);
    Late->Destroy();
    for (const UTestSensor* S : Sensors)
    {
        TestFalse(FString::Printf(TEXT("%s: precondition: not initialized"), *S->GetName()), S->IsInitialized());
        TestEqual(FString::Printf(TEXT("%s: an uninitialized sensor is rescanned for a late spawn"), *S->GetName()),
            CountOf(S->RescannedActors, Late), 1);
        TestEqual(FString::Printf(TEXT("%s: ...and told of its destruction"), *S->GetName()),
            CountOf(S->RemovedActors, Late), 1);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleRescanWorldEverySensorTest,
    "RealisticSensors.Lifecycle.Rescan.WorldReachesEverySensor", TestFlags)

bool FRSLifecycleRescanWorldEverySensorTest::RunTest(const FString& Parameters)
{
    // rescan_world rescanned only the sensors the world subsystem DRIVES, while its thermal tag
    // pass ran for the whole world: in a project whose sensors are all Group or Manual the
    // registry changed and no sensor re-read it (reply: sensors_rescanned 0, success).
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    UTestSensor* Sensors[] = {
        BegunSensor(Fx, TEXT("RescanGroup"),    ESensorControlMode::Group),
        BegunSensor(Fx, TEXT("RescanManual"),   ESensorControlMode::Manual),
        BegunSensor(Fx, TEXT("RescanWorld"),    ESensorControlMode::World),
        // An explicit request: RescanPolicy is the opt-out of the AUTOMATIC dispatch only.
        BegunSensor(Fx, TEXT("RescanOptOut"),   ESensorControlMode::Group, ERescanPolicy::Manual),
    };
    // Through the one way in a second time (a sensor's BeginPlay twice): still rescanned once.
    FSensorInterfaceUtils::RegisterSensorWithControllers(Sensors[2]);
    TestEqual(TEXT("precondition: four entries in the world's list"), WS->GetWorldSensorCount(), 4);

    WS->RescanAllSensors();
    for (const UTestSensor* S : Sensors)
    {
        TestEqual(FString::Printf(TEXT("%s: rescanned exactly once by RescanAllSensors"), *S->GetName()), S->RescanCount, 1);
    }

    int32 Code = 0; FString Msg;
    const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("rescan_world"), nullptr, Code, Msg);
    if (!TestTrue(FString::Printf(TEXT("rescan_world succeeds (%d %s)"), Code, *Msg), R.IsValid())) { return false; }
    double Count = -1.0;
    R->TryGetNumberField(TEXT("sensors_rescanned"), Count);
    TestEqual(TEXT("rescan_world: sensors_rescanned counts every sensor it rescanned"), static_cast<int32>(Count), 4);
    for (const UTestSensor* S : Sensors)
    {
        TestEqual(FString::Printf(TEXT("%s: rescanned once more by the rescan_world RPC"), *S->GetName()), S->RescanCount, 2);
    }

    // A sensor that left (EndPlay) is neither rescanned nor counted.
    FSensorInterfaceUtils::UnregisterSensorFromControllers(Sensors[1]);
    const TSharedPtr<FJsonObject> R2 = Api->InvokeMethod(TEXT("rescan_world"), nullptr, Code, Msg);
    if (!TestTrue(TEXT("rescan_world succeeds again"), R2.IsValid())) { return false; }
    R2->TryGetNumberField(TEXT("sensors_rescanned"), Count);
    TestEqual(TEXT("rescan_world: a sensor that ended play is not counted"), static_cast<int32>(Count), 3);
    TestEqual(TEXT("...nor rescanned"), Sensors[1]->RescanCount, 2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleRescanControllerThermalTagsTest,
    "RealisticSensors.Lifecycle.Rescan.ControllerRunsThermalTagPass", TestFlags)

bool FRSLifecycleRescanControllerThermalTagsTest::RunTest(const FString& Parameters)
{
    // rescan_world synthesises thermal components from RS_Thermal* tags BEFORE its sensors rescan
    // (they read the components). rescan_controller skipped that pass, so a tag written directly
    // (Blueprint, C++) was not seen by a controller's thermal sensor however often it rescanned.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    UTestSensor* Mine  = BegunSensor(Fx, TEXT("CtrlGroup"), ESensorControlMode::Group);
    UTestSensor* Other = BegunSensor(Fx, TEXT("NotMine"),   ESensorControlMode::Manual);
    TestEqual(TEXT("precondition: the controller holds its Group sensor only"), Fx.Controller->GetSensorCount(), 1);

    AActor* Tagged = Fx.World->SpawnActor<AActor>();
    RealisticSensorsTests::TickWorld(Fx.World, 0.016f);   // its late-spawn dispatch, before it is tagged
    Tagged->Tags.Add(FName(TEXT("RS_ThermalDynamic=30")));   // written directly: nothing observes it
    TestNull(TEXT("precondition: no thermal component yet"), Tagged->FindComponentByClass<UThermalObjectComponent>());

    int32 Code = 0; FString Msg;
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("actor_id"), Fx.HostActor->GetName());
    const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("rescan_controller"), P, Code, Msg);
    if (!TestTrue(FString::Printf(TEXT("rescan_controller succeeds (%d %s)"), Code, *Msg), R.IsValid())) { return false; }
    TestNotNull(TEXT("rescan_controller ran the thermal tag pass: the tagged actor has its component"),
        Tagged->FindComponentByClass<UThermalObjectComponent>());
    TestEqual(TEXT("the controller's sensor was rescanned once"), Mine->RescanCount, 1);
    TestEqual(TEXT("a sensor that is not this controller's was not"), Other->RescanCount, 0);
    double Count = -1.0;
    R->TryGetNumberField(TEXT("sensors_rescanned"), Count);
    TestEqual(TEXT("rescan_controller: sensors_rescanned is the controller's sensors"), static_cast<int32>(Count), 1);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
