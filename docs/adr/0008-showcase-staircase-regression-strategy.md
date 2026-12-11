# 0008 — Showcase staircase: regression-via-coverage with grouping

> **Note (2026-05-14):** §"Persistent shell composition" and §"Test contract" item (1)
> are superseded by [ADR-0009](0009-standalone-stage-umaps.md). The coverage matrix,
> build order, and harness shape in this ADR remain current.

## In plain terms

The thermal system has a *capability staircase* — a list of features each of which
the system either does or does not handle correctly: a uniform-static cube, a
τ-relaxing receiver, a hot source pulling on a receiver, a sun loading a roof, an
occluder shading a wall, time-of-day driving everything, a cold sky pulling a roof
cold at night, forced convection from wind, a source that warms up gradually. The
list was numbered R0–R13 during the M3.10.6/7/8 design walks (PLAN.md "fidelity-
ladder rungs"). Each rung is a real, testable behaviour the plugin claims to deliver.

The natural question is: **what shape does the regression suite for those rungs
take?** Three framings were live in the 2026-05-14 grill:

- **(a) Strict 1:1 — one stage per rung.** 14 sublevels, each isolating exactly
  one feature. Maximum visual purity per stage; maximum authoring overhead;
  cross-tier comparisons (Tier-0 vs Tier-1 vs Tier-2 *under the same forcing*)
  fall out of scope because each tier lives in its own stage.

- **(b) Curated demo curriculum — pick 6-8 stages for maximum demo value.** Stage
  numbers no longer map to rung numbers; what gets covered is whatever the
  curator chose. Visual storytelling improves; *regression coverage* becomes
  implicit (no per-rung audit).

- **(c) Coverage-with-grouping.** Every rung's *feature* must have an assertion
  somewhere in the suite, but multiple rungs can share a stage when grouping
  produces a sharper test than isolation. The 8-stage set is the *minimal cover*.

We picked **(c)**. The reasoning is that **(a)'s isolation purity buys nothing
the assertions don't already give** (a regression in R5 fails the assertion that
covers R5, regardless of whether R5 sits alone in a dedicated stage or shares
S03 with R3+R4+R8), while **grouping is genuinely more informative** — Tier-0
vs Tier-1 vs Tier-2 cubes *under the same source* (S03) reveals tier-response
differences that three
isolated stages cannot. **(b)** was rejected as losing the per-rung audit trail
that lets us say "if rung R7 regresses, *that specific* assertion will fire."

This ADR records the resulting structure and the simplifications that fell out of
it, so future readers don't have to reconstruct the framing from the stage list.

## Decision

### The coverage matrix

The thermal staircase is **7 stages** asserting on **R0–R8, R10–R13** (R9 dropped
— superseded by R11 in M3.10.8):

| Stage | Rungs covered | One-line content |
|---|---|---|
| **S00** | R0 | One cube `RS_ThermalSource=30` — harness sentinel |
| **S01** | R3 | 3 cubes Tier-0/1-fast/2 side-by-side; `solve_steady_state` shortcut. *Mechanism-validation only* — asserts the three tiers wire up distinctly (Tier-0 snaps to target; Tier-1 and Tier-2 relax to cooler-than-source equilibria; Tier-1 ≈ Tier-2). R8 (heat capacity) cannot be asserted here: at equilibrium, heat capacity is irrelevant — it only governs τ. R8 belongs in S03's transient assertions. |
| **S02** | R1+R2 | A Tier-0 textured plate + a Tier-0 cube near a hot source |
| **S03** | R3+R4+R5+R8 | S01's 3 cubes + a slow-τ 4th cube + a hot source; mid-transient assertions. R8 (heat-capacity-driven Tier-1 vs Tier-2 lag) lives *here* and only here — it's invisible at steady-state. |
| **S04** | R10 | Two plates + a per-stage `AThermalEnvironmentVolume` with `bOverride_Wind=true` |
| **S05** | R11 | S03's layout + `WarmupTau=300s` on the source |
| **S06** | R6+R7+R12+R13 | Sun + occluder + horizontal/vertical/canopy plates + asphalt + windshield, diurnal sweep |

Every R0–R8, R10–R13 has at least one assertion. R6 is double-covered in S06
(noon frame) deliberately (different scene, different failure mode than the
diurnal sweep itself catches).

(Numbering note: stage numbers are *sequencers*, not rung mappings. Earlier
drafts of this ADR used a gappy scheme `S00/S01/S02/S04/S10/S11/S12` so the
number echoed the primary R-rung — but that mapping was already broken
multiple ways: S01 covers R5+R8 not R1, S04 covered four rungs, S07 collapsed
into S12. The contiguous numbering is cleaner; the *stage names*
(`_StaticModes`, `_TierSourceCoupling`, etc.) carry the meaning.)

### Four simplifications

1. **S03 inherits S01's layout** (`S03_Cube_Tier0/1-fast/2`) + one new source
   actor + one new Tier-1-slow cube. Same scene, new forcing — exactly the
   tier-comparison value that the strict 1:1 framing precluded. R3+R4+R5+R8
   covered in one stage.
2. **S05 inherits S03's layout** (4 cubes + source) + `WarmupTau` on the source.
   Maximally cheap to author once S03 exists.
3. **The originally-planned "sun + occluder + plates at noon" stage folds into
   S06.** S06's diurnal sweep includes a noon sample that exercises R6+R7+R13
   at that instant and a night sample that exercises R13's cold-sky balance
   most strongly. An isolated-noon stage would assert the same things as
   S06's first-frame assertion.
4. **S03 (and S05) assert on the *mid-transient*, not steady-state.** Using
   `set_thermal_time_multiplier(100)` + `time.sleep(1.5)` advances ~150 simulated
   seconds — the fast-τ cube has moved ~71% to its T_eq, the slow-τ cube has
   barely moved (<1%), Tier-2 lags between them. `solve_steady_state` would
   collapse all three to equilibrium and erase the R5+R8 differentiation.

### Build order

**Numeric: S01 → S02 → S03 → S04 → S05 → S06.** Simple mental model. The
"third example forces the abstraction" rule lifts `StageRunner` during S02
authoring — which is the right moment, because S02 introduces a genuinely
different pattern (per-pixel axis 3 + textured authoring) than S00/S01
(steady-state + grid-of-actors), forcing the harness to handle two distinct
shapes from the start rather than ossifying around three near-identical ones.
The `get_actor_screen_bounds` RPC also lands during S02 (which needs it for
two regions of interest, just as S03 will).

### Stage actors are *copied per umap*, not shared

S01/S03/S05 share cube geometry — *conceptually*. They do **not** share
sublevels or persistent-shell actors. Each sublevel owns its own
`S##_Cube_*` actors. The cost is three duplicate cube placements; the benefit
is the harness contract stays "one stage = one sublevel = one delta", which
S02/S04/S06 need anyway.

Two alternatives considered and rejected:
- *Promoting the cubes to the persistent shell* — breaks the "stage swap fully
  resets" invariant and makes stage authoring conceptually different from
  S02/S04/S06 (which need their own geometry).
- *A shared `_SharedTierCubes.umap` streamed alongside each delta sublevel* —
  the harness today loads one sublevel at a time; multi-sublevel composition
  adds harness complexity for the savings of two cube actor placements.

### Persistent shell composition

`ThermalShowcase.umap` holds, exempt from `ClearAll` via `skip_clear`:

1. `Sun_Directional` — the labelled directional light driving R6/R12/R13.
2. `BP_SensorWorldSubsystem` — auto-starts a default recording session on
   BeginPlay; test.py takes over with `force=True` and restores on exit.
3. **A `bUnbound` `AThermalEnvironmentVolume`** referencing
   `DA_Climate_TemperateSummer` — added by this ADR. Makes the world's climate
   visibly authored in the editor (vs. invisibly defaulted on the world
   subsystem). Per-stage env volumes (S04 wind override, possibly S06 indoor
   regions) go in sublevels and override this one by priority.

The spectator pawn / sensor mount lives **in each stage's sublevel**, not the
shell. Per-stage camera pose and sensor config differ enough (S03 close-up of
three cubes; S06 wide angle on a parking lot) that a shared spectator would
fight every sublevel's framing.

### Python harness: `StageRunner` + `ActorCheck`

The harness boilerplate that exists in `S00_Static/test.py` today (mode
switching, recording-session takeover/restore, EXR pixel sampling, result
reporting) is ~200 of its 234 lines. Copying that into S02/S03/S04/S05/S06
produces ~1000 lines of near-duplicate code with a 5x edit fan-out for any
harness fix.

**Extract during S02 authoring (the third example, per the existing
codebase rule).** Initial home: `examples/stages/_lib/stage_runner.py` —
sandbox path, free to iterate on API shape. Migrate to
`rs_client.stage_harness` after S04 + S06 have stress-tested the shape (S04's
imperative actor-movement and S06's diurnal-sweep will be the cases that
reveal the right `.context()` escape-hatch shape).

Surface shape:

```python
from rs_stages import StageRunner, ActorCheck

def main() -> int:
    return StageRunner("S03_TierSourceCoupling").run(
        time_multiplier=100.0,
        evolve_seconds=1.5,
        checks=[
            ActorCheck("S03_Cube_Tier0",      surface_c=30.0,         tolerance=0.5),
            ActorCheck("S03_Cube_Tier1_Fast", surface_c=(35.0, 45.0)),
            ActorCheck("S03_Cube_Tier1_Slow", surface_c=(21.0, 23.0)),
            ActorCheck("S03_Cube_Tier2",      surface_c=(25.0, 35.0)),
        ],
    )
```

`StageRunner.context()` returns a live `RsClient` for stages that need
imperative control between samples (S04 actor velocity, S06 diurnal sweep).

### Pixel-region selection: AABB-RPC, not segmentation cross-validation (yet)

`ActorCheck` needs to know *where in the rendered frame each actor sits* so it
can crop the right pixels for assertion. Two mechanisms were considered:

- **(A) New RPC `get_actor_screen_bounds(actor_id, sensor_id)`** returning an
  AABB in pixel coords, computed UE-side via the sensor's projection matrix.
- **(B) Co-located `SemanticSegmentationSensor` on every spectator**, with
  `ActorCheck` reading the seg mask to find per-pixel actor identity.

We picked **(A) for the initial #81 cycle**, with **(B) as a deferred opt-in**.

(B) is *architecturally correct* — using one sensor's ground truth to validate
another is exactly the multi-sensor co-registration claim RS makes. But for the
first cycle:

- The seg sensor's name-hash stencil mechanism has known collision baggage
  (per memory: "name-hash stencil collisions"). Multi-actor schema-v2 stages
  (`S03_Cube_*`) are exactly the case stable-stencil-ID is supposed to handle —
  but it isn't stress-tested in this configuration yet. Using a known-fragile
  mechanism as ground truth for *another* sensor's assertions means failures
  are confounded ("thermal reads wrong" vs "the mask points at the wrong cube").
- (A) decouples failure-mode attribution: `AABB wrong → projection RPC bug`,
  `temperature wrong → thermal sensor bug`.
- For temperature-uniform-over-cube-face assumptions (true in S00/S01/S03/S05),
  AABB crop and seg-mask crop produce the same mean to sub-degree precision.

`ActorCheck` exposes `crop="auto"` (AABB-projected) as default and `crop="seg_mask"`
as a **contracted-but-unimplemented opt-in** (raises `NotImplementedError`).
The first stage that demonstrably needs pixel-exact cropping (probably S06's
oblique windshield) drives the implementation.

### Companion staircase queued separately

A **segmentation staircase** is queued as task #90, sibling to #81. Same actor
geometry where applicable, different assertions. That's the right venue to
validate name-hash stencil-collision handling in multi-actor scenes, *and* the
natural place to implement `ActorCheck(crop="seg_mask")` when it's needed.

This commits us to a pattern: **every sensor type with assertable output gets
its own staircase, sharing geometry with the thermal one where it makes sense.**
The cross-sensor *co-registration validation* lives at the seam between
staircases (a thermal stage opting into a seg-mask crop, or a future RGB stage
opting into a thermal-mask crop), not inside any single staircase.

## What this commits us to

- The 7-stage list (S00–S06) is a closed set for #81. Splitting a stage to give
  a single rung its own dedicated assertion would contradict (c)'s minimal-cover
  principle; if a rung's assertion needs to move, that's a regrouping inside
  the matrix, not an addition.
- The persistent shell is a closed set of three actors. Anything that's not
  "world state needed by every stage" lives in sublevels.
- ~~The harness API in `_lib/stage_runner.py` is not a public surface until the
  S04/S06 migration to `rs_client.stage_harness` happens.~~ **Done 2026-06-12**
  (the canonicalisation pass after #81 closed): the harness now lives at
  `rs_client/stage_harness.py` + `rs_client/stage_loader.py` and IS the public
  surface — `from rs_client import StageRunner, ActorRegion, PixelCrop,
  report_checks`. `_lib/` is gone.
- `get_actor_screen_bounds` becomes a permanent RPC in the schema. It serves
  every future sensor staircase, not just thermal.

## What's deliberately deferred

- **Seg-mask cropping (`crop="seg_mask"`)** — contract written; body raises
  until needed. See task #90.
- **Multi-sublevel composition** — every stage is one sublevel; shared-geometry
  reuse happens via copied actor placements, not streamed-together sublevels.
- **`get_actor_screen_bounds` for non-camera sensors** — the RPC is defined for
  camera-projection-based sensors (thermal, RGB, depth, segmentation). LiDAR /
  IMU don't have a "screen frame" in the same sense; if a future staircase
  needs equivalent ground-truth lookups for them, it'll define its own RPC.

## Test contract

The staircase itself is the test contract for the thermal model. Per-stage
acceptance:

1. The sublevel loads cleanly via `LoadStreamLevel(<S##>_<name>)` into
   `ThermalShowcase.umap`.
2. `setup_stage.apply("<S##>_<name>")` from the UE Python console applies all
   `tags`/`sensors`/`properties` from `stage.json` without error; the umap is
   saved with the resulting component state.
3. `python examples/stages/<S##>_<name>/test.py` from WSL or Windows passes
   *both* `--mode direct` (uses edit-time-authored sensors) and `--mode reattach`
   (clears stage authoring, re-applies via runtime API).
4. The assertions are deterministic across runs (no flaky-tolerance failures
   under repeated invocation with identical PIE state).

#81 is closed when (1)–(4) hold for all 7 stages.
