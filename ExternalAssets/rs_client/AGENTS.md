# AGENTS.md — engineering instructions for `rs_client`

`rs_client` is the Python control surface for the RealisticSensors plugin: it configures,
drives, senses, and records against a running UE world over HTTP/JSON-RPC.

It is **a deliverable, not a tool we merely consume.** It is being developed, refined and
improved as part of the thermal host project. When a real scene needs something the
client cannot express, that is a design gap to close here — not something to route around
with a bespoke script in a consuming repo.

---

## Status: beta, and that is a licence

**There are no external customers.** The only consumers are the thermal host project and the RS
plugin's own tests. Backwards compatibility is **not** a constraint, and breaking changes
are not something to apologise for or work around.

The obligation that replaces it is harder: **get it right for the long term.** Freedom to
break is only worth having if it is spent on better shapes rather than on churn. When this
gains its first outside consumer, that freedom ends — so spend it now.

## What "right" is measured against

1. **An arbitrary user's UE scene.** The primary target. Ask of every capability: does this
   work for content we did not author? An instance-shaped design that only fits our stage
   maps has failed, however well it fits them.
2. **The ROS / downstream-renderer shape** — commands in, sensor data out — is the **forcing
   function**. It chooses *which* capability gets built next, and keeps generality honest:
   abstractions justified by a real second case, never an imagined one.
3. **A general simulation client** in the AirSim mould is kept in view and **not delivered
   for**. Breadth we may never need is not a design goal.

## The rules

**1. The milestone yields on quality, never on scope.** A consuming project may ship a
*lesser capability* using what exists. It may not ship a bespoke workaround that dodges an
API gap.

**2. A one-off is permitted as a declared first draft.** It can be the minimum viable
version from which the general capability is written — often the best way to find the real
shape. What is forbidden is a one-off that pretends to be finished work. Therefore:

- the design note exists **before** the one-off ships, not after. If the note cannot be
  written, the shape is not understood well enough to draft against.
- the one-off carries a `DEBT:` marker at the code site naming that note.
- the marker is deleted in the commit that lands the real capability.

**3. Find the load-bearing distinction before designing the surface.** Not "fly vs walk vs
teleport" but *who owns the trajectory*. Not "capture vs record" but *who owns the clock*.
The surface taxonomy is usually a mode within the real axis, and designing to the taxonomy
produces a method per combination.

**4. A convenience alias must hold zero logic.** It earns its place by reading correctly at
call sites and costing nothing. The moment an alias needs an `if`, it is not an alias and
must justify itself as a real method.

**5. Do not ship a promise you have not kept.** An enum value that raises
`NotImplementedError` is a lie in the autocomplete list. Two implemented modes beat four
declared ones.

**6. Write down what you are NOT building.** Every design note carries that section. The
absence of a feature should be a recorded decision, not an oversight a later reader has to
guess about.

## Design notes

**Trigger** — write one when adding or changing:
- a wire method,
- a public type, or
- a return shape.

Parameters on existing methods do not trigger a note.

**Minimum form** — four sections, and twenty lines is a legitimate length:

1. **The distinction that matters** — the real axis (rule 3).
2. **Public surface** — every symbol being added.
3. **Explicitly not building now** — the scope fence (rule 6).
4. **What would change this design** — the questions whose answers would reshape it.
   Flag anything *painful to retrofit* (batching, identity, coordinate frames) and settle
   it now rather than later.

A sketch with docstrings and a UE-side section are valuable when the shape is contested and
skippable when it is obvious.

**Notes are not ADRs.** A note describes a *shape* and goes stale once implemented. An ADR
records a *contested decision* and is durable. When a note contains a genuinely contested
choice, that choice becomes an ADR in the RS repo and the note cites it by number. Most
notes produce zero ADRs, and that is correct.

Notes are dated, one per capability, and are working records, left out of the public repository.

## Testing

Two tiers, and the second is the one that gets skipped.

**Pure logic** — target resolution, wire encode/decode, handle state machines — gets unit
tests with **no engine**. The plugin's `MatchScanRule` / `ResolveTypeForMaterial` tests are
the model: pure functions, trivially testable, fast.

**Anything crossing the wire** gets one exercise that **has been observed failing**. Not
"has a test" — *shown to go red*, by forced injection if the natural trigger will not
reproduce. A check that has only ever been seen green is a claim about the check, not about
the property. This standard is not negotiable downward; it is the one the frame-pairing
work had to meet, and it is why that defect class is closed.

**Docstrings** are NumPy format on the whole public API, and gated: `tests/test_docs_gate.py`
runs ruff and pydoclint (pinned; config in `pyproject.toml`) on the package, so the suite fails
on a missing section or a Raises that does not match the body.

Stage form is an open question worth prototyping: an authored `.umap` stage wins when a
test needs specific **authored content** (a four-slot car, a known-emissivity plate); a
pure-Python stage against an existing map wins when a test needs a specific **sequence of
operations** against arbitrary content. Treat that as a hypothesis to check, not settled.

## Placement

`rs_client` currently lives at `ExternalAssets/rs_client` inside the RealisticSensors
plugin, so it versions, ships and is pinned with RS. That is accepted for now.

**Extract it to its own repo when either happens:** a consumer appears that is not RS or
the thermal host project, or a consumer needs a version of `rs_client` that the RS pin cannot give it. The
likely destination is a standalone repository alongside RealisticSensorsForge and the
results viewer.
