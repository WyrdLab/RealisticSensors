# Inertial Mearuement Unit (IMU) Sensor

Simulated Inertial Measurement (IMU) Unit providing 6-DOF accelerometer and gyroscope readings. Computes linear acceleration and angular velocity from component transform via finite differencing, outputs in sensor body frame.

## Post Data Analysis
**As a first step to analyzing the sensor data, use the specific sensor python workflow -> See the RealisticSensorsForge repo (rsforge CLI)**

## Setup

Add `IMUSensor` component to any actor. Attach it where the IMU would physically be mounted — the sensor reads its own component transform, so placement matters for body-frame readings.

For a multi-sensor rig, attach the IMU as a sibling to camera sensors under a shared parent component. The IMU will report motion of its specific mounting point.

## Configuration

| Property | Default | Description |
|----------|---------|-------------|
| `Config.bIncludeGravity` | true | Include gravity in accelerometer output. When true, a stationary sensor reads +9.81 m/s² upward (matching real IMU behavior). |
| `Config.GravityMagnitude` | 9.80665 | Gravity in m/s². Standard value. Adjust for other planets or custom scenarios. |
| `Config.AccelerometerNoise` | (off) | Gaussian white noise + constant bias for accelerometer. |
| `Config.GyroscopeNoise` | (off) | Gaussian white noise + constant bias for gyroscope. |
| `Config.NoiseSeed` | 12345 | Seed of the sensor's white-noise stream (both models). |
| `FlushInterval` | 100 | Write CSV to disk every N frames. 0 = write only at a session's end or at shutdown. A synchronous capture (a Manual session's `capture`, or `bSynchronousCapture` on the owner) writes its row at once, whatever this says. |

### Noise Model

Each axis independently receives:
- **WhiteNoiseSigma**: Gaussian noise (σ) added per sample. Units match the channel (m/s² for accel, rad/s for gyro).
- **ConstantBias**: Fixed offset simulating manufacturing bias. Persists across all samples.

Set both to zero (default) for ideal/ground-truth output.

The white noise is drawn from the sensor's own stream, seeded from `Config.NoiseSeed` at `InitializeSensor()` and again at every session start: a session's noise depends only on the seed and the session's samples, so two runs with the same seed and the same motion write the same values. The seed in force is `imu_config.noise_seed` in `sensor_config.json`. Give two IMUs different seeds if their noise must not be correlated.

## Units

| Channel | Units | Frame |
|---------|-------|-------|
| Accelerometer | m/s² | Sensor body (local) |
| Gyroscope | rad/s | Sensor body (local) |
| Capture time (`capture_start_ns`, `capture_end_ns`) | nanoseconds, world time | — |

UE5 centimeters are converted to meters internally. All readings are in the sensor's local coordinate frame, matching real IMU convention.

## Output

### CSV (`imu_data.csv`)
Primary ML output. One row per frame, written incrementally via periodic flush. Each row is the
finite difference over the window `[capture_start_ns, capture_end_ns]` — this IMU's previous
sample to this one (ADR-0034 decision B). The first row — of the sensor and of every recording
session — has no previous sample: its window is the instant `[this, this]`. `capture_end_ns` is
the frame's render instant, the join key shared with every other sensor of the frame. The
gyroscope differences the orientations at the window's two ends; the accelerometer differences
the mean velocities of the previous window and this one over the distance between their
midpoints, `(dt_prev + dt)/2` — exact for constant acceleration, skips included. `hold` is 1 when
a second sample landed at the same world time (window `[T, T]`): no time passed, so the previous
reading is repeated.

```csv
capture_start_ns,capture_end_ns,accel_x,accel_y,accel_z,gyro_x,gyro_y,gyro_z,hold
1000000000,1000000000,0.003421,-0.001205,9.806421,0.000000,0.000000,0.000000,0
1000000000,1033333333,0.152834,-0.028451,9.812105,0.000000,0.000000,0.523599,0
```

### Per-frame JSON (`metadata/NNNNNN.json`)
Standard sensor metadata format with IMU readings:

```json
{
  "frame": 42,
  "capture_start_ns": 1366666666,
  "capture_end_ns": 1400000000,
  "accelerometer": [0.003, -0.001, 9.806],
  "gyroscope": [0.0, 0.0, 0.524],
  "warmup_complete": true,
  "hold": false
}
```

### Config (`sensor_config.json`)
Static configuration including noise parameters, units documentation, and flush interval.

`session_stats` in `sensor_config.json` carries the camera-independent keys of every sensor plus two of the IMU's
own, about the rows of `imu_data.csv`:

| Key | What it counts |
|---|---|
| `rows_written` | This session's rows that are in `imu_data.csv` (the session-end flush included). 0 when `files` is not in the sensor's sink list: there is no file. |
| `rows_dropped` | Rows that will never be in the file. The sum of: **(a)** this session's rows lost to the `MaxBufferedRows` cap while the file could not be written; **(b)** rows of an *earlier* session (or an earlier open of the same file) that were kept after a failed final write and then given up, because this session started the file again or its owner started this session in the same folder — counted here, in the session that superseded them, not in the session that emitted them; **(c)** rows the sensor could not hand over at all (a value that does not fit its column; each is also an Error in the log). |

So `frames_exported - rows_written - rows_dropped` is the number of rows still unwritten at the session's end (kept
and retried) only when (b) is 0; with rows of an earlier session in it, the difference can be negative.

### Output structure
```
BasePath/
  imu_data.csv           # Accumulated CSV (flushed every FlushInterval frames)
  metadata/000042.json   # Per-frame JSON
  sensor_config.json     # Static config + units
```

## Warmup

Finite differencing requires history:
- **Frame 0**: No derivative data. Accelerometer = gravity only, gyroscope = zero.
- **Frame 1**: Gyroscope active (1st derivative of rotation). Accelerometer = gravity only.
- **Frame 2+**: Full output (2nd derivative of position available).

The `warmup_complete` field in per-frame metadata is `false` on frames 0 and 1 and `true` from frame 2: the
first frame whose accelerometer is a real finite difference. `sensor_config.json` declares the same two leading
frames as `warmup_frames: 2`, as camera sensors declare theirs. (A second capture at the same world time is a
`hold` row and adds no sample: one among the first frames delays the first full reading by a frame, and
`warmup_complete` stays `false` until it.)

## Repeatability, and its limit

With the same `Config.NoiseSeed`, the same motion and the same windows, two sessions write the same values. "The same
windows" has a limit: a capture time is the world clock truncated to whole nanoseconds, and a window is the
difference of two of them, so the same nominal step comes out one nanosecond longer or shorter depending on the
session's absolute start time. A **static** IMU is unaffected (gravity and zero, whatever the window). A **moving**
IMU divides a displacement by that window, so its accelerations and angular rates can differ in the last printed
digits between two runs that started at different world times. Compare captures of a moving IMU with a tolerance,
not byte for byte; a byte-for-byte reference keeps the IMU's host static (RS ADR-0040, amendment).

## Reading Data (Python)

```python
import pandas as pd

imu = pd.read_csv("imu_data.csv")

# Accelerometer columns
accel = imu[["accel_x", "accel_y", "accel_z"]].values  # (N, 3) m/s²

# Gyroscope columns
gyro = imu[["gyro_x", "gyro_y", "gyro_z"]].values  # (N, 3) rad/s

# Capture time: each row spans [capture_start_ns, capture_end_ns]; join on capture_end_ns
t_end = imu["capture_end_ns"].values  # nanoseconds, world time
dt = (imu["capture_end_ns"] - imu["capture_start_ns"]).values * 1e-9  # the window each row differences over
```

## Validation

| Scenario | Expected Accelerometer | Expected Gyroscope |
|---|---|---|
| Stationary, Z-up | (0, 0, ~9.81) | (0, 0, 0) |
| Stationary, tilted 45° | Gravity split across axes | (0, 0, 0) |
| Pure translation (constant velocity) | Gravity only (no acceleration) | (0, 0, 0) |
| Pure translation (accelerating) | Gravity + motion acceleration | (0, 0, 0) |
| Pure yaw rotation | Gravity (may shift axes) | (0, 0, ω) where ω = angular speed |
| Gravity disabled, stationary | (0, 0, 0) | (0, 0, 0) |