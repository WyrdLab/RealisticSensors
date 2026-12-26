// SensorApiEveryMethodTests.cpp — every registered RPC method, called once through the real /rpc
// route, answers with a success reply. In an editor build the server checks each reply against its
// method's `returns` schema before sending it and turns a mismatch into -32603 reply_schema
// (USensorApiSubsystem::CheckReply, ADR-0044), so a success here is a reply that matched its schema.
//
//   Api.Schema.Reply.EveryMethod   one minimal valid call per method, each with the setup it needs (a
//                                  sensor, a controllable actor, a controller, a recording, the exec gate
//                                  open, thermal components and levels, a weather volume, a sun rig); FAILS when a
//                                  method the server registers has no call here — a new method cannot
//                                  skip the reply check.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.Schema.Reply;Quit"

#include "Misc/AutomationTest.h"
#include "../TestControllableActor.h"
#include "../TestRpcHelpers.h"
#include "../TestSensorHost.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalUseComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "Thermal/MaterialThermal.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiEveryMethodReplyTest,
    "RealisticSensors.Api.Schema.Reply.EveryMethod",
    TestFlags)
bool FRsApiEveryMethodReplyTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    UThermalWorldSubsystem* TWS = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Api || !WS || !TWS) { AddError(TEXT("USensorApiSubsystem, USensorWorldSubsystem or UThermalWorldSubsystem missing")); return false; }
    // exec_console_command's gate open for this world only (enabled + a token, which every call carries).
    Api->bEnableConsoleExec = true;
    Api->ApiToken = TEXT("every-method");
    RealisticSensorsTests::FRpcHeaders WithToken = RealisticSensorsTests::ClientHeaders();
    WithToken.Add(TEXT("Authorization"), { TEXT("Bearer every-method") });

    // ---- what the calls need ----
    // A controllable actor (set_actor_target, get_movement_state) that reports a target, so the reply
    // carries target_location / target_rotation_pyr too; it also takes a controller (attach_controller).
    ATestControllableActor* Mover = Fx.World->SpawnActor<ATestControllableActor>();
    // A host with a World sensor (Cam) registered with the recorder, so capture reports a sensor and
    // find_sensor / rescan_sensor have one to find; attach_sensor adds a second one to it.
    ATestSensorHost* SensorHost = Fx.World->SpawnActor<ATestSensorHost>();
    if (!Mover || !SensorHost) { AddError(TEXT("could not spawn the test actors")); return false; }
    Mover->State.bHasTarget = true;
    Mover->State.TargetSeq = 1;
    Mover->State.Target = FTransform(FRotator(0.0, 90.0, 0.0), FVector(100.0, 0.0, 0.0));
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(SensorHost->Cam));
    // Thermal: a dynamic component (solve, spin-up and advance have something to integrate, and
    // get_thermal_inputs a component entry) and a level (a level entry).
    AActor* Warm = Fx.World->SpawnActor<AActor>();
    UThermalObjectComponent* Thermal = NewObject<UThermalObjectComponent>(Warm);
    Thermal->Shape = EThermalSourceShape::Sphere;
    Thermal->ShapeExtent = 40.0f;
    Thermal->Temperature_C = 30.0f;
    Warm->AddInstanceComponent(Thermal);
    Thermal->RegisterComponent();
    // set_thermal_use: an object in use with one spot of its own (a preset would need a mesh to sit on).
    UThermalUseComponent* Use = NewObject<UThermalUseComponent>(Warm);
    Use->Recipe = NAME_None;
    Use->Spots.AddDefaulted();
    Warm->AddInstanceComponent(Use);
    Use->RegisterComponent();
    // add_thermal_print: a block to touch.
    AActor* Wall = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* Block = NewObject<UStaticMeshComponent>(Wall);
    Block->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Wall->SetRootComponent(Block);
    Wall->AddInstanceComponent(Block);
    Block->SetWorldLocation(FVector(0, 0, 500));
    Block->RegisterComponent();
    FThermalLevelKey LevelKey;
    LevelKey.Scope = EThermalLevelScope::Type;
    LevelKey.Name = FName(TEXT("EveryMethodSlab"));
    TWS->RegisterLevel(LevelKey, FMaterialThermal(), FVector::ZeroVector);
    // set_environment / get_environment (RS ADR-0048): a bedrock profile and a named unbound volume with a
    // profile of its own, so a reply carries a volume layer, a climate override on it and an `at` layer.
    TWS->DefaultClimateProfile = NewObject<UThermalClimateProfile>(Fx.World);
    AWeatherEnvironmentVolume* Cell = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    if (!Cell) { AddError(TEXT("could not spawn the weather volume")); return false; }
    Cell->bUnbound = true;
    Cell->Tags.Add(FName(TEXT("RS_Name:EveryMethodCell")));
    Cell->ClimateProfile = NewObject<UThermalClimateProfile>(Fx.World);
    TWS->RegisterEnvironmentVolume(Cell);
    ON_SCOPE_EXIT { TWS->UnregisterEnvironmentVolume(Cell); };
    // attach_sun_driver's light: a sun rig whose directional source rides the light (the driver errors on a
    // rig without one).
    AActor* SunRig = Fx.World->SpawnActor<AActor>();
    if (!SunRig) { AddError(TEXT("could not spawn the sun rig")); return false; }
    UDirectionalLightComponent* SunLight = NewObject<UDirectionalLightComponent>(SunRig);
    SunLight->Mobility = EComponentMobility::Movable;
    SunRig->SetRootComponent(SunLight);
    SunLight->RegisterComponent();
    UThermalObjectComponent* SunSource = NewObject<UThermalObjectComponent>(SunRig);
    SunSource->Shape = EThermalSourceShape::Directional;
    SunSource->Mobility = EComponentMobility::Movable;
    SunSource->bSkipDynamics = true;
    SunSource->SetupAttachment(SunLight);
    SunRig->AddInstanceComponent(SunSource);
    SunSource->RegisterComponent();
    // get_cvar / set_cvar on a variable of this test's own: setting a real one would leave it at the console's
    // priority for every later test (SensorExportQueueTests' FScopedExportThreads sets rs.Export.Threads by code).
    const TCHAR* const TestCvar = TEXT("rs.Test.EveryMethodCvar");
    if (!IConsoleManager::Get().RegisterConsoleVariable(TestCvar, 0, TEXT("Api.Schema.Reply.EveryMethod's own variable"), ECVF_Default))
    {
        AddError(TEXT("could not register rs.Test.EveryMethodCvar")); return false;
    }
    ON_SCOPE_EXIT { IConsoleManager::Get().UnregisterConsoleObject(TestCvar, false); };

    const FString HostId = Fx.HostActor->GetName();          // carries the fixture's controller
    const FString MoverId = Mover->GetName();
    const FString SensorHostId = SensorHost->GetName();
    const FString CamId = SensorHostId + TEXT("::Cam");
    const FString ProbeId = SensorHostId + TEXT("::EveryMethodProbe");

    // ---- one minimal valid call per method, in an order that gives each what it needs ----
    struct FCall { const TCHAR* Method; FString Params; };
    const TArray<FCall> Calls = {
        { TEXT("describe"),             TEXT("{}") },
        { TEXT("get_world_status"),     TEXT("{}") },
        { TEXT("find_actors"),          TEXT("{}") },
        { TEXT("set_actor_tags"),       FString::Printf(TEXT(R"({"actor_id": "%s", "tags": ["EveryMethodTag"]})"), *MoverId) },
        { TEXT("set_actor_transform"),  FString::Printf(TEXT(R"({"actor_id": "%s", "location": [10, 20, 30]})"), *MoverId) },
        { TEXT("set_actor_target"),     FString::Printf(TEXT(R"({"actor_id": "%s", "location": [0, 0, 0], "speed": 100, "tolerance": 1})"), *MoverId) },
        { TEXT("get_movement_state"),   FString::Printf(TEXT(R"({"actor_id": "%s"})"), *MoverId) },
        { TEXT("attach_sensor"),        FString::Printf(TEXT(R"({"actor_id": "%s", "type_name": "TestSensor", "name": "EveryMethodProbe", "control_mode": "Manual"})"), *SensorHostId) },
        { TEXT("attach_controller"),    FString::Printf(TEXT(R"({"actor_id": "%s", "name": "EveryMethodCtl", "auto_start": false})"), *MoverId) },
        { TEXT("configure_sensor"),     FString::Printf(TEXT(R"({"sensor_id": "%s", "config": {"CommonSettings.bExportFrameMetadata": false}})"), *ProbeId) },
        { TEXT("list_sensors"),         TEXT("{}") },
        { TEXT("find_sensor"),          FString::Printf(TEXT(R"({"host_name": "%s", "sensor_name": "Cam"})"), *SensorHostId) },
        { TEXT("rescan_world"),         TEXT("{}") },
        { TEXT("rescan_controller"),    FString::Printf(TEXT(R"({"actor_id": "%s"})"), *HostId) },
        { TEXT("rescan_sensor"),        FString::Printf(TEXT(R"({"sensor_id": "%s"})"), *CamId) },
        { TEXT("rescan_actor"),         FString::Printf(TEXT(R"({"actor_id": "%s"})"), *SensorHostId) },
        { TEXT("start_recording"),      TEXT(R"({"mode": "Manual", "session_name": "EveryMethodA", "output_path": "RealisticSensorsTests", "backlog_policy": "drop"})") },
        { TEXT("get_recording_status"), TEXT("{}") },
        { TEXT("capture"),              TEXT("{}") },
        // A takeover, so the reply carries previous_session.
        { TEXT("start_recording"),      TEXT(R"({"mode": "Manual", "session_name": "EveryMethodB", "output_path": "RealisticSensorsTests", "force": true})") },
        { TEXT("stop_recording"),       TEXT("{}") },
        { TEXT("detach_sensor"),        FString::Printf(TEXT(R"({"sensor_id": "%s"})"), *ProbeId) },
        // The volume's clear-sky temperature under its profile's humidity model is not read: the reply's
        // `warnings` has an item.
        { TEXT("set_environment"),      TEXT(R"({"world": {"climate": {"clear_sky_model": "fixed", "clear_sky_temperature_c": -10}, "weather": {"humidity_pct": 50, "wind_velocity_m_per_s": [1, 0, 0]}}, "volumes": {"EveryMethodCell": {"climate": {"clear_sky_temperature_c": -5}, "weather": {"precipitation_rate_mm_per_h": 1}}}})") },
        { TEXT("get_environment"),      TEXT("{}") },
        { TEXT("get_environment"),      TEXT(R"({"at": [0, 0, 0]})") },
        { TEXT("exec_console_command"), TEXT(R"({"command": "rs.Export.Threads"})") },
        { TEXT("pin_thermal_level"),    TEXT(R"({"scope": "type", "name": "EveryMethodPinned", "temp_c": 20})") },
        { TEXT("get_thermal_levels"),   TEXT("{}") },
        { TEXT("get_thermal_inputs"),   TEXT("{}") },
        { TEXT("release_thermal_level"), TEXT(R"({"scope": "type", "name": "EveryMethodPinned"})") },
        { TEXT("solve_thermal_steady_state"), TEXT(R"({"max_iterations": 10, "internal_step_s": 1})") },
        { TEXT("thermal_diurnal_spinup"), TEXT(R"({"target_hour": 1, "from_hour": 0, "internal_step_s": 300, "max_steps": 100})") },
        { TEXT("advance_thermal_seconds"), TEXT(R"({"seconds": 1})") },
        // testbed 2.1d T4a: the typed methods that replace console exec.
        { TEXT("get_time_of_day"),      TEXT("{}") },
        { TEXT("set_time_of_day"),      TEXT(R"({"hours": 10, "rate_hours_per_sec": 0})") },
        { TEXT("set_time_multiplier"),  TEXT(R"({"multiplier": 0})") },
        // The sun rig's directional source is a held source (bSkipDynamics); a name that matches none is -32001.
        { TEXT("set_source_enabled"),   FString::Printf(TEXT(R"({"actor_name": "%s", "enabled": true})"), *SunRig->GetName()) },
        { TEXT("get_sun_driver_report"), TEXT("{}") },
        { TEXT("attach_sun_driver"),    TEXT("{}") },
        { TEXT("thermal_cold_start_levels"), TEXT("{}") },
        { TEXT("get_thermal_left_out"), TEXT("{}") },
        { TEXT("set_thermal_use"),      FString::Printf(TEXT(R"({"actor": "%s", "speed_kmh": 40})"), *Warm->GetName()) },
        { TEXT("add_thermal_print"),    FString::Printf(TEXT(R"({"actor": "%s", "position": [50, 0, 500], "normal": [1, 0, 0], "material": "Glass"})"), *Wall->GetName()) },
        { TEXT("clear_thermal_prints"), TEXT("{}") },
        { TEXT("get_cvar"),             TEXT(R"({"name": "rs.Test.EveryMethodCvar"})") },
        { TEXT("set_cvar"),             TEXT(R"({"name": "rs.Test.EveryMethodCvar", "value": "1"})") },
        // RS ADR-0047: the reply carries an entry, so its items are checked too.
        { TEXT("set_context"),          TEXT(R"({"values": {"every_method": "1"}, "clear": false})") },
        { TEXT("get_context"),          TEXT("{}") },
        // open_map only SETS the travel on the world's context (cleared below, before the engine's next tick).
        { TEXT("open_map"),             TEXT(R"({"map": "/Engine/Maps/Entry"})") },
        // Last: it destroys the sensors and thermal components the calls above use.
        { TEXT("clear_stage_authoring"), TEXT("{}") },
    };

    // A short solve may stop before it converges, and set_environment's unread override above is one
    // Warning (RS ADR-0048 decision 4a): neither is what this test is about.
    AddExpectedMessagePlain(TEXT("set but not read"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("did NOT converge"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

    TSet<FString> Called;
    int32 Id = 0;
    for (const FCall& C : Calls)
    {
        Called.Add(C.Method);
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": %d, "method": "%s", "params": %s})"), ++Id, C.Method, *C.Params), WithToken);
        const TSharedPtr<FJsonObject>* Result = nullptr;
        if (!(R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)))
        {
            AddError(FString::Printf(TEXT("%s: no success reply (HTTP %d; error %d '%s', data.reason '%s', data.field '%s')"),
                C.Method, static_cast<int32>(R.Status), R.ErrorCode(), *R.ErrorMessage(),
                *R.ErrorDataString(TEXT("reason")), *R.ErrorDataString(TEXT("field"))));
        }
    }

    if (Fx.WorldContext) { Fx.WorldContext->TravelURL.Empty(); }   // open_map's travel: never let a test travel

    // Every method the SERVER registers has a call above — not a hand list: a method added to
    // RegisterAll without a call here fails this test.
    const TArray<FString> Registered = Api->GetRegisteredMethodNames();
    TestTrue(FString::Printf(TEXT("the registry is the server's (%d methods)"), Registered.Num()), Registered.Num() >= 43);
    for (const FString& Method : Registered)
    {
        if (!Called.Contains(Method))
        {
            AddError(FString::Printf(TEXT("registered method '%s' has no call in this test, so its reply is never checked "
                "against its returns schema: add a minimal valid call for it"), *Method));
        }
    }
    for (const FString& Method : Called)
    {
        TestTrue(FString::Printf(TEXT("'%s' is a registered method"), *Method), Registered.Contains(Method));
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
