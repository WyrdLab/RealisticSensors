# 0016 — A warm-blooded body is a fixed source held at body temperature, not a coupled receiver

> **Status (2026-05-29): Accepted.** Decided in a `/grill-with-docs` pass for
> S09 slice 4, after an Archaeology turn mapped the three heat-generation /
> fixed-temperature mechanisms the solver actually exposes
> (`HeatGenerationRate_W` → `DeltaHeatGen_C`, `bSkipDynamics`, and
> `FSurfaceCondition::EnergyBalanceFlux_W_per_m2`). Pairs with
> [ADR-0003](0003-fidelity-ladder-tiers.md) (fidelity ladder) and
> [ADR-0015](0015-object-sampling-via-per-instance-seg-mask.md) (the seg-mask
> sampling that measures these bodies).

## In plain terms

A showcase scene needs **bodies** — a deer, a person — that read at roughly body
temperature in a thermal image. The tempting move is to model an animal "properly":
give it a metabolic heat source (`HeatGenerationRate_W`, ~100 W for a large mammal)
and let the physics find an equilibrium. The solver supports exactly that, in both
Tier 1 (the Watts term becomes `DeltaHeatGen_C`, `ThermalWorldSubsystem.cpp:2484`)
and Tier 2 (it enters `Q_net`, `:1790`).

But that path **re-couples the body to the sun**: the equilibrium blend still adds
`DeltaSolar` on top, so a metabolic body sitting in direct sun reads warmer than the
same body in shade. That is precisely the structure we **do not** want, because it
collides with the one signal that makes a body legible in a thermal scene.

The discriminator problem: in slice 3, sun-lit cars reached **38 °C**, *above* a
~33 °C body. So "a body is the hot thing" — any absolute temperature threshold — is
already false. What actually separates a warm-blooded body from a sun-baked rock is
that **the body reads the same in sun and in shade** while inert stone's temperature
**tracks the sun**. A sun-blind body makes that signal exact; a metabolic body
muddies it.

## Decision

**A warm-blooded body is modelled as a fixed source held at body-surface temperature
(`RS_ThermalSource=33` → `bSkipDynamics`, `ThermalWorldSubsystem.cpp:1744`), which is
sun-blind by construction — not as a Tier-1/Tier-2 receiver with a metabolic
`HeatGenerationRate_W` term.**

- The held bulk (~33 °C body-surface, not 37 °C core — fur/skin emits cooler than
  core) pushes to `BaseT_C` and is rendered + measured like any surface.
- Per-pixel **axis-3** layers (sun-shade, curvature) still ride on top and are
  **zero-mean**, so the body is non-flat in appearance while its **seg-mask mean stays
  sun-independent** — appearance realism without sun-coupling the measured level.
- The metabolic-Watts path is **not deleted** — it is the **calibrated-pipeline**
  option (CONTEXT.md §calibrated-pipeline), available when a use case needs a body that
  genuinely warms in sun and obeys heat capacity. The loose pipeline defaults to the
  fixed hold.

### The discriminator this enables (S09 slice-4 L1)

A **2×2** of {body, boulder} × {sun, shade}, sampled by seg-mask mean (ADR-0015),
yields a **threshold-free, difference-of-differences** guard:

- `body_sun ≈ body_shade` (sun-independence)
- `boulder_sun ≫ boulder_shade` (a Tier-1 stone's `T_eq` tracks the sun)
- `(boulder_sun − boulder_shade) ≫ (body_sun − body_shade ≈ 0)` — survives slice-3's
  38 °C cars because it never compares against an absolute number.

An *intra-silhouette uniformity / std* test was considered and **rejected**: both a
body and a Tier-1 rock have a single bulk temperature, so their only per-pixel spread
is the **shared zero-mean sun-shade layer** — a sun-lit rock and a sun-lit body have
comparable spread. The whole signal lives in the mean.

## Why this shape (the trade-off)

| | Fixed hold — `bSkipDynamics` (chosen) | Metabolic — `HeatGenerationRate_W` (Tier-1/2) |
|---|---|---|
| Sun-independent mean | **yes, by construction** | no — `DeltaSolar` adds on top |
| False-positive discriminator | clean (diff-of-diffs) | degraded (sun-body drifts toward rock) |
| Loose-pipeline fit (learnable structure) | **"warm-blooded ⇒ ~constant"** | quantitative realism the loose pipeline doesn't chase |
| Heat capacity / warm-up transient | none (snap or τ-ramp) | yes (physically integrated) |
| Authoring cost | one tag | Watts + ε/α/C tuning to balance environment |

The fixed hold is the **loose-pipeline-correct** choice: it captures the structure an
ML model can actually learn and hands the discriminator its cleanest possible form.
The metabolic path buys transient/quantitative fidelity that only the calibrated
pipeline needs.

## Consequences

- Bodies are authored with one tag (`RS_ThermalSource=33`); no per-body physics tuning.
- Sun and shade body instances read **identically** — a feature (the sun-independence
  demo), not a bug; the inter-body L1 is equality, the cross-class L1s carry the load.
- A body that should *visibly warm in the sun* (e.g. a corpse cooling, a sun-basking
  reptile) is out of scope for this model and signals the calibrated path.
- Optional `WarmupTimeConstant_s` / `CooldownTimeConstant_s` give a ramp if a future
  stage wants a body cooling toward ambient (`bSourceEnabled=false`) — available, unused
  here.

## Alternatives rejected

- **Tier-1/Tier-2 metabolic `HeatGenerationRate_W`** — physically richer but sun-couples
  the measured mean, degrading the false-positive discriminator; deferred to the
  calibrated pipeline.
- **An intra-silhouette uniformity (std) L1** — does not discriminate body from rock
  under the single-bulk + shared zero-mean-layer architecture.

---
**Source:** `/grill-with-docs` S09 slice-4 design pass + Archaeology of the solver's heat-gen / fixed-temp mechanisms (2026-05-29).
**Reinforced by:** the loose-pipeline scope (CONTEXT.md — scene-correlated *structure* over FLIR-quantitative accuracy); ADR-0015 (seg-mask mean is the measurement); ADR-0003 (fidelity ladder — fixed source vs Tier-1/2 receiver).
**Sub-class:** n/a (project ADR, not an operations/ file).
**Adopted:** 2026-05-29
**Status:** active
**Open question:** the held value is ~33 °C body-*surface*; if a later stage needs species/clothing variation (a deer's fur vs bare skin), does that become a small per-body parameter or a tiny body material-library (ties to task #76 `UMaterialThermalLibrary`)?
