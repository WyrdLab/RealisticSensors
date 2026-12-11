# 0014 — Per-pixel sun occlusion via a sun-POV depth shadow-map

> **Status (2026-05-28): Accepted.** Replaces [ADR-0013](0013-sun-occlusion-via-global-distance-field.md)
> (GDF cone-trace, superseded). Chosen after a second research dive (three parallel
> threads: UE 5.7 source + Epic docs + the synthetic-IR field) and a `/grill-me` design
> pass with Scott. The `Vis ∈ [0,1]` seam (a per-pixel sun-visibility scalar that
> multiplies the **solar-gain input**, not the emissive output) carries over from 0013
> unchanged; only the *evaluator* for `Vis` changes — from a Global-Distance-Field
> cone-trace (which read a dead `0` everywhere outside a ~4 m island, a witness entry of the original thermal repo)
> to a classic depth shadow-map rendered from the sun's point of view.
> **Correction 2026-11-02:** ADR-0013 (`0013-sun-occlusion-via-global-distance-field.md`) is archived and retired;
> what is still true of it is this ADR's "Folded from ADR-0013" section.

## In plain terms

A ridge, a shed, or a rock should cast a sun shadow that **cools the ground beneath it**
in the thermal image, and that shadow should track the sun across the day-arc. Our
thermal sensor renders temperature into an **unlit emissive** pass, so Unreal's normal
cast shadows — which are computed in the lighting pass — never run for our capture. We
have to produce "is this ground pixel in the sun's shadow?" ourselves.

The second research dive surfaced the governing insight (Scott's hunch): *the data the
engine computes for the lit view is the expensive thing to reach* — the cast-shadow term
lives in a transient, per-light, screen-space RDG texture (`ScreenShadowMaskTexture`)
with **no material-facing handle** (`MaterialSceneTextureId.h` has no shadow entry), and
siphoning it needs renderer C++ *and* only works if the thermal pass shares the main
view's pose. The **cheap, general** path is the opposite: render our *own* tiny shadow
buffer the standard way — **a depth render-target captured from the sun's point of view**
— and sample it in the thermal material. A render target is *just a texture*, readable
from any material including an unlit emissive one; that is precisely why it reaches our
pass when GDF, VSM-mask reads, and Light Functions (all lit-pipeline features) cannot.

## Decision

**The per-pixel sun-visibility term `Vis ∈ [0,1]` is computed by sampling a depth
render-target captured from the sun's point of view (orthographic), comparing each ground
pixel's distance-along-the-sun-ray against the nearest occluder depth the sun "sees."**
One unified capture covers **all opaque + masked geometry** — terrain, sculpted/mesh
landscapes, Nanite rocks, and props alike — so terrain self-shadow (ridge into valley)
and actor-cast shadow fall out of the *same* depth compare. `Vis` multiplies the
landscape material's `GainScale` input (`MF_ThermalEnvT`'s solar-gain term), so shadowed
ground cools *gradually* through the existing time-integration (the DIRSIG lever — see
"Why this shape").

### Required plumbing (non-optional)

1. **Ownership — `ThermalWorldSubsystem`, flag-gated.** The subsystem already ticks
   per-frame and writes `Sun_Direction_Toward` / `Sun_Visibility` to `MPC_ThermalScene`
   (`ThermalWorldSubsystem.cpp:2838`). It owns a `USceneCaptureComponent2D`
   (`CaptureSource = SCS_SceneDepth`, orthographic) and, in that same per-frame path:
   (a) aims it down the sun vector, (b) **fits its ortho bounds to the active thermal
   sensor's view footprint** (re-fit per pose — handles `Cam_Mobile` step-and-shoot for
   free), (c) renders it **before** the thermal capture, (d) pushes the capture's
   **View-Projection matrix as four `Vector4` MPC params**. Gated behind a sensor flag
   (the dormant `bThermalUsesDistanceFieldShadows` in `CameraSensorBase` is repurposed /
   renamed) so it ships inert until proven.
2. **LWC-safe transform — capture-relative from day one.** The C++ subtracts the capture
   center (in doubles) before forming the VP matrix, so the material only ever multiplies
   *small* relative coordinates. Feeding raw absolute world positions into a 32-bit
   material multiply produces the classic LWC artifact (shadows jitter / swim / stair-step
   far from the origin) — invisible on our near-origin S09 map, broken for any user whose
   level is offset. Not a later fix; baked in.
3. **Receiver — a Custom-HLSL node in the unlit thermal material** does
   `worldPos → sun-clip → UV + depth`, a **3×3 PCF** compare, with **texel-relative
   slope-scaled + normal-offset bias**. Built programmatically via `ue_build_material.py`
   (replacing the dormant GDF `SUN_SHADOW_HLSL`).

### Scope / limits accepted

- **Bias is once-and-done, not per-scene.** Slope-scaled + normal-offset bias expressed
  *relative to shadow-map texel world-size* auto-scales with coverage/resolution — one
  shipped default + one exposed knob, the way UE's own CSM ships. The two failure ends
  are **acne** (too little bias → ground shadows itself, stippled) and **peter-panning**
  (too much → shadows detach from their casters); the texel-relative form gives a wide
  enough gap that one setting holds across scenes.
- **Resolution: fit-to-sensor-frustum first; cascades deferred.** Sizing the sun-depth
  ortho to the sensor's footprint concentrates texels where the sensor looks. Cascaded
  shadow maps (nested near/far) are the documented escalation *if* a single view spans a
  near-to-far depth range one fitted map can't cover — not built for slice-2.
- **Foliage is soft-dapple, not per-leaf.** Alpha-tested foliage casts (writes depth), but
  crisp per-leaf shadows are a diminishing-returns aliasing problem. The thermal target is
  *ground-under-canopy reads cooler with soft dapple* — and `Vis` riding the
  solar-input + time-integration seam softens the thermal edge regardless of geometric
  mask sharpness, so **3×3 PCF is sufficient; PCSS is deferred** as redundant for thermal.
- **Heightfield ray-march demoted to optional fast-path.** Ray-marching our authored
  `heightmap.png` would be acne-free for terrain — but it only works where a height
  texture exists, which a user who sculpts a Landscape in-editor or scatters mesh terrain
  does **not** have. Generality (Scott's requirement: arbitrary user landscapes + Nanite
  rocks) demotes it to an opt-in fast-path (heightmap texture, or a Landscape's `WorldHeight`
  RVT), **not** the baseline. The unified depth-map is the shippable mechanism.
- **Clouds are out of scope here** — a separate transmittance term (`Vis_final =
  Vis_geom × T_cloud`), tracked elsewhere (RESEARCH §C).

## Why not the alternatives

- **Siphon the engine's already-computed shadow (Scott's first hunch):** the data exists
  but is a transient per-light *screen-space* RDG texture with no material handle; reaching
  it needs an `FSceneViewExtension` (renderer C++) *and* is correct only if the thermal
  pass shares the main view's pose (locking the sensor to the main camera). `bRenderInMainRenderer`
  — the seductive lead — **explicitly "disables lighting and shadows"**
  (`SceneCaptureComponent2D.h:141`). Costly and pose-mismatched. (Dive: "route the existing
  buffer" family.)
- **GDF cone-trace ([folded below from ADR-0013](#folded-from-adr-0013-2026-11-02)):** the
  global DF reads `0` across the whole capture except a ~4 m island at the one mesh-DF
  occluder; coverage tracks geometry, not camera. Conclusively ruled out (the same witness entry).
- **Runtime Virtual Texture (`Mask4` sun-occlusion bake):** the engine-native "save to
  world space" route — but a genuine *silent*-failure trap (the producer returns a default
  page during a one-shot/baking capture unless streaming mips are pre-built, and
  `invalidate` won't refresh those — you must *rebuild* per sun-bin). Same output as the
  depth-map, fiddlier and more dangerous. Documented as the alternative-not-taken.
- **ThermoForge-style baked sky-openness field:** the field norm for thermal plugins, but
  *static, omnidirectional, coarse, point-queried* — it does **not** track a moving sun's
  directional occlusion. Validates the pattern, not our (per-pixel, sun-tracking) bar.

## Consequences

- One `USceneCaptureComponent2D` + per-frame aim/fit/push in an *existing* subsystem tick
  + a Custom-HLSL receiver node. No renderer C++, no RT-GPU requirement, any-GPU, headless-safe.
- **General:** works for sculpted Landscapes, imported mesh terrain, Nanite rocks, and props
  with no privileged authored artifact — the depth capture renders whatever geometry is there.
- The depth-map machinery is **shared by the later prop slices** (shed/trees/deer cast via
  the same capture when placed), so nothing here is throwaway.
- New tuning surface: shadow-map bias (acne ↔ peter-panning), mitigated by the texel-relative
  default + knob.
- **Verification (per [ADR-0012](0012-visual-stage-verification-model.md) + the GDF/RVT
  silent-failure lesson):** the discriminating L1 test is a **sunward-facing slope occluded
  by a taller ridge reads cool** (which 1a's `N·L` attached-shadow term gets wrong) + the
  shadow **sweeps with the sun** + shaded < lit (same surface) ordering + L2 band
  `Vis∈[BaseT_C, lit]`. The completion gate is a **raw read-back of the computed temperature
  at a known-shadowed world point at ≥2 sun bins — not an EXR eyeball** (every wrong-`Vis`
  failure mode here — flat `Vis=1`, LWC drift, unpopulated capture — produces a
  plausible-looking image). Scene prereq: a ridge→valley relief in `generate.py` with enough
  relief to cast at the test sun angle.

---
**Source:** 2026-05-28 second research dive (RESEARCH_sun_occlusion.md update) — three
parallel threads (UE 5.7 source + Epic docs + synthetic-IR field) — + `/grill-me` design
pass with Scott. Physics anchor: DIRSIG THERM (shadow gates direct solar flux, integrated
over time). Game-dev anchor: Ryan Brucks / ShaderBits "custom per-object shadowmaps."
**Status:** accepted.

## Folded from ADR-0013 (2026-11-02)

ADR-0013 chose a Global Distance Field (GDF) cone-trace for `Vis` and was falsified the day it was
accepted (2026-05-28); this ADR replaced it. What of it is still true and not said above:

- **Why the GDF failed.** On build, `GetDistanceToNearestSurfaceGlobal` returned a literal `0` across the
  whole thermal capture except a ~4 m island at the one mesh-DF occluder (the cube at world 0,0); the
  landscape contributed no usable global-DF data. A coverage sweep (camera far overhead, more clipmaps,
  camera at Z=0 and Z=5000) never moved the island: coverage tracks mesh-DF geometry, not the camera or
  the clipmap count. `bAlwaysPersistRenderingState=true` and `r.AOGlobalDistanceField.DetailedNecessityCheck 0`
  both changed nothing. Root cause: the *global* DF is the wrong primitive for scene-wide directional
  shadows in a SceneCapture; UE's own directional-sun DF shadows use *per-object* DFs (renderer
  tile-culling), which no material node can reach.
- **The dormant GDF path.** The cone-trace HLSL (a port of the engine's
  `ShadowRayTraceThroughCulledObjects` from `DistanceFieldShadowingShared.ush` onto
  `GetDistanceToNearestSurfaceGlobal` from `GlobalDistanceFieldShared.ush`, `TanLightAngle` as the penumbra
  control; built by the S09 stage's `ue_build_material.py`) and the C++ opt-in flag
  `bThermalUsesDistanceFieldShadows` on `UCameraSensorBase` are kept, dormant, for a possible future
  per-object-DF path. The `Vis` seam they feed is the one this ADR keeps. With the flag on:
  1. the capture keeps a persistent `FSceneViewState` (`bAlwaysPersistRenderingState`); without one a
     one-shot capture tears down its view state each frame and the GDF reads a dead uniform `0`;
  2. **THE LANDMINE:** sensor init checks `r.GenerateMeshDistanceFields=1` and
     `r.DistanceFields.SupportEvenIfHardwareRayTracingSupported=1` and logs an Error if either is off. A level
     that enables hardware ray tracing with the latter at `0` generates no mesh DFs, and the trace then
     silently reports "fully lit" everywhere; failing loud beats rendering wrong shadows.
- **An alternative not taken, still open:** a custom hardware-ray-traced shadow-ray pass is physically
  exact and generalises best to several lights or an explosion, but needs an RT-capable GPU and renderer
  C++; it stays the documented high-fidelity future.
