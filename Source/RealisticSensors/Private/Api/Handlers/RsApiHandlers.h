// RsApiHandlers.h
//
// Private to the RS module: what the JSON-RPC handler files under Api/Handlers/ share.
// RsApiHandlers::RegisterAll (Api/SensorApiHandlers.cpp) registers every Make* factory declared
// below; each factory lives in its domain's file. A helper two or more of those files use is
// declared here and defined once in SensorApiHandlers.cpp; a helper one file uses stays in that
// file's anonymous namespace. The RsErr_ codes are defined here and nowhere else: rs_client
// tests/test_schema_contract.py holds each to one definition in the module.

#pragma once

#include "CoreMinimal.h"
#include "Api/SensorApiSubsystem.h"   // USensorApiSubsystem::FRpcHandler, FRsRpcError

class AActor;
class USceneComponent;
class UThermalWorldSubsystem;
class UWorld;
struct FSensorFolderRefusal;

DECLARE_LOG_CATEGORY_EXTERN(LogRsApiHandlers, Log, All);

namespace RsApiHandlers
{
    // ---- Error codes mirroring rs_api.schema.json ----
    constexpr int32 RsErr_ActorNotFound          = -32001;
    constexpr int32 RsErr_SensorNotFound         = -32002;
    constexpr int32 RsErr_SensorTypeNotRegistered = -32003;
    constexpr int32 RsErr_PropertyPathInvalid    = -32004;
    constexpr int32 RsErr_RecordingSessionConflict = -32005;
    constexpr int32 RsErr_SensorAttachFailed     = -32006;
    constexpr int32 RsErr_ThermalRegistryEmpty   = -32007;
    constexpr int32 RsErr_ThermalLevelOwnedElsewhere = -32008;
    constexpr int32 RsErr_ActorNotControllable   = -32009;
    constexpr int32 RsErr_ThermalClockOwnedElsewhere = -32010;
    constexpr int32 RsErr_SessionFixed           = -32011;
    constexpr int32 RsErr_PresetOwned            = -32012;
    constexpr int32 RsErr_ExecDisabled           = -32013;
    constexpr int32 RsErr_InvalidParams          = -32602;
    constexpr int32 RsErr_InternalError          = -32603;

    // ---- Shared helpers (Api/SensorApiHandlers.cpp; a doc comment, where one exists, sits on the definition) ----
    FString MakeSensorId(const AActor* Actor, const USceneComponent* Comp);
    TSharedPtr<FJsonObject> FolderRefusalToJson(const FSensorFolderRefusal& Refusal);
    AActor* FindActorByName(UWorld* World, const FString& Name);
    FVector ReadVec3(const TSharedPtr<FJsonObject>& Obj, const FString& Key, const FVector& Fallback);
    FRotator ReadRotPyrDeg(const TSharedPtr<FJsonObject>& Obj, const FString& Key, const FRotator& Fallback);
    bool ToFiniteFloat(double D, float& Out);
    FRsRpcError Fail(int32 Code, const FString& Msg, const TCHAR* Reason, const FString& Field = FString());
    TOptional<FRsRpcError> ReadFloatParam(const TSharedPtr<FJsonObject>& Params, const TCHAR* Key, float& Out);
    UWorld* WorldOf(USensorApiSubsystem* Sub);
    TArray<TSharedPtr<FJsonValue>> Json3(double A, double B, double C);
    UThermalWorldSubsystem* ThermalOf(USensorApiSubsystem* Sub, FRsRpcError& OutError);

    // ---- JsonConfigApply.cpp ----
    FString FindRoutingConfigKey(const TSharedPtr<FJsonObject>& Config);
    bool ApplyJsonConfig(UObject* Target, const TSharedPtr<FJsonObject>& Config,
                        int32& OutApplied, const FString& RefusedWhat, FRsRpcError& OutRefusal);

    // ---- ActorHandlers.cpp ----
    USensorApiSubsystem::FRpcHandler MakeFindActors(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetActorTags(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetActorTransform(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetActorTarget(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetMovementState(USensorApiSubsystem* Sub);

    // ---- SensorHandlers.cpp ----
    USensorApiSubsystem::FRpcHandler MakeAttachSensor(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeAttachController(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeConfigureSensor(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeDetachSensor(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeListSensors(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeFindSensor(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeRescanWorld(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeRescanController(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeRescanSensor(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeRescanActor(USensorApiSubsystem* Sub);

    // ---- RecordingHandlers.cpp ----
    USensorApiSubsystem::FRpcHandler MakeGetRecordingStatus(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeStartRecording(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeCapture(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeStopRecording(USensorApiSubsystem* Sub);

    // ---- ThermalHandlers.cpp ----
    USensorApiSubsystem::FRpcHandler MakeSetEnvironment(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetEnvironment(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSolveThermalSteadyState(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeAdvanceThermalSeconds(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeThermalDiurnalSpinup(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakePinThermalLevel(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeReleaseThermalLevel(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetThermalLevels(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetThermalInputs(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeThermalColdStartLevels(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetThermalLeftOut(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetThermalUse(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeAddThermalPrint(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeClearThermalPrints(USensorApiSubsystem* Sub);

    // ---- WorldHandlers.cpp ----
    USensorApiSubsystem::FRpcHandler MakeExecConsoleCommand(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeOpenMap(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetTimeOfDay(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetTimeOfDay(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetTimeMultiplier(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetSourceEnabled(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetSunDriverReport(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeAttachSunDriver(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeClearStageAuthoring(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetCvar(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeSetCvar(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetWorldStatus(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeDescribe(USensorApiSubsystem* Sub);

    // ---- ContextHandlers.cpp ----
    USensorApiSubsystem::FRpcHandler MakeSetContext(USensorApiSubsystem* Sub);
    USensorApiSubsystem::FRpcHandler MakeGetContext(USensorApiSubsystem* Sub);
}
