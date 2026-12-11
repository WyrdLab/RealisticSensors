#pragma once

#include "CoreMinimal.h"

class UThermalObjectComponent;

/** An owner of the time of day OUTSIDE RS, e.g. the optional RealisticSensorsTempo plugin supplying Tempo's clock (RS ADR-0037).
 *  RS core never names the owner; it only asks this interface. Game thread only.
 *
 *  Installed with `UThermalWorldSubsystem::SetTimeSource`. While one is installed the subsystem's
 *  Tick takes the hour from `Sample()` (RS's rate is ignored), every RS writer of the clock is
 *  REFUSED with an Error naming this owner, `GetSun()` is the sun, and the deep-ground seed samples
 *  `SunElevationDegAtHour`. A URsSunDriverComponent in the same world goes inert.
 *
 *  What thermal PHYSICS advances by is an option on the subsystem, `SetOwnerPhysicsClock`
 *  (EThermalOwnerPhysicsClock). Default FollowOwner: the continuous span from
 *  `Sample()`, so the hour and the physics are one clock and a frozen owner day freezes the
 *  physics too. WorldSeconds: the world's tick seconds, the hour still this owner's, and
 *  `ContinuousSeconds` is not read.
 *
 *  THE OWNER AIMS ITS SUN; RS NEVER DOES. RS reads solar elevation from `GetSun()`'s transform and
 *  moves nothing. So the owner must re-aim `GetSun()` for the hour on EVERY
 *  `UThermalWorldSubsystem::OnTimeOfDayChanged` broadcast, synchronously, in the listener — not on
 *  its own next tick. That includes the hours RS writes itself: an allowed DiurnalSpinup marches
 *  the clock from its from-hour to the owner's hour step by step, and each step's solar term
 *  reads the sun as it stands after that broadcast. A sun left at the owner's current hour
 *  through the march spins every level up under one fixed sun. */
class REALISTICSENSORS_API IThermalTimeSource
{
public:
    virtual ~IThermalTimeSource() = default;
    /** Named in every refusal, e.g. "Tempo".
     *  @return The owner's name. */
    virtual FString GetSourceName() const = 0;
    struct FSample
    {
        float TimeOfDayHours = 12.0f;   // the owner's hour now, [0, 24)
        double ContinuousSeconds = 0.0; // how far the owner's clock advanced CONTINUOUSLY since the previous Sample(): 0 on the first call; a jump contributes 0 (the hour snaps, physics does not march across it)
    };
    // NOTE: ContinuousSeconds are TIME-OF-DAY seconds — the seconds the owner's HOUR advanced by,
    // not the owner's physics or wall time. Under the default FollowOwner RS keeps one clock: over a
    // continuous span, the hour moves by exactly ContinuousSeconds / 3600, and ThermalSeconds by
    // exactly ContinuousSeconds (under WorldSeconds ThermalSeconds follows world time instead).
    // An owner whose day runs faster than its sim time (a "1 h per real minute" day) must report
    // the day's seconds here, or the thermal state lags the sun it is lit by.
    /** Called once per thermal tick, and once more by SetTimeSource to put the owner's hour on RS's clock at once
     *  (that sample's ContinuousSeconds is discarded; by this contract it is 0 anyway).
     *  @return The owner's hour now and the continuous seconds since the previous call (FSample). */
    virtual FSample Sample() = 0;
    /** Solar elevation, degrees (negative below the horizon), at Hour of the owner's current date and place. The deep-ground seed samples 24 hours.
     *  @param Hour  The hour of the day, [0, 24).
     *  @return The elevation in degrees. */
    virtual float SunElevationDegAtHour(float Hour) const = 0;
    /** The directional thermal source this owner aims. While the owner is set it IS the sun (FindDirectionalSource) once it is
     *  registered. May be null. The owner must hold it WEAKLY and return null once it is destroyed — RS keeps no reference of
     *  its own and asks again every tick.
     *  @return The sun component; nullptr when there is none or it was destroyed. */
    virtual UThermalObjectComponent* GetSun() const = 0;
};
