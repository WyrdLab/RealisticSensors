# 0012 — Visual-stage verification model (S09+ ships ordering + bands + PNG baseline, not pixel equality)

> **Status (2026-05-27):** Locked as part of R19 (M3.10.13 — S09_Outdoor)
> design. Extends the showcase-staircase strategy (ADR-0008) with a
> verification doctrine for non-bench stages.

## In plain terms

The S00–S08 stages each vary one parameter at a time, so a Python script can
read an EXR pixel and assert it equals a known computed number. **S09 doesn't
work that way.** S09 is an outdoor scene — terrain, multiple materials, a
moving sun, weather sweeping through, animals, two cameras — hundreds of
parameters interacting. There is no "this pixel should equal X °C" we can
write down honestly. But we still need automated regression: if a future
solver change breaks something, we want a red light, not a "looks fine to me."

So visual stages verify a **different kind of correctness**. They check that
**relationships between regions** hold (asphalt is hotter than grass at
noon), that **named regions land in plausible bands** (asphalt at noon
between 45–70 °C, not 5 °C or 300 °C), and that **the rendered image hasn't
drifted** from a committed reference PNG. Bench stages remain the source of
absolute physics truth; visual stages are first-class for **regression** but
explicitly second-class for **absolute correctness**.

## Decision

**Visual stages verify three layers, in priority order. All three ship in
every visual stage's `verify.py`.**

### L1 — Anchor ordering (the cheapest, the strongest)

Named pixel regions in the EXR are extracted by stage-authored masks (one
PNG mask per anchor, baked from the scene's UV / world-position metadata or
hand-drawn over a reference frame). `verify.py` asserts **relative
inequalities** between anchor means:

```python
assert mean(asphalt) > mean(grass) + 5.0,    "noon: asphalt should be ≥ 5°C hotter than grass"
assert mean(shaded_ground) < mean(lit_ground), "shaded ground cooler than lit"
assert mean(deer_body) > mean(grass) + 3.0,  "warm-body detection"
assert mean(sky) < mean(ground_avg) - 10.0,  "cold sky"
```

Ordering checks are robust to **absolute drift** (a 2 °C climate shift
across the scene doesn't break the relationship) but fail cleanly on
**relationship drift** (if the solver inverts emissivity sign tomorrow, the
ordering between high-ε and low-ε regions flips and L1 fires red). This is
the strongest signal a visual stage can give and it is the one we lean on.

### L2 — Anchor magnitude bands

Each anchor also gets a wide expected band:

```python
assert 45.0 <= mean(asphalt_noon) <= 70.0,  "asphalt noon plausibility"
assert 10.0 <= mean(pond) <= 25.0,           "pond plausibility"
assert 30.0 <= mean(deer_body) <= 38.0,      "body-temp band"
assert -50.0 <= mean(sky) <= 10.0,           "sky-T band"
```

Bands are **wider than bench-stage tolerances** — typically ±10–15 °C for
ground anchors, narrower for bodies. They catch *catastrophic* drift (the
solar gain term goes to zero; the sky-T calculation breaks) without
demanding bench-stage pixel precision the integrated scene can't honestly
provide. **Bands are documented in the stage README** with their citation
("asphalt at noon in mild summer, full sun, 50% RH: Zhao'23 anchor, expected
50–60 °C, band widened to 45–70 to absorb solver uncertainty").

### L3 — PNG visual baseline regression

For each named "regression frame" (typically 6–12 per stage, hand-picked
from the capture set: one per phase boundary, one per time-of-day extreme,
one mid-weather-front), a small reference PNG (Cam_Observation, ironbow
palette, 512×512 typical) is committed to the stage directory under
`baseline/`. `verify.py` runs a tolerance-bounded diff:

```python
def png_diff(rendered, baseline, eps=4.0 / 255):
    """Mean per-pixel ironbow-channel diff. eps in [0,1]."""
    return abs(rendered - baseline).mean()

assert png_diff(rendered, baseline) < eps_per_frame, f"{frame}: visual drift"
```

L3 is the *loudest* signal — even a small solver change shows up as a
nonzero diff — but also the most *brittle*: an intentional MID-graph tweak
that's strictly an improvement breaks the baseline. **Intentional baseline
changes are explicit ceremony** — the PR that ships the solver change also
regenerates the baselines, updates `verify.py` band constants if needed, and
documents what changed in the stage README. This is a feature, not a bug:
visual drift should never happen *silently*.

### Why all three layers (not just one)

| Layer | Detects | Tolerates | Fragility |
|---|---|---|---|
| L1 ordering | relationship inversion (sign flip on a term) | absolute drift, scaling | very low |
| L2 bands | catastrophic numerical drift (term going to zero / blow-up) | small offsets within band | low |
| L3 PNG diff | any visual change | nothing | high (per-frame eps tunes it) |

L1 alone misses scale errors (everything is 100× hotter but ordering holds).
L2 alone misses sign flips inside a band (asphalt and grass both land in
their bands but their relative positions invert). L3 alone fires constantly
on intentional improvements without telling you *what* changed. The three
together give a regression with a useful diagnosis path: L1 red = "physics
relationship broke"; L2 red = "magnitude is implausible"; L3 red = "image
changed, check whether it was intentional."

## Stage-author obligations

Every visual stage (S09+) ships:

1. **Anchor mask PNGs** — one per named anchor region (asphalt, grass, pond,
   shed_shadow, etc.). Baked from UV / world-position metadata at scene
   author time. Committed under `S09_*/anchors/<name>.png`.
2. **Reference frame baselines** — committed under `S09_*/baseline/<frame_NNN>.png`.
   ~8–12 per stage. Small (~100 kB each).
3. **`verify.py` with all three layers** — bands documented with citations.
4. **`README.md` per S08 format** — adds an `## Anchor map` section naming
   each anchor + a `## Regression-frame manifest` naming each baseline frame
   with the qualitative observation it captures ("frame 045: sun at azimuth
   E, shed shadow falls on asphalt, weather front clear").
5. **Baseline-regeneration script** — `regen_baselines.py` that re-runs the
   capture and copies the named frames into `baseline/`. Run by the author
   when an intentional solver change requires baseline update; never run by
   CI.

## What this is NOT

- **Not a replacement for bench-stage verification.** S00–S08 remain the
  source of absolute physics truth. They cover the solver's individual
  features in isolation; visual stages cover the integrated system's
  behaviour. Both layers are required.
- **Not "screenshot tests."** L1 + L2 do most of the work; L3 is the
  catch-all for things the structured asserts miss. A stage that shipped
  only L3 would be a screenshot test and would be brittle theatre. The
  doctrine demands all three.
- **Not a path to per-pixel bench testing on rich scenes.** If a future
  stage needs pixel-equality precision on something visual stages can't
  give, that's a signal to author a new bench stage isolating the
  feature, not to tighten L2 bands until they become bench tolerances.

## Why this shape

- **Honest about uncertainty.** The integrated solver in a rich scene has
  modelling uncertainty (emissivity tables, solar gain approximations,
  view-factor estimates) that compose multiplicatively. Demanding bench-
  stage pixel precision on the result would be dishonest — we'd be hiding
  the uncertainty in tight tolerances that happen to pass on our reference
  hardware. Bands documented with citations name the uncertainty instead.
- **Cheap to author, strong regression coverage.** L1 ordering asserts are
  *trivial to write* — most are single inequalities — and they catch the
  loudest classes of bug. L2 bands take ~15 minutes per anchor to look up
  citations. L3 baselines are mechanical: render once, commit, diff
  against on subsequent runs.
- **Future-proof.** As #76 (materials), #78 (bodies), R15 (atmosphere),
  R18 (view-factor) land and the solver changes, **L3 baselines need
  regeneration** — but L1 + L2 bands typically don't, because the
  *relationships* and *plausibility bands* are stable across solver
  improvements. The ceremony of L3 regeneration is the right kind of
  friction: it forces the author to look at each baseline frame and
  confirm the change is intentional.

## Alternatives considered

- **Bench-stage pixel-equality extended to visual stages.** Rejected:
  modelling uncertainty in integrated scenes (composition of solver
  approximations, sun-angle drift, view-factor estimates) means tight
  tolerances either silently mask bugs or fire constantly. Honest band
  widths kill bench-grade precision in this regime.
- **Pure L3 PNG baselines only.** Rejected: brittle (any solver
  improvement requires regeneration), poor diagnosis (red diff doesn't
  tell you *what* broke), and a screenshot test is exactly the kind of
  Coherent-Falsehood-prone artifact the Soul System guards against — it
  passes when the scene is *internally consistent with the prior render*,
  not when it matches the real-world thermal physics.
- **Pure L1 ordering only.** Rejected: misses scale errors (everything is
  100× too hot but ordering holds — L1 passes, the scene is unusable).
  L2 bands are the cheap fix.
- **One large hand-written "qualitative" markdown checklist run by the
  Body each cycle.** Rejected: not automatable; the Body forgets; the
  S00–S08 baseline shows automated verify.py is worth the authoring cost.

## Open questions

- **eps tuning per L3 frame.** First pass: `eps = 4.0/255` (~1.5% per-pixel
  channel diff). Revisit per stage if false-positive rate is high.
- **Floating-point determinism across hardware.** L3 baselines were
  captured on Scott's machine; CI on different hardware may diff at the
  noise floor. Open question whether to (a) bump eps generously for L3,
  (b) gate L3 to "developer machine" runs only, or (c) accept that L3 is
  an author-discipline tool, not a CI gate. **Lean (c) for v1.**
- **Where does video / temporal-coherence regression land?** S09 captures
  ~30 still frames per camera. A future stage might want temporal
  consistency (no flicker between adjacent frames). That's a v2 question;
  v1 visual stages are still-frame-based.

## References

- [ADR-0008](0008-showcase-staircase-regression-strategy.md) — showcase-
  staircase parent: rungs are stages, each stage adds one feature, each
  ships a verify script. S09 is the first non-bench rung; this ADR
  extends the strategy to that regime.
- [ADR-0009](0009-standalone-stage-umaps.md) — standalone stage umap
  pattern (S00–S08 inherit). S09 follows the same pattern.
- `PLAN.md` M3.10.13 (the original thermal repo — not part of RS) — R19 milestone where this lands.
- `Stages/S08_Weather/README.md` (the original thermal repo — not part of RS; the original link pointed at a STALE consumer checkout, not the live
  consumer tree)
  — README format that S09 inherits and extends with anchor-map +
  regression-frame manifest sections.
