# OpticalFlowSensor

Captures per-pixel screen-space motion vectors (optical flow) from UE5's velocity buffer. Exports in standard ML formats for training and evaluating optical flow networks.

## Post Data Analysis
**As a first step to analyzing the sensor data, use the specific sensor python workflow -> See the RealisticSensorsForge repo (rsforge CLI)**

## Setup

### 1. Velocity Pass (one-time)

Project Settings → Rendering → **Velocity Pass** → "Write during base pass" (UE5 default — likely already enabled).

### 2. Add to Actor

Add `OpticalFlowSensor` component to any actor. The sensor auto-loads `MI_OpticalFlow` and creates a Dynamic MI that syncs `MaxFlowScale = 4 × Config.MaxFlow`.

## Units and sign convention

Every output holds the same quantity, per pixel:

**flow = (pixel position now) − (pixel position in the previous frame) of the same scene point**, in pixels of this image, **+x right, +y down** — the Middlebury `.flo` convention.

- The scene moving right in the image gives positive `dx`; moving down gives positive `dy`.
- A camera turning right (positive yaw) gives negative `dx`; a camera pitching up gives positive `dy`. For a pure rotation by θ the pixel at the image centre moves `f · tan(θ)` pixels, `f = (ImageWidth / 2) / tan(HFOV / 2)`, whatever the scene's depth — a check that needs no depth image.
- "The previous frame" is the sensor's previous capture. A session's first frame has none and is all zero (`warmup_frames: 1` in `sensor_config.json`).

The engine's velocity buffer holds the same difference in clip space (the image is 2 units wide and 2 high, +y up); the sensor converts it to pixels in one place, `UOpticalFlowSensor::DecodeFlowPixels` (tests `RealisticSensors.OpticalFlow.Decode.*`). What the material and the engine really write is held by a rendered check, the testbed's `stages/scripts/verify_optical_flow.py` (a camera rotated by known angles, at two `MaxFlow` values).

### Which units a recorded capture holds

`sensor_config.json` says, in `optical_flow_config`:

```json
"optical_flow_config": {
    "flow_convention": "px_now_minus_previous_x_right_y_down",
    "max_flow_fraction_of_image": 0.5,
    "flow_material": "/RealisticSensors/Materials/MI_OpticalFlow.MI_OpticalFlow"
}
```

**A capture whose `optical_flow_config` has no `flow_convention` is older than the field, and holds different numbers:** twice the pixel displacement, with +y UP (dx_px = dx / 2, dy_px = −dy / 2), cut at a QUARTER of the image per `max_flow_uv` of 0.5 on the leftward and downward side only. Such a config carries `max_flow_uv` instead of `max_flow_fraction_of_image`. Check the field before mixing captures.

## Configuration

| Property | Default | Description |
|----------|---------|-------------|
| `Config.MaxFlow` | 0.5 | Largest encodable flow per axis, as a fraction of the image: `dx` is cut at ±`MaxFlow × ImageWidth` px, `dy` at ±`MaxFlow × ImageHeight` px. 0.5 = half the image per frame. Increase for fast scenes, decrease for precision in slow scenes (see Known limits). |
| `FlowMaterial` | MI_OpticalFlow (auto) | Base material. Override for custom encoding. |
| `Outputs` | `raw/` (EXR), `raw_colorized/` (PNG) | Configurable output array (see Output Formats). |

`MaxFlow` is read when the sensor is initialized: the material's scale, the decode and `sensor_config.json` (`max_flow_fraction_of_image`) all use that value until the sensor is initialized again, and a change to the property in between has no effect. A value that is not positive and finite (the RPC config does not apply the property's `ClampMin`) is an Error at init, and the default 0.5 is used.

## Output Formats

| Type | Extension | Description |
|------|-----------|-------------|
| `FlowRawEXR` | `.exr` | R=dx, G=dy in **pixel displacement** (signed float; +x right, +y down). Direct ML input. |
| `FlowFLO` | `.flo` | Middlebury format, the same dx, dy. Standard for flow benchmarks (KITTI, Sintel, etc.). |
| `FlowColorized` | `.png`/`.jpg` | HSV color wheel: hue=direction, saturation=magnitude relative to the frame's largest (`max_flow_magnitude_px`), value=1. Flow to the left is red, up yellow-green, right cyan, down violet (the Middlebury wheel turned half a turn). For visualization only. |

### Output structure
```
BasePath/
  raw/000042.exr             # Raw flow (default)
  raw_colorized/000042.png   # Visualization (default)
  <Subfolder>/000042.flo     # Middlebury format (if an output of type FlowFLO is configured; its Subfolder names the folder)
  metadata/000042.json       # Per-frame JSON with max_flow_magnitude_px (the largest finite magnitude)
  sensor_config.json         # Static config: flow_convention, max_flow_fraction_of_image, the outputs
```
The folder of each output is its `Subfolder`; the two above are the class defaults.

## Reading Flow Data (Python)

### EXR
```python
import OpenEXR, Imath, numpy as np

exr = OpenEXR.InputFile("000042.exr")
header = exr.header()
w, h = header['dataWindow'].max.x + 1, header['dataWindow'].max.y + 1

dx = np.frombuffer(exr.channel('R', Imath.PixelType(Imath.PixelType.FLOAT)), np.float32).reshape(h, w)
dy = np.frombuffer(exr.channel('G', Imath.PixelType(Imath.PixelType.FLOAT)), np.float32).reshape(h, w)

flow = np.stack([dx, dy], axis=-1)  # (H, W, 2) in pixel displacement, +x right, +y down
```

### FLO (Middlebury)
```python
import numpy as np

def read_flo(path):
    with open(path, 'rb') as f:
        magic = np.fromfile(f, np.float32, 1)[0]
        assert magic == 202021.25, "Invalid .flo file"
        w, h = np.fromfile(f, np.int32, 2)
        flow = np.fromfile(f, np.float32, h * w * 2).reshape(h, w, 2)
    return flow

flow = read_flo("000042.flo")  # (H, W, 2): dx, dy in pixels, +x right, +y down
```

## Validation

Place the sensor in a scene with a rotating cube or moving camera:

| Observation | Meaning |
|---|---|
| Depth-dependent magnitude (near=strong, far=weak) | Correct — parallax |
| Uniform direction during pure camera translation | Correct |
| Camera yawed right by θ between two captures: centre pixel reads `dx = −f · tan(θ)`, `dy = 0` | Correct units and sign |
| A whole frame at exactly ±`MaxFlow × ImageWidth` / ±`MaxFlow × ImageHeight` | Flow past the limit — increase `MaxFlow` |
| Flat gray everywhere (0.5, 0.5) | Velocity pass not writing or material disconnected |
| Everything max saturation in colorized | `MaxFlow` too small — increase it |
| EXR shows red one direction, black the other | Normal — RenderDoc clamps negative floats to black. Check raw values. |

## Known limits

- **Flow over a primitive that writes its own motion vector is not repeatable run to run**, and, once written, omits the camera's translation. Landscape does this; world-position-offset materials and moving objects may. Measured on a landscape map (`S09_Outdoor`, the camera moved between Manual captures): an unchanged capture differed in 3 of 12 separate launches, each time on whole landscape components — at a moment that varies from run to run a component starts writing its own motion vector, and the flow there is then the camera's rotation alone. Pixels whose velocity comes from camera reprojection (static meshes, sky) were the same in every launch. The cause is not established. A capture that must be repeatable keeps such primitives out of the flow sensor's view — for landscape, `ShowFlagSettings: [{"ShowFlagName": "Landscape", "Enabled": false}]` on the sensor (the flow sensor then sees what is behind the landscape).
- **Flow is cut at `MaxFlow`** — ±`MaxFlow × ImageWidth` px in `dx`, ±`MaxFlow × ImageHeight` px in `dy`, each axis on its own. A camera rotation of 30° at a 60° field of view is already half the image. A pixel whose readback is not a number stays NaN in the EXR and the `.flo`, is black in the colorized image, and is left out of `max_flow_magnitude_px`.
- **Flow is floored, with a dead zone — it is not rounded.** With `q = MaxFlow × image size / 1024` pixels (the width for `dx`, the height for `dy`):
  - flow to the **right or upward** reads the multiple of `q` just BELOW its true size, so anything under `q` reads exactly 0;
  - flow to the **left or downward** reads the multiple of `q / 2` just BEYOND its true size (finer still past half of `MaxFlow`), so any such motion at all reads at least `q / 2`.

  At 164 px and `MaxFlow` 0.5, `q` = 0.08 px. **At 1920 px and the default `MaxFlow`, `q` = 0.94 px: rightward flow under 0.94 px reads 0**, and leftward flow of any size reads at least 0.47 px. Where it comes from: the material adds a bias of 0.5 to the scaled velocity and writes it to a half-float (RGBA16f) render target; a half float has a 10-bit mantissa, so between 0.5 and 1 its values are 1/2048 apart — `q` pixels after the decode — and half that between 0.25 and 0.5; and the GPU converts the shader's float32 to float16 by rounding toward zero (Direct3D 11.3 Functional Specification, 3.2.2), not to nearest. Measured against a pure camera rotation at 164 × 124: every recorded value was the half float just below the pinhole model's, the `dx` error −0.08 … 0 px and the `dy` error 0 … +0.06 px. Lower `MaxFlow` for a finer `q`. An encoding without the bias would not have the dead zone; it needs the material changed (`DEBT:` at `UOpticalFlowSensor::DecodeFlowPixels`).
- **An object teleported between Manual captures has zero flow**: the scene's previous transform has caught up with the actor before the capture renders. A camera moved between captures does show — the sensor's view keeps the previous capture's view.
- **The first frame of a session is a warm-up** (all zero): there is no previous frame.
