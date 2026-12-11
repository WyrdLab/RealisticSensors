// WorldHandlers.cpp
//
// The world's time and settings: exec_console_command, open_map, get_time_of_day, set_time_of_day,
// set_time_multiplier, set_source_enabled, attach_sun_driver, get_sun_driver_report,
// clear_stage_authoring, get_cvar, set_cvar, describe and get_world_status.
// RsApiHandlers::RegisterAll (Api/SensorApiHandlers.cpp) registers them.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends

#include "Control/ThermalWorldSubsystem.h"   // UThermalWorldSubsystem — the clock, source-enable and stage-authoring methods
#include "Control/ThermalCommands.h"   // the clock writes and the sun-driver attach/report, shared with their console commands
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"   // get_cvar / set_cvar
#include "Misc/StringOutputDevice.h"

namespace RsApiHandlers
{
namespace
{
    // ============================================================================
    // Typed methods for what the runner and the stage tests did through exec_console_command
    // (testbed 2.1d D3/C2, T4a). Each calls the C++ its console command calls — RsThermalCommands
    // (Control/ThermalCommands.h), or the one UThermalWorldSubsystem call the command makes — and
    // writes the outcome as reply members a client reads, not as a log line it has to parse.
    // ============================================================================

    /** The -32010 refusal of a clock write while an outside owner holds the time of day (ADR-0037): the
     *  params were well formed and the world refuses, as advance_thermal_seconds answers it. Nothing moved.
     *  It replaces the console's `REFUSED:` output marker for a typed caller.
     *  @param Refusal  RefuseClockWriteIfOwned's text; it names the owner. */
    FRsRpcError FailClockOwned(const FString& Refusal)
    {
        return Fail(RsErr_ThermalClockOwnedElsewhere, Refusal, RsReason::ClockOwnedElsewhere);
    }

    /** get_time_of_day's members, which set_time_of_day and set_time_multiplier answer with too: the clock
     *  as it stands after the call. */
    TSharedPtr<FJsonObject> ClockToJson(const UThermalWorldSubsystem& TWS)
    {
        TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
        Result->SetNumberField(TEXT("time_of_day_hours"), TWS.GetTimeOfDayHours());
        Result->SetNumberField(TEXT("rate_hours_per_sec"), TWS.TimeOfDayRate_hours_per_sec);
        Result->SetNumberField(TEXT("time_multiplier"), TWS.TimeOfDayRate_hours_per_sec * 3600.0f);
        const IThermalTimeSource* Owner = TWS.GetTimeSource();
        Result->SetStringField(TEXT("time_owner"), Owner ? Owner->GetSourceName() : FString(TEXT("RS")));
        return Result;
    }

    /** RsThermalCommands::FSunAimReport as the schema's `sun_aim_report`. */
    TSharedPtr<FJsonObject> SunAimToJson(const RsThermalCommands::FSunAimReport& Report)
    {
        TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
        Out->SetNumberField(TEXT("time_of_day_hours"), Report.TimeOfDayHours);
        Out->SetStringField(TEXT("source"), Report.Source);
        Out->SetArrayField(TEXT("toward_sun"), Json3(Report.TowardSun.X, Report.TowardSun.Y, Report.TowardSun.Z));
        Out->SetNumberField(TEXT("elevation_factor"), Report.ElevationFactor);
        TArray<TSharedPtr<FJsonValue>> Lights;
        for (const RsThermalCommands::FSunAimLight& L : Report.Lights)
        {
            TSharedPtr<FJsonObject> Light = MakeShared<FJsonObject>();
            Light->SetStringField(TEXT("light"), L.Light);
            Light->SetStringField(TEXT("actor"), L.Actor);
            Light->SetArrayField(TEXT("rotation_pyr"), Json3(L.Rotation.Pitch, L.Rotation.Yaw, L.Rotation.Roll));
            Lights.Add(MakeShared<FJsonValueObject>(Light));
        }
        Out->SetArrayField(TEXT("lights"), Lights);
        return Out;
    }

    /** The console variable params.name names, for get_cvar / set_cvar: RS's own (`rs.` in any case) and a
     *  variable, not a command; nullptr with OutError -32602 (field "name") otherwise.
     *  @param Method  The method, for the message. */
    IConsoleVariable* FindRsCvar(const TSharedPtr<FJsonObject>& Params, const TCHAR* Method, FRsRpcError& OutError)
    {
        const FString Name = Params->GetStringField(TEXT("name"));   // required (the params schema)
        if (!Name.StartsWith(TEXT("rs."), ESearchCase::IgnoreCase))
        {
            OutError = Fail(RsErr_InvalidParams,
                FString::Printf(TEXT("%s: '%s' is not an RS console variable (its name starts with 'rs.'): only those are served"), Method, *Name),
                RsReason::ParamInvalid, TEXT("name"));
            return nullptr;
        }
        IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*Name);
        if (!CVar)
        {
            OutError = Fail(RsErr_InvalidParams,
                FString::Printf(TEXT("%s: no console variable '%s' in this build (a console command is not one)"), Method, *Name),
                RsReason::ParamInvalid, TEXT("name"));
        }
        return CVar;
    }

    /** {name, value}: the variable's registered name and its value as the console prints it. */
    TSharedPtr<FJsonObject> CvarToJson(IConsoleVariable* CVar)
    {
        TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
        Result->SetStringField(TEXT("name"), IConsoleManager::Get().FindConsoleObjectName(CVar));
        Result->SetStringField(TEXT("value"), CVar->GetString());
        return Result;
    }
}

    // ---- exec_console_command ----
    //
    // Generic escape hatch to UE's console-command system. Forwards the
    // supplied command string to GEngine->Exec and captures its stdout/log
    // output for return.
    //
    // Use cases:
    //   - Tuning the sim at runtime (e.g. `rs.Thermal.TimeMultiplier 100` — a
    //     console command; CVars work the same way)
    //   - One-shot commands (`rs.Thermal.SolveSteadyState`)
    //   - Anything reachable from PIE's ~ console
    //
    // Trust model: exec is OFF unless a config turns it on AND an ApiToken is set
    // (USensorApiSubsystem::IsConsoleExecAllowed; testbed 2.1d C1): no loopback exemption, so the
    // configured-versus-bound address question is gone. There is still no per-command allow-list —
    // a caller who can reach /rpc with the token has the full console (`quit`, file writes, ...).
    // See review 2026-07-02 §4. A refusal is -32013 exec_disabled.
    //
    // Nothing RS runs depends on it: the runner, the stage tests and rs_client call typed methods
    // (open_map, set_time_of_day, ...), and the staircase runs with exec off. What is left on exec is
    // one-off diagnostic dumps (rs.Thermal.DumpEnv, DumpSurfaceConditions, ProbeBakeCost).
    // Test: RealisticSensors.Api.ExecGate.Policy.
    USensorApiSubsystem::FRpcHandler MakeExecConsoleCommand(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            if (!Sub->IsConsoleExecAllowed())
            {
                return Fail(RsErr_ExecDisabled,
                    TEXT("exec_console_command is off: it needs bEnableConsoleExec=True AND a non-empty ApiToken "
                         "([/Script/RealisticSensors.SensorApiSubsystem], e.g. a local config or "
                         "-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:bEnableConsoleExec=True); "
                         "the typed methods cover what RS runs"), RsReason::ExecDisabled);
            }
            if (!GEngine)
            {
                return Fail(RsErr_InternalError, TEXT("GEngine unavailable"), RsReason::SubsystemUnavailable);
            }

            // command is a required string (the params schema); the schema allows an empty one.
            const FString Command = Params->GetStringField(TEXT("command"));
            if (Command.IsEmpty())
            {
                return Fail(RsErr_InvalidParams, TEXT("'command' string is required"), RsReason::ParamMissing, TEXT("command"));
            }

            // Capture output that GEngine->Exec would otherwise dump to log
            // so the Python caller can read it back. FStringOutputDevice
            // accumulates everything written via its Serialize().
            FStringOutputDevice CapturedOutput;
            CapturedOutput.SetAutoEmitLineTerminator(true);

            // A command nothing handles (a typo, or a build without that console object) is an
            // error, never a success reply with `ok: false` that a caller has to remember to read.
            // -32603: the params were well formed and the command ran; the engine could not do it.
            // Test: RealisticSensors.Api.Exec.UnhandledCommandIsAnError.
            if (!GEngine->Exec(World, *Command, CapturedOutput))
            {
                FRsRpcError Error = Fail(RsErr_InternalError,
                    FString::Printf(TEXT("console command not handled: '%s' (a typo, or no such console object in this build)"), *Command),
                    RsReason::CommandNotHandled, TEXT("command"));
                Error.Data->SetStringField(TEXT("output"), CapturedOutput);
                return Error;
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("command"), Command);
            Result->SetStringField(TEXT("output"), CapturedOutput);
            return Result;
        };
    }

    // ---- open_map ----
    //
    // Travel to another map, as the engine's `open <map>` console command does — with the same
    // check that the map exists, and the same DEFERRED travel: SetClientTravel only records the URL on
    // the world's context, and the engine travels at its next tick. This server is a UWorldSubsystem and
    // goes down with the old world, so the reply has to leave first, and it does: the handler runs inside
    // the HTTP server's core-ticker tick, which writes the reply at once (FHttpConnection::BeginWrite
    // calls ContinueWrite before returning), and the travel runs in a LATER GEngine->Tick. The client
    // then waits for the new world's server (get_world_status).
    // Ref: UE 5.8.3 Engine/Source/Runtime/Engine/Private/UnrealEngine.cpp, UEngine::HandleOpenCommand
    //      (FURL against the context's LastURL, MakeSureMapNameIsValid for a local map, then
    //      SetClientTravel(InWorld, Cmd, TRAVEL_Absolute)) and UEngine::SetClientTravel ("set TravelURL.
    //      Will be processed safely on the next tick"); TickWorldTravel in UGameEngine::Tick
    //      (GameEngine.cpp) and, for PIE, UEditorEngine::Tick (EditorEngine.cpp); FEngineLoop::Tick ticks
    //      the core ticker (FHttpServerModule) after GEngine->Tick (LaunchEngineLoop.cpp);
    //      Runtime/Online/HTTPServer/Private/HttpConnection.cpp, FHttpConnection::BeginWrite.
    // NOTE: HandleOpenCommand's one other refusal, a multiprocess PIE client (editor only), is not
    // repeated: the RS server serves a game world, and that mode is a networked PIE client's.
    // Unlike `open`, a URL that names a host (network travel) is refused: this method opens a map in
    // this process. A map that does not exist is refused here, where `open` printed an ERROR line and
    // answered as handled.
    // Test: RealisticSensors.Api.OpenMap.
    USensorApiSubsystem::FRpcHandler MakeOpenMap(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }
            FWorldContext* Context = GEngine ? GEngine->GetWorldContextFromWorld(World) : nullptr;
            if (!Context)
            {
                return Fail(RsErr_InternalError, TEXT("open_map: this world has no engine world context, so nothing can travel from it"),
                    RsReason::SubsystemUnavailable);
            }

            // map is a required non-empty string (the params schema).
            const FString Map = Params->GetStringField(TEXT("map"));
            const FURL URL(&Context->LastURL, *Map, TRAVEL_Absolute);
            if (!URL.Valid || !URL.IsLocalInternal())
            {
                return Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("open_map: '%s' is not a local map (a host address travels to a server); nothing changed"), *Map),
                    RsReason::ParamInvalid, TEXT("map"));
            }
            FString Resolved = URL.Map;
            if (!GEngine->MakeSureMapNameIsValid(Resolved))
            {
                return Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("open_map: the map '%s' does not exist; nothing changed"), *URL.Map),
                    RsReason::ParamInvalid, TEXT("map"));
            }

            GEngine->SetClientTravel(World, *Map, TRAVEL_Absolute);
            UE_LOG(LogRsApiHandlers, Log, TEXT("open_map: travel to '%s' is set; the engine travels at its next tick, after this reply"), *Resolved);

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("map"), Resolved);
            return Result;
        };
    }

    // ---- get_time_of_day ----
    // The thermal clock: its hour, its rate and who owns it (`rs.Thermal.SetTimeOfDay` with no args).
    // Never refused under an owner: it writes nothing. Test: RealisticSensors.Api.Clock.SetAndGet.
    USensorApiSubsystem::FRpcHandler MakeGetTimeOfDay(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }
            return ClockToJson(*TWS);
        };
    }

    // ---- set_time_of_day ----
    // `rs.Thermal.SetTimeOfDay <hours> [rate]` (RsThermalCommands::SetTimeOfDay): refused whole — hour and
    // rate — with -32010 while an outside owner holds the time of day. A URsSunDriverComponent re-aims the
    // sun before the reply. Tests: RealisticSensors.Api.Clock.SetAndGet, .RefusedUnderAnOwner.
    USensorApiSubsystem::FRpcHandler MakeSetTimeOfDay(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            // hours is required (the params schema); both are stored as floats (ReadFloatParam: 1e39 is refused).
            float Hours = 0.0f;
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("hours"), Hours)) { return MoveTemp(*E); }
            TOptional<float> Rate;
            if (Params->HasField(TEXT("rate_hours_per_sec")))
            {
                float R = 0.0f;
                if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("rate_hours_per_sec"), R)) { return MoveTemp(*E); }
                Rate = R;
            }

            FString Refusal;
            if (!RsThermalCommands::SetTimeOfDay(*TWS, TEXT("set_time_of_day"), Hours, Rate, Refusal)) { return FailClockOwned(Refusal); }
            UE_LOG(LogRsApiHandlers, Log, TEXT("set_time_of_day -> TimeOfDay_Hours=%.3f, TimeOfDayRate_hours_per_sec=%.4f"),
                TWS->GetTimeOfDayHours(), TWS->TimeOfDayRate_hours_per_sec);
            return ClockToJson(*TWS);
        };
    }

    // ---- set_time_multiplier ----
    // `rs.Thermal.TimeMultiplier <M>` (RsThermalCommands::SetTimeMultiplier): the clock's rate becomes M / 3600
    // hours per world second; refused with -32010 while an outside owner holds the time of day.
    // Tests: RealisticSensors.Api.Clock.SetAndGet, .RefusedUnderAnOwner.
    USensorApiSubsystem::FRpcHandler MakeSetTimeMultiplier(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            float Multiplier = 0.0f;   // required (the params schema)
            if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("multiplier"), Multiplier)) { return MoveTemp(*E); }

            FString Refusal;
            if (!RsThermalCommands::SetTimeMultiplier(*TWS, TEXT("set_time_multiplier"), Multiplier, Refusal)) { return FailClockOwned(Refusal); }
            UE_LOG(LogRsApiHandlers, Log, TEXT("set_time_multiplier -> %.4f sim-seconds per world-second (TimeOfDayRate_hours_per_sec=%.6f)"),
                TWS->TimeOfDayRate_hours_per_sec * 3600.0f, TWS->TimeOfDayRate_hours_per_sec);
            return ClockToJson(*TWS);
        };
    }

    // ---- set_source_enabled ----
    // `rs.Thermal.SetSourceEnabled <ActorName> <true|false>` (UThermalWorldSubsystem::SetSourceEnabledByName):
    // toggles bSourceEnabled on every registered held-temp source whose actor's ADR-0024 name matches,
    // trimmed and ignoring case. `matched` says how many (one or more). A name that matches no held source is
    // -32001 actor_not_found, field actor_name, and changes nothing (owner 2026-10-26: it answered matched 0,
    // which a caller had to check; the console command still prints its count).
    // Test: RealisticSensors.Api.SetSourceEnabled.
    USensorApiSubsystem::FRpcHandler MakeSetSourceEnabled(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            // Both are required (the params schema).
            const FString ActorName = Params->GetStringField(TEXT("actor_name"));
            const bool bEnabled = Params->GetBoolField(TEXT("enabled"));
            const int32 Matched = TWS->SetSourceEnabledByName(ActorName, bEnabled);
            UE_LOG(LogRsApiHandlers, Log, TEXT("set_source_enabled '%s' -> %s  (%d source(s) matched)"),
                *ActorName, bEnabled ? TEXT("true") : TEXT("false"), Matched);
            if (Matched == 0)
            {
                return Fail(RsErr_ActorNotFound, *FString::Printf(
                    TEXT("set_source_enabled: no registered held-temperature source's actor has the ADR-0024 name (RS_Name tag, else FName) '%s'; nothing changed"),
                    *ActorName), RsReason::ActorNotFound, TEXT("actor_name"));
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("matched"), Matched);
            return Result;
        };
    }

    // ---- get_sun_driver_report ----
    // `rs.Thermal.SunDriver.Report` (RsThermalCommands::ReportSunAim): the sun as RS sees it, read-only, with
    // or without a driver. Test: RealisticSensors.Api.SunDriver.
    USensorApiSubsystem::FRpcHandler MakeGetSunDriverReport(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }
            return SunAimToJson(RsThermalCommands::ReportSunAim(*WorldOf(Sub), *TWS));
        };
    }

    // ---- attach_sun_driver ----
    // `rs.Thermal.SunDriver.Attach [yaw] [deg_per_hour]` (RsThermalCommands::AttachSunDriver): a transient
    // URsSunDriverComponent on the first actor carrying a UDirectionalLightComponent, and the '*ThermalSun*'
    // actors' tick off. `added` is false when that actor already carried a driver (left as is, the params
    // unused). A world without a directional light is -32001: nothing changed.
    // Test: RealisticSensors.Api.SunDriver.
    USensorApiSubsystem::FRpcHandler MakeAttachSunDriver(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            TOptional<float> Yaw, DegPerHour;
            float V = 0.0f;
            if (Params->HasField(TEXT("yaw_at_solar_noon_deg")))
            {
                if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("yaw_at_solar_noon_deg"), V)) { return MoveTemp(*E); }
                Yaw = V;
            }
            if (Params->HasField(TEXT("azimuth_deg_per_hour")))
            {
                if (TOptional<FRsRpcError> E = ReadFloatParam(Params, TEXT("azimuth_deg_per_hour"), V)) { return MoveTemp(*E); }
                DegPerHour = V;
            }

            const RsThermalCommands::FSunDriverAttachResult R = RsThermalCommands::AttachSunDriver(*WorldOf(Sub), *TWS, Yaw, DegPerHour);
            if (R.Outcome == RsThermalCommands::ESunDriverAttach::NoLight)
            {
                return Fail(RsErr_ActorNotFound,
                    TEXT("attach_sun_driver: no actor in this world carries a UDirectionalLightComponent; nothing changed"),
                    RsReason::ActorNotFound);
            }
            const bool bAdded = R.Outcome == RsThermalCommands::ESunDriverAttach::Added;
            UE_LOG(LogRsApiHandlers, Log, TEXT("attach_sun_driver: %s '%s' (yaw_at_noon=%.3f, deg_per_hour=%.3f); disabled Actor tick on %d '*ThermalSun*' actor(s)"),
                bAdded ? TEXT("added URsSunDriverComponent to") : TEXT("a URsSunDriverComponent was already on"),
                *R.LightActor, R.YawAtSolarNoonDeg, R.AzimuthDegPerHour, R.SilencedActors);

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetBoolField(TEXT("added"), bAdded);
            Result->SetStringField(TEXT("light_actor"), R.LightActor);
            Result->SetNumberField(TEXT("yaw_at_solar_noon_deg"), R.YawAtSolarNoonDeg);
            Result->SetNumberField(TEXT("azimuth_deg_per_hour"), R.AzimuthDegPerHour);
            Result->SetNumberField(TEXT("silenced_actors"), R.SilencedActors);
            Result->SetObjectField(TEXT("before"), SunAimToJson(R.Before));
            Result->SetObjectField(TEXT("after"), SunAimToJson(R.After));
            return Result;
        };
    }

    // ---- clear_stage_authoring ----
    // `rs.Stage.ClearAll [bStripTags] [SkipName ...]` (UThermalWorldSubsystem::ClearAllStageAuthoring, all
    // three layers: thermal components, sensor components, occluders). `skip` names actors to keep by their
    // ADR-0024 name. A sensor it destroys ends its part in a running session first, as detach_sensor's does
    // (x-worst-case-seconds). Test: RealisticSensors.Api.ClearStageAuthoring.
    USensorApiSubsystem::FRpcHandler MakeClearStageAuthoring(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            UThermalWorldSubsystem* TWS = ThermalOf(Sub, Error);
            if (!TWS) { return Error; }

            bool bStripTags = true;
            Params->TryGetBoolField(TEXT("strip_tags"), bStripTags);
            TArray<FString> Skip;
            Params->TryGetStringArrayField(TEXT("skip"), Skip);   // an array of strings (the params schema)

            const int32 Destroyed = TWS->ClearAllStageAuthoring(/*bThermalScene=*/true, /*bSensors=*/true,
                                                                /*bOccluders=*/true, bStripTags, Skip);
            UE_LOG(LogRsApiHandlers, Log, TEXT("clear_stage_authoring(strip_tags=%s, skip=[%s]) -> %d component(s) destroyed."),
                bStripTags ? TEXT("true") : TEXT("false"), *FString::Join(Skip, TEXT(", ")), Destroyed);

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetNumberField(TEXT("components_destroyed"), Destroyed);
            return Result;
        };
    }

    // ---- get_cvar ----
    // An RS console variable's value, as `<name>` typed at the console reads it. Test: RealisticSensors.Api.Cvar.
    USensorApiSubsystem::FRpcHandler MakeGetCvar(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            IConsoleVariable* CVar = FindRsCvar(Params, TEXT("get_cvar"), Error);
            if (!CVar) { return Error; }
            return CvarToJson(CVar);
        };
    }

    // ---- set_cvar ----
    // `<name> <value>` at the console: the value is set with the console's priority (ECVF_SetByConsole, the
    // highest, so no earlier setter outranks it) and the reply carries it as read back. A read-only variable is
    // refused, as the console refuses it. Ref: UE 5.8.3 Runtime/Core/Private/HAL/ConsoleManager.cpp,
    // FConsoleManager::ProcessUserConsoleInput (`CVar->Set(*Param2, ECVF_SetByConsole)`, "is read only!").
    // Test: RealisticSensors.Api.Cvar.
    USensorApiSubsystem::FRpcHandler MakeSetCvar(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            IConsoleVariable* CVar = FindRsCvar(Params, TEXT("set_cvar"), Error);
            if (!CVar) { return Error; }
            if (CVar->TestFlags(ECVF_ReadOnly))
            {
                return Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("set_cvar: '%s' is read only; nothing changed"), *Params->GetStringField(TEXT("name"))),
                    RsReason::ParamInvalid, TEXT("name"));
            }
            const FString Value = Params->GetStringField(TEXT("value"));   // required (the params schema)
            CVar->Set(*Value, ECVF_SetByConsole);
            UE_LOG(LogRsApiHandlers, Log, TEXT("set_cvar: %s = \"%s\""), *IConsoleManager::Get().FindConsoleObjectName(CVar), *CVar->GetString());
            return CvarToJson(CVar);
        };
    }

    // ---- describe ----
    // ---- get_world_status ----
    // Cheap poll target so clients replace fixed map-open sleeps with a wait loop:
    // world_ready is true once BeginPlay has run (gameplay subsystems + actors live).
    USensorApiSubsystem::FRpcHandler MakeGetWorldStatus(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& /*Params*/)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetBoolField(TEXT("world_ready"),
                World != nullptr && World->HasBegunPlay());
            Result->SetStringField(TEXT("world_name"), World ? World->GetName() : FString());
            return Result;
        };
    }

    // Capability discovery (review 2026-07-02 §4 roadmap): lets clients adapt
    // to build flavor (e.g. label filters are refused outside editor builds) and lets the
    // live smoke assert the schema contract against a running server.
    USensorApiSubsystem::FRpcHandler MakeDescribe(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& /*Params*/)
            -> FRsRpcReply
        {
            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("schema_version"), USensorApiSubsystem::SchemaVersion);

            TArray<TSharedPtr<FJsonValue>> MethodArr;
            for (const FString& Name : Sub->GetRegisteredMethodNames())
            {
                MethodArr.Add(MakeShared<FJsonValueString>(Name));
            }
            Result->SetArrayField(TEXT("methods"), MethodArr);

#if WITH_EDITOR
            Result->SetStringField(TEXT("build_config"), TEXT("editor"));
#elif UE_BUILD_SHIPPING
            Result->SetStringField(TEXT("build_config"), TEXT("shipping"));
#else
            Result->SetStringField(TEXT("build_config"), TEXT("game"));
#endif

            UWorld* World = WorldOf(Sub);
            Result->SetStringField(TEXT("world_name"), World ? World->GetName() : FString());
            FString NetMode = TEXT("unknown");
            if (World)
            {
                switch (World->GetNetMode())
                {
                case NM_Standalone:      NetMode = TEXT("standalone"); break;
                case NM_DedicatedServer: NetMode = TEXT("dedicated_server"); break;
                case NM_ListenServer:    NetMode = TEXT("listen_server"); break;
                case NM_Client:          NetMode = TEXT("client"); break;
                default: break;
                }
            }
            Result->SetStringField(TEXT("net_mode"), NetMode);
            return Result;
        };
    }
}
