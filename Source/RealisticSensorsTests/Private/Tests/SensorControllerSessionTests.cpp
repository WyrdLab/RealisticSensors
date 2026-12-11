// Controller-driven sessions and the readback account across lifecycle events
// (added 2026-09-26).
//
//   Controller.StopCapturing.DrainsTail      a USensorController session ends the way a world
//                                            session does: the frames still in flight at
//                                            StopCapturing are exported (RS ADR-0035's
//                                            session-end drain); the sensor stays initialized.
//   Controller.FolderCollisionRefused        a Group sensor whose folder another of the
//                                            controller's sensors holds in the session (two hosts
//                                            with one RS_Name) is refused for it: not initialized
//                                            or captured.
//   Controller.UnregisterMidCaptureDrainsTail a Group sensor unregistered while its controller
//                                            captures (detach, EndPlay) closes its session first:
//                                            its in-flight tail is exported, as the world's does.
//   Controller.DetachModeSwitchKeepsTail     detach_sensor sets the sensor Manual BEFORE destroying
//                                            it: a Group sensor still has its session closed by
//                                            its controller (the tail is kept), and a World
//                                            one is closed exactly once (by the world subsystem).
//   Controller.WorldSensorNotInitializedByController
//                                            a World sensor the running world session
//                                            refuses (taken folder) is NOT initialized by a
//                                            capturing controller it is registered with (Gap B).
//   CameraSensor.SetFrameCounterForgetsDeadlines
//                                            SetFrameCounter drops the rendezvous' companion
//                                            deadlines along with the queues (the real path).
//   CameraSensor.SessionStats.RerouteIsNotFinal
//                                            a camera rerouted to another folder writes that
//                                            folder a sensor_config whose session_stats are NOT
//                                            the previous session's final account.
//   CameraSensor.SessionStats.CubeReinitAndRerouteAreNotFinal
//                                            the cube (a USensorBase, with its own rendezvous) —
//                                            neither a re-init nor a reroute restates the old
//                                            session's `final: true` stats.
//   CameraSensor.SessionStats.CubeSameFolderSessionStartIsNotFinal
//                                            the cube reused by a session in the SAME folder: the
//                                            session start rewrites the config with the stats reset
//                                            (not final), before the session end makes them final.
//   SensorBase.SessionStats.NonCameraLifecycle
//                                            a LiDAR and an IMU (USensorBase, no rendezvous) write
//                                            the same block: not final at init, at a session
//                                            start (same folder too) and after a reroute; final
//                                            at the session end, with the session's own counts —
//                                            frames captured / exported, the export account, and
//                                            for the IMU the rows written and dropped.
//   Lifecycle.ShutdownMidSessionDrainsTail.Controller
//                                            a Group sensor shut down while its controller's
//                                            session holds it, then unregistered, leaves the
//                                            session first: its in-flight tail is exported and its
//                                            session_stats are written final. (NOTE: not the bare
//                                            name: a test whose full name equals another test's
//                                            dotted group path — "X.Y" beside "X.Y.Z" — is
//                                            dropped from the run silently; the bare name beside
//                                            .World ran 13 of 14 Lifecycle tests.)
//   Lifecycle.ShutdownMidSessionDrainsTail.World
//                                            the same in a world Manual session (a manual capture
//                                            exports its frame in the capture: what a shutdown
//                                            loses there is the final session_stats).
//   Lifecycle.ActorEndPlayMidSessionDrainsTail
//                                            a sensor on its OWN actor (not the controller's host)
//                                            whose actor ends play mid-session: EndPlay unregisters,
//                                            then shuts down — the tail and final stats are kept.
//   Lifecycle.DrainRunsBeforeTeardown        the session is left BEFORE the sensor's own teardown
//                                            runs: a sensor whose teardown empties the per-frame
//                                            state its export reads (thermal's CaptureViewByFrame)
//                                            still exports its tail.
//   Lifecycle.ShutdownInsideSessionEndDoesNotRecurse
//                                            a sensor that shuts itself down inside its own
//                                            OnRecordingSessionEnded is closed once — shut down
//                                            mid-session, and ended by StopCapturing: its tail is
//                                            exported once and its stats written final, no recursion.
//   Lifecycle.LeftSensorMetadataNotFlushed   a sensor that left the running session (shut down,
//                                            then initialized again directly) is not given the
//                                            per-tick metadata flush: its files there are final.
// (No thermal variant of these: under -nullrhi every readback of a real thermal sensor is refused,
// so it exports no frame; the test cameras' fake queues stand in.)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Controller.StopCapturing+RealisticSensors.CameraSensor.SessionStats; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorExportUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "InertialSensors/IMUSensor.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FString SessionTestDir(const TCHAR* Leaf)
    {
        return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                               TEXT("RealisticSensorsTests"), TEXT("ControllerSession"), Leaf);
    }

    /** `session_stats.final` of the sensor_config.json in Dir: 1 true, 0 false, -1 unreadable. */
    int32 FinalFlagIn(const FString& Dir)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        if (!FFileHelper::LoadFileToString(Text, *(Dir / TEXT("sensor_config.json")))) { return -1; }
        TSharedPtr<FJsonObject> Root;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid()) { return -1; }
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        bool bFinal = false;
        if (!Root->TryGetObjectField(TEXT("session_stats"), Stats) || !(*Stats)->TryGetBoolField(TEXT("final"), bFinal))
        {
            return -1;
        }
        return bFinal ? 1 : 0;
    }

    /** An integer of `session_stats` in Dir's sensor_config.json; -999 when it is not there. */
    int64 StatIn(const FString& Dir, const TCHAR* Key)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        TSharedPtr<FJsonObject> Root;
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        double Value = -999.0;
        if (!FFileHelper::LoadFileToString(Text, *(Dir / TEXT("sensor_config.json")))
            || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid()
            || !Root->TryGetObjectField(TEXT("session_stats"), Stats) || !(*Stats)->TryGetNumberField(Key, Value))
        {
            return -999;
        }
        return static_cast<int64>(Value);
    }
}

// ----------------------------------------------------------------------------
// A controller session's in-flight tail is exported at StopCapturing
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerStopDrainsTailTest,
    "RealisticSensors.Controller.StopCapturing.DrainsTail", TestFlags)

bool FRSControllerStopDrainsTailTest::RunTest(const FString& Parameters)
{
    // A free-running session exports each frame a few ticks after its capture, so its last
    // frames are still queued when it stops. The world recorder drains them at session end;
    // a controller session used to end in ShutdownSensor, which discarded them.
    RealisticSensorsTests::FControllerFixture Fx;
    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
    Fx.Controller->StartCapturing();
    if (!S->IsInitialized())
    {
        AddError(TEXT("the test camera sensor did not initialize under this RHI"));
        return false;
    }

    // Four captures whose readbacks have not landed by the time the session stops.
    for (int32 i = 0; i < 4; ++i) { Fx.Controller->CaptureNow(); }
    TestEqual(TEXT("precondition: nothing exported while the frames were in flight"), S->Exported.Num(), 0);
    for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }   // the GPU catches up

    Fx.Controller->StopCapturing();
    TestEqual(TEXT("StopCapturing exported every captured frame"), S->Exported.Num(), 4);
    for (int32 i = 0; i < S->Exported.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("exported in order (%d)"), i), S->Exported[i], (int64)i);
    }
    TestTrue(TEXT("...and left the sensor initialized (stop is not shutdown)"), S->IsInitialized());
    ISensorInterface* Life = S;
    Life->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerUnregisterDrainsTailTest,
    "RealisticSensors.Controller.UnregisterMidCaptureDrainsTail", TestFlags)

bool FRSControllerUnregisterDrainsTailTest::RunTest(const FString& Parameters)
{
    // detach_sensor / EndPlay unregister a sensor BEFORE its ShutdownSensor. The world subsystem
    // ends the session for it there; the controller did not, so a Group sensor detached
    // mid-capture lost its in-flight tail to ShutdownSensor.
    RealisticSensorsTests::FControllerFixture Fx;
    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
    Fx.Controller->StartCapturing();
    if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }

    for (int32 i = 0; i < 3; ++i) { Fx.Controller->CaptureNow(); }
    for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }
    Fx.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(S));
    TestEqual(TEXT("unregistering mid-capture exported the in-flight frames"), S->Exported.Num(), 3);
    Fx.Controller->StopCapturing();
    ISensorInterface* Life = S;
    Life->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDetachModeSwitchTest,
    "RealisticSensors.Controller.DetachModeSwitchKeepsTail", TestFlags)

bool FRSControllerDetachModeSwitchTest::RunTest(const FString& Parameters)
{
    // The detach_sensor handler's sequence: ControlMode = Manual, then DestroyComponent -> EndPlay
    // -> UnregisterSensorFromControllers. (DestroyComponent runs EndPlay only for a component that
    // has begun play, which the -nullrhi fixture world never does, so the test runs the sequence
    // EndPlay runs.) Gating the controller's session end on the CURRENT mode skipped it.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    // Group: the controller closes it, and its in-flight tail is exported.
    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(S);
    Fx.Controller->StartCapturing();
    if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
    for (int32 i = 0; i < 3; ++i) { Fx.Controller->CaptureNow(); }
    for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;   // what detach_sensor does first
    FSensorInterfaceUtils::UnregisterSensorFromControllers(S);           // what its EndPlay does
    TestEqual(TEXT("Group: the detached sensor's tail was exported"), S->Exported.Num(), 3);
    ISensorInterface* Life = S;
    Life->ShutdownSensor();

    // World, during a world session: the world subsystem owns it and closes it — once.
    if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("DetachModeSwitch"), TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("the session did not start"));
        return false;
    }
    UTestSensor* W = NewObject<UTestSensor>(Fx.HostActor, FName(TEXT("WorldDetach")));
    W->GetCommonSettings().ControlMode = ESensorControlMode::World;
    W->GetCommonSettings().bExportConfigMetadata = false;
    Fx.HostActor->AddInstanceComponent(W);
    W->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(W);
    TestTrue(TEXT("World: the world session initialized it"), W->IsInitialized());
    W->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    FSensorInterfaceUtils::UnregisterSensorFromControllers(W);
    TestEqual(TEXT("World: its session was closed exactly once"), W->SessionEndedCount, 1);

    Fx.Controller->StopCapturing();
    WS->StopRecording();
    IFileManager::Get().DeleteDirectory(*FPaths::Combine(
        FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("DetachModeSwitch")),
        /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerWorldSensorRefusedTest,
    "RealisticSensors.Controller.WorldSensorNotInitializedByController", TestFlags)

bool FRSControllerWorldSensorRefusedTest::RunTest(const FString& Parameters)
{
    // RegisterSensorWithControllers registered a WorldPriority sensor (a mode since deleted, RS
    // ADR-0039: world-driven, registered with both owners) with its controller FIRST, and the
    // controller's Gap B initialized any sensor registering while it captures — so a sensor the
    // world session then refused (taken folder) was initialized anyway and wrote its files to a
    // default path (found in review). The world subsystem owns a World
    // sensor; a controller it is registered with (here directly: RegisterSensorWithControllers
    // no longer does) neither initializes nor captures it.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    auto Host = [&Fx](const TCHAR* Name)
    {
        FActorSpawnParameters P;
        P.Name = FName(Name);
        AActor* A = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        A->Tags.Add(FName(TEXT("RS_Name=WorldTwin")));
        return A;
    };
    auto Sensor = [](AActor* H, ESensorControlMode Mode)
    {
        UTestSensor* S = NewObject<UTestSensor>(H, FName(TEXT("Cam")));
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = false;
        H->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    };
    if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("WorldSensorRefused"), TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("the session did not start"));
        return false;
    }
    Fx.Controller->StartCapturing();

    UTestSensor* A = Sensor(Host(TEXT("TwinHost_A")), ESensorControlMode::World);
    FSensorInterfaceUtils::RegisterSensorWithControllers(A);
    TestTrue(TEXT("the holder is recorded"), A->IsInitialized());

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    UTestSensor* B = Sensor(Host(TEXT("TwinHost_B")), ESensorControlMode::World);
    B->GetCommonSettings().TargetController = Fx.Controller;
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(B));   // the controller first, then the world
    FSensorInterfaceUtils::RegisterSensorWithControllers(B);
    TestTrue(TEXT("the world session refused it"), WS->FindSessionFolderRefusal(B) != nullptr);
    TestEqual(TEXT("...and nothing initialized it (it writes nothing)"), B->InitializeCount, 0);
    Fx.Controller->CaptureNow();
    TestEqual(TEXT("...nor did the controller capture it"), B->CaptureCount, 0);

    Fx.Controller->StopCapturing();
    WS->StopRecording();
    IFileManager::Get().DeleteDirectory(*FPaths::Combine(
        FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("WorldSensorRefused")),
        /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSetFrameCounterDeadlinesTest,
    "RealisticSensors.CameraSensor.SetFrameCounterForgetsDeadlines", TestFlags)

bool FRSCameraSetFrameCounterDeadlinesTest::RunTest(const FString& Parameters)
{
    // The real camera path: a frame whose primary landed while its companion is pending has a
    // deadline; SetFrameCounter restarts numbering, so it must forget it (FReadbackRendezvous::
    // OnQueuesReset; the pure rule is RealisticSensors.ReadbackRendezvous.QueueResetForgetsDeadlines).
    RealisticSensorsTests::FControllerFixture Fx;
    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->bWithCompanion = true;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    ISensorInterface* Life = S;
    Life->InitializeSensor();
    if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
    Life->OnRecordingSessionStarted();

    FSensorTimingInfo T;
    T.FrameNumber = 0;
    S->PerformCapture(T);
    for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }   // primary lands, companion not
    T.FrameNumber = 1;
    S->PerformCapture(T);
    if (!TestTrue(TEXT("precondition: frame 0 waits on its companion with a deadline"),
            S->GetRendezvous().NumFrameDeadlines() > 0 && S->Exported.Num() == 0))
    {
        Life->ShutdownSensor();
        return false;
    }
    Life->SetFrameCounter(0);
    TestEqual(TEXT("SetFrameCounter forgot every companion deadline"), S->GetRendezvous().NumFrameDeadlines(), 0);
    Life->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// A controller refuses a second sensor on a taken folder
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerFolderCollisionTest,
    "RealisticSensors.Controller.FolderCollisionRefused", TestFlags)

bool FRSControllerFolderCollisionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    auto Host = [&Fx](const TCHAR* Name)
    {
        FActorSpawnParameters P;
        P.Name = FName(Name);
        AActor* A = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        A->Tags.Add(FName(TEXT("RS_Name=Twin")));
        return A;
    };
    auto Sensor = [&Fx](AActor* H)
    {
        UTestSensor* S = NewObject<UTestSensor>(H, FName(TEXT("Cam")));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        S->GetCommonSettings().bExportConfigMetadata = false;
        H->AddInstanceComponent(S);
        S->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    };
    // Judged when the session begins (RealisticSensors.Controller.Driver.FoldersJudgedPerSession).
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    UTestSensor* A = Sensor(Host(TEXT("TwinHost_A")));
    UTestSensor* B = Sensor(Host(TEXT("TwinHost_B")));

    Fx.Controller->StartCapturing();
    TestTrue(TEXT("the second sensor on the folder is refused"), Fx.Controller->FindFolderRefusal(B) != nullptr);
    TestTrue(TEXT("...not the first"), Fx.Controller->FindFolderRefusal(A) == nullptr);
    Fx.Controller->CaptureNow();
    TestEqual(TEXT("the holder is initialized and captured"), A->CaptureCount, 1);
    TestFalse(TEXT("the refused sensor is not initialized"), B->IsInitialized());
    TestEqual(TEXT("...nor captured"), B->CaptureCount, 0);
    Fx.Controller->StopCapturing();

    Fx.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(B));
    TestTrue(TEXT("unregistering clears the refusal"), Fx.Controller->FindFolderRefusal(B) == nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// A reroute never restates the previous session's final readback account
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraRerouteStatsNotFinalTest,
    "RealisticSensors.CameraSensor.SessionStats.RerouteIsNotFinal", TestFlags)

bool FRSCameraRerouteStatsNotFinalTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FString DirA = SessionTestDir(TEXT("CamA"));
    const FString DirB = SessionTestDir(TEXT("CamB"));
    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);

    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = true;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->GetCommonSettings().OutputPath = DirA;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    ISensorInterface* Life = S;
    Life->InitializeSensor();
    if (!S->IsInitialized())
    {
        AddError(TEXT("the test camera sensor did not initialize under this RHI"));
        return false;
    }
    Life->OnRecordingSessionStarted();
    Life->OnRecordingSessionEnded();
    TestEqual(TEXT("precondition: the ended session's config is final"), FinalFlagIn(DirA), 1);

    // The next session's folder: its config is not the old session's final account.
    S->GetCommonSettings().OutputPath = DirB;
    Life->OnExportPathChanged();
    TestEqual(TEXT("the rerouted folder's config is not final"), FinalFlagIn(DirB), 0);

    Life->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCubeStatsNotFinalTest,
    "RealisticSensors.CameraSensor.SessionStats.CubeReinitAndRerouteAreNotFinal", TestFlags)

bool FRSCubeStatsNotFinalTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FString DirA = SessionTestDir(TEXT("CubeA"));
    const FString DirB = SessionTestDir(TEXT("CubeB"));
    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);

    USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor);
    Cube->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Cube->GetCommonSettings().bExportConfigMetadata = true;
    Cube->GetCommonSettings().bExportFrameMetadata = false;
    Cube->GetCommonSettings().OutputPath = DirA;
    Cube->FaceResolution = 16;
    Fx.HostActor->AddInstanceComponent(Cube);
    Cube->RegisterComponent();
    ISensorInterface* Life = Cube;

    // Re-init: a session ends (final), the sensor shuts down and initializes again.
    Life->InitializeSensor();
    if (!Cube->IsInitialized())
    {
        AddError(TEXT("the cube did not initialize under this RHI"));
        return false;
    }
    Life->OnRecordingSessionStarted();
    Life->OnRecordingSessionEnded();
    TestEqual(TEXT("precondition: the ended session's config is final"), FinalFlagIn(DirA), 1);
    Life->ShutdownSensor();
    Life->InitializeSensor();
    TestEqual(TEXT("re-init: the config written at init is not final"), FinalFlagIn(DirA), 0);

    // Reroute: a session ends (final), the sensor is pointed at another folder.
    Life->OnRecordingSessionStarted();
    Life->OnRecordingSessionEnded();
    TestEqual(TEXT("precondition: final again"), FinalFlagIn(DirA), 1);
    Cube->GetCommonSettings().OutputPath = DirB;
    Life->OnExportPathChanged();
    TestEqual(TEXT("reroute: the new folder's config is not final"), FinalFlagIn(DirB), 0);

    Life->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// The cube resets its session stats and THEN calls through to the interface's default, which
// restates the config: a session in the same folder (no re-init, no reroute) must not leave the
// previous session's final account standing, nor restate it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCubeSameFolderStartNotFinalTest,
    "RealisticSensors.CameraSensor.SessionStats.CubeSameFolderSessionStartIsNotFinal", TestFlags)

bool FRSCubeSameFolderStartNotFinalTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FString Dir = SessionTestDir(TEXT("CubeSameFolder"));
    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);

    USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor);
    Cube->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Cube->GetCommonSettings().bExportConfigMetadata = true;
    Cube->GetCommonSettings().bExportFrameMetadata = false;
    Cube->GetCommonSettings().OutputPath = Dir;
    Cube->FaceResolution = 16;
    Fx.HostActor->AddInstanceComponent(Cube);
    Cube->RegisterComponent();
    ISensorInterface* Life = Cube;

    Life->InitializeSensor();
    if (!Cube->IsInitialized())
    {
        AddError(TEXT("the cube did not initialize under this RHI"));
        return false;
    }
    Life->OnRecordingSessionStarted();
    Life->OnRecordingSessionEnded();
    TestEqual(TEXT("precondition: the ended session's config is final"), FinalFlagIn(Dir), 1);

    Life->OnRecordingSessionStarted();                   // the next session, same folder
    TestEqual(TEXT("the session start rewrote the config, its stats reset first"), FinalFlagIn(Dir), 0);
    Life->OnRecordingSessionEnded();
    TestEqual(TEXT("...and the session end makes them final again"), FinalFlagIn(Dir), 1);

    Life->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// LiDAR and IMU: the session_stats block of a sensor with no readback queues
// ----------------------------------------------------------------------------
//
// They wrote none: a file of theirs the export queue refused was counted for the session only,
// and nothing in their sensor_config.json said how many frames the session held.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSensorBaseSessionStatsLifecycleTest,
    "RealisticSensors.SensorBase.SessionStats.NonCameraLifecycle", TestFlags)

bool FRSSensorBaseSessionStatsLifecycleTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
    Lidar->Outputs.Reset();
    Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("csv"), ELiDAROutputType::PointCloudCSV));
    Lidar->bShowScanPreview = false;
    Lidar->ScanConfig.PointsPerSecond = 1000;
    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->FlushInterval = 0;                         // rows are written at the session's end

    struct FCase { USceneComponent* Comp; ISensorInterface* Life; const TCHAR* Name; bool bImu; };
    for (const FCase& Case : { FCase{ Lidar, Lidar, TEXT("LiDAR"), false }, FCase{ Imu, Imu, TEXT("IMU"), true } })
    {
        const FString DirA = SessionTestDir(*FString::Printf(TEXT("%sA"), Case.Name));
        const FString DirB = SessionTestDir(*FString::Printf(TEXT("%sB"), Case.Name));
        auto What = [&Case](const TCHAR* Text) { return FString::Printf(TEXT("%s: %s"), Case.Name, Text); };
        Case.Life->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Case.Life->GetCommonSettings().bExportConfigMetadata = true;
        Case.Life->GetCommonSettings().bExportFrameMetadata = false;
        Case.Life->GetCommonSettings().OutputPath = DirA;
        Fx.HostActor->AddInstanceComponent(Case.Comp);
        Case.Comp->RegisterComponent();

        Case.Life->InitializeSensor();
        TestEqual(What(TEXT("the config written at init carries session_stats, not final")), FinalFlagIn(DirA), 0);

        // A session of three captures (the first has no interval), 1/16 s apart: under one LiDAR
        // slice at its 10 Hz default (a longer interval is capped, with a Warning), and exact in
        // binary, so the float interval the LiDAR compares cannot round past the slice.
        Case.Life->OnRecordingSessionStarted();
        TestEqual(What(TEXT("the config restated at session start is not final")), FinalFlagIn(DirA), 0);
        int64 PreviousNs = INDEX_NONE;
        for (int32 Frame = 0; Frame < 3; ++Frame)
        {
            const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.0625 * Frame, PreviousNs);
            PreviousNs = Timing.CaptureEndNs;
            TestTrue(What(TEXT("capture accepted")), Case.Life->PerformCapture(Timing));
        }
        Case.Life->OnRecordingSessionEnded();
        TestEqual(What(TEXT("the session end makes the stats final")), FinalFlagIn(DirA), 1);
        TestEqual(What(TEXT("frames_captured")), StatIn(DirA, TEXT("frames_captured")), (int64)3);
        TestEqual(What(TEXT("frames_exported")), StatIn(DirA, TEXT("frames_exported")), (int64)3);
        TestEqual(What(TEXT("frames_unaccounted")), StatIn(DirA, TEXT("frames_unaccounted")), (int64)0);
        TestEqual(What(TEXT("files_skipped")), StatIn(DirA, TEXT("files_skipped")), (int64)0);
        TestEqual(What(TEXT("export_waits")), StatIn(DirA, TEXT("export_waits")), (int64)0);
        TestEqual(What(TEXT("export_wait_ms")), StatIn(DirA, TEXT("export_wait_ms")), (int64)0);
        // Only the IMU has rows: every one written by the session-end flush, none dropped.
        TestEqual(What(TEXT("rows_written")), StatIn(DirA, TEXT("rows_written")), Case.bImu ? (int64)3 : (int64)-999);
        TestEqual(What(TEXT("rows_dropped")), StatIn(DirA, TEXT("rows_dropped")), Case.bImu ? (int64)0 : (int64)-999);

        // The next session in the SAME folder starts from zero, not from that final account.
        Case.Life->OnRecordingSessionStarted();
        TestEqual(What(TEXT("a session start in the same folder is not final")), FinalFlagIn(DirA), 0);
        TestEqual(What(TEXT("...and its counts start again")), StatIn(DirA, TEXT("frames_captured")), (int64)0);
        TestTrue(What(TEXT("one capture")), Case.Life->PerformCapture(FSensorTimingInfo::AtCapture(0, 5.0, INDEX_NONE)));
        Case.Life->OnRecordingSessionEnded();
        TestEqual(What(TEXT("the second session's own count")), StatIn(DirA, TEXT("frames_captured")), (int64)1);
        TestEqual(What(TEXT("precondition: final again")), FinalFlagIn(DirA), 1);

        // A reroute opens another folder: its config is not the ended session's final account.
        Case.Life->GetCommonSettings().OutputPath = DirB;
        Case.Life->OnExportPathChanged();
        TestEqual(What(TEXT("reroute: the new folder's config is not final")), FinalFlagIn(DirB), 0);

        // Nor does a re-init restate it.
        Case.Life->OnRecordingSessionStarted();
        Case.Life->OnRecordingSessionEnded();
        TestEqual(What(TEXT("precondition: final in the new folder")), FinalFlagIn(DirB), 1);
        Case.Life->ShutdownSensor();
        Case.Life->InitializeSensor();
        TestEqual(What(TEXT("re-init: the config written at init is not final")), FinalFlagIn(DirB), 0);
        Case.Life->ShutdownSensor();
    }

    IFileManager::Get().DeleteDirectory(*SessionTestDir(TEXT("")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// A sensor shut down while a running session holds it leaves the session first
// ----------------------------------------------------------------------------
//
// Each captures 3 frames, lands their readbacks, then ends the sensor's part in the session; the
// tail must be exported and the config's session_stats written final. (Report #15: a shutdown
// that ran before the unregister discarded the tail, and the unregister's close then skipped the
// uninitialized sensor.)

namespace
{
    /** A test camera exporting its config (session_stats) and no frame metadata, on Host. */
    UTestCameraSensor* LifecycleCamera(AActor* Host, ESensorControlMode Mode)
    {
        UTestCameraSensor* S = NewObject<UTestCameraSensor>(Host);
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = true;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    /** Shut S down while its controller's session holds it, then unregister it; the export count
     *  and the final flag afterwards. The shared body of the controller rows. */
    void ShutdownMidControllerSession(FAutomationTestBase& Test, bool bExportNeedsCapturedTiming)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestCameraSensor* S = LifecycleCamera(Fx.HostActor, ESensorControlMode::Group);
        S->bExportNeedsCapturedTiming = bExportNeedsCapturedTiming;
        const TScriptInterface<ISensorInterface> If(S);
        Fx.Controller->RegisterSensor(If);
        Fx.Controller->StartCapturing();
        if (!S->IsInitialized()) { Test.AddError(TEXT("the test camera sensor did not initialize")); return; }
        const FString Dir = S->GetExportBasePath();

        for (int32 i = 0; i < 3; ++i) { Fx.Controller->CaptureNow(); }
        for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }
        Test.TestEqual(TEXT("precondition: nothing exported while the frames were in flight"), S->Exported.Num(), 0);

        ISensorInterface* Life = S;
        Life->ShutdownSensor();
        Fx.Controller->UnregisterSensor(If);
        Test.TestEqual(TEXT("shutting down mid-session exported the in-flight frames"), S->Exported.Num(), 3);
        Test.TestEqual(TEXT("...and wrote the session's final session_stats"), FinalFlagIn(Dir), 1);
        Fx.Controller->StopCapturing();
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleShutdownDrainsTailTest,
    "RealisticSensors.Lifecycle.ShutdownMidSessionDrainsTail.Controller", TestFlags)

bool FRSLifecycleShutdownDrainsTailTest::RunTest(const FString& Parameters)
{
    ShutdownMidControllerSession(*this, /*bExportNeedsCapturedTiming*/ false);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleShutdownDrainsTailWorldTest,
    "RealisticSensors.Lifecycle.ShutdownMidSessionDrainsTail.World", TestFlags)

bool FRSLifecycleShutdownDrainsTailWorldTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    UTestCameraSensor* S = LifecycleCamera(Fx.HostActor, ESensorControlMode::World);
    S->bSynchronousFlushLands = true;   // a manual capture's readbacks land in the capture
    const TScriptInterface<ISensorInterface> If(S);
    WS->RegisterSensor(If);
    if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("LifecycleShutdownWorld"), TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("the session did not start"));
        return false;
    }
    if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); WS->StopRecording(); return false; }
    const FString Dir = S->GetExportBasePath();

    for (int32 i = 0; i < 3; ++i)
    {
        int64 Frame = INDEX_NONE; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString Error;
        TestTrue(TEXT("precondition: the manual capture succeeded"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    }
    for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }

    ISensorInterface* Life = S;
    Life->ShutdownSensor();
    WS->UnregisterSensor(If);
    TestEqual(TEXT("every captured frame was exported"), S->Exported.Num(), 3);
    TestEqual(TEXT("shutting down mid-session wrote the session's final session_stats"), FinalFlagIn(Dir), 1);
    WS->StopRecording();
    IFileManager::Get().DeleteDirectory(*FPaths::Combine(
        FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("LifecycleShutdownWorld")),
        /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleActorEndPlayDrainsTailTest,
    "RealisticSensors.Lifecycle.ActorEndPlayMidSessionDrainsTail", TestFlags)

bool FRSLifecycleActorEndPlayDrainsTailTest::RunTest(const FString& Parameters)
{
    // The sensor's OWN actor, not Fx.HostActor: the controller's EndPlay would end the session
    // for every sensor and hide what the sensor's own EndPlay does.
    RealisticSensorsTests::FControllerFixture Fx;
    AActor* Own = Fx.World->SpawnActor<AActor>();
    if (!Own) { AddError(TEXT("could not spawn the sensor's actor")); return false; }
    UTestCameraSensor* S = LifecycleCamera(Own, ESensorControlMode::Group);
    S->GetCommonSettings().TargetController = Fx.Controller;
    Own->DispatchBeginPlay();   // BeginPlay -> RegisterSensorWithControllers
    Fx.Controller->StartCapturing();
    if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
    const FString Dir = S->GetExportBasePath();

    for (int32 i = 0; i < 3; ++i) { Fx.Controller->CaptureNow(); }
    for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }
    TestEqual(TEXT("precondition: nothing exported while the frames were in flight"), S->Exported.Num(), 0);

    Own->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
    TestFalse(TEXT("precondition: EndPlay shut the sensor down"), S->IsInitialized());
    TestEqual(TEXT("the actor's EndPlay exported the in-flight frames"), S->Exported.Num(), 3);
    TestEqual(TEXT("...and wrote the session's final session_stats"), FinalFlagIn(Dir), 1);
    Fx.Controller->StopCapturing();
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleDrainBeforeTeardownTest,
    "RealisticSensors.Lifecycle.DrainRunsBeforeTeardown", TestFlags)

bool FRSLifecycleDrainBeforeTeardownTest::RunTest(const FString& Parameters)
{
    // Every sensor's own teardown runs before its base's, and may free what its export reads
    // (thermal: CaptureViewByFrame). The session has to be left before ANY of it: a drain run
    // from the base's teardown would find nothing to export.
    ShutdownMidControllerSession(*this, /*bExportNeedsCapturedTiming*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleShutdownInsideCloseTest,
    "RealisticSensors.Lifecycle.ShutdownInsideSessionEndDoesNotRecurse", TestFlags)

bool FRSLifecycleShutdownInsideCloseTest::RunTest(const FString& Parameters)
{
    // A sensor is still held while it closes (it is marked left after: DrivenBy.HeldWhileLeavingSession),
    // so a ShutdownSensor from inside its own OnRecordingSessionEnded came back to the close —
    // ShutdownSensor -> LeaveSession -> OnRecordingSessionEnded -> ... until the stack overflowed.
    // Both closes: the leave of a shutdown mid-session, and the session end.
    for (const bool bMidSession : { true, false })
    {
        const TCHAR* Case = bMidSession ? TEXT("shut down mid-session") : TEXT("ended by StopCapturing");
        RealisticSensorsTests::FControllerFixture Fx;
        UTestCameraSensor* S = LifecycleCamera(Fx.HostActor, ESensorControlMode::Group);
        S->OnSessionEnded = [S]() { static_cast<ISensorInterface*>(S)->ShutdownSensor(); };
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        Fx.Controller->StartCapturing();
        if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
        const FString Dir = S->GetExportBasePath();

        for (int32 i = 0; i < 3; ++i) { Fx.Controller->CaptureNow(); }
        for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }

        if (bMidSession)
        {
            static_cast<ISensorInterface*>(S)->ShutdownSensor();
        }
        else
        {
            Fx.Controller->StopCapturing();
        }
        TestEqual(FString::Printf(TEXT("%s: the session was closed once"), Case), S->SessionEndedCount, 1);
        TestEqual(FString::Printf(TEXT("%s: the tail was exported once"), Case), S->Exported.Num(), 3);
        TestEqual(FString::Printf(TEXT("%s: the final session_stats were written"), Case), FinalFlagIn(Dir), 1);
        TestFalse(FString::Printf(TEXT("%s: the sensor's own ShutdownSensor tore it down"), Case), S->IsInitialized());
        if (bMidSession)
        {
            Fx.Controller->StopCapturing();
            TestEqual(TEXT("shut down mid-session: the session end did not close it again"), S->SessionEndedCount, 1);
        }
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLifecycleLeftNotFlushedTest,
    "RealisticSensors.Lifecycle.LeftSensorMetadataNotFlushed", TestFlags)

bool FRSLifecycleLeftNotFlushedTest::RunTest(const FString& Parameters)
{
    // The per-tick metadata flush went to every initialized, not refused member: one that left the
    // session and was initialized again directly would rewrite its files in the closed session.
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Kept = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    for (UTestSensor* Each : { Kept, S })
    {
        Each->GetCommonSettings().bExportConfigMetadata = false;
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Each));
    }
    Fx.Controller->StartCapturing();
    Fx.World->TimeSeconds += 0.5;
    Fx.Controller->CaptureNow();
    if (!TestTrue(TEXT("precondition: the capture flushed both"), Kept->FlushMetadataCount > 0 && S->FlushMetadataCount > 0))
    {
        Fx.Controller->StopCapturing();
        return false;
    }

    S->ShutdownSensor();      // leaves the session
    S->InitializeSensor();    // initialized again, outside it
    const int32 KeptBefore = Kept->FlushMetadataCount;
    const int32 SBefore = S->FlushMetadataCount;
    AddExpectedErrorPlain(*FString::Printf(TEXT("'%s' is NOT captured in this session"), *S->GetSensorName()),
        EAutomationExpectedErrorFlags::Contains, 1);
    Fx.World->TimeSeconds += 0.5;
    Fx.Controller->CaptureNow();
    TestTrue(TEXT("the session's own sensor is flushed"), Kept->FlushMetadataCount > KeptBefore);
    TestEqual(TEXT("the one that left is not"), S->FlushMetadataCount, SBefore);
    Fx.Controller->StopCapturing();
    Kept->ShutdownSensor();
    S->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
