# 0011 — Weather state lives spatially (in environment volumes), not as world-global MPC scalars

> **Status (2026-05-26):** Locked as part of R14 (M3.10.9) design. Successor to
> ADR-0004 (environment-as-volumes) — extends the volume model with weather
> fields and pins where weather state physically lives.

## In plain terms

Sun direction is one thing for the whole world (there's one sun). Air
temperature, sky temperature, wind — these vary by where you are: warmer in
the sun, colder under a tree, still inside a hangar. **Rain is the same:
raining outside, dry inside, no rain inside the hangar even when the world
says rain.** So weather state — rain, snow, fog, humidity — does not belong on
the Material Parameter Collection (which is one global value the whole world
shares) — it belongs in the **environment-volume stack** (a per-location query
that respects "inside this bounded volume, rain doesn't fall"). The thermal
solver already does per-actor environment queries; weather rides on the same
plumbing. The volume gets renamed from `AThermalEnvironmentVolume` to
`AWeatherEnvironmentVolume` because the name is what it does now.

## Decision

**Weather fields live on `UThermalClimateProfile` (the data asset) and
`AWeatherEnvironmentVolume` (the spatial actor); never on Material Parameter
Collection.** Consumers query weather the same way they query temperature —
through `UThermalWorldSubsystem::GetEnvironmentAt(loc)`, which walks the
volume stack and returns a populated `FThermalEnvironment` (renamed:
`FEnvironment`? — pending; not blocking) with all weather fields resolved per
location.

### Field additions

To `UThermalClimateProfile`:

```
UPROPERTY(EditAnywhere, Category="Weather")
EPrecipitationType PrecipitationType = EPrecipitationType::Clear;
// enum { Clear, Rain, Snow, Fog }

UPROPERTY(EditAnywhere, Category="Weather", meta=(ClampMin=0, ClampMax=1))
float PrecipitationIntensity = 0.0f;

UPROPERTY(EditAnywhere, Category="Weather", meta=(ClampMin=0, ClampMax=1))
float FogDensity = 0.0f;

UPROPERTY(EditAnywhere, Category="Weather", meta=(ClampMin=0, ClampMax=100))
float Humidity_pct = 60.0f;

// v3+ placeholder fields (no v1 consumer; reserved to avoid schema break)
UPROPERTY(EditAnywhere, Category="Weather|Visual", meta=(ClampMin=0))
float VisibilityDistance_m = 10000.0f;
UPROPERTY(EditAnywhere, Category="Weather|Visual", meta=(ClampMin=0))
float DropletSize_mm = 1.0f;
```

To `AWeatherEnvironmentVolume` (renamed from `AThermalEnvironmentVolume` in
v1; see "Migration" below):

```
UPROPERTY(EditAnywhere, Category="Weather|Override")
bool bOverride_PrecipitationType = false;
UPROPERTY(EditAnywhere, Category="Weather|Override")
bool bOverride_PrecipitationIntensity = false;
UPROPERTY(EditAnywhere, Category="Weather|Override")
bool bOverride_FogDensity = false;
// Humidity / visibility / droplet typically don't need volume overrides;
// add bOverride_* on demand.
```

To `FThermalEnvironment` (the resolved per-actor struct returned by
`GetEnvironmentAt`): same five fields above, resolved from the volume stack.

### What does NOT go to MPC

- `MPC_WeatherScene` is **not created**.
- `MPC_ThermalScene` keeps `Sun_Direction_Toward`, `Sun_Temperature_K`,
  `Sun_Visibility` — these are genuinely world-global (one sun per world). Do
  not add weather scalars to it.

### How shaders read weather

The thermal sensor's `M_ThermalPass` material reads per-actor weather effects
via per-actor MID scalars set by `PushPerActorEnvironmentToMIDs`:

- `Wetness_eff` (0..1) — the `Coverage` from the Wet surface condition (per ADR-0006)
- `Eps_eff` (0..1) — pre-blended ε from all stacked surface conditions
- Snow/clamp effects ride the same MID push (`SurfaceTempClamp_C` or similar)

This is **the same pattern** as `BaseT_C`, `SolarGain_C`, `SkyOpenness` today —
per-actor MID, set each capture from the per-actor env.

### Future visual sensors (v3+)

When RGB / Niagara rain particles land, they **do not read MPC**. Instead:

- **Niagara rain emitters** are spawned per-volume — the `AWeatherEnvironmentVolume`
  carries an optional `Niagara_PrecipitationSystem` reference; an active volume
  with non-zero precipitation activates the emitter inside its bounds. The
  volume IS the locality. No MPC needed.
- **Per-camera post-process fog** can read scene-global fog via the
  `GetEnvironmentAt(camera.location)` path; per-actor MID isn't needed for
  camera-attached effects.
- **Lidar rain ray-drop** queries `GetEnvironmentAt(ray_origin)` per ray (or
  per-batch); volume-localized rain naturally drops only where it's raining.

### How weather is set

| Surface | Form | Mutates |
|---|---|---|
| **Global static set** | `rs.set_weather(type="Rain", intensity=0.6, fog=0.0, humidity=80)` | The world's *unbound* `AWeatherEnvironmentVolume`'s `UThermalClimateProfile` fields in-place |
| **Per-volume override** | `rs.set_weather(volume_name="WarehouseShelter", precipitation_intensity=0.0)` | The named volume's `bOverride_PrecipitationIntensity=true` + value |
| **Per-actor opt-out** | `RS_WeatherShelter=true` tag (added to actor in editor or via `rs.set_actor_tags`) | Per-actor `bSheltered` flag read by `ComputeActorWetness` (and analogous helpers) — gates *environmentally-driven* coverage to 0 (ADR-0006) |
| **Editor authoring** | DataAsset / Volume Details panel | Same fields as above, edit-time |
| **Curves over time** | **deferred to v2** — punted per Q2 (all-static MVP); when curves land, the wrapper is `FRuntimeFloatCurve` per profile field or baked-curve-in-solver formulas; the call is not made by this ADR |

### Defaults

At world load with no `AWeatherEnvironmentVolume` placed, the world bedrock
profile produces `Clear / 0 / 0 / 60` (CARLA's `ClearNoon` equivalent). Stage
umaps that need a non-clear default author a bounded `bUnbound=true` volume
with their preset (existing pattern from S00–S07's `TemperateSummer`
profile).

### Migration: rename `Thermal*` → `Weather*` (v1, bundled with R14)

Files / symbols to rename:

| v0 | v1 |
|---|---|
| `AThermalEnvironmentVolume` | `AWeatherEnvironmentVolume` |
| `ThermalEnvironmentVolume.h/.cpp` | `WeatherEnvironmentVolume.h/.cpp` |
| `bOverride_Wind` (already on the actor) | unchanged — wind is a weather field too |
| skip_clear list entries in S00–S07 `stage.json` | `"ThermalEnvironmentVolume"` → `"WeatherEnvironmentVolume"` (8 files) |

Files / symbols that stay `Thermal*` (sensor-internal, per-actor thermal
state — not environment):

- `UThermalSensor`, `UThermalObjectComponent`, `UThermalWorldSubsystem`,
  `MF_ThermalEncode`, `MF_Thermalize`, `M_ThermalPass`, `M_ThermalLandscape`,
  `MPC_ThermalScene`, all `RS_Thermal*` tags.

`FThermalEnvironment` rename to `FEnvironment` is *optional* and deferred —
the struct still belongs to the thermal subsystem in spirit; the name is
mildly stale but renaming it now means touching every call site. Defer to
when a non-thermal sensor consumes it.

## Why this shape

- **Weather IS environment.** The rule "the environment is a stack of
  volumes" (ADR-0004) covers temperature, wind, sky, time of day. Weather
  is the same kind of thing; it goes through the same plumbing.
- **MPC kills locality.** A single MPC scalar shared by every shader in the
  world cannot express "raining outside, dry inside." The volume stack
  already solves this for temperature; reuse it.
- **One source of truth across sensors.** The hybrid architecture (Q1 of the
  R14 grilling) requires that all sensors see the same physical reality.
  `GetEnvironmentAt(loc)` is that single point of truth; whatever a sensor
  consumes, it pulls from there.
- **Forward-compatible with v3 visuals.** Niagara per-volume emitters and
  per-camera fog post-process naturally inherit the spatial model. The MPC
  pattern would force visuals to disagree with physics in spatially-bounded
  scenes — a real bug.
- **Minimum new infra.** Field additions to existing structs, one rename
  pass, no new subsystems. The set_weather() RPC mutates the existing
  unbound volume; the per-volume RPC mutates a named volume. No new
  authority / no new state owner.

## Alternatives considered

- **`MPC_WeatherScene` + per-volume override layer.** Two sources of truth;
  invites them to disagree; doubles the read path for shaders. Rejected.
- **New `UWeatherWorldSubsystem` parallel to `UThermalWorldSubsystem`.**
  Duplicates the volume-stack-walking code. Subsystem-of-subsystems pattern.
  Rejected: weather is data on the existing climate profile, not a separate
  authority.
- **Per-actor `UWeatherStateComponent` instead of derived from env.** Forces
  authoring effort per actor; defeats the "global set rain on" use case.
  Rejected. (Authored *override* via `RS_WeatherShelter` and authored
  surface conditions per ADR-0006 cover the per-actor escape hatch.)
- **Bridge to PAS `WeatherLib` from day 1.** PAS's `WeatherLib` is a UE
  Material Parameter Collection (the very pattern we're rejecting here) and
  pure-visual. Bridging adds complexity and gives us nothing v1 needs.
  Deferred to v3+ when RS hosts inside PAS in production — at that point
  the bridge is "if PAS sets weather, mirror to our unbound volume's
  profile; else our state wins" — same defer-to-external pattern as
  `bDisableThermalObject` on BP_ThermalSun.

## Open questions

- **`FRuntimeFloatCurve` for weather fields?** Flagged by Body during the
  R14 grilling: should weather fields support editor-authored curves over
  time (or TOD) instead of plain scalars? Existing climate profile uses
  scalars + solver-baked diurnal formulas; weather should match that for
  consistency. **v2 decision** — revisit when designing the v2 dynamic
  state. See ADR-0006 § Stateful coverage source.
- **`FThermalEnvironment` rename to `FEnvironment`?** Cosmetic, large blast
  radius. Defer to first non-thermal sensor that consumes it.
- **Lidar / radar weather coupling spec.** Out of v1. Will pull from
  Zhao'23 rain-LiDAR fork (research notes, NOTES G67 references).

## References

- [ADR-0004](0004-environment-as-volumes.md) — environment volumes (parent).
- [ADR-0006](0006-surface-conditions-abstraction.md) — what `Coverage` from
  weather drives (wet/snow surface conditions).
- `PLAN.md` M3.10.9 (the original thermal repo — not part of RS) — R14 milestone where this lands.
- `NOTES.md` G67 (the original thermal repo — not part of RS) — research findings on CARLA/AirSim weather
  patterns; the "no one does this right" framing.
