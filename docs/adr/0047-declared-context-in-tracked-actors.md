# 0047 — Declared scene values ("context") in every TrackedActors frame

> **Status: Accepted 2026-11-09 — the owner, in the testbed** ("go with your recommendations": the name `context`,
> strings only, decisions A–C as recommended). **Built 2026-11-10** in RS `413141a7` and `20b10317` (the store and
> the write), `d4616a65` and `ed2a6dbb` (the render route), `5bf0e1b2` and `5e99389d` (the control API); the render
> route's boundary measured in a testbed stage run, 2026-11-10 (decision 7). The 2026-11-09 text below stands as
> accepted; what the build added is marked "Amended 2026-11-10".

## In plain terms

A capture should be able to carry values the images do not show, set by whoever runs it: which trial or segment a
frame belongs to, a warm-up stretch, a marker for "do not train on these frames". RS stays generic: a key such as
`trial` is the consumer's choice, never the plugin's.

Whoever runs the capture **declares** a value, and it holds until it is changed or removed. Every `TrackedActors`
frame then writes what was held when that frame was built, under `properties.rs.context`:

```json
"properties": {
  "rs": {"context": {"phase": "warmup", "trial": "t07"}},
  "BP_MyTracker": {"...": "..."}
}
```

There are three ways to declare a value: on a render_api sequence's timeline, live over the control API
(`set_context`), and from a Blueprint. All three fill one store.

## Context

- **The Property Tracker** (`APropertyTrackerActor`, `Public/Control/PropertyTrackerActor.h`) already writes
  per-frame values under `properties.<tracker name>`. A project subclasses it and places it in the level. At each
  `TrackedActors` build the subsystem clears the tracker's values, calls `GatherTrackedValues()`, and writes what it
  set (`ExportActorMetadata`, `Private/Control/SensorWorldTrackedActors.cpp`). A tracker that set nothing is left
  out of that frame, and `properties` is left out when no tracker set anything.
- **A tracker computes; it cannot hold.** Its values are recomputed by project Blueprint code at every build.
  Nothing outside the level can declare a value, and render_api's sequence `events` call functions that take no
  arguments.
- **When a frame is built:** a world recording builds `TrackedActors` in `BeforeSensorsCapture` at tick start, on
  the game thread, and serializes it at once. RPC handlers run on the game thread too, so a declaration and a build
  never race. Controller (Group) recordings write no `TrackedActors`.
- **`FJsonObject` keys ignore case** (ADR-0044 decision 6): an entry written as `RS` replaces one written as `rs`.
  Python readers do not ignore case.
- **UE 5.8's string channel** returns its first key's value for any time before that key
  (`MovieSceneStringChannel.cpp`), so a value first keyed at 33.7 s would read as declared from time 0.

## Decisions

1. **Values get in through a held store, not a tracker.** `USensorWorldSubsystem` holds one flat map of declared
   values. A value stays until it is changed or removed. Computed values (trackers) and declared values (this store)
   are two ways to fill one output block.
2. **They are written inside `properties`, under one reserved entry `rs`, as `properties.rs.context`.** One block
   holds every per-frame scene value, grouped by who wrote it. Later plugin entries go under `rs` and need no new key.
   **A tracker whose written name is `rs`, ignoring case, is refused** with one Error, where trackers are committed
   to the name ledger, so the refused name is never recorded as written. A tracker can get that name easily
   (`RS_Name:rs` is a safe name).
3. **Written on every frame, never left out, keys sorted.** `properties` and `properties.rs.context` are on every
   `TrackedActors` frame, `{}` when nothing is declared. `rs.context`'s keys are written in sorted order, so the
   bytes do not depend on the order values were declared. A reader can tell four cases apart:
   ```
   old capture, no trackers:   {"frame": 12, "actors": [...]}
   old capture, trackers:      {..., "properties": {"BP_MyTracker": {...}}}
   new, nothing declared:      {..., "properties": {"rs": {"context": {}}}}
   new, declared:              {..., "properties": {"rs": {"context": {"trial": "t07"}}}}
   ```
   **The reading rule for the whole `properties` block: read each frame as written; nothing carries forward.**
   Writing only when a value changes is ruled out: readers would have to carry values forward, and moving to it later
   would break them. The cost, measured on the testbed: +79 bytes per frame for one short key, about +34 MB over
   4 hours at 30 fps. This changes every `TrackedActors` file, so the testbed's goldens are re-recorded when it is
   built.
4. **Values are strings in a flat map.** One type for every route; a number kept as text keeps its spelling. Nested
   values are refused. Numbers and bools can be allowed later; taking them away later could not be done cleanly.
5. **The values belong to the world.** They live and die with the world's subsystem (game and PIE worlds). A value
   declared before `start_recording` is in frame 0, values survive a stop and a start in the same world, and
   `open_map` clears them. A Blueprint call from an editor world finds no subsystem.
6. **The name is `context`.** "label" is segmentation's word in RS and rsforge; "metadata" already names every
   sensor's `metadata/` folder and `sensor_config.json`.
7. **The boundary:** a frame carries the values held when its `TrackedActors` record is built (tick start, for a
   world recording). A value declared before that build is in the frame; one declared after is in the next. A C++
   test pins this. The render route's real offset is measured against `capture_end_ns` (ADR-0034), not a frame
   number: render_api times are world time, a frame number counts captures from whenever recording started, and
   time dilation changes the time per frame.

   **Amended 2026-11-10 — measured.** A testbed stage run (30 fps, no time dilation, an EveryFrame world recording,
   three renders with identical output) declared changes on the render_api timeline at sequence times 1.03 s,
   2.51 s and 3.27 s. They landed on frames 28, 73 and 96. A camera keyed linearly in the same sequence gives each
   frame's sequence time: frame 27 is at 1.000 s and frame 28 at 1.033 s; 72 at 2.500 and 73 at 2.533; 95 at 3.267
   and 96 at 3.300. So **a change is in every frame whose sequence time has reached its declared time: the same
   frames in which every other track (here the camera's keys) has reached that time.** The context track is in step
   with the sequence's other tracks, not a frame early or late.

   A render_api `time` is sequence time, not world time as the text above says, and `capture_end_ns` is world
   time. `capture_end_ns` minus the sequence time was 0.116667 s on every frame while the sequence played (frame 0
   was at world time 0.2167 s): the world clock runs ahead of sequence time 0, for every track alike. A reader that
   turns a declared time into a `capture_end_ns` adds that offset. It is measured only at 30 fps, without time
   dilation, on one machine.

   The control API route was checked frame by frame on a Manual recording: a value set before a frame's
   `TrackedActors` build is in that frame, and values survive a stop and a start.
8. **No silent loss.** Values declared while no `TrackedActors` is written (`bExportActorMetadata` off, or a
   controller-only recording) get one Warning per session saying so.

### Ownership, case and empty values

- **A. One owner per key; the first claimant keeps it.** A key is held either by the store (RPC or Blueprint) or by
  one `ARsContextKey` actor (the render route, below), never both. A later claimant is refused with an Error: a
  second actor for the same key, an actor whose key the store already holds, an RPC or Blueprint set or remove on a
  key an actor holds. `clear` removes only the store's keys. `get_context` returns every key with its owner (`store`,
  or the actor's name).
- **B. Keys that differ only in case are refused.** `trial` and `Trial` would be one key in the store and in the JSON
  object, but two keys to a Python reader, and the written spelling could change between frames. Declaring a key
  equal, ignoring case, to a held key with another spelling is refused.
- **C. An empty value means "not set" on every route.** `""` removes the key on the render, RPC and Blueprint routes
  (a string track cannot hold a null); the RPC also takes `null` as the same thing. No frame ever shows a key whose
  value is `""`.

### Keys and values

A key is 1–64 characters of `[A-Za-z0-9_-]`; `.` is refused because it would read as nesting. A value is a string of
1–1024 characters. A bad key or value is refused with the reason: an RPC error, a Blueprint Error log line, or a
render_api validation error before the render starts. The rules exist in two copies, the C++ and render_api's
`validate_json.py`, and a test holds them equal.

### The three routes

- **render_api, on the sequence timeline.** A top-level config key `context`, a list of `{"time": <s>, "values":
  {...}}`. render_api spawns one `ARsContextKey` per key as a **sequence spawnable** and keys its `Value` on a string
  track (string tracks step). Three rules:
  - every key actor gets a `""` key at time 0, because of the string channel's first-key behaviour above;
  - key actors carry no tags (no `RS_Track`, no `RS_Name`), so they never appear in `actors[]` or the name audits;
  - no persistent or possessable fallback: a persistent spawn stays in the editor level and a later render would
    reuse its keys. If a spawnable does not exist at the first recorded frame, the build stops and says so.

  The actor registers with the subsystem in `BeginPlay` (where its key is checked: a bad key is one Error and the
  actor is not registered) and leaves in `EndPlay`. The subsystem reads each registered actor's `Value` at every
  build, so the value follows the sequence exactly, dilation included. A bad `Value` at build time is logged once per
  actor and not written.
- **The control API, live.** `set_context` `{"values": {...}, "clear": false}` merges: `null` or `""` removes a key,
  and `clear: true` first empties the store's keys. The reply and `get_context` return the whole map with owners. The
  schema says `values` is an object with any properties: the checker has no `pattern`, `maxLength` or
  `propertyNames` (ADR-0044 decision 4), so the handler checks keys, lengths and string-or-null itself, which
  ADR-0044 decision 1 allows for what the schema cannot say. rs_client: `set_context(values, clear=False)` and
  `get_context()`.
- **Blueprint.** `BlueprintCallable` on `USensorWorldSubsystem`: `SetContextValue(Key, Value)`,
  `RemoveContextValue(Key)`, `ClearContext()`, `GetContext()`.

### What the build established (amended 2026-11-10)

- **Two spellings of one key in ONE `set_context` call arrive as one key.** The control API's JSON reader
  (`FJsonObject`) matches keys ignoring case, so `{"trial": "a", "Trial": "b"}` reaches the server as one key (the
  last spelling, with the last value); the server cannot see the twin to refuse it (decision B). rs_client refuses
  such a call with a `ValueError` before sending it.
- **A value holding a NUL character or a lone UTF-16 surrogate is refused on every route** (a key cannot hold one:
  the key rule allows only `[A-Za-z0-9_-]`). UE 5.8's JSON reader keeps a `\u0000` escape as a NUL inside the string
  and a lone `\ud800` as a lone unit, so the control API would hand them in, and the editor cannot carry them on a
  string track. The C++ value rule and render_api's `validate_json.py` refuse both.
- **On the render route, frames recorded after playback ends carry `{}`.** The key actors are sequence spawnables,
  and the sequence destroys them when playback ends (measured: the last two frames of the run). Frames recorded
  before the sequence first plays should carry `{}` for the same reason; not measured: in the measured run the
  sequence was already playing at frame 0.
- **`get_context` lists a key an actor holds even when the actor has nothing to write.** Its value is then `""`
  (the actor's `Value` is `""` or breaks the value rule). No frame writes such a key (decision C).

## Consequences

- Every new `TrackedActors` frame carries `properties`; old captures do not. A reader treats a frame with no
  `properties.rs` as "no context declared" (it predates this), never as an error.
- rsforge gains a reader for the block and for the stretches a value holds, keyed by `capture_end_ns`.
- Consumers are told in the RS merge notes when this reaches `5.8`.

## Not in this decision

- Writing only on change, or an end-of-recording summary file: a reader derives the stretches.
- Context on controller (Group) recordings: they write no `TrackedActors`.
- Showing context in rsviewer, or writing it into HDF5 exports.
- What the Property Tracker computes, or how a project uses it.
- A `set_context` reply that names the frame a change first lands in.

## What would make it wrong

- A consumer that needs typed values (numbers compared as numbers) would push decision 4 toward typed values; the
  change is additive.
- A consumer that needs context on a controller-only recording needs a place to write it; today there is none.
- If the measured render-route offset (decision 7) varies run to run rather than being a fixed number of frames, the
  timeline route cannot mark an exact frame, and the docs must say so.
- *Amended 2026-11-10.* The measurement (decision 7) found no offset between the context track and the sequence's
  other tracks, and the same 0.116667 s between `capture_end_ns` and sequence time, in three runs. It would be wrong
  at another frame rate, with time dilation, on another machine, or for a recording started another way, if any of
  these moves the world clock against sequence time 0 or the `TrackedActors` build against the sequence's
  evaluation. None of these is measured; a reader that needs exact frames there measures first.
- If `TrackedActors` stops being built on the game thread, a declaration and a build could race, and decision 7's
  boundary would need a lock or a queue.
