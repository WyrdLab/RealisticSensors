# 0002 — Composition: the thermal image is built from layered axes

## In plain terms

A thermal pixel's temperature is assembled from a few independent layers, each
answering a different question:

- *How warm is this object overall?* — it has one bulk temperature that evolves over
  time.
- *What pattern is painted on it?* — an authored thermal texture, plus shape-derived
  bias (sharp edges read a bit cooler, recesses a bit warmer).
- *What is the world shining on it right now?* — a nearby fire's warm patch on the
  facing side, the sun-lit face brighter, the cold-sky-facing face cooler.
- *(Later) What's stuck to its surface?* — a scorch trail, a handprint, a wet patch
  that lingers and fades.

Keeping these separate is what makes "any mesh produces plausible thermal output with
no authoring" work, and lets a new effect drop in as a new layer without disturbing
the others.

## Decision

The rendered surface temperature is composed from layered **axes**:

- **Axis 1 — per-object bulk temperature** (the *level*): one temperature per object,
  physics-evolved by `UThermalWorldSubsystem` (see ADR-0003), pushed to the material
  each capture as `BaseT_C`.
- **Axis 2 — UV-bound surface decoration**: an authored thermal texture
  (`RS_ThermalTex=` absolute °C / `RS_ThermalTexPattern=` normalised → range) plus
  shape-derived bias (curvature / cavity). Bound to the mesh's UVs — *deforms with the
  mesh*, skeletal meshes included.
- **Axis 3 — UV-agnostic world-space additive layers**: per-pixel contributions that
  depend on world position/normal, not UVs — the nearby-heat-source layer, the
  sun-shade term, the sky-view term. Each is **zero-mean about the bulk level** (the
  bulk owns the *level*; these own the *spatial pattern*) so they don't double-count
  what the bulk already carries.
- **Axis 4 — surface-local stateful effects** (*queued, not built*): a per-object
  UV-space ping-pong render target that accumulates and decays — scorch trails, contact
  patches, weld marks. The only stateful/decaying axis. (The axis-3 heat-source shader
  function was deliberately written to reference no Material/View globals so it can be
  called from a compute pass for exactly this.)

## Why

The naive framing — "make a smarter thermal texture" — is unsolvable in general:
texture-on-arbitrary-mesh is fundamentally UV-bound and cannot be auto-authored for
every mesh. Splitting into independent axes — crucially with axes 1 and 3 being
UV-*agnostic* — lets "plausible output, no authoring" come from axes 1+3 while axis 2
stays available for *deliberate* authored detail. Orientation-dependent effects (a
standing vs. lying person heated by the sun) fall out of axis 3's per-pixel
`dot(normal, direction)` with zero UV involvement. Field surveys (gz-sim, Isaac,
CARLA, AirSim) confirm no one else has solved this; shipping the layered model is what
puts RS materially ahead.

## Consequences

- New effects are triaged as "which axis?" — and most are additive layers, which is
  why the scope litmus test (ADR-0001) usually passes.
- Anything that needs *persistent surface state* (not a stateless per-frame layer) is
  axis-4 work and waits for that machinery.
- The zero-mean discipline on axis 3 is load-bearing — re-introducing a non-zero-mean
  additive layer reintroduces the double-count it was created to kill.
