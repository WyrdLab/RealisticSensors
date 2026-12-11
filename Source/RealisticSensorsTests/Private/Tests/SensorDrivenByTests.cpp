// "A sensor asks the driver that drives it" (RS ADR-0039 decision 5, step 4).
//
// PURPOSE
// A controller-driven sensor used to read the WORLD recorder's state for its lifetime frame numbers
// and its per-session file claims. Both now go through one lookup,
// FSensorInterfaceUtils::FindCaptureDriver, and the owner of the driver found says where in the tick
// it captures (`capture_point` in sensor_config.json, owner's decision 1).
//
//   DrivenBy.Lookup                      the rule: the driver whose RUNNING session holds the sensor
//                                        wins over its mode; the target controller's is asked before
//                                        the world subsystem's; with no session, the mode ladder
//                                        (World -> the world subsystem, Group -> the
//                                        target controller, an explicit TargetController on another
//                                        actor included); null for Manual and for a Group sensor
//                                        with no controller.
//   DrivenBy.HeldWhileInitializing       the running session holds a sensor before the sensor is
//                                        initialized: the config written inside InitializeSensor
//                                        finds the driver (its mode written to Manual at that moment).
//   DrivenBy.HeldWhileLeavingSession     a sensor detached mid-session (mode Manual, then
//                                        unregistered) still finds its session's driver while it
//                                        closes the session, and none once it has left.
//   DrivenBy.SegLifetimesInControllerFrames
//                                        segmentation under a controller session stamps its instance
//                                        lifetimes in the CONTROLLER's frame numbers while a world
//                                        session runs at another frame number.
//   DrivenBy.ImuReplacedSameNameAppendsUnderController
//                                        an IMU replaced under the same name in one controller
//                                        session appends to the CSV the session already wrote (one
//                                        header); the next controller session starts the file again.
//   DrivenBy.ImuOrphanSupersededByControllerRestart
//                                        a controller's session that ends with a row its CSV could not
//                                        take (the file held open) and a new session of the same
//                                        controller in the same folder: the row is dropped with one
//                                        Error and counted in the new session's rows_dropped; the file
//                                        holds only the new session's header and row.
//   DrivenBy.SegLifetimesOfManualSensorInCallerFrames
//                                        segmentation nothing drives stamps its lifetimes in the frame
//                                        numbers its caller captures with (from 1000 here).
//   DrivenBy.CapturePointFollowsTickGroupInForce
//                                        a controller's `capture_point` is the tick group in force: a
//                                        TickPolicy written mid-session does not relabel (Manual does:
//                                        the tick stops capturing at once).
//   DrivenBy.ControllerFrameJoinsNextWorldFrame
//                                        RS ADR-0039 decision 1 / ADR-0034: with the world recorder
//                                        and a controller both capturing every tick, the controller's
//                                        frame of tick N carries the same capture_end_ns as the world's
//                                        frame of tick N+1, and within one tick it is exactly one
//                                        DeltaSeconds later than the world's.
//   DrivenBy.CapturePointInConfig        `capture_point` in EVERY sensor_config record a session emits, for a
//                                        camera and a non-camera sensor: world EveryFrame /
//                                        FixedTimestep "tick_start", world Manual "on_request";
//                                        controller EveryFrame / FixedInterval "tick_pre_physics",
//                                        PostPhysics "tick_post_physics", Manual "on_request"; a
//                                        Manual-mode sensor "caller".
//   DrivenBy.NonCameraConfigRestatedPerControllerSession
//                                        a non-camera sensor (and the real IMU) reused by a second
//                                        controller session in the same folder emits a config at
//                                        that session's start, describing it (tick_post_physics
//                                        after an EveryFrame session).
//   DrivenBy.NonCameraConfigRestatedOnSameNameWorldRestart
//                                        a world session restarted under the same name, its folder
//                                        cleared in between (fresh=true): the second start emits the
//                                        config once, and it is on disk.
//   DrivenBy.NonCameraConfigEmissionsPerWorldSession
//                                        per world session a non-camera sensor emits its config at
//                                        init / reroute, at session start and at session end (its
//                                        final session_stats) — a camera's count.
//   DrivenBy.NonCameraConfigOffEmitsNoneAtSessionStart
//                                        bExportConfigMetadata false: no config at init or at any
//                                        session start, though the session was opened in the sensor.
//   DrivenBy.LiDARConfigCarriesPresetFromInit
//                                        a LiDAR with a preset its ScanConfig was never stamped with:
//                                        the config written at init already carries the preset's
//                                        scan values, and the session start emits the same again.
//   DrivenBy.DVSConfigCarriesPresetFromInit
//                                        the same for a DVS: a preset that was only ASSIGNED (never
//                                        stamped by ApplyPreset) sets resolution, FOV and thresholds
//                                        at init, and the config names it.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.DrivenBy; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "../TestSinkFakes.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/DVS/DVSSensorPreset.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorCaptureDriver.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorSink.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "InertialSensors/IMUSensor.h"
#include "LiDARSensors/LiDARSensor.h"
#include "LiDARSensors/LiDARSensorPreset.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "../TestNullRhiReadback.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Relative to ProjectSavedDir (StartRecording's OutputPath, a controller's OutputPath). */
    const TCHAR* OutputRoot = TEXT("RealisticSensorsTests/DrivenBy");

    FString OutputDir(const TCHAR* Leaf)
    {
        return FSensorInterfaceUtils::ResolveOutputPath(FString(OutputRoot) / Leaf);
    }

    void DeleteOutputDir(const TCHAR* Leaf)
    {
        IFileManager::Get().DeleteDirectory(*OutputDir(Leaf), /*RequireExists*/ false, /*Tree*/ true);
    }

    UTestSensor* AddTestSensor(RealisticSensorsTests::FControllerFixture& Fx, AActor* Host, ESensorControlMode Mode)
    {
        UTestSensor* S = NewObject<UTestSensor>(Host);
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = false;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        const TScriptInterface<ISensorInterface> Interface(S);
        if (Mode == ESensorControlMode::Group)
        {
            if (USensorController* Controller = Host->FindComponentByClass<USensorController>())
            {
                Controller->RegisterSensor(Interface);
            }
        }
        if (Mode == ESensorControlMode::World)
        {
            Fx.World->GetSubsystem<USensorWorldSubsystem>()->RegisterSensor(Interface);
        }
        return S;
    }

    void CaptureAt(RealisticSensorsTests::FControllerFixture& Fx, double WorldSeconds)
    {
        Fx.World->TimeSeconds = WorldSeconds;
        Fx.Controller->CaptureNow();
    }

    TSharedPtr<FJsonObject> ParseJson(const FString& Text)
    {
        TSharedPtr<FJsonObject> Root;
        return FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) ? Root : nullptr;
    }

    TSharedPtr<FJsonObject> ReadJsonFile(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        return FFileHelper::LoadFileToString(Text, *Path) ? ParseJson(Text) : nullptr;
    }

    TArray<FString> ReadLines(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        TArray<FString> Lines;
        FFileHelper::LoadFileToStringArray(Lines, *Path);
        return Lines;
    }

    using RealisticSensorsTests::FConfigRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    int64 Num(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Field)
    {
        double V = -999.0;
        return (Obj.IsValid() && Obj->TryGetNumberField(Field, V)) ? static_cast<int64>(V) : -999;
    }

    /** The instance map's entry for the actor exported as Name, or null. */
    TSharedPtr<FJsonObject> FindMapActor(const TSharedPtr<FJsonObject>& Map, const TCHAR* Name)
    {
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!Map.IsValid() || !Map->TryGetArrayField(TEXT("actors"), Actors))
        {
            return nullptr;
        }
        for (const TSharedPtr<FJsonValue>& V : *Actors)
        {
            const TSharedPtr<FJsonObject> Obj = V->AsObject();
            FString ActorName;
            if (Obj.IsValid() && Obj->TryGetStringField(TEXT("actor_name"), ActorName) && ActorName == Name)
            {
                return Obj;
            }
        }
        return nullptr;
    }

    AStaticMeshActor* SpawnSegSubject(UWorld* World, const TCHAR* Name)
    {
        AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>();
        if (Actor)
        {
            Actor->Tags.Add(FName(TEXT("RS_Seg=7")));
            Actor->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), Name)));
        }
        return Actor;
    }
}

// ----------------------------------------------------------------------------
// The lookup's rule
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByLookupTest, "RealisticSensors.DrivenBy.Lookup", TestFlags)

bool FRSDrivenByLookupTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem missing on the transient test world."));
        return false;
    }
    DeleteOutputDir(TEXT("Lookup"));
    Fx.Controller->OutputPath = OutputDir(TEXT("Lookup")) / TEXT("Controller");
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    // No sensor here exports a config and no capture is made: only the session folders are written.

    const FSensorCaptureDriver* const ControllerDriver = &Fx.Controller->GetCaptureDriver();
    const FSensorCaptureDriver* const WorldDriver = &WS->GetCaptureDriver();
    const ISensorCaptureDriverOwner* const ControllerOwner = Fx.Controller;
    const ISensorCaptureDriverOwner* const WorldOwner = WS;
    AActor* NoControllerHost = Fx.World->SpawnActor<AActor>();

    UTestSensor* Manual = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Manual);
    UTestSensor* Group = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Group);
    UTestSensor* World = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::World);
    UTestSensor* Orphan = AddTestSensor(Fx, NoControllerHost, ESensorControlMode::Group);

    // --- no session: the mode ladder ---
    const ISensorCaptureDriverOwner* Owner = WorldOwner;
    TestTrue(TEXT("no session, Manual: no driver"), FSensorInterfaceUtils::FindCaptureDriver(Manual, &Owner) == nullptr);
    TestTrue(TEXT("...and no owner"), Owner == nullptr);
    TestTrue(TEXT("no session, Group: its target controller's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Group, &Owner) == ControllerDriver);
    TestTrue(TEXT("...and the controller is the owner"), Owner == ControllerOwner);
    TestTrue(TEXT("no session, World: the world subsystem's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(World, &Owner) == WorldDriver);
    TestTrue(TEXT("...and the world subsystem is the owner"), Owner == WorldOwner);
    Owner = WorldOwner;
    TestTrue(TEXT("no session, Group with no controller: no driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Orphan, &Owner) == nullptr);
    TestTrue(TEXT("...and no owner"), Owner == nullptr);
    TestTrue(TEXT("null sensor: no driver"), FSensorInterfaceUtils::FindCaptureDriver(nullptr) == nullptr);

    // An explicit TargetController on ANOTHER actor is the sensor's controller.
    UTestSensor* Remote = AddTestSensor(Fx, NoControllerHost, ESensorControlMode::Group);
    Remote->GetCommonSettings().TargetController = Fx.Controller;
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Remote));
    TestTrue(TEXT("no session, Group with a TargetController on another actor: that controller's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Remote, &Owner) == ControllerDriver);
    TestTrue(TEXT("...and that controller is the owner"), Owner == ControllerOwner);

    // --- the session that holds the sensor wins over its mode ---
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the controller session took the Group sensor in"),
            ControllerDriver->HoldsInRunningSession(Group)))
    {
        Fx.Controller->StopCapturing();
        return false;
    }
    TestTrue(TEXT("precondition: the controller session took the sensor on another actor in"),
        ControllerDriver->HoldsInRunningSession(Remote));
    Remote->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    TestTrue(TEXT("held through a TargetController on another actor, mode written to Manual: still that controller's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Remote) == ControllerDriver);
    Group->GetCommonSettings().ControlMode = ESensorControlMode::Manual;      // what detach_sensor writes
    TestTrue(TEXT("held by the controller session, mode written to Manual: still the controller's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Group) == ControllerDriver);
    Group->GetCommonSettings().ControlMode = ESensorControlMode::World;
    TestTrue(TEXT("held by the controller session, mode written to World: still the controller's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Group, &Owner) == ControllerDriver);
    TestTrue(TEXT("...and the controller is the owner"), Owner == ControllerOwner);

    // --- held by both: the target controller's is asked first ---
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Group));           // mode World: the world session takes it too
    WS->StartRecording(ERSRecordingMode::Manual, 0.125f, TEXT("LookupWorld"), FString(OutputRoot) / TEXT("Lookup"));
    if (!TestTrue(TEXT("precondition: both running sessions hold the sensor"),
            ControllerDriver->HoldsInRunningSession(Group) && WorldDriver->HoldsInRunningSession(Group)))
    {
        WS->StopRecording();
        Fx.Controller->StopCapturing();
        return false;
    }
    TestTrue(TEXT("held by both sessions: the target controller's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Group) == ControllerDriver);

    // --- held by the world session only: the world's, whatever the mode says ---
    TestTrue(TEXT("precondition: the world session took the World sensor in, the controller's did not"),
        WorldDriver->HoldsInRunningSession(World) && !ControllerDriver->HoldsInRunningSession(World));
    World->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    TestTrue(TEXT("held by the world session, mode written to Group under a capturing controller: still the world's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(World, &Owner) == WorldDriver);
    TestTrue(TEXT("...and the world subsystem is the owner"), Owner == WorldOwner);
    World->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    TestTrue(TEXT("held by the world session, mode written to Manual: still the world's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(World) == WorldDriver);

    // --- a Manual sensor no session holds stays undriven while both sessions run ---
    TestTrue(TEXT("both sessions running, Manual sensor neither holds: no driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Manual) == nullptr);

    // --- sessions over: back to the mode ladder ---
    Fx.Controller->StopCapturing();
    TestTrue(TEXT("controller stopped, still held by the world session: the world's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Group) == WorldDriver);
    WS->StopRecording();
    TestTrue(TEXT("both stopped, mode Manual: no driver"), FSensorInterfaceUtils::FindCaptureDriver(World) == nullptr);
    Group->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    TestTrue(TEXT("both stopped, mode Group: the controller's driver"),
        FSensorInterfaceUtils::FindCaptureDriver(Group) == ControllerDriver);

    DeleteOutputDir(TEXT("Lookup"));
    return true;
}

// ----------------------------------------------------------------------------
// A sensor leaving a running session still finds its driver while it closes the session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByHeldWhileLeavingTest,
    "RealisticSensors.DrivenBy.HeldWhileLeavingSession", TestFlags)

bool FRSDrivenByHeldWhileLeavingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem missing on the transient test world."));
        return false;
    }
    DeleteOutputDir(TEXT("Leaving"));
    Fx.Controller->OutputPath = OutputDir(TEXT("Leaving")) / TEXT("Controller");
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    // What each sensor finds from inside its OnRecordingSessionEnded.
    struct FSeen { bool bAsked = false; const FSensorCaptureDriver* Driver = nullptr; };
    FSeen WorldSeen, GroupSeen;
    UTestSensor* World = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::World);
    UTestSensor* Group = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Group);
    World->OnSessionEnded = [World, &WorldSeen]() { WorldSeen = { true, FSensorInterfaceUtils::FindCaptureDriver(World) }; };
    Group->OnSessionEnded = [Group, &GroupSeen]() { GroupSeen = { true, FSensorInterfaceUtils::FindCaptureDriver(Group) }; };

    WS->StartRecording(ERSRecordingMode::Manual, 0.125f, TEXT("LeavingWorld"), FString(OutputRoot) / TEXT("Leaving"));
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: each session took its sensor in"),
            WS->GetCaptureDriver().HoldsInRunningSession(World) && Fx.Controller->GetCaptureDriver().HoldsInRunningSession(Group)))
    {
        Fx.Controller->StopCapturing();
        WS->StopRecording();
        return false;
    }

    // detach_sensor's path: Manual, then unregistered — which closes the session for the sensor.
    World->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(World));
    TestTrue(TEXT("world: the leaving sensor closed its session"), WorldSeen.bAsked);
    TestTrue(TEXT("world: ...and found the world's driver while closing it, its mode already Manual"),
        WorldSeen.Driver == &WS->GetCaptureDriver());
    TestTrue(TEXT("world: once it has left, nothing drives it"), FSensorInterfaceUtils::FindCaptureDriver(World) == nullptr);

    Group->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Fx.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(Group));
    TestTrue(TEXT("controller: the leaving sensor closed its session"), GroupSeen.bAsked);
    TestTrue(TEXT("controller: ...and found the controller's driver while closing it, its mode already Manual"),
        GroupSeen.Driver == &Fx.Controller->GetCaptureDriver());
    TestTrue(TEXT("controller: once it has left, nothing drives it"), FSensorInterfaceUtils::FindCaptureDriver(Group) == nullptr);

    Fx.Controller->StopCapturing();
    WS->StopRecording();
    DeleteOutputDir(TEXT("Leaving"));
    return true;
}

// ----------------------------------------------------------------------------
// Segmentation's lifetime frame numbers are its driver's
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenBySegLifetimesTest,
    "RealisticSensors.DrivenBy.SegLifetimesInControllerFrames", TestFlags)

bool FRSDrivenBySegLifetimesTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem missing on the transient test world."));
        return false;
    }
    DeleteOutputDir(TEXT("SegLifetimes"));

    AStaticMeshActor* Survivor = SpawnSegSubject(Fx.World, TEXT("Survivor"));
    AStaticMeshActor* Doomed = SpawnSegSubject(Fx.World, TEXT("Doomed"));
    if (!Survivor || !Doomed)
    {
        AddError(TEXT("could not spawn the seg subjects"));
        return false;
    }

    // A world session at ANOTHER frame number: 7 ticks, with a sensor of its own. The number a
    // controller-driven sensor must NOT stamp.
    AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::World);
    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("SegLifetimesWorld"), FString(OutputRoot) / TEXT("SegLifetimes"));
    for (int32 i = 0; i < 7; ++i)
    {
        RealisticSensorsTests::TickWorld(Fx.World, 0.125f);
    }
    const int64 WorldFrames = WS->GetCurrentSession().TotalFramesCaptured;
    TestTrue(TEXT("precondition: the world session is past every frame number the controller session will reach"), WorldFrames > 4);

    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does: the world's sensor list AND the controller

    Fx.Controller->OutputPath = OutputDir(TEXT("SegLifetimes")) / TEXT("Controller");
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->StartCapturing();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        WS->StopRecording();
        return false;
    }
    const FString MapPath = Seg->GetExportBasePath() / TEXT("instance_map.json");

    double Now = Fx.World->TimeSeconds;
    CaptureAt(Fx, Now += 0.125);                                  // controller frame 0
    CaptureAt(Fx, Now += 0.125);                                  // controller frame 1
    SpawnSegSubject(Fx.World, TEXT("LateSpawn"));
    CaptureAt(Fx, Now += 0.125);                                  // registers at 2; frame 2
    Doomed->Destroy();                                            // closes at 3
    CaptureAt(Fx, Now += 0.125);                                  // frame 3
    const int64 ControllerFrames = Fx.Controller->GetCurrentFrameNumber();
    TestEqual(TEXT("precondition: the controller session captured 4 frames"), ControllerFrames, static_cast<int64>(4));
    TestEqual(TEXT("precondition: the world session did not move"), WS->GetCurrentSession().TotalFramesCaptured, WorldFrames);
    Fx.Controller->StopCapturing();
    WS->StopRecording();

    const TSharedPtr<FJsonObject> Map = ReadJsonFile(MapPath);
    if (!TestTrue(TEXT("the controller session's instance_map.json is readable"), Map.IsValid()))
    {
        return false;
    }
    auto LastPeriod = [this, &Map](const TCHAR* Name) -> TSharedPtr<FJsonObject>
    {
        const TSharedPtr<FJsonObject> Actor = FindMapActor(Map, Name);
        const TArray<TSharedPtr<FJsonValue>>* Periods = nullptr;
        if (!TestTrue(FString::Printf(TEXT("%s is in the map with a period"), Name),
                Actor.IsValid() && Actor->TryGetArrayField(TEXT("periods"), Periods) && Periods->Num() > 0))
        {
            return nullptr;
        }
        return Periods->Last()->AsObject();
    };
    if (const TSharedPtr<FJsonObject> P = LastPeriod(TEXT("Survivor")))
    {
        TestEqual(TEXT("Survivor: start_frame is the controller session's first frame"), Num(P, TEXT("start_frame")), static_cast<int64>(0));
        TestEqual(TEXT("Survivor: end_frame is the controller session's frame count"), Num(P, TEXT("end_frame")), ControllerFrames);
    }
    if (const TSharedPtr<FJsonObject> P = LastPeriod(TEXT("LateSpawn")))
    {
        TestEqual(TEXT("LateSpawn: start_frame is the controller frame it registered at"), Num(P, TEXT("start_frame")), static_cast<int64>(2));
        TestEqual(TEXT("LateSpawn: end_frame is the controller session's frame count"), Num(P, TEXT("end_frame")), ControllerFrames);
        TestEqual(TEXT("LateSpawn: registered_frame is the controller's"),
            Num(FindMapActor(Map, TEXT("LateSpawn")), TEXT("registered_frame")), static_cast<int64>(2));
    }
    if (const TSharedPtr<FJsonObject> P = LastPeriod(TEXT("Doomed")))
    {
        TestEqual(TEXT("Doomed: start_frame is the controller session's first frame"), Num(P, TEXT("start_frame")), static_cast<int64>(0));
        TestEqual(TEXT("Doomed: end_frame is the controller frame it was destroyed at"), Num(P, TEXT("end_frame")), static_cast<int64>(3));
    }

    DeleteOutputDir(TEXT("SegLifetimes"));
    return true;
}

// ----------------------------------------------------------------------------
// Per-session file claims are the driver's: a controller session has them too
// ----------------------------------------------------------------------------
//
// Two LIVE sensors never share a folder (the second is refused), so the one way two sensors write
// one CSV in a session is a replacement — the world session's case in
// RealisticSensors.WorldSubsystem.Takeover.ImuReplacedSameNameAppendsMidSession, here under a controller.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByImuClaimTest,
    "RealisticSensors.DrivenBy.ImuReplacedSameNameAppendsUnderController", TestFlags)

bool FRSDrivenByImuClaimTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    DeleteOutputDir(TEXT("ImuClaim"));
    Fx.Controller->OutputPath = OutputDir(TEXT("ImuClaim"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    const TCHAR* ImuHeader = TEXT("capture_start_ns,capture_end_ns,accel_x,accel_y,accel_z,gyro_x,gyro_y,gyro_z,hold");

    auto AddImu = [&Fx]()
    {
        UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor, FName(TEXT("SharedImu")));
        Imu->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Imu->FlushInterval = 1;
        Fx.HostActor->AddInstanceComponent(Imu);
        Imu->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));
        return Imu;
    };
    auto Headers = [ImuHeader](const TArray<FString>& Lines)
    {
        return Lines.FilterByPredicate([ImuHeader](const FString& L) { return L == ImuHeader; }).Num();
    };
    UIMUSensor* First = AddImu();

    Fx.Controller->StartCapturing();
    const FString Csv = First->GetExportBasePath() / TEXT("imu_data.csv");
    CaptureAt(Fx, 1.0);                           // First: header + 1 row
    TestEqual(TEXT("precondition: header + 1 row"), ReadLines(Csv).Num(), 2);

    // detach_sensor's path: Manual, then destroyed (which unregisters it from the session).
    First->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Fx.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(First));
    First->DestroyComponent();
    First->Rename(*MakeUniqueObjectName(Fx.HostActor, UIMUSensor::StaticClass(), TEXT("SharedImu_Detached")).ToString());

    UIMUSensor* Second = AddImu();                // attached mid-session under the same name
    TestEqual(TEXT("precondition: the replacement writes the same file"),
        Second->GetExportBasePath() / TEXT("imu_data.csv"), Csv);
    CaptureAt(Fx, 2.0);                           // Second: one row
    Fx.Controller->StopCapturing();

    TArray<FString> Lines = ReadLines(Csv);
    if (TestEqual(TEXT("same controller session: the replacement appended (one header, 2 rows)"), Lines.Num(), 3))
    {
        TestEqual(TEXT("...and only one header"), Headers(Lines), 1);
    }

    // The claims are the SESSION's: the controller's next session starts the file again (its
    // folder has no session level, RS ADR-0039 owner's decision 4, so it is the same file).
    Fx.Controller->StartCapturing();
    CaptureAt(Fx, 3.0);
    Fx.Controller->StopCapturing();
    Lines = ReadLines(Csv);
    if (TestEqual(TEXT("next controller session: the file was started again (header + 1 row)"), Lines.Num(), 2))
    {
        TestEqual(TEXT("...with its one header"), Headers(Lines), 1);
    }

    DeleteOutputDir(TEXT("ImuClaim"));
    return true;
}

// ----------------------------------------------------------------------------
// IMU: an ended session's unwritten rows vs the same controller's next session in the same folder
// ----------------------------------------------------------------------------
//
// The file sink's table claim (FFileSink::OnSessionStarted): rows of a closed table that could not be written are
// kept and retried until a new session of the SAME owner starts in the same folder, which starts that file again;
// then they are dropped, said once, and counted in the account of the file's next open. A controller's folder is
// shared on purpose (RS ADR-0039 decision 4), so each of its restarts lands here. (This ran on the world's recorder
// until a start without fresh into a folder that holds frames was refused there.)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByImuOrphanTest,
    "RealisticSensors.DrivenBy.ImuOrphanSupersededByControllerRestart", TestFlags)

bool FRSDrivenByImuOrphanTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    DeleteOutputDir(TEXT("ImuOrphan"));
    Fx.Controller->OutputPath = OutputDir(TEXT("ImuOrphan"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    const TCHAR* ImuHeader = TEXT("capture_start_ns,capture_end_ns,accel_x,accel_y,accel_z,gyro_x,gyro_y,gyro_z,hold");

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor, FName(TEXT("OrphanImu")));
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Imu->FlushInterval = 1;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));

    Fx.Controller->StartCapturing();
    const FString Csv = Imu->GetExportBasePath() / TEXT("imu_data.csv");
    CaptureAt(Fx, 1.0);                           // header + row 1 on disk
    TestEqual(TEXT("precondition: header + 1 row"), ReadLines(Csv).Num(), 2);
    Imu->FlushInterval = 100;
    CaptureAt(Fx, 2.0);                           // row 2 buffered

    AddExpectedErrorPlain(TEXT("FileSink: Failed to write"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("superseded by a new session in the same folder"), EAutomationExpectedErrorFlags::Contains, 1);
    // Expected, the held file being the point: the session end closes the table with its row kept.
    AddExpectedMessagePlain(TEXT("table closed with 1 row(s) not yet written"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    // A controller's restart into its own folder records there and says so once (the IMU's per-frame metadata are
    // frame files): the per-actor recorder's older-frames Warning, unchanged.
    AddExpectedMessagePlain(TEXT("already hold frames of an earlier recording"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    IFileHandle* Held = FPlatformFileManager::Get().GetPlatformFile().OpenRead(*Csv, /*bAllowWrite*/ false);
    if (!Held)
    {
        AddError(TEXT("precondition: could not hold the CSV open"));
        Fx.Controller->StopCapturing();
        return false;
    }
    // The session ends while the file is held: row 2 cannot be written and is kept. The controller's next session in
    // the same folder starts that very file again, so the kept row is given up.
    Fx.Controller->StopCapturing();
    Fx.Controller->StartCapturing();
    delete Held;

    Imu->FlushInterval = 1;
    CaptureAt(Fx, 3.0);                           // the new session's first row
    Fx.Controller->StopCapturing();
    const TArray<FString> Lines = ReadLines(Csv);
    if (TestEqual(TEXT("the new session's file: its header and its one row, nothing of the old"), Lines.Num(), 2))
    {
        TestEqual(TEXT("...starting with the header"), Lines[0], FString(ImuHeader));
    }
    // The row that was given up is not only an Error in the log: it is in the account of the
    // session that superseded it (the one reader it can still reach).
    const TSharedPtr<FJsonObject> Config = ReadJsonFile(FPaths::GetPath(Csv) / TEXT("sensor_config.json"));
    const TSharedPtr<FJsonObject>* Stats = nullptr;
    if (TestTrue(TEXT("the IMU's config carries session_stats"), Config.IsValid() && Config->TryGetObjectField(TEXT("session_stats"), Stats)))
    {
        TestEqual(TEXT("session_stats: rows_written is the new session's one row"), static_cast<int32>((*Stats)->GetNumberField(TEXT("rows_written"))), 1);
        TestEqual(TEXT("session_stats: rows_dropped counts the superseded row"), static_cast<int32>((*Stats)->GetNumberField(TEXT("rows_dropped"))), 1);
    }

    DeleteOutputDir(TEXT("ImuOrphan"));
    return true;
}

// ----------------------------------------------------------------------------
// capture_point in sensor_config.json
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByCapturePointTest,
    "RealisticSensors.DrivenBy.CapturePointInConfig", TestFlags)

bool FRSDrivenByCapturePointTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("CapturePoint"));

    // A camera and a non-camera sensor per case, in a world of their own: the two config paths
    // (UCameraSensorBase, USensorBase) both carry the field. Only the recording sink is listed.
    auto AddPair = [](RealisticSensorsTests::FControllerFixture& Fx, ESensorControlMode Mode,
                      UTestSensor*& OutSensor, UTestCameraSensor*& OutCamera)
    {
        OutSensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Manual);
        OutSensor->GetCommonSettings().bExportConfigMetadata = true;
        OutCamera = NewObject<UTestCameraSensor>(Fx.HostActor);
        OutCamera->ImageWidth = 16;
        OutCamera->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(OutCamera);
        OutCamera->RegisterComponent();
        for (ISensorInterface* S : { static_cast<ISensorInterface*>(OutSensor), static_cast<ISensorInterface*>(OutCamera) })
        {
            S->GetCommonSettings().ControlMode = Mode;
        }
    };

    struct FWorldCase { ERSRecordingMode Mode; const TCHAR* Label; const TCHAR* Session; const TCHAR* Expected; };
    for (const FWorldCase& Case : { FWorldCase{ ERSRecordingMode::EveryFrame, TEXT("world EveryFrame"), TEXT("WorldEveryFrame"), TEXT("tick_start") },
                                    FWorldCase{ ERSRecordingMode::FixedTimestep, TEXT("world FixedTimestep"), TEXT("WorldFixedTimestep"), TEXT("tick_start") },
                                    FWorldCase{ ERSRecordingMode::Manual, TEXT("world Manual"), TEXT("WorldManual"), TEXT("on_request") } })
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
        USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
        WS->Sinks = { Recorder.Name };
        UTestSensor* Sensor = nullptr;
        UTestCameraSensor* Camera = nullptr;
        AddPair(Fx, ESensorControlMode::World, Sensor, Camera);
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Camera));
        WS->StartRecording(Case.Mode, 0.125f, Case.Session, FString(OutputRoot) / TEXT("CapturePoint"));
        WS->StopRecording();
        // Every emission of the session, for both: at init, at session start and at session end
        // (the end's restates the description as last written: the session's capture point).
        const int32 CameraConfigs = Recorder.Sink->NumConfigsOf(*Camera);
        TestTrue(FString::Printf(TEXT("%s: the camera emitted its config at init, session start and session end"), Case.Label), CameraConfigs >= 3);
        TestEqual(FString::Printf(TEXT("%s: non-camera sensor, at init, session start and session end"), Case.Label), Recorder.Sink->CapturePointsOf(*Sensor),
            FConfigRecordingSink::Repeated(Case.Expected, 3));
        TestEqual(FString::Printf(TEXT("%s: camera sensor, every emission"), Case.Label), Recorder.Sink->CapturePointsOf(*Camera),
            FConfigRecordingSink::Repeated(Case.Expected, CameraConfigs));
    }

    struct FControllerCase { ESensorTickPolicy Policy; const TCHAR* Label; const TCHAR* Expected; };
    for (const FControllerCase& Case : { FControllerCase{ ESensorTickPolicy::EveryFrame, TEXT("controller EveryFrame"), TEXT("tick_pre_physics") },
                                         FControllerCase{ ESensorTickPolicy::FixedInterval, TEXT("controller FixedInterval"), TEXT("tick_pre_physics") },
                                         FControllerCase{ ESensorTickPolicy::PostPhysics, TEXT("controller PostPhysics"), TEXT("tick_post_physics") },
                                         FControllerCase{ ESensorTickPolicy::Manual, TEXT("controller Manual"), TEXT("on_request") } })
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
        Fx.Controller->Sinks = { Recorder.Name };
        Fx.Controller->OutputPath = OutputDir(TEXT("CapturePoint")) / TEXT("Controller");
        Fx.Controller->TickPolicy = Case.Policy;
        UTestSensor* Sensor = nullptr;
        UTestCameraSensor* Camera = nullptr;
        AddPair(Fx, ESensorControlMode::Group, Sensor, Camera);
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Camera));
        Fx.Controller->StartCapturing();
        Fx.Controller->StopCapturing();
        const int32 CameraConfigs = Recorder.Sink->NumConfigsOf(*Camera);
        TestTrue(FString::Printf(TEXT("%s: the camera emitted its config at init, session start and session end"), Case.Label), CameraConfigs >= 3);
        TestEqual(FString::Printf(TEXT("%s: non-camera sensor, at init, session start and session end"), Case.Label), Recorder.Sink->CapturePointsOf(*Sensor),
            FConfigRecordingSink::Repeated(Case.Expected, 3));
        TestEqual(FString::Printf(TEXT("%s: camera sensor, every emission"), Case.Label), Recorder.Sink->CapturePointsOf(*Camera),
            FConfigRecordingSink::Repeated(Case.Expected, CameraConfigs));
    }

    // Nothing drives a Manual-mode sensor: its caller decides when it captures.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
        UTestSensor* Sensor = nullptr;
        UTestCameraSensor* Camera = nullptr;
        AddPair(Fx, ESensorControlMode::Manual, Sensor, Camera);
        Sensor->GetCommonSettings().Sinks = { Recorder.Name };
        Camera->GetCommonSettings().Sinks = { Recorder.Name };
        Sensor->InitializeSensor();
        Camera->InitializeSensor();
        TestEqual(TEXT("Manual mode: non-camera sensor"), Recorder.Sink->CapturePointsOf(*Sensor), FString(TEXT("caller")));
        TestEqual(TEXT("Manual mode: camera sensor"), Recorder.Sink->CapturePointsOf(*Camera), FString(TEXT("caller")));
        Sensor->ShutdownSensor();
        Camera->ShutdownSensor();
    }

    DeleteOutputDir(TEXT("CapturePoint"));
    return true;
}

// ----------------------------------------------------------------------------
// A controller's capture_point is the tick group IN FORCE, not the policy as written
// ----------------------------------------------------------------------------
//
// The tick group is set from the policy when a session starts (UpdateTickGroup) and TickPolicy is
// writable: a policy written mid-session does not move the tick the captures are made in.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByCapturePointTickGroupTest,
    "RealisticSensors.DrivenBy.CapturePointFollowsTickGroupInForce", TestFlags)

bool FRSDrivenByCapturePointTickGroupTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = OutputDir(TEXT("CapturePointTickGroup"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::PostPhysics;
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("precondition: the session ticks in TG_PostPhysics"),
        Fx.Controller->PrimaryComponentTick.TickGroup == TG_PostPhysics);

    Fx.Controller->TickPolicy = ESensorTickPolicy::EveryFrame;       // written, not restarted
    TestTrue(TEXT("precondition: the policy write did not move the tick group"),
        Fx.Controller->PrimaryComponentTick.TickGroup == TG_PostPhysics);
    UTestSensor* Joined = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Manual);
    Joined->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Joined->GetCommonSettings().bExportConfigMetadata = true;
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Joined));   // joins the running session: init, config
    TestEqual(TEXT("a sensor attached after the policy write: the tick group in force"),
        Recorder.Sink->CapturePointsOf(*Joined), FString(TEXT("tick_post_physics")));

    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;           // the tick stops capturing at once
    UTestSensor* JoinedManual = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Manual);
    JoinedManual->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    JoinedManual->GetCommonSettings().bExportConfigMetadata = true;
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(JoinedManual));
    TestEqual(TEXT("a sensor attached after the policy was written to Manual: on_request"),
        Recorder.Sink->CapturePointsOf(*JoinedManual), FString(TEXT("on_request")));

    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("CapturePointTickGroup"));
    return true;
}

// ----------------------------------------------------------------------------
// The session holds a sensor before the sensor is initialized
// ----------------------------------------------------------------------------
//
// sensor_config.json is written INSIDE InitializeSensor, which the session's begin calls: the
// lookup must find the driver then. The sensor's mode is written to Manual at that moment so the
// mode ladder cannot answer for the recorded set (it would say "caller").

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByHeldWhileInitializingTest,
    "RealisticSensors.DrivenBy.HeldWhileInitializing", TestFlags)

bool FRSDrivenByHeldWhileInitializingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = OutputDir(TEXT("HeldWhileInitializing"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::PostPhysics;

    UTestSensor* Sensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Group);
    Sensor->GetCommonSettings().bExportConfigMetadata = true;
    // Its own list too: the sink list is resolved by MODE (FSensorOutput::ResolveSinks), and the
    // mode says Manual when the config is written.
    Sensor->GetCommonSettings().Sinks = { Recorder.Name };
    struct FSeen { bool bAsked = false; bool bInitialized = true; bool bHeld = false; const FSensorCaptureDriver* Driver = nullptr; };
    FSeen Seen;
    Sensor->OnBeforeInitialize = [Sensor, &Fx, &Seen]()
    {
        Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Seen = { true, Sensor->IsInitialized(), Fx.Controller->GetCaptureDriver().HoldsInRunningSession(Sensor),
                 FSensorInterfaceUtils::FindCaptureDriver(Sensor) };
    };

    Fx.Controller->StartCapturing();
    TestTrue(TEXT("the session's begin initialized the sensor"), Seen.bAsked);
    TestFalse(TEXT("...which was not initialized yet when it asked"), Seen.bInitialized);
    TestTrue(TEXT("...and the running session already held it"), Seen.bHeld);
    TestTrue(TEXT("...so it found the controller's driver, its mode saying Manual"),
        Seen.Driver == &Fx.Controller->GetCaptureDriver());
    TestEqual(TEXT("the config written inside InitializeSensor (and the session start's restatement) carries the owner's capture_point, not \"caller\""),
        Recorder.Sink->CapturePointsOf(*Sensor), FConfigRecordingSink::Repeated(TEXT("tick_post_physics"), 2));

    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("HeldWhileInitializing"));
    return true;
}

// ----------------------------------------------------------------------------
// A segmentation sensor nothing drives stamps lifetimes in its caller's frame numbers
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenBySegManualLifetimesTest,
    "RealisticSensors.DrivenBy.SegLifetimesOfManualSensorInCallerFrames", TestFlags)

bool FRSDrivenBySegManualLifetimesTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem missing on the transient test world."));
        return false;
    }
    DeleteOutputDir(TEXT("SegManual"));

    AStaticMeshActor* Doomed = SpawnSegSubject(Fx.World, TEXT("Doomed"));
    if (!Doomed)
    {
        AddError(TEXT("could not spawn the seg subject"));
        return false;
    }

    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Seg->GetCommonSettings().OutputPath = OutputDir(TEXT("SegManual"));
    Seg->Config.bEnableInstanceOutput = true;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does: Manual enters the world's sensor list only
    ISensorInterface* const SegSensor = Seg;                     // the lifecycle is public on the interface
    SegSensor->InitializeSensor();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        return false;
    }
    TestTrue(TEXT("precondition: nothing drives the sensor"), FSensorInterfaceUtils::FindCaptureDriver(Seg) == nullptr);
    const FString MapPath = Seg->GetExportBasePath() / TEXT("instance_map.json");

    // The caller numbers its frames from 1000.
    int64 PreviousNs = INDEX_NONE;
    auto Capture = [Seg, &PreviousNs](int64 Frame, double WorldSeconds)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, WorldSeconds, PreviousNs);
        PreviousNs = Timing.CaptureEndNs;
        Seg->PerformCapture(Timing);
    };
    Capture(1000, 1.0);
    Capture(1001, 2.0);
    SpawnSegSubject(Fx.World, TEXT("LateSpawn"));
    WS->DispatchPendingRescans();                                 // first frame that can show it: 1002
    Capture(1002, 3.0);
    Doomed->Destroy();                                            // last frame that showed it: 1002
    Capture(1003, 4.0);

    const TSharedPtr<FJsonObject> Map = ReadJsonFile(MapPath);
    SegSensor->ShutdownSensor();
    if (!TestTrue(TEXT("the Manual sensor's instance_map.json is readable"), Map.IsValid()))
    {
        return false;
    }
    auto LastPeriod = [this, &Map](const TCHAR* Name) -> TSharedPtr<FJsonObject>
    {
        const TSharedPtr<FJsonObject> Actor = FindMapActor(Map, Name);
        const TArray<TSharedPtr<FJsonValue>>* Periods = nullptr;
        if (!TestTrue(FString::Printf(TEXT("%s is in the map with a period"), Name),
                Actor.IsValid() && Actor->TryGetArrayField(TEXT("periods"), Periods) && Periods->Num() > 0))
        {
            return nullptr;
        }
        return Periods->Last()->AsObject();
    };
    if (const TSharedPtr<FJsonObject> P = LastPeriod(TEXT("LateSpawn")))
    {
        TestEqual(TEXT("LateSpawn: start_frame is the caller's next frame number"), Num(P, TEXT("start_frame")), static_cast<int64>(1002));
        TestEqual(TEXT("LateSpawn: registered_frame is the caller's next frame number"),
            Num(FindMapActor(Map, TEXT("LateSpawn")), TEXT("registered_frame")), static_cast<int64>(1002));
    }
    if (const TSharedPtr<FJsonObject> P = LastPeriod(TEXT("Doomed")))
    {
        TestEqual(TEXT("Doomed: end_frame is one past the caller's last frame that showed it"), Num(P, TEXT("end_frame")), static_cast<int64>(1003));
    }

    DeleteOutputDir(TEXT("SegManual"));
    return true;
}

// ----------------------------------------------------------------------------
// A non-camera sensor restates its sensor_config at every session start
// ----------------------------------------------------------------------------
//
// A later session that reuses an initialized sensor in the same folder (every controller session:
// its folder has no session level; a world session restarted under the same name) does not
// initialize or reroute it, so only the session start can describe that session.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByNonCameraConfigPerControllerSessionTest,
    "RealisticSensors.DrivenBy.NonCameraConfigRestatedPerControllerSession", TestFlags)

bool FRSDrivenByNonCameraConfigPerControllerSessionTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("NonCameraController"));
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = OutputDir(TEXT("NonCameraController"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::EveryFrame;

    UTestSensor* Sensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Group);
    Sensor->GetCommonSettings().bExportConfigMetadata = true;
    // The real IMU too: it overrides the session start (re-arms its CSV) and calls through.
    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor, FName(TEXT("RestateImu")));
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Imu->GetCommonSettings().bExportConfigMetadata = true;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));

    Fx.Controller->StartCapturing();
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("session 1: the config at init, at session start and at session end"),
        Recorder.Sink->CapturePointsOf(*Sensor), FConfigRecordingSink::Repeated(TEXT("tick_pre_physics"), 3));
    TestEqual(TEXT("session 1, IMU: the config at init, at session start and at session end"),
        Recorder.Sink->CapturePointsOf(*Imu), FConfigRecordingSink::Repeated(TEXT("tick_pre_physics"), 3));

    Recorder.Sink->Configs.Reset();
    Fx.Controller->TickPolicy = ESensorTickPolicy::PostPhysics;
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("precondition: session 2 reused the initialized sensor"), Sensor->InitializeCount, 1);
    TestEqual(TEXT("session 2: the config emitted at its start describes session 2"),
        Recorder.Sink->CapturePointsOf(*Sensor), FString(TEXT("tick_post_physics")));
    TestEqual(TEXT("session 2, IMU: the config emitted at its start describes session 2"),
        Recorder.Sink->CapturePointsOf(*Imu), FString(TEXT("tick_post_physics")));
    Fx.Controller->StopCapturing();

    DeleteOutputDir(TEXT("NonCameraController"));
    return true;
}

// start_recording(fresh=true) into the same session name clears the folder between the two
// sessions: the restated config is the only one the second session's folder gets.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByNonCameraConfigSameNameWorldRestartTest,
    "RealisticSensors.DrivenBy.NonCameraConfigRestatedOnSameNameWorldRestart", TestFlags)

bool FRSDrivenByNonCameraConfigSameNameWorldRestartTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("NonCameraWorldRestart"));
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    WS->Sinks = { Recorder.Name, FName(RS::FileSinkName) };
    UTestSensor* Sensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::World);
    Sensor->GetCommonSettings().bExportConfigMetadata = true;
    const FString Root = FString(OutputRoot) / TEXT("NonCameraWorldRestart");

    WS->StartRecording(ERSRecordingMode::Manual, 0.125f, TEXT("SameName"), Root);
    const FString ConfigPath = Sensor->GetExportBasePath() / TEXT("sensor_config.json");
    WS->StopRecording();
    TestTrue(TEXT("precondition: session 1 wrote its config"), FPaths::FileExists(ConfigPath));

    // What fresh=true does to the folder before the next start.
    IFileManager::Get().DeleteDirectory(*FPaths::GetPath(ConfigPath), /*RequireExists*/ false, /*Tree*/ true);
    Recorder.Sink->Configs.Reset();
    WS->StartRecording(ERSRecordingMode::Manual, 0.125f, TEXT("SameName"), Root);
    TestEqual(TEXT("precondition: the same folder, the initialized sensor reused"),
        Sensor->GetExportBasePath() / TEXT("sensor_config.json"), ConfigPath);
    TestEqual(TEXT("precondition: not re-initialized"), Sensor->InitializeCount, 1);
    TestEqual(TEXT("the second start emitted the config once"), Recorder.Sink->NumConfigsOf(*Sensor), 1);
    TestTrue(TEXT("...and it is on disk in the cleared folder"), FPaths::FileExists(ConfigPath));
    WS->StopRecording();

    DeleteOutputDir(TEXT("NonCameraWorldRestart"));
    return true;
}

// Per world session, a LiDAR / IMU (here the test sensor: USensorBase's own behaviour) emits its
// config exactly when a camera does: init or reroute (a session in a new folder), the session
// start, and the session END (its final session_stats — USensorBase's block since the non-camera
// sensors have one; the cube, also a USensorBase, writes its rendezvous's the same way).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByNonCameraConfigEmissionsPerWorldSessionTest,
    "RealisticSensors.DrivenBy.NonCameraConfigEmissionsPerWorldSession", TestFlags)

bool FRSDrivenByNonCameraConfigEmissionsPerWorldSessionTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("NonCameraEmissions"));
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    WS->Sinks = { Recorder.Name };
    UTestSensor* Sensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::World);
    Sensor->GetCommonSettings().bExportConfigMetadata = true;
    UTestCameraSensor* Camera = NewObject<UTestCameraSensor>(Fx.HostActor);
    Camera->ImageWidth = 16;
    Camera->ImageHeight = 16;
    Camera->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Camera->GetCommonSettings().bExportConfigMetadata = true;
    Fx.HostActor->AddInstanceComponent(Camera);
    Camera->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Camera));
    const FString Root = FString(OutputRoot) / TEXT("NonCameraEmissions");

    struct FSessionCase { const TCHAR* Session; const TCHAR* Label; int32 Expected; };
    for (const FSessionCase& Case : { FSessionCase{ TEXT("A"), TEXT("first session (init, start)"), 2 },
                                      FSessionCase{ TEXT("B"), TEXT("new session name (reroute, start)"), 2 },
                                      FSessionCase{ TEXT("B"), TEXT("same session name again (start)"), 1 } })
    {
        Recorder.Sink->Configs.Reset();
        WS->StartRecording(ERSRecordingMode::Manual, 0.125f, Case.Session, Root);
        WS->StopRecording();
        TestEqual(FString::Printf(TEXT("%s: non-camera sensor, plus its session-end restatement"), Case.Label),
            Recorder.Sink->NumConfigsOf(*Sensor), Case.Expected + 1);
        TestEqual(FString::Printf(TEXT("%s: the camera, plus its session-end restatement"), Case.Label),
            Recorder.Sink->NumConfigsOf(*Camera), Case.Expected + 1);
    }
    TestEqual(TEXT("precondition: one sensor lifetime across the three sessions"), Sensor->InitializeCount, 1);

    DeleteOutputDir(TEXT("NonCameraEmissions"));
    return true;
}

// The restatement follows the sensor's own switch: with bExportConfigMetadata off, a session start
// opens the session in the sensor and emits no config.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByNonCameraConfigOffTest,
    "RealisticSensors.DrivenBy.NonCameraConfigOffEmitsNoneAtSessionStart", TestFlags)

bool FRSDrivenByNonCameraConfigOffTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("NonCameraConfigOff"));
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = OutputDir(TEXT("NonCameraConfigOff"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    UTestSensor* Sensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Group);   // bExportConfigMetadata = false

    Fx.Controller->StartCapturing();
    Fx.Controller->StopCapturing();
    Fx.Controller->StartCapturing();
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("precondition: both sessions were opened in the sensor"), Sensor->SessionStartedCount, 2);
    TestEqual(TEXT("precondition: one sensor lifetime"), Sensor->InitializeCount, 1);
    TestEqual(TEXT("no config at init or at either session start"), Recorder.Sink->NumConfigsOf(*Sensor), 0);

    DeleteOutputDir(TEXT("NonCameraConfigOff"));
    return true;
}

// ----------------------------------------------------------------------------
// A LiDAR's config carries its preset's scan values from init
// ----------------------------------------------------------------------------
//
// InitializeSensor stamps the preset into ScanConfig. A sensor that joins a running session, or one
// in Manual mode, writes its config at init only, so that one has to describe the scan it will make.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByLiDARConfigPresetTest,
    "RealisticSensors.DrivenBy.LiDARConfigCarriesPresetFromInit", TestFlags)

bool FRSDrivenByLiDARConfigPresetTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("LiDARPreset"));
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = OutputDir(TEXT("LiDARPreset"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
    Lidar->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Lidar->GetCommonSettings().bExportConfigMetadata = true;
    Lidar->Outputs.Reset();
    ULiDARSensorPreset* Preset = NewObject<ULiDARSensorPreset_VLP32C>(Lidar);
    Lidar->SensorPreset = Preset;
    if (!TestTrue(TEXT("precondition: the preset differs from the unstamped ScanConfig (channels, points/s, range)"),
            Lidar->ScanConfig.Channels != Preset->Channels && Lidar->ScanConfig.PointsPerSecond != Preset->PointsPerSecond
                && !FMath::IsNearlyEqual(Lidar->ScanConfig.MaxRange, Preset->MaxRangeM * 100.0f)))
    {
        return false;
    }
    Fx.HostActor->AddInstanceComponent(Lidar);
    Lidar->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Lidar));

    Fx.Controller->StartCapturing();          // initializes the sensor (config), then opens the session (config)
    Fx.Controller->StopCapturing();           // ...and the session end restates it with its final session_stats

    // "preset channels points_per_second max_range_m" of each config emitted, in order.
    TArray<FString> Scans;
    if (const TArray<FString>* Texts = Recorder.Sink->Configs.Find(Lidar->GetSensorName()))
    {
        for (const FString& Text : *Texts)
        {
            const TSharedPtr<FJsonObject> Root = ParseJson(Text);
            const TSharedPtr<FJsonObject>* Scan = nullptr;
            FString PresetName;
            Scans.Add(Root.IsValid() && Root->TryGetObjectField(TEXT("scan_config"), Scan) && Root->TryGetStringField(TEXT("preset"), PresetName)
                ? FString::Printf(TEXT("%s %lld %lld %lld"), *PresetName, Num(*Scan, TEXT("channels")),
                    Num(*Scan, TEXT("points_per_second")), Num(*Scan, TEXT("max_range_m")))
                : FString(TEXT("<unreadable>")));
        }
    }
    const FString Expected = FString::Printf(TEXT("%s %d %d %d"), *Preset->ModelName, Preset->Channels,
        Preset->PointsPerSecond, FMath::RoundToInt(Preset->MaxRangeM));
    if (TestEqual(TEXT("three configs: at init, at session start and at session end"), Scans.Num(), 3))
    {
        TestEqual(TEXT("the config written AT INIT carries the preset's scan values"), Scans[0], Expected);
        TestEqual(TEXT("the session start emits the same values again"), Scans[1], Expected);
        TestEqual(TEXT("...and so does the session end"), Scans[2], Expected);
    }

    // `preset` names the preset whose values are IN FORCE — the one applied at init — not whatever
    // SensorPreset points at when a config is written.
    {
        Lidar->SensorPreset = NewObject<ULiDARSensorPreset_OS1_64>(Lidar);   // assigned, not applied
        FSensorMetadataBuilder Builder;
        static_cast<const ISensorInterface*>(Lidar)->PopulateConfigMetadata(Builder);
        const TSharedPtr<FJsonObject> Root = ParseJson(Builder.ToJSON());
        FString PresetName;
        TestTrue(TEXT("precondition: the two presets have different names"), Lidar->SensorPreset->ModelName != Preset->ModelName);
        TestTrue(FString::Printf(TEXT("a preset assigned after init is not named until it is applied (got '%s')"), *PresetName),
            Root.IsValid() && Root->TryGetStringField(TEXT("preset"), PresetName) && PresetName == Preset->ModelName);
    }

    // A preset with no ModelName is still a preset in force: the config names it by its asset
    // name. "None" means no preset was applied.
    {
        ULiDARSensor* Unnamed = NewObject<ULiDARSensor>(Fx.HostActor);
        Unnamed->SensorPreset = NewObject<ULiDARSensorPreset>(Unnamed, FName(TEXT("DA_LiDAR_Unnamed")));
        TestTrue(TEXT("precondition: the base preset class has no model name"), Unnamed->SensorPreset->ModelName.IsEmpty());
        Unnamed->ApplyPreset();
        FSensorMetadataBuilder Builder;
        static_cast<const ISensorInterface*>(Unnamed)->PopulateConfigMetadata(Builder);
        const TSharedPtr<FJsonObject> Root = ParseJson(Builder.ToJSON());
        FString PresetName;
        TestTrue(FString::Printf(TEXT("an applied preset without a ModelName is named by its asset (got '%s')"), *PresetName),
            Root.IsValid() && Root->TryGetStringField(TEXT("preset"), PresetName) && PresetName == TEXT("DA_LiDAR_Unnamed"));
    }

    DeleteOutputDir(TEXT("LiDARPreset"));
    return true;
}

// ----------------------------------------------------------------------------
// A DVS's config carries its preset's values from init
// ----------------------------------------------------------------------------
//
// InitializeSensor stamps an assigned preset into the sensor (resolution, FOV, thresholds). Nothing
// else did: a preset set through attach_sensor's config, or in the editor without pressing
// ApplyPreset, left the defaults in place.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByDVSConfigPresetTest,
    "RealisticSensors.DrivenBy.DVSConfigCarriesPresetFromInit", TestFlags)

bool FRSDrivenByDVSConfigPresetTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("DVSPreset"));
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = OutputDir(TEXT("DVSPreset"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Dvs->GetCommonSettings().bExportConfigMetadata = true;
    Dvs->Outputs.Reset();                                   // nothing is rendered or written but the config
    Dvs->bEnableVisualizationRT = false;
    Dvs->Config.bEnableDiagnosticLog = false;
    Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;   // no GPU under -nullrhi
    UDVSSensorPreset* Preset = NewObject<UDVSSensorPreset_DAVIS346>(Dvs);
    Dvs->SensorPreset = Preset;
    const float PresetFov = Preset->ComputeFOVDegrees();
    if (!TestTrue(TEXT("precondition: the preset differs from the unstamped sensor (resolution, FOV, thresholds)"),
            Dvs->ImageWidth != Preset->ResolutionX && Dvs->ImageHeight != Preset->ResolutionY
                && PresetFov > 0.0f && !FMath::IsNearlyEqual(Dvs->FOVAngle, PresetFov, 0.5f)
                && !FMath::IsNearlyEqual(Dvs->Config.PositiveThreshold, Preset->PositiveThreshold)
                && !FMath::IsNearlyEqual(Dvs->Config.NegativeThreshold, Preset->NegativeThreshold)))
    {
        return false;
    }
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Dvs));

    Fx.Controller->StartCapturing();          // initializes the sensor (config), then opens the session (config)
    Fx.Controller->StopCapturing();           // a camera restates its config at session end too

    const TArray<FString>* Texts = Recorder.Sink->Configs.Find(Dvs->GetSensorName());
    if (TestTrue(TEXT("three configs: at init, at session start and at session end"), Texts && Texts->Num() == 3))
    {
        for (int32 i = 0; i < Texts->Num(); ++i)
        {
            const TCHAR* Which = i == 0 ? TEXT("the config written AT INIT") : i == 1 ? TEXT("the session-start config") : TEXT("the session-end config");
            const TSharedPtr<FJsonObject> Root = ParseJson((*Texts)[i]);
            const TSharedPtr<FJsonObject>* Resolution = nullptr;
            const TSharedPtr<FJsonObject>* Intrinsics = nullptr;
            const TSharedPtr<FJsonObject>* DvsConfig = nullptr;
            FString PresetName;
            if (!TestTrue(FString::Printf(TEXT("%s is readable"), Which),
                    Root.IsValid() && Root->TryGetObjectField(TEXT("resolution"), Resolution)
                        && Root->TryGetObjectField(TEXT("intrinsics"), Intrinsics)
                        && Root->TryGetObjectField(TEXT("dvs_config"), DvsConfig)))
            {
                continue;
            }
            TestTrue(FString::Printf(TEXT("%s names the preset"), Which),
                Root->TryGetStringField(TEXT("preset"), PresetName) && PresetName == Preset->ModelName);
            TestEqual(FString::Printf(TEXT("%s: the preset's width"), Which), Num(*Resolution, TEXT("width")), static_cast<int64>(Preset->ResolutionX));
            TestEqual(FString::Printf(TEXT("%s: the preset's height"), Which), Num(*Resolution, TEXT("height")), static_cast<int64>(Preset->ResolutionY));
            TestEqual(FString::Printf(TEXT("%s: the preset's FOV"), Which),
                static_cast<float>((*Intrinsics)->GetNumberField(TEXT("fov_degrees"))), PresetFov, 1e-2f);
            TestEqual(FString::Printf(TEXT("%s: the preset's positive threshold"), Which),
                static_cast<float>((*DvsConfig)->GetNumberField(TEXT("positive_threshold"))), Preset->PositiveThreshold, 1e-5f);
            TestEqual(FString::Printf(TEXT("%s: the preset's negative threshold"), Which),
                static_cast<float>((*DvsConfig)->GetNumberField(TEXT("negative_threshold"))), Preset->NegativeThreshold, 1e-5f);
        }
    }
    TestEqual(TEXT("the sensor itself carries the preset's width"), Dvs->ImageWidth, Preset->ResolutionX);

    // `preset` names the preset whose values are IN FORCE — the one applied at init — not whatever
    // SensorPreset points at when a config is written.
    {
        Dvs->SensorPreset = NewObject<UDVSSensorPreset_DVXplorer>(Dvs);   // assigned, not applied
        FSensorMetadataBuilder After;
        static_cast<const UCameraSensorBase*>(Dvs)->PopulateConfigMetadata(After);
        const TSharedPtr<FJsonObject> AfterRoot = ParseJson(After.ToJSON());
        FString AfterName;
        TestTrue(FString::Printf(TEXT("a preset assigned after init is not named until it is applied (got '%s')"), *AfterName),
            AfterRoot.IsValid() && AfterRoot->TryGetStringField(TEXT("preset"), AfterName) && AfterName == Preset->ModelName);
        TestEqual(TEXT("...and the sensor still carries the applied preset's width"), Dvs->ImageWidth, Preset->ResolutionX);
    }

    // A preset with no ModelName is still a preset in force: the config names it by its asset
    // name. "None" means no preset was applied.
    {
        UDVSSensor* Unnamed = NewObject<UDVSSensor>(Fx.HostActor);
        Unnamed->SensorPreset = NewObject<UDVSSensorPreset>(Unnamed, FName(TEXT("DA_DVS_Unnamed")));
        TestTrue(TEXT("precondition: the base preset class has no model name"), Unnamed->SensorPreset->ModelName.IsEmpty());
        Unnamed->ApplyPreset();
        FSensorMetadataBuilder UnnamedBuilder;
        static_cast<const UCameraSensorBase*>(Unnamed)->PopulateConfigMetadata(UnnamedBuilder);
        const TSharedPtr<FJsonObject> UnnamedRoot = ParseJson(UnnamedBuilder.ToJSON());
        FString UnnamedName;
        TestTrue(FString::Printf(TEXT("an applied preset without a ModelName is named by its asset (got '%s')"), *UnnamedName),
            UnnamedRoot.IsValid() && UnnamedRoot->TryGetStringField(TEXT("preset"), UnnamedName) && UnnamedName == TEXT("DA_DVS_Unnamed"));
    }

    // No preset: the config says so, as a LiDAR's does.
    UDVSSensor* Bare = NewObject<UDVSSensor>(Fx.HostActor);
    FSensorMetadataBuilder Builder;
    static_cast<const UCameraSensorBase*>(Bare)->PopulateConfigMetadata(Builder);   // public in the base
    const TSharedPtr<FJsonObject> BareRoot = ParseJson(Builder.ToJSON());
    FString BarePreset;
    TestTrue(TEXT("a DVS with no preset writes preset \"None\""),
        BareRoot.IsValid() && BareRoot->TryGetStringField(TEXT("preset"), BarePreset) && BarePreset == TEXT("None"));

    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();   // protected in the sensor, public in the interface
    DeleteOutputDir(TEXT("DVSPreset"));
    return true;
}

// ----------------------------------------------------------------------------
// A controller frame joins the NEXT tick's world frame (RS ADR-0039 decision 1)
// ----------------------------------------------------------------------------
//
// The world recorder captures at OnWorldTickStart, BEFORE the engine advances world time for the
// tick; a controller captures in its component tick, AFTER. Each test tick runs the engine's order:
// the tick-start broadcast at T, the advance to T + dt, the component tick. dt = 0.125 s and T from
// 1.0 s are exact in binary, so every instant converts to whole nanoseconds without rounding.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDrivenByControllerJoinsNextWorldFrameTest,
    "RealisticSensors.DrivenBy.ControllerFrameJoinsNextWorldFrame", TestFlags)

bool FRSDrivenByControllerJoinsNextWorldFrameTest::RunTest(const FString& Parameters)
{
    DeleteOutputDir(TEXT("JoinsNextWorldFrame"));
    constexpr double Start = 1.0;
    constexpr float Dt = 0.125f;
    constexpr int64 DtNs = 125000000;
    constexpr int32 Ticks = 4;

    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FConfigRecordingSink> Recorder(TEXT("rs_test_driven_by"));
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { Recorder.Name };
    Fx.Controller->Sinks = { Recorder.Name };
    Fx.Controller->OutputPath = OutputDir(TEXT("JoinsNextWorldFrame")) / TEXT("Controller");
    Fx.Controller->TickPolicy = ESensorTickPolicy::EveryFrame;
    UTestSensor* WorldSensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::World);
    UTestSensor* ControllerSensor = AddTestSensor(Fx, Fx.HostActor, ESensorControlMode::Group);

    Fx.World->TimeSeconds = Start;
    if (!TestTrue(TEXT("the world session started"), WS->StartRecording(ERSRecordingMode::EveryFrame, Dt,
            TEXT("JoinsNextWorldFrame"), FString(OutputRoot) / TEXT("JoinsNextWorldFrame"))))
    {
        return false;
    }
    Fx.Controller->StartCapturing();

    for (int32 N = 0; N < Ticks; ++N)
    {
        const double T = Start + N * static_cast<double>(Dt);
        Fx.World->TimeSeconds = T;
        FWorldDelegates::OnWorldTickStart.Broadcast(Fx.World, LEVELTICK_All, Dt);   // the world recorder: at T
        Fx.World->TimeSeconds = T + Dt;                                              // the engine advances world time
        Fx.Controller->TickComponent(Dt, LEVELTICK_All, nullptr);                    // the controller: at T + dt
    }
    Fx.Controller->StopCapturing();
    WS->StopRecording();

    const TArray<FSensorTimingInfo>& WorldFrames = WorldSensor->ObservedTimings;
    const TArray<FSensorTimingInfo>& ControllerFrames = ControllerSensor->ObservedTimings;
    if (!TestEqual(TEXT("the world recorder captured once per tick"), WorldFrames.Num(), Ticks)
        || !TestEqual(TEXT("the controller captured once per tick"), ControllerFrames.Num(), Ticks))
    {
        return false;
    }
    for (int32 N = 0; N < Ticks; ++N)
    {
        TestEqual(FString::Printf(TEXT("tick %d: the world frame is stamped at the tick's start (%lld ns)"), N, WorldFrames[N].CaptureEndNs),
            WorldFrames[N].CaptureEndNs, FSensorTimingInfo::WorldSecondsToNs(Start + N * static_cast<double>(Dt)));
        TestEqual(FString::Printf(TEXT("tick %d: the controller frame is exactly one DeltaSeconds after the world frame of the same tick (%lld vs %lld ns)"),
                N, ControllerFrames[N].CaptureEndNs, WorldFrames[N].CaptureEndNs),
            ControllerFrames[N].CaptureEndNs - WorldFrames[N].CaptureEndNs, DtNs);
        if (N + 1 < Ticks)
        {
            TestEqual(FString::Printf(TEXT("tick %d: the controller frame carries the capture_end_ns of the world frame of tick %d (%lld vs %lld ns)"),
                    N, N + 1, ControllerFrames[N].CaptureEndNs, WorldFrames[N + 1].CaptureEndNs),
                ControllerFrames[N].CaptureEndNs, WorldFrames[N + 1].CaptureEndNs);
        }
    }

    DeleteOutputDir(TEXT("JoinsNextWorldFrame"));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
