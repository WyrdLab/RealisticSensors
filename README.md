# RealisticSensors

An Unreal Engine 5 plugin for generating synchronized, timestamped multi-modal sensor data for machine learning and robotics applications.

| ![Demo](./ExternalAssets/docs/images/data_fusion_turducken.png) |
|:---:|
| *Enabling data fusion via synchronized multi-modal output* |


## Status: no releases yet

There are no releases. A consumer pins a commit (a submodule pin, or a checked-out commit id) and moves the pin on
purpose: anything can change from one commit to the next, names, layouts and file formats included.

## Clone

```bash
git clone https://github.com/WyrdLab/RealisticSensors.git
```

In a host project it sits at `Plugins/RealisticSensors/`, usually as a submodule pinned to a commit.

## Requirements

- Unreal Engine 5.9, and no other: nothing here is kept for an older engine. The `5.8` branch is for Unreal 5.8.

## Known limits

**Worlds packed by FastGeo (Epic's experimental FastGeoStreaming plugin).** While the game runs, FastGeo turns a
partitioned world's fixed meshes into a packed form that has no mesh components. The sensors find objects through
their components, so they cannot name, label or reach packed objects:

- Segmentation leaves their pixels unlabelled, with no class and no instance.
- Thermal in material mode draws packed objects through their material's thermal switch, by their material's kind:
  with the values that kind shares, never at a temperature of their own or a held one. With no sun, three views of a
  large packed city matched the same city unpacked within 0.05 C in 99.8 to 99.97 % of the solid pixels where both
  runs saw the same surface (the traffic stood elsewhere).
  With the sun 60 degrees up the two agreed within 0.5 C in 99.5 % of those pixels, the packed city 0.1 C cooler
  at the median; with the sun 13 degrees up, within 0.05 C in 99.9 %. That holds for temperatures that have
  settled under that sun. A kind's shared level is solved for a flat sheet facing up, and the sun pattern drawn on
  it takes that same share back. If the hour is changed while the thermal clock stands still and nothing is solved
  again, or the kind's level is pinned, the level holds another share: a road or a roof still reads right, a wall
  or a rounded object reads too cold until the level has settled (an unpacked object of that kind does not: it has a
  level of its own).
  A packed object whose material has no thermal switch is drawn in its own look, which reads as a temperature and is
  none, and nothing at run time can tell: in that city one such wall read 1 C among walls at 20 C. The check is in the
  editor: the scene tool's dry run (`Content/Python/thermal_scene_prepare.py`) lists every material a map draws with no
  switch, under `unswitched` in its `scene_result.json`; an empty list there means none. With untagged objects hidden
  (`UntaggedFallback = Hide`) packed objects are not drawn.
- Thermal in stencil mode gives their pixels no temperature (NaN): 97 % of the solid pixels of a street view there.
- The left-out report does not list packed objects, and a packed object cannot be named in a call.

Colour and depth draw packed objects as the engine does. Each camera sensor logs one Warning at its start when its
world holds packed objects, saying what its kind does with them, and the recording carries on. The way round is to
launch the world unpacked, with `-DPCVars=FastGeo.EnableTransformer=0`: the sensors then see every object.

## Features

- **Multiple Sensor Types** — RGB cameras, depth, semantic segmentation, DVS (event cameras), optical flow, IMU, LiDAR, thermal, and cubemap capture
- **Synchronized Capture** — Frame-accurate data across all sensors with nanosecond timestamps
- **Actor Tracking** — Export transform and velocity data for tagged actors
- **Flexible Control** — Per-sensor, per-actor, or global recording modes
- **Async Export** — Non-blocking file I/O with backpressure control
- **Level Sequence Integration** — Deterministic data generation from scripted sequences

## Helper Workflows:

Sequencer-based render API:
- [Automatic Render Configuration](./ExternalAssets/render_api/README.md)

| ![Demo](./ExternalAssets/docs/images/example_overview.png) |
|:---:|
| *Example of "run all analysis" then processed with the grid video compositor* |

Sensor data analysis & fusion — moved to the standalone **RealisticSensorsForge** repo: per-sensor analysis lanes, run-all, the grid-video compositor, cross-sensor fusion, splat/3DGS export, and HDF5/timestamp tools (`rsforge` CLI). It consumes captures from this plugin via the fixed capture-input contract.


## Sensor Types

| Sensor | Output | Description |
|--------|--------|-------------|
| `UCameraSensorBase` | RGB images | Base class for camera sensors |
| `USceneCaptureCubeSensor` | Cubemap faces | 6-face panoramic capture |
| `UDepthSensor` | Depth maps | Linear depth in Unreal units |
| `USemanticSegmentationSensor` | Class masks | Per-pixel semantic labels |
| `UDVSSensor` | Event streams | Dynamic Vision Sensor (event camera) |
| `UOpticalFlowSensor` | Flow vectors | Per-pixel scene velocity |
| `UIMUSensor` | Motion data | Inertial Measurement Unit |
| `ULiDARSensor` | Point clouds | Configurable laser scanner |
| `UThermalSensor` | Temperature maps | Per-pixel apparent temperature in °C; `raw/` is clean, detector noise goes to `debug_measured_temp` only ([README_Thermal](ExternalAssets/docs/README_Thermal.md#clean-and-measured-channels)). Material mode draws through the scene's own materials once the project is prepared with the scene tool ([README_Thermal](ExternalAssets/docs/README_Thermal.md#prepare-a-project-once)) |

**A black RGB or depth-colour picture with `bUsingLumen` off.** The switch is misnamed: off does not turn
Lumen off (the project's lighting method stays), it makes the camera keep no view state between frames, which
is what makes its pictures repeat byte for byte. The engine's auto exposure adapts from that state, so with
the switch off the finished picture (`SCS_FinalColorLDR`, the default) is never adapted, and on a map that
relies on auto exposure it can come out black, with no message beyond one Log line at the sensor's start.
Measured on a sunlit outdoor map, mean brightness of 255 (before ADR-0056, whose pictures are brighter): switch off 1; switch on 89; switch off with the
exposure fixed on the sensor (`PostProcessSettings`: `AutoExposureMethod` Manual and an `AutoExposureBias`
chosen for the map) 28 to 111 over the values tried. So on such a map either leave the switch on (and discard
the three captures after a camera move, the known defect its tooltip names) or fix the exposure on the sensor.
A map whose own post-process volume fixes the exposure is not affected.

## Quick Start

### 1. Add Sensors to an Actor

```cpp
// In your Actor's constructor or Blueprint
UDepthSensor* DepthSensor = CreateDefaultSubobject<UDepthSensor>(TEXT("DepthSensor"));
DepthSensor->SetupAttachment(RootComponent);
```

Or add components directly in the Blueprint editor.

### 2. Start Recording

```cpp
// Get the world subsystem
USensorWorldSubsystem* Subsystem = GetWorld()->GetSubsystem<USensorWorldSubsystem>();

// Start recording at 30 FPS
Subsystem->StartRecording(ERSRecordingMode::FixedTimestep, 0.033f, "MySession");

// ... run simulation ...

Subsystem->StopRecording();
```

**One folder, one recording.** A recording writes into `<OutputPath>/<SessionName>/` and numbers its frames
from 0. A start into a session folder that already holds frame files (an earlier recording's) is refused with
one Error, unless it asks for a fresh start: `StartRecording`'s `bFresh` argument (RPC
`start_recording(fresh=true)`) deletes the old recording first, and deletes only a folder that carries the
plugin's `.rs_session` marker and holds no link. Otherwise use another session name, or none: an empty name
gives a new folder named by the time. The plugin never picks another folder. The placed
`BP_SensorWorldSubsystem` asks for a fresh start, so a map's own recording (session `SensorSystem` by default)
replaces its folder at every launch, with anything a tool wrote inside it
([ADR-0054](docs/adr/0054-one-folder-one-recording-and-who-left.md)).

**Landscape grass.** A landscape material's *Landscape Grass Output* spawns grass near the game
viewport and discards it by distance and wall-clock time, so by default what a capture shows
depends on where the viewport was a few frames earlier. Pass
`ERSLandscapeGrassMode::Deterministic` as `StartRecording`'s `LandscapeGrass` argument (RPC:
`start_recording(landscape_grass="deterministic")`) and RS builds the grass around the session's
sensors before every capture instead: the ground cover is then a function of the sensor poses.
World recording sessions only — for controller (Group) captures, and anywhere ground cover must
be reproducible without this, use placed instanced foliage or static-mesh actors
([ADR-0036](docs/adr/0036-capture-deterministic-landscape-grass.md)).

**Where a frame's work runs.** Every sensor but the IMU computes its frames (tonemap, class ids,
temperatures, colorize, the event image, the LiDAR's point files) on a pool of threads the plugin
owns, the frame worker, and hands the finished frame to the sinks on the game thread at the sensor's
NEXT capture: its files, live view and ROS messages come one capture later than the frame's readback
(for the LiDAR, than its scan), in frame order, with the stamps and the settings of its capture
([ADR-0049](docs/adr/0049-one-sensor-pipeline.md)). A synchronous capture and `StopRecording` write
everything before they return. So after ONE asynchronous capture made by hand the frame's files are
not there yet: they go out at the next capture, at a session's start or end, or at the sensor's
shutdown. Ask for a synchronous capture (`FSensorTimingInfo::bSynchronous`) to have them at once. A
frame's per-pixel loops run on a second pool the plugin owns, the loop pool, and on the frame's own
thread: never on the engine's task workers, which the render thread also needs. The pools' sizes are
the console variables `rs.FrameWorker.Threads` (frames computed at once) and `rs.PixelLoop.Threads`
(loop threads), each read once, when the first frame creates the pools (so set them at startup, in
an ini or on the command line). 0 = automatic, from the logical core count: below 16 logical cores 1
frame thread and 2 loop threads, 16 to 127 cores 2 and 4, 128 and more 4 and 8 (ADR-0049 decision 5,
amended 2026-11-15). Measured on one machine with 128 logical cores; the smaller tiers only by
limiting the cores the engine sees, so without the contention of a real smaller machine.
A frame's big arrays (its landed picture, its images, the temporaries of its computing) are reused
by later frames instead of newly allocated each time: the plugin keeps them in a small store,
`RS::RecycledArrays`, at most 256 MiB of idle arrays (16 of one type and size, none under
256 KiB), emptied when the world ends and at shutdown (ADR-0049, amended 2026-11-16). Output is the
same either way. The diagnostic switch `rs.Debug.PoisonRecycledArrays 1` (off by default, not in
Shipping builds; at launch `-ini:Engine:[ConsoleVariables]:rs.Debug.PoisonRecycledArrays=1`) fills
every kept array with a fixed byte, so code that read an element it did not write would change the
output; the log line "RecycledArrays: a take was served by a poisoned array" shows a run was
poisoned and reused.
Still on the game thread: the LiDAR's rays (cast inside the capture), the DVS's event generators and the
IMU.

**Falling behind: wait or drop.** A sensor whose own work is slower than the capture rate fills
its queues. One setting per recording session says what then happens: the backlog policy,
`ESensorBacklogPolicy` (`StartRecording`'s `BacklogPolicy` argument; RPC `start_recording(backlog_policy=...)`;
a `USensorController`'s `BacklogPolicy` property, read at `StartCapturing`).
- `Wait` (`"wait"`, the default): the capture waits for room. Capture slows; nothing is lost.
- `Drop` (`"drop"`): capture keeps its rate. Where a frame would wait, the WHOLE frame is
  dropped before it is computed: nothing of it is written (no image, no metadata), and its
  frame number is not reused, so the numbers have a gap. The session asked for this, so it is
  not the "LOST DATA" line: each sensor logs one Warning at the session end, and
  `rs_client`'s `stop_recording` does not raise on it (it still raises on skipped files).

It governs the frame worker stage (every sensor but the IMU) and the DVS's own queues (its
source RGB in flight, the GPU generator's readbacks, the CPU generator's queue). A dropped DVS
frame never reaches the generator, so the next frame's event window starts at the last frame it
took and covers the dropped frame's time ([README_DVS](ExternalAssets/docs/README_DVS.md)). A dropped
LiDAR frame is dropped after its rays, so the frames that are written equal those of a session
without a drop; the drop saves only the building and writing of its files.
Under either value the GPU readback queues still drop a whole frame when full
([ADR-0035](docs/adr/0035-per-frame-readback-rendezvous.md)) and the file export queue still
waits ([ADR-0041](docs/adr/0041-exports-wait-and-skips-are-counted.md)). A synchronous capture (a
Manual session's `capture`, `bSynchronousCapture`) never drops: it is delivered inside the
call. Outside a session a sensor waits. The setting is fixed for the session; a change applies
to the next one. Every `sensor_config.json` states it as `"backlog_policy": "wait"` or `"drop"`,
whatever the sensor type; a config without the key is from before 2026-11-14 and ran as `wait`.

*What `session_stats` counts.* Every sensor but the IMU writes `frame_worker_waits` and
`frame_worker_wait_ms` (the times its capture waited for the worker, and their wall time) and
`frames_dropped_by_policy`; a DVS also `generator_waits` / `generator_wait_ms` and
`source_rgb_waits` / `source_rgb_wait_ms`. All are written always, 0 when nothing happened.
The waits and their times depend on the machine's load, not on the scene: two runs of one
recording differ in them. The `stop_recording` and `get_recording_status` replies carry the
session's total, `frames_dropped_by_policy`, beside `exports_skipped`.

**Off-screen runs: skip the main view.** The game viewport renders the world every frame even
when nobody watches it (`-RenderOffScreen` included), at the cost of one more scene render on
the render thread (~12 ms a frame on an outdoor test map). Set the console variable
`rs.MainViewport.Render 0` and the viewport stops rendering the world (the engine's own
`bDisableWorldRendering`, set on the engine's game viewport): the game window or PIE view shows
nothing new from then on. RS's own sensors capture explicitly and still run. Measured by mean
frame time: a 640x480 RGB + segmentation + DVS rig ran at 22 fps with the main view and 31 fps
without. Set it at startup (`-ini:Engine:[ConsoleVariables]:rs.MainViewport.Render=0`, or
`[ConsoleVariables]` in an engine ini) or from the console; 1, the default, renders as before, so
leave it at 1 for a live or debug view. RS only ever turns off a viewport that was rendering, and
turns back on only the one it turned off.

The engine flag skips more than the main view's render:
- the world's *deferred* scene captures stop: a `SceneCapture2D` or `SceneCaptureCube` component
  with Capture Every Frame or capture on movement is updated from the main view's render, so a
  host's own render-target captures freeze (in a Tempo host, for example, its cameras and
  brightness meter). RS's sensors are not deferred captures and are unaffected;
- level streaming loads as if the game were not playing yet: the engine counts a world as playing
  only while its game viewport renders, so its in-match limits on level load requests are lifted.

*What `sensor_config.json` records.* A config records `"main_viewport_rendered": false` when the
sensor's own world's game viewport skipped the world render, whoever set the flag (this switch,
a Blueprint's `SetEnableWorldRendering`, a loading screen), and `true` while the main view
renders (written always since 2026-11-14; a config without the field is older, and its main view
rendered). In a recording session every config, the session-end ones included, records the
state when the session's first config was written, so **set the switch before a recording
starts**: a change during a recording logs a Warning and reaches none of that session's configs.
The switch sets only the engine's game viewport (with several PIE clients, the last one's).

*Caveat: the cube sensor's images change.* With the main view off, every other sensor measured
wrote the same bytes as with it on: RGB, depth, optical flow and DVS (with Lumen off: Lumen
renders do not repeat byte for byte even with the main view on), thermal, segmentation, LiDAR,
and the tracked actors. The cube sensor did not: on a moving outdoor test (S09) 17-54% of the pixels of
each face differ from the main-view-on images, from frame 1 on (frame 0 is identical); most
differ by one level, the rest are pixels black in one run and lit in the other, both ways. Each
mode is repeatable on its own. Measured cause: the faces render into the engine's shared scene
textures, whose size follows the largest view rendered in recent frames, the main view's included.
Anti-aliasing and the tonemapper's 8-bit dither account for most of the difference: with both
off, 171 of 270 face images still differed, by at most one level. With the size pinned
(`r.SceneRenderTargetResizeMethodForceOverride 1`, `r.SceneRenderTargetResizeMethod 1`) the cube
writes the same bytes with the switch on or off, but different bytes from today's default, so RS
does not set it. Why the planar sensors are spared is not measured. Do not compare cube captures
across the two settings; RS logs a Warning once when a cube sensor captures while its world's
main view is skipped.

### 3. Output Structure

```
Saved/RealisticSensors/MySession/
├── ActorName/
│   └── SensorName/
│       ├── rgb/000000.png
│       ├── depth/000000.exr
│       ├── thermal/000000.exr
│       └── metadata/000000.json
└── TrackedActors/
    └── 000000.json
```

## Actor Tracking

Track any actor's transform and velocity by adding tags:

| Tag | Effect |
|-----|--------|
| `RS_Track` | Enable tracking (exports transform, bounds, velocity, etc.) |
| `RS_Name:<id>` | Custom identifier for export |

**Example:** Tag an actor with `RS_Track` to export:

```json
{
  "name": "MyVehicle",
  "class": "WheeledVehiclePawn",
  "transform": {
    "position": [100.0, 200.0, 50.0],
    "rotation_pyr": [0.0, 45.0, 0.0],
    "scale": [1.0, 1.0, 1.0]
  },
  "bounding_box": { "origin": [100.0, 200.0, 50.0], "extent": [50.0, 50.0, 50.0] },
  "bounding_box_local": { "center": [0.0, 0.0, 0.0], "extent": [50.0, 50.0, 50.0] },
  "velocity": {
    "linear": [500.0, 0.0, 0.0],
    "angular": [0.0, 5.0, 0.0]
  }
}
```

`bounding_box` is the **world-space axis-aligned box** (inflated for rotated actors); `bounding_box_local` is the **local, unrotated, unscaled** box — combine it with `transform` (`world_extent = |scale| · extent`, orientation = `rotation_pyr`) to recover a tight *oriented* box. Both are in Unreal cm.

**Order.** Inside a frame the records follow the actors' object names, not load order, so a moved map keeps them in
place (the key is in `Source/RealisticSensors/Private/Utilities/RsActorOrder.h`), and they are written from last to
first. The written `name` may come from an `RS_Name` tag, so the list is not sorted by it: never rely on a record's
position.

**Who left.** A `TrackedActors` frame lists only the records that changed, so a reader replays the frames in order
and carries each record forward. Every frame also carries `removed`, both lists always there, empty when nobody
left: `{"actors": [{"name": ..., "reason": ...}], "components": [{"actor": ..., "instance_id": ..., "reason": ...}]}`.
An entry means that actor, or that part, is not in the recording from this frame on; an actor takes its parts with
it; something that comes back is written again in full. Read a frame's removals before its records. A frame without
the key is from an older recording, which cannot say who left. The rules and the reasons are in
[ADR-0054](docs/adr/0054-one-folder-one-recording-and-who-left.md).

### Per-frame properties and declared context

Every `TrackedActors` frame also carries a `properties` block: values about the scene rather than one actor.

```json
"properties": {
  "rs": {"context": {"phase": "warmup", "trial": "t07"}, "environment": {"volumes": {}, "world": {"authored": {...}, "overrides": {}}}},
  "BP_MyTracker": {"wind_speed": 3.2}
}
```

- **Property Trackers** (`APropertyTrackerActor`): a project subclasses it, places it in the level, and computes values in `GatherTrackedValues()` at every frame. Each tracker's values are written under its name.
- **`properties.rs.context`** holds *declared* values ("context"): strings that whoever runs the capture sets, such as which trial or segment a frame belongs to. A value holds until it is changed or removed. The block is on every frame, `{}` when nothing is declared, keys in sorted order.
- **`properties.rs.environment`** holds the world's environment state when the frame was built (ADR-0048 decision 11): `{"volumes": {...}, "world": {...}}`, each layer's `authored` and `overrides`, exactly what `get_environment {}` returns, keys in sorted order, on every frame. A frame without it is from before ADR-0048, not an error.
- **Read each frame as written; nothing carries forward.** Unlike `actors[]`, where a missing record means "unchanged", a key missing from a frame's `properties` was not set in that frame.
- **`rs` is reserved.** A tracker whose name is `rs` (ignoring case) is refused with one Error; give it another name with `RS_Name:<id>`.

There are three ways to declare context. All three fill one store, and each key has one owner.

- **On a render_api sequence's timeline:** a top-level `context` list in the config, `[{"time": 1.0, "values": {"trial": "t07"}}]`. A change lands in the frames where the sequence's other tracks have reached its time. See `ExternalAssets/render_api/README.md`, "Context".
- **Live, over the control API:** `rs.set_context({"trial": "t07"})` and `rs.get_context()` in `rs_client` (`None` or `""` removes a key). See `ExternalAssets/rs_client/README.md`, "Declared context".
- **From a Blueprint or C++:** `SetContextValue(Key, Value)`, `RemoveContextValue(Key)`, `ClearContext()` and `GetContext()` on the Sensor World Subsystem.

The values belong to the world: they survive a stop and a start of recording, and `open_map` clears them. A key is 1–64 characters of `A-Z a-z 0-9 _ -`; a value is a string of 1–1024 characters (`""` means "remove"); keys that differ only in case are refused. The design and its measured timing are in `docs/adr/0047-declared-context-in-tracked-actors.md`.

## Level Sequence Workflow

Generate deterministic datasets from JSON configuration (Any object automatically gets RS_Track tag added):

```json
{
  "sequence_settings": {
    "level_path": "/Game/Maps/MyLevel",
    "sequence_path": "/Game/Sequences/AutoGenerated",
    "length_seconds": 10.0,
    "fps": 30
  },
  "actors": [
    {
      "name": "TargetCube",
      "tags": ["RS_Track"],
      "keyframes": [
        {"time": 0.0, "location": [0, 0, 100], "rotation": [0, 0, 0]},
        {"time": 10.0, "location": [1000, 0, 100], "rotation": [0, 360, 0]}
      ]
    },
    {
      "name": "SpawnedObject",
      "spawn": {"actor_class": "/Engine/BasicShapes/Cube.Cube"},
      "keyframes": [
        {"time": 0.0, "location": [0, 500, 50]},
        {"time": 10.0, "location": [0, 500, 500], "interp": "linear"}
      ]
    }
  ]
}
```

Run via Python (`./ExternalAssets/render_api`):
```python
import sequence
sequence.run_from_json("config.json", render=True)
```
or from .bat: `./ExternalAssets/render_api/run_workflow.bat`

## Control Modes

Sensors support three control modes (`World` is the default):

| Mode | Controller | Use Case |
|------|------------|----------|
| `Manual` | User code | Custom capture timing |
| `Group` | `USensorController` | Per-actor sensor groups |
| `World` | `USensorWorldSubsystem` | Global recording sessions |

## Metadata Format

Per-frame metadata includes:

- Frame number and the capture time: `capture_start_ns` / `capture_end_ns`, world-time integer
  nanoseconds ([ADR-0034](docs/adr/0034-capture-start-end-time-fields.md)). `capture_end_ns` is
  the join key — this frame's render instant, the same for every sensor of one owner and `TrackedActors`; an
  instant sensor has start == end, a DVS / IMU frame starts at its previous sample
  - Across owners the key is one engine tick apart: the world's recorder captures at tick start, a
    `USensorController` inside its tick after world time moved, so a controller frame shares its
    `capture_end_ns` with the NEXT tick's world frame. Read `capture_point` in `sensor_config.json`
    before joining sensors of two owners ([ADR-0039](docs/adr/0039-one-capture-driver.md)).
  - `capture_end_ns` is world time (`UWorld::GetTimeSeconds`), which restarts with the world: recordings
    made in one loaded world share a time line; two launches, or two map loads, do not.
  - `FrameCosts` frames carry no capture time; take it from the `TrackedActors` frame of the same
    number.
- Sensor pose (position, rotation, transform matrix, etc.)
- Camera intrinsics (for camera sensors)
- Output file paths

# Authors:
The initial project was created by Scott Greenwood.

# License:
RealisticSensors is distributed under the terms of both the MIT license and the Apache License (Version 2.0).\
Users may choose either license, at their discretion.  

All new contributions must be made under both the MIT and Apache-2.0 licenses.  
See [LICENSE-MIT](./LICENSE-MIT), [LICENSE-APACHE](./LICENSE-APACHE), and [COPYRIGHT](./COPYRIGHT) for details.  

SPDX-License-Identifier: (Apache-2.0 OR MIT)  