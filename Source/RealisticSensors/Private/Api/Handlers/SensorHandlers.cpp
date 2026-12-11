// SensorHandlers.cpp
//
// The sensor methods: attach_sensor, attach_controller, configure_sensor, detach_sensor,
// list_sensors, find_sensor, rescan_world, rescan_controller, rescan_sensor and rescan_actor.
// RsApiHandlers::RegisterAll (Api/SensorApiHandlers.cpp) registers them.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends

#include "Thermal/ThermalLevelKeys.h"   // MakeActorKeyName / FindActorByKeyName — ADR-0024's one spelling
#include "Components/SceneComponent.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorBase.h"
#include "Core/SensorExportUtils.h"   // FSensorExportUtils::IsSafePathName, SanitizePathName
#include "Core/SensorInterfaceUtils.h"   // RegisterSensor, GetTargetController; FSensorFolderRefusal — attach_sensor's refused
#include "Core/SensorCoreTypes.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"

namespace RsApiHandlers
{
namespace
{
    bool ParseSensorId(const FString& SensorId, FString& OutActorName, FString& OutCompName)
    {
        return SensorId.Split(TEXT("::"), &OutActorName, &OutCompName);
    }

    /** The sensor's folder refusal right now: by the RUNNING world session, else by the RUNNING
     *  (Capturing or Paused) session of the controller that drives it; null if none. A stopped
     *  session's refusals are kept by its driver until the next one begins, and not reported. */
    const FSensorFolderRefusal* FindCurrentFolderRefusal(UWorld* World, USceneComponent* Comp)
    {
        if (!World || !Comp) { return nullptr; }
        if (const USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>())
        {
            if (WS->IsRecording())
            {
                if (const FSensorFolderRefusal* R = WS->FindSessionFolderRefusal(Comp)) { return R; }
            }
        }
        if (ISensorInterface* SI = Cast<ISensorInterface>(Comp))
        {
            if (const USensorController* Ctl = FSensorInterfaceUtils::GetTargetController(SI->GetCommonSettings(), Comp->GetOwner()))
            {
                if (Ctl->GetCaptureState() != ESensorCaptureState::Stopped)
                {
                    return Ctl->FindFolderRefusal(Comp);
                }
            }
        }
        return nullptr;
    }

    /** `refused`: the refusal object, or null — always written (attach_sensor, list_sensors, find_sensor). */
    void SetRefusedField(const TSharedPtr<FJsonObject>& Obj, UWorld* World, USceneComponent* Comp)
    {
        if (const FSensorFolderRefusal* R = FindCurrentFolderRefusal(World, Comp))
        {
            Obj->SetObjectField(TEXT("refused"), FolderRefusalToJson(*R));
        }
        else
        {
            Obj->SetField(TEXT("refused"), MakeShared<FJsonValueNull>());
        }
    }

    USceneComponent* FindSensorComponent(UWorld* World, const FString& SensorId)
    {
        FString ActorName, CompName;
        if (!ParseSensorId(SensorId, ActorName, CompName)) { return nullptr; }
        AActor* Actor = FindActorByName(World, ActorName);
        if (!Actor) { return nullptr; }
        for (UActorComponent* Comp : Actor->GetComponents())
        {
            if (Comp && Comp->GetName() == CompName)
            {
                return Cast<USceneComponent>(Comp);
            }
        }
        return nullptr;
    }

    /** The control_mode string as a mode, ignoring case. NOTE: only the schema's enum (Manual, Group,
     *  World, any case) reaches it — the params check refused any other value before the handler ran
     *  (ADR-0044) — so the last case is World. */
    ESensorControlMode ParseControlMode(const FString& S)
    {
        if (S.Equals(TEXT("Manual"), ESearchCase::IgnoreCase))         return ESensorControlMode::Manual;
        if (S.Equals(TEXT("Group"), ESearchCase::IgnoreCase))          return ESensorControlMode::Group;
        return ESensorControlMode::World;
    }

    FString ControlModeToString(ESensorControlMode M)
    {
        switch (M)
        {
            case ESensorControlMode::Manual:        return TEXT("Manual");
            case ESensorControlMode::Group:         return TEXT("Group");
            case ESensorControlMode::World:         return TEXT("World");
        }
        return TEXT("Unknown");
    }

    /** The -32602 refusal of a component name that is "None" in any case (testbed 2.1d T3b). FName("None") is
     *  NAME_None: StaticFindObjectFast finds nothing by it and NewObject picks an engine "<Class>_<N>" name, so
     *  each retry made another component and the same-name rule never saw the first. The schema's keywords
     *  cannot say "not this string", so the handler does.
     *  @param Name     The name as the call gave it.
     *  @param Method   The method, for the message.
     *  @return The refusal (field "name") when Name reads as NAME_None; unset otherwise. */
    TOptional<FRsRpcError> RefuseNoneName(const FString& Name, const TCHAR* Method)
    {
        if (!FName(*Name).IsNone()) { return {}; }
        return Fail(RsErr_InvalidParams,
            FString::Printf(TEXT("%s: name '%s' is the engine's NAME_None, which names no component (the engine would "
                                 "pick one for it); pass another name"), Method, *Name),
            RsReason::ParamInvalid, TEXT("name"));
    }

    /** Give a sensor detach_sensor removed a unique name of its own on the same actor, so the name it had is
     *  free AT ONCE (testbed 2.1d T3b). DestroyComponent only marks a component garbage: it stays in the object
     *  hash under its name until garbage collection purges it, and StaticFindObjectFast still finds it there,
     *  so an attach_sensor with the same name was name_in_use.
     *  NOTE: a refused attach needs none of this. Its component is destroyed with ConditionalBeginDestroy,
     *  and UObject::BeginDestroy unhashes the object at once (Obj.cpp, UnhashObject): that name is free
     *  already (observed on the build before this change: a retry under it attached).
     *  NOTE: renamed within the SAME outer (the actor), so UActorComponent::PostRename changes no owner and
     *  the actor's component lists are untouched (DestroyComponent already took it out of them); no RS
     *  component overrides PostRename. Not transactional, dirties no package, and creates no redirector. On a
     *  component loaded from a map (an editor build), the engine detaches it from its linker export, as for
     *  any loaded object renamed in place. Called after DestroyComponent, so the sensor's shutdown — which
     *  writes under its name — is done. MakeUniqueObjectName always appends a number (RS_Released_<name>_<N>),
     *  so a second detach of the same name takes the next one, beside the first released component.
     *  Tests: RealisticSensors.Api.DetachFreesTheName, .DetachTheSameNameTwice.
     *  @param Comp  The destroyed component; its outer stays its actor. */
    void FreeComponentName(UActorComponent* Comp)
    {
        const FName Released = MakeUniqueObjectName(Comp->GetOuter(), Comp->GetClass(),
            FName(*FString::Printf(TEXT("RS_Released_%s"), *Comp->GetName())));
        Comp->Rename(*Released.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
    }
}

    // ---- attach_sensor ----
    USensorApiSubsystem::FRpcHandler MakeAttachSensor(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            // Required by the params schema.
            const FString ActorId = Params->GetStringField(TEXT("actor_id"));
            const FString TypeName = Params->GetStringField(TEXT("type_name"));

            AActor* Actor = FindActorByName(World, ActorId);
            if (!Actor) { return Fail(RsErr_ActorNotFound, *FString::Printf(TEXT("actor %s"), *ActorId), RsReason::ActorNotFound, TEXT("actor_id")); }

            UClass* SensorClass = FindFirstObject<UClass>(*TypeName, EFindFirstObjectOptions::EnsureIfAmbiguous);
            if (!SensorClass)
            {
                return Fail(RsErr_SensorTypeNotRegistered,
                    *FString::Printf(TEXT("UClass not found: %s"), *TypeName), RsReason::TypeNotRegistered, TEXT("type_name"));
            }
            if (!SensorClass->IsChildOf(USceneComponent::StaticClass()))
            {
                return Fail(RsErr_SensorAttachFailed,
                    *FString::Printf(TEXT("%s is not a USceneComponent"), *TypeName), RsReason::NotASceneComponent, TEXT("type_name"));
            }

            // The component name IS the sensor's export folder, so it is
            // chosen here, never left to the engine: omitted, it is the sensor type name, and when
            // that is taken the attach is refused — NewObject would have picked "<Type>_<N>", a
            // folder nobody asked for. Test: RealisticSensors.Api.AttachSensorNaming.
            FString CompName;
            Params->TryGetStringField(TEXT("name"), CompName);
            const bool bDefaultName = CompName.IsEmpty();
            if (bDefaultName)
            {
                CompName = SensorClass->GetName();
            }
            if (!FSensorExportUtils::IsSafePathName(CompName))
            {
                return Fail(RsErr_InvalidParams,
                    *FString::Printf(
                        TEXT("component name '%s' is not a safe folder name (it would export as '%s'): no "
                             "path separators, spaces, : * ? \" < > |, control characters, trailing dots, or "
                             "Windows device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9)"),
                        *CompName, *FSensorExportUtils::SanitizePathName(CompName)), RsReason::ParamInvalid, TEXT("name"));
            }
            if (TOptional<FRsRpcError> E = RefuseNoneName(CompName, TEXT("attach_sensor"))) { return MoveTemp(*E); }
            const FName CompFName(*CompName);

            // Review C++ finding H3: NewObject with an in-use name triggers
            // StaticAllocateObject's in-place replacement of the live component
            // (corruption; fatal check on class mismatch). The realistic
            // trigger is a client retry after a timeout. Fail loud instead.
            if (StaticFindObjectFast(nullptr, Actor, CompFName) != nullptr)
            {
                return Fail(RsErr_SensorAttachFailed,
                    *FString::Printf(TEXT("component name '%s'%s already in use on actor %s — pass a unique 'name'"),
                        *CompName, bDefaultName ? TEXT(" (the default: the sensor type)") : TEXT(""), *Actor->GetName()), RsReason::NameInUse, TEXT("name"));
            }

            FString SocketStr;
            Params->TryGetStringField(TEXT("socket"), SocketStr);
            const FName Socket = SocketStr.IsEmpty() ? NAME_None : FName(*SocketStr);

            const FVector Loc = ReadVec3(Params, TEXT("relative_location"), FVector::ZeroVector);
            const FRotator Rot = ReadRotPyrDeg(Params, TEXT("relative_rotation_pyr_deg"), FRotator::ZeroRotator);

            USceneComponent* NewComp = NewObject<USceneComponent>(Actor, SensorClass, CompFName);
            if (!NewComp)
            {
                return Fail(RsErr_SensorAttachFailed, TEXT("NewObject failed"), RsReason::CreateFailed);
            }

            // Apply config BEFORE RegisterComponent so InitializeSensor sees configured values.
            // STRICT (testbed 2.1d A2; ADR-0044): one path that does not apply refuses the whole call and
            // the half-made component is destroyed. A sensor attached with a setting left at its class
            // default renders plausible output as if configured as asked (mind: a silent substitution
            // decodes garbage as data), and a `skipped` list in a success reply only helped a caller
            // that read it. Test: RealisticSensors.Api.AttachSensorRefusesAPathThatDoesNotApply.
            const TSharedPtr<FJsonObject>* CfgObj = nullptr;
            if (Params->TryGetObjectField(TEXT("config"), CfgObj) && CfgObj->IsValid())
            {
                const FString RoutingKey = FindRoutingConfigKey(*CfgObj);
                if (!RoutingKey.IsEmpty())
                {
                    NewComp->ConditionalBeginDestroy();
                    return Fail(RsErr_InvalidParams,
                        FString::Printf(TEXT("config key '%s' is not settable by config: pass the "
                            "control_mode parameter (routing goes through SetControlMode)"), *RoutingKey), RsReason::ConfigKeyNotSettable, TEXT("config.") + RoutingKey);
                }
                int32 Applied = 0;
                FRsRpcError Refusal;
                if (!ApplyJsonConfig(NewComp, *CfgObj, Applied,
                        FString::Printf(TEXT("attach_sensor: %s was not attached"), *CompName), Refusal))
                {
                    // A path that does not apply, or a session-fixed value out of range (a component not yet
                    // registered is in no session).
                    // NOTE: errors-unreachable RsErr_SessionFixed — ApplyJsonConfig's -32011 needs a running
                    // session that records the sensor, and this one is not registered yet. The schema's
                    // attach_sensor errors leave it out; rs_client tests/test_schema_contract.py reads this
                    // marker when it derives the codes each handler can return.
                    NewComp->ConditionalBeginDestroy();
                    return Refusal;
                }
            }

            // Apply control_mode override before RegisterComponent so registration
            // routes to the right controller/subsystem. A present control_mode is one of the schema's
            // enum: the params check refused null, another type or another name (it used to read as
            // absent, a World sensor). Test: RealisticSensors.Api.AttachSensorRefusesUnknownControlMode.
            FString ControlModeStr;
            if (Params->TryGetStringField(TEXT("control_mode"), ControlModeStr))
            {
                if (ISensorInterface* SensorI = Cast<ISensorInterface>(NewComp))
                {
                    SensorI->GetCommonSettings().ControlMode = ParseControlMode(ControlModeStr);
                }
            }
            else if (ISensorInterface* SensorI = Cast<ISensorInterface>(NewComp))
            {
                // Default to World so an active recording session picks the sensor up.
                // NOTE: not a restatement of the struct default: type_name may resolve to a class
                // whose defaults carry another mode (a Blueprint subclass), and the RPC's default
                // is World whatever the class says.
                SensorI->GetCommonSettings().ControlMode = ESensorControlMode::World;
            }

            USceneComponent* AttachTo = Actor->GetRootComponent();
            if (!AttachTo)
            {
                NewComp->ConditionalBeginDestroy();
                return Fail(RsErr_SensorAttachFailed,
                    *FString::Printf(TEXT("actor %s has no root component"), *ActorId), RsReason::NoRootComponent, TEXT("actor_id"));
            }

            // If the sensor is in Group mode and the user wants
            // ensure_controller (default true), make sure there's a
            // USensorController on the actor — create one with defaults if
            // missing. Set TargetController on the sensor to point at it so
            // FSensorInterfaceUtils::RegisterSensor finds the right one.
            const ESensorControlMode EffectiveMode = [&]() -> ESensorControlMode
            {
                if (ISensorInterface* SI = Cast<ISensorInterface>(NewComp))
                {
                    return SI->GetCommonSettings().ControlMode;
                }
                return ESensorControlMode::World;
            }();

            bool bEnsureController = true;
            Params->TryGetBoolField(TEXT("ensure_controller"), bEnsureController);

            USensorController* EnsuredController = nullptr;
            if (bEnsureController && EffectiveMode == ESensorControlMode::Group)
            {
                EnsuredController = Actor->FindComponentByClass<USensorController>();
                if (!EnsuredController)
                {
                    EnsuredController = NewObject<USensorController>(Actor);
                    // Its folder is attach_controller's default, resolved under the output roots as that call resolves
                    // it, so a later attach_controller of this name asking for no output_path is this controller (it
                    // held the relative class default, resolved against Saved/ whatever the roots said; testbed 2.3
                    // step 1 fix round). Test: RealisticSensors.Api.OutputRoots.AttachSensorController.
                    FString DefaultFolder, Why;
                    if (USensorApiSubsystem::ResolveRpcOutputPath(EnsuredController->OutputPath, Sub->OutputRoots, DefaultFolder, Why))
                    {
                        EnsuredController->OutputPath = DefaultFolder;
                    }
                    else
                    {
                        // NOTE: unreachable by construction: the class default is one plain folder name, which resolves
                        // under the first root.
                        UE_LOG(LogRsApiHandlers, Error, TEXT("attach_sensor: the controller's default folder was refused (%s)"), *Why);
                    }
                    EnsuredController->RegisterComponent();
                    EnsuredController->StartCapturing();
                    UE_LOG(LogRsApiHandlers, Log,
                        TEXT("attach_sensor: auto-created USensorController on '%s'"),
                        *Actor->GetName());
                }
                if (ISensorInterface* SI = Cast<ISensorInterface>(NewComp))
                {
                    SI->GetCommonSettings().TargetController = EnsuredController;
                }
            }

            NewComp->SetupAttachment(AttachTo, Socket);
            NewComp->SetRelativeLocation(Loc);
            NewComp->SetRelativeRotation(Rot);
            NewComp->RegisterComponent();
            // Gap B fix in M2 ensures auto-init if a recording session is already active.

            const bool bIsInit = [NewComp]() -> bool
            {
                if (ISensorInterface* SI = Cast<ISensorInterface>(NewComp)) { return SI->IsInitialized(); }
                return false;
            }();

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("sensor_id"), MakeSensorId(Actor, NewComp));
            Result->SetBoolField(TEXT("is_initialized"), bIsInit);
            // Refused because its folder is taken — in the running world session, or by its
            // controller. Always written: null when not.
            SetRefusedField(Result, World, NewComp);
            if (EnsuredController)
            {
                Result->SetStringField(TEXT("controller_id"),
                    FString::Printf(TEXT("%s::%s"), *Actor->GetName(), *EnsuredController->GetName()));
            }
            return Result;
        };
    }

    // ---- attach_controller ----
    //
    // `name` is required (the params schema; testbed 2.1d D4, ADR-0044). A name already in use on the
    // actor by a CONTROLLER returns that controller when every setting the call asks for — tick_policy,
    // capture_rate_hz, output_path, auto_start, each at its schema default when absent — is the one it
    // holds, and is refused (-32006, controller_settings_differ, field: the first that differs) when one is
    // not: returning it would ignore the request without a word. The rate is compared as it is STORED,
    // the float interval USensorController::CaptureIntervalForRate makes of it (10 and 10.000000001 Hz are
    // one setting; so are two rates above 1000 Hz, which clamp to one interval). A name held by anything
    // else is name_in_use, as before. Tests: RealisticSensors.Api.AttachController.*.
    USensorApiSubsystem::FRpcHandler MakeAttachController(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            const FString ActorId = Params->GetStringField(TEXT("actor_id"));   // required by the params schema
            AActor* Actor = FindActorByName(World, ActorId);
            if (!Actor) { return Fail(RsErr_ActorNotFound, ActorId, RsReason::ActorNotFound, TEXT("actor_id")); }

            const FString CompName = Params->GetStringField(TEXT("name"));   // required, not empty: the params schema
            if (TOptional<FRsRpcError> E = RefuseNoneName(CompName, TEXT("attach_controller"))) { return MoveTemp(*E); }
            const FName CompFName(*CompName);

            // tick_policy is one of the schema's enum (any case): the params check refused any other
            // name before this ran — an unknown one used to run as EveryFrame (testbed 2.1d B2).
            // Absent = EveryFrame, the schema default.
            FString TickPolicyStr = TEXT("EveryFrame");
            Params->TryGetStringField(TEXT("tick_policy"), TickPolicyStr);
            ESensorTickPolicy TickPolicy = ESensorTickPolicy::EveryFrame;
            if (TickPolicyStr.Equals(TEXT("FixedInterval"), ESearchCase::IgnoreCase)) { TickPolicy = ESensorTickPolicy::FixedInterval; }
            else if (TickPolicyStr.Equals(TEXT("PostPhysics"), ESearchCase::IgnoreCase)) { TickPolicy = ESensorTickPolicy::PostPhysics; }
            else if (TickPolicyStr.Equals(TEXT("Manual"), ESearchCase::IgnoreCase)) { TickPolicy = ESensorTickPolicy::Manual; }

            // At least 0.1 Hz and finite (the schema's minimum): 0, a negative rate and an infinity used
            // to reach SetCaptureRate, which ran them as 0.1 Hz (testbed 2.1d B2). Above 1000 Hz it
            // still clamps, with a Warning, to the shortest interval StartCapturing accepts.
            float CaptureRate = USensorController::DefaultCaptureRateHz;   // the schema default, 30
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("capture_rate_hz"), CaptureRate)) { return MoveTemp(*E); }

            // Confined to the output roots, as start_recording's (testbed 2.3; 1.5 review F11 (c)): the
            // controller is given the resolved absolute folder, and a refused path makes no controller.
            // Test: RealisticSensors.Api.OutputRoots.RpcRefusals.
            FString RequestedOutputPath = TEXT("RealisticSensors");
            Params->TryGetStringField(TEXT("output_path"), RequestedOutputPath);
            FString OutputPath;
            {
                FString Why;
                if (!USensorApiSubsystem::ResolveRpcOutputPath(RequestedOutputPath, Sub->OutputRoots, OutputPath, Why))
                {
                    return Fail(RsErr_InvalidParams, FString::Printf(TEXT("output_path refused: %s"), *Why),
                        RsReason::OutputPathRefused, TEXT("output_path"));
                }
            }

            bool bAutoStart = true;
            Params->TryGetBoolField(TEXT("auto_start"), bAutoStart);

            auto TickPolicyName = [](ESensorTickPolicy P)
            {
                return P == ESensorTickPolicy::FixedInterval ? TEXT("FixedInterval") :
                       P == ESensorTickPolicy::PostPhysics   ? TEXT("PostPhysics") :
                       P == ESensorTickPolicy::Manual        ? TEXT("Manual") :
                                                               TEXT("EveryFrame");
            };
            auto Reply = [&](const USensorController* Ctrl) -> FRsRpcReply
            {
                TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
                Result->SetStringField(TEXT("controller_id"),
                    FString::Printf(TEXT("%s::%s"), *Actor->GetName(), *Ctrl->GetName()));
                Result->SetStringField(TEXT("actor_id"), Actor->GetName());
                Result->SetBoolField(TEXT("is_capturing"), Ctrl->IsCapturing());
                Result->SetStringField(TEXT("tick_policy"), TickPolicyName(Ctrl->TickPolicy));
                Result->SetNumberField(TEXT("capture_rate_hz"), Ctrl->GetCaptureRate());
                return Result;
            };

            // Review C++ finding H3: NewObject with an in-use name triggers StaticAllocateObject's in-place
            // replacement of the live component (corruption; fatal check on class mismatch). The realistic
            // trigger is a client retry after a timeout — which is why a controller of that name with the
            // same settings is returned, not refused.
            if (UObject* Existing = StaticFindObjectFast(nullptr, Actor, CompFName))
            {
                const USensorController* Ctrl = Cast<USensorController>(Existing);
                if (!Ctrl || !IsValid(Ctrl))
                {
                    return Fail(RsErr_SensorAttachFailed,
                        FString::Printf(TEXT("component name '%s' already in use on actor %s by a %s — pass a unique name"),
                            *CompName, *Actor->GetName(), Ctrl ? TEXT("controller being destroyed") : *Existing->GetClass()->GetName()),
                        RsReason::NameInUse, TEXT("name"));
                }
                FString Field, Held, Asked;
                if (Ctrl->TickPolicy != TickPolicy)
                {
                    Field = TEXT("tick_policy"); Held = TickPolicyName(Ctrl->TickPolicy); Asked = TickPolicyName(TickPolicy);
                }
                else if (Ctrl->CaptureInterval != USensorController::CaptureIntervalForRate(CaptureRate))
                {
                    Field = TEXT("capture_rate_hz");
                    Held = FString::Printf(TEXT("%g Hz"), Ctrl->GetCaptureRate());
                    Asked = FString::Printf(TEXT("%g Hz"), CaptureRate);
                }
                // The FOLDERS are compared: a controller attach_sensor made holds this call's default resolved (the
                // folder it asks for when it asks for none); one a Blueprint made may hold a relative path.
                else if (const FString HeldFolder = FSensorInterfaceUtils::ResolveOutputPath(Ctrl->OutputPath);
                         !FPaths::IsSamePath(HeldFolder, OutputPath))
                {
                    Field = TEXT("output_path"); Held = HeldFolder; Asked = OutputPath;
                }
                else if (Ctrl->bAutoStart != bAutoStart)
                {
                    Field = TEXT("auto_start"); Held = Ctrl->bAutoStart ? TEXT("true") : TEXT("false"); Asked = bAutoStart ? TEXT("true") : TEXT("false");
                }
                if (!Field.IsEmpty())
                {
                    return Fail(RsErr_SensorAttachFailed,
                        FString::Printf(TEXT("controller '%s' on actor %s exists with %s %s, and this call asks for %s; "
                                             "nothing was changed — pass the same settings to get it, or another name"),
                            *CompName, *Actor->GetName(), *Field, *Held, *Asked),
                        RsReason::ControllerSettingsDiffer, Field);
                }
                return Reply(Ctrl);
            }

            USensorController* Ctrl = NewObject<USensorController>(Actor, CompFName);
            if (!Ctrl)
            {
                return Fail(RsErr_SensorAttachFailed, TEXT("NewObject<USensorController> failed"), RsReason::CreateFailed);
            }
            Ctrl->TickPolicy = TickPolicy;
            Ctrl->SetCaptureRate(CaptureRate);
            Ctrl->OutputPath = OutputPath;
            Ctrl->bAutoStart = bAutoStart;
            Ctrl->RegisterComponent();
            if (bAutoStart)
            {
                Ctrl->StartCapturing();
            }
            return Reply(Ctrl);
        };
    }

    // ---- configure_sensor ----
    USensorApiSubsystem::FRpcHandler MakeConfigureSensor(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            // sensor_id (a string) and config (an object) are required by the params schema.
            const FString SensorId = Params->GetStringField(TEXT("sensor_id"));
            const TSharedPtr<FJsonObject>* CfgObj = nullptr;
            Params->TryGetObjectField(TEXT("config"), CfgObj);

            USceneComponent* Comp = FindSensorComponent(World, SensorId);
            if (!Comp) { return Fail(RsErr_SensorNotFound, SensorId, RsReason::SensorNotFound, TEXT("sensor_id")); }

            const FString RoutingKey = FindRoutingConfigKey(*CfgObj);
            if (!RoutingKey.IsEmpty())
            {
                return Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("config key '%s' is not settable by config: a control-mode "
                        "change must go through SetControlMode (refused while the sensor is being "
                        "recorded); nothing was applied"), *RoutingKey), RsReason::ConfigKeyNotSettable, TEXT("config.") + RoutingKey);
            }

            // STRICT like attach_sensor (owner, 2026-10-23; testbed 2.1d T3c; ADR-0044): one path that does
            // not apply refuses the call (-32004 config_path_invalid), and every refusal leaves the sensor
            // exactly as it was — ApplyJsonConfig decides them all before anything is written. A success
            // applied every path, so the reply carries no `skipped`.
            // Test: RealisticSensors.SessionFixed.RefusedConfigureLeavesTheSensor.
            int32 Applied = 0;
            FRsRpcError Refusal;
            if (!ApplyJsonConfig(Comp, *CfgObj, Applied, TEXT("configure_sensor: nothing was applied"), Refusal))
            {
                return Refusal;
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("applied_count"), Applied);
            return Result;
        };
    }

    // ---- detach_sensor ----
    USensorApiSubsystem::FRpcHandler MakeDetachSensor(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            const FString SensorId = Params->GetStringField(TEXT("sensor_id"));   // required by the params schema
            USceneComponent* Comp = FindSensorComponent(World, SensorId);
            // Idempotent — if already gone, return ok.
            if (Comp)
            {
                if (ISensorInterface* SI = Cast<ISensorInterface>(Comp))
                {
                    SI->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
                }
                Comp->DestroyComponent();
                FreeComponentName(Comp);   // the name is free for a new attach at once, not at the next GC
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetBoolField(TEXT("ok"), true);
            return Result;
        };
    }

    // ---- list_sensors ----
    USensorApiSubsystem::FRpcHandler MakeListSensors(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            FString ActorIdFilter;
            const bool bFilter = Params->TryGetStringField(TEXT("actor_id"), ActorIdFilter);

            TArray<TSharedPtr<FJsonValue>> SensorArr;
            bool bActorFound = false;
            for (TActorIterator<AActor> It(World); It; ++It)
            {
                if (bFilter && It->GetName() != ActorIdFilter) { continue; }
                bActorFound = true;
                for (UActorComponent* AC : It->GetComponents())
                {
                    USceneComponent* SC = Cast<USceneComponent>(AC);
                    if (!SC) { continue; }
                    ISensorInterface* SI = Cast<ISensorInterface>(SC);
                    if (!SI) { continue; }

                    TSharedPtr<FJsonObject> Info = MakeShared<FJsonObject>();
                    Info->SetStringField(TEXT("sensor_id"), MakeSensorId(*It, SC));
                    Info->SetStringField(TEXT("type_name"), SC->GetClass()->GetName());
                    Info->SetStringField(TEXT("name"), SC->GetName());
                    Info->SetBoolField(TEXT("is_initialized"), SI->IsInitialized());
                    Info->SetStringField(TEXT("control_mode"),
                        ControlModeToString(SI->GetCommonSettings().ControlMode));
                    SetRefusedField(Info, World, SC);
                    SensorArr.Add(MakeShared<FJsonValueObject>(Info));
                }
            }
            // An actor_id that names no actor is refused (owner, 2026-10-23; testbed 2.1d T3c): an empty
            // list read as "this actor carries no sensor", the answer for an actor that exists. A typo'd or
            // stale id then looked like a sensorless host. Test: RealisticSensors.Api.ListSensors.UnknownActorRefused.
            if (bFilter && !bActorFound)
            {
                return Fail(RsErr_ActorNotFound, FString::Printf(TEXT("Actor not found: %s"), *ActorIdFilter),
                    RsReason::ActorNotFound, TEXT("actor_id"));
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetArrayField(TEXT("sensors"), SensorArr);
            return Result;
        };
    }

    // ---- find_sensor ----
    // Locate an already-attached sensor component on a host actor by its ADR-0024 name and either
    // sensor_name or type_name (or both; type_name is the component's UClass name, as `list_sensors`
    // and `attach_sensor` spell it: testbed 2.1d D6 renamed it from sensor_type, which is the
    // sensor_config.json key for another value). Returns the same fields as `list_sensors` for a
    // single match. Used by stage `test.py` runners to interact with sensors that
    // `setup_stage.py` baked into the umap at edit-time.
    USensorApiSubsystem::FRpcHandler MakeFindSensor(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            FString HostName = Params->GetStringField(TEXT("host_name"));   // required by the params schema
            FString SensorName, TypeName;
            HostName.TrimStartAndEndInline();
            Params->TryGetStringField(TEXT("sensor_name"), SensorName);
            Params->TryGetStringField(TEXT("type_name"), TypeName);
            if (SensorName.IsEmpty() && TypeName.IsEmpty())
            {
                return Fail(RsErr_InvalidParams,
                    TEXT("sensor_name or type_name (or both) required"), RsReason::ParamMissing);
            }

            // The host is the actor whose ADR-0024 name (its RS_Name tag value, else its
            // cook-stable FName — RS::Thermal::MakeActorKeyName) equals host_name, trimmed and
            // case-insensitively. NEVER the editor label: a label does not exist in a
            // cooked build, so a label match made direct mode resolve differently per build. A
            // TAGGED actor answers to its RS_Name only, not to its FName — the rule yields one
            // name, as it does for set_environment's volume names and the rs.Stage.ClearAll keep-list.
            // Test: RealisticSensors.Api.FindSensor.HostByAdr0024Name.
            AActor* Host = nullptr;
            for (TActorIterator<AActor> It(World); It; ++It)
            {
                if (RS::Thermal::MakeActorKeyName(*It).ToString().Equals(HostName, ESearchCase::IgnoreCase))
                {
                    if (Host)
                    {
                        // Two actors sharing one RS_Name (a copy-pasted tagged actor): picking the
                        // first iterated would be arbitrary. Refuse and name both.
                        return Fail(RsErr_InvalidParams, *FString::Printf(
                            TEXT("host_name '%s' is ambiguous: actors '%s' and '%s' share that ADR-0024 name — give each a distinct RS_Name tag"),
                            *HostName, *Host->GetName(), *It->GetName()), RsReason::HostAmbiguous, TEXT("host_name"));
                    }
                    Host = *It;
                }
            }
            if (!Host)
            {
                return Fail(RsErr_ActorNotFound, *FString::Printf(
                    TEXT("host actor not found: no actor's ADR-0024 name (RS_Name tag, else FName) is '%s'"), *HostName), RsReason::ActorNotFound, TEXT("host_name"));
            }

            for (UActorComponent* AC : Host->GetComponents())
            {
                USceneComponent* SC = Cast<USceneComponent>(AC);
                if (!SC) { continue; }
                ISensorInterface* SI = Cast<ISensorInterface>(SC);
                if (!SI) { continue; }
                if (!SensorName.IsEmpty() && !SC->GetName().Equals(SensorName, ESearchCase::IgnoreCase)) { continue; }
                if (!TypeName.IsEmpty() && !SC->GetClass()->GetName().Equals(TypeName, ESearchCase::IgnoreCase)) { continue; }

                TSharedPtr<FJsonObject> Info = MakeShared<FJsonObject>();
                Info->SetStringField(TEXT("sensor_id"), MakeSensorId(Host, SC));
                Info->SetStringField(TEXT("type_name"), SC->GetClass()->GetName());
                Info->SetStringField(TEXT("name"), SC->GetName());
                Info->SetBoolField(TEXT("is_initialized"), SI->IsInitialized());
                Info->SetStringField(TEXT("control_mode"),
                    ControlModeToString(SI->GetCommonSettings().ControlMode));
                SetRefusedField(Info, World, SC);
                return Info;
            }

            return Fail(RsErr_SensorNotFound,
                *FString::Printf(TEXT("no sensor matching name=%s type_name=%s on host %s"),
                    *SensorName, *TypeName, *HostName), RsReason::SensorNotFound);
        };
    }

    // ---- rescan_world ----
    USensorApiSubsystem::FRpcHandler MakeRescanWorld(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& /*Params*/)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>();
            if (!WS) { return Fail(RsErr_InternalError, TEXT("USensorWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            const int32 SensorCount = WS->RescanAllSensors();

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("sensors_rescanned"), SensorCount);
            return Result;
        };
    }

    // ---- rescan_controller ----
    USensorApiSubsystem::FRpcHandler MakeRescanController(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            const FString ActorId = Params->GetStringField(TEXT("actor_id"));   // required by the params schema

            AActor* Actor = FindActorByName(World, ActorId);
            if (!Actor)
            {
                return Fail(RsErr_ActorNotFound,
                    FString::Printf(TEXT("Actor not found: %s"), *ActorId), RsReason::ActorNotFound, TEXT("actor_id"));
            }

            USensorController* Ctrl = Actor->FindComponentByClass<USensorController>();
            if (!Ctrl)
            {
                return Fail(RsErr_InternalError,
                    FString::Printf(TEXT("No USensorController on actor: %s"), *ActorId), RsReason::NoController, TEXT("actor_id"));
            }

            const int32 SensorCount = Ctrl->RescanAllSensors();

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("actor_id"), Actor->GetName());
            Result->SetNumberField(TEXT("sensors_rescanned"), SensorCount);
            return Result;
        };
    }

    // ---- rescan_sensor ----
    USensorApiSubsystem::FRpcHandler MakeRescanSensor(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            const FString SensorId = Params->GetStringField(TEXT("sensor_id"));   // required by the params schema

            USceneComponent* SC = FindSensorComponent(World, SensorId);
            if (!SC)
            {
                return Fail(RsErr_SensorNotFound,
                    FString::Printf(TEXT("Sensor not found: %s"), *SensorId), RsReason::SensorNotFound, TEXT("sensor_id"));
            }

            ISensorInterface* Sensor = Cast<ISensorInterface>(SC);
            if (!Sensor)
            {
                return Fail(RsErr_InternalError,
                    FString::Printf(TEXT("Component is not an ISensorInterface: %s"), *SensorId), RsReason::NotASensor, TEXT("sensor_id"));
            }

            Sensor->Rescan();

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("sensor_id"), SensorId);
            return Result;
        };
    }

    // ---- rescan_actor ----
    USensorApiSubsystem::FRpcHandler MakeRescanActor(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            const FString ActorId = Params->GetStringField(TEXT("actor_id"));   // required by the params schema

            AActor* Actor = FindActorByName(World, ActorId);
            if (!Actor)
            {
                return Fail(RsErr_ActorNotFound,
                    FString::Printf(TEXT("Actor not found: %s"), *ActorId), RsReason::ActorNotFound, TEXT("actor_id"));
            }

            USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>();
            if (WS) { WS->NotifyActorMutated(Actor); }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("actor_id"), Actor->GetName());
            return Result;
        };
    }
}
