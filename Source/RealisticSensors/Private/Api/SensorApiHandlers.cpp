// SensorApiHandlers.cpp
//
// The index of the JSON-RPC methods declared in RealisticSensors/Schema/rs_api.schema.json:
// RegisterAll lists them and registers each into the USensorApiSubsystem's dispatch table (called
// from Initialize()). The handlers live by domain in Api/Handlers/*.cpp, declared in
// Api/Handlers/RsApiHandlers.h; this file holds RegisterAll and the helpers two or more of those
// files share. Every call reaches its handler only after the dispatcher has checked its params
// against the method's params schema.
//
// IDENTITY CONVENTIONS (no per-subsystem id maps):
//   actor_id  = AActor::GetName()                (unique within a world)
//   sensor_id = "<actor_name>::<component_name>" (uniqueness via the actor scope)
// Lookups walk the world; destroyed actors/components fail cleanly with the
// schema's -32001/-32002 errors.
//
// THREADING: handlers run on the game thread (FHttpServerModule routes
// requests there). We can touch UObjects directly without marshaling.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends

#include "Components/SceneComponent.h"
#include "Control/ThermalWorldSubsystem.h"   // UThermalWorldSubsystem — ThermalOf
#include "Core/SensorInterfaceUtils.h"   // FSensorFolderRefusal — FolderRefusalToJson
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"

DEFINE_LOG_CATEGORY(LogRsApiHandlers);

// ============================================================================
// Shared helpers: declared in Api/Handlers/RsApiHandlers.h; two or more handler files use each.
// ============================================================================

namespace RsApiHandlers
{
namespace
{
    /** A sensor as a client addresses it: its sensor_id, or its object path once it is gone. */
    FString SensorIdOf(const UObject* Obj)
    {
        const USceneComponent* Comp = Cast<USceneComponent>(Obj);
        return (Comp && Comp->GetOwner()) ? MakeSensorId(Comp->GetOwner(), Comp) : GetPathNameSafe(Obj);
    }
}

    // ---- Identity helpers ----
    FString MakeSensorId(const AActor* Actor, const USceneComponent* Comp)
    {
        return FString::Printf(TEXT("%s::%s"), *Actor->GetName(), *Comp->GetName());
    }

    /** The wire form of a folder refusal (start_recording `refused_sensors[]`, attach_sensor
     *  `refused`): {sensor_id, folder, taken_by}. */
    TSharedPtr<FJsonObject> FolderRefusalToJson(const FSensorFolderRefusal& Refusal)
    {
        TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
        Obj->SetStringField(TEXT("sensor_id"), SensorIdOf(Refusal.Sensor.Get()));
        Obj->SetStringField(TEXT("folder"), Refusal.Folder);
        Obj->SetStringField(TEXT("taken_by"), SensorIdOf(Refusal.TakenBy.Get()));
        return Obj;
    }

    AActor* FindActorByName(UWorld* World, const FString& Name)
    {
        if (!World) { return nullptr; }
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            if (It->GetName() == Name) { return *It; }
        }
        return nullptr;
    }

    // ---- Vec3 / Rotator parsers from a JSON array field ----
    // A present field is three finite numbers: every caller's params schema says so (vec3, rotator_pyr,
    // or minItems/maxItems 3 of numbers), and the params check refused anything else before the
    // handler ran (USensorApiSubsystem::ResolveCall, ADR-0044). Fallback is for an ABSENT field only.
    FVector ReadVec3(const TSharedPtr<FJsonObject>& Obj, const FString& Key, const FVector& Fallback)
    {
        const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
        if (Obj->TryGetArrayField(Key, Arr))
        {
            return FVector((*Arr)[0]->AsNumber(), (*Arr)[1]->AsNumber(), (*Arr)[2]->AsNumber());
        }
        return Fallback;
    }

    FRotator ReadRotPyrDeg(const TSharedPtr<FJsonObject>& Obj, const FString& Key, const FRotator& Fallback)
    {
        const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
        if (Obj->TryGetArrayField(Key, Arr))
        {
            // pitch, yaw, roll (matches operator-friendly mounting reasoning).
            return FRotator((*Arr)[0]->AsNumber(), (*Arr)[1]->AsNumber(), (*Arr)[2]->AsNumber());
        }
        return Fallback;
    }

    /** A JSON number as the float it is stored in, or false when it is not finite AS A FLOAT (testbed
     *  2.1d T3a). The params check refuses a non-finite double (ADR-0044), but 1e39 is a finite double
     *  and +inf as a float (a double outside float's range does not convert at all). The one rule for
     *  every RPC number stored as a float: a param (ReadFloatParam, TryReadFloatParam) and a config
     *  value on a float property (ApplyJsonValueToProperty). It refuses at the door only; what a
     *  handler does with the float is unchanged. Test: RealisticSensors.Api.Schema.FloatOverflowRefused. */
    bool ToFiniteFloat(double D, float& Out)
    {
        if (!FMath::IsFinite(D) || FMath::Abs(D) > static_cast<double>(TNumericLimits<float>::Max())) { return false; }
        Out = static_cast<float>(D);
        return true;
    }

    // ---- Helpers for handler returns ----
    /** A handler's refusal: the JSON-RPC error with data {reason[, field]} (testbed 2.1d A1).
     *  @param Code    The JSON-RPC error code (RsErr_*).
     *  @param Msg     The message.
     *  @param Reason  data.reason, from RsReason (SensorApiReasons.h; the schema lists each).
     *  @param Field   data.field: the dotted path in params of the one value at fault; empty = none. */
    FRsRpcError Fail(int32 Code, const FString& Msg, const TCHAR* Reason, const FString& Field)
    {
        return FRsRpcError(Code, Msg, Reason, Field);
    }

    /** Read the number param Key as the float a handler stores it in (ToFiniteFloat); Out is left as it
     *  is when the param is absent. Every RPC param read as a float goes through this (testbed 2.1d T3a).
     *  @return The -32602 param_invalid refusal (field Key) when the value is not finite as a float;
     *          unset otherwise. */
    TOptional<FRsRpcError> ReadFloatParam(const TSharedPtr<FJsonObject>& Params, const TCHAR* Key, float& Out)
    {
        double D = 0.0;
        if (!Params->TryGetNumberField(Key, D)) { return {}; }
        if (!ToFiniteFloat(D, Out))
        {
            return Fail(RsErr_InvalidParams,
                FString::Printf(TEXT("'%s' %g is not finite as a float (|value| <= %g); nothing was applied"),
                    Key, D, static_cast<double>(TNumericLimits<float>::Max())),
                RsReason::ParamInvalid, Key);
        }
        return {};
    }

    UWorld* WorldOf(USensorApiSubsystem* Sub)
    {
        return Sub ? Sub->GetWorld() : nullptr;
    }

    TArray<TSharedPtr<FJsonValue>> Json3(double A, double B, double C)
    {
        return { MakeShared<FJsonValueNumber>(A), MakeShared<FJsonValueNumber>(B), MakeShared<FJsonValueNumber>(C) };
    }

    /** The thermal subsystem a typed thermal method needs, or the -32603 it answers without one. */
    UThermalWorldSubsystem* ThermalOf(USensorApiSubsystem* Sub, FRsRpcError& OutError)
    {
        UWorld* World = WorldOf(Sub);
        if (!World) { OutError = Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); return nullptr; }
        UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!TWS) { OutError = Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }
        return TWS;
    }
}

// ============================================================================
// Public registration entry point — called from USensorApiSubsystem::Initialize.
// ============================================================================

namespace RsApiHandlers
{
    // Every method the server serves. What params each accepts is its `params` schema in
    // Schema/rs_api.schema.json, which the dispatcher checks every call against before the handler
    // runs (USensorApiSubsystem::ResolveCall). rs_client tests/test_schema_contract.py reads the
    // method names from THIS block and holds them equal to the schema's methods.
    void RegisterAll(USensorApiSubsystem& Sub)
    {
        Sub.RegisterMethod(TEXT("find_actors"), MakeFindActors(&Sub));
        Sub.RegisterMethod(TEXT("set_actor_tags"), MakeSetActorTags(&Sub));
        Sub.RegisterMethod(TEXT("set_actor_transform"), MakeSetActorTransform(&Sub));
        Sub.RegisterMethod(TEXT("set_actor_target"), MakeSetActorTarget(&Sub));
        Sub.RegisterMethod(TEXT("get_movement_state"), MakeGetMovementState(&Sub));
        Sub.RegisterMethod(TEXT("attach_sensor"), MakeAttachSensor(&Sub));
        Sub.RegisterMethod(TEXT("attach_controller"), MakeAttachController(&Sub));
        Sub.RegisterMethod(TEXT("configure_sensor"), MakeConfigureSensor(&Sub));
        Sub.RegisterMethod(TEXT("detach_sensor"), MakeDetachSensor(&Sub));
        Sub.RegisterMethod(TEXT("list_sensors"), MakeListSensors(&Sub));
        Sub.RegisterMethod(TEXT("find_sensor"), MakeFindSensor(&Sub));
        Sub.RegisterMethod(TEXT("start_recording"), MakeStartRecording(&Sub));
        Sub.RegisterMethod(TEXT("get_recording_status"), MakeGetRecordingStatus(&Sub));
        Sub.RegisterMethod(TEXT("stop_recording"), MakeStopRecording(&Sub));
        Sub.RegisterMethod(TEXT("capture"), MakeCapture(&Sub));
        Sub.RegisterMethod(TEXT("rescan_world"), MakeRescanWorld(&Sub));
        Sub.RegisterMethod(TEXT("rescan_controller"), MakeRescanController(&Sub));
        Sub.RegisterMethod(TEXT("rescan_sensor"), MakeRescanSensor(&Sub));
        Sub.RegisterMethod(TEXT("rescan_actor"), MakeRescanActor(&Sub));
        Sub.RegisterMethod(TEXT("exec_console_command"), MakeExecConsoleCommand(&Sub));
        Sub.RegisterMethod(TEXT("set_environment"), MakeSetEnvironment(&Sub));
        Sub.RegisterMethod(TEXT("get_environment"), MakeGetEnvironment(&Sub));
        Sub.RegisterMethod(TEXT("solve_thermal_steady_state"), MakeSolveThermalSteadyState(&Sub));
        Sub.RegisterMethod(TEXT("thermal_diurnal_spinup"), MakeThermalDiurnalSpinup(&Sub));
        Sub.RegisterMethod(TEXT("advance_thermal_seconds"), MakeAdvanceThermalSeconds(&Sub));
        Sub.RegisterMethod(TEXT("pin_thermal_level"), MakePinThermalLevel(&Sub));
        Sub.RegisterMethod(TEXT("release_thermal_level"), MakeReleaseThermalLevel(&Sub));
        Sub.RegisterMethod(TEXT("get_thermal_levels"), MakeGetThermalLevels(&Sub));
        Sub.RegisterMethod(TEXT("get_thermal_inputs"), MakeGetThermalInputs(&Sub));
        Sub.RegisterMethod(TEXT("describe"), MakeDescribe(&Sub));
        Sub.RegisterMethod(TEXT("get_world_status"), MakeGetWorldStatus(&Sub));
        Sub.RegisterMethod(TEXT("open_map"), MakeOpenMap(&Sub));
        Sub.RegisterMethod(TEXT("get_time_of_day"), MakeGetTimeOfDay(&Sub));
        Sub.RegisterMethod(TEXT("set_time_of_day"), MakeSetTimeOfDay(&Sub));
        Sub.RegisterMethod(TEXT("set_time_multiplier"), MakeSetTimeMultiplier(&Sub));
        Sub.RegisterMethod(TEXT("set_source_enabled"), MakeSetSourceEnabled(&Sub));
        Sub.RegisterMethod(TEXT("attach_sun_driver"), MakeAttachSunDriver(&Sub));
        Sub.RegisterMethod(TEXT("get_sun_driver_report"), MakeGetSunDriverReport(&Sub));
        Sub.RegisterMethod(TEXT("clear_stage_authoring"), MakeClearStageAuthoring(&Sub));
        Sub.RegisterMethod(TEXT("thermal_cold_start_levels"), MakeThermalColdStartLevels(&Sub));
        Sub.RegisterMethod(TEXT("get_thermal_left_out"), MakeGetThermalLeftOut(&Sub));
        Sub.RegisterMethod(TEXT("set_thermal_use"), MakeSetThermalUse(&Sub));
        Sub.RegisterMethod(TEXT("add_thermal_print"), MakeAddThermalPrint(&Sub));
        Sub.RegisterMethod(TEXT("clear_thermal_prints"), MakeClearThermalPrints(&Sub));
        Sub.RegisterMethod(TEXT("get_cvar"), MakeGetCvar(&Sub));
        Sub.RegisterMethod(TEXT("set_cvar"), MakeSetCvar(&Sub));
        Sub.RegisterMethod(TEXT("set_context"), MakeSetContext(&Sub));
        Sub.RegisterMethod(TEXT("get_context"), MakeGetContext(&Sub));
    }
}
