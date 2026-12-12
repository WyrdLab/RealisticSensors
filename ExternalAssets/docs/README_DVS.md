# DVS (Dynamic Vision Sensor) Simulation

## Overview

Simulates event cameras, which output asynchronous per-pixel brightness-change
events instead of frames [6]. Each pixel independently fires when its
log-luminance departs from the value it last reported by more than a contrast
threshold.

This file is the reference description of the implementation — it is written to
be quotable in papers and is checked against the code, not against itself. The
authoritative sources are `Source/RealisticSensors/{Public,Private}/CameraSensors/DVS/`
and `Shaders/Private/DVSComputeShader.usf`.

## Post Data Analysis
**As a first step to analyzing the sensor data, use the specific sensor python workflow -> See the RealisticSensorsForge repo (rsforge CLI)**

## Capture source

`UDVSSensor` derives from `UCameraSensorBase` (a `USceneCaptureComponent2D`) and
forces an `RTF_RGBA32f` render target. The default capture source is
`SCS_SceneColorHDR`: linear, pre-tone-map radiance with no exposure applied ever,
so the differencer sees scene luminance rather than an auto-exposed image. The
sensor bypasses the base class's async readback and runs its own GPU pipeline.

See **Optical mode** below for the opt-in `SCS_FinalColorHDR` path.

## Algorithm

ESIM-style temporal contrast [1], with the per-pixel reset-to-threshold behaviour
of the physical DVS pixel [2].

```
Y      = Rec.709 luminance of the texel       (always: the sensor forces RTF_RGBA32f)
L(t)   = ln(epsilon + Y(t))                   // log-luminance, epsilon models dark current
dL     = L(t) - L_ref[pixel]                  // vs. this pixel's last reported value
C      = threshold for sign(dL)               // see Threshold mismatch
if |dL| >= C:
    N          = min( floor(|dL| / C), 10 )   // events this pixel owes, capped at 10/frame
    L_ref     += N * C * sign(dL)             // advance the reference, do not reset to L(t)
    schedule N events of polarity sign(dL)    // timestamps: see Sub-frame timestamps
                                              // NOTE: the refractory filter may drop
                                              // some of the N -- see below
```

The first frame after initialisation only seeds `L_ref` and emits no events.

Polarity is encoded `1 = ON` (brighter) / `0 = OFF` (darker), matching CARLA, ROS
and the common academic datasets.

The shader and `DVSMath::RGBToLuminance` (used by the diagnostic log) branch on whether
the render target is a float format; the CPU generator's own `ColorToLuminance` is
unconditionally Rec. 709. Since the DVS sensor forces `RTF_RGBA32f`, all three take the
Rec. 709 path — the Rec. 601 branch exists for gamma-encoded LDR targets and is
unreachable here.

The CPU log-luminance math lives in `DVSMath::ComputeLogLuminance` and **must** stay
in sync with `ComputeLogLuminance()` / `RGBToLuminance()` in `DVSComputeShader.usf` —
the diagnostic log and the shader otherwise disagree about what the sensor saw.

## Threshold mismatch

Manufacturing variation between pixel comparators [3, 4] is modelled as a fixed
per-pixel offset drawn once at initialisation:

```
m[pixel] ~ N(0, 1)                            // sampled once, from ThresholdMismatchSeed
C[pixel] = max(0.01, C_base + sigma * m[pixel])
```

`m` is fixed for the life of the sensor — it is fixed pattern noise, not per-frame
noise. Both backends use the same formula and the same seeded values; the CPU path
additionally short-circuits to `C_base` when sigma = 0, which is a pure optimisation
(the shader always reads the buffer and reaches the same number).

Two properties worth stating explicitly if you model mismatch in a paper:

- Sigma is per-polarity (`SigmaPositive` / `SigmaNegative`), but **`m` is one draw per
  pixel shared by both polarities**, so a pixel's ON and OFF threshold deviations are
  perfectly correlated. v2e [3] draws them independently.
- The `max(0.01, ...)` floor truncates the Gaussian's left tail. At the shipped preset
  values (C ≈ 0.12–0.20, sigma ≈ 0.03–0.04) truncation is ~4 sigma out and negligible,
  but it is not negligible for large sigma with a small base threshold.

## Refractory period

`RefractoryPeriodNs` (default 1 ms) is the minimum interval between two events at
the same pixel. Event emission for a pixel starts no earlier than
`EffectiveStart = max(frame_start, last_event_ts + RefractoryPeriodNs)`; if that already
exceeds the frame end, the pixel emits nothing this frame even though its threshold was
crossed.

**The filter is applied per event, not just per pixel, and the reference is advanced
regardless.** Each of the `N` scheduled events is emitted only if its timestamp clears
the running refractory deadline, which re-arms after every emission — but `L_ref` has
already moved by the full `N * C`. When the refractory period is a significant fraction
of the frame interval, the sensor therefore reports fewer events than the contrast
change implies. Worked case: a 500 fps capture (2 ms frames) with the default 1 ms
refractory admits at most ~2 of a pixel's `N` events per frame, so a pixel owing N = 10
under-reports by 5x. Set `RefractoryPeriodNs` well below the frame interval, or account
for the clipping, before quoting event rates as a contrast measurement.

## Sub-frame timestamps

The renderer is frame-based, the sensor is not: the `N` events a pixel owes within one
frame interval are distributed across it. All three modes are implemented in **both**
backends.

The interval used is `[EffectiveStart, t_end]`, i.e. the frame interval clipped by the
pixel's refractory deadline (see above) — **not** the raw frame interval. For a pixel
that has been quiet longer than the refractory period the two coincide.

| Mode | Placement of event k (0-based, of N) | Source |
|------|--------------------------------------|--------|
| **Uniform** | `t = k / (N-1)` of the interval; midpoint if N = 1. Events touch both boundaries — the last one lands exactly on `t_end`, which is the next frame's start. | Simple linear |
| **RateBased** *(default)* | `t = (k+1) / (N+1)` — the (N+1)-quantiles of the interval. Events never touch the boundaries. | ESIM-style [1] |
| **Stochastic** | Inter-event gaps `tau ~ InverseGaussian(mu, lambda)`, accumulated and clamped to the interval, with `mu = span/(N+1)`, `sigma = SigmaTimestamp * mu`, `lambda = mu^3 / sigma^2`. Sampled by Michael–Schucany–Haas. | DVS-Voltmeter [5] |

Stochastic mode models event timing as the first-passage time of Brownian motion
with drift. With `SigmaTimestamp = 0` it collapses exactly to RateBased.

**RateBased is an equal-spacing approximation, not an exact crossing-time solve.** Under
a linear intensity ramp the true k-th threshold crossing is at `t_k = (k*C / |dL|) * span`;
the code uses `(k+1)/(N+1)` with `N = floor(|dL|/C)`, and since `|dL|/C` lies in
`[N, N+1)` the placement is always slightly early (e.g. `|dL| = 1.4C` gives N = 1, true
crossing at 0.71 of the interval, emitted at 0.50). It follows ESIM's rate-based intent
[1] and is materially better than Uniform, but do not describe it as reproducing exact
ESIM crossing times.

Timestamps are integer nanoseconds on **world time**, the same clock every other
sensor in the plugin timestamps against, so event streams align with RGB, depth,
LiDAR and IMU without post-hoc registration.

## Traversal pattern

`TraversalPattern` sets the order in which pixels are visited (RowMajor default;
ColumnMajor, RandomShuffle, SpiralOutward, SpiralInward, Custom). It affects the
order of events *within* a batch and, when `MaxEventsPerFrame` is hit, **which**
pixels are truncated — row-major truncation biases against the bottom of the image,
random shuffle spreads the loss.

**Truncation is not order-only, and the two backends differ under it.** The CPU generator
abandons its traversal loop once the cap is reached, so pixels it never visited keep a
stale `L_ref` and fire a larger burst on the following frame. The shader advances every
pixel's reference unconditionally, before the host-side cap is applied, so the GPU path
does not carry that debt forward. On a frame that hits `MaxEventsPerFrame`, CPU and GPU
therefore produce different event streams from that frame onward. Keep the cap above the
scene's real event rate if the two backends are meant to be comparable.

## Backends and pipeline latency

```
UDVSSensor
    │  (FDVSGeneratorFactory, EDVSProcessingMode: CPU / GPU / Auto)
    ├── FDVSEventGenerator_CPU  — synchronous, same-frame results, reference path
    └── FDVSEventGenerator_GPU  — DVSComputeShader.usf + async readback
```

The compute shader (16×16 thread groups) does the per-pixel comparison and reference
update on the GPU and writes one packed word per pixel — `[31:16] reserved, [15:8]
polarity, [7:0] event count`, polarity `255` meaning "no events". The CPU then
assembles events from that image, applying traversal order, sub-frame timestamps,
the refractory filter and the per-frame event cap. `Auto` picks GPU where compute
shaders are supported and falls back to CPU otherwise.

Readback is asynchronous by default: the GPU generator's events, the CPU generator's input
frame and the source RGB are read back without the capture waiting for the GPU, and are
computed and emitted in frame order 1–4 captures later; a frame's batch is exported after its
source RGB, so its metadata lists it. Each frame keeps its capture's per-frame settings —
thresholds, sigmas, log epsilon, refractory period, event cap, timestamp mode, sigma, seeding and a
PerFrame seed — whatever `SetThresholds` / `SetConfig` set before it is computed. A `configure_sensor` write of
these keys in mid-session does NOT reach the running generator: `sensor_config.json` and the diagnostic CSV then
state the new value while the events keep the old one (known defect). Not per
frame: the traversal order, the threshold-mismatch map (CPU; the GPU generator uploads a new one at
its next dispatch, so there it applies from the next capture) and a Global timestamp stream. A
change of pattern, mismatch seed or Global timestamp seed applies from the change in COMPUTE order,
so with Async readback it also reaches the frames captured before it and not yet computed (up to 7
CPU, 4 GPU); after a synchronous capture (everything computed in it) it applies from the next one.
What a frame's EXPORT reads of the sensor is also copied at its capture: its `Outputs` (which files,
in which folders and formats), the visualization palette (`PositiveColor`, `NegativeColor`,
`BackgroundColor`), its sink list and export folder, the frame-metadata switch and folder, its camera
and, in Optical mode, its optics. A change made while a frame is in flight applies from the frame
captured after it, to that frame's source RGB, event files, visualization and metadata alike (until
2026-11-13 they read these when the source RGB landed and when the batch came back). The live view
(`bEnableVisualizationRT`) shows the sensor as it is. A frame with no capture-time copy is not
exported: an Error names the sensor and the frame, once for its source RGB (when it has one to emit)
and once for its batch. Until 2026-11-13 the source RGB and the CPU
generator's input were read inside every capture (a game-thread wait for the whole GPU), so the
CPU generator's events came out in their own capture; with Async they now come 1–4 captures
later. Each queue has a limit: the GPU generator 4 readbacks in flight, the CPU generator 7
queued frames, the source RGB 7. A capture that reaches one WAITS — every capture, an empty window
(a second capture at one world instant, a paused world) included: until 2026-11-13 the CPU
generator queued empty windows behind a frame still in flight without limit — up to 5 s — the GPU generator
for its oldest readback, the CPU generator and the source RGB for everything queued — where
until 2026-11-13 the oldest frame was dropped at once; what still has not landed then is given
up and counted (below). Memory at 1024×1024: an in-flight CPU input or source RGB frame holds
16 MiB (RGBA32f) and needs another 16 MiB while it is copied out (about 32 MiB at its peak); a GPU
events readback holds 4 MiB. `EDVSReadbackMode::Blocking` gives zero latency at
the cost of a pipeline stall and is intended for offline captures; the events are the same in
either mode. With `bEnableDiagnosticLog` the source RGB is read inside the capture (the
diagnostic reads the frame there anyway).

**Where the work runs** (since 2026-11-14, testbed perf 3d step 6). The DVS's per-pixel work runs
on the camera base's frame worker, a pool of threads the plugin owns (`rs.FrameWorker.Threads`),
one frame step at a time in the order it was handed over. Per frame the game thread only polls the
readbacks (the source RGB's landed bytes are handed over unconverted), makes the hold and order
decisions (a batch waits for its source RGB; a source RGB is given up as before), takes the frame's
capture-time settings and hands over two steps, the source RGB and then the batch. The worker
reads the source RGB (since 2026-11-15 an RGBA32f frame, the queue's format, where it landed, without
a copy; an RGBA16f one widened), computes its auto-exposure and tonemaps it (each frame from its own pixels:
no exposure carries from one frame to the next), paints the event visualization, counts the batch's
events and makes its records; the event files stay deferred, encoded by the file sink's export pool.
The game thread hands the finished records to the sinks at the start of the sensor's next capture
(or where the worker is flushed: a synchronous capture, a session start or end, an export-path
change, `SetFrameCounter`, `FlushPendingEvents`, teardown), in the order it handed the steps over,
which is the order the records were emitted in before: each frame's source RGB before its batch's
records (event files and visualization in the order of `Outputs`), then its metadata. The worker
holds at most 8 steps handed over and not yet delivered (four frames' worth); a step handed over
past that makes the game thread wait for the oldest step and deliver it first, so the capture slows
and nothing is lost. So a frame's
files reach the sinks one capture later than before; their bytes are the same. A batch counts as
exported (`frames_exported`, `GetLastBatch`, `GetDVSStats`' exported counts) when it is handed
over, as before. Still on the game thread: the generators (the CPU generator's event computation
and the GPU generator's own readback and event assembly), and, with the diagnostic log on, its
blocking read and its per-pixel statistics.

**Falling behind: the session's backlog policy** (since 2026-11-14, testbed perf 3d step 7; the
plugin README, "Falling behind: wait or drop"). Under `"wait"`, the default, every limit above
waits as described, and the waits are counted in `session_stats`: `generator_waits` /
`generator_wait_ms` (the generator's queue: the GPU generator's 4 readbacks, the CPU generator's
7 frames), `source_rgb_waits` / `source_rgb_wait_ms` (the source RGB's 7 in flight), and the frame
worker's `frame_worker_waits` / `frame_worker_wait_ms`; the times are wall time and depend on the
machine's load. Under `"drop"` the rule is: a frame the generator has TAKEN is always delivered
whole; only a frame not yet taken is dropped; and what is taken and not yet handed to the worker is
bounded. An asynchronous capture whose frame would wait drops its WHOLE frame before the generator
takes it: no source RGB, no batch, no metadata, the number skipped, its capture-time copy released,
counted in `frames_dropped_by_policy`. It would wait when, after what has landed is handed over and
what has finished is delivered, the frame worker has no room for the frame's own steps (two with a
SourceRGB output, else one); when the frames taken and not yet handed over (the generator's, ready
or not, and the batches held for their source RGB) would exceed 8 with it (that bound keeps every
such frame's capture-time copy inside stores of 16, and the generator's lists at 8 frames: both
generators' own limits count only frames not yet ready); when the generator's queue is at its
limit; or when its source RGB would be the seventh in flight. A frame already taken is never
dropped: its later steps are handed to the worker only as far as it has room once its finished
steps are delivered, and the rest wait, in order, for a later capture, so the capture does not
wait for the worker; the flush points (a synchronous capture, the session end, ...) still wait. A
synchronous capture never drops.

What a drop does to the events. The generator never saw the dropped render, so its brightness
reference is still the last frame it took, and the next frame's window is `[that frame's render,
its own render]`, which covers the dropped frame's time (the rule that a window starts only where
the generator consumed a render, as after a failed pixel copy). What is guaranteed: no time window
is lost, and that next frame's events are the change from the last frame the generator took,
spread over the wider window. The stream is NOT in general the one a session without the drop
would write. Its event COUNT across the gap, and the brightness reference after it (so the frames
after it, up to float rounding), equal the session without the drop only when every pixel changes
monotonically across the gap, the refractory period suppresses none of the gap's events, neither
cap is reached (10 events per pixel per frame, `MaxEventsPerFrame`), and the timestamps are not a
Global stochastic stream (whose draws then fall on other events): the reference moves by whole
thresholds and keeps the remainder. A pixel that brightens and dims back inside the gap loses
those events and leaves another reference, as a slower capture would; the refractory times after
the gap differ too.

A **synchronous capture** — a Manual session's `capture`, or `bSynchronousCapture` on the
world subsystem or the sensor's controller — is delivered inside the capture whatever
`ReadbackMode` says: the sensor asks the generator to read that frame back on the blocking
path, waits for everything the generator holds, and exports it in frame order (that frame,
and any earlier asynchronous frame still in flight) before the capture returns. Its files are
queued exports like every other file; the capture's flush lands them. An asynchronous capture
is unchanged. A session start resets the generator, so a session's first frame only takes the
brightness reference and carries no events, whatever the previous session last saw.

A frame the generator loses is named in `sensor_config.json` `session_stats`, under keys of
the generator's own:

| Key | Meaning |
|-----|---------|
| `generator_frames_dropped_incomplete` | frames whose events were lost: a readback still not landed after a 5 s wait (a full queue, a synchronous capture's or the session end's flush), or one that could not be locked or copied — both generators count these the same — and frames whose events were made but discarded unexported (a generator rebuilt or flushed while it held them, landed or in flight) |
| `generator_request_limit` | the generator's in-flight limit (GPU: 4; CPU: 7 with Async readback, 0 with Blocking, where it computes each frame in the capture — it was 0 in every mode until 2026-11-13) |
| `generator_waits`, `generator_wait_ms` | since 2026-11-14: the captures that waited for room in the generator's queue at that limit, and the wall time of those waits (timing-dependent) |
| `source_rgb_waits`, `source_rgb_wait_ms` | since 2026-11-14: the captures that waited for the source RGB in flight (7), and their wall time (timing-dependent) |
| `frames_dropped_by_policy` | since 2026-11-14: frames dropped whole under the session's backlog policy `"drop"` (above); 0 under `"wait"`. Not a loss: not in `frames_unaccounted`, not the LOST DATA line |

With Async readback, a SourceRGB output and no diagnostic log, the source RGB is a channel of the
frame, `session_stats.channels.source_rgb` (written whenever a loss was counted too), with a camera
channel's keys: `exported_without` (frames exported without their source RGB), `missed` (its queue
no longer held it), `timed_out` (not landed after the 5 s wait) and `copy_failed`. A frame is
counted there when it is EXPORTED without its source RGB, once; a frame never exported is the
generator's loss (`generator_frames_dropped_incomplete`) only. A session with such a loss ends
with the "LOST DATA" Warning. Such a frame's metadata carries `dvs_stats.source_rgb_lost: true`
(absent on every other frame) and lists no `rgb/` file.

The camera keys `frames_dropped_overflow`, `frames_dropped_incomplete`, `queue_capacity` and
`queues` describe readback queues, which a DVS frame does not use: on a DVS they are 0 / empty
and say nothing about the generator. `frames_unaccounted` is left for a loss with no known
reason (a readback the session-end flush timed out on), so a DVS session is whole when
`frames_unaccounted` and `generator_frames_dropped_incomplete` are 0. (Until 2026-11-14 a
`generator_frames_dropped_overflow` key was written beside it: frames dropped at once at the
generator's limit, always 0 since 2026-11-13, when a full queue began to wait. It is gone; a reader
of an older capture can ignore it.)

The `pipeline_latency_frames` field in the per-frame metadata is **measured per frame**: how
many captures after its own the frame's batch was handed over by the generator — measured then,
on the game thread, not when the frame's files reach the sinks a capture later (since
2026-11-14). 0 = inside its own capture — a
synchronous capture, Blocking readback. With asynchronous readback it is whatever the
readbacks took (1–4, mostly 2; before 2026-11-13 the source RGB's blocking read made it mostly
0–2) and so is not the same from run to run;
a frame the session-end drain exported counts the captures that came after it (0 for the
session's last frame). Until 2026-10-05 it was the generator's nominal constant (2 for GPU
Async, else 0), which read 2 for a frame delivered inside its capture. `GetPipelineLatency()`
still returns the nominal value: 0 with Blocking; with Async, GPU 3 (2 until 2026-11-13: the copy
out of a landed readback is now a render command of its own) and CPU 3 (0 until 2026-11-13).

When the CPU generator loses a frame's readback, the next frame's events are placed from the last
frame it computed (whose image is still its reference), so that frame's batch window, and its
metadata's `capture_start_ns`, start one frame earlier than its capture's; its source RGB record
keeps the capture's own window.

### Capture-time metadata (invariant)

Because of that latency, **every timing and pose field on `FDVSEventBatch` is the
value at capture, not at delivery**: `CaptureStartNs`, `CaptureEndNs`,
`CaptureWorldTime`, and `CaptureTransform` all ride with the frame through the
readback queue. Exported metadata must use these, never the component's live
transform. Optical-mode focus/f-stop are carried the same way, with the rest of what the
frame's export reads (its outputs, palette, sinks, folder and camera: above). This matches CARLA's
timing model [7], where sensor data carries the state at generation, not delivery.

## Optical mode (depth of field)

`Config.InputMode = Optical` switches the DVS tap from `SCS_SceneColorHDR` (linear
radiance, no lens — the default, unchanged) to `SCS_FinalColorHDR` with fully locked
exposure: manual auto-exposure method, no adaptation, physical-camera exposure off, and
tone curve, local exposure, colour grading, bloom, vignette **and motion blur** disabled.
(Motion blur is engine-forced off for 2D scene captures anyway; it is pinned here so the
same recipe holds for cube captures. Worth stating in a defocus paper: optical mode
contributes no motion blur.) Post-process optics then reach the
differencer — sweeping `PostProcessSettings.DepthOfFieldFocalDistance` (cm) over a
*static* scene produces events, as a real event camera behind a lens does, which is
what makes event-rate autofocus and depth-from-defocus workflows [8] reproducible in
simulation.

Log-differencing is invariant to a constant exposure scale
(`ln(k·L2) − ln(k·L1) = ln(L2/L1)`), so calibrated thresholds carry over unchanged;
`Config.OpticalExposureBiasEV` only has to keep the scene out of clipping and away
from the `LogEpsilon` floor (start negative for sunlit scenes — manual EV0 clips them).

`DepthOfFieldFstop` defaults to 1.4 and `DepthOfFieldSensorWidth` is stamped from the
sensor preset's physical width when one is assigned. Per-frame metadata gains an
`optics: {focus_distance, fstop}` block carrying the capture-time values.

`InputMode` is applied at `InitializeSensor()`; changing it afterwards logs once and
is ignored until re-init.

Acceptance: the testbed's stage `D00_FocusSweep` (its `test.py`, checks D1–D4: a quiet baseline, then a
focus sweep through `configure_sensor` that fires events with pixel signal and no DC shift, and per-frame
optics that track it), run in both modes by the testbed's staircase. The testbed's `stages/render_api_configs/render_config_DVSFocusSweep.json`
drives the same sweep with keyframes; no lane checks that render.
Design: `EDVSInputMode` in `Source/RealisticSensors/Public/CameraSensors/DVS/DVSTypes.h`.

## Key parameters

| Parameter | Description | Default |
|-----------|-------------|---------|
| `PositiveThreshold` | ON threshold C+ (log domain) | 0.3 |
| `NegativeThreshold` | OFF threshold C− (log domain) | 0.3 |
| `SigmaPositive` / `SigmaNegative` | Per-pixel threshold mismatch sigma; 0 = uniform | 0.0 |
| `LogEpsilon` | Log offset, models dark current | 0.001 |
| `bUseLogIntensity` | Use `ln(eps + Y)`; false = raw luminance differencing | true |
| `RefractoryPeriodNs` | Minimum interval between events at one pixel | 1 ms |
| `MaxEventsPerFrame` | Per-frame event cap (−1 = unlimited) | 1 000 000 |
| `TimestampMode` | Uniform / RateBased / Stochastic | **RateBased** |
| `SigmaTimestamp` | Temporal jitter (Stochastic only) | 0.2 |
| `TimestampSeeding` | Global / PerFrame / Random | PerFrame |
| `TraversalPattern` | Pixel visit order (see above) | RowMajor |
| `ProcessingMode` | CPU / GPU / Auto | Auto |
| `ReadbackMode` | Async / Blocking | Async |
| `InputMode` | Radiance / Optical | Radiance |
| `bEnableDiagnosticLog` | Per-frame ΔL statistics CSV | false |

## Random seeds

| Seed | Purpose |
|------|---------|
| `ThresholdMismatchSeed` | Per-pixel threshold offsets (drawn once at init) |
| `TimestampSeed` | Stochastic timestamp jitter (per-event) |
| `PatternSeed` | RandomShuffle traversal order |

`TimestampSeeding` controls how `TimestampSeed` is applied: `PerFrame` (recommended)
reseeds with `TimestampSeed + FrameNumber` so each frame is independently
reproducible; `Global` runs one coupled sequence for the whole capture; `Random`
seeds from the system clock and is not reproducible.

## Hardware presets

`UDVSSensorPreset` data assets in `Content/SensorPresets/CameraSensors/DVS/`. Datasheet
contrast sensitivity `s` (%) converts to a log-domain threshold as `C = ln(1 + s/100)`;
where two pixel-response percentiles are published, sigma follows from the spread,
`sigma = (ln(1 + s_999/100) − ln(1 + s_50/100)) / 3.09`.

| Preset | Resolution | Pixel pitch | C+ | C− | sigma | Derivation |
|--------|-----------|-------------|------|------|-------|------------|
| DAVIS 346 | 346×260 | 18.5 µm | 0.134 | 0.203 | 0.03 | 14.3 % ON / 22.5 % OFF at 50 % response. Only one percentile published, so sigma is estimated from v2e defaults [3]. |
| DVXplorer | 640×480 | 9.0 µm | 0.122 | 0.122 | 0.039 | 13 % at 50 % and 27.5 % at 99.9 % response — the same threshold at two confidence levels, not ON/OFF asymmetry. |
| DVXplorer Lite | 320×240 | 18.0 µm | 0.122 | 0.122 | 0.039 | Same pixel design as DVXplorer. |
| DVXplorer Micro | 640×480 | 9.0 µm | 0.122 | 0.122 | 0.039 | Same pixel design; S-mount (M12), focal length unset. |

Source: iniVation Product Specifications 2025-06,
https://inivation.com/wp-content/uploads/2025/06/Product-Specifications-1.pdf

`ApplyPreset()` stamps resolution, thresholds, sigma and — when the preset carries a
focal length — the camera FOV, computed from focal length and physical sensor width.
An assigned `SensorPreset` is applied at every `InitializeSensor()` (so one set through
`attach_sensor`'s config takes effect) and named in `sensor_config.json` as `preset`;
the button only previews the values in the editor. To keep hand-edited values, clear
`SensorPreset` — a stamped value edited while the preset stays assigned is overwritten
at the next init.

The fields a preset owns, and overrides at init even when the same `attach_sensor` call
passed them as config (the config is applied first, the preset when the sensor
initializes): `ImageWidth`, `ImageHeight`, `FOVAngle` (only when the preset has a focal
length), `Config.PositiveThreshold`, `Config.NegativeThreshold`, `Config.SigmaPositive`,
`Config.SigmaNegative`. `preset` in `sensor_config.json` is the preset that was applied:
one assigned after init (`configure_sensor`) is neither applied nor named until the next
init.

## Diagnostics

`bEnableDiagnosticLog = true` writes `dvs_diagnostic.csv` next to the event outputs:
`{frame, n_pixels, mean_dL, std_dL, min_dL, max_dL, pos_threshold, neg_threshold}`. Use
it to separate real per-pixel signal (high `std_dL`, near-zero `mean_dL`) from a uniform
DC shift in scene luminance (high `|mean_dL|`, modest `std_dL`), which fires every pixel
at once with identical polarity and reads as a full-image burst. Costs one synchronous
HDR readback per frame — fine offline, disable for realtime.

**The CSV's `dL` is not the algorithm's `dL`.** The diagnostic differences each frame
against the *previous frame's* log-luminance map, whereas the event generator differences
against each pixel's *reference* `L_ref`, which only moves when that pixel fires. The two
agree only for a pixel that fired last frame. A pixel drifting 0.29 below its reference
under a now-static scene contributes `dL = 0` to the CSV while the generator sees 0.29 —
so the CSV measures scene change, not accumulated contrast, and its columns must not be
compared against the thresholds as if they were the same quantity (the `pos_threshold` /
`neg_threshold` columns are recorded for context, not as a decision rule).

The first frame of each session segment caches the map and writes no row, so the row
count is frames − 1 (and resets on an export-path change).

Two known baseline-noise sources on a *static* scene:
- **Lumen GI temporal flicker** — ~1.2k events/frame at 640×480 (measured, D00_FocusSweep
  2026-07-15). `bUsingLumen = false` collapses a static baseline to zero events. **Lumen
  is on by default** (`UCameraSensorBase::bUsingLumen = true`), so this noise floor is
  present unless you opt out.
- **Scene luminance drift** — moving sun/sky or atmospheric updates. `SCS_SceneColorHDR`
  is sampled before the post-process chain, so auto-exposure is never the cause.

## Output formats

Configured per lane via `UDVSSensor::Outputs` (`FDVSOutputConfig`): a subfolder, an
output type, and for image types a format and quality.

| Type | Extension | Content |
|------|-----------|---------|
| `EventsCSV` | `.csv` | Header `x,y,t,p`, one row per event, `t` in nanoseconds |
| `EventsBinary` | `.dvs` | DVS2: 40-byte header + 13 bytes/event (see below) |
| `EventsEVT2` | `.evt2` | Prophesee EVT 2.0 [9], 32-bit little-endian words, µs timestamps. **Resolution limit: x, y ≤ 2047** — see below |
| `SourceRGB` | PNG/JPG/EXR/BMP | Tone-mapped 8-bit reference image, exported at capture time — see the caveat below |
| `Visualization` | PNG/JPG/EXR/BMP | Event frame, configurable ON/OFF/background colours (default blue/red/black) |

**Frames with zero events write no event file at all** (only `Visualization` and
`SourceRGB` lanes emit unconditionally), so event-file numbering has gaps. Consumers must
treat a missing index as an empty frame, not as a dropped one.

Per-frame JSON metadata accompanies every capture. `sensor_config.json` records the DVS
config — thresholds, sigmas, refractory, epsilon, processing/readback/input/timestamp
modes, `timestamp_seed`, `threshold_mismatch_seed`, and `optical_exposure_bias_ev` in
optical mode. It does **not** record `TraversalPattern`, `PatternSeed`, the custom
traversal indices, or `bGenerateEventFrame`, so a capture that hit `MaxEventsPerFrame`
under a non-default traversal cannot have its truncation pattern reconstructed from its
own metadata; record those separately if the run depends on them. each frame's metadata carries
`dvs_stats: {event_count, positive_events, negative_events, positive_ratio,
pipeline_latency_frames, capture_start_ns, capture_end_ns, capture_world_time}` plus
the capture-time pose, and `optics` in optical mode.

**`SourceRGB` is a human reference, not radiance.** The HDR capture is converted with
per-frame auto-exposure, Reinhard tone mapping, a 1/2.2 gamma and 8-bit quantisation
(`FPixelProcessingUtils::ExtractRGBFromHDR`, called with exposure 0 = auto). Two
consequences: frames are **not photometrically comparable across a sequence**, because
each one is scaled by its own auto-exposure; and selecting EXR for a `SourceRGB` lane
yields an EXR containing 8-bit tone-mapped data, not scene radiance. Do not use
`SourceRGB` as the intensity ground truth in an event-reconstruction comparison — capture
an RGB lane from a separate camera sensor for that and decode its sRGB first (ADR-0056), or an EXR lane from
one with an HDR `CaptureSource` (`SCS_FinalColorHDR`).

**DVS2 binary layout** (little-endian, matches the host):

```
offset  size  field
  0      4    magic 'D','V','S','2'
  4      8    int64  frame number
 12      8    int64  capture_start_ns
 20      8    int64  capture_end_ns
 28      4    int32  image width
 32      4    int32  image height
 36      4    int32  event count
 40    13*N   events: uint16 x, uint16 y, int64 t_ns, uint8 polarity
```

**EVT2** allots 11 bits each to x and y, so **coordinates above 2047 are silently masked,
not rejected** (`DVSEvt2Encoder.h`): a 4096-wide sensor would export x = 2050 as x = 2
with no warning. Use CSV or DVS2 above 2048 px. It packs each change-detection event into
one 32-bit word with the low 6 bits of a **microsecond** timestamp, emitting a separate `EVT_TIME_HIGH` word whenever the
high 28 bits change. Events are therefore stable-sorted by timestamp before encoding:
time-sorted input costs exactly 4.0 bytes/event, pixel-sorted input 7.9 (measured,
640×480, 86 751 events). The decoder lives in RealisticSensorsForge
(`src/rsforge/dvs/io/codecs/prophesee_evt2.py`) — this is half of a cross-repo format
contract, pinned by golden vectors in `DVSEvt2EncoderTests.cpp` that were generated by
the Python side. Change the packing here and regenerate them there, never the reverse.

## Paper description

A ready-to-quote description of the implementation, keyed to the reference list below.

Before quoting, read **Refractory period**, **Sub-frame timestamps** (the RateBased
approximation note), **Traversal pattern** (CPU/GPU divergence under truncation),
**Diagnostics** (the CSV's `dL` is a frame-to-frame delta, not the reference delta) and
the `SourceRGB` caveat under **Output formats**. Each records a limitation that a paper
should not claim away.

### Short form (~200 words)

For a paper where the event camera is one subsection of a data-generation section and the
detail below would crowd it out. Used by a consumer project's paper draft on event-camera data
generation.

> Event, or dynamic vision, sensors report asynchronous per-pixel brightness changes rather
> than frames [6]. The simulated sensor renders the scene into a floating-point HDR target,
> taken before tone mapping so that no exposure adaptation contaminates the signal, and
> applies an ESIM-style temporal-contrast model [1] to successive frames: each pixel's
> luminance is converted to log intensity, compared against a reference value held from that
> pixel's last emission, and made to emit events of the corresponding polarity whenever the
> difference exceeds a contrast threshold, with the reference advanced by one threshold per
> event as in the physical pixel [2]. Two effects of real hardware are modelled explicitly —
> a fixed per-pixel threshold offset representing comparator mismatch [3, 4], and a
> refractory period limiting how often a pixel may fire — and because the renderer is
> frame-based while the sensor is not, the events a pixel owes within a frame interval are
> distributed in sub-frame time, either by rate-based placement following ESIM [1] or by
> stochastic first-passage sampling following DVS-Voltmeter [5]. The model runs either on the
> CPU or as a GPU compute shader with asynchronous readback, and thresholds for the DAVIS 346
> and DVXplorer configurations used here are derived from vendor contrast-sensitivity
> specifications rather than chosen by hand.

### Long form (~350 words)

> Event-based (dynamic vision) sensing is provided by a `UDVSSensor` component that
> renders the scene through a dedicated scene-capture into a 32-bit floating-point RGBA
> target and applies an ESIM-style temporal-contrast model [1] to successive frames. The
> capture is taken from the engine's pre-tone-map linear HDR scene colour, so the
> differencer observes radiometric scene luminance rather than an auto-exposed image.
> Each pixel's Rec. 709 luminance Y is mapped to log intensity L = ln(eps + Y), with
> eps = 1e-3 standing in for dark current, and compared against a per-pixel reference
> L_ref retained from that pixel's last emission; when |L − L_ref| >= C, N = floor(|L −
> L_ref| / C) events of the corresponding polarity are scheduled (capped at ten per pixel
> per frame) and the reference is advanced by N·C·sgn(dL), reproducing the
> reset-to-threshold behaviour of the physical pixel [2]. Comparator mismatch between
> pixels is modelled as a fixed per-pixel offset C_i = max(0.01, C + sigma·m_i) with
> m_i ~ N(0,1) drawn once at initialisation from a user-set seed [3, 4], and a
> configurable refractory period (1 ms by default) enforces the minimum inter-event
> interval of a real pixel, filtering the scheduled events individually. Because the
> renderer is frame-based while the sensor is asynchronous, the events attributed to a
> pixel within one frame interval are distributed in sub-frame time by one of three
> interpolators — uniform spacing, ESIM-style rate-based placement at the (N+1)-quantiles
> of the interval [1], or stochastic first-passage times drawn from an inverse-Gaussian
> distribution following DVS-Voltmeter [5] — and every timestamp is an integer nanosecond
> value on the shared simulation clock, so event streams align exactly with the other
> sensor modalities. The model is implemented twice behind a
> common interface: a CPU reference path, and an HLSL compute shader that evaluates the
> per-pixel comparison on the GPU and returns a packed (event-count, polarity) image
> through a four-deep asynchronous read-back queue, with event assembly, refractory
> filtering and timestamping performed host-side. Since read-back introduces one to two
> frames of latency, each event batch carries the sensor pose and capture timestamp
> recorded at the instant of exposure rather than at delivery, following the convention
> used in CARLA [7]. Events are exported as CSV, as a self-describing binary frame
> format, or as Prophesee EVT 2.0 words [9], each accompanied by per-frame JSON metadata
> recording the full sensor configuration and capture-time pose. Thresholds for the
> shipped hardware presets are derived from vendor contrast-sensitivity specifications by
> C = ln(1 + s/100), giving C_ON = 0.134 and C_OFF = 0.203 for the iniVation DAVIS 346,
> and C = 0.122 with sigma = 0.039 for the DVXplorer, the latter recovered from the 50 %
> and 99.9 % pixel-response percentiles.

Optional add-on if the paper covers focus / depth-of-field work:

> An optional *optical* input mode retaps the sensor to the post-processed final-colour
> HDR buffer with exposure locked to manual and tone curve, local exposure and colour
> grading disabled, which admits the lens model — most importantly depth of field — into
> the differencer while keeping frame-to-frame differencing free of exposure adaptation.
> Because log-differencing is invariant to a constant exposure scale, the calibrated
> thresholds carry over unchanged; this makes focus-driven event workflows such as
> event-rate autofocus [8] reproducible in simulation, with the per-frame focal distance
> keyframed by the rendering pipeline and exported alongside each event batch.

## References

1. H. Rebecq, D. Gehrig, D. Scaramuzza, "ESIM: an Open Event Camera Simulator,"
   *Conference on Robot Learning (CoRL)*, 2018.
   http://rpg.ifi.uzh.ch/docs/CORL18_Rebecq.pdf
2. P. Lichtsteiner, C. Posch, T. Delbruck, "A 128×128 120 dB 15 µs Latency Asynchronous
   Temporal Contrast Vision Sensor," *IEEE Journal of Solid-State Circuits* 43(2):566–576,
   2008.
3. Y. Hu, S.-C. Liu, T. Delbruck, "v2e: From Video Frames to Realistic DVS Events,"
   *IEEE/CVF CVPRW*, pp. 1312–1321, 2021.
4. D. Joubert, A. Marcireau, N. Ralph, A. Jolley, A. van Schaik, G. Cohen, "Event Camera
   Simulator Improvements via Characterized Parameters," *Frontiers in Neuroscience*
   15:702765, 2021.
5. S. Lin, Y. Ma, Z. Guo, B. Wen, "DVS-Voltmeter: Stochastic Process-Based Event Simulator
   for Dynamic Vision Sensors," *ECCV*, pp. 578–593, 2022.
   https://www.ecva.net/papers/eccv_2022/papers_ECCV/papers/136670571.pdf
6. G. Gallego, T. Delbruck, G. Orchard, C. Bartolozzi, B. Taba, A. Censi, et al.,
   "Event-Based Vision: A Survey," *IEEE TPAMI* 44(1):154–180, 2022.
7. A. Dosovitskiy, G. Ros, F. Codevilla, A. López, V. Koltun, "CARLA: An Open Urban
   Driving Simulator," *CoRL*, 2017.
8. S. Lin, et al., "Autofocus for Event Cameras," *IEEE/CVF CVPR*, 2022.
   https://arxiv.org/abs/2203.12321
9. Prophesee, "EVT 2.0 encoding format."
   https://docs.prophesee.ai/stable/data/encoding_formats/evt2.html
10. R. Graça, B. McReynolds, T. Delbruck, "Optimal biasing and physical limits of DVS
    event noise," arXiv:2304.04019, 2023. *(background on the noise floor the mismatch
    model abstracts; not itself implemented here)*

## Code references

- [rpg_esim](https://github.com/uzh-rpg/rpg_esim) — ETH Zurich ESIM implementation
- [v2e](https://github.com/SensorsINI/v2e) — video-to-events converter
- [DVS-Voltmeter](https://github.com/Lynn0306/DVS-Voltmeter) — stochastic event simulator
- [CARLA DVS](https://github.com/carla-simulator/carla) — CARLA's DVS sensor
