# 0004 — The environment is a stack of volumes (not sensor settings); parameter homes; no per-sensor overrides

## In plain terms

The "weather and surroundings" — air temperature, sky temperature, cloud cover, wind,
time of day, indoor vs. outdoor — belong to the *world*, not to the *camera*. You
describe them by placing **environment volumes** (boxes, like fog / post-process
volumes): an unbounded one for "outdoors, summer, 2 pm"; a smaller one inside a
building for "21 °C, no sky, still air"; another for the walk-in freezer. Inner
volumes win where they overlap, and a volume only overrides the settings it cares
about — the rest fall through to the volume around it. Every parameter then has one
obvious home: *what an object is* lives on the object; *what the world is* lives in the
volumes; *how a camera measures* lives on the sensor. Cameras never get to disagree
with each other about what the weather is.

## Decision

- **Environment parameters** — air temperature / climate profile / time of day, cloud
  cover, sky temperature, sky openness, wind, the base convection coefficient, the base
  solar intensity — live in a stack of **`AThermalEnvironmentVolume`** actors, shaped
  like post-process volumes: a brush region, a `Priority`, per-parameter `bOverride_X`
  flags, an optional `BlendRadius` (soft boundaries — flagged TODO for v1), referencing
  a `UThermalClimateProfile` data asset or inline values, and a `bUnbound` flag
  (**default `false`**, PPV convention). `UThermalWorldSubsystem` holds a
  `DefaultClimateProfile` (a shipped "temperate" preset, or null → the
  `FThermalEnvironment` member defaults; *amended 2026-11-11 by ADR-0048 decision 12: null → a
  default-constructed profile's values, with a `[NoClimate]` Warning*) as the always-present **bedrock** — so a scene
  needs *no* volume at all to have a sensible environment. `bUnbound = true` means
  "ignore my geometry, apply everywhere" — it just overrides the bedrock globally;
  there is **no "nested unbound"** (an unbound volume's geometry is meaningless, so
  "bounded by another unbound volume" is a non-concept — `Priority` breaks ties where
  multiple unbound volumes apply). Nesting resolves only for *bounded* volumes: at a
  point you're inside whatever bounded volumes contain it (`AVolume::EncompassesPoint`),
  highest `Priority` wins; an inner volume that pokes past the outer's edge applies only
  the inner there. So the resolution order is **bedrock default ← `bUnbound` volume(s)
  by priority ← bounded volume(s) containing the point, by priority**.
- **Resolution seam**: `UThermalWorldSubsystem::GetEnvironmentAt(location)` returns the
  resolved parameter set (with `AirTemperature_C` already evaluated at the current
  `TimeOfDay_Hours` and `SkyTemperature_C` already cloud-lerped); the solver (and,
  later, the per-pixel material) call it. v1 resolves *per object* (one query at the
  centroid); per-*pixel* resolution (the indoor face of a wall reflecting indoor air
  while the outdoor face reflects sky) is a later additive refinement the seam already
  supports.
- **These parameters move *off* `FThermalConfig`** — air/sky/solar/wind are properties
  of the world, not the camera. `FThermalConfig` keeps only measurement (NETD,
  integration time, spectral band — future), display/export remap (`MaxDisplayTemp_C`
  …), and the axis-3 artistic-exaggeration knobs (`SurfaceVariationStrength`,
  `HeatSourceGain`, …).
- **Parameter homes** (one home per parameter, by the question it answers):
  *object* (`UThermalObjectComponent`) = ε, α, shape/geometry, dynamics mode (Tier), τ /
  heat-capacity, per-object `SkyViewFactorOverride`; *environment* (volume stack →
  subsystem default) = the list above; *sensor* (`FThermalConfig`) = measurement +
  display + axis-3 artistic knobs.
- **Precedence**: object's `SkyViewFactorOverride` (if set) clamps the geometric sky
  trace; otherwise the environment field is `subsystem default ← volume(s) by Priority,
  per-parameter bOverride_X`.
- **Sensors do not override the environment.** The environment drives the *bulk
  physics* and the world has one thermal state — a per-sensor environment override
  would mean N parallel thermal worlds. Domain-randomising "apparent ambient" across
  many captures of one moment is a **post/export temperature remap** (`T' = a·T + b`),
  not a sensor setting. If a *rendering-only* override is ever genuinely needed it is
  added then, scoped to rendering, never physics.

## Why

"Ambient temperature" sitting on the sensor was a category error inherited from
simpler thermal-sensor designs — and it makes indoor/outdoor, microclimates, hot/cold
zones, and seasonal scenes impossible to express cleanly. Volumes (a) match how UE
users already think (post-process / audio / fog volumes), (b) make "where" and "what"
composable (an inner box states only the difference), (c) give one obvious home per
parameter, and (d) keep the world's thermal state single and shared. The
`GetEnvironmentAt` seam means the volume system can be a bare-bones box in v1 and grow
(blend radius, per-pixel resolution, more parameters) without a rewrite — satisfying
the ADR-0001 litmus test.

## Consequences

- `FThermalConfig` shrinks; scripts that set `Config.AmbientTemperature_C` etc. break
  and move to the environment API — acceptable, there are no external users yet
  (see the no-backward-compat-during-dev-push policy).
- The "environment model" milestone (M3.10.7) carries the `GetEnvironmentAt` seam, a
  bare-bones `AThermalEnvironmentVolume`, and the off-sensor migration together — plus
  the diurnal cycle and cold-sky longwave, which are the first real consumers of it.
- One volume primitive covers indoor/outdoor, hot/cold zones, and (with a climate
  profile) seasons — one concept, many uses.
