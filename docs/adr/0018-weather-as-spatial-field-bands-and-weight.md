# 0018 — Climate is a world-anchored spatial field; weather is composable moving overrides (one volume type, two roles)

> **Status (2026-06-15):** Accepted. Extends ADR-0011 (weather-state-is-spatial),
> ADR-0017 (baked field for area consumers), ADR-0004 (environment-as-volumes),
> ADR-0006 (surface conditions). Decided via `/grill-with-docs` + a 4-lens
> adversarial review (usage / physics / architecture / skeptic). Builds an idea of the
> original thermal repo and is the pass that **wraps up weather**; v2 (dynamic/temporal) and v3+
> (cross-sensor/visual) stay deferred with markers.
>
> **Supersedes this ADR's own first draft** (a per-volume band-list along a single
> axis): the adversarial review showed that put spatial variation on the wrong
> object and could not express the flagship "desert + valley + snow-capped
> mountain" scene (it needs an X/Y gradient *and* a Z structure at once, which a
> single per-volume axis forbids). The model below is the reframe.

## In plain terms

Two things vary across a scene, and they are **not the same kind of thing**:

- **Climate** — the slow, world-anchored baseline of a *place*: this region is
  desert, that valley is cooler, air gets colder with altitude, a freezing line
  sits at some elevation. It does **not move**.
- **Weather** — the transient, often **moving** state passing *through*: a rain
  cell, a fog bank, a front advancing across the terrain.

The first draft conflated them (a band-list trying to hold both a world-fixed
snow-line and a moving front in one volume → an unresolvable "does this ride the
volume or stay world-fixed?" coordinate choice). The reframe keeps **one volume
type** but uses it in **two roles**, composed by the priority stack + overrides
RS already has:

- **Climate baseline** — an **unbound** (or large), **world-anchored**, stationary
  volume carrying the macro baseline (diurnal / seasonal) **and** the spatial
  structure (desert→valley→mountain, altitude cooling).
- **Weather event** — a **bounded** volume that **may move**, which by default
  **dictates** its environment but **flag-inherits** what it should read from the
  climate underneath (a front: dictate precip presence, inherit air temperature).

These are not enforced roles — just per-field inherit configurations of one volume
type (see Decision). An interior pocket (hangar/freezer) is the same mechanism with
nothing inherited.

## Decision

### One type; composition is dictate-by-default, inherit-by-flag (no class split, no "role" enforcement)

`AWeatherEnvironmentVolume` is unchanged in *kind*. There is **no enforced
climate/weather role** — the distinction is purely how an author configures one
mechanism: **per-field inherit flags** on bounded volumes.

**Composition rule (Body's call, 2026-06-15):** a bounded volume **dictates** its
environment — the topmost containing volume **wins outright, per field** (hard
overwrite over the unbound/outer stack). It does **not** inherit from the volumes it
sits within **unless a per-field "fall back to outer" flag is set**. This is order-
independent (topmost-wins-per-field), and it inverts today's all-or-nothing default
(null profile = inherit all / set profile = dictate all) into per-field control.

This dissolves the climate/weather "roles" into configurations of the same volume:
- **Interior pocket** (hangar / walk-in freezer / furnace room / truck cab) = the
  **zero-config default**: dictates everything, ignores the outside. The common case.
- **Weather front** = **dictate precipitation presence, *flag-inherit* air
  temperature / sky** — so it reads the climate's altitude-varying temp underneath
  and the **snow-line emerges**. A front that did *not* inherit temperature would
  dictate its own and the snow-line could not form — so the inherit flag is the
  load-bearing part of authoring a front.
- **Climate baseline** = the unbound, world-anchored volume carrying the spatial
  field (below).

The earlier "two roles" framing and any `bWorldAnchoredClimate` enforcement are
**dropped**: there are no external users (Scott + Claude), moving an unbound
world-anchored climate volume is ≈ a no-op (the field is world-anchored; the bake
skip-signature already folds volume transform, so it won't go stale), and a
correctness-by-convention concern evaporates once the climate field is world-anchored
by construction. If they move it, they move it.

### Climate as a function of world position (the one new capability)

The climate volume's environment becomes a **function of world position**, not a
constant — the abstraction that idea actually named ("a profile that returns
weather as a function of world position and elevation") and that the mind's
generality rule (#6) demands. Concretely the resolver evaluates the climate
profile **at the query point** rather than applying it uniformly:

- **Constant** profile = the base case (today's behaviour) — backward-compatible.
- **Gradient** = varies in world **X/Y** (desert→ocean).
- **Altitude** = varies in world **Z** (cooler with height; the ICAO env lapse
  ≈ 6.5 °C/km is the authoring anchor — `Ref:`).
- **Bands** = a piecewise-constant function with a transition zone (one *authoring
  form* of the field, no longer a volume feature).

Because it is a function of the full `FVector`, it varies in **any/all of X/Y/Z at
once** — desert gradient *and* altitude structure in one climate volume. It is
**world-anchored** and lives on a **non-moving** volume, so the first draft's
volume-local / moving-coordinate tensions do not arise. The resolver seam is
`EvaluateClimateAt(worldPos)`.

**v1 authoring form is committed to a band-table** (re-review correction — "a
position-function" left unspecified is a *superset* of the rejected band-list, not a
simplification). A `UBandedClimateProfile` holding a list of `{ region predicate,
ClimateProfile }` rows is the **only** v1 authoring form — concrete, inspectable, the
same data the first draft had, now (a) on the *profile* (reusable, world-anchored) not
the volume, and (b) freed of the single-axis restriction (a row's predicate may test
X, Y, Z together). Continuous gradient / lapse-parametric forms are **later additive
subclasses** behind the same seam. Honest framing: the v1 field is the band-table
*relocated* plus the snow-line/role fixes — the relocation is what buys the generality
and the moving-front fix, not a new authoring paradigm.

### The snow-line is emergent, not authored (the composition rule)

A weather-role volume carries **"precipitation is present here, intensity X"** — not
"rain" vs "snow." **Falling-precip phase is derived at each point from the composed
climate air temperature**: the front drops rain where it crosses warm ground and snow
where it crosses the climate's sub-zero elevations. The snow-line *emerges* where the
moving front meets the climate's freezing altitude — and moves correctly with the
front. This resolves the review's "discrete phase-snap at the geometric blend midpoint
is unphysical" finding: phase keys off physical air temp.

**Scope of emergence (re-review correction — it is narrower than "all snow"):**
- **Emergence covers FALLING precipitation phase only** (rain-vs-snow of an active
  front). **Persistent ground state — lying snow from yesterday, frost under a clear
  cold sky, a manually-authored arctic scene — stays an ADR-0006 surface-condition
  coverage**, composed *on top of* emergent precip. Emergence is not allowed to
  *supersede* ADR-0006; a clear warm day must not erase yesterday's snow cap.
- **Phase is synthesised exactly once**, in `GetEnvironmentAt` immediately after the
  priority loop, by mutating `Env.PrecipitationType` (Clear/Rain/Snow stays the wire
  format every downstream `switch(PrecipitationType)` reads — `EvaluateSurfaceConditions`,
  `ComputeEnvFieldTexel`, diagnostics). No consumer re-derives (single-source-of-truth).
- **`Fog` is a separate channel, not air-temp-derived.** The weather volume carries a
  precip-vs-fog distinction; only the precip channel's phase is air-temp-derived. Else
  the shipped R14/S08 fog regresses (there is no 0 °C slot for fog).
- **The existing `bOverride_PrecipitationType` phase punch-through must be removed /
  repurposed to a presence bit.** If a weather volume can force `Snow` directly it
  re-introduces the unphysical uniform snap over warm ground — and the code would
  contradict this invariant (mind rule #9: branch > prose). Weather sets
  presence/intensity (and precip-vs-fog), never the rain/snow phase.

### Spatial weight / soft edges (axis 1, minimal)

`GetSpatialWeight(point) → [0,1]` blends a volume's contribution
(`LerpEnvironment`) instead of overwriting; v1 source = the previously-parked
`BlendRadius_cm` (soft edges, finally applied), relevant mainly to **weather-role**
volumes (a front's soft leading edge). Footprint masks / analytic / 3-D sources
plug into the same seam later. **Weight = 1 / constant climate reproduces today's
behaviour** — existing stages unmoved.

## Alternatives considered (and why not)

- **Band-list on the volume, single per-volume axis** (this ADR's first draft) —
  rejected: cannot express desert-gradient + snow-line together; forces N volumes
  where 1 should do; creates a third combination mechanism; and the moving-front ×
  world-fixed-snow-line case has no correct axis choice. Bands survive only as an
  *authoring form* of the climate field.
- **Climate and weather as separate volume *types*** — rejected: the straddler
  fields (humidity / cloud cover / sky temp) don't cut cleanly and would need heavy
  cross-coupling; it is a larger refactor than I005; and the **role pattern on one
  type + the existing `bOverride_*` punch-through already separates them** (mind
  rule #7: use the existing mechanism). The split is the conceptually cleaner model
  but unjustified until a scene breaks under the role pattern.
- **Explicit per-field lapse rate** — subsumed: an altitude climate function *is* a
  lapse rate; no special field.
- **`LerpEnvironment` lerping all fields** — rejected (review Physics #1): it would
  lerp *derived* fields. See Conditions.
- **Geometric-fraction phase snap** — rejected: phase is physical (see composition
  rule above).
- **3-D / through-air weather field now** — deferred (YAGNI): no consumer
  (volumetric fog, R15 atmosphere) exists; `EvaluateClimateAt`/`GetEnvironmentAt`
  take a 3-D point, so additive later.

## External anchors

- **ICAO Standard Atmosphere** env lapse ≈ 6.5 °C/km — authoring anchor for the
  altitude climate function; wrong for a valley inversion, which the field can also
  author directly.
- **UE `APostProcessVolume`** — precedent for a priority stack flattened CPU-side
  into one result; the climate field extends the flatten to vary per point.
- **DIRSIG** — spatially-varying *surface* fields as 2-D rasters by UV (ADR-0017
  anchor); the climate field is the input side of the same idea.

## Consequences

- The flagship scene works: one unbound climate volume holds desert→valley→mountain
  + altitude; moving bounded weather volumes drop precip across it; the snow-line
  emerges from physics and rides the front correctly.
- The moving-front × snow-line defect dissolves (two composed volumes, each with the
  naturally-correct coordinate behaviour).
- One genuinely new capability to build — the **world-anchored climate field** —
  and it is the *simple* case (world coords, non-moving). Weather-role volumes stay
  simple (uniform override + soft edge).
- **The weather-role interface is frozen; the spatial difficulty is consolidated into
  the climate field** (the single remaining open build). Honest framing (re-review #5):
  this is not "weather is solved" — it is "weather-role = uniform override + soft edge,
  deliberately trivial; desert-gradient + altitude + the snow-line, the three hard
  things, now live in the climate field." v2 (dynamic/temporal) and v3+
  (cross-sensor/visual) deferred with markers.
- Bounded-weather *internal* spatial structure, footprint masks, 3-D, absolute-axis
  bands — all deferred, all additive on these seams.

## Conditions (must be met, not assumed — surfaced by the adversarial review)

1. **`LerpEnvironment(A,B,t)` blends drivers, recomputes derived.** Lerp the
   independent drivers (air temp, cloud cover, humidity, sky-openness); **recompute**
   derived fields (`SkyTemperature_C` via Swinbank + cloud lerp on the blended air
   temp; re-derive `SolarBulkGain` from `h_total`). Lerping the collapsed products is
   a silent, signed error in *every* soft edge. (Physics #1)
2. **Precip phase from physical air temp**, not the geometric blend fraction; weather
   carries presence/intensity only. (Physics #2/#6)
3. **Backward-compat is exact, and tested for the hard cases.** The per-volume
   reduction must start from the **current accumulator** (not a default env) so a
   null-profile / override-only volume degrades to a no-op; fold `bOverride_*` into
   the volume's env **before** the weighted lerp. Compat test must assert the
   **null-profile-override-only** and **three-overlapping-volume** cases, not just one
   weight-1 volume. (Arch #1)
4. **Composition is dictate-by-default, inherit-by-flag** (Body's rule — supersedes the
   weighted-lerp default): topmost containing volume wins per field (order-independent);
   a per-field "fall back to outer" flag opts a field into inheriting the resolved
   outer value. Weighted blend re-enters *only* at an opt-in soft edge; if soft edges
   overlap, accumulate premultiplied-alpha or `PostEditChangeProperty`-warn. (Arch #2)
5. **The bake memo (`EnvKey`) must be REBUILT, not merely dropped — and its cost
   surfaced.** It hashes 4 fields but `ComputeEnvFieldTexel` reads solar + convection
   too → wrong reuse under a varying climate. *And* its air-temp quantum is 0.25 °C
   (~38 m at the 6.5 °C/km lapse), too coarse to resolve a snow-line — two texels
   straddling 0 °C can share a cached rain/snow result. A non-constant climate is the
   *always-on* case here, so "drop the memo" means it is **effectively always off →
   re-opens the earlier bake-cost/RPC-timeout risk** the memo was built to prevent.
   So: derive phase inside `ComputeEnvFieldTexel` at full air-temp precision and
   **re-key the memo on the resolved values** (not coarse-quantise near 0 °C), keeping
   the relaxation memoised (the relaxation is the cost, not the resolve). **Re-run
   `ProbeBakeCost` on a varying-climate + relief fixture and treat a timeout — not
   just "costs more" — as the failure to check.** (Arch #3/#4, re-review #1)

   > **Correction (2026-06-19, slice-4 build — branch > doc, mind #9):** two
   > premises above are wrong against the executing code. (a) **Phase coarseness is a
   > non-issue post-slice-3:** phase is synthesised *before* the memo and the key includes
   > the resolved `PrecipitationType`, so a +0.1 °C (Rain) and −0.1 °C (Snow) texel already
   > get distinct keys — no "straddle 0 °C → shared result" hazard. The continuous drivers
   > are therefore kept **coarse on purpose** (bounding the key count *is* the timeout
   > guard; full-precision keying under a gradient would make every texel unique → cache
   > never hits → timeout). (b) **`ComputeEnvFieldTexel` does NOT read solar:** its only
   > `SolarSurfaceGain` consumer (`T_surf_C`) is dead — the wet-target relaxes from *air*
   > temp (evap-pinned to wet-bulb), a documented v1 approximation. The genuine omission was
   > **convection (+wind)** — `h_c` feeds the wet-bulb `W_env`. Slice 4 keys on convection +
   > wind, excludes solar (keying a dead, spatially-varying field would defeat the memo).
   > The missing solar-on-wet term is filed as a deferred refinement (an idea of the original thermal repo, #76/R16).
   > Varying-climate `ProbeBakeCost` (a timeout fixture) is deferred to the S11 stage (slice 5).
6. **The bake skip-signature must fold the climate-field params** (and — pre-existing
   latent bug — it does not fold `ClimateProfile` today) so an edit invalidates the
   bake. (Arch #6)
7. **World-elevation needs a datum.** UE world-Z ≠ MSL; define the altitude axis
   relative to a named datum / the volume origin, validate it, and do the Z-compare
   in **double** (not against the float ground cache). An absolute claim needs an
   anchor (project contract). (Physics #4, Arch #5)
8. **ADR-0017 cond-1 divergence-guard test — BUILT, sampling inside blend zones and
   at climate-field transitions** (not just interiors), or it passes while #1 is live.
9. **Phase synthesised once, in `GetEnvironmentAt` after the priority loop** (mutating
   `Env.PrecipitationType` to Clear/Rain/Snow — the wire format the three downstream
   `switch(PrecipitationType)` consumers read), and **`bOverride_PrecipitationType`
   removed / repurposed to a presence bit** so a weather volume cannot force a phase.
   (re-review #2/#6)
10. **`Fog` stays an explicit channel, not air-temp-derived** — the weather volume
    carries precip-vs-fog; only precip phase is emergent. Guards the shipped R14/S08
    fog from regressing (no 0 °C slot for fog). (re-review #9)
11. **Emergence is scoped to falling-precip phase; persistent ground state stays
    ADR-0006 coverage.** Lying snow / frost / an authored arctic scene are surface
    conditions composed on top — emergence must not erase them on a warm clear day.
    The ADR does not supersede ADR-0006's stateful coverage. (re-review #4)
12. ~~Mechanical climate-role enforcement~~ — **DROPPED** (Body, 2026-06-15). No
    external users; an unbound world-anchored climate volume is ≈ move-invariant and
    the bake signature already folds transform, so "moving breaks it" doesn't hold. No
    `bWorldAnchoredClimate` lock. (re-review #2 considered and declined)
13. ~~Straddler-field override-vs-perturb rule~~ — **DISSOLVED** by Condition 4's
    dictate-by-default: humidity / cloud / sky temp are dictated by the topmost volume
    like every other field; flag-inherit the ones a weather event should read from the
    climate. No special per-field perturb semantics. (re-review #3, resolved by the
    composition rule)

---
**Source:** `/grill-with-docs` 2026-06-15 + 4-lens adversarial review (usage / physics
/ architecture / skeptic). The reframe (one type / two roles, climate-as-field,
emergent snow-line) was the Body's (Scott's) synthesis of the review.
**Extends:** ADR-0011, 0017, 0004, 0006.
**Adopted:** 2026-06-15
**Status:** active
**Open question:** if scenes routinely need bounded-weather *internal* structure, or
the role pattern proves unwieldy, a formal climate/weather type split becomes
warranted — revisit then, not now.
