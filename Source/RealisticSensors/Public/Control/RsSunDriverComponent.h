#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"

class USceneComponent;
class AActor;
#include "RsSunDriverComponent.generated.h"

/**
 * URsSunDriverComponent
 *
 * Drives a sun rig's ROTATION from the one thermal clock, in C++, synchronously.
 * Add it to the actor that carries the directional light AND the directional
 * `UThermalObjectComponent` RS reads. It writes their WORLD rotations directly, so
 * the hierarchy underneath the actor does not matter: a Blueprint rig whose light is
 * an animated child works exactly as an ADirectionalLight whose light IS the root does.
 * The driver never writes the actor root as such — the root only moves when it IS one
 * of the driven components, which is precisely the light-is-root case.
 *
 * WHY THIS EXISTS (the attach trap)
 * ------------------------------------------------------
 * RS computes solar elevation as `sin(elev) = (-forward).Z` of the directional
 * `UThermalObjectComponent` (`UThermalWorldSubsystem::GetSolarElevationFactor`
 * -> `UThermalObjectComponent::GetEffectiveDirectionOrPosition`), i.e. it assumes
 * that component RIDES THE LIGHT. A Blueprint control actor that merely *drives*
 * a light from elsewhere leaves the thermal component pointing at the control
 * actor's own rotation — a ~90 deg error (cos read as sin). Driving the rotation
 * from the component that is itself on the light rig removes the class of bug.
 *
 * SYNCHRONOUS RE-AIM (the 2026-09-08 finding, RS 4ea0d2f)
 * -------------------------------------------------------
 * `rs.Thermal.SetTimeOfDay` used to write `TimeOfDay_Hours` and return; the
 * Blueprint sun rig re-aimed the light on ITS next tick. A sensor capture taken
 * one tick after the RPC therefore seeded every thermal level at the map's SAVED
 * sun while the material pattern already rode the new hour (S07's landscape
 * level: 49.16 C seeded at the saved noon vs 47.02 C seeded at the requested
 * 14:00). This component binds to `UThermalWorldSubsystem::OnTimeOfDayChanged`
 * and re-aims IN THE SAME CALL, so there is no one-tick window to capture into.
 *
 * NOTE: the driver never CREATES the directional `UThermalObjectComponent`.
 * `UThermalWorldSubsystem::FindDirectionalSource()` returns the FIRST registered
 * directional component (unless an outside owner of the time of day names its own —
 * ADR-0037, and this driver is inert then) and registration order at `OnRegister` is undefined, so
 * a driver-created source could silently duplicate or shadow a map-authored one
 * and RS would read whichever registered first. The map owns that component; the
 * driver only checks at BeginPlay that it exists on THIS actor and logs an Error
 * if it does not — that is the attach trap, made loud.
 */
class IThermalTimeSource;

/** Aims a sun rig from the thermal time of day, in the same call that changes the hour. Add it to the
 *  actor that carries the directional light and the directional UThermalObjectComponent. It never
 *  creates that component: none in the world is a Warning, one on another actor an Error. */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API URsSunDriverComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    URsSunDriverComponent();

    /** Master switch. Disabled = the driver touches NOTHING: it does not bind to
     *  the clock, does not tick the rotation, and leaves the authored/saved sun
     *  rotation exactly as it is. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun")
    bool bEnabled = true;

    /** Peak solar elevation, degrees above the horizon, reached at solar noon
     *  (the midpoint of SunriseHour..SunsetHour).
     *  Ref: BP_ThermalSun's measured light pitches (2026-08-26), re-confirmed against
     *  the S07 engine log 2026-09-08 — pitch(h) = -70 deg * sin(pi*(h-6)/12) gives
     *  sin(elev) 0.9397 at 12:00 and 0.8714 at 14:00, both matching the log.
     *  (BP_ThermalSun's own PrintString reads `dayfrac = 0, elevDeg = 0` every tick
     *  while the light demonstrably moves — the measured pitches are the anchor,
     *  not that print.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun",
        meta = (ClampMin = "0.0", ClampMax = "89.0"))
    float MaxElevationDeg = 70.0f;

    /** Hour at which the arc crosses the horizon going up. Later than SunsetHour means a day
     *  that wraps midnight (18 -> 6: up at 18:00, peak at 00:00, down at 06:00). Equal to
     *  SunsetHour is no day: the elevation is 0 at every hour, with one Warning. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun",
        meta = (ClampMin = "0.0", ClampMax = "24.0"))
    float SunriseHour = 6.0f;

    /** Hour at which the arc crosses the horizon going down. Outside
     *  [SunriseHour, SunsetHour] the sun follows a NIGHT arc below the horizon — a
     *  half-sine over the night span, as deep at solar midnight as noon is high; for a
     *  12 h day that is the day sinusoid continued, exactly as the Blueprint rig's
     *  does. It is deliberately not clamped: RS clamps `sin(elev) <= 0` to zero solar
     *  itself in `GetSolarElevationFactor`, so a night sun that is really below the
     *  horizon is the honest state, not a special case. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun",
        meta = (ClampMin = "0.0", ClampMax = "24.0"))
    float SunsetHour = 18.0f;

    // DEBT: the azimuth model is a CRUDE constant-rate east->west sweep, not a
    // real solar-position calculation — no latitude, no declination, no equation of
    // time, and the elevation arc above is independent of it (a real sun couples the
    // two). It is enough to answer "does moving the azimuth break anything?";
    // the proper version is a Sun Position Calculator feed, deferred until a scene
    // needs geographic fidelity.
    //
    // yaw(h) = YawAtSolarNoonDeg + AzimuthDegPerHour * (h - solar noon).
    //
    // Sign convention, anchored on the MEASUREMENT rather than on a compass guess.
    // The light's forward vector is the sun's OUTGOING ray, so the direction TOWARD
    // the sun is -forward, whose horizontal part is -(cos yaw, sin yaw): yaw 0 puts
    // the sun along -X, yaw +90 along -Y, yaw +180 along +X. S07 at 12:00 measured
    // towardSun = (0.0000, -0.3420, 0.9397) at elev 70 deg — i.e. the authored rig's
    // solar noon points along -Y, which is why YawAtSolarNoonDeg defaults to 90.
    //
    // ASSUMPTION (unconfirmed until Round 2's probe reports yaw per hour): if that
    // measured noon direction is SOUTH, then -Y is south, +Y is north, +X is west and
    // -X is east; on that map yaw 0 = east, 90 = south, 180 = west, and a POSITIVE
    // AzimuthDegPerHour therefore sweeps the sun east -> south -> west as the hour
    // advances. The axis relation above is measured; the compass NAMES are the
    // assumption. (Note this is NOT UE's nominal +X north / +Y east convention — the
    // map's own orientation wins, and the probe is what settles it.)
    // Default 15 deg/h = 180 deg across the 12 daylight hours.
    /** The sun's yaw sweep, degrees per hour (default 15: 180 degrees across a 12 h day):
     *  yaw = YawAtSolarNoonDeg + this * (hours from solar noon). A constant-rate sweep, not a real
     *  solar position. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun")
    float AzimuthDegPerHour = 15.0f;

    /** Yaw the rig holds at solar noon, degrees, so placing the driver leaves the noon
     *  sun direction unchanged by construction and only the hours away from noon move.
     *  Ref: MEASURED 2026-09-08 on S07 at 12:00 — BP_ThermalSun's light component reads
     *  worldRot=(P=-70.000 Y=90.000 R=0.000), towardSun=(0.0000,-0.3420,0.9397), elev
     *  70.000 deg, elevFac 0.9339 (evidence: SunDriverYawProbe_p4r1.log in the thermal host
     *  project's evidence folder, and the `rs.Thermal.SunDriver.Attach: BEFORE @ 12.000 h` line in that run's engine
     *  log). Yaw +90 there puts towardSun along -Y, which is the sign relation the
     *  convention note above asserts. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun")
    float YawAtSolarNoonDeg = 90.0f;

    // ---- editor preview + the play-start hour (owner's ask, 2026-09-09) -------------
    // The Blueprint rig this component replaced had a manual mode — a flag and an hour —
    // so a scene could be LOOKED AT at a chosen hour without playing. The driver shipped
    // without one: in the editor its tick applies the editor world's clock, and nothing
    // ever writes that clock, so the viewport sun was pinned to TimeOfDay_Hours' 12.0.

    /** EDITOR ONLY: aim the rig at `PreviewHour` on the editor tick, instead of at the
     *  editor world's `UThermalWorldSubsystem::TimeOfDay_Hours`.
     *
     *  NOTE: this has NO effect in a GAME world, deliberately — the game path is the
     *  `OnTimeOfDayChanged` delegate and nothing else. Every runtime write of the clock
     *  broadcasts it (`SetTimeOfDayHours` and the subsystem's internal writer share one
     *  write), and a preview hour that also applied at runtime would
     *  make this component a SECOND writer of the sun: the light would ride `PreviewHour`
     *  while every thermal level was still seeded from `TimeOfDay_Hours`, which is exactly
     *  the sun-disagrees-with-the-solve defect this component exists to close. To make
     *  PLAY start at the hour you previewed, set `bSeedThermalClockAtBeginPlay` — that
     *  moves the CLOCK, through the public writer, and the sun follows because it always does.
     *
     *  Default true: preview OFF is the shipped behaviour, and the shipped behaviour is
     *  the "always noon" viewport this flag exists to escape. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun")
    bool bPreviewInEditor = true;

    /** The hour the editor preview aims at, and the hour `bSeedThermalClockAtBeginPlay`
     *  seeds the clock to. ONE field for both on purpose: the point of the pair is that
     *  play starts at the hour the author previewed, so a second field could only ever
     *  disagree with the thing it was supposed to reproduce. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun",
        meta = (ClampMin = "0.0", ClampMax = "24.0", UIMin = "0.0", UIMax = "24.0"))
    float PreviewHour = 12.0f;

    /** GAME WORLD ONLY: at BeginPlay, after binding, write `PreviewHour` to the clock ONCE
     *  via `UThermalWorldSubsystem::SetTimeOfDayHours` — so a map plays from the hour its
     *  author previewed rather than from 12:00, where every world's clock starts. REFUSED
     *  (an Error naming this driver and the owner; no claim, no cold start) while an outside
     *  owner holds the time of day (ADR-0037). The RATE
     *  is untouched: a project may start every map frozen by config, and a seeder
     *  that also started the clock would hand back the wall-clock race the frozen start removed.
     *
     *  NOTE (the seed is early, but NOT early enough on its own): a level's cold start is
     *  deferred only to `UThermalSensor::InitializeSensor`'s SCOPE EXIT (the
     *  `FLevelColdStartDeferral`) — not to the capture site — and a thermal sensor can be
     *  initialized inside another actor's BeginPlay: a `USensorController` starts its session
     *  there (`bAutoStart`) and initializes its sensors, and a sensor that registers with a
     *  running session is initialized as it joins. BeginPlay order between actors is not ours
     *  to choose, so such an actor can cold-start every level at the map's authored hour
     *  BEFORE this rig's BeginPlay runs; under a frozen
     *  clock dt is 0 in `AdvanceLevels` and those levels would hold that hour's T_eq
     *  for the whole run while the sun rode the seeded one. The seed therefore calls
     *  `UThermalWorldSubsystem::ColdStartLevels()` after moving the clock (pins kept).
     *
     *  NOTE (the seed is a START hour, not a runtime writer): it is REFUSED, with a
     *  Warning, once the clock has been written at runtime by anything —
     *  `UThermalWorldSubsystem::bClockWrittenAtRuntime`. BeginPlay is not once per world: a
     *  streamed sublevel's RemoveFromWorld/AddToWorld re-runs it on this same component and
     *  a cell reload builds a new one, so without that test a rig arriving after the
     *  harness's `set_time_of_day(14, rate 0)` would drag the clock back to PreviewHour and
     *  strand every level already seeded at 14.
     *
     *  NOTE (why a second seeder is REFUSED rather than merged): two drivers with this flag
     *  set would both write the one clock at BeginPlay, and which hour survived would be
     *  actor-initialisation order — a silent, reordering-sensitive choice between two
     *  plausible hours, which is the plausible-wrong class. The subsystem records the first
     *  seeder (`UThermalWorldSubsystem::TryClaimClockSeed`); a second logs an Error naming
     *  both actors and seeds nothing, so the map has one authority and says so.
     *
     *  Default false: seeding moves shared world state, so it is opt-in per rig. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Sun")
    bool bSeedThermalClockAtBeginPlay = false;

    /** Solar noon: the midpoint of the daylight span, in [0, 24) for a day that wraps midnight
     *  (SunriseHour after SunsetHour: 18 -> 6 has its noon at 0).
     *  @return The hour of solar noon. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Sun")
    float SolarNoonHour() const
    {
        return SunriseHour <= SunsetHour
            ? 0.5f * (SunriseHour + SunsetHour)
            : FMath::Fmod(0.5f * (SunriseHour + SunsetHour + 24.0f), 24.0f);
    }

    /** Elevation above the horizon in degrees for hour `Hours` (negative at night).
     *  @param Hours  Hour of the day; any finite value, taken modulo 24 (14.5 = 14:30).
     *  @return Degrees, MaxElevationDeg at solar noon, 0 at sunrise and sunset; 0 at every hour
     *          when SunriseHour equals SunsetHour. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Sun")
    float ElevationDegAtHour(float Hours) const;

    /** Compass yaw of the rig for hour `Hours`, degrees: YawAtSolarNoonDeg plus
     *  AzimuthDegPerHour per hour from solar noon, the hours taken in [-12, 12) — so the
     *  sweep is continuous through the day (also one that wraps midnight) and its one
     *  seam is at solar midnight. Not wrapped into a compass range.
     *  @param Hours  Hour of the day.
     *  @return The yaw in degrees. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Sun")
    float YawDegAtHour(float Hours) const;

    /** The WORLD rotation the arc puts the driven components at for hour `Hours`. Pitch
     *  is the NEGATIVE of the elevation: forward.Z = sin(pitch), and RS reads
     *  `sin(elev) = (-forward).Z = -sin(pitch)`.
     *  @param Hours  Hour of the day; any finite value, taken modulo 24 (14.5 = 14:30).
     *  @return Pitch -ElevationDegAtHour, yaw YawDegAtHour, roll 0. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Sun")
    FRotator RotationAtHour(float Hours) const;

    /** Aim the rig at hour `Hours`: sets the WORLD rotation of every directional light
     *  and every directional `UThermalObjectComponent` under the owner. The actor root is
     *  never touched, so the driver is hierarchy-independent and `Detach` leaves nothing
     *  behind. No-op while `bEnabled` is false, and while an outside owner holds the world's
     *  time of day (`UThermalWorldSubsystem::SetTimeSource`, ADR-0037) — that owner aims the
     *  sun then, and this driver says so ONCE with an Error. A NaN or infinite `Hours` is refused:
     *  nothing is rotated, and a Warning says so once until a finite hour is applied.
     *  @param Hours  Hour of the day; any finite value, taken modulo 24 (14.5 = 14:30). */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Sun")
    void ApplyHour(float Hours);

    /** The components this driver writes: every `UDirectionalLightComponent` under the
     *  owner (what renders) plus every directional `UThermalObjectComponent` under it
     *  (what RS reads), sorted PARENTS FIRST so a world-space set on a parent cannot
     *  drag a child that was already aimed.
     *
     *  "Under the owner" means the owner's own component tree, NOT through
     *  `UChildActorComponent`: the collection uses `AActor::GetComponents`' default
     *  `bIncludeFromChildActors = false`, deliberately. A child actor is a separate
     *  AActor with its own lifecycle, and `BindToThermalClock` already refuses a
     *  directional source whose `GetOwner()` is not this actor — driving a light that
     *  belongs to a different actor would contradict that same check. A rig that needs
     *  a child actor's light driven should carry its own driver.
     *  @param OutDriven  Emptied, then filled as above; left empty with no owner. */
    void CollectDrivenComponents(TArray<USceneComponent*>& OutDriven) const;

    /** Bind to the world's thermal clock (and validate the rig, loudly). Called from
     *  BeginPlay; PUBLIC because the automation test drives it on a transient world
     *  where AActor::BeginPlay never runs. Idempotent. */
    void BindToThermalClock();

    /** Release the clock binding. Called from EndPlay; idempotent. */
    void UnbindFromThermalClock();

    /** Seed the world clock from `PreviewHour`, once, honouring the one-seeder fence.
     *  No-op unless `bEnabled && bSeedThermalClockAtBeginPlay` in a GAME world; a non-finite
     *  `PreviewHour` seeds nothing (a Warning, no claim). Called
     *  from BeginPlay right after `BindToThermalClock`; PUBLIC for the same reason that
     *  one is — the automation test drives it on a transient world where
     *  `AActor::BeginPlay` never runs. */
    void SeedThermalClockFromPreviewHour();

    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void TickComponent(float DeltaTime, ELevelTick TickType,
                               FActorComponentTickFunction* ThisTickFunction) override;

    /** The actors `rs.Thermal.SunDriver.Attach` disabled Actor tick on, so `Detach` can
     *  re-enable exactly those and nothing else. An actor whose tick was ALREADY off when
     *  Attach ran is not recorded — turning it on would be a scene edit Attach never made.
     *  Public because the console commands own that pairing, not the component. */
    TSet<TWeakObjectPtr<AActor>> SilencedActors;

private:
    /** ElevationDegAtHour's "SunriseHour equals SunsetHour" Warning was said (once per component;
     *  mutable: the arc is a const, pure question). */
    mutable bool bWarnedNoDay = false;

    /** ApplyHour's non-finite-hour Warning was said; cleared by the next finite hour. */
    bool bWarnedNonFiniteHour = false;

    /** Handle for the OnTimeOfDayChanged binding, so EndPlay unbinds exactly ours. */
    FDelegateHandle TimeOfDayHandle;

    /** Latch for the "seed flag ignored: driver disabled" Warning, so a contradictory pair
     *  of settings is reported ONCE per component rather than on every BeginPlay a streamed
     *  sublevel's AddToWorld puts it through. */
    bool bLoggedDisabledSeedIgnored = false;

    /** Latch for the "clock has already been written at runtime" Warning. Same reason, and
     *  more pressing: that refusal IS the streaming case, so an un-latched log would fire
     *  on every AddToWorld of a cycling cell. */
    bool bLoggedSeedAfterRuntimeWrite = false;

    /** Names of driven components whose refused move has already been reported, so each
     *  is reported ONCE and a second bad component is still reported. A single bool here
     *  would make a two-fault rig look like a one-fault rig. */
    TSet<FName> LoggedMoveRefusals;

    /** The owner the "an outside owner aims the sun; this driver is inert" Error was last logged
     *  for: once per OWNER, not once per hour change — under an owner every thermal tick is one.
     *  Cleared when ApplyHour finds no owner. Compared, never dereferenced. */
    const IThermalTimeSource* InertReportedFor = nullptr;
};
