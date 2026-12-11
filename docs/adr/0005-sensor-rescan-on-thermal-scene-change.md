# 0005 — Sensor scan refreshes on thermal-scene change (component-lifecycle hooks into M3.9's per-actor dispatch)

## In plain terms

When you mutate the world's thermal scene at runtime — destroy and recreate the
thermal-tagged cube, attach a new thermal source mid-session, swap a body archetype
in — the sensors that were already looking at that world need to *notice*. Today
they don't reliably: a `UThermalSensor` that initialised before its subject existed
keeps rendering the subject as background even when the subject is right in front
of the lens.

The mechanism to notice is **already shipped** — that's the whole point of this
record. Milestone 3.9 built a per-actor rescan pipeline: sensors implement
`RescanActor(AActor*)`, the world subsystem dispatches it when actor authoring
state changes, and the thermal sensor's implementation already handles MID
rebinding + stable stencil-ID reuse correctly. What was missing was a *trigger*:
M3.9 fired only on tag-mutation RPC, actor spawn, and actor destroy — none of
which catch the case where a `UThermalObjectComponent` is destroyed and re-created
on an actor that *stays alive* (`ClearAll` + `setup_stage` re-author).

The fix is small and lives entirely on the publisher side: when a thermal
component registers, unregisters, or gets its tag re-parsed on an existing
component, the thermal world subsystem notifies the sensor world subsystem that
the owning actor's authoring state changed. That dispatches the existing
`RescanActor` virtual on every subscribed sensor; each one — including the
already-correct `UThermalSensor::RescanActor` — does its surgical rebind. No new
mechanism, no new sensor virtual, no new generation counter.

This ADR therefore records a small architectural commitment: **all
sensor-cache-invalidating thermal-scene mutations route through M3.9's existing
per-actor dispatch**. We don't grow a second parallel system. The (renamed)
`NotifyActorMutated` becomes the single seam.

Companion to ADR-0001..0004: the others describe *what* the thermal world is
and *how* it computes. This one describes *how the sensor's view of that world
stays correct as authoring state mutates over time, under one unified mechanism*.

## Decision

- **`USensorWorldSubsystem::NotifyActorTagsMutated` is renamed
  `NotifyActorMutated`.** The dispatch behaviour is unchanged — synchronously
  call `RescanActor(Actor)` on every registered sensor whose `RescanPolicy ==
  Subsystem`. The rename reflects that the trigger surface is broader than tag
  mutations: any change to an actor's sensor-cache-relevant authoring state
  flows through this method. Per the no-backward-compat-during-dev policy the
  old name does not get an alias; we update all call sites in one commit.

- **`UThermalWorldSubsystem` gains a private inline helper
  `NotifyOwnerMutated(UThermalObjectComponent* Comp)`** that does the
  `GetOwner` + `GetSubsystem<USensorWorldSubsystem>` + `NotifyActorMutated`
  plumbing in one place. Avoids duplicating the three-liner at every call site.

- **`NotifyOwnerMutated` is called from three sites** — exactly the points
  where a `UThermalObjectComponent`'s sensor-relevant state changes:

  1. `UThermalWorldSubsystem::RegisterThermalObject(Component)` — at the end,
     after the new component is appended to `RegisteredComponents`.
  2. `UThermalWorldSubsystem::UnregisterThermalObject(Component)` — at the end,
     after the component is removed (the helper grabs `GetOwner()` while the
     weak pointer is still resolvable).
  3. `UThermalWorldSubsystem::ApplyThermalTagToComponent(TagString, Component)`
     — at the end of a successful parse + property write. Covers the
     idempotent-re-author case where `setup_stage.apply()` reuses an existing
     component but the tag content (e.g., temperature, source mode) changes.

- **No new sensor-side virtual.** `UThermalSensor::RescanActor(Actor)` is
  already implemented (`ThermalSensor.cpp:1416`) and already does the right
  thing: releases the prior MID binding / stencil allocation, then re-applies
  from current state. Stable stencil-ID semantics are inherited from
  `ApplyThermalOverrideToActor`'s use of `BuildUsedStencilIDs` /
  `BuildStencilUseCount` — persistent actors keep their existing ID.

- **No new generation counter, no per-capture freshness check.** Dispatch is
  push (synchronous from publisher → subscribers). The capture path is
  unchanged; sensors are already up to date by the time the next capture
  starts because `RescanActor` ran inline when the mutation happened.

- **No new manual-rescan API.** The existing M3.9 surface already covers
  manual cases:

  - C++ / Blueprint: `USensorWorldSubsystem::RescanAllSensors()`
  - Console: `rescan_world` is exposed as a Blueprint-callable; can be added
    as a console command in a one-liner if a user need surfaces.
  - JSON-RPC: `rescan_world`, `rescan_controller`, `rescan_sensor`,
    `rescan_actor` (`SensorApiHandlers.cpp:1028+`).

- **Occluders, property-only mutations, and editor-time edits stay
  out-of-scope** — same reasoning as the original draft of this ADR:
  `UThermalOccluderComponent` is looked up on-demand during ray-casts and is
  not cached on the sensor, so its lifecycle does not need to dispatch.
  Per-frame property mutations (`Temperature_C`, `SourceMode` flipping)
  flow through MIDs each frame and don't require a rescan. Editor-time
  Details-panel edits (`PostEditChangeProperty`) are a separate, deferrable
  trigger; the runtime path is the primary surface today.

## Alternatives considered

- **Build a parallel mechanism: subsystem-level `SceneGeneration` counter +
  sensor-side `LastScannedGeneration` + new `OnThermalSceneChanged()` virtual
  + per-capture freshness check.** This was the original shape of this ADR
  and is preserved here for the record. Rejected during grilling once we
  confirmed that M3.9's per-actor dispatch is the same machinery at a finer
  granularity, that `UThermalSensor::RescanActor` already exists and is
  correct, and that adding the missing trigger sources to M3.9 is the smaller
  change. Building the parallel mechanism would leave two systems answering
  the same question ("is the sensor's view of this actor fresh?") with
  different vocabularies, and a future reader would have to learn both.

- **Push via multicast delegate** (`FOnThermalSceneChanged`). Same objection
  as above plus subscription-state-lifecycle complexity. M3.9 already chose
  the synchronous-dispatch model and tested it.

- **Hook `PostEditChangeProperty` on `UThermalObjectComponent`** to cover
  editor-time edits. Deferred — current authoring path is the runtime API
  (`setup_stage` + RPCs); editor-time edits are a marginal surface. If a
  workflow shows up that depends on editor edits taking effect without a
  manual rescan, add the hook as a small follow-up.

## What's already shipped under M3.9 (no work needed here)

For the future reader trying to understand why this ADR is short: the
following are already in place and Gap D leans on all of them. None of these
need to change to fix today's bug; they are the system this ADR is hooking
into.

- `ISensorInterface::RescanActor(AActor*)` and `OnActorRemoved(AActor*)`
  virtuals (`SensorInterface.h:97,105`).
- `USensorWorldSubsystem::NotifyActorTagsMutated` (to be renamed
  `NotifyActorMutated`) — dispatches `RescanActor` synchronously to every
  subscribed sensor (`SensorWorldSubsystem.h:218`).
- `ERescanPolicy { Subsystem, Manual }` enum + `FSensorCommonSettings::RescanPolicy`
  (`SensorCoreTypes.h:99,168`) — sensors can opt out of auto-dispatch.
- Deferred-tick spawn dispatch + synchronous destroy dispatch
  (`SensorWorldSubsystem.cpp:438,883,903`).
- `USensorBase::Rescan()` whole-world walk + three-tier rescan RPCs
  (`rescan_world`, `rescan_controller`, `rescan_sensor`, `rescan_actor`).
- `UThermalSensor::RescanActor` and `OnActorRemoved` implementations with
  stable stencil-ID semantics (`ThermalSensor.cpp:1416,1439`).
- `UThermalObjectComponent::OnRegister/OnUnregister` already call
  `Register/UnregisterThermalObject` on the thermal world subsystem.

## Test contract

Same four-step regression as before. The contract holds; only the implementation
underneath changes.

1. Bring up a world with one thermal-tagged actor (the cube at 30 °C) and one
   sensor pointed at it. Capture one frame. Assert the cube projects as ~30 °C.
   Record the stencil ID assigned to the cube.
2. Destroy the cube's `UThermalObjectComponent` (`ClearAll` path). Capture one
   frame. Assert the cube renders as non-thermal background. Assert
   `UThermalSensor::OnActorRemoved` was called for that actor's binding (i.e.,
   `ReleaseActorMIDBinding` and `ReleaseActorAllocations` ran).
3. Re-author the cube's `UThermalObjectComponent` (`setup_stage` re-apply).
   Capture one frame. Assert the cube once again projects as ~30 °C, **and**
   the stencil ID is the *same* as step 1 (stable-ID promise).
4. Re-run `setup_stage.apply()` against an unchanged stage (idempotent path).
   Assert `RescanActor` fired once for the cube (via the
   `ApplyThermalTagToComponent` notify), and that no behaviour regressed.

The integration version is the existing `S00_Static --mode reattach` in
`examples/stages/S00_Static/test.py`; it currently fails with all-NaN at the
cube's projection. Post-fix it should pass with the same tolerances as
`--mode direct`.
