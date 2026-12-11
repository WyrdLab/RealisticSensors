# 0020 — Per-slot material thermal via the Material Thermal Library

> **Status (2026-06-29):** Accepted. Decided by the Body (Scott) via `/brainstorming` →
> `/grill-with-docs` (2026-06-29), scoping Plan-2 rung (c). Design doc:
> `docs/plans/2026-06-29-plan2-rungc-per-slot-thermal-vehicle-design.md`. First consumer is the
> `S13_MultiMaterial` validation stage. **Builds task #76** (`UMaterialThermalLibrary`).

## In plain terms

Until now a thermal object resolved **one emissivity per mesh** — the material-swap loop stamped a
single thermal Material Instance onto every material slot (`ThermalSensor.cpp:2189-2194`). So a real
car (one mesh; body / glass / chrome / tyres slots) could only render as a single ε. The
metal/glass/rubber distinction — the whole point of "validate appearance on real multi-material
objects" — was physically inexpressible.

This ADR introduces **per-slot material thermal**: each material slot resolves its **own**
`FMaterialThermal` (ε, α, τ) by mapping the slot's source material to a **material type** in a new
**Material Thermal Library**. One actor now renders many ε's.

## Context

Two facts forced the shape of the decision (both established by archaeology during grilling):

1. **The seg palette is the wrong home.** Its taxonomy is *semantic classes* (car, building, road)
   — *what an object is*. Glass / chrome / rubber are *material types* — *what a surface is made of*.
   A car is one semantic class but wears many material types; the two are orthogonal. Putting
   material types on the palette would conflate them and, when per-slot segmentation eventually
   lands, would wrongly stencil a car's glass as its own *semantic* class.
2. **A shared per-class MID pool already exists.** ADR-0010's auto-realism path keeps
   `ClassFallbackMIDs` — one shared Material Instance per semantic class, built and pushed per-frame.
   The same pattern serves per-slot resolution without minting per-instance state.

## Decision

- **Material type ≠ semantic class.** Material type is a first-class, orthogonal taxonomy. It lives
  in a new `UMaterialThermalLibrary` (`UDataAsset`) — named `FMaterialThermal` entries
  ("AutomotiveGlass", "Steel", "Rubber", "CarPaint", …). This is task #76, now built by this work.
- **The library owns material → type identity.** Each entry carries a
  `TArray<TSoftObjectPtr<UMaterialInterface>> SourceMaterials` — the UE materials that ARE this type.
  Inverted (the type owns the array) for trivial expansion.
- **Runtime resolution is exact and deterministic.** Per slot: walk the material's parent chain to
  the base `UMaterial`, look it up in a reverse map built from the library's `SourceMaterials`.
  No fuzzy matching at runtime. Miss → actor-level ε (today's behaviour). Fuzzy/name matching is
  confined to an **author-time editor utility** that writes exact asset refs into the library.
- **Slots share a per-material-type MID by default.** A new pool (`TMap<FName type → MID>`) mirrors
  `ClassFallbackMIDs`. Every car's glass slot shares one `AutomotiveGlass` MID — O(material types),
  not O(actors × slots). A per-instance MID is minted **only** when an explicit per-slot override
  sets a value the shared MID cannot express.
- **Precedence:** explicit per-slot override ← library lookup ← actor default. Single-slot meshes and
  untagged content are untouched (no regression).
- **Validation instrument:** per-slot resolution is provable *now* via the existing
  `debug_emissivity` channel — in material mode (the staircase default) it is the rendered `R` channel
  of `M_ThermalPass` (`DecodeMaterialPassPixels`), already per-pixel/per-slot. A dedicated
  `debug_material_type` channel (resolved type index per pixel) is needed only to separate **same-ε**
  materials; it lands in the consuming work (the `S13_MultiMaterial` stage), where the render-channel
  encoding (A/validity channel vs a second RT — the RGBA output is full) is decided against the real
  need. The enum is serialized by value → append the new value last.

## Alternatives considered

- **Material types as seg-palette entries.** Rejected: conflates the two taxonomies (see Context #1);
  fast but ontologically wrong and a trap when per-slot seg arrives.
- **Mint a per-(actor, slot) MID for every slot.** Rejected as the default: O(actors × slots) state
  and a real binding-model refactor (`ActorMIDBindings` / the per-actor push loops), for state the
  common case does not need. Retained only as the explicit-override escape hatch.
- **Per-pixel thermal blend** (the `M_ThermalLandscape` `LandscapeLayerWeight` pattern generalized to
  props). The right tool for a *single*-slot mesh whose materials are mixed *inside* one material
  (vertex-colour / texture-mask). Orthogonal to per-*slot* resolution; **deferred** as a distinct
  later mechanism.

## Consequences

- **#76 ships early**, driven by a concrete consumer rather than as speculative infrastructure.
- The car (and any multi-slot asset) gains correct per-material ε for **free at runtime** once its
  materials are in the library — the "arbitrary user content" test (mind #6) is met via the
  author-time scan.
- A second debug channel and a second shared-MID pool are added; both follow existing patterns.
- **Deferred (named):** per-slot *semantic* segmentation; runtime name-pattern matching; per-pixel
  single-slot blend; per-slot α/τ *validation* beyond ε.
