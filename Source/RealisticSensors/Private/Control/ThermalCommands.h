// ThermalCommands.h
//
// The operations behind the `rs.Thermal.*` console commands that have a typed JSON-RPC method too
// (testbed 2.1d T4a: `set_time_of_day`, `set_time_multiplier`, `attach_sun_driver`,
// `get_sun_driver_report`). Each is done HERE, once: the console handler (ThermalConsoleCommands.cpp)
// parses its arguments and prints the result, the RPC handler (Api/Handlers/WorldHandlers.cpp) reads its params
// and writes the result as reply members. Neither front end changes anything itself.
// The commands whose operation is already one subsystem call (`rs.Thermal.SetSourceEnabled`,
// `rs.Thermal.ColdStartLevels`, `rs.Stage.ClearAll`) call it directly from both front ends.
#pragma once

#include "CoreMinimal.h"

class UThermalWorldSubsystem;
class UWorld;

namespace RsThermalCommands
{
    /** THE clock write of `rs.Thermal.SetTimeOfDay <hours> [rate]` and `set_time_of_day`: refused WHOLE —
     *  hour and rate — while an outside owner holds the time of day (ADR-0037): the refusal is asked
     *  before either write, so a rate never lands when the hour is refused. The hour goes through
     *  SetTimeOfDayHours, so a URsSunDriverComponent re-aims the sun before this returns. A non-finite
     *  hour is refused whole too (SetTimeOfDayHours refuses it; the rate is then not written).
     *  @param Subsys          The world's thermal subsystem.
     *  @param Writer          Who writes, for the refusal's Error (the command's or the method's name).
     *  @param Hours           The hour; SetTimeOfDayHours wraps it into [0,24). A NaN or infinite one is refused.
     *  @param RateHoursPerSec The thermal clock's rate, hours per WORLD second (clamped to >= 0); unset = unchanged.
     *  @param OutRefusal      Receives the refusal's text when refused (it names the owner, or the
     *                         non-finite hour).
     *  @return False when refused: nothing changed. */
    bool SetTimeOfDay(UThermalWorldSubsystem& Subsys, const TCHAR* Writer, float Hours,
                      TOptional<float> RateHoursPerSec, FString& OutRefusal);

    /** THE clock write of `rs.Thermal.TimeMultiplier <M>` and `set_time_multiplier`: M simulated seconds per
     *  WORLD second, so the rate becomes M / 3600 hours per world second (clamped to >= 0: a negative M
     *  freezes the clock). Refused while an outside owner holds the time of day (ADR-0037).
     *  @param Subsys      The world's thermal subsystem.
     *  @param Writer      Who writes, for the refusal's Error.
     *  @param Multiplier  Simulated seconds per world second.
     *  @param OutRefusal  Receives the refusal's text (it names the owner) when refused.
     *  @return False when refused: nothing changed. */
    bool SetTimeMultiplier(UThermalWorldSubsystem& Subsys, const TCHAR* Writer, float Multiplier, FString& OutRefusal);

    /** One directional light's live aim. */
    struct FSunAimLight
    {
        /** The UDirectionalLightComponent's name. */
        FString Light;
        /** Its actor's ADR-0024 name (RS_Name tag, else FName). */
        FString Actor;
        /** The light's WORLD rotation. */
        FRotator Rotation = FRotator::ZeroRotator;
    };

    /** The sun as RS sees it right now: the read of `rs.Thermal.SunDriver.Report` and
     *  `get_sun_driver_report`. Read-only, with or without a driver attached — which is what makes the
     *  same probe usable for the flag-OFF and flag-ON halves of an A/B. */
    struct FSunAimReport
    {
        /** The thermal clock's hour. */
        float TimeOfDayHours = 0.0f;
        /** The RS directional source's component name (FindDirectionalSource); empty when there is none. */
        FString Source;
        /** The unit vector TOWARD the sun as the thermal subsystem resolves it: the directional source's
         *  GetEffectiveDirectionOrPosition, which is what the solar solve reads; zero when there is no source. */
        FVector TowardSun = FVector::ZeroVector;
        /** GetSolarElevationFactor. */
        float ElevationFactor = 0.0f;
        /** Every directional light in the world, in actor-iteration order. */
        TArray<FSunAimLight> Lights;
    };

    /** Read the sun's live aim.
     *  @param World   The world whose lights are read.
     *  @param Subsys  Its thermal subsystem. */
    FSunAimReport ReportSunAim(UWorld& World, const UThermalWorldSubsystem& Subsys);

    /** What `rs.Thermal.SunDriver.Attach` / `attach_sun_driver` did. */
    enum class ESunDriverAttach : uint8
    {
        /** No actor in the world carries a UDirectionalLightComponent: nothing changed. */
        NoLight,
        /** A transient URsSunDriverComponent was added to the light's actor. */
        Added,
        /** The light's actor already carried one: it is left as is, the arguments unused. */
        AlreadyPresent,
    };

    struct FSunDriverAttachResult
    {
        ESunDriverAttach Outcome = ESunDriverAttach::NoLight;
        /** The light actor's ADR-0024 name; empty for NoLight. */
        FString LightActor;
        /** The driver's yaw at solar noon and azimuth rate, degrees and degrees per hour, as it now holds them. */
        float YawAtSolarNoonDeg = 0.0f;
        float AzimuthDegPerHour = 0.0f;
        /** The '*ThermalSun*' actors whose tick this call turned off (the driver remembers them, for Detach). */
        int32 SilencedActors = 0;
        /** The sun before the attach and after it. Unset for NoLight. */
        FSunAimReport Before;
        FSunAimReport After;
    };

    /** Runtime A/B placement, no map edit: add a transient URsSunDriverComponent to the first actor carrying
     *  a UDirectionalLightComponent and turn off the tick of every '*ThermalSun*' actor (by FName or ADR-0024
     *  name) whose tick is on, so the Blueprint rig stops fighting it. `rs.Thermal.SunDriver.Detach` reverses
     *  it exactly.
     *  @param World           The world.
     *  @param Subsys          Its thermal subsystem.
     *  @param YawAtSolarNoon  The new driver's YawAtSolarNoonDeg; unset = the class default. Unused when one is present.
     *  @param DegPerHour      The new driver's AzimuthDegPerHour; unset = the class default. Unused when one is present. */
    FSunDriverAttachResult AttachSunDriver(UWorld& World, const UThermalWorldSubsystem& Subsys,
                                           TOptional<float> YawAtSolarNoon, TOptional<float> DegPerHour);
}
