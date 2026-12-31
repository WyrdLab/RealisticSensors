# 0048 — One runtime environment state per world, in one format

> **Status: Accepted 2026-11-11 — the owner, in the testbed** (the environment-state plan, read and approved for
> building the same day; its 13 decisions are decisions 1–13 below). **Not built yet.** Details the plan left open
> are filled in here, marked "*Confirmed by the owner 2026-11-11*" (the owner's yes to all four, in the testbed):
> overrides a layer does not read (decision 4a), the unit suffix for fractions and enums (decision 5), what
> `authored` holds for a banded profile and for a field a volume does not set (decision 7), and how each override is
> applied within the order the plan set ("Where the overrides sit").
> Smaller details follow existing behaviour and are not marked: names matched ignoring case (as `set_weather` and
> ADR-0024 do), a field left out is unchanged, and `at` in centimetres (RS's world unit).
> **Note 2026-12-08:** built, in commits of 2026-11-11 and 2026-11-12 (`9b35b41c` to `b6ad8b97`). `set_environment`
> and `get_environment` are registered (`Private/Api/SensorApiHandlers.cpp`) and handled
> (`Private/Api/Handlers/ThermalHandlers.cpp`); the run file `-RSEnvironment=<path>` is read
> (`Private/Control/ThermalEnvRunFile.cpp`); every `TrackedActors` frame writes `properties.rs.environment`
> (`Private/Control/SensorWorldTrackedActors.cpp`); `set_weather` is no longer a method.

## In plain terms

A script should be able to set the weather and climate of a running scene, read them back, and find them in the
recording, without opening the editor. Today it cannot do that cleanly. `set_weather` writes into the placed
weather volume, or into the climate profile *asset* itself, so in the editor a change made during one PIE run can
still be there in the next. It cannot undo a change it made, and it covers only part of the weather.

From now on each world holds **one runtime environment state**. It starts from what was authored in the level (the
climate profile assets and the weather volumes) and is changed only through RS. Nothing is ever written back to an
asset. One JSON format, with the same field names, is used everywhere: by a run file read at startup, by
`get_environment` and `set_environment`, by the per-frame recording, and by the editor asset's fields.

```json
{
  "world":   {"climate": {"air_temperature_mean_c": 12.0}, "weather": {"humidity_pct": 85.0}},
  "volumes": {"StormCell": {"weather": {"precipitation_rate_mm_per_h": 5.0}}}
}
```

## Context

- **The FIXME this settles** (`UThermalWorldSubsystem`, above `SetWeather`): `SetWeather` writes the named volume,
  else the first registered unbound volume, else the loaded `DefaultClimateProfile` asset (never a transient one).
  The asset is written in place, with no copy and no dirty mark. In the editor PIE shares that asset, so the air pin
  (which nothing in RS clears) and every other write carry into later PIE runs, and are saved if the asset is saved
  for another reason. On a `UBandedClimateProfile` the write lands on its base fields, which apply only outside every
  band. A volume target writes the placed volume's fields and arms its `bOverride_*` flags, which nothing clears
  either.
- **A profile is applied as a whole** (`ApplyClimateProfileToEnvironment`). Its air pin sets both the air
  temperature and the reference air its fixed sky was authored against (ADR-0031); without a pin the reference air
  is the daily mean. A `UBandedClimateProfile` applies the inner profile of the first band that holds the point, and
  its own base fields only outside every band.
- **The layers today** (`UThermalWorldSubsystem::GetEnvironmentAtHour`): the `FThermalEnvironment` member defaults,
  then the `DefaultClimateProfile` (the "bedrock"; null is allowed), then every registered `AWeatherEnvironmentVolume`
  that contributes at the point (unbound ones, and bounded ones whose brush or soft skirt holds it), in ascending
  `Priority`. Each volume builds its whole contribution from the result so far (its profile, its inherit flags, its
  own `bOverride_*` fields), then mixes it in by its spatial weight: weight 1 replaces, a weight in (0, 1) blends
  (`LerpEnvironment`). Weights are not summed or normalised. ADR-0004 (environment as volumes) and ADR-0018 (weather
  as a spatial field, bands and weight) set this up; ADR-0030 decision 2b sets how a volume's precipitation reaches
  the sky. The sky's precipitation is seeded from the bedrock's and grows with each volume's
  (`SkyPrecipitationIntensity_mm_per_h`), so a precipitation value counts for the sky only if it is in place before
  those two steps.
- **Two sets of defaults.** With no profile, the bedrock is the struct's own member defaults, which differ from a new
  profile's: air a constant 20 °C against a daily cycle of 15–25 °C, sun gains 20/15 against 35/35, sky openness
  0.3 against 1.0.
- **Three weather fields do nothing.** Fog density, visibility and droplet size are stored, blended and logged, and
  no physics reads them. Fog density only sets `EPrecipitationType::Fog`, which the physics treats as Clear; the
  thermal-inputs reply reports it as `"fog"`.
- **No standard covers this.** A read of ASAM OpenSCENARIO `Environment`, ASAM OSI, CARLA `WeatherParameters` and
  DIRSIG's thermal weather input (in the testbed, 2026-11-11) found no climate layer, no way to clear an
  override, conflicting units and wind conventions, and fog stated everywhere as a visual range in metres. So RS keeps
  its own names, with the unit in each.
- **`FJsonObject` keys ignore case** (ADR-0044 decision 6): two volume names that differ only in case arrive as one.

## Decisions

1. **One runtime state per world.** `UThermalWorldSubsystem` holds the world's overrides and each named volume's
   overrides. They are seeded empty, sit on top of the authored assets, and live and die with the world. Nothing in
   RS writes a climate profile or a volume at runtime.
2. **The format** is `{"world": {...}, "volumes": {"<name>": {...}}}`. Each layer holds a `climate` group and a
   `weather` group. There is no default target: every change names its layer. A volume is named by its ADR-0024 name
   (its `RS_Name` tag, else its FName), matched ignoring case. A name that does not match exactly one registered
   volume refuses the whole call, and nothing in it is applied. A volume in a level not loaded yet is unknown. When a
   volume unregisters, its overrides go with it, with one log line naming it.
3. **`null` at any level clears everything below it**: a field, a group, the world (`"world": null`), one volume, or
   every volume (`"volumes": null`). There is no `clear` flag. A field that is left out is unchanged.
4. **The fields.**

   | group | wire name | C++ name | what |
   |---|---|---|---|
   | climate | `air_temperature_mean_c` | `AirTemperatureMean_C` | daily mean air temperature |
   | climate | `air_temperature_range_c` | `AirTemperatureRange_C` | daily swing, peak to trough |
   | climate | `air_temperature_peak_hour_h` | `AirTemperaturePeakHour_h` | warmest hour |
   | climate | `clear_sky_model` | `ClearSkyModel` | `"humidity"` or `"fixed"` (ADR-0030) |
   | climate | `clear_sky_temperature_c` | `ClearSkyTemperature_C` | the fixed model's clear-sky temperature |
   | climate | `convection_coefficient_w_per_m2k` | `ConvectionCoefficient_W_per_m2K` | still-air convection |
   | climate | `solar_bulk_gain_c` | `SolarBulkGain_C` | the sun's bulk warming |
   | climate | `solar_surface_gain_c` | `SolarSurfaceGain_C` | the sun's surface warming |
   | weather | `air_temperature_c` | `AirTemperature_C` | air temperature, held at every hour |
   | weather | `humidity_pct` | `Humidity_pct` | relative humidity |
   | weather | `cloud_cover_frac` | `CloudCover_frac` | cloud cover, 0–1 |
   | weather | `precipitation_rate_mm_per_h` | `PrecipitationRate_mm_per_h` | precipitation rate |
   | weather | `wetness_frac` | `Wetness_frac` | how wet the ground is, set by hand, 0–1; -1 (the default) = from the rain (added 2026-12-30, ADR-0066) |
   | weather | `wind_velocity_m_per_s` | `WindVelocity_m_per_s` | wind, a world vector `[x, y, z]` |

   **Deleted:** fog density, visibility and droplet size, and `EPrecipitationType::Fog`. Fog comes back as
   `fog_visibility_m` when there is fog physics. **Asset only** (never on the wire): sky openness (a property of the
   place, not the weather), the two air-temperature curves, the wind-actor binding (`WindActor`, `WindUnitScale`; a
   wind override replaces whatever wind it resolves), and a volume's structure (its profile, `Priority`, `bUnbound`,
   blend radius, inherit flags). Precipitation phase (rain or snow) stays derived from the composed air temperature
   (ADR-0018).

   **4a. Overrides a layer does not read.** *Confirmed by the owner 2026-11-11.* A climate override on a
   volume that has no climate profile has nothing to act on: it refuses the whole call, with the reason, like an
   unknown name. The other cases are accepted, with one Warning per call naming each such field and why: a field the
   layer's profile does not read (range or peak hour under an air-temperature curve, peak hour under a diurnal shape
   curve, the clear-sky temperature under the humidity model), in any of its bands; and a climate field a volume's
   inherit flag replaces with the value from below. They are not refused, because the call may change the model in
   the same breath, and a banded profile may read the field in one band and not another. `get_environment` with
   `at` shows what applies at a point.
5. **Names.** RS units, with the unit in each name. C++ keeps PascalCase with a `_Unit` suffix; the wire keeps
   snake_case. One mechanical rule maps them: the part before the unit goes from PascalCase to snake_case, the unit is
   lowercased, joined by `_` (`AirTemperature_C` ↔ `air_temperature_c`). Units come from one list (`C`, `h`, `pct`,
   `frac`, `mm_per_h`, `m_per_s`, `W_per_m2K`), which is what maps a wire unit back to its C++ spelling; going back,
   the longest unit that ends the name wins (`precipitation_rate_mm_per_h` is `mm_per_h`, not `h`). A test holds
   every field to the rule both ways. *Confirmed by the owner 2026-11-11:* a fraction from 0 to 1 takes `frac`;
   an enum takes no unit, and its values go on the wire as its names in lower case. Asset fields are renamed to the
   rule, with `[CoreRedirects]` so saved assets keep their values. Air temperature has one name everywhere: the
   profile's air pin and the volume's air override both become `AirTemperature_C`. A volume's authored wind stays
   relative to the volume (it turns with it) and is named so; the wire's wind is always a world vector.
6. **`set_environment`** changes climate and weather at any time. It never touches surface temperatures: a script
   that wants a settled scene calls `thermal_diurnal_spinup` or `thermal_cold_start_levels` afterwards.
7. **`get_environment`** selects as `set_environment` names: `{}` is everything, `{"world": true}` the world,
   `{"volumes": ["A", "B"]}` those volumes. Per layer it returns `authored` (read-only, every field) and `overrides`
   (only what was set; safe to send back as a `set_environment` call). *Confirmed by the owner 2026-11-11:* a
   volume's `authored` holds `null` for a field the volume does not set (it has no profile and no authored override
   for it, or an inherit flag covers it), and its wind as a world vector; a banded profile's `authored` holds its
   base fields, and the values inside a band are read with `at`. `{"at": [x, y, z]}` (centimetres, world) returns the values in
   effect at that point and the layers that apply there, in apply order: `{"layer": "world"}`, then
   `{"layer": "volume", "name": ..., "weight": ...}` for each contributing volume. Each layer mixes into the result so
   far by its weight: 1 replaces; 0.35 is 35 % this volume and 65 % what was below.
8. **Run file.** `-RSEnvironment=<path>` names a file in the same format, read once per process and applied to each
   game world before its first frame, through the same code as `set_environment`. Never to the editor's world. A
   missing file, bad JSON or an unknown volume name logs one Error naming the problem, and the engine quits with a
   failure code. There is no ini route. *Amended 2026-11-11, at the build:* a refusal in a PIE world ends that PIE
   session instead of the editor process (kept by the owner, 2026-11-12).
9. **`set_weather` and `rs.Weather.Set` are deleted**, with no shim and no alias. The RS merge notes and each
   consumer's repin note say so.
10. **Time of day is not in the format.** It keeps its own RPCs.
11. **Recording.** Every `TrackedActors` frame carries `properties.rs.environment`: the `authored` + `overrides`
    pair for the world and every registered volume, keys sorted, never left out (the reading rule of ADR-0047
    decision 3: read each frame as written; nothing carries forward).
12. **One set of defaults.** A world with no climate profile resolves from a default-constructed profile, not the
    struct's own member defaults, and logs `[NoClimate]` once per world.
13. **`raw/` is the clean channel.** The thermal sensor's `raw/` keeps its name and stays noise-free; the docs say
    so. No `sensor_config.json` field marks it: the noise settings already written there (`netd_c` and the detector
    stages) say what the noisy copy (`debug_measured_temp`) got.
    *Amended 2026-11-12, at the build:* only `netd_c` was written; the other detector-stage settings were not. They
    are now written beside it in `thermal_config`, always, stage on or off (owner, 2026-11-12). They are the settings
    as the session opened: a `configure_sensor` during a session is not recorded.
    *Amended 2026-11-12, at the build:* the settings are now recorded per frame too, as `thermal_stats.detector`
    (the same keys, plus the display window a stuck dead pixel reads), taken at capture; the export fills the
    detector stack from that snapshot, never from the live config (owner, 2026-11-12). `thermal_config` stays the
    session-open copy.

### Where the overrides sit (the layer order)

*Confirmed by the owner 2026-11-11: where each override is applied.*

1. **The bedrock.** The profile that applies at the point (the `DefaultClimateProfile`, or a default-constructed one
   when there is none, decision 12; for a banded profile, the selected band's profile, or its base fields outside
   every band) is applied with **every world override**, climate and weather, read in place of the profile's own
   field (the asset is never copied or written; *amended 2026-11-11, at the build:* the first text said "a runtime
   copy", which the code does not need). So
   `air_temperature_c` acts exactly as the profile's air pin does today (it also sets the reference air of a fixed
   sky), a precipitation override seeds the sky's precipitation, and a wind override replaces whatever wind the
   profile resolves, its wind-actor link included.
2. **Each contributing volume**, in ascending `Priority`, built as today from the result so far: its profile, with
   **its climate overrides** read in place of the profile's fields; its inherit flags; its authored `bOverride_*` fields; then **its
   weather overrides**, so a runtime override wins over what was authored. All of this comes before the volume's
   precipitation reaches the sky, and the contribution mixes in by the volume's spatial weight, as today.
3. The derived values, once, at the end (precipitation phase, sky), as today.

With no override set anywhere, every point resolves exactly as it did before this decision, except in a world with
no climate profile (decision 12).

## Consequences

- No runtime path writes an asset. A PIE run can no longer leave weather behind for the next one.
- Every consumer that calls `set_weather` changes to `set_environment`; each consumer's repin note says so in one
  line.
- Every new `TrackedActors` frame grows by the environment entry (*measured at the build, 2026-11-12:* +2,227 bytes per frame on S09_Outdoor, the world
  and two volumes, about 1 KB per volume, because `authored` writes all 13 fields, nulls included). A reader treats a frame
  without `properties.rs.environment` as older than this decision, never as an error.
- **The world layer sits under every volume.** A `set_weather` call with no name that reached an unbound volume
  today moves to that volume by name, not to `world`: a world override does nothing where a volume with a profile
  applies at weight 1, except for the fields that volume's inherit flags take from below. Stages S08, S09 and S11 and two testbed scripts move to the new RPC on that rule. S08 loses
  its fog case and the clause that asserted fog does nothing.
- Deleting `EPrecipitationType::Fog` removes `"fog"` from the thermal-inputs reply's `precipitation_type` and from
  the schema.
- A stage whose world has no climate profile may change output once, under decision 12; each such change is recorded
  where it lands.

## Not in this decision

- Fog physics (`fog_visibility_m`).
- Weather that changes on its own over time (keyframes, an observed series), and smooth transitions between states.
- Thermal and visible weather agreeing (RS has no link to UE's fog, cloud or sky).
- An export to ASAM names and units.
- A console command to replace `rs.Weather.Set`.
- Physics follow-ups: cloud cover reducing the sun's warming, humidity varying through the day, merging the two sun
  gains.
- Where each sensor's noise goes (a testbed idea, not scheduled).

## What would make it wrong

- A consumer that needs weather to change on its own during a run would need time-varying sources. They add on top of
  this state without changing the format, unless they need a field this format cannot hold.
- If the world-layer override ever has to sit *inside* a banded profile's bands (one band warmer, the others not),
  one override per layer is too coarse.
- If a consumer needs a climate override on a volume with no profile (decision 4a), the volume would need a profile
  of its own to carry it, built from what is below it. That would be a larger change.
- Rule 5 needs a unit (or `frac`) for every number field. A field with a unit the list does not have adds it to the
  list; a field whose unit cannot be written in a name breaks the rule.
- Volumes of equal `Priority` have no fixed apply order today (the sort is not stable), so the layer list `at`
  returns can change order between runs for them. If a consumer relies on that order, the sort needs a tie-break.
