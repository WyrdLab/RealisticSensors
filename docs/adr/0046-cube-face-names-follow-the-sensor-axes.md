# 0046 — Cube face names follow the sensor's axes

> **Status: Accepted 2026-11-02 — the owner's choice A in the testbed ("Go with your recommendation"; recorded in
> the testbed's `docs/plans/2026-10-21-phase2-plan.md`, note "Cube face labels").** RS fixes the face table;
> rsforge reads each face's stored rotation instead of assuming one; the testbed's `six_sensors` golden is
> rewritten for the swap.
> **Correction 2026-11-02:** the testbed plan named above, `2026-10-21-phase2-plan.md`, is archived and is not in the
> public repository.

## In plain terms

The cube sensor takes six square pictures, one in each direction, and names each one after the direction it
looks: `PosX` is forward, `NegX` is back, `PosY` is right, `NegY` is left, `PosZ` is up, `NegZ` is down. Until
this fix the four sideways pictures were filed under the wrong names: the picture in `PosX` looked back, the one
in `PosY` looked left, and so on. Up and down were right. Now every picture looks the way its name says.

Each capture also writes down, in its `sensor_config.json`, the rotation it really used for each face. That record
was always right, so it is how a reader tells which way a face of an OLD capture looks.

## Context

- A face is a `USceneCaptureComponent2D` attached to the sensor at `FaceRotations[i]`
  (`SceneCaptureCubeSensor.cpp`), and a scene capture looks along its own +X. So face *i* looks along
  `FaceRotations[i].Vector()` = (cos Pitch · cos Yaw, cos Pitch · sin Yaw, sin Pitch), in the sensor's frame
  (UE: X forward, Y right, Z up).
- The table was +X yaw 180, −X yaw 0, +Y yaw −90, −Y yaw 90, +Z pitch 90, −Z pitch −90: PosX looked along −X,
  NegX along +X, PosY along −Y, NegY along +Y. PosZ and NegZ were right.
- **The incident.** RS `264a0685` (2026-02-16, "link colorized data with lidar data") negated all six rows. Before
  it the horizontal faces were right and the two vertical ones wrong (+Z pitch −90 looked down, −Z pitch 90 up);
  after it the vertical faces were right and the four horizontal ones wrong. The commit's message and diff give no
  reason for the change. The same commit added colouring code to `ExternalAssets/lidar_analysis/lidar_convert.py`
  (the file existed since `8a7c4913`, the same day). That code's `direction_to_face_uv` matches the FIXED table
  (Decision 1) for all six faces, in direction and in image orientation, so it matched neither table RS shipped.
  `3cbb9d8a` deleted the file 34 minutes later, and its successor (`lidar_analysis/core/colorize.py`) moved under
  `ExternalAssets/sensor_analysis/` in `7f519aff`.
- **The measurement** (testbed 2.1i #32 batch 4 review, recorded in the header's FIXME this ADR replaces): on
  rsforge's fixture `tests/fixtures/captures/SimpleScene/SensorSystem/BP_TestSensor`, the planar camera at the
  cube's pose correlates 0.94 with `NegX` and 0.05 with `PosX`, and the seams join `NegX` to `PosY` / `NegY` /
  `NegZ`. Each face's `rotation_offset` in that capture's `sensor_config.json` holds the rotation actually used.
- **Who was misled.** rsforge's `lidar/core/colorize.py` maps sensor +X to `PosX` (its colours correlate 0.009 with
  the co-posed camera, against 0.965 when NegX is used), and `scenecapturecube/core.py:_build_equirect_maps`
  assumes `PosX` is +X (an rsforge idea). rsforge's fusion reads `rotation_offset` and was right (an rsforge finding).

## Decision

1. **Each face looks along its named axis in the sensor's frame** (UE: X forward, Y right, Z up):

   | face | `FaceRotations` (pitch, yaw, roll) | looks along | image up |
   |---|---|---|---|
   | PosX | (0, 0, 0) | +X | +Z |
   | NegX | (0, 180, 0) | −X | +Z |
   | PosY | (0, 90, 0) | +Y | +Z |
   | NegY | (0, −90, 0) | −Y | +Z |
   | PosZ | (90, 0, 0) | +Z | −X |
   | NegZ | (−90, 0, 0) | −Z | +X |

   "Image up" is the face's up vector, `FRotationMatrix(FaceRotations[i]).GetUnitAxis(EAxis::Z)`: the direction
   the top of the face image points. **Roll is unchanged** by this fix: every row keeps roll 0, so each face's
   up vector is what it was before (the four horizontal faces +Z; PosZ −X; NegZ +X), and only the four horizontal
   faces' viewing directions turn round.

   **The image convention is a camera's (skybox style), not a GPU cubemap's.** Each face is an ordinary upright
   image of a 90-degree camera: image right is the rotation's Y axis and image up its Z axis. The four side faces
   are upright, +Z at the top. PosZ's top points to −X and NegZ's top to +X. This is NOT the D3D TextureCube layout
   UE uses for its own cube captures (`CalcCubeFaceTransform` in the engine's `SceneCaptureRendering.cpp`, UE 5.8):
   there ±X and ±Z have up +Y, +Y has up −Z and −Y has up +Z. A consumer that loads the six files into a GPU
   TextureCube must rotate and flip each face to that layout.
2. **`sensor_config.json` `faces[].rotation_offset` is the truth for any capture, old ones included.** It is
   written from `FaceRotations` itself, so it states the rotation each face used, before this fix as after. A
   reader that needs a face's direction reads it there; a reader that assumes this table is right only for
   captures from RS at or after the fix.
3. **No old capture is rewritten**, and nothing renames old face folders on read. An old capture's `rgb_PosX`
   looks along −X, and its `rotation_offset` says so.

## Consequences

- New captures put the forward view in `rgb_PosX` and the right view in `rgb_PosY`; an old capture's forward view
  is in `rgb_NegX`. Consumers are told in the RS merge notes ("Cube face names follow the sensor's axes").
- rsforge's colorize and panorama must read `rotation_offset` (the testbed plan's step 6).
- The testbed golden `six_sensors` was rewritten for the fix (the owner's call, 2026-11-02). Measured against the
  old golden, of the 42 cube face files: 25 are the old opposite face byte for byte (new PosX = old NegX and new
  NegX = old PosX, all 7 frames; new NegY = old PosY, all 7; new PosY = old NegY in frames 0, 1, 5 and 6); the 14
  PosZ / NegZ files are unchanged; the other 3, PosY frames 2-4 (17 h, after the sun moved), differ from old NegY
  because a face's image depends on its capture index (the FIXME at the face capture loop in
  `SceneCaptureCubeSensor.cpp`). Every non-cube file is unchanged, and the cube's `sensor_config.json` differs only
  in the four horizontal faces' yaw values.
- Tests: `RealisticSensors.CubeSensor.Faces.LookAlongTheirNames` (the table: directions and up vectors, any RHI)
  and `RealisticSensors.CubeSensor.Faces.RenderTheirNamedAxis` (a real render: a marker at +X fills PosX's
  centre, one at +Y PosY's; real RHI only, the full lane's cpp-gpu step).
