# Semantic Segmentation Sensor

## Overview

Camera sensor that outputs per-pixel semantic class labels using Unreal's Custom Stencil buffer. Each pixel value maps to a class ID (0-255) defined by a palette data asset. Produces both raw class ID images (for ML training) and colorized visualizations (for human inspection).

Optionally produces **instance segmentation** — one number per labelled mesh, encoded in RGB, drawn by stencil draws (inside the sensor's capture the world lends each labelled mesh's number to its stencil, ADR-0052), up to 65,279 instances per world.

## Post Data Analysis
**As a first step to analyzing the sensor data, use the specific sensor python workflow -> See the RealisticSensorsForge repo (rsforge CLI)**

## Pipeline

```
InitializeSensor
    ├─ Join the world's label readers     (the world labels every mesh from its RS_Seg= tags, ADR-0051)
    ├─ Instance output on at this start?  (decided here and nowhere else, ADR-0052)
    │   ├─ AssignInstanceIDs()            (the world numbers the labelled meshes; the sensor builds its map)
    │   ├─ Second render target + readback (for the high byte, in a world drawn twice)
    │   └─ ExportInstanceMap()            (instance_map.json)

Per Frame (CapturePasses; the frame's draws paired per frame, ADR-0035; then GatherFrame polls them on the game
thread, ComputeFrame decodes and colorizes on the frame worker, and the frame reaches the sinks a capture later, ADR-0049)
    ├─ Frame tables at capture            (a copy of the world's tables, ADR-0051; with instances, its instance tables)
    ├─ No instances: one draw at rest     (each mesh's resting stencil → class) → ClassID + Colorized
    └─ With instances: the world lends each labelled mesh's number to its stencil (ADR-0052)
        ├─ Draw 1: low byte               → the sensor's own render target
        ├─ Draw 2 (only once a number above 255 exists): high byte → the second render target
        ├─ The world puts the resting stencils back
        └─ Class looked up from the number → ClassID + Colorized + InstanceID
```

The sensor's own render target holds what draw 1 drew: with instances, the LOW BYTE of each pixel's instance number,
not its class. Files, sinks and the colour preview target (the 8-bit target filled at export with the class picture in
the palette's colours) are unaffected; only a reader of the sensor's own render target sees the difference.

## Setup

1. **Create semantic data asset** (optional):
  - In the content, right-click and select `Miscellaneous>Data Asset` and select SemanticPalleteAsset Data Asset.
      - See `RealisticSensors/SensorPresets/CameraSensors/Segmentation` for existing assets.
2. **Label actors** with tags: `RS_Seg=Car` or `RS_Seg=14` on the actor, or on one of its meshes. Tags are the only
   way to label (below, "Labels are the world's"); a stencil typed onto a mesh by hand is not a label.
3. **Stencil material**: auto-loads from `/RealisticSensors/Materials/MI_SemanticStencil`. Override via `StencilMaterial` property.
4. **Data asset and tag prefix**: the world's, set on the world's recorder (below). By default the CARLA palette
   (`/RealisticSensors/SensorPresets/CameraSensors/Segmentation/DA_SEG_CARLA`) and `RS_Seg=`.

Note:
  - Requires custom stencil to be set. The project should automatically set this setting on startup. See
    - **Project Settings** → Rendering → Custom Depth-Stencil Pass = `Enabled with Stencil`

  - Limitation: Translucent/transparent materials (glass, water, particles) do not write to Custom Depth and will be labeled as whatever is behind them. Make transparent objects opaque for ground truth capture if their labels are needed.

## Labels are the world's

The world's recorder (`USensorWorldSubsystem`) is the one writer of labels on meshes (ADR-0051). While any sensor
that reads labels is started (a segmentation sensor, a LiDAR with semantic labels, a thermal sensor in stencil
mode) it labels every mesh from its tags; every such sensor reads what the world wrote and writes nothing on a mesh.

**What you set on the world.** One data asset and one tag prefix for the whole world: `LabelPalette` and
`LabelTagPrefix` under `[/Script/RealisticSensors.SensorWorldSubsystem]` in `DefaultGame.ini`, the same keys on a
launch line (`-ini:Game:[/Script/RealisticSensors.SensorWorldSubsystem]:LabelTagPrefix=Lab_Seg=`), or
`SetLabelDefinition` from Blueprint or C++ before any sensor that reads labels starts (it is refused while one
lives, and while a thermal sensor in material mode lives). An empty asset path means no asset: numeric tags still
label, class names do not resolve. There is no RPC for it.

The testbed's MultiCamera example takes the launch-line route: its render_api config
(the testbed's `stages/render_api_configs/render_config_MultiCamera.json`) passes
`-ini:Game:[/Script/RealisticSensors.SensorWorldSubsystem]:LabelPalette=/Game/Maps/MultiCamera/DA_SEG_CanExample.DA_SEG_CanExample`
in `workflow.extra_args`, and its sensors name no list of their own. Opened without that switch, the map runs on the
project's list; on the default CARLA list its `Can` tags do not resolve (one Warning per tagged mesh at each
segmentation start) and the cans get no label.

**A path that does not load is refused, not recorded.** A `LabelPalette` that is not empty and does not load (a
typing error, or an asset a package left out) is one Error per world and path, naming the path, and every sensor that
reads the class list (segmentation, a LiDAR with semantic labels, thermal in either mode) is refused at its start
while it does not load: not initialized, one Error each, `attach_sensor` replies `is_initialized: false` and
`start_recording` lists it in `not_initialized_sensors`, so no recording of empty class pictures is made. Set a path
that loads (or an empty one) and a sensor started after it starts. A host that packages must put its class list in
its cook: a directory it always cooks, or a hard reference from cooked content. The plugin's DEFAULT list
(`DA_SEG_CARLA`) is in every package without that: the segmentation and thermal sensor classes load it when the
plugin starts, and the cooker takes what is loaded at startup, so a host on the default setting gets a package that
labels with it (shown on a package built with no always-cook entry for the plugin's `SensorPresets` folder). The
plugin's other lists in that folder (`DA_SEG_Cityscapes`, ...) are in a package only if the host always cooks the
folder or references the list from cooked content.

**What a sensor's own setting means.** Segmentation's `Config.PaletteAsset` and `Config.AutoLabelTagPrefix`,
thermal's `Config.PaletteAsset` and LiDAR's `LabelConfig.PaletteAsset` no longer choose: empty (the default) means
the world's, a value equal to the world's is accepted, and another value refuses the sensor's start with one Error
that says where to set it (the sensor stays not initialized and changes nothing). `sensor_config.json` keeps its
keys with the world's values (`semantic_config.palette`, `auto_label_tag_prefix`).

**Settings that are gone.** Three segmentation settings were deleted at stage 2 (ADR-0052): `bUseDualPassInstance`
(there is one kind of sensor with instances), `InstanceMaterial` (no material is swapped), and the segmentation
sensor's `bAutoLabelOnInit` (the world labels while a reader lives). An `attach_sensor` or `configure_sensor` that
passes any of the three is refused (-32004 `config_path_invalid`, nothing applied); a saved Blueprint or map that
carries one loads without it, with no message. `semantic_config.auto_label_on_init` is no longer written. Thermal's
own `bAutoLabelOnInit` (its `RS_Thermal=` scan) is a different setting and stays.

**A stencil typed by hand.** A mesh that shows a custom-depth stencil and carries no label tag is not a label. Every
picture reads whatever stencil a mesh shows, so the world switches such a mesh's custom depth OFF while a sensor
that reads labels lives (its stencil value is kept), and says so in one Warning per world walk with the count and
the first mesh. A host effect that uses that stencil (a highlight) is off while such a sensor lives, recording or not. A tag added later
labels the mesh.

**The restore.** When the last sensor that reads labels leaves, every mesh the world touched gets its own stencil
and custom-depth switch back, the values it had before the world first touched it. A mesh whose tag is removed
mid-session (`set_actor_tags`, or a tag edit RS is told of) gets them back at that moment. The world keeps instance
numbers in its own records only: it writes no custom primitive data on a mesh (a mesh keeps whatever its own asset or
host gave it). When the last instance reader leaves, the numbers go, and the tracked components the world registered
under them go too, at once, inside a world recording too: the next TrackedActors frame lists each one it had written in
`removed` ("unnumbered"), so a reader that replays the frames drops them there (RS ADR-0054 decision 10, which
supersedes ADR-0052 decision 14's "never in the middle of a world recording"). A component a host registered itself (`RegisterTrackedComponent`) is never removed: it shows the instance
number while its mesh carries one and the host's id again after.

**Numbers the world hands out.** Instance numbers are numbered once by the world, one per labelled mesh, in actor name
order from 1, so two sensors started at different times read the same numbers; thermal's
private numbers too. Each frame copies the world's tables at its capture, so a value decodes as what it stood for
when it was drawn. Inside a recording a number is never given to another mesh. When a recording session starts (the
world recorder's or a Sensor Controller's; every start numbers its frames from 0) and the start is quiet (no
other session is running in the world, no segmentation sensor holds a frame not yet written, none writes its own
folder outside a session), the world labels any actor spawned or retagged since the last capture, then numbers its
instances and actor ids again from 1 in actor name order, and draws once again at 255 numbers or fewer unless
`bStartInstancesInTwoDraws` is set (ADR-0052 decision 12). So a still-live actor's `actor_id` and instance ids are not
kept from one recording to the next: a recording's ids depend only on what is in the scene at its start.

A start that is not quiet keeps the numbers and says why in one line. The cases: another session running in the
world; a segmentation
sensor holding a frame captured and not yet delivered (one captured outside a recording, or left by a session whose
driver was destroyed before it ended; until that sensor captures again); and a sensor with instances whose records
are open: started outside any recording, in Manual control mode or by hand. Such a sensor that this start takes in
(a World or Group sensor started before its owner's first recording) keeps the numbers for this recording only; one
that no running or starting session takes in keeps them for every recording in that world until it shuts down, so
its line is a Warning. The others are Log lines.

**One folder, one recording.** A world recording never starts in a session folder that already holds frame files
unless the start asks for a fresh start: without it the start is refused with one Error (RPC: -32602
`session_folder_in_use`), and the plugin never picks another folder. A fresh start (the RPC `start_recording` with
`fresh: true`, or `bFresh` on a `StartRecording` call from Blueprint or C++) deletes the session folder (one that
carries the `.rs_session` marker and holds no link) before the session starts. The placed `BP_SensorWorldSubsystem`
asks for a fresh start, so a map's own recording replaces its folder at every launch. So a world recording's folder
never holds frames of an earlier recording, whose instance ids would be the earlier map's, not the new
`instance_map.json`'s (RS ADR-0054). A Sensor Controller's start is not covered (its one folder is shared on
purpose): a recording that starts at frame 0 in a folder that already holds frames writes over the frame numbers it
reaches and leaves the older frames beyond them, and says ONE Warning for the session (how many folders hold older
frames, and the first). Record into a new folder to keep one recording per folder.

**Tag edits and numbers.** A mesh wears the number of what it is now: a tag added to or removed from an actor (or a
mesh's own tag edited) gives its meshes new instance numbers; edited back within the same numbering, each mesh takes
its first number again (after the world numbers again, at a quiet start or a full rescan, the numbers start afresh).

**`RS_Track`.** A sensor with instances and `bAutoTrackInstances` on (the default) adds the `RS_Track` tag to every
labelled actor whose root component is movable when it registers the actor: at its start, and again at each
renumbering (a quiet session start, a full rescan), so a tag removed by hand comes back then. Set
`bAutoTrackInstances` off to stop it.

**Shaders before the first frame (editor runs).** An editor builds a material's shaders the first time something
draws with it, and until they arrive it draws the mesh with its default material: opaque, no cut-outs, no wind. A
segmentation or thermal sensor would then draw unlabelled cut-out or wind-animated meshes (grass, foliage) as solid
cards and hide labelled things behind them. So in an editor run, segmentation and thermal ask the engine to build the
missing shaders when they start, and wait for them before the first frame of every recording (or before a sensor's
first capture outside a recording). The wait covers every material on a mesh in the world, material instances
included; a material-mode thermal sensor draws with those same materials, so it waits for them as a segmentation
sensor does. Frame 0 is data (a material-mode thermal sensor's is still declared a warm-up frame, `warmup_frames`
in `sensor_config.json`); no throw-away recording is needed.
- The wait can pause the engine. On a large scene, the first frame of the first recording after a launch waited about
  4 seconds the first time, and not at all in the later launches measured (the shaders asked for when the sensors
  started were built by then). The first time on a machine whose shader cache is empty it can take longer: about 10
  seconds was measured for an earlier version of this step that asked for less; an empty cache was not measured with
  this one. On the testbed's two small stage maps it took 33.5 ms and 43.3 ms (one run each). The log says when it
  starts and how long it took.
- To turn it off, set `bWaitForShadersAtRecordingStart=False` under `[/Script/RealisticSensors.SensorWorldSubsystem]`.
  The log then says the wait is off, and warns (naming up to eight materials) when shaders were still being built at
  frame 0: those first frames may be drawn with the default material.
- A material that does not compile never gets its shaders: it is not waited for, and the log names it in a Warning at
  each recording start (its pixels are drawn with the default material).
- A material that first comes into view LATER in a recording (a mesh spawned or streamed in) can still be drawn with
  the default material for a frame or two.
- A packaged game has all its shaders, and nothing is added there (not verified for wind-animated meshes).

The details and the measurements are in RS ADR-0053.

### Tags

The world labels from tags of its prefix (default `RS_Seg=`):

| Tag | Resolution | Result |
|-----|-----------|--------|
| `RS_Seg=Car` | Name lookup in palette | StencilValue = 14 |
| `RS_Seg=14` | Direct integer | StencilValue = 14 |
| `RS_Seg= car` | Trimmed, case-insensitive | StencilValue = 14 |

Integer tags work without a palette. Name tags require a palette with a matching `ClassName`. Every sensor of the world reads the same tags.

**Component-level tags**: If no actor-level tag matches, individual `UMeshComponent` tags are checked (e.g., `RS_Seg=Window` on a single mesh within a building actor). Actor-level tags take precedence and label all meshes on the actor.

### What takes a label

- **A landscape's surface takes no label.** A tag on a landscape reaches its grass and its splines only. A Nanite
  landscape's surface is a mesh component and may take the tag: not run.
- **An instanced foliage actor takes one class.** One tag on it gives every mesh kind in it (rocks included) the same
  class. Separate classes need component tags, which no RPC sets (`set_actor_tags` sets actor tags only); an editor
  script can set them.
- **A brush, a particle system, a text component and a decal take no label.** Labels are written on mesh components only.

## Palette Data Asset

`USemanticPaletteAsset` defines the class list. Built-in palettes as subclasses:

| Subclass | Classes | Notes |
|----------|---------|-------|
| `USemanticPaletteAsset_CARLA` | 29 (IDs 0-28) | CARLA simulator compatible |
| `USemanticPaletteAsset_Cityscapes` | 20 (IDs 0-19) | Cityscapes trainId mapping |

Create custom palettes: Content Browser → Data Asset → `SemanticPaletteAsset`.

Each entry: `{ ClassID (uint8), ClassName (FString), Color (FColor) }`.

A class the palette does not list (a numeric tag such as `RS_Seg=50` beside the CARLA palette's 0-28) is labeled
as asked and written as that class in the class output; the colourised output paints it black. A started sensor
with a palette says so once per class number per start, with a Warning that names the sensor, the class, one actor
that carries it and the palette ("... is not in its palette ..."), from the scan at start and from the per-actor
rescan alike. Class 0 never warns, and a world without a data asset does not warn (ADR-0050 decision 6); nor does
an actor tag on an actor with no mesh, which labels nothing.

## Output Formats

| Output Type | Subfolder | Content | Use |
|------------|-----------|---------|-----|
| **ClassID** | `raw/` | Grayscale PNG, pixel value = class ID | ML ground truth |
| **Colorized** | `raw_colorized/` | Palette-mapped RGB PNG | Human QA |
| **InstanceID** | `raw_instance/` | RGB PNG: R=classID, G+B=instanceID | Per-object segmentation |

(The subfolders are the default `Outputs`; each is a setting.)

## Instance Segmentation

### Overview

Instance segmentation (`Config.bEnableInstanceOutput`) assigns a unique ID to each labeled mesh, enabling per-object
masks. Every segmentation sensor with instances draws them by stencil draws (ADR-0052): inside its capture the world
lends each labelled mesh's instance number to its stencil, one draw while the world's numbers fit a byte and a second
once they do not, up to 65,279 instances per world. The one-draw kind with per-actor stencil numbers (about 230
instances) and its setting `Config.bUseDualPassInstance` are gone, and so is the material swap (`MI_InstanceID`, a
second render with every labelled mesh's materials swapped) with `InstanceMaterial` (above, "Settings that are
gone"). The instance picture is drawn from the same stencils as the class picture, so the two follow the same visible
surface: a translucent slot that writes no stencil (a car's glass) is seen through in both.

Instance output is decided when the sensor STARTS: a sensor started with `bEnableInstanceOutput` off and switched on
later writes no instance picture (and no `instance_map.json`) until it is started again; one started with it on and
switched off keeps its records and writes its final map.

**Unlabeled geometry in front of a labeled object (dual-pass, changed 2026-10-07).** The class mask is what is
visible: a labeled object's mask ends where an unlabeled object (terrain, foliage, a wall) stands in front of it.
(Until the stencil draws, the swap's instance image was masked by the class mask; today both pictures come from the
same draws.) Before that date a dual-pass sensor's class pass drew an
unlabeled object in the first frame it came into view and not after, so both masks showed labeled objects THROUGH unlabeled
occluders — in every frame, with the camera moving or still (measured on a large outdoor map with only its foliage
labeled: 852 to 2653 pixels of 640×480 per frame). A capture made before the change has masks that are too large
wherever something unlabeled hides part of a labeled object; a per-object crop taken with such a mask includes the
occluder's pixels. The first render of every segmentation capture is now a camera cut, which also removes the
one-frame lag after a camera move. In a world drawn twice the second draw is a camera cut too (since
2026-11-20), so both bytes of a pixel's number come from pictures made under the same conditions (ADR-0052).

### One kind of segmentation sensor

Every segmentation sensor finds the class at rest in each labelled mesh's stencil, and a sensor with instances is lent
the numbers inside its own capture, so sensors with and without instances share a world (ADR-0050's refusal of a
start that would mix two kinds went with the one-draw kind, ADR-0052). Whether a sensor reads the world's instance
numbers is decided at its start: one started with instances off and switched on later draws at rest, its class
picture right, and writes no instance image until it is started again. Sensors that share a world read one
numbering: the world numbers the meshes once, so two started at different times give a mesh the same number.

A sensor that is **not started** (refused for another data asset or tag prefix than its world's, or not yet started)
changes no mesh and writes no file,
however it is asked: a rescan (`rescan_sensor`, `rescan_world`, the per-actor rescan a spawned actor or
`set_actor_tags` dispatches), `AutoLabelActorsFromTags`, `RegisterInstanceActor`, `AssignInstanceIDs`, or its
shutdown (no final `instance_map.json` or `sensor_config.json`). Nothing labels a mesh while no sensor that reads
labels is started (ADR-0051): `AutoLabelActorsFromTags` and a rescan are requests to the world, honoured only for a
started sensor.

### Encoding

| Channel | Value | Range |
|---------|-------|-------|
| R | ClassID | 0–255 |
| G | InstanceID high byte (ID / 256) | 0–255 |
| B | InstanceID low byte (ID % 256) | 0–255 |

Decode: `instance_id = G * 256 + B`, `class_id = R`. A world hands out 65,279 numbers; the top 256 values of the
two bytes mean "a class and no instance" (a labelled mesh past the limit keeps its class in every picture).

### Instance Map (instance_map.json)

Exported at init and re-exported when actors register, change or leave. Schema 2 keeps two ID spaces apart:
`instances[]` holds what a pixel's ID resolves to, and `actors[]` groups them. A sensor makes **one instance per
labeled mesh component** (every mesh an actor-level `RS_Seg=` tag labels counts as one), so a forklift tagged
ForkLift / ForkLiftForks / Pallet keeps all three classes; `instance_unit` is always `component`. Coordinates are
Unreal's: left-handed, Z-up, cm, rotations as pitch / yaw / roll in degrees. Example:

```jsonc
{
  "schema_version": 2,
  "instance_method": "stencil_draws",      // instances by stencil draws (ADR-0052)
  "instance_unit": "component",
  "instance_count": 2,
  "actor_count": 1,
  "encoding": {
    "R": "class_id", "G": "instance_id_high", "B": "instance_id_low",
    "decode": "instance_id = G * 256 + B"
  },
  "actors": [
    {
      "actor_id": 7,
      "actor_name": "Cylinder_0045",       // the same string as TrackedActors "name": the join key
      "registered_frame": 0,
      "initial_transform": { "location": [...], "rotation": [...], "scale": [...] },
      "bounding_box_extent": [x, y, z],    // world AABB half-size at registration
      "bounding_box_local": { "center": [...], "extent": [...] },
      "instance_ids": [41, 42],            // this actor's instances
      "tracked_frames": { "first": 210, "last": 447 },   // null when it never entered TrackedActors
      "periods": [ { "start_frame": 210, "end_frame": null, "end_reason": null } ]
    }
  ],
  "instances": [
    {
      "instance_id": 41,                   // what the raster carries
      "actor_id": 7,
      "class_id": 1,
      "class_name": "Cylinder_30B",
      "registered_frame": 0,
      "component_name": "Cylinder",
      "bounding_box_local": { "center": [...], "extent": [...] },   // the component's own box
      "relative_transform": { "location": [...], "rotation": [...], "scale": [...] }
    }
  ]
}
```

- `actor_name` is only in `actors[]`; join an instance to its actor on `actor_id`.
- `relative_transform` is the component's transform relative to **its actor** (not to its immediate parent, which
  differs for nested components), taken at registration. Compose it with the actor's per-frame pose from
  `TrackedActors` for a world pose.
- `periods` are the intervals in which the actor's instance IDs are valid, usually one. `end_frame` null means still
  active; `end_reason` is `destroyed`, `untagged`, `reclassified`, `unlabeled`, `unresolved` or null (the meaning of
  each is on `FSegActorPeriod` in `SemanticSegmentationSensor.h`). An actor untagged and re-tagged keeps its
  `actor_id`.
- The `R` channel of `raw_instance/` and the class raster come from ONE lookup of each pixel's number, so they
  agree by construction; the instance map, written from the sensor's own records, is the independent witness (the
  testbed's segmentation checker compares the map's class of each id with the class picture).
- Both pictures come from the same stencil draws, so they show the same primitives, whatever their mesh kind (the
  earlier material swap drew a kind its material did not declare with the engine's default material). A primitive
  that shows a stencil the world did not give it (a stencil typed by hand) has its custom depth switched off while a
  label reader lives (above, "A stencil typed by hand").
- The instance picture is written from frame 0 (the earlier first-frame discard went with the material swap);
  `sensor_config.json` declares no warm-up channel (`warmup_channels` is `{}`).

**Bounding boxes.** Both actor boxes are in Unreal cm:
- `bounding_box_extent` — the **world-space axis-aligned box (AABB)** half-size. Simple, but *inflated* for a rotated actor (e.g. a 50-cube at 45° yaw reports ~70.7).
- `bounding_box_local` — the **local, unrotated, unscaled** box (`center` + half-`extent`) from `AActor::CalculateComponentsBoundingBoxInLocalSpace`. Combine it with `initial_transform` to recover a *tight oriented box* (KITTI l/w/h + yaw): `world_extent = |scale| · extent`, `world_center = transform · center`, orientation = `rotation`. The engine factors scale out of the local box, which is why `scale` is exported in `initial_transform`.

### Dynamic Actor Registration

For scenes where actors spawn at runtime, call `RegisterInstanceActor(Actor)` from Blueprint or C++:

- If the actor has an `RS_Seg=` tag, the world labels it (stencil value set)
- The world gives its meshes the next instance numbers (kept in the world's records)
- Re-exports `instance_map.json` with the new entry
- Records `registered_frame` (frame when registered) and initial transform/bounds
- No-op if the actor is already registered or has no labeled meshes

```cpp
// Example: register a spawned actor
AActor* SpawnedCar = GetWorld()->SpawnActor<AActor>(CarClass, SpawnTransform);
SpawnedCar->Tags.Add(FName("RS_Seg=Car"));
SemanticSensor->RegisterInstanceActor(SpawnedCar);
```

### Behavior Notes

- `bEnableInstanceOutput=false` + InstanceID output configured → warning logged at init, output skipped (no misleading images)
- `bEnableInstanceOutput=true` + no InstanceID outputs → instance IDs assigned and map exported, but capture pass skipped (no wasted GPU work)
- Background pixels (sky, atmosphere) are zeroed out via stencil mask during readback
- Instance IDs are global (not per-class): ID 1 might be a Car, ID 2 a Pedestrian

### Cross-Sensor Interaction (Thermal)

A thermal sensor in stencil mode puts a private number on each mesh with a per-actor `RS_Thermal` override; the world hands it out (RS ADR-0051) and its tables say what it stands for: the mesh's class (0 for a mesh no `RS_Seg` tag labels). A segmentation frame copies those tables at its capture (`USensorWorldSubsystem::GetLabelTables`), so the class picture reads the private number as the mesh's class, also after the class changes, and as itself again once the number is given back. A mesh with only a thermal override tag is unlabelled and gets no instance record.

## Stencil Material Requirements

The PP material must:
- Read `SceneTexture(CustomStencil)` → `ComponentMask(R)` → `Divide(255)` → `Emissive Color`
- Material Domain = Post Process
- Blendable Location = Before Tonemapping

## Metadata Export

Config metadata includes the full class list and instance output status:

```json
{
  "semantic_config": {
    "palette": "CARLA",
    "class_list": [
      { "class_id": 0, "class_name": "None", "color_rgb": [0, 0, 0] },
      { "class_id": 14, "class_name": "Car", "color_rgb": [0, 0, 142] }
    ],
    "auto_label_tag_prefix": "RS_Seg=",
    "instance_output_enabled": true,
    "instance_count": 5,
    "instance_method": "stencil_draws",
    "instance_unit": "component"
  }
}
```

## References

- Cordts et al., "The Cityscapes Dataset for Semantic Urban Scene Understanding," CVPR 2016
- CARLA Semantic Segmentation: https://carla.readthedocs.io/en/latest/ref_sensors/#semantic-segmentation-camera
- Cityscapes Dataset: https://www.cityscapes-dataset.com/dataset-overview/


# Troubleshooting

- If the segmentation results look like this then Custom Depth Stencil Pass was not set
  - **Project Settings** → Rendering → Custom Depth-Stencil Pass = `Enabled with Stencil`

<p align="center">
  <img src="./images/seg_custom_depth_stencil_not_set.png" width="200">
</p>
