// ThermalHandlers.cpp
//
// The thermal environment, solver and level-registry methods: set_environment, get_environment,
// solve_thermal_steady_state, advance_thermal_seconds, thermal_diurnal_spinup, pin_thermal_level,
// release_thermal_level, get_thermal_levels, get_thermal_inputs, set_thermal_use, add_thermal_print,
// clear_thermal_prints, thermal_cold_start_levels and get_thermal_left_out.
// RsApiHandlers::RegisterAll (Api/SensorApiHandlers.cpp) registers them.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends

#include "CameraSensors/Segmentation/ThermalSensor.h"   // the temperature-owner test — pin_thermal_level's guard
#include "Thermal/ThermalLevelKeys.h"   // MakeActorKeyName / FindActorByKeyName — ADR-0024's one spelling
#include "Control/ThermalEnvFormat.h"   // RS::Thermal::EnvFormat — set_environment / get_environment's format
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Control/ThermalObjectComponent.h"  // UThermalObjectComponent — for get_thermal_inputs
#include "Control/ThermalUseComponent.h"     // heat from use — for set_thermal_use
#include "Api/ThermalInputsJson.h"   // RS::ThermalInputs entry builders — the ONE serialization
#include "Core/SensorExportUtils.h"   // FSensorExportUtils::GetRsActorName
#include "Engine/Texture.h"   // UTexture — the pin guard names the data texture that owns the temperature
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Thermal/ThermalLevelRegistry.h"   // FThermalLevelKey/FThermalLevel — for the level pin/release/inspect RPCs

namespace RsApiHandlers
{
namespace
{
    // ---- thermal LEVEL registry: scope <-> wire string ----
    //
    // The wire spells EThermalLevelScope in lower_snake_case. One pair of
    // helpers so pin/release parse and get_thermal_levels serializes through
    // the same table. Component scope is deliberately absent from the wire:
    // components keep their own tag/held paths (design note 2026-08-31).
    const TCHAR* ThermalLevelScopeToString(EThermalLevelScope Scope)
    {
        switch (Scope)
        {
        case EThermalLevelScope::Component:     return TEXT("component");
        case EThermalLevelScope::Class:         return TEXT("class");
        case EThermalLevelScope::Type:          return TEXT("type");
        case EThermalLevelScope::ActorOverride: return TEXT("actor_override");
        case EThermalLevelScope::Landscape:     return TEXT("landscape");
        default:                                return TEXT("unknown");
        }
    }

    bool ParseThermalLevelScope(const FString& In, EThermalLevelScope& OutScope)
    {
        if (In.Equals(TEXT("class"), ESearchCase::IgnoreCase))          { OutScope = EThermalLevelScope::Class;         return true; }
        if (In.Equals(TEXT("type"), ESearchCase::IgnoreCase))           { OutScope = EThermalLevelScope::Type;          return true; }
        if (In.Equals(TEXT("actor_override"), ESearchCase::IgnoreCase)) { OutScope = EThermalLevelScope::ActorOverride; return true; }
        if (In.Equals(TEXT("landscape"), ESearchCase::IgnoreCase))      { OutScope = EThermalLevelScope::Landscape;     return true; }
        return false;
    }

    // The actor a param names: its FName, else its RS_Name (ADR-0024: the tag is the addressable name in a cooked
    // build, GetActorLabel() is editor-only). Null when no actor has it.
    AActor* FindActorByEitherName(UWorld* World, const FString& ActorId)
    {
        if (AActor* Found = FindActorByName(World, ActorId)) { return Found; }
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            FString RsName;
            if (FSensorExportUtils::GetRsActorName(*It, RsName) && RsName.Equals(ActorId.TrimStartAndEnd(), ESearchCase::IgnoreCase))
            {
                return *It;
            }
        }
        return nullptr;
    }

    // Shared key parser for pin_thermal_level / release_thermal_level — the two
    // methods address a level identically and must not drift apart. Builds the
    // key exactly as the registry does: Name is NAME_None except for
    // type/actor_override, ClassId is 0 except for class, and `Actor` is NAME_None
    // except for a class/type MEMBER key (ADR-0027 2b).
    bool ParseThermalLevelKey(const TSharedPtr<FJsonObject>& Params, FThermalLevelKey& OutKey,
                              FRsRpcError& OutError)
    {
        // Every caller passes a scope of the schema's enum (any case): pin / release require it, and
        // get_thermal_inputs calls this only when it is present; the params check refused any other
        // value — and a class_id that is not an integer in [0, 255], or an `actor` that is not a
        // string — before the handler ran (ADR-0044).
        const FString ScopeStr = Params->GetStringField(TEXT("scope"));
        EThermalLevelScope Scope = EThermalLevelScope::Landscape;
        ParseThermalLevelScope(ScopeStr, Scope);

        OutKey = FThermalLevelKey();
        OutKey.Scope = Scope;

        if (Scope == EThermalLevelScope::Type || Scope == EThermalLevelScope::ActorOverride)
        {
            FString NameStr;
            if (!Params->TryGetStringField(TEXT("name"), NameStr) || NameStr.IsEmpty())
            {
                OutError = Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("'name' string is required for scope '%s'"), *ScopeStr), RsReason::ParamMissing, TEXT("name"));
                return false;
            }
            OutKey.Name = FName(*NameStr);
        }
        else if (Scope == EThermalLevelScope::Class)
        {
            double Tmp;
            if (!Params->TryGetNumberField(TEXT("class_id"), Tmp))
            {
                OutError = Fail(RsErr_InvalidParams, TEXT("'class_id' number is required for scope 'class'"), RsReason::ParamMissing, TEXT("class_id"));
                return false;
            }
            OutKey.ClassId = static_cast<uint8>(Tmp);
        }
        // Landscape: the one key; name/class_id are ignored, never keyed on.

        // ADR-0027 2b — the MEMBER half of a class/type key: one actor of that class or type,
        // named by ADR-0024's rule (its RS_Name tag value, else its FName). Omitted (or empty)
        // addresses the POOLED key, which is the level of what has no level of its own (an object of a
        // packed world, a landscape, a slot of an actor with its own thermal tag or component).
        // Refused BY NAME on any other scope rather than ignored: an 'actor' on an
        // actor_override key is the caller spelling the same thing twice in two places ('name' IS
        // the actor there), and on the landscape it addresses nothing — silently dropping it would
        // answer for a DIFFERENT level than the one they typed.
        if (Params->HasField(TEXT("actor")))
        {
            if (Scope != EThermalLevelScope::Class && Scope != EThermalLevelScope::Type)
            {
                OutError = Fail(RsErr_InvalidParams,
                    FString::Printf(
                        TEXT("'actor' names a class/type MEMBER level (ADR-0027 2b) and has no "
                             "meaning for scope '%s' — for 'actor_override' the actor IS 'name'"),
                        *ScopeStr), RsReason::ParamCombination, TEXT("actor"));
                return false;
            }
            const FString ActorStr = Params->GetStringField(TEXT("actor"));
            // An EMPTY string is the pooled key, spelled explicitly — the same thing get_levels
            // reports for a key that carries no actor. Not an error.
            if (!ActorStr.IsEmpty()) { OutKey.Actor = FName(*ActorStr); }
        }
        return true;
    }

    /** A refused environment change as the wire's error: -32602, its reason by the problem's kind. */
    FRsRpcError EnvProblemToError(const TCHAR* Method, const RS::Thermal::EnvFormat::FProblem& Problem)
    {
        using RS::Thermal::EnvFormat::EProblem;
        const TCHAR* Reason = RsReason::ParamInvalid;
        switch (Problem.Kind)
        {
        case EProblem::UnknownKey:       Reason = RsReason::UnknownParam;     break;
        case EProblem::BadValue:         Reason = RsReason::ParamInvalid;     break;
        case EProblem::VolumeNotFound:   Reason = RsReason::VolumeNotFound;   break;
        case EProblem::NoClimateProfile: Reason = RsReason::NoClimateProfile; break;
        }
        return Fail(RsErr_InvalidParams, FString::Printf(TEXT("%s: %s; nothing was applied (RS ADR-0048)"), Method, *Problem.Message),
                    Reason, Problem.Field);
    }

    /** A volume the reply leaves out for a name it shares with another registered volume (which no call
     *  can address: ADR-0048 decision 2; RS::Thermal::EnvFormat::VolumesToJson keeps the first), named
     *  in a Warning. */
    void SayVolumesLeftOut(const TArray<const AWeatherEnvironmentVolume*>& LeftOut)
    {
        for (const AWeatherEnvironmentVolume* Vol : LeftOut)
        {
            UE_LOG(LogRsApiHandlers, Warning,
                TEXT("Weather volume '%s' (%s) shares its name with another registered volume and is left out of the reply "
                     "(ADR-0048 decision 2: give each a distinct RS_Name tag)"),
                *RS::Thermal::EnvFormat::VolumeName(Vol), *Vol->GetPathName());
        }
    }

    /** {"<name>": layer} for each volume (RS::Thermal::EnvFormat::VolumesToJson), a left-out one said. */
    TSharedRef<FJsonObject> VolumeLayersJson(const UThermalWorldSubsystem& TWS, const TArray<AWeatherEnvironmentVolume*>& Volumes)
    {
        TArray<const AWeatherEnvironmentVolume*> LeftOut;
        TSharedRef<FJsonObject> Out = RS::Thermal::EnvFormat::VolumesToJson(TWS, Volumes, LeftOut);
        SayVolumesLeftOut(LeftOut);
        return Out;
    }
}

    // ---- set_environment / get_environment (RS ADR-0048) ----
    //
    // The world's runtime environment state, in its one format (Control/ThermalEnvFormat.h, which
    // reads, applies and writes it; these two only map its problems to the wire). Tests:
    // RealisticSensors.Thermal.EnvRpc.*.

    // set_environment: change the state (decisions 2, 3, 4a, 6). Every name is resolved and every value
    // read and checked before anything is applied, so a refused call changes nothing. Reply: each layer
    // the call touched, as get_environment returns it ("volumes": null touches every registered volume),
    // and `warnings`, one line per value set that its layer does not read (decision 4a), always present.
    // NOTE: the params check refuses a bad world layer first (its schema is complete, so its refusal says
    // param_invalid with field 'world'); the volumes' layers are open in the schema (their keys are
    // names), so ReadChanges refuses those, with the path of the value at fault.
    USensorApiSubsystem::FRpcHandler MakeSetEnvironment(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            RS::Thermal::EnvFormat::FChanges Changes;
            RS::Thermal::EnvFormat::FProblem Problem;
            if (!RS::Thermal::EnvFormat::ReadChanges(*TWS, Params, Changes, Problem))
            {
                return EnvProblemToError(TEXT("set_environment"), Problem);
            }
            const TArray<FString> Warnings = RS::Thermal::EnvFormat::ApplyChanges(*TWS, Changes);

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            if (Changes.bWorld) { Result->SetObjectField(TEXT("world"), RS::Thermal::EnvFormat::LayerToJson(*TWS, nullptr)); }
            if (Changes.bClearAllVolumes)
            {
                Result->SetObjectField(TEXT("volumes"), VolumeLayersJson(*TWS, TWS->GetRegisteredEnvironmentVolumes()));
            }
            else if (Changes.Volumes.Num() > 0)
            {
                TArray<AWeatherEnvironmentVolume*> Touched;
                for (const RS::Thermal::EnvFormat::FVolumeChange& V : Changes.Volumes) { Touched.Add(V.Volume); }
                Result->SetObjectField(TEXT("volumes"), VolumeLayersJson(*TWS, Touched));
            }
            TArray<TSharedPtr<FJsonValue>> Lines;
            for (const FString& Line : Warnings) { Lines.Add(MakeShared<FJsonValueString>(Line)); }
            Result->SetArrayField(TEXT("warnings"), Lines);
            return Result;
        };
    }

    // get_environment: read the state (decision 7). {} is the world and every registered volume;
    // {"world": true} and {"volumes": [...]} select (together, both); {"at": [x, y, z]} (cm, world),
    // alone, is the values in effect there and the layers that apply, in apply order.
    USensorApiSubsystem::FRpcHandler MakeGetEnvironment(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            const bool bWorld = Params->HasField(TEXT("world"));   // only `true`: the params schema's enum
            const TArray<TSharedPtr<FJsonValue>>* Names = nullptr;
            const bool bVolumes = Params->TryGetArrayField(TEXT("volumes"), Names);
            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();

            if (Params->HasField(TEXT("at")))
            {
                if (bWorld || bVolumes)
                {
                    return Fail(RsErr_InvalidParams,
                        TEXT("get_environment: 'at' reads the values at a point and goes alone; 'world' and 'volumes' select layers"),
                        RsReason::ParamCombination, TEXT("at"));
                }
                // Three finite numbers: the params schema's vec3 refused anything else.
                const FVector At = ReadVec3(Params, TEXT("at"), FVector::ZeroVector);
                Result->SetArrayField(TEXT("at"), Json3(At.X, At.Y, At.Z));
                Result->SetObjectField(TEXT("values"), RS::Thermal::EnvFormat::EnvironmentToJson(TWS->GetEnvironmentAt(At)));
                // The list GetEnvironmentAt applied: the world first, then each contributing volume.
                TArray<TSharedPtr<FJsonValue>> Layers;
                TSharedPtr<FJsonObject> World = MakeShared<FJsonObject>();
                World->SetStringField(TEXT("layer"), TEXT("world"));
                Layers.Add(MakeShared<FJsonValueObject>(World));
                for (const FThermalContributingVolume& V : TWS->GetContributingVolumesAt(At))
                {
                    TSharedPtr<FJsonObject> Layer = MakeShared<FJsonObject>();
                    Layer->SetStringField(TEXT("layer"), TEXT("volume"));
                    Layer->SetStringField(TEXT("name"), RS::Thermal::EnvFormat::VolumeName(V.Volume));
                    Layer->SetNumberField(TEXT("weight"), V.Weight);
                    Layers.Add(MakeShared<FJsonValueObject>(Layer));
                }
                Result->SetArrayField(TEXT("layers"), Layers);
                return Result;
            }

            // {}: the whole state, the very object every TrackedActors frame writes at properties.rs.environment
            // (decision 11; Test: RealisticSensors.Thermal.EnvRecording.ChangesAfterSet).
            if (!bWorld && !bVolumes)
            {
                TArray<const AWeatherEnvironmentVolume*> LeftOut;
                TSharedRef<FJsonObject> State = RS::Thermal::EnvFormat::StateToJson(TWS, LeftOut);
                SayVolumesLeftOut(LeftOut);
                return State;
            }
            if (bVolumes)
            {
                // Every name resolves before anything is written, so an unknown one answers no layer at all.
                TArray<AWeatherEnvironmentVolume*> Selected;
                for (int32 i = 0; i < Names->Num(); ++i)
                {
                    const FString Name = (*Names)[i]->AsString();   // strings: the params schema's items
                    FString WhyNot;
                    AWeatherEnvironmentVolume* Vol = RS::Thermal::EnvFormat::FindVolume(*TWS, Name, WhyNot);
                    const FString Field = FString::Printf(TEXT("volumes[%d]"), i);
                    if (!Vol)
                    {
                        return Fail(RsErr_InvalidParams, FString::Printf(TEXT("get_environment: '%s': %s"), *Field, *WhyNot),
                                    RsReason::VolumeNotFound, Field);
                    }
                    Selected.AddUnique(Vol);
                }
                Result->SetObjectField(TEXT("volumes"), VolumeLayersJson(*TWS, Selected));
            }
            if (bWorld) { Result->SetObjectField(TEXT("world"), RS::Thermal::EnvFormat::LayerToJson(*TWS, nullptr)); }
            return Result;
        };
    }

    // ---- solve_thermal_steady_state ----
    //
    // One-shot equilibrium solve on the world's UThermalWorldSubsystem. JSON params:
    //   max_iterations  optional number — iteration cap (default 1000, >= 1: the schema minimum)
    //   tolerance_c     optional number — per-iteration max-delta convergence tolerance, degC (default 0.01)
    //   internal_step_s optional number — ODE integration step, seconds (default 1.0)
    // Returns { converged, iterations, components, final_max_delta_c, held }; converged=false means the
    // iteration cap was hit OR a value was held at its last finite value (held > 0). An empty registry
    // (components == 0) is an ERROR, not a silent success: RsErr_ThermalRegistryEmpty
    // (surface-state contract §6).
    USensorApiSubsystem::FRpcHandler MakeSolveThermalSteadyState(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
            if (!TWS) { return Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            int32 MaxIterations   = 1000;
            float ToleranceC      = 0.01f;
            float InternalStep_s  = 1.0f;

            double Tmp;
            // Every number param is finite: the params check refuses a non-finite number (ADR-0044).
            if (Params->TryGetNumberField(TEXT("max_iterations"), Tmp))
            {
                // An integer in [1, 100000]: the schema's minimum and maximum refused anything else before
                // this ran (below 1 used to be clamped up to 1, testbed 2.1d B2; above, it ran up to INT_MAX
                // iterations on the game thread). In range, so the cast is exact.
                // Ref: the maximum is sized in RS ADR-0044 decision 10 (the testbed's
                // stages/scripts/measure_thermal_step_cost.py, S09_Outdoor, <scratch>\2.1d\T3b\measure, 2026-10-23).
                MaxIterations = static_cast<int32>(Tmp);
            }
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("tolerance_c"), ToleranceC)) { return MoveTemp(*E); }
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("internal_step_s"), InternalStep_s)) { return MoveTemp(*E); }

            const FThermalSolveReport Report = TWS->SolveSteadyState(MaxIterations, ToleranceC, InternalStep_s);
            if (Report.Components == 0)
            {
                return Fail(RsErr_ThermalRegistryEmpty,
                    TEXT("thermal solve: no dynamic components or levels (none registered, or all skip-dynamics/directional) — nothing to solve"), RsReason::RegistryEmpty);
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetBoolField(TEXT("converged"), Report.bConverged);
            Result->SetNumberField(TEXT("iterations"), Report.Iterations);
            Result->SetNumberField(TEXT("components"), Report.Components);
            Result->SetNumberField(TEXT("final_max_delta_c"), Report.FinalMaxDelta_C);
            Result->SetNumberField(TEXT("held"), Report.Held);   // values held at their last finite value (the non-finite hold)
            return Result;
        };
    }

    // ---- advance_thermal_seconds ----
    //
    // Advance the thermal sim by an exact span of SIMULATED seconds — the
    // deterministic replacement for "set a time multiplier, sleep, restore", whose
    // span depended on frame rate, RPC latency and machine load. JSON params:
    //   seconds         REQUIRED number — simulated seconds to integrate (> 0)
    //   internal_step_s optional number — ODE integration step, seconds. Omit it to get
    //                   the subsystem's FixedStep_s (the engine's canonical thermal step);
    //                   the resolved value comes back in the reply so no client keeps a copy.
    // Returns { seconds_advanced, steps, components, internal_step_s }. `seconds_advanced`
    // always equals the request — a span the cap cannot cover is REFUSED up front
    // (-32602, nothing mutated) rather than silently truncated. Empty registry
    // (components == 0) is an ERROR: RsErr_ThermalRegistryEmpty (contract §6). While an
    // outside owner holds the time of day (ADR-0037) the advance is REFUSED:
    // RsErr_ThermalClockOwnedElsewhere with the subsystem's refusal text, which names the
    // owner; nothing is mutated.
    USensorApiSubsystem::FRpcHandler MakeAdvanceThermalSeconds(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
            if (!TWS) { return Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            // seconds is required and every number param is finite (the params check, ADR-0044); the
            // schema has no minimum for either param, so > 0 is judged here.
            double Tmp = Params->GetNumberField(TEXT("seconds"));
            if (Tmp <= 0.0)
            {
                return Fail(RsErr_InvalidParams, TEXT("'seconds' must be finite and > 0"), RsReason::ParamInvalid, TEXT("seconds"));
            }
            const double Seconds = Tmp;

            // 0 => "let the subsystem resolve it to FixedStep_s" (one home for the default). A given step is
            // judged as the float it is stored in: 1e39 is refused (ReadFloatParam), and so is 1e-50, which is
            // > 0 as a double and 0 as a float — it used to run silently at FixedStep_s.
            float InternalStep_s = 0.0f;
            if (Params->HasField(TEXT("internal_step_s")))
            {
                if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("internal_step_s"), InternalStep_s)) { return MoveTemp(*E); }
                if (InternalStep_s <= 0.0f)
                {
                    return Fail(RsErr_InvalidParams, TEXT("'internal_step_s' must be finite and > 0 as a float"), RsReason::ParamInvalid, TEXT("internal_step_s"));
                }
            }

            // Refuse an over-limit span BEFORE anything integrates, so a request the RPC will not run
            // leaves the world exactly as it found it. The step count is derived — seconds over the
            // resolved step, plus one short step for a remainder, exactly as AdvanceSeconds schedules it —
            // so the refusal names `seconds` (the span this step cannot cover) and carries the count and
            // the limit in data {steps, step_limit}. The subsystem's own MaxAdvanceSteps (1e6) guard for
            // direct C++ callers is untouched; this limit is the RPC's (owner's choice 2026-10-23, option A).
            // Ref: RS ADR-0044 decision 10 — 10x the largest caller (S03: 250 s at the 0.0333 s FixedStep_s,
            // 7,508 steps), 2.2 ms/step measured on S09_Outdoor (the testbed's
            // stages/scripts/measure_thermal_step_cost.py, <scratch>\2.1d\T3b\measure, 2026-10-23).
            // Test: RealisticSensors.Api.Schema.ThermalStepMaximums.
            {
                constexpr int32 MaxRpcAdvanceSteps = 100000;
                const float Resolved_s = (InternalStep_s > 0.0f)
                    ? FMath::Max(InternalStep_s, 0.001f)
                    : FMath::Max(TWS->FixedStep_s, 0.001f);
                const double FullSteps = FMath::FloorToDouble(Seconds / (double)Resolved_s);
                const double Steps = FullSteps + ((Seconds - FullSteps * (double)Resolved_s) > 1e-9 ? 1.0 : 0.0);
                // NOTE: a span so long that the count overflows a double (1e306 s at 0.001 s is +inf, and the
                // remainder test then reads inf - inf) is refused the same way, with `steps` left out of data:
                // a non-finite number is not JSON, and the reply check refused it as -32603 (testbed 2.1d T3c).
                if (!FMath::IsFinite(Steps) || Steps > (double)MaxRpcAdvanceSteps)
                {
                    const bool bCounted = FMath::IsFinite(Steps);
                    FRsRpcError Error = Fail(RsErr_InvalidParams,
                        FString::Printf(TEXT("advance_thermal_seconds: %.3f s at a %.4f s step needs %s steps, ")
                                        TEXT("over the %d-step limit; nothing was advanced. Split the span into ")
                                        TEXT("several calls, or use a coarser internal_step_s."),
                                        Seconds, Resolved_s,
                                        bCounted ? *FString::Printf(TEXT("%.0f"), Steps) : TEXT("more"),
                                        MaxRpcAdvanceSteps), RsReason::StepCapExceeded, TEXT("seconds"));
                    if (bCounted) { Error.Data->SetNumberField(TEXT("steps"), Steps); }
                    Error.Data->SetNumberField(TEXT("step_limit"), MaxRpcAdvanceSteps);
                    return Error;
                }
            }

            const FThermalAdvanceReport Report = TWS->AdvanceSeconds(Seconds, InternalStep_s);
            // Not -32602: the params are fine and the WORLD refuses — an outside owner holds the
            // clock (thermal_diurnal_spinup's refusal stays -32602: there the target_hour is wrong).
            // Test: RealisticSensors.Thermal.TimeSource.RpcSurfacesTheOwner.
            if (!Report.Refusal.IsEmpty())
            {
                return Fail(RsErr_ThermalClockOwnedElsewhere, Report.Refusal, RsReason::ClockOwnedElsewhere);
            }
            if (Report.Components == 0)
            {
                return Fail(RsErr_ThermalRegistryEmpty,
                    TEXT("thermal advance: no dynamic components or levels (none registered, or all skip-dynamics/directional) — nothing to advance"), RsReason::RegistryEmpty);
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("seconds_advanced"), Report.SecondsAdvanced);
            Result->SetNumberField(TEXT("steps"), Report.Steps);
            Result->SetNumberField(TEXT("components"), Report.Components);
            Result->SetNumberField(TEXT("internal_step_s"), Report.ResolvedStep_s);
            return Result;
        };
    }

    // ---- thermal_diurnal_spinup ----
    //
    // Cold-start every dynamic component at the from-hour air temperature, then march the
    // ODE to the target hour, carrying thermal-mass lag. JSON params:
    //   target_hour     REQUIRED number — hour to spin up to (wrapped to [0,24))
    //   from_hour       optional number — hour to cold-start from (default 0.0)
    //   internal_step_s optional number — integration step, seconds (default 300.0)
    //   max_steps       optional number — step cap (default 2000)
    // Returns { converged, iterations, components, final_max_delta_c, held }; converged=false means
    // the MaxSteps cap was hit before the target span OR a value was held at its last finite value at
    // the end of the march (held > 0: a non-finite input, named by an Error in the UE log). Empty
    // registry ⇒ RsErr_ThermalRegistryEmpty.
    // While an outside owner holds the time of day (ADR-0037) a target_hour more than a minute
    // off the owner's hour is REFUSED: -32602 with the subsystem's refusal text (it names the
    // owner and the hour the spin-up must end at); nothing is mutated.
    USensorApiSubsystem::FRpcHandler MakeThermalDiurnalSpinup(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
            if (!TWS) { return Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            // target_hour is required, and every number param is finite: the params check refuses a
            // non-finite number (ADR-0044) — a NaN would sail through WrapH and poison TimeOfDay_Hours
            // while reporting converged=true.
            // Each hour and the step are the floats DiurnalSpinup takes (ReadFloatParam: 1e39 is refused).
            float TargetHour     = 0.0f;   // required: always read
            float FromHour       = 0.0f;
            float InternalStep_s = 300.0f;
            int32 MaxSteps       = 2000;
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("target_hour"), TargetHour)) { return MoveTemp(*E); }
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("from_hour"), FromHour)) { return MoveTemp(*E); }
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("internal_step_s"), InternalStep_s)) { return MoveTemp(*E); }
            double Tmp = 0.0;
            if (Params->TryGetNumberField(TEXT("max_steps"), Tmp))
            {
                // An integer in [1, 20000]: the schema's minimum and maximum (below 1 used to be clamped up to 1,
                // testbed 2.1d B2; above, it ran up to INT_MAX steps). In range, so the cast is exact.
                // Ref: RS ADR-0044 decision 10 (the testbed's stages/scripts/measure_thermal_step_cost.py,
                // S09_Outdoor, 2026-10-23).
                MaxSteps = static_cast<int32>(Tmp);
            }

            const FThermalSolveReport Report = TWS->DiurnalSpinup(TargetHour, FromHour, InternalStep_s, MaxSteps);
            // The target_hour is what is wrong here, so -32602 is exact for this one.
            if (!Report.Refusal.IsEmpty())
            {
                return Fail(RsErr_InvalidParams, Report.Refusal, RsReason::ClockOwnedElsewhere, TEXT("target_hour"));
            }
            if (Report.Components == 0)
            {
                return Fail(RsErr_ThermalRegistryEmpty,
                    TEXT("thermal solve: no dynamic components or levels (none registered, or all skip-dynamics/directional) — nothing to solve"), RsReason::RegistryEmpty);
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetBoolField(TEXT("converged"), Report.bConverged);
            Result->SetNumberField(TEXT("iterations"), Report.Iterations);
            Result->SetNumberField(TEXT("components"), Report.Components);
            Result->SetNumberField(TEXT("final_max_delta_c"), Report.FinalMaxDelta_C);
            Result->SetNumberField(TEXT("held"), Report.Held);   // values held at their last finite value (the non-finite hold)
            return Result;
        };
    }

    // ---- pin_thermal_level ----
    //
    // Hold one level's temperature: the DECLARED end of the declared<->simulated
    // boundary (surface-state contract §5). Creates the level if absent — pinning
    // an engine before its first capture is legal. JSON params:
    //   scope     REQUIRED string — "class" | "type" | "actor_override" | "landscape"
    //   name      string  — REQUIRED for type / actor_override, ignored otherwise
    //   class_id  number  — REQUIRED for class (0-255), ignored otherwise
    //   actor     string  — class / type ONLY: the MEMBER level of that one actor
    //                       (ADR-0027 2b); omitted or empty addresses the pooled key
    //   temp_c    REQUIRED number — the held temperature, degC
    // Returns { pinned: true, existed } — 'existed' is the level's presence BEFORE
    // the pin, so a caller can tell find from add.
    USensorApiSubsystem::FRpcHandler MakePinThermalLevel(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
            if (!TWS) { return Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            FThermalLevelKey Key;
            FRsRpcError KeyError;
            if (!ParseThermalLevelKey(Params, Key, KeyError)) { return KeyError; }

            // temp_c is required and finite (the params check, ADR-0044): a NaN pin would propagate into
            // T_C and poison every frame that reads this key, with nothing on the way reporting it.
            // ...and finite as the float the level holds (ReadFloatParam: 1e39 would pin +inf).
            float TempC = 0.0f;   // required: always read
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("temp_c"), TempC)) { return MoveTemp(*E); }

            // REFUSE a pin that creates a level NOTHING CAN RENDER (H8d, widened by H8e, and
            // again by ADR-0027 2b). For an actor_override key that is an actor whose
            // temperature something else already owns -- H8b gave a thermal component the
            // rendered temperature and H8c gave a LOADED data texture its texels, so the
            // binding owns no level -- and there the level is DELETED again behind the
            // caller's back by the next rescan. For a member key it is an actor the bind path
            // binds at all, and there the level is not deleted but STRANDED: it stays in
            // get_levels, solved every tick, rendered by nothing. Pin time is the only place
            // that can say why, and what to do instead.
            //
            // BOTH key kinds that name an actor, not just actor_override (ADR-0027 2b) -- but
            // NOT by the same predicate, because the two keys die of different things.
            //   * actor_override: refused when something else OWNS THE TEMPERATURE (a
            //     component, a loaded data texture), and since 2026-09-20 also when the
            //     actor's tag FIXES it (below). A DYNAMIC tag-only actor owns its own level
            //     and is pinnable -- that is H8e, and it stays.
            //   * member (a class/type key carrying `Key.Actor`): refused when ANYTHING binds
            //     the actor, the RS_Thermal= tag included. `EnsureMemberMID` mints no member
            //     MID for a bound actor whatever binds it (`bActorBound` is "the walk found a
            //     per-actor MID for this actor"), so on a tag-only actor -- which passes the
            //     ownership test -- a member pin was accepted and then rendered NOWHERE.
            const bool bMemberKey = (Key.Scope != EThermalLevelScope::ActorOverride);
            const FName PinnedActorName = bMemberKey ? Key.Actor : Key.Name;
            if (!PinnedActorName.IsNone())
            {
                if (AActor* Target = RS::Thermal::FindActorByKeyName(World, PinnedActorName))
                {
                    // THE predicates the bind path applies, called on the actor, so a pin is
                    // refused exactly when the level it would create cannot be rendered, and
                    // accepted otherwise. A key naming no actor is NOT refused (pinning ahead
                    // of a spawn is legal, contract section 5), and neither is a tagless,
                    // componentless actor on either key: pinning ahead of the TAG is legal too.
                    //
                    // The tag prefixes are the CLASS DEFAULTS: this RPC has no sensor to ask,
                    // and nothing in RS renames Config.Thermal*TagPrefix. A project that
                    // did rename them would have this guard read the default spelling and
                    // accept a pin the bind path then takes away. On an actor_override key
                    // the Warning at the removal says the pin went with it; on a MEMBER key
                    // there is no removal and so no Warning -- it just never renders.
                    //
                    // ONE resolve for both key kinds -- it answers everything either test needs
                    // (the component, the loaded texture, whether a tag binds, and whether that
                    // tag FIXES the temperature) and it loads the texture once.
                    const UThermalSensor* SensorDefaults = GetDefault<UThermalSensor>();
                    UThermalObjectComponent* Owner = nullptr;
                    UTexture* OwningTex = nullptr;
                    bool bThermalTagBinds = false;
                    bool bTagFixesTemp    = false;
                    const bool bAnyBinding = UThermalSensor::ActorHasThermalBinding(
                        Target,
                        SensorDefaults->Config.ThermalTagPrefix,
                        SensorDefaults->Config.ThermalTexTagPrefix,
                        SensorDefaults->Config.ThermalTexPatternTagPrefix,
                        Owner, OwningTex, bThermalTagBinds, bTagFixesTemp);

                    // The ownership half, through the VALUE form over the objects just
                    // resolved -- the same predicate the bind path applies, not a second
                    // reading of the same tags.
                    const bool bTempOwnedElsewhere =
                        !UThermalSensor::ActorOverrideLevelOwnsTemperature(Owner, OwningTex);

                    // A FIXED tag-only binding (2026-09-20: the owner DELEGATED this open call to the
                    // session's recommendation rather than choosing the behaviour; this was the
                    // FIXME here). `bUsesTier1 = !bFixed && no component && no texture`, so a
                    // fixed binding renders `FixedTemperature_C` and the ONLY reader of an
                    // ActorOverride level -- PushPerActorEnvironmentToMIDs' `if
                    // (Binding.bUsesTier1)` branch -- is never taken for it. The level is still
                    // REGISTERED (the bind path's `bOwnsLevel` is true: no component, no
                    // texture) and still solved, so the pin was accepted, get_levels reported
                    // the pinned number, and the image kept showing the tag's. Nothing anywhere
                    // flagged the disagreement. A DYNAMIC tag-only actor stays pinnable: there
                    // `bUsesTier1` IS true and the level is exactly what the MID reads (H8e).
                    //
                    // DEBT(correctness): this catches only a tag that fixes the temperature
                    // ITSELF. A PALETTE-fixed class with a dynamic tag still slips through and
                    // is still stranded: `RS_Seg=Person` stamps the Skin preset (fixed 37) into
                    // `Resolved`, the bind path takes `bFixed = Resolved.bFixedTemperature`
                    // (ThermalSensor.cpp, the CreateThermalMID scalars) so `bUsesTier1` is
                    // false, while `RS_Thermal=offset=15` sets no temperature and reads DYNAMIC
                    // here -- the pin is accepted, get_levels says 90 and the image shows 37.
                    // The same hole the other way round: pin a tagless actor (legal, H8e), THEN
                    // add a fixed tag -- nothing re-examines the pin, and it strands.
                    // It cannot be closed HERE: resolving a palette class needs a sensor's
                    // PaletteAsset / MaterialLibrary and this RPC has no sensor (the tag
                    // prefixes above are already read from the class defaults for the same
                    // reason). The proper version is one of:
                    //   * resolve the actor's binding through a sensor -- pick the material-mode
                    //     UThermalSensor in the world and ask IT whether this actor's binding
                    //     would be fixed, which is the same object the bind path uses; or
                    //   * have the BIND PATH report it: at rescan, a binding that is fixed while
                    //     its ActorOverride level is PINNED is a declared temperature nothing
                    //     renders -- one Warning naming both numbers would close every route in,
                    //     including the pin-then-tag order this guard can never see.
                    // The second is the more complete fence and the cheaper one; it belongs with
                    // the bind path's other ownership rules (H8e), not with this guard.
                    const bool bFixedTagStrands = bThermalTagBinds && bTagFixesTemp
                                                  && !Owner && !OwningTex;

                    const bool bRefuse = bMemberKey
                        ? bAnyBinding
                        : (bTempOwnedElsewhere || bFixedTagStrands);
                    if (bRefuse)
                    {
                        // TEXTURE FIRST, and only then the component (H9). The two are not
                        // exclusive -- an actor can carry both -- and the BIND PATH gives the
                        // texture precedence: ApplyMaterialModeBindingToActor looks a component
                        // up only inside `if (!ThermalDataTex)`, so on such an actor the texels
                        // own T and the component supplies eps/alpha only. Naming the component
                        // here sent the caller to set_actor_tags with an RS_ThermalSource= that
                        // the texture would keep overriding -- a remedy that cannot work.
                        //
                        // THE THIRD CASE: neither a texture nor a component, just an
                        // RS_Thermal= tag. On a MEMBER key any tag reaches here (it binds the
                        // actor, so no member MID is minted for it); on an actor_override key
                        // only a FIXED one does. Either way WHERE that actor's temperature
                        // lives depends on what the tag says, and the remedy has to follow:
                        //   * FIXED (`temp=` / `fixed=` / the legacy bare number): the binding
                        //     renders FixedTemperature_C and reads NO level (bUsesTier1 is
                        //     false). Sending the caller to the actor_override pin would be a
                        //     remedy that CANNOT work -- the pin is accepted, get_levels reports
                        //     it, and the image keeps showing the tag's number. The tag is the
                        //     only place that temperature can be changed.
                        //   * DYNAMIC (anything else -- an eps/alpha/micro-var-only patch):
                        //     bUsesTier1 is true and the binding reads this actor's
                        //     actor_override LEVEL, which is exactly where to pin.
                        const bool bTagOnly = (!OwningTex && !Owner && bThermalTagBinds);
                        const FString What = OwningTex
                            ? FString::Printf(
                                TEXT("is bound to the thermal data texture '%s'"), *OwningTex->GetName())
                            : Owner
                            ? FString::Printf(
                                TEXT("carries a UThermalObjectComponent ('%s')"), *Owner->GetName())
                            : FString::Printf(
                                TEXT("carries an '%s' tag (%s)"),
                                *SensorDefaults->Config.ThermalTagPrefix,
                                bTagFixesTemp ? TEXT("which FIXES its temperature")
                                              : TEXT("which leaves its temperature dynamic"));
                        // When BOTH own something, the remedy has to name the whole path to a
                        // pinnable state (H9b): dropping the texture tag does not free the level,
                        // it hands T to the component -- which refuses this pin for the other
                        // reason. Stopping at "remove the texture tag" sends the caller round the
                        // loop once more to be refused again, by a different clause.
                        //
                        // The same completeness rule where the tag is a THIRD thing waiting
                        // behind the component / texture the remedy just named (H9b's argument):
                        // following that remedy would free the ownership and then land on the tag
                        // clause above, refused again for a different reason. Which tags count
                        // differs by key: a member pin is refused by ANY tag, an actor_override
                        // pin only by one that FIXES the temperature.
                        const FString TagStillBinds =
                            (bThermalTagBinds && (bMemberKey || bTagFixesTemp))
                            ? FString::Printf(
                                TEXT(" Note that its '%s' tag ALSO stands in the way, so removing "
                                     "the texture or component alone would leave this pin refused."),
                                *SensorDefaults->Config.ThermalTagPrefix)
                            : FString();
                        const FString Remedy = bTagOnly
                            ? (bTagFixesTemp
                                ? FString::Printf(
                                    // The configured prefix CARRIES its separator ("RS_Thermal="),
                                    // so the tag is <prefix>temp=<x> and not <prefix>=temp=<x>.
                                    // "drop the temp= field" is NOT a universal instruction: the
                                    // grammar fixes the temperature in three spellings -- a
                                    // temp=/fixed= key, a leading BARE NUMBER ('RS_Thermal=50',
                                    // which S07 authors), and a fixed PRESET name
                                    // ('RS_Thermal=Skin'), which stamps its own fixed
                                    // temperature. Only the first has a field to drop, so the
                                    // remedy names the OUTCOME (a tag that sets no temperature)
                                    // instead of an edit that fits one spelling of three.
                                    TEXT("The TAG holds this actor's temperature: a fixed binding "
                                         "renders it directly and reads no level at all, so no pin "
                                         "of any scope can move it. Either set the number there -- "
                                         "set_actor_tags with '%stemp=%.2f' -- or re-author the "
                                         "tag so it sets no temperature at all (no temp=/fixed= "
                                         "key, no leading bare number, no fixed preset name; an "
                                         "eps=/alpha=/offset= patch is fine), which makes the "
                                         "binding dynamic and its actor_override level pinnable."),
                                    *SensorDefaults->Config.ThermalTagPrefix, TempC)
                                : FString::Printf(
                                    TEXT("Nothing else owns this actor's temperature -- its BINDING "
                                         "does, and because the tag leaves the temperature dynamic "
                                         "that binding reads this actor's actor_override LEVEL. Pin "
                                         "that instead: pin_thermal_level with scope "
                                         "'actor_override' and name '%s'."),
                                    *PinnedActorName.ToString()))
                            : OwningTex
                            ? (Owner
                                ? FString::Printf(
                                    TEXT("The texels carry T per pixel. Removing the texture tag "
                                         "does NOT free the level: the actor's component '%s' "
                                         "would take the temperature and this pin would be "
                                         "refused again. To declare a level here, remove the "
                                         "texture tag AND the component; to hold %.2f now, set "
                                         "the component instead -- set_actor_tags with "
                                         "'RS_ThermalSource=%.2f' (held) or "
                                         "'RS_ThermalDynamic=%.2f' (relaxes from there).%s"),
                                    *Owner->GetName(), TempC, TempC, TempC, *TagStillBinds)
                                : FString::Printf(
                                    TEXT("The texels carry T per pixel; remove the texture tag "
                                         "(or re-author the texture) to declare a level here.%s"),
                                    *TagStillBinds))
                            // COMPONENT case, and the tag's precedence inside it (H8b's
                            // TagSet.bFixedTemperature branch): an explicit `temp=`/`fixed=` on
                            // the actor BEATS the component's evolving bulk, so on such an actor
                            // the component is not what renders and "set the component instead"
                            // would be a remedy the tag overrides -- the same mistake naming the
                            // component ahead of a texture used to be. Name the tag first there.
                            : (bThermalTagBinds && bTagFixesTemp)
                            ? FString::Printf(
                                TEXT("Its '%s' tag FIXES the temperature, and an explicit tag "
                                     "temperature beats the component's bulk -- so the tag, not "
                                     "the component '%s', is what renders, and setting the "
                                     "component would change nothing. Set the number in the tag "
                                     "(set_actor_tags with '%stemp=%.2f'); to hand the "
                                     "temperature back to the component, re-author the tag so it "
                                     "sets none."),
                                *SensorDefaults->Config.ThermalTagPrefix, *Owner->GetName(),
                                *SensorDefaults->Config.ThermalTagPrefix, TempC)
                            : FString::Printf(
                                TEXT("Set the component instead: set_actor_tags with "
                                     "'RS_ThermalSource=%.2f' (held) or 'RS_ThermalDynamic=%.2f' "
                                     "(relaxes from there).%s"), TempC, TempC, *TagStillBinds);
                        // The key SPELLING, the REASON and the FATE all differ, and each half has
                        // to be true of the key the caller typed.
                        //
                        // STRANDED vs DELETED, and only ONE of the three cases is a deletion.
                        // A member key on a bound actor: nothing mints a member MID for it, so
                        // there is no MemberMIDs entry for any sweep to walk (and a pinned level
                        // is never swept anyway). A fixed tag-only actor_override key: the bind
                        // path REGISTERS that level (bOwnsLevel is true) and keeps registering it
                        // on every rescan -- it is never removed, it is simply never read. Both
                        // sit in get_levels being solved for ever, shown by nothing, which is
                        // worse than a deletion and not better: a deletion is at least visible in
                        // the level list. Only the component/texture case is actually removed.
                        const FString Which = bMemberKey
                            ? FString::Printf(
                                TEXT("%s MEMBER level (actor '%s')"),
                                ThermalLevelScopeToString(Key.Scope), *Key.Actor.ToString())
                            : FString::Printf(
                                TEXT("actor_override level '%s'"), *Key.Name.ToString());
                        // A fixed TAG outranks a component but NOT a loaded texture (the texels
                        // carry T per pixel), so "the tag is what renders" is true only off the
                        // texture path -- with a texture the honest clause is still ownership.
                        const bool bTagRendersIt = bThermalTagBinds && bTagFixesTemp && !OwningTex;
                        const TCHAR* Why = bMemberKey
                            ? TEXT("which BINDS it to a per-actor MID")
                            : bTagRendersIt
                            ? TEXT("whose FIXED tag temperature is what renders -- it is written "
                                   "straight into the MID and reads no level")
                            : TEXT("which OWNS its rendered temperature");
                        const TCHAR* Fate = bMemberKey
                            ? TEXT("no capture walk would ever mint a member MID to render it, so "
                                   "it would sit in get_levels being solved for ever, shown by "
                                   "nothing")
                            : bFixedTagStrands
                            ? TEXT("nothing would ever read it -- it would sit in get_levels being "
                                   "solved for ever while the image kept showing the tag's number")
                            : TEXT("the next rescan would remove it");
                        return Fail(RsErr_ThermalLevelOwnedElsewhere,
                            FString::Printf(
                                TEXT("%s: actor '%s' %s, %s -- a level on this key would render "
                                     "nowhere and %s. %s"),
                                *Which, *Target->GetName(), *What, Why, Fate, *Remedy), RsReason::LevelOwnedElsewhere, bMemberKey ? TEXT("actor") : TEXT("name"));
                    }
                }
            }

            const bool bExisted = TWS->GetLevel(Key) != nullptr;
            // PinLevel refuses only a non-finite pin, and ReadFloatParam above has refused that (-32602).
            TWS->PinLevel(Key, TempC);

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetBoolField(TEXT("pinned"), true);
            Result->SetBoolField(TEXT("existed"), bExisted);
            return Result;
        };
    }

    // ---- release_thermal_level ----
    //
    // Hand one level back to the simulation: it relaxes from its pinned value on
    // the thermal clock (contract §5). Same key params as pin_thermal_level, minus
    // temp_c. Returns { released } — false means the key had no level, which is a
    // NO-OP by design, not an error: releasing what was never pinned leaves the
    // world exactly as it was.
    USensorApiSubsystem::FRpcHandler MakeReleaseThermalLevel(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
            if (!TWS) { return Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            FThermalLevelKey Key;
            FRsRpcError KeyError;
            if (!ParseThermalLevelKey(Params, Key, KeyError)) { return KeyError; }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetBoolField(TEXT("released"), TWS->ReleaseLevel(Key));
            return Result;
        };
    }

    // ---- get_thermal_levels ----
    //
    // Pure inspection of the level registry (contract §5) — no params, computes
    // nothing. The whole registry is returned; it is small by construction
    // (O(types + classes + overrides + 1)).
    USensorApiSubsystem::FRpcHandler MakeGetThermalLevels(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& /*Params*/)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
            if (!TWS) { return Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            TArray<TPair<FThermalLevelKey, FThermalLevel>> Snapshot;
            TWS->GetAllLevels(Snapshot);

            TArray<TSharedPtr<FJsonValue>> Out;
            Out.Reserve(Snapshot.Num());
            for (const TPair<FThermalLevelKey, FThermalLevel>& Pair : Snapshot)
            {
                TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
                Entry->SetStringField(TEXT("scope"), ThermalLevelScopeToString(Pair.Key.Scope));
                Entry->SetStringField(TEXT("name"),
                    Pair.Key.Name.IsNone() ? FString() : Pair.Key.Name.ToString());
                Entry->SetNumberField(TEXT("class_id"), Pair.Key.ClassId);
                // ADR-0027 2b: non-empty on a class/type MEMBER level — the ONE actor whose
                // surface that level is, by ADR-0024's addressable name. Empty on every pooled
                // key and on every other scope.
                Entry->SetStringField(TEXT("actor"),
                    Pair.Key.Actor.IsNone() ? FString() : Pair.Key.Actor.ToString());
                Entry->SetNumberField(TEXT("t_c"), Pair.Value.T_C);
                // ADR-0028: the force-restore deep temperature beneath this level — its own
                // running daily mean, and the second half of its state. A level whose
                // material authors no ground inertia still reports it (it is maintained for
                // every level); `get_thermal_inputs` is where `ground_h_w_per_m2k` says
                // whether anything CONSUMES it.
                Entry->SetNumberField(TEXT("t_deep_c"), Pair.Value.T_deep_C);
                Entry->SetBoolField(TEXT("pinned"), Pair.Value.bPinned);
                Entry->SetNumberField(TEXT("pinned_t_c"), Pair.Value.PinnedT_C);
                Entry->SetNumberField(TEXT("last_thermal_seconds"), Pair.Value.LastThermalSeconds);
                Out.Add(MakeShared<FJsonValueObject>(Entry));
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetArrayField(TEXT("levels"), Out);
            return Result;
        };
    }

    // ---- get_thermal_inputs ----
    //
    // What the SOLVER resolved, not what was authored. Pure inspection: resolves at
    // the CURRENT clock and environment through the SAME
    // UThermalWorldSubsystem::Resolve{Component,Level}Inputs the solve calls, and
    // changes nothing. The design is in rs_client's ThermalOps.get_inputs docstring.
    //
    // JSON params (all optional; none = the whole world):
    //   actor  string — an actor FName or its RS_Name value. WITHOUT `scope` it selects
    //                   that actor's thermal components; `levels` then comes back empty.
    //   scope / name / class_id / actor — a level key (as pin_thermal_level spells it).
    //                   Selects that one level; `components` comes back empty. `actor`
    //                   here completes a class/type MEMBER key (ADR-0027 2b).
    // `actor` with a scope that cannot carry one (actor_override, landscape) is REFUSED
    // rather than silently ranked: the caller meant one thing. So is every half-typed
    // selector — an empty `actor`, a `name`/`class_id` without its `scope`, a non-string
    // `scope` — because each would otherwise answer with the whole world (see the
    // param-discipline block below).
    USensorApiSubsystem::FRpcHandler MakeSetThermalUse(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            const FString ActorId = Params->GetStringField(TEXT("actor"));   // required, not empty: the params check
            AActor* Actor = FindActorByEitherName(World, ActorId);
            UThermalUseComponent* Use = Actor ? Actor->FindComponentByClass<UThermalUseComponent>() : nullptr;
            if (!Use || Use->bMadeForPrints)
            {
                return Fail(RsErr_ActorNotFound, Actor
                    ? FString::Printf(TEXT("'%s' carries no heat from use; give it an RS_ThermalUse= tag (set_actor_tags). A labelled car has it without one only once it was seen to drive"), *ActorId)
                    : FString::Printf(TEXT("no actor with FName or RS_Name '%s'"), *ActorId), RsReason::ActorNotFound, TEXT("actor"));
            }

            // Everything is read and judged before anything is changed. The params check refused a number below 0.
            bool bEngine = Use->bEngineOn;
            const bool bHasEngine = Params->TryGetBoolField(TEXT("engine"), bEngine);
            const TSharedPtr<FJsonValue> SpeedValue = Params->TryGetField(TEXT("speed_kmh"));
            float Speed = SpeedValue.IsValid() ? -1.0f : Use->SpeedOverride_kmh;   // null: the measured speed again
            if (SpeedValue.IsValid() && !SpeedValue->IsNull())
            {
                if (const TOptional<FRsRpcError> Bad = ReadFloatParam(Params, TEXT("speed_kmh"), Speed)) { return *Bad; }
            }
            float Rise = Use->RiseScale;
            if (const TOptional<FRsRpcError> Bad = ReadFloatParam(Params, TEXT("rise"), Rise)) { return *Bad; }
            float Parked = -1.0f;
            if (const TOptional<FRsRpcError> Bad = ReadFloatParam(Params, TEXT("parked_minutes"), Parked)) { return *Bad; }
            if (Parked >= 0.0f && ((bHasEngine && bEngine) || (SpeedValue.IsValid() && Speed > 0.0f)))
            {
                return Fail(RsErr_InvalidParams, TEXT("a parked car has its engine off and stands still: pass 'parked_minutes' ")
                    TEXT("with neither engine true nor a speed"), RsReason::ParamCombination, TEXT("parked_minutes"));
            }

            if (bHasEngine || SpeedValue.IsValid() || Params->HasField(TEXT("rise"))) { Use->SetUse(bEngine, Speed, Rise); }
            if (Parked >= 0.0f) { Use->SetParkedSince(Parked); }

            TSharedPtr<FJsonObject> Reply = MakeShared<FJsonObject>();
            Reply->SetStringField(TEXT("actor"), Actor->GetName());
            Reply->SetBoolField(TEXT("engine"), Use->bEngineOn);
            Reply->SetNumberField(TEXT("speed_kmh"), Use->GetSpeed_kmh());
            Reply->SetBoolField(TEXT("speed_measured"), Use->SpeedOverride_kmh < 0.0f);
            Reply->SetNumberField(TEXT("rise"), Use->RiseScale);
            TArray<TSharedPtr<FJsonValue>> Spots;
            for (const FThermalUseReading& Reading : Use->GetSpotRises())
            {
                TSharedPtr<FJsonObject> Spot = MakeShared<FJsonObject>();
                Spot->SetStringField(TEXT("name"), RS::Thermal::Use::WrittenName(Reading.Name));
                Spot->SetNumberField(TEXT("rise_c"), Reading.Rise_C);
                Spots.Add(MakeShared<FJsonValueObject>(Spot));
            }
            Reply->SetArrayField(TEXT("spots"), Spots);
            return Reply;
        };
    }

    USensorApiSubsystem::FRpcHandler MakeAddThermalPrint(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError NoThermal;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, NoThermal);
            if (!TWS) { return NoThermal; }
            const FString ActorId = Params->GetStringField(TEXT("actor"));   // required, not empty: the params check
            AActor* Actor = FindActorByEitherName(TWS->GetWorld(), ActorId);
            if (!Actor)
            {
                return Fail(RsErr_ActorNotFound, FString::Printf(TEXT("no actor with FName or RS_Name '%s'"), *ActorId), RsReason::ActorNotFound, TEXT("actor"));
            }

            // The words of an enum are the schema's, in any case; the params check refused any other.
            FThermalPrint Print;
            FString Word;
            auto Is = [&Word](const TCHAR* Which) { return Word.Equals(Which, ESearchCase::IgnoreCase); };
            if (Params->TryGetStringField(TEXT("shape"), Word))
            {
                Print.Shape = Is(TEXT("ball")) ? EThermalPrintShape::Ball : Is(TEXT("cylinder")) ? EThermalPrintShape::Cylinder
                    : Is(TEXT("picture")) ? EThermalPrintShape::Picture : Is(TEXT("strip")) ? EThermalPrintShape::Strip : EThermalPrintShape::Box;
            }
            if (Params->TryGetStringField(TEXT("picture_lay"), Word))
            {
                Print.PictureLay = Is(TEXT("wrapped")) ? EThermalPictureLay::Wrapped : Is(TEXT("by_texture")) ? EThermalPictureLay::ByTexture : EThermalPictureLay::Flat;
            }
            if (Params->TryGetStringField(TEXT("toucher"), Word)) { Print.Toucher = Is(TEXT("can")) ? EThermalToucher::Can : EThermalToucher::Skin; }
            if (Params->TryGetStringField(TEXT("on"), Word)) { Print.On = FName(*Word); }
            if (Params->TryGetStringField(TEXT("material"), Word)) { Print.Material = FName(*Word); }
            if (Print.Shape == EThermalPrintShape::Strip && !Params->HasField(TEXT("to")))
            {
                return Fail(RsErr_InvalidParams, TEXT("a strip needs 'to', its newer end"), RsReason::ParamMissing, TEXT("to"));
            }
            Print.Position = ReadVec3(Params, TEXT("position"), Print.Position);
            Print.Normal = ReadVec3(Params, TEXT("normal"), Print.Normal);
            Print.HalfSize_cm = ReadVec3(Params, TEXT("half_size_cm"), Print.HalfSize_cm);
            Print.To = ReadVec3(Params, TEXT("to"), Print.To);
            for (const TPair<const TCHAR*, FVector2D*>& Corner : { TPair<const TCHAR*, FVector2D*>(TEXT("layout_from"), &Print.LayoutFrom), { TEXT("layout_to"), &Print.LayoutTo } })
            {
                const TArray<TSharedPtr<FJsonValue>>* Two = nullptr;
                if (Params->TryGetArrayField(Corner.Key, Two)) { *Corner.Value = FVector2D((*Two)[0]->AsNumber(), (*Two)[1]->AsNumber()); }
            }
            for (const TPair<const TCHAR*, float*>& Number : { TPair<const TCHAR*, float*>(TEXT("turn_deg"), &Print.Turn_deg), { TEXT("between_s"), &Print.Between_s },
                     { TEXT("soft_edge"), &Print.SoftEdge }, { TEXT("touch_c"), &Print.Touch_C }, { TEXT("touched_s"), &Print.Touched_s }, { TEXT("ago_s"), &Print.Ago_s },
                     { TEXT("first_share"), &Print.FirstShare }, { TEXT("half_left_s"), &Print.HalfLeft_s } })
            {
                if (const TOptional<FRsRpcError> Bad = ReadFloatParam(Params, Number.Key, *Number.Value)) { return *Bad; }
            }
            if (Params->TryGetStringField(TEXT("picture"), Word))
            {
                Print.Picture = LoadObject<UTexture>(nullptr, *Word, nullptr, LOAD_NoWarn | LOAD_Quiet);
                if (!Print.Picture)
                {
                    return Fail(RsErr_InvalidParams, FString::Printf(TEXT("there is no texture '%s' (a packaged game has only those that were cooked)"), *Word),
                        RsReason::ParamInvalid, TEXT("picture"));
                }
            }

            FThermalPrintResult Result;
            FString Why;
            if (!TWS->AddThermalPrint(Actor, Print, Result, Why))
            {
                static const TMap<FName, const TCHAR*> ParamOf = {
                    { TEXT("On"), TEXT("on") }, { TEXT("Position"), TEXT("position") }, { TEXT("Normal"), TEXT("normal") }, { TEXT("To"), TEXT("to") },
                    { TEXT("HalfSize_cm"), TEXT("half_size_cm") }, { TEXT("Turn_deg"), TEXT("turn_deg") }, { TEXT("Between_s"), TEXT("between_s") },
                    { TEXT("SoftEdge"), TEXT("soft_edge") }, { TEXT("Touch_C"), TEXT("touch_c") }, { TEXT("Touched_s"), TEXT("touched_s") },
                    { TEXT("Ago_s"), TEXT("ago_s") }, { TEXT("FirstShare"), TEXT("first_share") }, { TEXT("HalfLeft_s"), TEXT("half_left_s") },
                    { TEXT("Picture"), TEXT("picture") }, { TEXT("LayoutFrom"), TEXT("layout_from") }, { TEXT("LayoutTo"), TEXT("layout_to") },
                    { TEXT("Material"), TEXT("material") } };
                const TCHAR* const* const Param = ParamOf.Find(Result.Refused);
                return Fail(RsErr_InvalidParams, Why, RsReason::ParamInvalid, Param ? *Param : TEXT("actor"));
            }
            TSharedPtr<FJsonObject> Reply = MakeShared<FJsonObject>();
            Reply->SetNumberField(TEXT("id"), Result.Id);
            Reply->SetStringField(TEXT("actor"), Actor->GetName());
            Reply->SetStringField(TEXT("component"), Result.Component.ToString());
            Reply->SetStringField(TEXT("material"), Result.Material);
            Reply->SetStringField(TEXT("material_from"), Result.MaterialFrom);
            Reply->SetNumberField(TEXT("first_share"), Result.FirstShare);
            Reply->SetNumberField(TEXT("half_left_s"), Result.HalfLeft_s);
            Reply->SetBoolField(TEXT("kept"), Result.bKept);
            if (!Result.bKept) { Reply->SetStringField(TEXT("why_not_kept"), Result.WhyNotKept); }
            return Reply;
        };
    }

    USensorApiSubsystem::FRpcHandler MakeClearThermalPrints(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError NoThermal;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, NoThermal);
            if (!TWS) { return NoThermal; }
            FString ActorId;
            AActor* Actor = nullptr;
            if (Params->TryGetStringField(TEXT("actor"), ActorId))
            {
                Actor = FindActorByEitherName(TWS->GetWorld(), ActorId);
                if (!Actor)
                {
                    return Fail(RsErr_ActorNotFound, FString::Printf(TEXT("no actor with FName or RS_Name '%s'"), *ActorId), RsReason::ActorNotFound, TEXT("actor"));
                }
            }
            int32 Id = 0;   // all; never what an 'id' that cannot be read turns into
            if (Params->HasField(TEXT("id")) && (!Params->TryGetNumberField(TEXT("id"), Id) || Id < 1))
            {
                return Fail(RsErr_InvalidParams, TEXT("'id' is no print's number"), RsReason::ParamInvalid, TEXT("id"));
            }
            TSharedPtr<FJsonObject> Reply = MakeShared<FJsonObject>();
            Reply->SetNumberField(TEXT("removed"), TWS->ClearThermalPrints(Actor, Id));
            return Reply;
        };
    }

    USensorApiSubsystem::FRpcHandler MakeGetThermalInputs(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            UThermalWorldSubsystem* TWS = World->GetSubsystem<UThermalWorldSubsystem>();
            if (!TWS) { return Fail(RsErr_InternalError, TEXT("UThermalWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }

            // ---- Param discipline ----
            // Every one of these used to widen SILENTLY to "the whole world", which
            // is the one answer a caller who typed a selector did not ask for: an
            // `actor: ""` read as no filter, a `name`/`class_id` without its `scope`
            // addressed nothing, and a non-string `scope` stringified into a scope
            // name that does not exist. Each is refused BY NAME.
            // `bHasActor` is read twice below: without `scope` it is the COMPONENT selector,
            // with a class/type `scope` it is the member half of a level key (ADR-0027 2b).
            FString ActorId;
            bool bHasActor = false;
            bool bHasScope = false;
            // A present scope is a string of the schema's enum (the params check; a non-string
            // scope used to be stringified into a scope name that does not exist).
            bHasScope = Params->HasField(TEXT("scope"));
            // A non-empty string when present: the params check (type string, minLength 1) refused
            // anything else before this ran — every call reaches a handler only through it
            // (USensorApiSubsystem::ResolveCall). `actor: ""` used to read as no filter.
            bHasActor = Params->TryGetStringField(TEXT("actor"), ActorId);
            if (!bHasScope && (Params->HasField(TEXT("name")) || Params->HasField(TEXT("class_id"))))
            {
                return Fail(RsErr_InvalidParams,
                    TEXT("'name' and 'class_id' only COMPLETE a level key: pass 'scope' with "
                         "them, or pass none of the three"), RsReason::ParamCombination, Params->HasField(TEXT("name")) ? TEXT("name") : TEXT("class_id"));
            }
            // 'actor' WITH 'scope' is not a conflict since ADR-0027 2b: it completes a class/type
            // MEMBER key, exactly as pin_thermal_level spells it, and selects that ONE level.
            // Without 'scope' it still means "this actor's components". The two readings are told
            // apart by 'scope' alone, so nothing here has to rank them.
            const bool bMemberSelector = bHasActor && bHasScope;
            if (bHasActor && bHasScope)
            {
                EThermalLevelScope PeekScope = EThermalLevelScope::Type;
                ParseThermalLevelScope(Params->GetStringField(TEXT("scope")), PeekScope);
                if (PeekScope != EThermalLevelScope::Class && PeekScope != EThermalLevelScope::Type)
                {
                    return Fail(RsErr_InvalidParams,
                        TEXT("'actor' with 'scope' selects a class/type MEMBER level (ADR-0027 2b) "
                             "— for any other scope the two select different things ('actor' = "
                             "components, 'scope' = one level key); pass at most one"), RsReason::ParamCombination, TEXT("actor"));
                }
            }

            TArray<TSharedPtr<FJsonValue>> CompOut;
            TArray<TSharedPtr<FJsonValue>> LevelOut;

            // ---- components ----
            if (!bHasScope)
            {
                const AActor* Wanted = nullptr;
                if (bHasActor)
                {
                    Wanted = FindActorByEitherName(World, ActorId);
                    if (!Wanted)
                    {
                        return Fail(RsErr_ActorNotFound,
                            FString::Printf(TEXT("no actor with FName or RS_Name '%s'"), *ActorId), RsReason::ActorNotFound, TEXT("actor"));
                    }
                }

                for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : TWS->GetRegistry())
                {
                    const UThermalObjectComponent* Comp = Weak.Get();
                    if (!Comp) { continue; }
                    const AActor* Owner = Comp->GetOwner();
                    if (Wanted && Owner != Wanted) { continue; }

                    TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
                    TSharedPtr<FJsonObject> Key = MakeShared<FJsonObject>();
                    FString RsName;
                    Key->SetStringField(TEXT("actor"), Owner ? Owner->GetName() : FString());
                    Key->SetStringField(TEXT("rs_name"),
                        (Owner && FSensorExportUtils::GetRsActorName(Owner, RsName)) ? RsName : FString());
                    Key->SetStringField(TEXT("component"), Comp->GetName());
                    Entry->SetObjectField(TEXT("key"), Key);
                    RS::ThermalInputs::FillComponentEntry(*TWS, *Comp, *Entry);
                    CompOut.Add(MakeShared<FJsonValueObject>(Entry));
                }
            }

            // ---- levels ----
            if (!bHasActor || bMemberSelector)
            {
                TArray<TPair<FThermalLevelKey, FThermalLevel>> Snapshot;
                TWS->GetAllLevels(Snapshot);

                FThermalLevelKey Wanted;
                FRsRpcError KeyError;
                if (bHasScope && !ParseThermalLevelKey(Params, Wanted, KeyError)) { return KeyError; }

                for (const TPair<FThermalLevelKey, FThermalLevel>& Pair : Snapshot)
                {
                    // A key with no level yields an EMPTY levels array, not an error: the
                    // registry is created lazily, so "not there yet" is a real state.
                    if (bHasScope && !(Pair.Key == Wanted)) { continue; }

                    TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
                    TSharedPtr<FJsonObject> Key = MakeShared<FJsonObject>();
                    Key->SetStringField(TEXT("scope"), ThermalLevelScopeToString(Pair.Key.Scope));
                    Key->SetStringField(TEXT("name"),
                        Pair.Key.Name.IsNone() ? FString() : Pair.Key.Name.ToString());
                    Key->SetNumberField(TEXT("class_id"), Pair.Key.ClassId);
                    // ADR-0027 2b — the member actor, empty on a pooled key (see get_levels).
                    Key->SetStringField(TEXT("actor"),
                        Pair.Key.Actor.IsNone() ? FString() : Pair.Key.Actor.ToString());
                    Entry->SetObjectField(TEXT("key"), Key);
                    RS::ThermalInputs::FillLevelEntry(*TWS, Pair.Key, Pair.Value, *Entry);
                    LevelOut.Add(MakeShared<FJsonValueObject>(Entry));
                }
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("thermal_seconds"), TWS->GetThermalSeconds());
            Result->SetNumberField(TEXT("time_of_day_h"),   TWS->GetTimeOfDayHours());
            // Who owns that hour (ADR-0037): an outside owner's name, or "RS" — so a reader of
            // this reply can tell a clock RS would let it move from one it would refuse.
            const IThermalTimeSource* TimeOwner = TWS->GetTimeSource();
            Result->SetStringField(TEXT("time_owner"), TimeOwner ? TimeOwner->GetSourceName() : FString(TEXT("RS")));
            // What physics advances by UNDER an outside owner — written always, even
            // while RS owns the clock (where it has no effect), so the reply's shape never varies.
            Result->SetStringField(TEXT("owner_physics_clock"),
                FString(UThermalWorldSubsystem::OwnerPhysicsClockName(TWS->GetOwnerPhysicsClock())));
            Result->SetArrayField(TEXT("components"), CompOut);
            Result->SetArrayField(TEXT("levels"),     LevelOut);
            return Result;
        };
    }

    // ---- thermal_cold_start_levels ----
    // `rs.Thermal.ColdStartLevels` (UThermalWorldSubsystem::ColdStartLevels): every RELEASED thermal level
    // re-seeds at its current T_eq; pinned levels keep their pin and are not counted.
    // Test: RealisticSensors.Api.ColdStartLevels.
    USensorApiSubsystem::FRpcHandler MakeThermalColdStartLevels(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("levels_reseeded"), TWS->ColdStartLevels());
            return Result;
        };
    }

    // ---- get_thermal_left_out ----
    // What each material-mode thermal sensor of the world left out of its thermal picture at its last resolve, with the
    // material that decided it and why (UThermalSensor::BranchLeftOutJson).
    // Test: RealisticSensors.Thermal.BranchMode.LeftOutList.
    USensorApiSubsystem::FRpcHandler MakeGetThermalLeftOut(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            const UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            return TSharedPtr<FJsonObject>(UThermalSensor::BranchLeftOutJson(*World));
        };
    }
}
