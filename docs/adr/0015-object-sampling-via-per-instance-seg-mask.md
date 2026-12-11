# 0015 — Sampling placed objects via a per-instance segmentation mask

> **Status (2026-05-29): Accepted.** Realizes the `crop="seg_mask"` path that
> `_lib/stage_runner.py` reserved for [ADR-0008](0008-showcase-staircase-regression-strategy.md)'s
> deferred seg-mask cross-validation (and was the "task #90 segmentation staircase"
> placeholder). Decided in a `/grill-with-docs` pass for S09 slice 3, after an
> Archaeology turn (Scott: "we have tracked-actor info — does that change anything?")
> overturned the author's first proposal (a `get_actor_screen_bounds` AABB-projection
> RPC). Validated by a standalone alignment gate before adoption.

## In plain terms

A visual showcase stage places **discrete actors** — cars, a wall, a pond, later
animals — and the verify needs to read each one's temperature out of the thermal EXR.
For painted **terrain regions** (one landscape actor, many materials) we already crop by
authored PNG masks in a fixed top-down frame. But a *placed actor* can sit anywhere, and
under a **moving** camera (slice 4's `Cam_Mobile`) its screen position changes every
shot, so no fixed mask or pixel-box works.

The obvious fix — project the actor's 3D bounding box through the camera and crop that
rectangle — is **worse than it looks**: an AABB is a loose box that includes the ground
*around* the object, so averaging the thermal EXR over it contaminates the object's mean
with grass/asphalt pixels. RealisticSensors already produces the right thing for free:
its `SemanticSegmentationSensor` renders a **per-instance ID image** (`raw_instance`,
`instance_id = G*256 + B`) plus an `instance_map.json` (`actor_name → instance_id`). That
is a **pixel-exact silhouette** of each actor, in the same frame, co-registered with the
thermal capture — and because the seg sensor rides on the same host as the thermal
sensor, it re-renders the mask at every camera pose for free.

## Decision

**Discrete placed actors are sampled by their per-instance segmentation silhouette
(`crop="seg_mask"`), not by a projected bounding box or a hand-authored mask.** A
`SemanticSegmentationSensor` is co-located on each thermal host (same projection /
resolution); `StageRunner._seg_mask(actor_label, …)` (in `rs_client/stage_harness.py`,
ex-`_lib/stage_runner.py`) resolves the actor's `instance_id`
from `instance_map.json`, decodes the latest `raw_instance` frame, and returns the masked
thermal pixels.

**Division of labour:** painted-material **terrain regions** keep authored PNG masks
(seg can't split multiple materials within one landscape actor); **whole-actor objects**
(cars, wall, pond, future bodies) use the seg mask.

### Required plumbing (non-optional, learned at the gate)

1. **Co-located seg sensor**, added via `stage.json` `sensors` (after the thermal sensor
   so the numeric test's `sensors[0]` stays thermal), matching the thermal cam's
   `ProjectionType` / `OrthoWidth` / `ImageWidth/Height` exactly — co-registration is by
   shared pose, confirmed by the alignment gate (seg & thermal poses identical;
   instance-1 mask centroid landed on the object's thermal blob).
2. **Numeric stencils** (`RS_Seg=<int>`): `AutoLabelActorsFromTags` resolves a *named*
   value (`Vehicle`) only via `Config.PaletteAsset`; with none set it silently fails →
   all-black mask. A numeric stencil is palette-independent.
3. **`ControlMode` defaults `WorldPriority`** → `PerformGlobalCapture` drives the seg
   sensor automatically (no recording-pipeline change; `SensorWorldSubsystem.cpp:380`).
   *(Note 2026-10-02: `WorldPriority` was deleted, ADR-0039; the default is `World`, which is driven the same way.)*
4. **`instance_map.json` is written once at sensor init, to the *default-session* path,
   NOT the test's session dir** (it precedes the runner's session takeover). The resolver
   globs the recording root for `**/<seg_sensor>/instance_map.json` (newest).

## Why this shape (the trade-off)

| | seg_mask (chosen) | get_actor_screen_bounds (AABB) | PixelCrop |
|---|---|---|---|
| Object mean purity | exact silhouette — no background | rectangle includes surrounding ground | manual, loose |
| Moving camera (slice 4) | free (re-renders per pose) | works (re-projects) | breaks |
| New code | seg sensor + decode (a slice of #90) | new renderer-ish C++ RPC | none |
| Dogfoods co-registered GT | **yes** (RS's flagship feature) | no | no |

The AABB's background contamination is disqualifying for *averaging* a thermal mean; the
seg mask is the only option that gives clean means *and* survives the moving camera, and
it exercises the co-registered thermal+segmentation ground truth the whole RS↔PAS
integration is selling.

## Consequences

- Object stages 3–6 share one sampling path; slice 4's `Cam_Mobile` needs no new work.
- Adds a seg sensor + per-frame instance I/O per object host (small at 512²).
- The `instance_map` default-path quirk is a brittleness (a same-named seg sensor in
  another session could shadow it); acceptable since seg names are stage-specific.
- Advances the segmentation staircase (#90) by standing up seg-sensor recording.

## Alternatives rejected

- **`get_actor_screen_bounds` AABB RPC** — background contamination of object means;
  more bespoke C++ than reusing an existing sensor. (The author's first instinct;
  overturned by Archaeology.)
- **PixelCrop** — throwaway (breaks under the slice-4 moving cam), manual recalibration.

---
**Source:** `/grill-with-docs` S09 slice-3 design pass + standalone alignment gate (2026-05-29).
**Reinforced by:** RealisticSensors co-registered segmentation ground truth (the integration's selling point); ADR-0008's reserved seg-mask contract; ADR-0012 visual-stage verification.
**Sub-class:** n/a (project ADR, not an operations/ file).
**Adopted:** 2026-05-29
**Status:** active
**Open question:** RESOLVED IN DESIGN 2026-05-29 (`/grill-with-docs`, S09 slice 4) — `Cam_Mobile` is the existing `S09_Observation` hero sensor *relocated* through authored waypoints (new pose RPC; co-located seg sensor added). Moving-pose co-registration becomes an explicit L1 (slice-4 L1 #5): body/boulder seg-mask means are **pose-invariant** within a band (the visible-face mix shifts per pose → the zero-mean sun-shade layer isn't perfectly zero over a partial silhouette). Closes on a green slice-4 run; see [ADR-0016](0016-body-temperature-as-fixed-source.md) for the bodies measured.
