# 0026 — The thermal surface-state contract: C++ owns levels, materials own zero-mean patterns, the sensor is a stateless camera

> **Status (2026-09-01): Accepted — as built for the C++ half; the material half is pending.**
> Decided in the 2026-08-31 de-risk session (the thermal host project's `docs/plans/2026-08-31-thermal-surface-state-derisk.md`, Q1–Q11),
> drafted as `docs/THERMAL_SURFACE_STATE.md` there, reviewed by the owner 2026-09-01 ("no issues"),
> and implemented on an RS branch named for the thermal host project by plan Tasks 1–8: `69a71c9` (one clock) · `005562d` (solves report)
> · `362f04f` (capture costs) · `2987c23` (S13 stored-heat red) · `eb3bdfc` (diurnal anchor fixture)
> · `67c25da` (one pure `ComputeEquilibrium_C`) · `d0966d4` (level registry) · `b6124ed`
> (pin/release RPC) · `c1d6dc3` … `b8857e0` (the sensor goes stateless; sky encoding). The
> material half (`MF_ThermalCore`, the pushed pattern mean consumed by the graphs) is plan Task 9.
> **Status (2026-10-04): the material half is built too** — plan Task 9, `05315c8` (`MF_ThermalCore`
> + `ThermalSurfacePattern.ush`: zero-mean patterns about a pushed `PatternMean`; the landscape
> reads `Land_PatternMean`) · `77a8aef` (swapped into `M_ThermalPass`; the original kept as
> `M_ThermalPass_pre_T9`) · `e651934` (review fixes). ADRs 0027–0033 build on it.
> The mathematics is NOT restated here: `docs/references/RESEARCH_tier1_reference_model.md`
> (the thermal host project) eqs 1–11 and its golden scenarios S1–S7 (now `ThermalEquilibriumGoldenTests.cpp`).
> **Note 2026-12-08, on decision 6:** the sensor holds no temperature, no clock and no copy of the physics: the
> levels are in the world subsystem's registry and advance on its clock. Its config does hold the material values
> it registers levels with: the material library (`Config.MaterialLibrary`), the untagged fallback
> (`Config.UntaggedFallback`), the ambient pool's values (`Config.AmbientThermal`; under `UntaggedFallback = StencilClass`, where the palette has an entry
> for class 0, the ambient level takes that entry's values instead) and the landscape's
> (`Config.LandscapeThermal`), all in `ThermalSensor.h`. A shared level (a class, a type, an inline override, the
> ambient pool) reads its environment at the sensor that registered it. With two thermal sensors in one world, the
> last registration's material values and probe point stand (`UThermalWorldSubsystem::RegisterLevel`).

## In plain terms

A thermal image of a surface is two things added together: a **level** — one bulk temperature
for "this kind of thing" that remembers heat and follows the day — and a **pattern** — the
per-pixel structure the sun and the shape add on top (this face lit, that crease warm). Before
this decision the two halves disagreed about who owned the sun: the material subtracted the
mean of its sun pattern (an inline `−0.25` nobody could find), assuming the level carried that
mean; but three of the four ways a pixel got its level pushed plain air temperature, so every
shaded pixel read *colder than air* and nothing in the library path stored heat overnight —
the two defects the M1 signature checklist exposed. Underneath, the sensor
kept its own private copy of the physics and its own clock, so two cameras simulated two
worlds and a frozen clock did not freeze the picture.

The decision draws the line once: **C++ owns every level, per key, including the sun's mean
share; the material owns patterns that are zero-mean about that level, with the mean pushed
in as a parameter; the sensor owns nothing thermal.** Everything else — one equilibrium
function, one clock, pin/release, sky-in-the-empty-pixels — follows from where that line is.

## Decision

1. **Level (Axis 1) — C++, per key.** A key is what owns a level: a `UThermalObjectComponent`,
   a stencil/seg *class*, a material-library *type*, a tagged per-actor *override*, or the one
   *landscape*. Levels live in the world subsystem's registry (`FThermalLevelKey` — value
   identity, no object pointers — → `FThermalLevel`), created by whatever creates the MID
   that renders them, and pushed each capture as `BaseT_C` / `Land_BaseT_C`. The level
   includes the mean solar share (`DeltaSolar_C`).
2. **Pattern (Axis 3) — material, zero-mean about the level.** The mean correction is a
   **pushed parameter** computed in C++ beside the level: `PatternMean` (0.25 = the sphere
   mean of `max(0, cos θ)`, correct only for isotropic meshes) and `Land_PatternMean`
   (sin elevation for flat terrain). The shadow factor gates the *incident* term only, so a
   cast shadow is the coldest deviation. No pattern constant is ever hard-coded in a graph;
   the per-pixel formula lives in a `.ush` function behind ONE `MF_ThermalCore` consumed by the
   mesh material and the landscape function alike (material half — Task 9).
3. **One equilibrium.** `ComputeEquilibrium_C` (pure; inputs struct → °C) and `StepLevel_C`
   are the only implementations; every key differs only in how its inputs are *resolved*.
   A term a key cannot have resolves to its neutral value explicitly. `F_sky` is an authored
   `FMaterialThermal::SkyViewFactor` (default 0.5; 1.0 for open ground), not a constant.
4. **One clock.** Every thermal dt is thermal-clock simulated seconds. Rate 0 freezes every
   level and component; a key created while frozen is cold-started by its creator. Solves
   advance the clock and return `{converged, iterations, components}` over RPC; an empty
   registry is an error, not a silent no-op. A third path advances it: `advance_thermal_seconds`
   (2026-09-01) integrates an exact span of simulated seconds — moving time-of-day per step, since
   it is the same clock — and returns `{seconds_advanced, steps, components, internal_step_s}`;
   it is how a test asks for elapsed time without a wall-clock sleep. Per-frame environment
   snapshots (keyed by the capture's frame number) feed decode, apparent temperature and
   metadata — identity, not freshness (ADR-0025's idiom).
5. **Declared ↔ simulated is a property of each key, not a scene mode.** A *pinned* level
   holds an authored value (Tier 0 = "pinned forever"); a *released* level relaxes on its τ.
   `pin` / `release` are runtime RPCs; a release relaxes from the pinned value, never
   teleports. A *level-affecting* material change re-seeds a released level at its new T_eq;
   a cosmetic change preserves state; a pin always survives. The field set that defines
   "level-affecting" is one function (`FMaterialThermal::LevelEquals/LevelHash`), shared by the
   registry, the inline-key hash and `AdvanceLevels` — extend all three together.
   **A pin is refused when nothing would read the level** (2026-09-20 — the owner DELEGATED this
   open call to the implementing session's recommendation rather than choosing it directly; the home
   of the −32008 `ThermalLevelOwnedElsewhere` family, previously recorded only at the code site
   and, for member keys, in ADR-0027 2b). Declaring a temperature nothing renders is not a
   declaration, it is a disagreement between `get_levels` and the image with nothing to flag it,
   so it is refused at pin time — the only moment that can say why and name the route that works.
   Refused: an `actor_override` key whose actor's temperature is owned by a non-directional
   component or a data texture that loads (H8b/H8c/H8e — there the level is also DELETED by the
   next rescan); an `actor_override` key whose `RS_Thermal=` tag FIXES the temperature, because
   `bUsesTier1` is false for a fixed binding and the one reader of an ActorOverride level is
   never taken — that level is not deleted but STRANDED, registered and solved for ever and read
   by nothing; and a class/type MEMBER key on an actor the bind path binds at all (ADR-0027 2b).
   Still legal, and deliberately: a key naming no actor (pinning ahead of a spawn), and a
   tagless or DYNAMIC-tagged actor's `actor_override` key — there `bUsesTier1` is *usually* true
   and that level is what the MID reads. **The guard is not complete, and the gap is stated
   rather than papered over**: it reads the TAG's own fields, so a class whose PALETTE entry is
   fixed (`RS_Seg=Person` → the Skin preset) carrying a tag that sets no temperature
   (`RS_Thermal=offset=15`) still reads as dynamic, is accepted, and strands — as does pinning a
   tagless actor and tagging it fixed afterwards, which no pin-time test can see. The RPC has no
   sensor and therefore no palette to resolve with; the complete fence is the BIND PATH reporting
   a fixed binding whose ActorOverride level is pinned. `DEBT(correctness)` at the guard.
6. **The sensor is a stateless camera.** Passes, encode/decode, RadianceModel → DetectorStack
   → Display; no thermal cache, no physics copy, no clock. Any number of thermal cameras
   observe one coherent state; Python/RPC drives state with or without a camera.
7. **Empty pixels encode sky, not air.** The material-pass background arrives as a VALID
   all-zero G-buffer pixel (measured); `ε = 0` at `F_sky = 0` decodes to exactly
   air by the radiance balance. Background now carries NaN in the surface channels (no
   surface exists) and the frame's sky temperature in the apparent/measured image, with
   `background_px` in the metadata.
8. **Units.** °C end-to-end; Kelvin only inside radiance math (fp16 resolution argument:
   1/64 °C near 20 °C vs 1/4 °C near 300 K in the RGBA16f G-buffer).
9. **Validation** is by execution, both modes (ADR-0008): golden scenarios (offline), step
   response (S03/S05 idiom), the invariant stage S14 (sphere = mesh path, plane = landscape
   path: mean rendered surface T == pushed level), the published-diurnal-curve anchor fixture
   (`verify_tier1_diurnal.py`, 12/12), a frame-cost print in every stage run (>20 % regression
   needs a stated reason). S13 asserts per-type stored heat (frozen clock ⇒ B == A), per-pixel
   radiance closure, every library type owning a level, and background = sky.

## Considered options

- **Keep the sensor-side caches and fix the per-type push only** (add `AdvanceTypeBulkT`,
  the DEBT comment's suggestion). Rejected: a third copy of the physics, a private clock kept,
  two cameras still two worlds; the class of bug that produced M1's defects stays possible.
- **Put the mean solar share into the pattern instead of the level** (positive-only patterns,
  the landscape's old convention). Rejected: the level then never carries the sun, so nothing
  stores solar heat overnight, and shade reads at the level rather than below it.
- **Hard-code the pattern mean per geometry class in the graphs.** Rejected: 0.25 is the mean
  only for isotropic normals; the landscape's mean is elevation-dependent; the next geometry
  class silently re-breaks a constant, and a constant in a graph is invisible to every audit
  tool the project has (the `−0.25` cost a day to find and its intent was lost).
- **A separate "declared object" code path (Tier 0).** Rejected in favour of pin/release on
  the same level: one mechanism, and the mid-capture transient (release a 90 °C engine, watch
  it cool) comes for free.
- **Per-instance state for library-bound objects.** Rejected as the default (O(types) shared
  state is the library's semantics: static background); objects needing their own memory
  escalate through the existing ladder (`RS_ThermalDynamic=` / a component). A moving actor
  is never library-tier.

## Consequences

- **Kept:** ADR-0001's claim (structure-correct, self-consistent; never absolute °C — the
  ~13 °C plate offset stays parked), ADR-0002's zero-mean discipline (now enforced by a stage,
  not review), ADR-0003's tier ladder (completed: every key participates), ADR-0008 both-mode
  validation, ADR-0010's auto-realism baseline (its per-class cache is gone; the micro-variation
  layers become zero-mean in Task 9), ADR-0020/0022 per-slot binding (each type now owns a level).
- **Changed for consumers:** `rs.Thermal.ResetSensorBulkCache` → `rs.Thermal.ColdStartLevels`;
  `GetCurrentBulkT_C` deleted; new RPCs `pin_thermal_level` / `release_thermal_level` /
  `get_thermal_levels`, solves return a report and error on an empty registry; per-frame
  metadata gains `background_px` and snapshot-stamped `time_of_day_h`; `sensor_config.json`
  gains `spectral_mode`. Coordination notes for a consumer project ride in the commits named above.
- **Interim, measured:** until Task 9 the landscape material is positive-only, so lit terrain
  double-counts the level's mean solar share (S07 terrain 51 → 74 °C; S09 noon bands 13–20 °C
  hot); S09's committed image baselines are regenerated only after Task 9.
- **Accepted approximations with horizons:** linearized `h_r` per step; no conductive coupling
  between bodies; non-geometric sky-view everywhere (per-pixel occlusion when checklist B3
  must score); single-band graybody, diffuse-only, no atmosphere; water isothermal; fp16
  1/64 °C floor; the sun driver (`URsSunDriverComponent`, plan Task 10) amends "RS does not
  position the sun" — RS may drive the light when the component is added.
- **Later-column mechanisms with named seams:** a second additive radiance layer (plumes),
  angular emissivity at encode (needs an ADR-0001 amendment), an Axis-4 ping-pong RT (ghosts,
  handprints, frost-in-shade), per-region skeletal archetypes, spatial water temperature.
