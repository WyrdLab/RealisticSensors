// ThermalConsoleCommands.cpp
//
// The `rs.Thermal.*` and `rs.Stage.ClearAll` console commands and the `rs.Thermal.Probe*`
// measurements: front ends over UThermalWorldSubsystem's public interface, moved out of
// ThermalWorldSubsystem.cpp (testbed 2.1e; 1.1 decision #4). Compiled out of Shipping (decision 3): they
// ship in Development builds, packaged ones included. The operations a typed JSON-RPC method shares with a
// command (ThermalCommands.h, RsThermalCommands) stay in every build.

#include "CoreMinimal.h"

#if !UE_BUILD_SHIPPING

#include "Control/ThermalWorldSubsystem.h"
#include "Control/ThermalWorldLog.h"
#include "Control/ThermalActorPatternMeanBudget.h"   // rs.Thermal.ProbePatternMeanCost: the strides the build uses
#include "Control/ThermalCommands.h"   // the clock writes and the sun-driver attach/report, shared with their RPC methods
#include "Control/ThermalObjectComponent.h"
#include "Control/RsSunDriverComponent.h"   // rs.Thermal.SunDriver.Detach
#include "Control/WeatherEnvironmentVolume.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelKeys.h"   // MakeActorKeyName — ADR-0024's one spelling
#include "Thermal/MeshSunTable.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "StaticMeshResources.h"   // rs.Thermal.ProbePatternMeanCost reads LOD0 COUNTS (no triangles)

// ============================================================================
// Console variables / commands (M3.10.3)
// ============================================================================
//
// Runtime knobs for the thermal world subsystem, accessible from the PIE
// console. Useful when iterating on a scene without rebuilding C++:
//
//   rs.Thermal.TimeMultiplier 10        -- run the thermal clock at 10 simulated
//                                          seconds per WORLD second (dilated,
//                                          paused = not ticked; not wall-clock)
//                                          (sugar for TimeOfDayRate = 10/3600)
//   rs.Thermal.TimeMultiplier 0         -- freeze the thermal clock
//   rs.Thermal.SolveSteadyState         -- one-shot equilibrium solve
//   rs.Thermal.SetTimeOfDay 15          -- jump the diurnal clock to 15:00
//   rs.Thermal.SetTimeOfDay 6 0.01      -- 06:00 and auto-advance 0.01 h / WORLD second
//   rs.Thermal.SetTimeOfDay             -- (no args) print the current time of day
//
//   rs.Thermal.OwnerPhysicsClock world_seconds -- under an outside owner, thermal physics
//                                          advances by world seconds (default follow_owner)
//   rs.Thermal.OwnerPhysicsClock        -- (no args) print it
//
// There is ONE thermal clock: TimeOfDayRate_hours_per_sec is its speed, and
// both commands above are two views of that single knob. While an outside owner
// holds the clock (UThermalWorldSubsystem::SetTimeSource, ADR-0037) both are
// REFUSED with arguments; the no-args prints still work. OwnerPhysicsClock is
// never refused: it says what physics follows UNDER an owner.

namespace
{
    /** Console command handler for `rs.Thermal.SolveSteadyState`. Walks all
     *  worlds and triggers SS solve on each thermal subsystem. */
    static void ExecSolveSteadyState(const TArray<FString>& Args, UWorld* World)
    {
        if (!GEngine) { return; }

        // Resolve target world. PIE world is preferred; otherwise editor world.
        if (!World)
        {
            for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
            {
                if (Ctx.WorldType == EWorldType::PIE)
                {
                    World = Ctx.World();
                    break;
                }
            }
        }
        if (!World)
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("rs.Thermal.SolveSteadyState: no PIE world found"));
            return;
        }

        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("rs.Thermal.SolveSteadyState: subsystem not present in world"));
            return;
        }

        const int32 MaxIters = (Args.Num() >= 1) ? FCString::Atoi(*Args[0]) : 1000;
        const float Tol      = (Args.Num() >= 2) ? FCString::Atof(*Args[1]) : 0.01f;
        const float Step     = (Args.Num() >= 3) ? FCString::Atof(*Args[2]) : 1.0f;

        const FThermalSolveReport Report = Subsys->SolveSteadyState(MaxIters, Tol, Step);
        if (Report.Components == 0)
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("rs.Thermal.SolveSteadyState: no dynamic components or levels (none registered, or all skip-dynamics/directional) — nothing to solve"));
            return;
        }
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.SolveSteadyState converged=%s in %d iteration(s) over %d component(s)+level(s), ")
            TEXT("final max delta = %.4fC (max=%d, tol=%.3fC, step=%.2fs)"),
            Report.bConverged ? TEXT("true") : TEXT("false"),
            Report.Iterations, Report.Components, Report.FinalMaxDelta_C, MaxIters, Tol, Step);
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdSolveSteadyState(
        TEXT("rs.Thermal.SolveSteadyState"),
        TEXT("Iteratively run the thermal ODE until temperatures stabilize. ")
        TEXT("Optional args: <max_iterations> <tolerance_C> <internal_step_s>. ")
        TEXT("Defaults: 1000 0.01 1.0"),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecSolveSteadyState));

    /** Resolve the target world for the thermal CVar/command handlers: a passed
     *  world if any, else the first PIE world. */
    static UWorld* ResolveThermalCommandWorld(UWorld* World)
    {
        if (World) { return World; }
        if (!GEngine) { return nullptr; }
        for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
        {
            if (Ctx.WorldType == EWorldType::PIE) { return Ctx.World(); }
        }
        return nullptr;
    }

    /** The marker a refused clock write starts its reply line with (ADR-0037). Written to the
     *  command's OUTPUT DEVICE, not only to the log: `exec_console_command` returns that device's
     *  text and nothing else, so a refusal that went only to UE_LOG came back as a reply with
     *  empty output — a silent success. It is for a person at the console and an exec caller:
     *  rs_client no longer reads it (testbed 2.1d T4b), it calls set_time_of_day /
     *  set_time_multiplier, which refuse with -32010 clock_owned_elsewhere. */
    static const TCHAR* const ClockRefusalMarker = TEXT("REFUSED:");

    /** A console reply that also reaches the engine log: the command's output device is what
     *  exec_console_command returns, and the UE log is what a run's evidence is grepped from. */
    static void ReplyAndLog(FOutputDevice& Ar, const FString& Line)
    {
        Ar.Log(Line);
        UE_LOG(LogThermalWorld, Log, TEXT("%s"), *Line);
    }

    /** Echo a refused clock write's text to `Ar` behind the marker. The subsystem has already
     *  logged the Error (RefuseClockWriteIfOwned). */
    static void ReplyRefused(FOutputDevice& Ar, const FString& Refusal)
    {
        Ar.Logf(TEXT("%s %s"), ClockRefusalMarker, *Refusal);
    }

    /** The clock's owner, for the print forms: "RS", or "<name> (outside owner; ...)". */
    static FString DescribeClockOwner(const UThermalWorldSubsystem& Subsys)
    {
        const IThermalTimeSource* Owner = Subsys.GetTimeSource();
        return Owner
            ? FString::Printf(TEXT("%s (outside owner, ADR-0037: RS's clock writers are refused and the rate is ignored)"),
                              *Owner->GetSourceName())
            : FString(TEXT("RS"));
    }

    /** Console command handler for `rs.Thermal.TimeMultiplier [M]`. Sugar over the
     *  one thermal clock: M is simulated seconds per WORLD second, so it just
     *  sets TimeOfDayRate_hours_per_sec = M / 3600. With no args, prints the
     *  current effective multiplier and the clock's owner. With args it is refused
     *  while an outside owner holds the clock. Every reply goes to `Ar`, which is
     *  what exec_console_command returns. */
    static void ExecTimeMultiplier(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World)
        {
            Ar.Logf(TEXT("rs.Thermal.TimeMultiplier ERROR no PIE world found"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.TimeMultiplier: no PIE world found"));
            return;
        }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            Ar.Logf(TEXT("rs.Thermal.TimeMultiplier ERROR subsystem not present in world"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.TimeMultiplier: subsystem not present in world"));
            return;
        }

        if (Args.Num() == 0)
        {
            ReplyAndLog(Ar, FString::Printf(TEXT("rs.Thermal.TimeMultiplier: %.4f sim-seconds per world-second (TimeOfDayRate_hours_per_sec=%.6f), time owner %s"),
                Subsys->TimeOfDayRate_hours_per_sec * 3600.0f, Subsys->TimeOfDayRate_hours_per_sec,
                *DescribeClockOwner(*Subsys)));
            return;
        }

        FString Refusal;
        if (!RsThermalCommands::SetTimeMultiplier(*Subsys, TEXT("rs.Thermal.TimeMultiplier"), FCString::Atof(*Args[0]), Refusal))
        {
            ReplyRefused(Ar, Refusal);
            return;
        }
        ReplyAndLog(Ar, FString::Printf(TEXT("rs.Thermal.TimeMultiplier -> %.4f sim-seconds per world-second (TimeOfDayRate_hours_per_sec=%.6f)"),
            Subsys->TimeOfDayRate_hours_per_sec * 3600.0f, Subsys->TimeOfDayRate_hours_per_sec));
    }

    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdTimeMultiplier(
        TEXT("rs.Thermal.TimeMultiplier"),
        TEXT("Thermal clock speed: M simulated seconds per WORLD second — the world's tick ")
        TEXT("time, dilated, and not ticked while paused (sets TimeOfDayRate_hours_per_sec = M/3600). ")
        TEXT("0 freezes the thermal clock. No args: print it. With args, refused (reply line starts ")
        TEXT("'REFUSED:') while an outside owner holds the time of day."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&ExecTimeMultiplier));

    /** Console command handler for `rs.Thermal.SetTimeOfDay [hours] [rate_h_per_world_s]`.
     *  With no args, prints the current time of day and its owner; with args, sets it (and
     *  the thermal-clock rate — hours of simulated time-of-day per WORLD second —
     *  if a second arg is given). The sun follows in the same call: the setter
     *  broadcasts OnTimeOfDayChanged and a URsSunDriverComponent re-aims the rig
     *  before this returns (on a map without one, its own sun rig reads the clock on
     *  its next tick). With args it is refused, whole — hour AND rate — while an
     *  outside owner holds the clock. Every reply goes to `Ar`, which is what
     *  exec_console_command returns. */
    static void ExecSetTimeOfDay(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World)
        {
            Ar.Logf(TEXT("rs.Thermal.SetTimeOfDay ERROR no PIE world found"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SetTimeOfDay: no PIE world found"));
            return;
        }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            Ar.Logf(TEXT("rs.Thermal.SetTimeOfDay ERROR subsystem not present in world"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SetTimeOfDay: subsystem not present in world"));
            return;
        }

        if (Args.Num() == 0)
        {
            ReplyAndLog(Ar, FString::Printf(TEXT("rs.Thermal.SetTimeOfDay: TimeOfDay_Hours=%.3f, TimeOfDayRate_hours_per_sec=%.4f, time owner %s"),
                Subsys->GetTimeOfDayHours(), Subsys->TimeOfDayRate_hours_per_sec, *DescribeClockOwner(*Subsys)));
            return;
        }

        // Refused whole — hour and rate — under an outside owner; the hour goes through the setter,
        // so the sun rig is re-aimed before this command returns (RsThermalCommands::SetTimeOfDay).
        FString Refusal;
        const TOptional<float> Rate = (Args.Num() >= 2) ? TOptional<float>(FCString::Atof(*Args[1])) : TOptional<float>();
        if (!RsThermalCommands::SetTimeOfDay(*Subsys, TEXT("rs.Thermal.SetTimeOfDay"), FCString::Atof(*Args[0]), Rate, Refusal))
        {
            ReplyRefused(Ar, Refusal);
            return;
        }
        ReplyAndLog(Ar, FString::Printf(TEXT("rs.Thermal.SetTimeOfDay -> TimeOfDay_Hours=%.3f, TimeOfDayRate_hours_per_sec=%.4f"),
            Subsys->GetTimeOfDayHours(), Subsys->TimeOfDayRate_hours_per_sec));
    }

    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdSetTimeOfDay(
        TEXT("rs.Thermal.SetTimeOfDay"),
        TEXT("Set (or, with no args, print) the thermal world's diurnal clock. ")
        TEXT("Args: <hours [0,24)> [rate_hours_per_WORLD_second]. ")
        TEXT("Drives the diurnal air-temperature curve and the sun's elevation-based ")
        TEXT("intensity, and — where a URsSunDriverComponent is placed — the sun's ")
        TEXT("POSITION too: the setter re-aims the rig synchronously, before this ")
        TEXT("command returns. On a map without the driver, the level's own sun-rig ")
        TEXT("reads the clock on its next tick instead. With args, refused (reply line ")
        TEXT("starts 'REFUSED:') while an outside owner holds the time of day."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&ExecSetTimeOfDay));

    /** Console command handler for `rs.Thermal.OwnerPhysicsClock [follow_owner|world_seconds]`:
     *  with no args prints UThermalWorldSubsystem::GetOwnerPhysicsClock and the
     *  clock's owner; with one, sets it. Not a clock writer, so never refused under an owner.
     *  An unknown value, or more than one argument, is an ERROR reply naming the accepted ones
     *  and changes nothing. Every
     *  reply goes to `Ar`, which is what exec_console_command returns. */
    static void ExecOwnerPhysicsClock(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World)
        {
            Ar.Logf(TEXT("rs.Thermal.OwnerPhysicsClock ERROR no PIE world found"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.OwnerPhysicsClock: no PIE world found"));
            return;
        }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            Ar.Logf(TEXT("rs.Thermal.OwnerPhysicsClock ERROR subsystem not present in world"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.OwnerPhysicsClock: subsystem not present in world"));
            return;
        }

        if (Args.Num() == 0)
        {
            ReplyAndLog(Ar, FString::Printf(TEXT("rs.Thermal.OwnerPhysicsClock: %s, time owner %s"),
                UThermalWorldSubsystem::OwnerPhysicsClockName(Subsys->GetOwnerPhysicsClock()),
                *DescribeClockOwner(*Subsys)));
            return;
        }

        const EThermalOwnerPhysicsClock Candidates[] = {
            EThermalOwnerPhysicsClock::FollowOwner, EThermalOwnerPhysicsClock::WorldSeconds };
        for (const EThermalOwnerPhysicsClock Candidate : Candidates)
        {
            if (Args.Num() == 1 && Args[0].Equals(UThermalWorldSubsystem::OwnerPhysicsClockName(Candidate), ESearchCase::IgnoreCase))
            {
                Subsys->SetOwnerPhysicsClock(Candidate);
                ReplyAndLog(Ar, FString::Printf(TEXT("rs.Thermal.OwnerPhysicsClock -> %s"),
                    UThermalWorldSubsystem::OwnerPhysicsClockName(Subsys->GetOwnerPhysicsClock())));
                return;
            }
        }
        // An unknown value, or more than one argument: nothing is set.
        const FString Unknown = FString::Printf(
            TEXT("rs.Thermal.OwnerPhysicsClock ERROR takes one value, got '%s' (accepts: follow_owner, world_seconds); unchanged: %s"),
            *FString::Join(Args, TEXT(" ")), UThermalWorldSubsystem::OwnerPhysicsClockName(Subsys->GetOwnerPhysicsClock()));
        Ar.Log(Unknown);
        UE_LOG(LogThermalWorld, Warning, TEXT("%s"), *Unknown);
    }

    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdOwnerPhysicsClock(
        TEXT("rs.Thermal.OwnerPhysicsClock"),
        TEXT("What thermal physics advances by while an outside owner holds the time of day (RS ADR-0037): ")
        TEXT("follow_owner (default) = the owner's continuous time-of-day seconds, so a frozen owner day freezes the ")
        TEXT("physics; world_seconds = the world's tick seconds (dilated, not ticked while paused) while the hour still ")
        TEXT("follows the owner. No args: print it. Never refused under an owner."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&ExecOwnerPhysicsClock));

    /** THE print of the sun's live aim (RsThermalCommands::ReportSunAim), written to BOTH the
     *  console's output device and the log. One parseable line per directional light in the world:
     *
     *    SunDriver.Report h=<hours> light=<name> P=<> Y=<> R=<> | source=<name> towardSun=(x,y,z) elevFac=<>
     *
     *  It has to reach `Ar`: an RPC `exec_console_command` captures only what the command
     *  writes to its output device — `UE_LOG` goes to GLog. (The typed `get_sun_driver_report`
     *  returns the same read as reply members.) Attach calls this before and after itself.
     *
     *  Read-only: it works with or without a driver attached, which is what makes the
     *  same probe usable for the flag-OFF and flag-ON halves of an A/B. */
    static void PrintSunAim(const RsThermalCommands::FSunAimReport& Report, FOutputDevice& Ar, const TCHAR* Phase)
    {
        const FString SrcName = Report.Source.IsEmpty() ? FString(TEXT("(none)")) : Report.Source;
        const FVector& TowardSun = Report.TowardSun;
        auto Emit = [&](const FString& LightName, const FRotator& R)
        {
            const FString Line = FString::Printf(
                TEXT("SunDriver.Report%s%s h=%.3f light=%s P=%.3f Y=%.3f R=%.3f | source=%s towardSun=(%.4f,%.4f,%.4f) elevFac=%.4f"),
                Phase ? TEXT(" phase=") : TEXT(""), Phase ? Phase : TEXT(""),
                Report.TimeOfDayHours, *LightName, R.Pitch, R.Yaw, R.Roll,
                *SrcName, TowardSun.X, TowardSun.Y, TowardSun.Z, Report.ElevationFactor);
            Ar.Logf(TEXT("%s"), *Line);
            UE_LOG(LogThermalWorld, Log, TEXT("%s"), *Line);
        };
        for (const RsThermalCommands::FSunAimLight& L : Report.Lights) { Emit(L.Light, L.Rotation); }
        if (Report.Lights.Num() == 0) { Emit(TEXT("(none)"), FRotator::ZeroRotator); }
    }

    static void ReportSunState(UWorld* World, FOutputDevice& Ar, const TCHAR* Phase)
    {
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            Ar.Logf(TEXT("SunDriver.Report ERROR no UThermalWorldSubsystem in this world"));
            return;
        }
        PrintSunAim(RsThermalCommands::ReportSunAim(*World, *Subsys), Ar, Phase);
    }

    static void ExecSunDriverReport(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { Ar.Logf(TEXT("SunDriver.Report ERROR no PIE world found")); return; }
        ReportSunState(World, Ar, /*Phase*/ nullptr);
    }

    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdSunDriverReport(
        TEXT("rs.Thermal.SunDriver.Report"),
        TEXT("Read-only: print the live sun aim — one parseable line per directional light, ")
        TEXT("carrying the RS directional source's towardSun vector and elevation factor. ")
        TEXT("Works with or without a driver attached."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&ExecSunDriverReport));

    /** Console command handler for `rs.Thermal.SunDriver.Attach [yaw_at_noon] [deg_per_hour]`.
     *  Runtime A/B placement — no map edit: add a transient
     *  URsSunDriverComponent to the map's directional light and silence the Blueprint rig.
     *  Every outcome line goes to `Ar` as well as the log, so an RPC caller can actually
     *  check it. `rs.Thermal.SunDriver.Detach` reverses it. */
    static void ExecSunDriverAttach(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World)
        {
            Ar.Logf(TEXT("SunDriver.Attach ERROR no PIE world found"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SunDriver.Attach: no PIE world found"));
            return;
        }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            Ar.Logf(TEXT("SunDriver.Attach ERROR subsystem not present in world"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SunDriver.Attach: subsystem not present in world"));
            return;
        }

        // LexTryParseString, not FString::IsNumeric: IsNumeric accepts "-", "+", "." and
        // the empty string, each of which Atof silently turns into 0.0 — and a 0 yaw-at-noon
        // reads like a deliberate choice. A value that is not a number keeps the class default.
        TOptional<float> Yaw, DegPerHour;
        TArray<FString> Warnings;   // printed only when a driver is added: the args are unused otherwise
        const URsSunDriverComponent* Defaults = GetDefault<URsSunDriverComponent>();
        float Parsed = 0.0f;
        if (Args.Num() >= 1)
        {
            if (LexTryParseString<float>(Parsed, *Args[0])) { Yaw = Parsed; }
            else
            {
                Warnings.Add(FString::Printf(TEXT("yaw_at_noon '%s' is not a number — keeping %.3f"), *Args[0], Defaults->YawAtSolarNoonDeg));
            }
        }
        if (Args.Num() >= 2)
        {
            if (LexTryParseString<float>(Parsed, *Args[1])) { DegPerHour = Parsed; }
            else
            {
                Warnings.Add(FString::Printf(TEXT("deg_per_hour '%s' is not a number — keeping %.3f"), *Args[1], Defaults->AzimuthDegPerHour));
            }
        }

        const RsThermalCommands::FSunDriverAttachResult Result = RsThermalCommands::AttachSunDriver(*World, *Subsys, Yaw, DegPerHour);
        if (Result.Outcome == RsThermalCommands::ESunDriverAttach::NoLight)
        {
            Ar.Logf(TEXT("SunDriver.Attach ERROR no actor in this world carries a UDirectionalLightComponent"));
            UE_LOG(LogThermalWorld, Warning,
                TEXT("rs.Thermal.SunDriver.Attach: no actor in this world carries a UDirectionalLightComponent"));
            return;
        }

        PrintSunAim(Result.Before, Ar, TEXT("before"));

        if (Result.Outcome == RsThermalCommands::ESunDriverAttach::AlreadyPresent)
        {
            Ar.Logf(TEXT("SunDriver.Attach: '%s' already carries a URsSunDriverComponent — left as is"), *Result.LightActor);
            UE_LOG(LogThermalWorld, Log,
                TEXT("rs.Thermal.SunDriver.Attach: '%s' already carries a URsSunDriverComponent — left as is"), *Result.LightActor);
        }
        else
        {
            for (const FString& W : Warnings)
            {
                Ar.Logf(TEXT("SunDriver.Attach WARNING %s"), *W);
                UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SunDriver.Attach: %s"), *W);
            }
            Ar.Logf(TEXT("SunDriver.Attach: added URsSunDriverComponent to '%s' (yaw_at_noon=%.3f, deg_per_hour=%.3f)"),
                *Result.LightActor, Result.YawAtSolarNoonDeg, Result.AzimuthDegPerHour);
            UE_LOG(LogThermalWorld, Log,
                TEXT("rs.Thermal.SunDriver.Attach: added URsSunDriverComponent to '%s' (yaw_at_noon=%.3f, deg_per_hour=%.3f)"),
                *Result.LightActor, Result.YawAtSolarNoonDeg, Result.AzimuthDegPerHour);
        }

        Ar.Logf(TEXT("SunDriver.Attach: disabled Actor tick on %d '*ThermalSun*' actor(s)"), Result.SilencedActors);
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.SunDriver.Attach: disabled Actor tick on %d '*ThermalSun*' actor(s)"), Result.SilencedActors);

        PrintSunAim(Result.After, Ar, TEXT("after"));
    }

    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdSunDriverAttach(
        TEXT("rs.Thermal.SunDriver.Attach"),
        TEXT("Add a transient URsSunDriverComponent to the first actor carrying a ")
        TEXT("UDirectionalLightComponent and disable Actor tick on every '*ThermalSun*' actor ")
        TEXT("so the Blueprint rig stops fighting it. Args: [yaw_at_solar_noon_deg] [azimuth_deg_per_hour]."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&ExecSunDriverAttach));

    /** Console command handler for `rs.Thermal.SunDriver.Detach`. Reverses Attach exactly:
     *  it re-enables Actor tick only on the actors THIS driver silenced. */
    static void ExecSunDriverDetach(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World)
        {
            Ar.Logf(TEXT("SunDriver.Detach ERROR no PIE world found"));
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SunDriver.Detach: no PIE world found"));
            return;
        }

        int32 Removed = 0;
        int32 Restored = 0;
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            TArray<URsSunDriverComponent*> Drivers;
            It->GetComponents<URsSunDriverComponent>(Drivers);
            for (URsSunDriverComponent* Driver : Drivers)
            {
                for (const TWeakObjectPtr<AActor>& Weak : Driver->SilencedActors)
                {
                    if (AActor* Silenced = Weak.Get()) { Silenced->SetActorTickEnabled(true); ++Restored; }
                }
                Driver->SilencedActors.Reset();
                Driver->UnbindFromThermalClock();
                It->RemoveInstanceComponent(Driver);
                Driver->DestroyComponent();
                ++Removed;
            }
        }

        Ar.Logf(TEXT("SunDriver.Detach: removed %d driver component(s); re-enabled Actor tick on %d actor(s) it had silenced"),
            Removed, Restored);
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.SunDriver.Detach: removed %d driver component(s); re-enabled Actor tick on %d actor(s) it had ")
            TEXT("silenced. The rig keeps whatever rotation the driver last set — the Blueprint re-aims it on its next tick."),
            Removed, Restored);

        ReportSunState(World, Ar, TEXT("detached"));
    }

    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdSunDriverDetach(
        TEXT("rs.Thermal.SunDriver.Detach"),
        TEXT("Remove every URsSunDriverComponent from this world and re-enable Actor tick on ")
        TEXT("the '*ThermalSun*' actors Attach silenced. Reverses rs.Thermal.SunDriver.Attach."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&ExecSunDriverDetach));

    /** Console command handler for `rs.Thermal.ColdStartLevels` (no args).
     *  Re-seeds every RELEASED thermal level at its current T_eq; pinned levels keep
     *  holding their pin. Used to take a clean per-hour steady snapshot during a
     *  diurnal sweep without resetting the recording frame counter (which
     *  SetFrameCounter(0) would). Thermal state is WORLD state (contract section 2), so
     *  this reaches every sensor's MID pools at once — there is nothing sensor-side
     *  left to reset. */
    static void ExecColdStartLevels(const TArray<FString>& /*Args*/, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ColdStartLevels: no PIE world found"));
            return;
        }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ColdStartLevels: no thermal world subsystem"));
            return;
        }
        Subsys->ColdStartLevels();
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdColdStartLevels(
        TEXT("rs.Thermal.ColdStartLevels"),
        TEXT("Cold-start every released thermal level so it re-seeds at its current ")
        TEXT("T_eq (pinned levels keep their pin). Use between set_time_of_day ")
        TEXT("setpoints to snapshot a diurnal sweep without touching the recording ")
        TEXT("frame counter."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecColdStartLevels));

    /** Console command handler for
     *  `rs.Thermal.DiurnalSpinup <target_h> [from_h=0] [step_s=300] [max_steps=2000]`. */
    static void ExecDiurnalSpinup(const TArray<FString>& Args, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.DiurnalSpinup: no PIE world found"));
            return;
        }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.DiurnalSpinup: subsystem not present in world"));
            return;
        }
        if (Args.Num() < 1)
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("rs.Thermal.DiurnalSpinup: needs <target_h> [from_h] [step_s] [max_steps]"));
            return;
        }
        const float TargetH  = FCString::Atof(*Args[0]);
        const float FromH    = (Args.Num() >= 2) ? FCString::Atof(*Args[1]) : 0.0f;
        const float StepS    = (Args.Num() >= 3) ? FCString::Atof(*Args[2]) : 300.0f;
        const int32 MaxSteps = (Args.Num() >= 4) ? FCString::Atoi(*Args[3]) : 2000;
        const FThermalSolveReport Report = Subsys->DiurnalSpinup(TargetH, FromH, StepS, MaxSteps);
        // A refusal (an outside owner holds the clock, ADR-0037) is FIRST: it also reports
        // Components == 0, and the "nothing to solve" line below would then blame the registry.
        // DiurnalSpinup has already logged the refusal as an Error.
        if (!Report.Refusal.IsEmpty()) { return; }
        if (Report.Components == 0)
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("rs.Thermal.DiurnalSpinup: no dynamic components or levels (none registered, or all skip-dynamics/directional) — nothing to solve"));
            return;
        }
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.DiurnalSpinup converged=%s in %d ODE step(s) over %d component(s)+level(s)"),
            Report.bConverged ? TEXT("true") : TEXT("false"), Report.Iterations, Report.Components);
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdDiurnalSpinup(
        TEXT("rs.Thermal.DiurnalSpinup"),
        TEXT("Cold-start every dynamic component at the from-hour air temperature, then ")
        TEXT("march the ODE forward (advancing the diurnal clock) to the target hour — ")
        TEXT("carries thermal-mass lag, unlike SolveSteadyState. ")
        TEXT("Args: <target_h> [from_h=0] [internal_step_s=300] [max_steps=2000]."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecDiurnalSpinup));

    /** Console command handler for `rs.Thermal.DumpEnv` (no args) — logs every registered
     *  AWeatherEnvironmentVolume and, per registered thermal component, the resolved environment
     *  + which volume(s) contain it. Use to debug "my env volume isn't taking effect" (common
     *  causes: ClimateProfile not set on the volume, or the component's location not inside the
     *  volume's brush). (M3.10.7 follow-up.) */
    static void ExecDumpEnv(const TArray<FString>& /*Args*/, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.DumpEnv: no PIE world found")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.DumpEnv: subsystem not present in world")); return; }
        Subsys->DumpEnvironmentDiagnostics();
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdDumpEnv(
        TEXT("rs.Thermal.DumpEnv"),
        TEXT("Log every registered AWeatherEnvironmentVolume (name / ClimateProfile / bUnbound / ")
        TEXT("Priority / bounds) and, per registered thermal component, the resolved environment ")
        TEXT("+ which volume(s) contain its location. For debugging env volumes that don't apply."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecDumpEnv));

    /** Console command handler for `rs.Thermal.SetSourceEnabled <ActorName> <true|false>`
     *  — toggles `bSourceEnabled` on the thermal component of any registered source whose owner's
     *  ADR-0024 name (RS_Name tag, else FName) matches. Triggers the M3.10.8 R11 warm-up (false→true) or cool-down (true→
     *  false) ramp toward the new target. */
    static void ExecSetSourceEnabled(const TArray<FString>& Args, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SetSourceEnabled: no PIE world found")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SetSourceEnabled: subsystem not present")); return; }
        if (Args.Num() < 2)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SetSourceEnabled: needs <ActorName> <true|false> (ADR-0024 name: RS_Name tag, else FName)"));
            return;
        }
        const FString Target = Args[0].TrimStartAndEnd();
        const FString ValRaw = Args[1].TrimStartAndEnd().ToLower();
        bool bEnable;
        if      (ValRaw == TEXT("true")  || ValRaw == TEXT("1") || ValRaw == TEXT("yes") || ValRaw == TEXT("on"))  { bEnable = true;  }
        else if (ValRaw == TEXT("false") || ValRaw == TEXT("0") || ValRaw == TEXT("no")  || ValRaw == TEXT("off")) { bEnable = false; }
        else { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.SetSourceEnabled: '%s' not recognised (use true|false|1|0)"), *ValRaw); return; }
        const int32 Hits = Subsys->SetSourceEnabledByName(Target, bEnable);
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.SetSourceEnabled '%s' -> %s  (%d source(s) matched)"),
            *Target, bEnable ? TEXT("true") : TEXT("false"), Hits);
    }

    /** Console command handler for `rs.Stage.ClearAll [bStripTags=true] [SkipName ...]` — wipes
     *  every UThermalObjectComponent + UThermalOccluderComponent + sensor component (anything
     *  implementing ISensorInterface) off all actors in the world, except those whose ADR-0024
     *  name (RS_Name tag, else FName) matches any of the trailing args. Default opts in to all three layers (scene +
     *  sensors + occluders); deeper-grained control is via the BP-callable
     *  ClearAllStageAuthoring(...) directly. (M3.10.x stage harness, generalised from #87.) */
    static void ExecClearAll(const TArray<FString>& Args, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Stage.ClearAll: no PIE world found")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Stage.ClearAll: subsystem not present")); return; }

        // First arg (if present and parses bool-ish) = bStripTags; trailing args = skip names.
        bool bStripTags = true;
        TArray<FString> Skip;
        if (Args.Num() >= 1)
        {
            const FString A0 = Args[0].TrimStartAndEnd().ToLower();
            if      (A0 == TEXT("true")  || A0 == TEXT("1") || A0 == TEXT("yes") || A0 == TEXT("on"))  { bStripTags = true;  }
            else if (A0 == TEXT("false") || A0 == TEXT("0") || A0 == TEXT("no")  || A0 == TEXT("off")) { bStripTags = false; }
            else
            {
                // Not bool-ish — treat it (and all subsequent args) as skip names.
                Skip.Add(Args[0]);
            }
            for (int32 i = 1; i < Args.Num(); ++i) { Skip.Add(Args[i]); }
        }
        const int32 N = Subsys->ClearAllStageAuthoring(/*bThermalScene=*/true, /*bSensors=*/true,
                                                       /*bOccluders=*/true, bStripTags, Skip);
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Stage.ClearAll(bStripTags=%s, skip=[%s]) -> %d component(s) destroyed."),
            bStripTags ? TEXT("true") : TEXT("false"),
            *FString::Join(Skip, TEXT(", ")), N);
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdClearAll(
        TEXT("rs.Stage.ClearAll"),
        TEXT("Wipe stage-authored state (thermal components + sensor components + occluders) off ")
        TEXT("every actor — and, with bStripTags=true [default], also strip `RS_Thermal*` tags. ")
        TEXT("Use to reset between stage tests or to flip from editor-authored to tag-driven setup. ")
        TEXT("Args: [bStripTags=true] [SkipName ...] — matched case-insensitively against each actor's ADR-0024 ")
        TEXT("name (RS_Name tag, else FName), never its editor label. For per-layer control, call ")
        TEXT("ClearAllStageAuthoring directly from BP/Python."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecClearAll));

    static FAutoConsoleCommandWithWorldAndArgs CCmdSetSourceEnabled(
        TEXT("rs.Thermal.SetSourceEnabled"),
        TEXT("Toggle bSourceEnabled on a held-temp source by its ADR-0024 name (RS_Name tag, else FName) — ")
        TEXT("triggers the M3.10.8 warm-up (false→true) or cool-down (true→false) relaxation toward the new target. ")
        TEXT("Args: <ActorName> <true|false>."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecSetSourceEnabled));

    /** Console command handler for `rs.Thermal.ProbeBakeCost [N=128] [ExtentCm=20000]` — ADR-0017
     *  condition 2. Times N×N GetEnvironmentAt() over a grid to verify the per-texel env-field bake
     *  cost is negligible in the headless loop (Emissary check before building the bake). */
    static void ExecProbeBakeCost(const TArray<FString>& Args, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeBakeCost: no PIE world found")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeBakeCost: subsystem not present")); return; }
        const int32 N        = (Args.Num() >= 1) ? FMath::Clamp(FCString::Atoi(*Args[0]), 8, 1024) : 128;
        const float ExtentCm = (Args.Num() >= 2) ? FMath::Max(FCString::Atof(*Args[1]), 1000.0f) : 20000.0f;
        const double T0 = FPlatformTime::Seconds();
        const FVector Center = Subsys->ProbeEnvironmentGrid(N, ExtentCm);
        const double DtMs = (FPlatformTime::Seconds() - T0) * 1000.0;
        const int32 Calls = N * N;
        const double PerCall_us = (DtMs * 1000.0) / FMath::Max(Calls, 1);
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.ProbeBakeCost: N=%d (%d calls) extent=%.0fcm centre=%s -> %.2f ms total, "
                 "%.3f us/call. Projected 128^2 bake = %.2f ms/capture; 30-capture run = %.1f ms."),
            N, Calls, ExtentCm, *Center.ToString(), DtMs, PerCall_us,
            PerCall_us * 16384.0 / 1000.0, PerCall_us * 16384.0 * 30.0 / 1000.0);
    }

    /** Console command handler for `rs.Thermal.ProbeEnvAt <x> <y> <z>` — point-query GetEnvironmentAt
     *  at a world location and log the resolved air temp + emergent precip phase. Used to verify a
     *  climate field resolves as authored (e.g. an altitude-banded climate reads warm low / cold high
     *  — ADR-0018 S11). Runs in -game so the volume stack is registered. */
    static void ExecProbeEnvAt(const TArray<FString>& Args, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeEnvAt: no world")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeEnvAt: subsystem not present")); return; }
        if (Args.Num() < 3) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeEnvAt: needs <x> <y> <z>")); return; }
        const FVector P(FCString::Atof(*Args[0]), FCString::Atof(*Args[1]), FCString::Atof(*Args[2]));
        const FThermalEnvironment E = Subsys->GetEnvironmentAt(P);
        const TCHAR* Phase = (E.PrecipitationType == EPrecipitationType::Rain)  ? TEXT("Rain")
                           : (E.PrecipitationType == EPrecipitationType::Snow)  ? TEXT("Snow") : TEXT("Clear");
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.ProbeEnvAt (%.0f,%.0f,%.0f): airTemp=%.2f°C precipIntensity=%.2f -> phase=%s"),
            P.X, P.Y, P.Z, E.AirTemperature_C, E.PrecipitationIntensity, Phase);
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbeEnvAt(
        TEXT("rs.Thermal.ProbeEnvAt"),
        TEXT("Point-query GetEnvironmentAt at <x> <y> <z>: logs resolved air temp + emergent precip phase ")
        TEXT("(verifies a climate field resolves as authored). Args: <x> <y> <z>."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbeEnvAt));

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbeBakeCost(
        TEXT("rs.Thermal.ProbeBakeCost"),
        TEXT("ADR-0017 cond-2: time N×N GetEnvironmentAt over a grid to measure the env-field bake ")
        TEXT("cost. Args: [N=128] [ExtentCm=20000]."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbeBakeCost));

    /** Console command handler for `rs.Thermal.ProbeFrontWeight <name>` — ADR-0018 slice 2b OBB
     *  residual. Queries a bounded volume's GetSpatialWeight directly against its REAL authored brush
     *  (orientation-agnostic: samples from the brush bbox centre OUTWARD along the actor's own local
     *  axes, so it works for a thin/diagonal cell). Logs ContainsPoint + the weight profile so we can
     *  confirm 1 inside → ramp across BlendRadius → 0 beyond on a genuine brush (the soft-edge path the
     *  ProbeSoftEdge math probe could not exercise without a usable brush). Arg: the volume's
     *  ADR-0024 name (RS_Name tag, else FName) — never its editor label. */
    static void ExecProbeFrontWeight(const TArray<FString>& Args, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World || Args.Num() < 1) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeFrontWeight: needs <name> + a world")); return; }
        const FString Want = Args[0].TrimStartAndEnd();
        AWeatherEnvironmentVolume* Vol = nullptr;
        for (TActorIterator<AWeatherEnvironmentVolume> It(World); It; ++It)
        {
            if (!RS::Thermal::MakeActorKeyName(*It).ToString().Equals(Want, ESearchCase::IgnoreCase)) { continue; }
            if (Vol)
            {
                // Two volumes sharing one RS_Name: probing the first iterated would be an arbitrary
                // pick — refuse and name both, as set_environment and find_sensor do.
                UE_LOG(LogThermalWorld, Warning,
                    TEXT("rs.Thermal.ProbeFrontWeight: '%s' is ambiguous — volumes '%s' and '%s' share that ADR-0024 name. Give each a distinct RS_Name tag; nothing probed."),
                    *Want, *Vol->GetPathName(), *It->GetPathName());
                return;
            }
            Vol = *It;
        }
        if (!Vol) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeFrontWeight: no volume whose ADR-0024 name (RS_Name tag, else FName) is '%s'"), *Want); return; }

        const FBox B = Vol->GetComponentsBoundingBox(true);
        const FVector C = B.GetCenter();
        const FTransform Xf = Vol->GetActorTransform();
        const FVector Fwd = Xf.GetUnitAxis(EAxis::X), Rgt = Xf.GetUnitAxis(EAxis::Y);
        const float Blend = Vol->BlendRadius_cm;
        // Local half-extents along the brush's own axes (project the world AABB extent — conservative).
        const FVector Ext = B.GetExtent();
        const float HalfFwd = FMath::Abs(Fwd.X)*Ext.X + FMath::Abs(Fwd.Y)*Ext.Y;   // generous reach along forward
        UE_LOG(LogThermalWorld, Log, TEXT("rs.Thermal.ProbeFrontWeight '%s': bboxC=(%.0f,%.0f,%.0f) ext=(%.0f,%.0f,%.0f) blend=%.0f | ContainsPoint(C)=%d w(C)=%.2f"),
            *Want, C.X, C.Y, C.Z, Ext.X, Ext.Y, Ext.Z, Blend, Vol->ContainsPoint(C) ? 1 : 0, Vol->GetSpatialWeight(C));
        // Sweep along the brush's RIGHT axis (the thin axis of a strip cell) from centre outward —
        // the most likely axis to cross a soft edge cleanly.
        for (float k = 0.0f; k <= 1.6f; k += 0.2f)
        {
            const FVector P = C + Rgt * (HalfFwd * k);   // step by fractions of the reach
            UE_LOG(LogThermalWorld, Log, TEXT("  +Rgt k=%.1f (d=%.0f): contains=%d weight=%.3f"),
                k, HalfFwd * k, Vol->ContainsPoint(P) ? 1 : 0, Vol->GetSpatialWeight(P));
        }
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbeFrontWeight(
        TEXT("rs.Thermal.ProbeFrontWeight"),
        TEXT("ADR-0018 slice 2b: query a bounded volume's GetSpatialWeight against its real brush ")
        TEXT("(1 inside → ramp across BlendRadius → 0). Arg: the volume's ADR-0024 name (RS_Name tag, else FName)."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbeFrontWeight));

    /** Console command handler for `rs.Thermal.ProbeClimateField` — ADR-0018 / M3.10.14 slice 1
     *  standalone positive control. Builds a TRANSIENT 2-band UBandedClimateProfile in code
     *  (warm band at X<0, cold band at X≥0, distinct fallback elsewhere), installs it as the
     *  bedrock DefaultClimateProfile, queries GetEnvironmentAt at three world positions, logs the
     *  resolved air temperature at each, then RESTORES the prior profile. Proves the climate-field
     *  seam reads a different environment per world position WITHOUT requiring an authored asset
     *  (prove the mechanism standalone; a positive control, not an ambiguous null). */
    static void ExecProbeClimateField(const TArray<FString>& /*Args*/, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeClimateField: no PIE world found")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeClimateField: subsystem not present")); return; }

        // Two band profiles + a distinct fallback on the banded asset itself. Range=0 ⇒ air temp is
        // exactly the mean regardless of time of day (deterministic, TOD-independent assertion).
        auto MakeConst = [](float MeanC) -> UThermalClimateProfile*
        {
            UThermalClimateProfile* P = NewObject<UThermalClimateProfile>(GetTransientPackage());
            P->AirTemperatureMean_C     = MeanC;
            P->AirTemperatureRange_C    = 0.0f;
            return P;
        };
        UBandedClimateProfile* Banded = NewObject<UBandedClimateProfile>(GetTransientPackage());
        Banded->AirTemperatureMean_C     = 20.0f;   // own fallback (no band matched)
        Banded->AirTemperatureRange_C    = 0.0f;
        FClimateBand Warm; Warm.Region = FBox(FVector(-100000, -100000, -100000), FVector(0, 100000, 100000)); Warm.Profile = MakeConst(5.0f);
        FClimateBand Cold; Cold.Region = FBox(FVector(0, -100000, -100000), FVector(100000, 100000, 100000));   Cold.Profile = MakeConst(35.0f);
        Banded->Bands.Add(Warm);
        Banded->Bands.Add(Cold);

        // Install the banded profile at EVERY level GetEnvironmentAt reads: the bedrock
        // DefaultClimateProfile AND every contributing AWeatherEnvironmentVolume's ClimateProfile.
        // A real scene authors the climate field on the unbound climate volume (which dictates over
        // the bedrock in the priority loop), so swapping only DefaultClimateProfile is masked by any
        // unbound volume — query then reads the scene's ambient, not the banded field. Swapping all
        // contributing profiles makes the test scene-independent: whichever volume wins, it now
        // resolves the banded field, so AirTemperature_C == the band's air temp at the query point
        // (air temp has no bOverride_* punch-through — it comes only from the climate profile).
        UThermalClimateProfile* SavedDefault = Subsys->DefaultClimateProfile;
        Subsys->DefaultClimateProfile = Banded;
        TArray<TPair<AWeatherEnvironmentVolume*, UThermalClimateProfile*>> SavedVolProfiles;
        for (TActorIterator<AWeatherEnvironmentVolume> It(World); It; ++It)
        {
            SavedVolProfiles.Emplace(*It, (*It)->ClimateProfile);
            (*It)->ClimateProfile = Banded;
        }

        const float TWarm = Subsys->GetEnvironmentAt(FVector(-5000, 0, 0)).AirTemperature_C;   // warm band → 5
        const float TCold = Subsys->GetEnvironmentAt(FVector( 5000, 0, 0)).AirTemperature_C;    // cold band → 35
        const float TFall = Subsys->GetEnvironmentAt(FVector( 500000, 0, 0)).AirTemperature_C;  // no band → 20 fallback

        for (const TPair<AWeatherEnvironmentVolume*, UThermalClimateProfile*>& P : SavedVolProfiles)
        {
            if (P.Key) { P.Key->ClimateProfile = P.Value; }
        }
        Subsys->DefaultClimateProfile = SavedDefault;
        UE_LOG(LogThermalWorld, Log, TEXT("rs.Thermal.ProbeClimateField: swapped %d volume profile(s) + bedrock for the probe (restored)."), SavedVolProfiles.Num());

        const bool bPass = FMath::IsNearlyEqual(TWarm, 5.0f, 0.01f)
                        && FMath::IsNearlyEqual(TCold, 35.0f, 0.01f)
                        && FMath::IsNearlyEqual(TFall, 20.0f, 0.01f);
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.ProbeClimateField: warm(X=-5000)=%.2f°C (exp 5), cold(X=+5000)=%.2f°C (exp 35), ")
            TEXT("fallback(X=+500000)=%.2f°C (exp 20) -> %s"),
            TWarm, TCold, TFall, bPass ? TEXT("PASS") : TEXT("FAIL"));
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbeClimateField(
        TEXT("rs.Thermal.ProbeClimateField"),
        TEXT("ADR-0018/M3.10.14 slice 1: build a transient 2-band UBandedClimateProfile, query ")
        TEXT("GetEnvironmentAt at three world positions, assert per-position air temp. No args."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbeClimateField));

    /** Console command handler for `rs.Thermal.ProbeInherit` — ADR-0018 Cond 4 / M3.10.14 slice 2a
     *  standalone positive control for dictate-by-default + inherit-by-flag. Sets the bedrock
     *  (outer) to a constant 10 °C and one contributing volume's profile to a constant 30 °C, with
     *  all other volumes neutralised. Queries air temp with bInherit_AirTemperature OFF (the volume
     *  DICTATES → 30) then ON (it FALLS BACK to the outer bedrock → 10). Restores all state. Proves
     *  the snow-line enabler — a volume can dictate its bundle yet inherit air temp — without an
     *  authored asset. */
    static void ExecProbeInherit(const TArray<FString>& /*Args*/, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeInherit: no PIE world found")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeInherit: subsystem not present")); return; }

        auto MakeConst = [](float MeanC) -> UThermalClimateProfile*
        {
            UThermalClimateProfile* P = NewObject<UThermalClimateProfile>(GetTransientPackage());
            P->AirTemperatureMean_C     = MeanC;
            P->AirTemperatureRange_C    = 0.0f;   // air temp == mean, TOD-independent
            return P;
        };

        // Save & neutralise every volume (no dictation, no inherit) so only the chosen test volume
        // dictates over the bedrock; pick an unbound volume if present (contributes everywhere).
        struct FSavedVol { AWeatherEnvironmentVolume* V; UThermalClimateProfile* P; bool bIA; bool bIS; };
        TArray<FSavedVol> SavedVols;
        AWeatherEnvironmentVolume* TestVol = nullptr;
        for (TActorIterator<AWeatherEnvironmentVolume> It(World); It; ++It)
        {
            AWeatherEnvironmentVolume* V = *It;
            SavedVols.Add({ V, V->ClimateProfile, V->bInherit_AirTemperature, V->bInherit_Sky });
            V->ClimateProfile = nullptr;
            V->bInherit_AirTemperature = false;
            V->bInherit_Sky = false;
            if (V->bUnbound && !TestVol) { TestVol = V; }
        }
        if (!TestVol && SavedVols.Num() > 0) { TestVol = SavedVols[0].V; }  // fallback: any volume

        UThermalClimateProfile* SavedDefault = Subsys->DefaultClimateProfile;
        Subsys->DefaultClimateProfile = MakeConst(10.0f);   // outer / bedrock = 10 °C

        float TDictate = NAN, TInherit = NAN;
        if (TestVol)
        {
            TestVol->ClimateProfile = MakeConst(30.0f);     // this volume dictates 30 °C
            const FVector Q = TestVol->bUnbound ? FVector::ZeroVector : TestVol->GetActorLocation();
            TestVol->bInherit_AirTemperature = false;
            TDictate = Subsys->GetEnvironmentAt(Q).AirTemperature_C;   // dictate → 30
            TestVol->bInherit_AirTemperature = true;
            TInherit = Subsys->GetEnvironmentAt(Q).AirTemperature_C;   // inherit → 10 (outer)
        }

        // Restore.
        for (const FSavedVol& S : SavedVols)
        {
            if (S.V) { S.V->ClimateProfile = S.P; S.V->bInherit_AirTemperature = S.bIA; S.V->bInherit_Sky = S.bIS; }
        }
        Subsys->DefaultClimateProfile = SavedDefault;

        if (!TestVol)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeInherit: no AWeatherEnvironmentVolume to test."));
            return;
        }
        const bool bPass = FMath::IsNearlyEqual(TDictate, 30.0f, 0.01f) && FMath::IsNearlyEqual(TInherit, 10.0f, 0.01f);
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.ProbeInherit: dictate(flag off)=%.2f°C (exp 30), inherit(flag on)=%.2f°C (exp 10) -> %s"),
            TDictate, TInherit, bPass ? TEXT("PASS") : TEXT("FAIL"));
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbeInherit(
        TEXT("rs.Thermal.ProbeInherit"),
        TEXT("ADR-0018 Cond 4 / M3.10.14 slice 2a: bedrock 10°C + a volume dictating 30°C; assert ")
        TEXT("air temp = 30 (inherit off) then 10 (inherit on, falls back to outer). No args."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbeInherit));

    /** Console command handler for `rs.Thermal.ProbeSoftEdge` — ADR-0018 Cond 1 / M3.10.14 slice 2b
     *  standalone positive control for the soft-edge blend. Two algorithm checks, no geometry:
     *   (1) LerpEnvironment blends DRIVERS and the derived sky temp is recomputed on the blended
     *       drivers — NOT the lerp of the two collapsed sky-temp products (the silent signed error).
     *       Both sides are `Fixed` (so the check is about the BLEND, not about ADR-0030's humidity
     *       form): A air 10 / clear-sky -10 / cloud 0;  B air 30 / clear-sky -30 / cloud 1. At
     *       t=0.5 the blended drivers are air 20 / clear-sky -20 / cloud 0.5, and ResolveSky on
     *       those gives ε_clear = (253.15/293.15)^4 = 0.5561, ε = 0.5561 + 0.4439·0.5·0.7836 =
     *       0.7300, sky = 0.7300^¼·293.15 − 273.15 = -2.18 °C. The WRONG product-lerp resolves each
     *       side first (A clear: -10.0; B overcast at air 30: +19.89) and lerps them: +4.95. We
     *       assert correct≈-2.18 AND correct≠wrong.
     *   (2) EdgeWeightFromDistanceOutside ramp: 1 at the surface, 0.5 at half radius, 0 at/após the
     *       radius, 0 for a hard edge (BlendRadius 0).
     *  GetSpatialWeight's OBB distance needs a real brush → exercised by S11 (slice 5), named as the
     *  residual. (prove the algorithm standalone.) */
    static void ExecProbeSoftEdge(const TArray<FString>& /*Args*/, UWorld* /*World*/)
    {
        // Part 1 — drivers-blended, derived-recomputed (Cond 1).
        FThermalEnvironment A; A.AirTemperature_C = 10.0f; A.SkyTemperature_C = -10.0f; A.CloudCover = 0.0f;
        FThermalEnvironment B; B.AirTemperature_C = 30.0f; B.SkyTemperature_C = -30.0f; B.CloudCover = 1.0f;
        A.ClearSkyModel = EClearSkyModel::Fixed;   // both sides Fixed: this probe is about the BLEND,
        B.ClearSkyModel = EClearSkyModel::Fixed;   // not about ADR-0030's humidity form.
        const FThermalEnvironment M = UThermalWorldSubsystem::LerpEnvironment(A, B, 0.5f);
        // Mirror the end-of-GetEnvironmentAt sky resolve on the blended drivers (the derived recompute).
        auto Resolve = [](const FThermalEnvironment& E)
        {
            return RS::Thermal::ResolveSky(
                { E.AirTemperature_C, E.Humidity_pct, E.CloudCover, 0.0f,
                  E.ClearSkyModel, E.SkyTemperature_C })
                   .SkyTemperature_C;
        };
        const float SkyDerived = Resolve(M);
        // The wrong way: derive each side first, then lerp the products.
        const float SkyProductLerp = FMath::Lerp(Resolve(A), Resolve(B), 0.5f);
        const bool bP1 = FMath::IsNearlyEqual(M.AirTemperature_C, 20.0f, 0.01f)
                      && FMath::IsNearlyEqual(M.CloudCover, 0.5f, 0.01f)
                      && FMath::IsNearlyEqual(SkyDerived, -2.18f, 0.05f)
                      && !FMath::IsNearlyEqual(SkyDerived, SkyProductLerp, 0.5f);   // must DIFFER from product-lerp

        // Part 2 — edge-weight ramp.
        const float W0 = AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(0.0f,   100.0f);  // 1
        const float Wh = AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(50.0f,  100.0f);  // 0.5
        const float Wr = AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(100.0f, 100.0f);  // 0
        const float Wb = AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(200.0f, 100.0f);  // 0
        const float Whard = AWeatherEnvironmentVolume::EdgeWeightFromDistanceOutside(10.0f, 0.0f);  // 0 (hard)
        const bool bP2 = FMath::IsNearlyEqual(W0, 1.0f, 0.01f) && FMath::IsNearlyEqual(Wh, 0.5f, 0.01f)
                      && FMath::IsNearlyEqual(Wr, 0.0f, 0.01f) && FMath::IsNearlyEqual(Wb, 0.0f, 0.01f)
                      && FMath::IsNearlyEqual(Whard, 0.0f, 0.01f);

        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.ProbeSoftEdge: blend air=%.2f (exp 20) cloud=%.2f (exp 0.5) skyDerived=%.2f (exp -2.18; ")
            TEXT("product-lerp WRONG=%.2f); ramp[0,half,R,2R,hard]=%.2f/%.2f/%.2f/%.2f/%.2f -> %s"),
            M.AirTemperature_C, M.CloudCover, SkyDerived, SkyProductLerp, W0, Wh, Wr, Wb, Whard,
            (bP1 && bP2) ? TEXT("PASS") : TEXT("FAIL"));
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbeSoftEdge(
        TEXT("rs.Thermal.ProbeSoftEdge"),
        TEXT("ADR-0018 Cond 1 / M3.10.14 slice 2b: assert LerpEnvironment blends drivers + recomputes ")
        TEXT("derived sky temp (≠ product-lerp), and the edge-weight ramp. No args."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbeSoftEdge));

    /** Console command handler for `rs.Thermal.ProbePrecipPhase` — ADR-0018 slice 3 / Cond 2/9/11
     *  standalone positive control for the emergent precip phase (prove the algorithm
     *  with no scene). Drives DerivePrecipitationPhase directly across the cases and asserts the
     *  snow-line lands at the 0 °C datum:
     *    presence + warm (+5)  → Rain;  presence + cold (−5) → Snow;  +0.01/−0.01 straddle 0 °C →
     *    Rain/Snow (the line); nothing falling, cold or warm → Clear. It also computes the WRONG geometric/authored-phase answer (always-Rain,
     *    ignoring temp) and asserts it DIFFERS on the cold case — a sharper proof than a bare value
     *    (the ProbeSoftEdge lesson). */
    static void ExecProbePrecipPhase(const TArray<FString>& /*Args*/, UWorld* /*World*/)
    {
        using EP = EPrecipitationType;
        auto Phase = [](float I, float Air) { return UThermalWorldSubsystem::DerivePrecipitationPhase(I, Air); };

        const EP RainWarm = Phase(5.0f,  5.0f);   // precip + warm  → Rain
        const EP SnowCold = Phase(5.0f, -5.0f);   // precip + cold  → Snow
        const EP JustWarm = Phase(2.0f,  0.01f);  // straddle just above 0 → Rain
        const EP JustCold = Phase(2.0f, -0.01f);  // straddle just below 0 → Snow
        const EP Nothing  = Phase(0.0f, -5.0f);   // nothing falling, cold → Clear (NOT Snow)
        const EP NoneWarm = Phase(0.0f,  5.0f);   // nothing falling, warm → Clear (NOT Rain)

        const bool bPass = RainWarm == EP::Rain && SnowCold == EP::Snow
                        && JustWarm == EP::Rain && JustCold == EP::Snow
                        && Nothing  == EP::Clear && NoneWarm == EP::Clear
                        && SnowCold != EP::Rain;   // emergent ≠ the wrong always-Rain (temp ignored)

        auto Name = [](EP P) { switch (P) { case EP::Rain: return TEXT("Rain"); case EP::Snow: return TEXT("Snow");
                                            default: return TEXT("Clear"); } };
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.ProbePrecipPhase: warm=%s (exp Rain) cold=%s (exp Snow) line[+.01/-.01]=%s/%s ")
            TEXT("(exp Rain/Snow) none cold/warm=%s/%s (exp Clear/Clear) -> %s"),
            Name(RainWarm), Name(SnowCold), Name(JustWarm), Name(JustCold), Name(Nothing), Name(NoneWarm),
            bPass ? TEXT("PASS") : TEXT("FAIL"));
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbePrecipPhase(
        TEXT("rs.Thermal.ProbePrecipPhase"),
        TEXT("ADR-0018 slice 3 / Cond 2/9/11: assert emergent rain↔snow keys off air temp at the ")
        TEXT("0 °C datum, clear is empty. No args."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbePrecipPhase));

    /** Console command handler for `rs.Thermal.ProbeBakeDivergence` — ADR-0018 slice 4 / Cond 5+8
     *  divergence guard for the bake memo. The hazard: two texels with genuinely DIFFERENT
     *  ComputeEnvFieldTexel results share a memo key → the cache returns one's result for the other
     *  (a baked texel diverges from a direct GetEnvironmentAt+resolve). The old 4-field key omitted
     *  solar/convection/wind, so two envs differing only in solar collided. This probe builds envs
     *  spanning the real transitions (a CONVECTION gradient, the 0 °C snow-line) with phase SYNTHESISED
     *  the production way (DerivePrecipitationPhase), then asserts: (1) envs whose texels differ get
     *  DISTINCT BakeMemoKeys (no false sharing); (2) envs within one coarse bucket DO share (the
     *  relaxation stays bounded — the RPC-timeout guard); (3) the OLD key WOULD have collided where the
     *  new one doesn't (computed alongside — the ProbeSoftEdge "show the wrong answer too" lesson). The
     *  discriminating field is CONVECTION (feeds the wet-bulb W_env), the one the old key really omitted
     *  — NOT solar, whose texel consumer is dead in v1 (see BakeMemoKey). */
    static void ExecProbeBakeDivergence(const TArray<FString>& /*Args*/, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        UThermalWorldSubsystem* Subsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.ProbeBakeDivergence: subsystem not present")); return; }

        auto MakeEnv = [](float Air, float Conv, float RH) -> FThermalEnvironment
        {
            FThermalEnvironment E;
            E.AirTemperature_C = Air; E.ConvectionCoefficient_W_per_m2K = Conv; E.Humidity_pct = RH;
            E.PrecipitationIntensity = 5.0f;   // precip present (so phase is Rain/Snow, not Clear)
            E.PrecipitationType = UThermalWorldSubsystem::DerivePrecipitationPhase(
                E.PrecipitationIntensity, E.AirTemperature_C);   // synth the production way
            return E;
        };
        // The old (pre-slice-4) bit-pack key — phase+intensity+air+humidity only, no convection.
        // Recomputed here purely to PROVE the divergence it caused is now gone.
        auto OldKey = [](const FThermalEnvironment& E) -> uint32
        {
            uint32 K = static_cast<uint32>(E.PrecipitationType) & 0x7u;
            K |= (static_cast<uint32>(FMath::Clamp(E.PrecipitationIntensity * 10.0f, 0.0f, 1023.0f))) << 3;
            K |= (static_cast<uint32>(FMath::Clamp((E.AirTemperature_C + 100.0f) * 4.0f, 0.0f, 4095.0f))) << 13;
            K |= (static_cast<uint32>(FMath::Clamp(E.Humidity_pct, 0.0f, 100.0f))) << 25;
            return K;
        };
        const FThermalEnvironment A  = MakeEnv( 5.0f,  5.0f, 50.0f);  // Rain, warm, low convection
        const FThermalEnvironment B  = MakeEnv( 5.0f, 25.0f, 50.0f);  // Rain, warm, HIGH convection (old key collided with A)
        const FThermalEnvironment C  = MakeEnv(-1.0f,  5.0f, 50.0f);  // Snow (across the 0 °C snow-line from A)
        const FThermalEnvironment A2 = MakeEnv( 5.05f, 5.0f, 50.0f);  // Rain, within A's 0.25 °C air bucket

        const UThermalWorldSubsystem::FEnvFieldTexel TA  = Subsys->ComputeEnvFieldTexel(A);
        const UThermalWorldSubsystem::FEnvFieldTexel TB  = Subsys->ComputeEnvFieldTexel(B);
        const UThermalWorldSubsystem::FEnvFieldTexel TC  = Subsys->ComputeEnvFieldTexel(C);

        const bool bConvDiffersInResult = !FMath::IsNearlyEqual(TA.WetTargetC, TB.WetTargetC, 0.05f);
        const bool bNewKeySplitsConv    = UThermalWorldSubsystem::BakeMemoKey(A) != UThermalWorldSubsystem::BakeMemoKey(B);
        const bool bOldKeyCollidedConv  = OldKey(A) == OldKey(B);                  // the bug, shown
        const bool bPhaseSplit          = (TA.bHasClamp != TC.bHasClamp)           // Rain (no clamp) vs Snow (clamp)
                                       && (UThermalWorldSubsystem::BakeMemoKey(A) != UThermalWorldSubsystem::BakeMemoKey(C));
        const bool bBucketShares        = UThermalWorldSubsystem::BakeMemoKey(A) == UThermalWorldSubsystem::BakeMemoKey(A2);

        // (1) convection must change the result AND now split the key (no false sharing); (2) the OLD key
        // must be shown to have collided (proves the probe has teeth); (3) phase split; (4) bucket sharing kept.
        const bool bPass = bConvDiffersInResult && bNewKeySplitsConv && bOldKeyCollidedConv
                        && bPhaseSplit && bBucketShares;
        UE_LOG(LogThermalWorld, Log,
            TEXT("rs.Thermal.ProbeBakeDivergence: conv A.wet=%.2f B.wet=%.2f (differ=%d) newKeySplits=%d ")
            TEXT("oldKeyCollided=%d | phaseSplit(Rain≠Snow clamp)=%d | bucketShares(A≈A2)=%d -> %s"),
            TA.WetTargetC, TB.WetTargetC, bConvDiffersInResult ? 1 : 0, bNewKeySplitsConv ? 1 : 0,
            bOldKeyCollidedConv ? 1 : 0, bPhaseSplit ? 1 : 0, bBucketShares ? 1 : 0,
            bPass ? TEXT("PASS") : TEXT("FAIL"));
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdProbeBakeDivergence(
        TEXT("rs.Thermal.ProbeBakeDivergence"),
        TEXT("ADR-0018 slice 4 / Cond 5+8: assert the bake memo key splits on solar + phase (no false ")
        TEXT("cache sharing), keeps within-bucket sharing, and that the OLD key collided. No args."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecProbeBakeDivergence));

    /** Console command handler for `rs.Thermal.DumpSurfaceConditions` — logs every registered
     *  UThermalObjectComponent's resolved TArray<FSurfaceCondition>. R14 / M3.10.12. */
    static void ExecDumpSurfaceConditions(const TArray<FString>& /*Args*/, UWorld* World)
    {
        World = ResolveThermalCommandWorld(World);
        if (!World) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.DumpSurfaceConditions: no PIE world found")); return; }
        UThermalWorldSubsystem* Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsys) { UE_LOG(LogThermalWorld, Warning, TEXT("rs.Thermal.DumpSurfaceConditions: subsystem not present in world")); return; }
        Subsys->DumpSurfaceConditionsDiagnostics();
    }

    static FAutoConsoleCommandWithWorldAndArgs CCmdDumpSurfaceConditions(
        TEXT("rs.Thermal.DumpSurfaceConditions"),
        TEXT("Log resolved FSurfaceCondition list (Wet/Snow/authored) for every registered ")
        TEXT("thermal component, including the bWeatherSheltered gate + the authored-condition count. ")
        TEXT("Use to debug 'my wet surface isn't reading wet' or to verify a set_environment call ")
        TEXT("propagated through to a specific actor's exposure."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExecDumpSurfaceConditions));
}

namespace
{
    // `rs.Thermal.ProbePatternMeanCost [passes]` — a MEASUREMENT (ADR-0038 review A4), not a feature:
    // what ComputeActorSunPatternMean costs over every static-mesh actor of this world — one build
    // pass (every table built) and N CACHED passes (the per-capture steady state: the signature walk
    // plus <= 1024 dots) — and, per instanced component, the instance stride the signature walk and
    // the fold use under the bin budget beside the stride the pre-ADR-0038 triangle budget gave, with
    // the signature walk timed at both. Log lines are prefixed `[ProbePatternMeanCost]`.
    static FAutoConsoleCommandWithWorldAndArgs CCmdProbePatternMeanCost(
        TEXT("rs.Thermal.ProbePatternMeanCost"),
        TEXT("ADR-0038 measurement: ComputeActorSunPatternMean cost over every static-mesh actor (1 build pass + "
             "N cached passes, default 5) and the per-ISM instance strides. Args: [passes]."),
        FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
        {
            namespace MeshSun = RS::Thermal::MeshSun;
            UThermalWorldSubsystem* Sub = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
            if (!Sub) { UE_LOG(LogThermalWorld, Error, TEXT("[ProbePatternMeanCost] no thermal subsystem")); return; }
            const int32 Passes = FMath::Max(1, Args.Num() > 0 ? FCString::Atoi(*Args[0]) : 5);
            const FVector Sun = FVector(0.5, 0.2, 0.84).GetSafeNormal();

            TArray<AActor*> Actors;
            for (TActorIterator<AActor> It(World); It; ++It)
            {
                if (It->FindComponentByClass<UStaticMeshComponent>()) { Actors.Add(*It); }
            }
            Sub->ConsumePatternMeanCost();
            for (AActor* A : Actors) { Sub->ComputeActorSunPatternMean(A, Sun); }
            const UThermalWorldSubsystem::FPatternMeanCost Build = Sub->ConsumePatternMeanCost();
            TArray<double> PassMs;
            int32 CachedRebuilds = 0, CallsPerPass = 0;
            for (int32 p = 0; p < Passes; ++p)
            {
                for (AActor* A : Actors) { Sub->ComputeActorSunPatternMean(A, Sun); }
                const UThermalWorldSubsystem::FPatternMeanCost C = Sub->ConsumePatternMeanCost();
                PassMs.Add(C.WallMs); CachedRebuilds += C.Rebuilds; CallsPerPass = C.Calls;
            }
            PassMs.Sort();
            UE_LOG(LogThermalWorld, Display,
                TEXT("[ProbePatternMeanCost] %d actors: build pass %.1f ms (%d calls, %d rebuilds); cached pass "
                     "median %.3f ms, max %.3f ms over %d passes (%d calls/pass, %d rebuilds in cached passes)"),
                Actors.Num(), Build.WallMs, Build.Calls, Build.Rebuilds, PassMs[PassMs.Num() / 2], PassMs.Last(),
                Passes, CallsPerPass, CachedRebuilds);

            // Per instanced component: strides, and the signature walk timed at each.
            int64 HashedNew = 0, HashedOld = 0, HashedUncapped = 0;
            double SigMsNew = 0.0, SigMsOld = 0.0, SigMsUncapped = 0.0;
            for (AActor* A : Actors)
            {
                for (const UActorComponent* AC : A->GetComponents())
                {
                    const UInstancedStaticMeshComponent* Ism = Cast<UInstancedStaticMeshComponent>(AC);
                    if (!Ism || !Ism->GetStaticMesh() || !Ism->IsVisible() || Ism->GetInstanceCount() == 0) { continue; }
                    const MeshSun::FResolved R = MeshSun::Resolve(Ism->GetStaticMesh());
                    if (!R.Table.IsValid()) { continue; }
                    const FStaticMeshRenderData* RD = Ism->GetStaticMesh()->GetRenderData();
                    const int32 Tris = (RD && RD->LODResources.Num() > 0)
                        ? (int32)RD->LODResources[0].IndexBuffer.GetNumIndices() / 3 : 0;
                    const int32 NumInst = Ism->GetInstanceCount();
                    int64 Tot = 0;
                    const int32 StrideNew = RsThermalPatternMean::RsInstanceStride(NumInst, R.Table->BinNormals.Num(), Tot);
                    const int32 StrideSig = RsThermalPatternMean::RsSignatureStride(NumInst, StrideNew);
                    const int32 StrideOld = RsThermalPatternMean::RsInstanceStride(NumInst, Tris, Tot);   // the pre-ADR-0038 triangle budget
                    auto TimeSig = [Ism, NumInst](int32 Stride) -> double
                    {
                        uint32 Sig = 0u;
                        const double T0 = FPlatformTime::Seconds();
                        for (int32 i = 0; i < NumInst; i += Stride)
                        {
                            FTransform IT;
                            if (!Ism->GetInstanceTransform(i, IT, false)) { continue; }
                            const FQuat IQ = IT.GetRotation(); const FVector IS = IT.GetScale3D();
                            Sig = RsThermalPatternMean::RsHashQuantised(Sig, IQ.X); Sig = RsThermalPatternMean::RsHashQuantised(Sig, IQ.Y);
                            Sig = RsThermalPatternMean::RsHashQuantised(Sig, IQ.Z); Sig = RsThermalPatternMean::RsHashQuantised(Sig, IQ.W);
                            Sig = RsThermalPatternMean::RsHashQuantised(Sig, IS.X); Sig = RsThermalPatternMean::RsHashQuantised(Sig, IS.Y);
                            Sig = RsThermalPatternMean::RsHashQuantised(Sig, IS.Z);
                        }
                        const double Ms = (FPlatformTime::Seconds() - T0) * 1000.0;
                        return Ms + (Sig == 0xFFFFFFFFu ? 1e-9 : 0.0);   // keep Sig live
                    };
                    const double MsNew = TimeSig(StrideSig), MsOld = TimeSig(StrideOld), MsUncapped = TimeSig(StrideNew);
                    SigMsNew += MsNew; SigMsOld += MsOld; SigMsUncapped += MsUncapped;
                    HashedNew += FMath::DivideAndRoundUp(NumInst, StrideSig);
                    HashedOld += FMath::DivideAndRoundUp(NumInst, StrideOld);
                    HashedUncapped += FMath::DivideAndRoundUp(NumInst, StrideNew);
                    UE_LOG(LogThermalWorld, Display,
                        TEXT("[ProbePatternMeanCost] %s.%s: %d instances, %d LOD0 tris, %d bins | fold stride %d "
                             "(was %d by triangles) | signature stride %d: %.3f ms (uncapped at the fold stride "
                             "%.3f ms; at the old stride %.3f ms)"),
                        *A->GetName(), *Ism->GetName(), NumInst, Tris, R.Table->BinNormals.Num(),
                        StrideNew, StrideOld, StrideSig, MsNew, MsUncapped, MsOld);
                }
            }
            UE_LOG(LogThermalWorld, Display,
                TEXT("[ProbePatternMeanCost] signature walk per full pass over the instanced components: %lld instances "
                     "hashed, %.3f ms (uncapped at the fold stride: %lld, %.3f ms; the pre-ADR-0038 triangle-budget "
                     "stride: %lld, %.3f ms)"),
                HashedNew, SigMsNew, HashedUncapped, SigMsUncapped, HashedOld, SigMsOld);
        }));
}

#endif // !UE_BUILD_SHIPPING
