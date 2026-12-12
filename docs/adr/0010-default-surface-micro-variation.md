# 0010 — Default surface micro-variation: per-class MIDs with geometry-driven structure for untagged content

> **Implementation status (2026-05-20):** Shipped + verified via showcase stage S07
> (passes 3/3). What landed: `FMaterialThermal` struct, per-class Tier-1 relaxation,
> per-class-MID resolution **from the `RS_Seg=` tag directly** (see "Class resolution"
> below), M2 curvature + M3 noise in `M_ThermalPass`. **Deferred:** M1 (Distance-Field
> AO) — built + wired but stubbed to `ao_factor=1.0` because `r.GenerateMeshDistanceFields`
> is OFF in the PAS project (enabling it is a host-wide change pending a compat check;
> tracked as the M1/DF research task). Landscape: **flat single-class terrain decided
> 2026-05-21** (per-layer `M_ThermalLandscape` deferred) — see the 2026-05-21 addendum,
> which also corrects the Nanite-reachability error in the landscape bullet below.

## In plain terms

For a thermal sensor pointed at a scene full of *untagged* stuff — landscape, foliage,
buildings, generic clutter, marketplace assets — we want the image to **look pretty
good** without anyone having to tag every actor. Today the untagged-fallback path gives
each semantic class one flat temperature; a forest reads as one shade of "Foliage", a
city block reads as one shade of "Building". That's wrong for ML training, where what
the model learns from is the **scene-correlated structure** (sun on this side, sky-view
cooling on the top, crevice trapping in the cracks). The decision is to keep the
authoring story unchanged (`RS_Seg=` is all you tag) but render those shared per-class
MIDs through the same full physics-driven shader as a hero actor — bulk T resolved at
the sensor location, axis-3 sun/shade and sky-view active, plus a small per-pixel
**micro-variation** layer (SSAO-aware sky-view, curvature/cavity bias, world-position
noise) that breaks within-class flatness without per-actor or per-instance state.

## Decision

- **Class resolution is tag-first, stencil-second.** `ResolveMIDForMesh` picks an
  actor's per-class MID by (a) the mesh's `CustomDepthStencilValue` if a segmentation
  sensor already labeled it, else (b) the owning actor's **`RS_Seg=<ClassName>` tag**
  looked up by name in the palette. Path (b) is what makes a thermal-only auto-realism
  scene self-contained — no segmentation sensor required to set stencils first. Read
  fresh each capture, so runtime-applied tags work without an edit-time labeling pass.
  (This was the load-bearing gap during S07 bring-up: before it, untagged-but-RS_Seg
  actors fell to the ambient fallback because nothing converted the tag to a stencil.)
- **Untagged-fallback class MIDs become full-fidelity MIDs**, not flat-T MIDs. Each
  per-class fallback MID (in `EUntaggedFallback::StencilClass` mode) is built from a
  shared **`FMaterialThermal`** struct on the palette — (ε, α, τ-preset, T-offset, plus
  Tier-2 ρ/cₚ/k for downstream consumers) — and pushed with `BaseT_C`, `SolarGain_C`,
  `SkyOpenness`, axis-3 heat-source params per capture, exactly like a per-actor MID.
  Bulk T resolves via `ComputeEquilibriumTemp_C` against the environment at the sensor
  location, with class τ-preset providing the diurnal lag. Source coupling on the class
  MID is omitted (one MID can't carry per-instance source contributions); per-pixel
  heat-source accumulator still works because it's world-position-driven.
- **`FMaterialThermal`** is the shared struct across (this ADR's palette block, the
  pending #76 material library, and the pending #78 body component). Carries Tier-1
  fields (ε, α, τ-preset, T-offset) and Tier-2 physics fields (ρ, cₚ, k) — consumers
  pick what they need. Palette entries can be either inline values or a `FName`
  reference into the future `UMaterialThermalLibrary` (forward-compat with #76).
- **Micro-variation = three additive per-pixel layers** on top of the class MID's
  bulk T, all geometry-driven (no per-actor or per-instance state):
  - **M1 — Distance-Field geometric occlusion.** Sampled via UE's `DistanceToNearestSurface`
    against the Global Distance Field; remapped to `ao_factor ∈ [0,1]` (0 = on/near
    surface, 1 = ≥1m of open air). Multiplied into both the existing `F_sky_pixel`
    chain (so the per-pixel apparent-T balance in C++ sees a geometry-aware sky-view)
    and the sun-shade chain (so crevices receive less direct sun). Crevices read
    warmer at night, cooler at midday. **Implementation note:** original design called
    for SSAO via `SceneTexture[AO]`, but UE 5.7 SM6 blocks SceneTexture in opaque
    materials, and switching to translucent would break Nanite compatibility (which
    ADR-0010 explicitly targets). Distance-Field AO is opaque + Nanite compatible,
    per-pixel, single-tap cheap, world-space stable (no screen-space flicker). Quality
    at drone-altitude is equivalent to SSAO; at ground-level close-up it loses sub-cm
    surface detail, which M2's curvature term catches via normal-derivative.
  - **M2 — Curvature/cavity bias.** `dT_curv = CurvatureGain · (length(fwidth(N)) - 0.5)`.
    Convex tops vs. concave valleys; per-class amplitude. Zero-mean so the bulk solver
    still owns the level.
  - **M3 — World-position noise.** `dT_noise = NoiseAmplitude_C · PerlinNoise(WorldPosition · NoiseScale)`.
    Per-class amplitude. Differentiates HISMC foliage instances without
    `PerInstanceCustomData`, and breaks within-surface flatness on large objects.
- **Landscape support: target Nanite landscape (UE 5.5+).** The `ULandscapeNaniteComponent`
  is a `UStaticMeshComponent` and picks up material override through the existing
  `GetComponents<UMeshComponent>()` enumeration. Per-pixel multi-class blending on a
  painted landscape (grass + dirt + road in one surface) goes through a new
  `M_ThermalLandscape` material that mirrors the visible landscape material's
  `LandscapeLayerWeight` per-pixel blend, palette-driven. **Legacy non-Nanite
  `ULandscapeComponent` is deferred** (documented limitation; users on UE 5.5+ enable
  Nanite on landscapes).
  > **SUPERSEDED (2026-05-21).** The premise is wrong: the thermal pass enumerates
  > `GetComponents<UMeshComponent>()`, and a landscape's surface component is a
  > `ULandscapeComponent` (← `UPrimitiveComponent`), **not** a `UMeshComponent` — true
  > whether Nanite is on or off (Nanite landscapes still author via `ULandscapeComponent`).
  > So the existing swap never reaches the landscape, regardless of Nanite. See the
  > 2026-05-21 addendum for the grounded picture and the flat-now decision.
- **`RS_ThermalTex=` (axis 2) composes, not replaces.** Verified: textured actors still
  receive axis-3 sun-shade and sky-view layers; the texture sets `T_base` and the world
  network rides on top. Micro-variation layers apply to textured assets too — they just
  share `M_ThermalPass` like everything else.

## Why

The "auto-realism" goal (ML training on diverse content without hand-tagging) is best
served by extending the already-existing **per-stencil-class** path — `RS_Seg=Foliage`
is already required for segmentation, so adding thermal defaults to the palette costs
the author *zero new tags*. Two rejected alternatives:

- **Per-UE-material auto-classification.** Works only when you own the asset library
  (CARLA does; we don't). Marketplace and Megascans content has no thermal tag on its
  materials, so either we add a scan tool (same work as the palette + a pipeline step)
  or we ask the user to tag materials — *more* friction than `RS_Seg=`. Rejected for
  the primary path; can be added later as an additional resolution lookup if a real
  use case shows up.
- **Albedo/brightness-derived per-pixel.** Sounds zero-friction but the correlation is
  too weak — green leaves are bright but absorb solar like dark surfaces; brushed
  aluminum is bright but reflects IR very differently from white paint. Useful as an
  optional last-resort tint, never as the level.

Micro-variation exists because per-class MIDs alone leave within-class surfaces flat —
a forest of identical tree meshes would render as N copies of one temperature, a flat
asphalt slab would read uniform. The three additive layers (SSAO + curvature + noise)
all run in the shader without per-actor state, so they cost ~nothing per instance and
work on instanced foliage and Nanite geometry alike. SSAO is the cheap stand-in for the
analytic per-vertex sky-view-factor that #77 will eventually bake; until then it
captures the dominant effect ("crevices vs. tops") at zero cost.

The shared `FMaterialThermal` struct exists because three pending tasks (#76 library,
#78 body, this ADR's palette) all need the same physical-property bundle. Defining it
once stops the drift between three nearly-identical structs.

## Considered Options

- **Status quo — flat per-class T.** Rejected: produces no scene-correlated structure
  on the dominant background content, which is the whole point of (b) for ML training.
- **Per-UE-material auto-classification.** Rejected for primary path (see *Why*). Can
  be added as an additional lookup later without disturbing this architecture.
- **Albedo-derived per-pixel.** Rejected as a level mechanism; could re-enter as a
  micro-variation layer M4 if needed.
- **`PerInstanceCustomData` for per-foliage-instance T variation.** Deferred. M3
  world-position noise gives ML-sufficient inter-instance differentiation for free.
  Escape hatch when a hero foliage instance needs deterministic T.
- **Bake-time per-mesh thermal texture as the default authoring path.** Rejected:
  `RS_ThermalTex=` already serves "I care about this specific mesh, here's its thermal
  map." The auto path is for content the user didn't bother to author for.

## Consequences

- Untagged scenes acquire real diurnal lag, sun/shade gradients, sky-view cooling, and
  intra-class variation. ML training pipelines on diverse marketplace / Megascans
  content produce learnable structure without per-asset prep.
- `M_ThermalPass` gains three new scalar params (`CurvatureGain`, `NoiseScale`,
  `NoiseAmplitude_C`) plus the SSAO sample node. Shader cost rises by one AO sample
  + one noise sample + a normal-derivative — well under 1 ms at 640×480.
- Palette assets must be updated to populate `FThermalClassDefaults` per class.
  Default-init values (ε=0.95, α=0.7, τ=medium, T-offset=0) ship plausible-enough for
  any class — palettes can be progressively refined without a re-author.
- #76 (Tier-2 material library) and #78 (body archetype) become *additive* on top of
  this ADR — they consume the same `FMaterialThermal` struct, populate
  `UMaterialThermalLibrary`, and palette entries can opt into library references where
  reuse matters.
- Legacy non-Nanite landscape silently doesn't render in material mode (already true
  today; not regressed). Documented limitation; users in 5.7 should enable Nanite on
  landscapes.
- `RS_ThermalTex=` continues to work, gains nothing new, and composes with everything
  in this ADR through the shared shader.

## Addendum (2026-05-20) — per-instance override: `RS_Thermal=` as a sparse `FMaterialThermal` patch

The class path above gives every instance of a class the same `FMaterialThermal`. The
per-instance escape hatch is the existing `RS_Thermal=` tag — but it only carried
`temp/eps/alpha` (and a bare number always *pinned* the temperature). It is now broadened
to a **sparse patch over the actor's resolved class default**, so a single actor can
override any subset of `FMaterialThermal` (incl. the micro-variation gains and τ) without
touching the palette — the same struct, just per-actor. This is RS task #94; validated by
extending showcase stage **S07_AutoRealism** with override phases P1/P2/P3 (the same scene
and run as the class-path baseline — the stage name still maps 1:1 to its umap; the rocks
are tagged `RS_Thermal=…` at runtime). P1 noise Δstd, P2 dynamic offset Δmean, P3 fixed pin.

- **Grammar (function-call semantics, legacy-preserving).**
  `RS_Thermal=[Preset] [, positional… | , key=value…]` where the positional order is
  `temp, eps, alpha, tau, offset, curv, noisescale, noiseamp`; the first `key=value`
  switches to named mode; a leading preset name stamps the base; `tau` takes
  `fast|medium|slow`. Named-only extras: `fixed=`, `rho=`, `cp=`, `k=`, and `skyview=`
  (added 2026-10-05: `FMaterialThermal::SkyViewFactor`, the sky-view factor of the actor's own
  level, clamped 0..1 — without it a tagged actor keeps the base's value, 0.5 by default; it acts
  only where the actor owns its own level, and is not the component tags' `svf=`, which sets
  `UThermalObjectComponent::SkyViewFactorOverride`). Every numeric value must contain a number
  (2026-10-05), bare or named, read as `Atof` always read it (`45`, `1e-3`, `45C`): one that does not
  — `skyview:1.0`, a mistyped preset, `temp=abc`, `-` — applies nothing and is an Error; it used to
  be read as 0, for `temp` a pin at 0 °C. All seven legacy
  forms (`45`, `45,0.3`, `45,0.3,0.8`, `Concrete`, …) keep their exact meaning — a bare
  leading number is `temp` = fixed. Implemented in `UThermalSensor::ParseMaterialThermalOverride`.
- **`temp`/`fixed` set → pinned; otherwise dynamic.** A patch that names only non-temp
  fields (e.g. `RS_Thermal=curv=3.0` or `RS_Thermal=offset=15`) leaves the surface
  *dynamic* — the per-actor MID then runs its own **per-actor Tier-1 relaxation** against
  the actor-location environment (cache keyed per-binding, the analogue of the per-class
  `ClassBulkT_C`), so the override rides the diurnal forcing exactly like a class MID.
  Fixed overrides and component-driven bindings skip Tier-1.
- **One physics, two callers.** The Tier-1 step was extracted to
  `UThermalSensor::StepTier1BulkT` and is shared by the per-class path (`AdvanceClassBulkT`)
  and the per-actor override path — they differ only in which cache holds the prior bulk T.
  Both relax against the same Δt (hoisted once per `PushPerActorEnvironmentToMIDs`).
- **Micro-var now reaches per-actor MIDs.** Previously `CurvatureGain/NoiseScale/NoiseAmplitude_C`
  were pushed only to the shared class MIDs; the per-actor binding now carries its resolved
  `FMaterialThermal` and pushes them too, so an overridden actor actually shows M2/M3.
- **Scope boundary (deliberate).** Only *material* mode is broadened. Stencil mode
  (`ApplyThermalOverrideToActor`) keeps the legacy `temp/eps/alpha` subset — it is a flat
  per-class LUT with no per-pixel normal, so curvature/noise/sky-view have nowhere to
  render, and its `-1` "defer to per-mesh class" sentinels don't map onto `FMaterialThermal`
  defaults. Marked `DEBT(thermal)` at the line.
  **Amended 2026-12-12:** stencil mode reads the same grammar now. Its own parser took a named tag for a number:
  `RS_Thermal=temp=26` drew the actor at 0 °C with no word in the log. Curvature, noise and the rest still have
  nowhere to render there: it applies `temp`, `eps` and `alpha`, names the other keys in the log, and a value the tag
  leaves out, the temperature included, is the class's
  (`RealisticSensors.Labels.Numbers.StencilOverrideReadsTheTagGrammar`).
- **Diurnal sweep — steady snapshots SHIPPED, continuous-transient deferred.** S07 now
  also sweeps the clock (02→22 h) and asserts the class path feels the diurnal forcing
  (14:00 − 02:00 cluster mean = 8.3 °C swing; verified — rocks read cyan at night, green
  mid-afternoon). The mechanism is a new cache-only reset, `rs.Thermal.ResetSensorBulkCache`
  (→ `UThermalSensor::ResetBulkTemperatureCache`), called between `set_time_of_day`
  setpoints so each hour cold-starts at its own T_eq (the Tier-1 cold-start returns T_eq
  exactly). Unlike `SetFrameCounter(0)` it does NOT reset the recording frame counter, so
  it's safe mid-session. A *continuous-transient* sweep (peak T visibly lagging solar noon
  under live relaxation, shadows sweeping) is still deferred to a future stage with its own
  umap — it needs the sensor Tier-1 to advance on the thermal TimeMultiplier clock (today it
  reads raw `World->GetTimeSeconds()`), so a high multiplier doesn't compress its τ.
  **Superseded (Task 8, surface-state contract §2):** the sensor owns no thermal cache
  any more — every MID reads its key's level on `UThermalWorldSubsystem`, so
  `rs.Thermal.ResetSensorBulkCache` and `UThermalSensor::ResetBulkTemperatureCache` named
  above are both GONE, RENAMED to the world-side `rs.Thermal.ColdStartLevels`
  (→ `UThermalWorldSubsystem::ColdStartLevels`), and the levels already ride the one
  thermal clock rather than `World->GetTimeSeconds()`.

## Addendum (2026-05-21) — landscape grounding correction + flat-single-class decision

> **SUPERSEDED by the 2026-05-21b addendum below.** The *grounding* here (the checker = the
> landscape's own `None`→world-grid material) is sound, but the *decision* — a per-capture
> `OverrideMaterial` swap + a `Used with Landscape` flag — is **dead**: it was built and
> empirically verified NOT to work. A landscape ignores runtime per-component material
> overrides in BOTH modes (legacy VF gate; Nanite bakes its material at build). Kept for the
> investigation trail; the 2026-05-21b addendum is authoritative.

The original landscape bullet (now marked SUPERSEDED) rested on an unverified premise that
turned out to be false. Grounding it against the code (`ThermalSensor.cpp:2046-2074`):

- **The thermal pass never touches the landscape.** The material swap iterates
  `(*It)->GetComponents<UMeshComponent>()` and calls `Mesh->SetMaterial(i, MID)`.
  `ULandscapeComponent` derives from `UPrimitiveComponent`, **not** `UMeshComponent`, so it
  is never enumerated — confirmed by `grep -rn "Landscape"` returning nothing in RS source.
  This holds **with or without Nanite** (a Nanite landscape is still authored as
  `ULandscapeComponent`; the Nanite mesh is internal and not exposed as a `UMeshComponent`
  the iterator would catch). The ADR's "Nanite landscape is a `UStaticMeshComponent`, picked
  up by the existing enumeration" was wrong.
- **The observed checker is mundane, not a thermal-material failure.** S07 runs the legacy
  capture mode (`PRM_LegacySceneCapture`), so the landscape renders — with **its own**
  material. That material was `None` → UE's world-grid default (the checker), rendered unlit
  through the capture. The `Used with Landscape` usage flag is irrelevant *to the current
  checker* because no thermal material reaches the landscape at all. (User confirmed: the
  landscape's Material slot was `None`.)

**Two independent needs, previously conflated:**
- **Reason A — reach + usage flag (a real necessity if any thermal material is applied):**
  a code path to apply a thermal MID to landscape components (the `UMeshComponent` loop can't
  reach them), *and* the applied material must carry `bUsedWithLandscape` or UE substitutes
  the default (checker) for the landscape vertex factory. Usage flags live on the `UMaterial`,
  so this does **not** require a separate material — it can be the flag ticked on
  `M_ThermalPass`. (`bUsedWithLandscape`-checkers behavior is standard UE; still owed an
  empirical confirm in this project.)
- **Reason B — per-layer blend (a feature, not a necessity):** `LandscapeLayerBlend` /
  `LandscapeLayerWeight` are the only thing genuinely exclusive to a landscape material, and
  the only thing that *forces* a distinct `M_ThermalLandscape`. They also drag in a new
  authoring concern (a per-painted-layer → thermal-class mapping; natural design: layer
  **name** → palette class, mirroring `RS_Seg=ClassName`).

**Decision (flat now, per-layer later):** the terrain gets **one thermal class for the whole
landscape**. This needs Reason A only:
1. **Code path** — after the `UMeshComponent` loop, enumerate landscape components
   (`ALandscapeProxy` → `ULandscapeComponent`), resolve the per-class MID via the proxy's
   `RS_Seg=` tag / stencil / generic fallback (the same `ResolveMIDForMesh` class path), set
   per-component `OverrideMaterial` = MID with save/restore around `CaptureScene()`. Adds a
   `Landscape` module dependency to `RealisticSensors.Build.cs`. *(Implementation risk to
   validate: per-capture `OverrideMaterial` + render-state-dirty cost on a `ULandscapeComponent`
   — acceptable for offline ML capture, but measure.)*
2. **Usage flag** — tick `Used with Landscape` on `M_ThermalPass` so its existing per-class
   MIDs compile for the landscape factory (chosen over a separate material: zero new MID
   plumbing, fully reversible — untick when per-layer lands). Micro-variation (M2 curvature,
   M3 noise) still works on the terrain since it's WorldPosition/WorldNormal-driven.
3. **Authoring** — tag the `LandscapeProxy` with `RS_Seg=<class>`; untagged terrain rides the
   existing generic fallback (so it renders plausibly even unauthored — never checker again).
4. **Nanite not required** — classic landscape is fine; Nanite doesn't change reachability
   (Reason A code path is needed either way). Nanite stays a pure perf call, decoupled.

**Per-layer (deferred, Reason B), when a real need shows up:** a distinct `M_ThermalLandscape`
whose only difference from `M_ThermalPass` is a `LandscapeLayerBlend` front-end sourcing
per-layer ε/T. To avoid duplicating the thermal math, factor the shared back-end (ε/T encode +
M1/M2/M3 + diurnal + heat-source params) into a `MaterialFunction` (`MF_ThermalCore`) that both
materials call; they differ only in how they source the input pins (mesh: MID parameters;
landscape: layer-weight blend). Plus the layer-name → palette-class mapping.

**Verification owed regardless:** empirically confirm the `bUsedWithLandscape` prior (tick it
on `M_ThermalPass`, apply to the landscape once, observe render vs. checker) before relying on it.

## Addendum (2026-05-21b) — landscape thermal SHIPPED: `M_ThermalLandscape` + MPC pass-switch

The flat `OverrideMaterial` plan above was built and **empirically falsified**, then root-caused
in UE 5.7 engine source. Final, verified design follows.

**Why a per-capture material swap is impossible for landscapes (both modes):** a landscape
renders its OWN material; a runtime per-component override is ignored.
- *Legacy* (`ULandscapeComponent` ← `UPrimitiveComponent`): not a `UMeshComponent`, so the
  mesh-swap loop never reaches it; and the landscape VF compiles only materials with
  `bIsUsedWithLandscape` (`LandscapeRender.cpp:3703`), hardcoded `false` for a generic material
  (`MaterialShared.cpp:1737`) — the `true` comes from the landscape's per-assignment LMIC wrapper
  (`LandscapeRender.cpp:3901`), rebuilt in-editor only, not at runtime. **There is no "Used with
  Landscape" UPROPERTY in 5.7** — the earlier plan's premise was wrong.
- *Nanite* (`ULandscapeNaniteComponent` ← `UStaticMeshComponent`): IS reached by the mesh loop,
  but its scene proxy **bakes the landscape's material instance at build time**
  (`LandscapeNaniteComponent.cpp:629`), so a runtime `SetMaterial` is ignored too. Verified:
  enabling Nanite on `S07_Terrain` still rendered the checker.
- Confirmed empirically: normal static meshes (the rocks) swap fine; the landscape never did, in
  either mode.

**Final design (works for legacy AND Nanite — both render the landscape's own material):** the
landscape carries a PERMANENT `M_ThermalLandscape` that switches output visible↔thermal via a
global MPC bool the sensor toggles around its capture — no swap.
- **Key enabler (corrected twice):** the thermal-pass material must contribute **only Emissive
  during the thermal pass**. `ShowFlags.SetLighting(false)` does NOT achieve that for a Lit
  material — a residual skylight survives and adds `skylight·BaseColor` (an early Default-Lit
  `M_ThermalLandscape` leaked its BaseColor perlin onto ε: 0.95→1.0, corr(ε,sky)=0.54, floor 0.95;
  `M_ThermalPass` is clean only because it is `MSM_Unlit`). Going Unlit would fix the leak but
  **flatten the terrain in the RGB sensor + editor** — unacceptable since RS is co-registered
  multi-modal. So `M_ThermalLandscape` stays **Default-Lit** and gates its *lit inputs* on the MPC
  switch: `BaseColor = lerp(perlin, 0, ThermalPassActive)` (0 in the thermal pass → no albedo for
  the skylight to leak; perlin in RGB, lit normally), `Emissive = lerp(0, encode, ThermalPassActive)`
  (+ `Specular→0`/`Roughness→1` gating if a basecolor-independent specular-skylight residual
  remains). Assigned as the landscape material, it gets landscape-VF support for free (the LMIC
  wrapper). *(Process note: the first rec here was "make it Unlit" — a Universe-Collapse miss that
  ignored the RGB modality; corrected by the Body.)*
- **MPC `MPC_ThermalScene` gains 4 scalars** (no `RS_` prefix — MPC params are per-asset
  namespaced, matching the existing `Sun_*`): `ThermalPassActive`, `Land_BaseT_C`,
  `Land_SolarGain_C`, `Land_SkyView`.
- **C++** `UThermalSensor::PushLandscapePassScalarsToMPC(bool)` sets `ThermalPassActive`=1 and
  pushes the terrain's flat thermal state — mirroring the ambient-fallback MID at the sensor
  location (`BaseT = air temp`, `SolarGain = SolarSurfaceGain·elevation`, `SkyView = clamped
  openness`) — before `CaptureScene()`, 0 after. Diurnal-tracking via `CapturedEnvironment`.
- **Encode** (matches `DecodeMaterialPassPixels` R=ε, G=T_°C, B=SkyView, A=valid): ε=0.95,
  `T = Land_BaseT_C + Land_SolarGain_C · saturate(N·SunDir) · Sun_Visibility`, `SkyView =
  Land_SkyView`. Authoring spec: the original thermal repo's `docs/M_ThermalLandscape_AUTHORING.md`.

**Verified (S07_AutoRealism, 8/8):** with `M_ThermalLandscape` on the Nanite `S07_Terrain`, the
terrain renders uniform thermal (check E: n=99449, ε std=0.011 — no checker; mean 26.45 °C at
14:00; diurnal swing present). Checker gone in `debug_emissivity`.

**Flat single-class** (one temp + sun-shade for the whole terrain). Deferred until a real need:
per-layer thermal (`LandscapeLayerBlend` + a layer-name→palette-class map), micro-variation on
the terrain, and the `MF_ThermalCore` extraction to share the encode with `M_ThermalPass`.

**Side finding (→ #95):** isolating the S07 rocks by ε (now that the terrain renders thermal)
revealed the real per-pixel rock micro-variation is ~0.12 °C — the long-standing "std=1.95" that
passed S07 check C since #92 was **checker-terrain contamination**, not real signal (micro-var
was never cleanly validated). S07 check C is now a presence guard (>0.05); magnitude calibration
moved to #95.
