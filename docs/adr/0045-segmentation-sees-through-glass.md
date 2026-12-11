# 0045 — Segmentation sees through glass: both renders leave out a surface that writes no stencil

> **Status: Accepted 2026-10-30 — the owner's choice in the testbed's S09 diagnosis (testbed 2.2d-2, a testbed
> record's finding 2), for now.** Built in RS `b9025072`. Whether glass should count as the object long term is
> open: a testbed idea, deliberately not scheduled.

## In plain terms

The segmentation sensor makes two images of one view. The **class image** (`raw/`) says what kind of thing each
pixel is (car, wall). The **instance image** (`raw_instance/`) says which object it is (car #1). They come from two
separate renders, and they must agree about the same pixels — a consumer cannot tell which one is wrong when they
do not.

They did not agree on glass. Through a car's windows the class image showed the wall behind the car, and the
instance image showed the car. Stage S09 caught it: about 273 pixels a frame, 4 % of the car, all in the window
band. Now both images see through glass. A car's mask has holes where its windows are.

## Context

- The class render is a post-process over the custom stencil. A translucent material writes the stencil only when
  its base material sets **Allow Custom Depth Writes** (`FMaterialResource::IsTranslucencyWritingCustomDepth`), so
  through ordinary glass the stencil holds whatever is behind it.
- The instance render (`USemanticSegmentationSensor::CaptureInstancePass`) swapped EVERY material slot of every
  labeled mesh to the opaque, unlit `MI_InstanceID`, so glass became solid.
- The car mesh (`/RealisticSensors/Maps/LevelAssets/car`) has two `BLEND_Translucent` materials, `glass` and
  `taillight_cover`. S09 is the only stage with see-through parts in front of another labeled object.

## Decision

1. **A slot that writes no custom stencil is absent from both renders.** `IsSeeThroughToStencil(Material)` is true
   when the slot's material is translucent (a material instance's blend-mode override counts) and its base material
   does not set Allow Custom Depth Writes — the engine's own test, inverted. Such a slot keeps its own material in
   the instance pass, and the instance pass draws no translucency (`ShowFlags.SetTranslucency(false)`), so it sees
   what is behind the slot, as the class pass does. An empty slot counts as opaque (the default material).
2. **The alternative was rejected for now: glass counts as the object in both renders.** The class render sees
   glass only if each glass material sets Allow Custom Depth Writes. That is content, not RS: RS cannot set it on a
   consumer's assets, and any glass that misses it brings the disagreement back.
3. **Loosening the testbed's agreement check for glass was rejected.** The rasters would still disagree; the check
   would just stop saying so.

## Consequences

- An object's instance mask has holes where its glass is. A crop by mask, or a training label of "car", loses the
  windows. Consumers are told in the RS merge notes ("Segmentation sees through glass").
- S09, both modes: 0 disagreeing pixels in every frame (was 273/277); the car masks shrank by exactly that.
  Test `RealisticSensors.Segmentation.InstancePass.TranslucentSlotIsSeeThrough` covers the predicate.
  2026-11-19: that test was deleted with the material swap (ADR-0052 decision 9, its commit 6); the line above stays
  as written. Since then the instance picture comes from the same stencil draws as the class picture, so both leave
  out a surface that writes no stencil by construction, and the cases below that still disagreed no longer apply to
  the instance picture. No test or stage check names glass now.
- **Still disagreeing, by the same mechanism** (the review of `b9025072`; no stage exercises them):
  - a translucent slot that DOES set Allow Custom Depth Writes writes the stencil only where its opacity reaches
    the opacity clip value, while the instance render draws all of it;
  - a masked slot: the class render clips by the opacity mask, the opaque `MI_InstanceID` draws the whole card
    (foliage, grilles, fences);
  - a world-position-offset material: it moves in the class render, not in the instance render (wind-animated
    foliage, at its silhouette).
- A slot whose material has no shader map yet (a cold derived-data cache, or a packaged build missing a usage flag)
  draws the engine's default material in both passes, and in the instance pass that decodes as ids no
  `instance_map` holds. In the editor this is the first render, which the instance pass already discards.

Revisit with that testbed idea: per class, or as a sensor option, and the three gaps above.
