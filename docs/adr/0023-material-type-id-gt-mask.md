# 0023 — Material-type id GT mask via a gated second capture pass

> **Status (2026-07-01):** Accepted. **Supersedes the `debug_material_type` *encoding note*
> in ADR-0021.** The id *scheme* (untyped=1, `2+libraryIndex`) is settled; the **transport**
> pivoted mid-design (same day) from "ride the main-pass **A** channel" to a **gated second
> capture pass**, after finding `M_ThermalPass` is **Opaque + emissive-only** (`SCS_FinalColorHDR`,
> `ThermalSensor.cpp:84`) — so the RGBA16f **A is emergent coverage, not a value the material can
> write**, and RGB is full (ε/T/F_sky). ADR-0020's per-slot resolution and ADR-0021/0022's
> assignment + binding models are unchanged. Decided by the Body (Scott) via `/grill-with-docs`
> while scoping Plan-2 rung (c) **Deliverable 3** (task #18).

## In plain terms

The thermal sensor already emits per-pixel ground truth for temperature, emissivity, and
sky-view. The one categorical ground-truth product still missing is a per-pixel **material-type
mask** — "which pixels are glass, which are car-paint, which are rubber" — the material analogue
of the semantic-segmentation mask. It is a *labeling instrument* for ML consumers, **not** a
validation instrument (per-slot resolution is already proven by ε-binning; ADR-0020). This ADR
pins the id encoding, how it is transported out of the render, how the legend ships, and how a
categorical channel is colorized.

## Decision

**1. Transport — a gated second capture pass (NOT the A channel).** `M_ThermalPass` is Opaque and
writes only **Emissive** (RGB = ε, T, F_sky); the main pass's A is emergent **coverage** from
`SCS_FinalColorHDR`, not material-writable, and RGB is full — there is **no free material-driven
channel** in the main pass. So, mirroring the semantic sensor's proven **dual-pass** (its
`InstanceRT` + a second `CaptureScene`), when the `material_type` channel is requested the sensor
runs **one extra `CaptureScene`** into a second RT (`ThermalIdRT`):

- The **shared `MF_ThermalEncode`** gains a dynamic scalar **`bEmitMaterialId`** (default `0`).
  When `1`, the material floods emissive with the id (`Emissive = lerp(εTF_rgb, MaterialTypeId.xxx,
  bEmitMaterialId)`). It **must** be a dynamic scalar — a MID cannot toggle a *static* switch at
  runtime.
- The C++ flips `bEmitMaterialId = 1` on the already-swapped MIDs, captures to `ThermalIdRT`,
  flips it back to `0`, and decodes `round(R)`.
- **Gated** on a `material_type` output being requested (or `bExportAllDebugChannels`) → **zero
  extra pass, zero cost when off.** Defaults (`bEmitMaterialId = 0`) leave the normal thermal pass
  byte-identical.
- 2026-11-23: **the id pass is a camera cut**, as the temperature picture's render is, so both pictures of a frame
  are made under the same conditions (`RenderCapturePass(/*bCutThisRender*/ true)`; test
  `RealisticSensors.CameraSensor.FirstRenderCut.ThermalBothModes`: two cuts per capture with the id pass, one
  without). Before, it was not a cut and culled on the occlusion results the first render had just issued: the
  arrangement a two-draw segmentation capture's second draw had when, on a consumer's scene, it read another surface
  than its first (ADR-0052, decision 9). Measured before the change, the id pass as a cut against as it was, in
  interleaved runs: `debug_material_type` byte-identical, cut or not and run to run, on `S09_Outdoor` (134 and 92
  frames; its picture holds only 0 and 1) and on `S13_MultiMaterial` (material types 0 to 5, 37 to 40 frames).
  Corrected the same day, after review: that evidence is NARROWER than it reads: of the three sensors compared, only
  one could have shown a difference. S13's material-type picture does not change over a recording (41 of 41 files of
  one recording are the same file: its camera holds still). Of S09's two thermal sensors one is as static (93 of 93
  files the same) and the other holds 8 distinct pictures in 135 files, each of only 0 and 1. Whether either stage
  holds wind-moved meshes (the consumer's condition) was not checked. The S12 golden pins 4 material-type files with
  one sha256: one picture, on which a cut has nothing to change either. So the change rests on the reasoning (both
  renders of a frame made under the same conditions), not on a measured difference. Nothing counts or warns on a
  disagreement: the temperature picture has no spare channel to compare against.
- 2026-11-23, later: `RenderCapturePass` lost its `bCutThisRender` parameter and `CutsCameraOnFirstRender` became
  `CutsCameraOnEveryRender` (`CameraSensorBase.h`). With the id pass a cut, every render of every sensor that asks for
  cuts was one, so a "first render" condition and a per-render request no longer distinguished anything. A refactor,
  no behaviour change: the tests above keep their names and expectations.

**2. Id scheme — unchanged (untyped=1, library types from 2).** `round(R)`:

| `round(R)` | meaning |
|---|---|
| `0` | background — the id RT clears to 0 (the id itself encodes validity; no separate A needed) |
| `1` | **valid, untyped** — no library material type |
| `≥ 2` | valid, library material type index `round(R) − 2` |

Driven by a scalar **`MaterialTypeId`** on `MF_ThermalEncode`, **default `1`** — so every MID that
never sets it emits `1` (untyped). Per-material-type MIDs set `MaterialTypeId = 2 + libraryIndex`.
Exact in 16-bit float for ids up to 2048. This supersedes ADR-0021's `A = valid ? 1+typeIndex : 0`
note (which aliased untyped-valid onto type-0); reserving `1` for untyped removes the collision.

**3. Id definition — `id = 2 + raw index in `Library->Types``.** The 0-based position in the
library's `Types` array (`None`-named entries never render). Cross-run stability is **not**
guaranteed — the decode legend ships with every run instead.

**4. Legend — `material_type_list` in the thermal metadata JSON.** A `[{ id, type_name }]` block
in `PopulateConfigMetadata`, beside the `class_list` it already writes for the semantic palette.
Not a bespoke sidecar (seg's `instance_map.json` once-at-init/default-path write is a known
brittleness, ADR-0015), not a log line.

**5. Untyped is untyped — everything without a library material type reads `1`.** Inline per-slot
overrides, semantic-class fallback MIDs, the ambient fallback, and the legacy actor MID all emit
`1`. A material-type mask reports **library material type**; none of these *are* one. Semantic
class is already carried by the seg channel (the orthogonal axis, CONTEXT.md).

**6. Categorical colorize — a guarded discrete LUT; the raw EXR is the product.** The raw float
EXR (integer ids) is the deliverable; the `_colorized` PNG is an eyeball aid (ADR-0012). The
thermal colorize funnel (`ValueToColor`/`NormalizeValue`) is continuous-only, so `material_type`
gets a **discrete path guarded to the `MaterialType` channel** (a fixed qualitative table indexed
by `round(id)`), mirroring the seg sensor's `ClassColorLUT`. Display range `0 .. Types.Num()+2`.

## Considered options

- **Ride the main-pass A channel (the original plan, ADR-0021 note).** Rejected — `M_ThermalPass`
  is Opaque + emissive-only, so A is emergent coverage, not material-writable; an id there would
  require a blend-mode change, risking the ε/T/F_sky G-buffer.
- **Change `M_ThermalPass` off Opaque to write a custom A.** Rejected — translucent/masked changes
  depth-write and compositing, risking the working thermal G-buffer for no benefit over a gated
  second pass.
- **A dedicated id material + separate MID pool.** Rejected — a dynamic flag on the shared
  `MF_ThermalEncode` reuses the existing material swap + MID pools; no parallel asset set to sync.
- **Per-instance stencil (like seg instance ids).** Rejected — stencil is per-primitive; a
  multi-slot mesh has one stencil value, so it cannot separate slots. Per-slot ids require the
  per-pixel material output.
- **Reuse `ThermalDataRT` for the id pass.** Rejected — a second RT (`ThermalIdRT`) mirrors seg's
  `InstanceRT` and avoids serializing the id capture/readback against the main pass.
- **ADR-0021's `1 + typeIndex` id scheme.** Rejected — aliases untyped-valid onto type-0.

## Consequences

- **Body-side (one material edit):** `MF_ThermalEncode` gains `MaterialTypeId` (default `1`) +
  `bEmitMaterialId` (default `0`) scalars and a `lerp` on emissive. With defaults the normal pass
  is byte-identical, so the existing staircase stays green until the id pass is exercised.
- **C++:** a second RT `ThermalIdRT` + its async readback; the gated id `CaptureScene` inside the
  material-swap block (materials already swapped); `bEmitMaterialId` flipped on **every** active
  MID pool (per-type, class-fallback, ambient, inline, per-actor); decode `round(R)` →
  `CachedMaterialType`. `EThermalDebugChannel` gains **`MaterialType`, appended LAST** (UENUM
  serialized by value); added to `AllDebugChannels[]`, `GetDebugChannelLabel` (`"material_type"`),
  `GetDebugChannelArray`, `GetDebugChannelDisplayRange` (`0 .. Types.Num()+2`).
- **Cost:** one extra `CaptureScene` only when the channel is requested (off by default).
- **Validation** (`S13_MultiMaterial`, both-mode): read the id EXR, assert each ε-bin's pixels
  carry the right integer id **and** that the id mask agrees with the ε-bin mask; eyeball the
  categorical colorized mask (ADR-0012 — "not eyeballed" is non-pass).
- **Deferred (named):** distinct provenance ids; a raw-radiance channel; per-type Tier-1
  relaxation (carried from D1/D2).
