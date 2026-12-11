// The lifecycle dispatch of a destroyed actor reaches every actor the world destroys, a PLACED one included, at the
// moment it always ran.
//
// PURPOSE
// USensorWorldSubsystem tells the sensors (OnActorRemoved), the label readers, the world's label records and the name
// index that an actor is gone (HandleActorDestroyed). It was bound per actor, to the actor's own OnDestroyed, for the
// actors a walk in Initialize found and for every spawn. An actor PLACED in a level is loaded, not spawned, and a world
// subsystem initializes before the persistent level is in the world: no placed actor had the binding, so its destroy
// reached nothing, and a segmentation sensor's instance_map.json ended it "unresolved" at the recording's end. Now the
// world's actor-destroyed broadcast binds it (ArmActorDestroyDispatch), and the actor's own OnDestroyed, broadcast later
// in the same UWorld::DestroyActor call, after the actor's EndPlay, runs it as before.
//
//   Lifecycle.Destroy.PlacedActorReachesSensorsAndReaders
//       an actor made as a level load makes one (no spawn broadcast, created after Initialize) is destroyed: a World and
//       a Group sensor of the world's list and a label reader outside it are each told once. It also shows that a
//       binding added during the world's broadcast is called by the actor's OnDestroyed in the same destroy.
//   Lifecycle.Destroy.PlacedActorClosesTheMapAtItsFrame
//       such an actor, tracked and labelled, destroyed inside a recording with a segmentation sensor that writes
//       instances: the map's period for it closes "destroyed" at the frame TrackedActors lists it "destroyed".
//   Lifecycle.Destroy.HostsOwnSensorsAreNotTold
//       today's timing, pinned: a destroyed actor's own sensors have left at its EndPlay and are not told of it, and a
//       Group sensor elsewhere whose controller sits on it has had its session closed before it is told.
//   Lifecycle.Destroy.IndexedActorIsForgottenOnce
//       an actor bound twice in effect (the lifecycle dispatch bound before its destroy, and the name index's own
//       subscription, bound first) is dispatched once and leaves the name index once, AFTER its sensors are told: the
//       index still holds it while a sensor is told (the index's handler steps aside for the lifecycle one).
//
// The -nullrhi fixture world never begins play: a sensor that must have begun play is registered by hand
// (FSensorInterfaceUtils::RegisterSensorWithControllers, what its BeginPlay runs), and a host whose EndPlay must run
// begins play by DispatchBeginPlay.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Lifecycle.Destroy;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestNullRhiReadback.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/Level.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr float Step = 0.125f;
    const TCHAR* OutputRoot = TEXT("RealisticSensorsTests");

    /** An actor as a level load makes one, in small: the loader creates it with the level as its outer and lists it in
     *  the level's actors, and the level registers its components. No spawn is broadcast for it: UWorld broadcasts
     *  OnActorSpawned only from SpawnActor and FinishSpawning.
     *  Ref: Engine/Source/Runtime/Engine/Private/LevelActor.cpp:774 and World.cpp:6696 (UE 5.8), the only broadcasts.
     *  @param World  The world; the actor goes into its persistent level.
     *  @param Name   The actor's object name.
     *  @param Tags   Whole tags, in order.
     *  @return The actor. */
    AStaticMeshActor* PlaceAsLoaded(UWorld* World, const TCHAR* Name, std::initializer_list<const TCHAR*> Tags)
    {
        ULevel* Level = World->PersistentLevel;
        AStaticMeshActor* Actor = NewObject<AStaticMeshActor>(Level, FName(Name));
        Actor->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
        for (const TCHAR* Tag : Tags) { Actor->Tags.Add(FName(Tag)); }
        Level->Actors.Add(Actor);
        Actor->RegisterAllComponents();
        return Actor;
    }

    /** A test sensor on Host, in Mode, that has "begun play": in the world's list and its owner's. */
    UTestSensor* BegunSensor(AActor* Host, const TCHAR* Name, ESensorControlMode Mode)
    {
        UTestSensor* S = NewObject<UTestSensor>(Host, FName(Name));
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = false;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        FSensorInterfaceUtils::RegisterSensorWithControllers(S);
        return S;
    }

    int32 CountOf(const TArray<const AActor*>& Seen, const AActor* Actor)
    {
        int32 N = 0;
        for (const AActor* A : Seen) { N += (A == Actor) ? 1 : 0; }
        return N;
    }

    /** Is the world's lifecycle dispatch bound to the actor's own OnDestroyed? */
    bool LifecycleBound(const AActor* Actor, const USensorWorldSubsystem* WS)
    {
        return Actor->OnDestroyed.Contains(WS, FName(TEXT("HandleActorDestroyed")));
    }

    TSharedPtr<FJsonObject> ReadJsonFile(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        TSharedPtr<FJsonObject> Root;
        if (!FFileHelper::LoadFileToString(Text, *Path)
            || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root))
        {
            return nullptr;
        }
        return Root;
    }

    /** The last period of the map's actor Name as "start..end reason" ("null" for a null field); empty when the map
     *  has no such actor or no period. */
    FString LastPeriodOf(const TSharedPtr<FJsonObject>& Map, const FString& Name)
    {
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!Map.IsValid() || !Map->TryGetArrayField(TEXT("actors"), Actors)) { return FString(); }
        for (const TSharedPtr<FJsonValue>& V : *Actors)
        {
            const TSharedPtr<FJsonObject> A = V->AsObject();
            if (!A.IsValid() || A->GetStringField(TEXT("actor_name")) != Name) { continue; }
            const TArray<TSharedPtr<FJsonValue>>* Periods = nullptr;
            if (!A->TryGetArrayField(TEXT("periods"), Periods) || Periods->Num() == 0) { return FString(); }
            const TSharedPtr<FJsonObject> P = Periods->Last()->AsObject();
            const auto Field = [&P](const TCHAR* Key) -> FString
            {
                if (P->HasTypedField<EJson::Null>(Key)) { return TEXT("null"); }
                double N = 0.0;
                FString S;
                if (P->TryGetNumberField(Key, N)) { return FString::Printf(TEXT("%lld"), static_cast<int64>(N)); }
                return P->TryGetStringField(Key, S) ? S : TEXT("?");
            };
            return FString::Printf(TEXT("%s..%s %s"), *Field(TEXT("start_frame")), *Field(TEXT("end_frame")),
                *Field(TEXT("end_reason")));
        }
        return FString();
    }

    /** A TrackedActors frame's `removed.actors` as "name:reason", in file order. */
    TArray<FString> RemovedActorsOf(const TSharedPtr<FJsonObject>& Frame)
    {
        TArray<FString> Out;
        const TSharedPtr<FJsonObject>* Removed = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (Frame.IsValid() && Frame->TryGetObjectField(TEXT("removed"), Removed) && Removed
            && (*Removed)->TryGetArrayField(TEXT("actors"), Actors))
        {
            for (const TSharedPtr<FJsonValue>& V : *Actors)
            {
                const TSharedPtr<FJsonObject> E = V->AsObject();
                Out.Add(FString::Printf(TEXT("%s:%s"), *E->GetStringField(TEXT("name")), *E->GetStringField(TEXT("reason"))));
            }
        }
        return Out;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleDestroyPlacedReachesTest,
    "RealisticSensors.Lifecycle.Destroy.PlacedActorReachesSensorsAndReaders", TestFlags)

bool FRSLifecycleDestroyPlacedReachesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }
    UTestSensor* World = BegunSensor(Fx.HostActor, TEXT("WorldCam"), ESensorControlMode::World);
    UTestSensor* Group = BegunSensor(Fx.HostActor, TEXT("GroupCam"), ESensorControlMode::Group);
    // A label reader outside the world's list: only TellLabelReaders reaches it.
    UTestSensor* Reader = NewObject<UTestSensor>(Fx.HostActor, FName(TEXT("Reader")));
    FString Refusal;
    if (!TestTrue(TEXT("precondition: the reader is granted"),
            WS->AddLabelReader(Reader, ERsLabelReaderUse::ClassOnly, nullptr, FString(), Refusal)))
    {
        return false;
    }

    int32 Spawns = 0;
    const FDelegateHandle Counting = Fx.World->AddOnActorSpawnedHandler(
        FOnActorSpawned::FDelegate::CreateLambda([&Spawns](AActor*) { ++Spawns; }));
    AStaticMeshActor* Placed = PlaceAsLoaded(Fx.World, TEXT("Placed"), { TEXT("RS_Seg=7") });
    Fx.World->RemoveOnActorSpawnedHandler(Counting);
    TestEqual(TEXT("precondition: no spawn was broadcast for the placed actor"), Spawns, 0);
    TestFalse(TEXT("precondition: no lifecycle dispatch is bound on it before its destroy"), LifecycleBound(Placed, WS));

    // The world's broadcast binds the dispatch; the actor's own OnDestroyed, in the same call, runs it.
    TestTrue(TEXT("the placed actor is destroyed"), Placed->Destroy());
    TestEqual(TEXT("a World sensor of the world's list is told once"), CountOf(World->RemovedActors, Placed), 1);
    TestEqual(TEXT("a Group sensor of the world's list is told once"), CountOf(Group->RemovedActors, Placed), 1);
    TestEqual(TEXT("a label reader outside the list is told once"), CountOf(Reader->RemovedActors, Placed), 1);
    WS->RemoveLabelReader(Reader);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleDestroyPlacedMapTest,
    "RealisticSensors.Lifecycle.Destroy.PlacedActorClosesTheMapAtItsFrame", TestFlags)

bool FRSLifecycleDestroyPlacedMapTest::RunTest(const FString& Parameters)
{
    // What this test judges (files, frame numbers) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its session*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }
    const TCHAR* Session = TEXT("LifecycleDestroyPlaced");
    const FString SessionDir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), Session);
    IFileManager::Get().DeleteDirectory(*SessionDir, /*RequireExists*/ false, /*Tree*/ true);

    AStaticMeshActor* Walker = PlaceAsLoaded(Fx.World, TEXT("Walker"),
        { TEXT("RS_Seg=7"), TEXT("RS_Name=Walker"), TEXT("RS_Track") });
    PlaceAsLoaded(Fx.World, TEXT("Stays"), { TEXT("RS_Seg=7"), TEXT("RS_Name=Stays"), TEXT("RS_Track") });

    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does

    if (!TestTrue(TEXT("the recording started"), WS->StartRecording(ERSRecordingMode::FixedTimestep, Step, Session, OutputRoot))
        || !TestTrue(TEXT("precondition: the seg sensor initialized under this RHI"), Seg->IsInitialized()))
    {
        WS->StopRecording();
        return false;
    }
    const FString SegDir = Seg->GetExportBasePath();

    // NOTE: a test seam, as the takeover tests use it: out of World mode the sensor is not drawn for, while the
    // recording still counts frames, tracks actors and flushes metadata; World mode is back before the stop.
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    RealisticSensorsTests::TickWorld(Fx.World, Step);   // frame 0
    RealisticSensorsTests::TickWorld(Fx.World, Step);   // frame 1
    TestTrue(TEXT("the placed walker is destroyed"), Walker->Destroy());
    RealisticSensorsTests::TickWorld(Fx.World, Step);   // frame 2: the first frame it is gone
    RealisticSensorsTests::TickWorld(Fx.World, Step);   // frame 3
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    WS->StopRecording();

    const TSharedPtr<FJsonObject> Map = ReadJsonFile(SegDir / TEXT("instance_map.json"));
    if (!TestTrue(FString::Printf(TEXT("the map is readable at %s"), *SegDir), Map.IsValid())) { return false; }
    TestEqual(TEXT("the map closes the placed walker 'destroyed' at frame 2"), LastPeriodOf(Map, TEXT("Walker")),
        FString(TEXT("0..2 destroyed")));
    TestEqual(TEXT("...and the actor that stays at the recording's end"), LastPeriodOf(Map, TEXT("Stays")),
        FString(TEXT("0..4 null")));
    const TSharedPtr<FJsonObject> Frame2 = ReadJsonFile(SessionDir / TEXT("TrackedActors") / TEXT("000002.json"));
    TestEqual(TEXT("TrackedActors frame 2 lists the walker 'destroyed'"),
        FString::Join(RemovedActorsOf(Frame2), TEXT(", ")), FString(TEXT("Walker:destroyed")));
    IFileManager::Get().DeleteDirectory(*SessionDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleDestroyHostTest,
    "RealisticSensors.Lifecycle.Destroy.HostsOwnSensorsAreNotTold", TestFlags)

bool FRSLifecycleDestroyHostTest::RunTest(const FString& Parameters)
{
    // The dispatch runs on the actor's own OnDestroyed, after its EndPlay: its own sensors have left the world's list
    // and their sessions by then, and a controller on it has ended its session. Dispatched from the world's broadcast
    // (before the EndPlay) both would see the destroy, and a spawned sensor host's files would change.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }
    AActor* Host = Fx.HostActor;
    UTestSensor* OwnWorld = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    UTestSensor* OwnGroup = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    OwnWorld->GetCommonSettings().bExportConfigMetadata = false;
    OwnGroup->GetCommonSettings().bExportConfigMetadata = false;
    // A Group sensor on ANOTHER actor, driven by the host's controller...
    AActor* Elsewhere = Fx.World->SpawnActor<AActor>();
    UTestSensor* Remote = NewObject<UTestSensor>(Elsewhere, FName(TEXT("Remote")));
    Remote->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Remote->GetCommonSettings().TargetController = Fx.Controller;
    Remote->GetCommonSettings().bExportConfigMetadata = false;
    Elsewhere->AddInstanceComponent(Remote);
    Remote->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Remote);
    int32 RemovalsAtSessionEnd = -1;
    Remote->OnSessionEnded = [Remote, Host, &RemovalsAtSessionEnd]() { RemovalsAtSessionEnd = CountOf(Remote->RemovedActors, Host); };
    ON_SCOPE_EXIT { Remote->OnSessionEnded = nullptr; };   // it holds a reference to this frame
    // ...and a World sensor on another actor: the control, told once.
    UTestSensor* Witness = BegunSensor(Fx.World->SpawnActor<AActor>(), TEXT("Witness"), ESensorControlMode::World);

    const int32 ListedBefore = WS->GetWorldSensorCount();   // the remote sensor and the witness
    Host->DispatchBeginPlay();   // the sensors register, the controller auto-starts with its Group sensors
    if (!TestTrue(TEXT("precondition: the controller runs with the remote sensor in its session"),
            Fx.Controller->IsCapturing() && Remote->SessionStartedCount == 1)
        || !TestEqual(TEXT("precondition: the host's own two sensors joined the world's list (so 'not told' is not "
                           "'never listed')"), WS->GetWorldSensorCount(), ListedBefore + 2))
    {
        return false;
    }

    Host->Destroy();
    TestEqual(TEXT("control: a sensor of another actor is told once"), CountOf(Witness->RemovedActors, Host), 1);
    TestEqual(TEXT("the host's own World sensor is not told (it left at the host's EndPlay)"),
        CountOf(OwnWorld->RemovedActors, Host), 0);
    TestEqual(TEXT("the host's own Group sensor is not told"), CountOf(OwnGroup->RemovedActors, Host), 0);
    TestEqual(TEXT("...the Group one (initialized by its controller) shut down once"), OwnGroup->ShutdownCount, 1);
    TestEqual(TEXT("the remote Group sensor's session was closed once"), Remote->SessionEndedCount, 1);
    TestEqual(TEXT("...BEFORE it was told of the host's destroy"), RemovalsAtSessionEnd, 0);
    TestEqual(TEXT("...and it is told once, after"), CountOf(Remote->RemovedActors, Host), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleDestroyIndexedOnceTest,
    "RealisticSensors.Lifecycle.Destroy.IndexedActorIsForgottenOnce", TestFlags)

bool FRSLifecycleDestroyIndexedOnceTest::RunTest(const FString& Parameters)
{
    // A spawned actor that a running session's name index watches (its own OnDestroyed subscription) and whose
    // lifecycle dispatch is bound already when it is destroyed: the world's broadcast does not bind it again
    // (AddUnique), its sensors are told once, and the index forgets it once, after the sensors are told (its own
    // handler, bound first, steps aside for the lifecycle one, which forgets it last).
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }
    const TCHAR* Session = TEXT("LifecycleDestroyIndexedOnce");
    const FString SessionDir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), Session);
    IFileManager::Get().DeleteDirectory(*SessionDir, /*RequireExists*/ false, /*Tree*/ true);
    UTestSensor* Witness = BegunSensor(Fx.HostActor, TEXT("Witness"), ESensorControlMode::Group);

    FActorSpawnParameters Params;
    Params.Name = FName(TEXT("Twice"));
    AActor* Twice = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
    Twice->Tags.Add(FName(TEXT("RS_Name=Twice")));
    if (!TestTrue(TEXT("the recording started"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Session, OutputRoot)))
    {
        return false;
    }
    TestTrue(TEXT("precondition: the name index watches the spawned actor itself"),
        Twice->OnDestroyed.Contains(WS, FName(TEXT("HandleNameIndexActorDestroyed"))));
    FScriptDelegate Lifecycle;
    Lifecycle.BindUFunction(WS, FName(TEXT("HandleActorDestroyed")));
    Twice->OnDestroyed.AddUnique(Lifecycle);   // the lifecycle dispatch, bound before the destroy
    TestTrue(TEXT("precondition: the lifecycle dispatch is bound already"), LifecycleBound(Twice, WS));
    const int32 Entries = WS->GetNameIndexEntryCount();
    const int32 Watched = WS->GetNameIndexDestroySubscriptionCount();
    int32 EntriesWhenTold = -1;
    Witness->OnRemoved = [WS, &EntriesWhenTold](AActor*) { EntriesWhenTold = WS->GetNameIndexEntryCount(); };
    ON_SCOPE_EXIT { Witness->OnRemoved = nullptr; };   // it holds a reference to this frame

    TestTrue(TEXT("the actor is destroyed"), Twice->Destroy());
    TestEqual(TEXT("its sensors are told once"), CountOf(Witness->RemovedActors, Twice), 1);
    TestEqual(TEXT("...while the name index still holds it (it is forgotten after)"), EntriesWhenTold, Entries);
    TestEqual(TEXT("it leaves the name index: one entry fewer"), WS->GetNameIndexEntryCount(), Entries - 1);
    TestEqual(TEXT("...and the index's own subscription ran (one watched actor fewer)"),
        WS->GetNameIndexDestroySubscriptionCount(), Watched - 1);
    WS->StopRecording();
    IFileManager::Get().DeleteDirectory(*SessionDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
