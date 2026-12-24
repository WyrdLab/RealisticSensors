# LiDAR Sensor

## Overview

Simulated LiDAR sensor using CPU raycasting. Supports mechanical rotating scanners, solid-state flash arrays, and non-repetitive (Livox-style) scan patterns. Produces per-frame point clouds with surface normals, Lambertian intensity, semantic/instance labels, and sweep-aligned metadata.

## Post Data Analysis
**As a first step to analyzing the sensor data, use the specific sensor python workflow → See the RealisticSensorsForge repo (rsforge CLI)**

## Pipeline

```
InitializeSensor
    ├─ ApplyPreset()                    (stamp hardware specs into config)
    └─ SetRecommendedDefaults()         (configure default outputs)

Per Frame (ProcessCapture)
    ├─ 1. Update rotation/phase state, detect sweep completion
    ├─ 2. ComputeBeamDirections()       (mode-specific pattern)
    ├─ 3. CastRays()                    (ParallelFor LineTrace; hits kept in ray order)
    │      ├─ Position (sensor-local)
    │      ├─ Surface normal (ImpactNormal)
    │      ├─ Incidence angle (dot beam vs normal)
    │      ├─ Intensity (Lambertian × attenuation)
    │      ├─ ClassID (the hit mesh's class in the world's labels)
    │      └─ InstanceID (per-session id, first-hit order)
    ├─ 4. ApplyRayNoise()               (per hit: ray drop, Gaussian range jitter; seeded per ray)
    ├─ 5. DrawDebugPoints()             (optional viewport viz)
    ├─ 6. HandOverFrame()               (the points and a copy of the frame's settings, to the frame worker)
    └─ 7. Finalize sweep                (increment sweep_id, reset accumulators)

On the frame worker (ADR-0049)
    └─ ComputeFrame()                   (the contents of the KITTI bin, CSV and label files)

At the next capture, a session's start or end, or shutdown (a synchronous capture: before it returns)
    └─ delivery on the game thread      (the files, then the frame metadata, incl. sweep_id, sweep_complete)
```

## Setup

1. **Add component**: attach `ULiDARSensor` to any actor
2. **Choose preset** (optional): assign a `ULiDARSensorPreset` data asset (VLP-16, OS1-64, etc.)
3. **Label actors** for semantic output with tags (`RS_Seg=Car`), shared with SemanticSegmentationSensor: a LiDAR with semantic labels makes the world label every mesh from its tags while it lives (ADR-0051). Labels switched after the start (`LabelConfig.bEnableSemanticLabels`) are followed: through `configure_sensor` of a `LabelConfig` key or an editor edit of `LabelConfig` at once, and by a plain write of the field (Blueprint, C++, a sequencer track) at the next capture, which joins the world's readers before it reads a class (switched off, it leaves them; the last reader's leave puts every mesh's own values back). A join the world refuses (a `PaletteAsset` of its own that is not the world's) logs one Error and is not asked again until `PaletteAsset` changes (clear it, empty means the world's, or set it to the world's asset: the next capture asks again), a capture sees labels switched off, or a new recording session starts (asked once per session): the sensor is then no label reader, its points carry classes only while another sensor that reads labels keeps the world labelled, and class 0 otherwise, and its next capture that casts rays says so in one Warning
4. **Configure outputs**: enable/disable KITTI bin, CSV, and SemanticKITTI labels in the Outputs array

## Scan Modes

| Mode | Beam Pattern | Sweep Completes | Real Sensors |
|------|-------------|-----------------|-------------|
| **Rotating** | Angular slice per frame, continuous rotation | When rotation crosses 360° | Velodyne VLP-16, Ouster OS1, Hesai XT32 |
| **SolidState** | Uniform grid across full FOV every frame | Every frame | iPhone dToF, Hesai QT128, Innoviz Two |
| **NonRepetitive** | Lissajous pattern, phase advances each frame | When IntegrationPeriod elapses | Livox Mid-360, Livox Avia |

The Details panel auto-hides irrelevant fields per mode (e.g., `RotationFrequency` hidden for SolidState).

## Intensity Model

Lambertian reflectance with atmospheric attenuation:

```
I = ρ × cos(θ) × exp(-2 × α × d)
```

| Symbol | Meaning | Source |
|--------|---------|--------|
| ρ | Surface reflectance | 0.5 default (future: from PhysicalMaterial) |
| θ | Incidence angle | dot(beam, surface normal) |
| α | Atmosphere attenuation rate | `NoiseConfig.AtmosphereAttenuationRate` |
| d | Distance in meters | Hit.Distance / 100 |

## Noise Model

| Parameter | Description | Default |
|-----------|-------------|---------|
| `RangeNoiseSigma` | Standard deviation σ of the Gaussian range noise (cm) | 0.0 |
| `DropOffRate` | Probability of dropping any point | 0.0 |
| `DropOffIntensityLimit` | Intensity below which a point may be dropped: probability rises linearly from 0 at the limit to 1 at zero intensity. Works on its own | 0.0 |
| `AtmosphereAttenuationRate` | Beer-Lambert attenuation per meter | 0.004 |
| `NoiseSeed` | Seed of the noise stream (range jitter, ray drop) | 12345 |

The noise is drawn **per ray**: each value is a function of `NoiseSeed`, the frame's index in the session (0 at every session start and at `InitializeSensor()`) and the ray's index in the frame — and of nothing else. So a session's noise depends only on the seed and the session's frames, and it does not depend on the other rays: a hit that appears or disappears (an object added, removed or moved) changes no other point's noise. Each option has its own draw per ray, so switching one on does not move the values of another. The seed in force is `noise_config.noise_seed` in `sensor_config.json`.

## Repeatability

Two sessions over the same scene, with the same sensor motion and the same frame intervals, write the same point files byte for byte (`.bin`, CSV, `.label`), and frame metadata that differs only in its time fields (`capture_start_ns` / `capture_end_ns`).

- **Point order is ray order**: the order the beam pattern is generated in — Rotating and SolidState channel by channel, each channel in scan order; NonRepetitive in pattern order — with the rays that returned nothing left out. Row *i* of the CSV, record *i* of the `.bin` and label *i* of the `.label` are the same point.
- **`instance_id` is a per-sensor, per-session id** (see Semantic Labels).
- **Noise is seeded, per ray** (`NoiseSeed`, above).
- **The scan restarts at every session start**: rotation angle (0), `sweep_id` (0), the non-repetitive pattern phase, the instance ids and the frame index the noise is drawn from. A session does not continue the previous session's rotation.

## Key Parameters

### Scan Configuration

| Parameter | Description | Default |
|-----------|-------------|---------|
| `ScanMode` | Rotating / SolidState / NonRepetitive | Rotating |
| `Channels` | Vertical laser channels (1–512) | 16 |
| `UpperFOV` | Upper vertical FOV bound (degrees) | 15.0 |
| `LowerFOV` | Lower vertical FOV bound (degrees) | -15.0 |
| `HorizontalFOV` | Horizontal FOV (degrees, 360 = full rotation) | 360.0 |
| `RotationFrequency` | Rotations per second (Rotating mode) | 10.0 |
| `IntegrationPeriod` | Sweep duration in seconds (NonRepetitive mode) | 0.1 |
| `PointsPerSecond` | Total point budget across all channels | 300,000 |
| `MaxRange` | Maximum detection range (cm) | 10,000 (100m) |
| `MinRange` | Minimum detection range (cm) | 50 (0.5m) |

### Debug Visualization

| Parameter | Description | Default |
|-----------|-------------|---------|
| `bDrawDebugPoints` | Render hit points in viewport | false |
| `bDrawDebugLines` | Draw rays from sensor to hits | false |
| `DebugMaxDrawPoints` | Cap drawn points per frame (0 = all) | 5000 |
| `DebugPointSize` | Point size in viewport | 4.0 |

## Hardware Presets

DataAsset-based presets (`ULiDARSensorPreset` subclasses):

| Preset | Channels | Vertical FOV | Points/sec | Range | Source |
|--------|----------|-------------|------------|-------|--------|
| VLP-16 | 16 | 30° (±15°) | 300K | 100m | Velodyne VLP-16 User Manual 63-9243 Rev. B |
| VLP-32C | 32 | 40° (+15°/−25°) | 600K | 200m | Velodyne VLP-32C Datasheet 63-9325 Rev. D |
| OS1-64 | 64 | 45° (±22.5°) | 1.31M | 120m | Ouster OS1 Datasheet rev06 |
| OS1-128 | 128 | 45° (±22.5°) | 2.62M | 120m | Ouster OS1 Datasheet rev06 |
| XT-32 | 32 | 31° (+15°/−16°) | 640K | 120m | Hesai Pandar XT-32 Datasheet V1.5 |

All built-in presets use Rotating mode. Custom presets can be created in the Content Browser: Right-click → Miscellaneous → Data Asset → `LiDARSensorPreset`.

An assigned `SensorPreset` is applied at every `InitializeSensor()` and overrides the `ScanConfig` fields it owns — `ScanMode`, `Channels`, `UpperFOV`, `LowerFOV`, `HorizontalFOV`, `RotationFrequency`, `IntegrationPeriod`, `PointsPerSecond`, `MaxRange`, `MinRange` — even when the same `attach_sensor` call passed them as config (the config is applied first, the preset when the sensor initializes). To keep hand-set values, clear `SensorPreset`. `preset` in `sensor_config.json` is the preset that was applied: one assigned after init is neither applied nor named until the next init.

## Output Formats

| Output Type | Subfolder | Content | Use |
|------------|-----------|---------|-----|
| **KITTI bin** | `pointcloud/` | N × (x,y,z,intensity) float32 | ML pipelines (OpenPCDet, MMDetection3D) |
| **CSV** | `pointcloud_csv/` | All per-point fields (see below) | Full-fidelity source of truth, Python conversion |
| **SemanticKITTI label** | `labels/` | N × uint32 (lower 16 = class, upper 16 = instance) | Semantic + instance segmentation ML |

### CSV Columns

```
x,y,z,nx,ny,nz,intensity,incidence_angle,class_id,instance_id,channel_id,r,g,b,a
```

| Column | Type | Unit | Notes |
|--------|------|------|-------|
| x, y, z | float | meters | Sensor-local, KITTI convention (X-forward, Y-left, Z-up) |
| nx, ny, nz | float | unit vector | Surface normal at hit point (KITTI coords) |
| intensity | float | 0–1 | Lambertian reflectance × atmospheric attenuation |
| incidence_angle | float | radians | Beam-to-surface angle [0, π/2] |
| class_id | uint8 | — | Semantic class of the hit mesh, from the world's labels (its `RS_Seg` tags) |
| instance_id | uint32 | — | Per-session id of the hit component: 1, 2, 3 … in first-hit order; 0 = none (see Semantic Labels) |
| channel_id | uint16 | — | Vertical ring/channel index |
| r, g, b, a | uint8 | 0–255 | RGBA color (placeholder until cubemap sampling is implemented) |

### Format Conversion

Additional formats (PLY, PCD, LAS) are generated via `lidar_convert.py` from CSV:

```bash
python lidar_convert.py ./LiDAR_Front/ --format ply
python lidar_convert.py ./LiDAR_Front/ --format ply --per-sweep --world
python lidar_convert.py ./LiDAR_Front/ --format pcd --fields xyz,intensity
python lidar_convert.py ./LiDAR_Front/ --format las
```

## Coordinate System

| Context | Convention | Notes |
|---------|-----------|-------|
| Internal (C++) | Unreal: left-handed, Z-up, centimeters | FVector, FTransform |
| Export (bin/CSV) | KITTI: right-handed, X-forward, meters | `kitti_y = -unreal_y` |
| Metadata extrinsics | 4×4 matrix, UE row-vector convention | Transpose for numpy column-vector |

## Sweep Tracking

Every frame's metadata includes sweep information regardless of scan mode:

```json
{
  "lidar": {
    "point_count": 3000,
    "sweep_id": 3,
    "sweep_complete": false,
    "rotation_angle_start_deg": 180.0,
    "rotation_angle_end_deg": 216.0
  }
}
```

| Field | Description | Present |
|-------|-------------|---------|
| `sweep_id` | Monotonic counter, increments on sweep boundary | All modes |
| `sweep_complete` | True on the frame that completes a sweep | All modes |
| `rotation_angle_start/end_deg` | Angular range covered this frame | Rotating only |
| `integration_elapsed_s` | Time accumulated in current sweep | NonRepetitive only |
| `integration_period_s` | Target sweep duration | NonRepetitive only |

Downstream tools group by `sweep_id` without needing to know the scan mode.

## Metadata Export

### Config Metadata (sensor_config.json)

```json
{
  "preset": "VLP-16",
  "scan_config": {
    "scan_mode": "EScanMode::Rotating",
    "channels": 16,
    "upper_fov_deg": 15.0,
    "lower_fov_deg": -15.0,
    "horizontal_fov_deg": 360.0,
    "rotation_frequency_hz": 10.0,
    "points_per_second": 300000,
    "max_range_m": 100.0,
    "min_range_m": 0.5
  },
  "noise_config": {
    "range_noise_sigma_cm": 0.0,
    "drop_off_rate": 0.0,
    "drop_off_intensity_limit": 0.0,
    "atmosphere_attenuation_rate": 0.004,
    "noise_seed": 12345
  },
  "units": {
    "position": "meters (export)",
    "normals": "unit vector, world space",
    "intensity": "normalized 0-1, Lambertian",
    "incidence_angle": "radians [0, PI/2]",
    "coordinate_system": "sensor_local_rh_xfwd (KITTI convention)"
  }
}
```

### Frame Metadata (per-frame JSON)

Includes pose (4×4 transform matrix), sweep tracking, and mode-specific fields. Pose is populated from `GetComponentTransform()` at capture time (not the default Identity from SensorBase).

## Semantic Labels

**LiDAR sees collision; the cameras see what is drawn.** A mesh with no collision gets no LiDAR points and is
still in every picture: a skeletal mesh with no physics asset, or a spline mesh component made with collision off.
On a landscape the ray hits the landscape's separate collision component, not the one that is drawn. Particles are
never hit. A scene whose LiDAR output is checked gives its meshes collision explicitly.

A point's class is the class the world's labels give the mesh it hit (ADR-0051): its actor's `RS_Seg` tag, else the
mesh's own, in the world's data asset and prefix, the labels every segmentation sensor of the world reads. It is
never the stencil the mesh shows, which may be a thermal sensor's private number (or, inside a segmentation sensor's
capture, an instance number the world lends it, ADR-0052). A mesh no tag labels, a mesh with only a thermal override tag, and anything that is not a
mesh (a shape component, a landscape) give `ClassID=0` (unlabeled). The class is looked up in the ray-order gather on
the game thread, once per run of rays on one component. `LabelConfig.PaletteAsset` empty means the world's asset;
another asset refuses the sensor's start, and so does a world path that is not empty and does not load (labels on;
README_Segmentation, "Labels are the world's"). A host that packages must put its class list in its cook (a
directory it always cooks, or a hard reference from cooked content). The plugin's default list (`DA_SEG_CARLA`) is in
every package without that (the segmentation and thermal sensor classes load it when the plugin starts); its other
lists under `SensorPresets` are in a package only if the host always cooks that folder or references them. A started
LiDAR whose labels are switched on later (`configure_sensor`, or a plain write) while that list does not load is
refused the join but stays started: its points carry class 0, and one Warning names the world's list and the cure
(a list that loads, then a new recording session or a `configure_sensor` write of a `LabelConfig` key; its next
capture alone does not ask again).

`instance_id` is a per-sensor, per-session id of the hit component: dense, starting at 1, assigned in first-hit order (ray order within a frame, frame order within the session). 0 means no instance (semantic labels off). It is **stable within a session** — the same component keeps its id in every frame — and it is **not an engine object index**: it restarts at 1 with every session and means nothing to another sensor or another session, except that two sessions that see the same scene in the same order assign the same ids. A hit the noise model then drops has still taken its id, so the ids do not depend on the noise settings. The id → actor / component names are not exported yet.

The SemanticKITTI `.label` format packs both: lower 16 bits = semantic class, upper 16 bits = the instance id. That field holds ids up to 65535; a session that hits more components than that writes every higher id as 65535 (saturated — never wrapped to 0, which means "none") and logs one Warning. The CSV carries every id whole.

## Code References

- KITTI Dataset: http://www.cvlibs.net/datasets/kitti/
- SemanticKITTI: http://www.semantic-kitti.org/
- OpenPCDet: https://github.com/open-mmlab/OpenPCDet
- Velodyne VLP-16: https://velodynelidar.com/products/puck/
- Ouster OS1: https://ouster.com/products/scanning-lidar/os1-sensor
- Livox Mid-360: https://www.livoxtech.com/mid-360
