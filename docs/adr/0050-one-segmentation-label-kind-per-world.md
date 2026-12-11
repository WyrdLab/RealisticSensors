# 0050 — One kind of segmentation sensor per world: a start that would mix them is refused

> **Status: Accepted 2026-11-15 — the owner's "option 1" in the testbed (a segmentation sensor that would start
> beside one that needs something else in the objects' label slot is refused with one clear error), and, for a
> class the palette does not list, "just warn for now" (decision 6).** Built on branch `5.8`. The wording of the
> two kinds and of every choice below that the owner did not make is the building session's.
> 2026-11-19: **Superseded by [ADR-0052](0052-instances-by-stencil-draws.md).** The one-draw kind, its per-actor
> stencil numbers and the refusal of a start that would mix two kinds were deleted at stage 2 of the label plan
> (ADR-0052 decision 11): every segmentation sensor reads the class at rest and is lent the instance numbers inside
> its own capture, so sensors with and without instances share a world. Decision 6 (one Warning per start for a class
> the palette does not list) stays in force. This file is kept as the record of what was decided and why.

## In plain terms

Every labelled object in a scene carries ONE small number on each of its meshes, the custom stencil. Every
segmentation sensor in the world reads the same number. Some sensors need the object's CLASS there (a car is 14).
Others, the ones that make their instance picture in one draw, overwrite it with a number of their own per object
and keep a table that turns it back into a class. Put both kinds in one world and whichever started last wins: the
other reads numbers that mean something else. Nothing said so.

Now a world holds one kind at a time. The first segmentation sensor to start claims its kind for the world; a
sensor of the other kind is refused at its start, with one Error that says what to do, and does nothing. Sensors of
one kind share the claim. When the last of them shuts down, the other kind may start.

Separately, a class number that the sensor's palette has no colour for (S09 labels 50, 60-64, 100, 200, 210, 220;
the default palette lists 0-28) now gets a Warning: its colourised picture is black there. The class picture is
right; nothing about either picture changes.

## Context

- The stencil is the mesh's (`UPrimitiveComponent::CustomDepthStencilValue`), one per world. Every sensor's start
  labels the meshes with their class (`AutoLabelActorsFromTags`); a one-draw sensor then stamps a per-object
  number over it (`AddSinglePassInstance`, numbers from `AllocateUniqueStencil`, the first past its palette's
  classes) and reads it back through `UniqueStencilToClassID`. A two-draw sensor, and a sensor with instances off,
  read the stencil as the class, with no table for anybody else's numbers.
- **The incident**, measured 2026-11-15 on stage map S09 with engine runs and manual captures: a two-draw sensor
  alone wrote classes 50, 60-64, 100, 200, 210, 220; with a one-draw sensor started after it, the two-draw sensor's
  class picture became 29-41, the one-draw sensor's numbers, on the same pixels (179,177 px: 50 became 34). It did
  not recover when the one-draw sensor was detached. In the other order both class pictures were right and the
  one-draw sensor's instance picture was all zero. A sensor with instances off behaved like the two-draw one. Two
  two-draw sensors, and two one-draw sensors, were right together. A thermal sensor beside a one-draw sensor was
  unchanged, both orders and both thermal source modes.
- Teardown does not put the stencils back, so a refusal cannot be undone later: it has to come before the start
  writes anything.

## Decision

1. **Two kinds** (`ESegLabelSlotUse`, `USemanticSegmentationSensor::LabelSlotUseOf`): `ClassNumber` — instances off,
   or instances in two draws (`bEnableInstanceOutput && bUseDualPassInstance`); `ObjectNumber` — instances in one
   draw (`bEnableInstanceOutput && !bUseDualPassInstance`).
2. **The claim is the world's** (`USensorWorldSubsystem::ClaimSegLabelSlot` / `ReleaseSegLabelSlot`), beside the
   stencil remap registry, so every control mode reaches it: Manual, Group and World sensors of one world share it.
   It holds the kind and its holders (weak: a destroyed holder is dropped). A world with no subsystem (not a game
   world) has no claim and refuses nothing.
3. **Claimed first.** `InitializeSensor` claims before anything else, before the camera base writes
   `sensor_config.json` and before any label: a refused sensor ends not initialized and has changed no stencil,
   label, custom primitive data or file. One Error names the sensor, its kind in words, a holder of the other kind,
   and what to do. It is given back in `TeardownSensor`, however the sensor leaves (`ShutdownSensor`, `EndPlay`,
   a session-fixed change).
4. **The route to the caller is the one a sensor that did not initialize already has**: no new reply field. A
   session takes such a sensor in and does not capture it (`FSensorCaptureDriver::IsSessionSensor`), says so in a
   "NOT captured" Warning once per session, and its `sensor_config.json` is never written, so no `session_stats`
   claim frames. `attach_sensor`, `list_sensors` and `find_sensor` reply `is_initialized: false`; a controller's
   start line counts it as "not initialized".

   > **Addition, 2026-11-15 (the review, finding M3):** over RPC that route was silent in the usual flow: a World
   > sensor attached before a session replies `is_initialized: false` as "pending", and the refusal happens inside
   > `start_recording`, whose reply listed folder refusals only, so a caller measured a rig without its segmentation
   > sensor. `start_recording` and `get_recording_status` now carry `not_initialized_sensors` (schema 2026-11-15.2;
   > always present, `[]` when none): the sensor_ids the session took in but could not start, whatever the reason,
   > from the driver's own classification (`FSensorCaptureDriver::GetNotInitializedMembers`, the same one as
   > `CountSessionMembers`). `rs_client` carries it on `RecordingSession` / `RecordingStatus` and warns at
   > `start_recording`; a reply without it reads as none. The schema's `attach_sensor.is_initialized` text says what
   > `false` can mean. Test: `RealisticSensors.Api.StartRecording.NotInitializedSensorsListed`; rs_client
   > `tests/test_not_initialized_sensors.py`.
5. **A change of kind on a started sensor** (a write to `Config` from Blueprint, C++ or `configure_sensor`) took
   effect at the next rescan or registration, where it stamped numbers or classes over the other sensors' labels.
   It is now judged where it takes effect (`KeepClaimedLabelSlotUse`: each capture, a rescan, a registration, a
   session's start and end): when another sensor holds the sensor's kind, it is refused with one Error and the two
   switches are put back as they were claimed; when no other sensor does, the claim follows it, as the change
   worked before. No re-labelling path was built. `configure_sensor` still replies that the change applied (the
   switches are plain properties; the refusal is judged later).

   > **Amendment, 2026-11-15 (the review of `59cded38` / `507c2b2a`, findings M4, M5 and L1):** the lone-sensor
   > branch is deleted. A started sensor's kind does not change, alone in its world or not: the change is refused with
   > one Error and the last accepted pair of switches put back. "As the change worked before" was wrong: two-draw to
   > one-draw numbered from 1 after a rescan with no palette reservation (that is made only at init), so a one-draw
   > sensor started later numbered the same meshes from 29 and the pair decoded wrong classes; one-draw to two-draw has
   > no instance render target (made only at init) and stale tables (reasoned by the review, not run). Two started
   > sensors of one kind could not be switched together either: each was refused by the other. The Error now says
   > what works: shut the sensor down (or detach it), change the mode, start it again; for several sensors, all of
   > them first. `configure_sensor` refuses the change at the call, before anything is written (-32602
   > `param_invalid`, the existing route; `FindSegKindChange` applies the call's keys to a copy of the sensor's
   > `Config` to judge it); a call with a session-fixed key shuts the sensor down and starts it again, so its kind is
   > judged at that start. A change within one kind (two draws to instances off and back) stands, as before. The
   > instance map and `sensor_config.json` state the mode as started (`StartedUseDualPassInstance`), so a write
   > between a change and the guard does not state the change. Tests: `RealisticSensors.Segmentation.LabelSlot.KindFixed.*`;
   > `RealisticSensors.Segmentation.CaptureTimeSettings.InstanceConfig` changed its expectation (it switched a lone
   > single-pass sensor's kind and expected each change to take effect).
6. **The palette warning**: a sensor with a palette that labels a mesh with a class its palette does not list logs
   one Warning per class number per start, naming the sensor, the class, one actor that carries it and the palette,
   and saying the colourised output paints it black while the class output is unaffected. Both labelling routes
   (the scan at start and the per-actor rescan) and numeric tags; class 0 never warns; a sensor not started does
   not warn. No picture changes.

## Not covered (the first two are a `FIXME` at their code line)

- Two one-draw sensors agree on an object's number only while both numbered the same objects in the same order with
  the same palette. A probe under `-nullrhi` (2026-11-15): objects A, B, C numbered 29, 30, 31 by a first sensor; B
  destroyed and D spawned (32); a second sensor that started then numbered A 29, C 30, D 31, and the first sensor's
  table read C as the raw class 30 and D as C's class and instance (`AllocateUniqueStencil`).
- A sensor that is not started (a refused one, or one outside a session) still writes class labels when it is
  rescanned, over a started one-draw sensor's numbers, depending on the order of the rescan (`Rescan`).

  > **Addition, 2026-11-15 (the review of `59cded38` / `507c2b2a`, finding H1, with M1 and M2):** now covered. A
  > segmentation sensor that is not started changes no mesh (stencil, custom depth switch, custom primitive data,
  > label) and writes no file, at every entry: `Rescan`, the per-actor `RescanActor` the world subsystem dispatches,
  > `AutoLabelActorsFromTags`, `RegisterInstanceActor`, `AssignInstanceIDs`, and `ShutdownSensor` (it gives a claim
  > back, if it held one, and writes neither `instance_map.json` nor `sensor_config.json`). The rule is stated once,
  > at `USemanticSegmentationSensor::MayChangeMeshes`. Kept callable before a start: the CLASS labelling of a rescan
  > and of `AutoLabelActorsFromTags`, only while no sensor of the world holds the label slot (any kind:
  > `USensorWorldSubsystem::HasSegLabelSlotHolder`), so a host can still label a scene before any session; it numbers
  > no instance and writes no file. Stricter than "no holder of the other kind", because a not-started sensor's labels
  > are classes, which overwrite a one-draw holder's numbers as well. Tests:
  > `RealisticSensors.Segmentation.LabelSlot.NotStarted.*`.
- The two kinds working together, and putting the stencils back when a sensor leaves: not built (owner: refuse).
- Thermal is not part of the claim (it measured unchanged beside a one-draw sensor).

## Amendment, 2026-11-15: the review's fixes, what would make it wrong, verification

One independent review of `59cded38` and `507c2b2a` (read-only, 2026-11-15) accepted the change with fixes. They
are in the dated additions above (decisions 4 and 5, "Not covered") and here:

- **A sensor that is not started changes no mesh and writes no file** (findings H1, M1, M2): the rule at
  `USemanticSegmentationSensor::MayChangeMeshes`, at every entry, the session hooks called by hand included; kept
  before a start, only the class labelling of a rescan or `AutoLabelActorsFromTags` while no sensor of the world
  holds the slot.
- **A started sensor's kind does not change, alone or not** (M4, M5, L1): decision 5's amendment.
- **A session names the sensors it could not start** (M3, L3): `not_initialized_sensors` in the `start_recording`
  and `get_recording_status` replies (schema 2026-11-15.2), decision 4's addition. A session sensor that did not
  initialize gives back the folder and sink-address claims made for it (L5).
- **The palette Warning** does not fire for an actor tag on an actor with no mesh, which labels nothing (L4).
- **A limit, documented, not refused:** one-draw sensors that share a world must start together, on the same set
  of labelled objects, with palettes that agree (the `FIXME` at `AllocateUniqueStencil`). F2 leaves no live change
  of kind to add to that list.

### What would make it wrong

- A content path that writes a mesh's custom stencil without going through a segmentation sensor's start (a host's
  own stencils, a thermal sensor's remap, `UThermalSensor` allocating unique stencils) is not judged by the claim.
  The claim prevents two segmentation KINDS overwriting each other; it says nothing about other writers.
- Thermal is outside the claim because it measured unchanged beside a one-draw sensor. That measurement is a weak
  instrument on stage map S09: thermal in stencil mode gives one temperature to every labelled pixel there, so
  "unchanged" would also hold for a thermal picture that read the wrong class on every labelled pixel. A scene where
  labelled classes have different thermal settings would test it; none was run.
- The two kinds are read off the two switches (`LabelSlotUseOf`). A third way to put numbers in the stencil (a new
  instance method) would need its own kind.
- A world with no `USensorWorldSubsystem` (not a game world) holds no claim and refuses nothing.

### Verification

- Run under `-nullrhi`: the C++ tests `RealisticSensors.Segmentation.LabelSlot.*`, `.UnlistedClass.*`,
  `.CaptureTimeSettings.InstanceConfig` and `RealisticSensors.Api.StartRecording.NotInitializedSensorsListed`, each
  behaviour test seen red on the code before its fix; `rs_client` `tests/test_not_initialized_sensors.py`; the
  testbed's fast lane on the final tree. No GPU run is part of these commits.
- Run by the testbed's session on a GPU, 2026-11-15: both goldens unchanged; a mixed start refused on stage map S09
  in both orders; recordings of one kind byte-identical to the build before the change. The fixes in this amendment
  have had no GPU run.

## Amendment, 2026-11-16: LiDAR reads the same slot and is not covered

Added by testbed perf 4 step 7 (its documents). Nothing above this section changes.

- **Measured** on RS `138fa24b`, stage map S09, by the testbed's capture recipe (45 frames): a LiDAR sensor beside a
  one-draw segmentation sensor (instances on, `bUseDualPassInstance` false) writes that sensor's per-object number
  as the point's `class_id`: 34 (the one-draw sensor's number for the lawn) where the class is 50, on 29,900 points
  over the 45 frames. Beside a two-draw sensor they carry 50; in the frame compared row by row, only the `class_id`
  column differed, and the points were equal.
- **Cause**, read in the code: `ULiDARSensor::GetPointClassID` (`Private/LiDARSensors/LiDARSensor.cpp`) returns the
  hit component's raw `CustomDepthStencilValue`, which a one-draw segmentation sensor overwrites with its own number.
  It is now a `FIXME:` at that function.
- **Not covered:** the refusal of this ADR is between segmentation sensors only, so the plugin allows that world and
  says nothing. Not run: LiDAR's labelled file (`raw_labeled`, which differs too and was not decoded), and a LiDAR
  started before the one-draw sensor.
- **The owner's decision, 2026-11-16, in their words:** "For the lidar, we will wait for the central label system".
  No stopgap (no warning, no refusal) is added. The fix is the planned label system: one writer of mesh label values
  per world, sensors only read.
- **Thermal, on the same recipe:** every thermal file was byte-equal with and without the one-draw sensor in the
  world. That is the weak test "What would make it wrong" names above: on S09 thermal gives one temperature to every
  labelled pixel, so it would not show a wrong class.

## Amendment, 2026-11-17: the claim is the world's list of label readers (ADR-0051)

The kind rule, the refusal and its wording are unchanged. The claim is now held in the world's list of label readers
(`USensorWorldSubsystem::AddLabelReader` / `RemoveLabelReader`, ADR-0051), which also holds LiDAR and stencil-mode
thermal readers (they claim no kind); `ClaimSegLabelSlot`, `ReleaseSegLabelSlot`, `HasSegLabelSlotHolder` and
`USemanticSegmentationSensor::MayChangeMeshes` are gone. The world, not a sensor, writes the class labels, and when
the last reader leaves it puts each mesh's own stencil back, so "Teardown does not put the stencils back" no longer
holds. A sensor that is not started labels nothing, with or without a holder. Test:
`RealisticSensors.Segmentation.LabelSlot.StaleHolderDropped` now asks the reader list.
