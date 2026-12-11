# 0017 — Spatially-varying environment reaches area consumers via a baked field texture (not MPC, not an HLSL re-resolver)

> **Status (2026-06-05):** Accepted. Successor/extension to ADR-0004
> (environment-as-volumes) and ADR-0011 (weather-state-is-spatial). Decided
> via a Council convening of the original thermal repo (its record of the spatial-env-area-consumers council)
> after 3-agent external research. Blocks S09 slice-5 (rain front) + slice-6
> (snow front); supersedes the slice-5 `Land_Rain*` MPC transport.

## In plain terms

The environment (air temp, wind, rain/snow/fog) is authored as a stack of
`AWeatherEnvironmentVolume`s and resolved per world-location by
`UThermalWorldSubsystem::GetEnvironmentAt(loc)` — one resolver, priority/overlap
rules in one place (ADR-0004/0011). **Point consumers** (small actors) already
query it once at their centroid and push the result to their MID. The open
question is **area consumers** — the landscape, and later any large surface —
which span many locations and need the environment resolved **per-pixel** in
their material.

The landscape today reads ONE global value (`GetEnvironmentAt(`*sensor* `loc)` →
three `Land_*` MPC scalars), so it is spatially uniform — it cannot show "rain
here, snow there, dry in the hangar." The fix is the per-pixel refinement
ADR-0004 explicitly reserved: **each capture, bake `GetEnvironmentAt` onto a
small 2D world-XY texture and let the material sample it by world position.**

## Decision

**Area consumers receive spatially-varying environment via a per-capture-baked
2D field texture sampled by world-XY. The CPU `GetEnvironmentAt` stack remains
the single source of truth; the texture is its bake target, never a second
resolver.**

Concretely:

- **2D world-XY, low resolution (128² default; ~1.56 m/texel over a 200 m
  landscape).** Channels pack the surface-condition outputs the material needs
  (the ADR-0006 fields resolved per texel): evap ΔT, snow bulk-clamp, wetness,
  and precip type/intensity as needed. Format RGBA (≈64 KB at 128²).
- **Baked each capture** (not per frame; the field changes only with weather /
  volume motion / TOD). Filled by walking a grid over the relevant world region
  and calling the EXISTING `GetEnvironmentAt` + the existing surface-condition
  producer (`EvaluateSurfaceConditions` / Lewis-analogy) per texel — the same
  code the per-actor solver uses. Direct C++ texel write (or a single
  `DrawMaterialToRenderTarget`); both are sub-ms at this resolution and cadence.
- **The landscape material samples it** via `AbsoluteWorldPosition.XY /
  FieldExtent → UV`, bilinear (soft front edges fall out for free), and applies
  the channels into its `T_C` / ε path (replacing the `Land_Rain*` MPC reads).
- **Parameter homes, finalised** (the answer to "MPC vs volume vs bridge"):
  - **MPC** = genuinely *global, uniform* values only — **sun direction,
    time-of-day / solar-elevation factor**. Nothing spatially-varying.
  - **Environment volumes** = the spatial *authoring + source of truth* of
    environment state (unchanged from ADR-0004/0011).
  - **Per-actor MIDs** = the *point*-consumer GPU bridge (unchanged — ADR-0011).
  - **Baked field texture** = the *area*-consumer GPU bridge (this ADR). The new,
    third bridge — siblings, not replacements.
- **Overlap/priority** is resolved exactly once, in `GetEnvironmentAt`, at bake
  time — per texel, identically to per-actor queries. Two overlapping volumes on
  the landscape resolve by `Priority` the same way they do for an actor. No HLSL
  re-implementation of the resolution rule.

### Verifiable single-source-of-truth invariant

A **divergence-guard test** samples the baked texture at N world points and
asserts agreement with `GetEnvironmentAt` at those points (within tolerance).
This makes "the texture cannot disagree with the resolver" a *tested* invariant
rather than an assumed one — the product's value is co-registered ground truth,
so a silent CPU/GPU divergence on the environment itself would be a correctness
defect, not a perf nuance.

## Alternatives considered (and why not)

- **(B) In-shader analytic OBB/SDF region tests** — push N volumes as shader
  constants, loop per pixel, resolve priority in HLSL. *Simpler for a few crisp
  moving regions, and gives exact edges.* **Rejected as the primary path**
  because it re-implements the priority/overlap resolver in HLSL → two sources
  of truth → silent CPU/GPU drift, which directly threatens co-registered ground
  truth. Cost is O(N)·per-pixel·per-frame (vs the bake's once-per-capture). It IS
  retained as a **documented fallback** if condition (2) below fails (the
  per-texel bake proves non-negligible in the headless loop): in that case a
  small-N in-shader resolver is the sanctioned escape, with the divergence-guard
  test as the drift backstop.
- **(C) Keep the slice-5 single-OBB-MPC hack** — one rain volume's OBB + a
  single `Land_EvapDelta_C` pushed to MPC. **Retired.** It violates ADR-0011
  (weather value on MPC), handles only N=1 of one kind, and would spawn a
  sibling hack for snow (slice 6) and another for multi-volume. Its Lewis-ΔT
  *physics* (`GetLandscapeRainFront`) is **kept and redirected** into the
  per-texel bake — the C++ effort is reused, only its transport changes.
- **Runtime Virtual Texture (RVT)** — rejected: its update model is camera-driven
  page caching of *static-mobility* content; a deterministic per-capture refresh
  of a moving field is off-label and fragile (forced flushes, partial/lagged
  pages).
- **3D / Texture3D volume field** — deferred (YAGNI). Ground weather is a 2D
  field at the surface; a 3D texture spends cubic memory/bake to store a
  Z-constant field with no current consumer. The `GetEnvironmentAt(FVector)`
  seam already takes a 3D location, so a volumetric/vertical consumer (fog a
  volumetric sensor integrates through; a façade with face-differential weather)
  can add a Texture3D bake *additively* when it is real, without rework.

## External anchors

- **DIRSIG** (the reference LWIR/MWIR scene simulator) represents spatially-
  varying *surface* temperature as **2D rasters mapped onto geometry by UV**
  (Map Temperature Solver / Mapped Balfour 2D data cube) — not 3D grids for
  surface fields. The field-standard tool does exactly the 2D-raster-by-UV thing.
- **UE Volumetric Cloud "weather map"** — engine-blessed precedent for a low-res
  2D world-field a shader samples per-pixel (optionally a runtime render target).
- **GIS rasterization of priority-ranked vector regions** (ESRI Rasterize
  Features First/Last/priority; QGIS top-most-wins) — the formal name for "resolve
  overlapping priority regions to a grid at bake time, single-valued per cell."
- **UE PostProcessVolume** — resolves its priority stack **CPU-side** into one
  flattened result the GPU consumes; we apply the same principle, flattening to a
  2D grid (spatial) rather than a scalar struct (camera-global).

## Consequences

- The landscape stops being spatially-uniform; "snow here / rain there / dry in
  the hangar" works for any number of volumes and kinds, resolved by the one
  resolver. Slice-5 and slice-6 both consume this; no per-kind hacks.
- One new bridge to maintain (the bake + the field texture asset + the material
  sample). Bounded, one-time; deletes two future point-solutions.
- The landscape's env→T model stays the material-side approximation (#76/R16);
  this ADR fixes only the env *input* (now spatially correct). Clean input is
  reusable when the model improves.
- `DEBT(thermal)` in `GetLandscapeRainFront` (single-ΔT-vs-per-pixel) is
  **discharged in principle** by the bake (per-texel env), though the per-texel
  ΔT still uses a representative T_surf until the #76/R16 mini-solver lands —
  the marker is updated, not deleted.

## Conditions (from the convening — must be met, not assumed)

1. **Divergence-guard test** — **DEFERRED 2026-06-05** (interim-guarded, tracked). Rationale:
   (a) the bake↔resolver consistency is empirically confirmed by slice-5 55/55 — esp. **L5f**, where
   the terrain cooled exactly where `GetEnvironmentAt` resolves rain — plus the smoke test; (b) **L5f
   runs every test**, so it already acts as a coarse end-to-end transport guard; (c) the ADR's core
   rationale (no *second* HLSL implementation to drift) is satisfied **structurally** — the bake
   literally calls `GetEnvironmentAt`; the residual risk is only transport (UV/RT/quantization),
   which L5f exercises; (d) the dedicated test needs new infra (`GetEnvironmentAt`-at-arbitrary-point
   RPC + float-RT pixel readback) whose marginal value (finer, multi-point, formal) is low for a
   single, stable consumer. **Build when triggered:** a 2nd area consumer arrives, the resolver/bake
   gets a nontrivial change, or a divergence symptom appears.
2. **Per-texel bake cost verified early** in the headless solve loop (this
   project has hit solve/recording perf cliffs — an earlier incident); "negligible" is a
   claim to measure, not assume. If it fails, fall back to alternative (B) above.
   **→ VERIFIED 2026-06-05** (`rs.Thermal.ProbeBakeCost`, run in S09 with its
   `WeatherEnvironmentVolume` present): per-texel `GetEnvironmentAt` ≈ **0.09 µs**,
   **linear** to 256² (no `CalcBounds` cliff). 128² bake ≈ **1.43 ms/capture**;
   30-capture run ≈ 43 ms. Decisive GO — the primary path stands; fallback (B) not
   needed. (`scripts/probe_bake_cost.py` + the console command are kept as reusable
   diagnostics — re-measure if a scene grows to many *bounded* volumes.)

---
**Source:** a Council convening of the original thermal repo (its record of the spatial-env-area-consumers council); 3-agent external research (DIRSIG, UE rendering, GIS/sim field representation).
**Reinforced by:** ADR-0004 (per-pixel reserved seam), ADR-0011 (weather-is-spatial, not-MPC), ADR-0006 (surface-condition channels the texture packs).
**Adopted:** 2026-06-05
**Status:** active
**Open question:** the crisp-vs-continuous nature of authored weather fields (Cartographer's unmapped unknown) — the texture serves both, but if fields are *only ever* crisp few-region the fallback (B) becomes the simpler primary; revisit if authoring practice shows that.
