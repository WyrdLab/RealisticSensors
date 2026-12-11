# 0001 — Thermal system: purpose, "plausible-not-calibrated", and the scope litmus test

## In plain terms

The thermal sensor exists to generate **realistic-looking heat imagery for ML
training** across diverse subjects — people & animals, vehicles & machines,
terrain & structures, generic clutter — with **few, intuitive knobs**. "Realistic"
means the heat in the image *makes sense given the scene* — not that it matches a
real thermal camera's reading. A calibrated mode (matching real FLIR) is a possible
later add-on, pursued only when a concrete need appears. And we have a sharp test for
"is this still our job?": if a proposed feature would require a major rewrite, it
isn't — it's a different product.

## Decision

- The **primary product is the "loose pipeline"**: plausible-by-structure thermal
  imagery for ML training, parameter-light, with co-registered ground truth.
  Quantitative accuracy vs. real instruments is *not* a goal here; **scene-correlated
  structure** is — sun/shade geometry, occlusion shadows, hot-source proximity,
  thermal-mass lag, day/night variation — because that is what an ML model can learn
  from (random per-object offsets cannot).
- The **"calibrated pipeline"** (Tier 2 + a material-property library + view factors +
  a real-FLIR validation harness) is **secondary and contingent** — built when a
  concrete calibrated use case exists, not co-equal with the loose pipeline.
- **Scope litmus test**: every in-scope extension must land *additively* on the
  load-bearing structure (per-object `UThermalObjectComponent` + the
  `UThermalWorldSubsystem` registry/solver/seams + the layered composition of ADR-0002
  + the environment volumes of ADR-0004). If supporting an extension would force a
  major rewrite, that is the signal it is outside the plugin's purpose. **Caveat — this
  applies once the structure has *settled*.** We are still *building* the system: the
  structure itself can and should change as we learn (the no-backward-compat-during-dev
  policy applies), and the ADRs here are *living* — a later one supersedes an earlier
  one. The litmus test guards a *mature* design against scope creep; it is not a freeze
  on structural evolution during the development push.
- **In scope** (must be absorbed additively): day/night & seasons; weather (rain & wet
  surfaces, snow, frost, fog-as-attenuation); indoor (HVAC air zones, no-sky,
  window-filtered sun); dynamic/moving subjects & forced convection; more
  source/emitter types (multiple directionals, spot cones, oriented panels, area
  sources); surface conditions (wet/snow/frost/dust/soot/scorch) and their
  stateful/trailing variants; the body/creature archetype; the material library.
- **Out of scope** (rewrite-class — explicitly *not* this plugin's job): spectral /
  multi-band thermal (stays single-band gray-body); specular IR reflections (stays the
  crude diffuse environment-temperature reflection); full path-traced LWIR; a learned
  image-to-image thermal net (a different artifact — it loses the
  co-registered-ground-truth story).

## Why

The original effort drifted toward physics fidelity — a resistance-network ODE with
un-authorable parameters (Watts, J/m³K, conductivity) — which an external review
flagged as missing the point: it added the very complexity the work was meant to
remove. Naming "plausible, parameter-light, structure-first" as the goal — and the
calibrated path as contingent — keeps investment aimed at what ML training actually
needs. The litmus test exists because the standing temptation is "just one more"
physics feature; the test turns "should we?" into a structural question with a clear
answer.

## Consequences

- The roadmap front-loads *coverage* (more conditions, more subjects) and *demos* over
  *accuracy*; the material library / view-factor work waits for a calibrated customer.
- We say no to spectral, specular-IR, path-traced, and learned-net requests by
  pointing at this record — and we take "this would need a rewrite" as evidence we're
  off-scope, not as a challenge to attempt it.
