# 0034 — One capture-time convention: `capture_start_ns` / `capture_end_ns` on every frame record, joined on `capture_end_ns`

> **Status (2026-09-25): Accepted — as built on an RS branch named for the thermal host project.** The owner approved the plan
> `docs/plans/2026-09-25-capture-time-fields.md` of the thermal host project with decisions A, B and C as
> recommended ("go ahead … implementation now before the demo"); the join key was corrected to
> `capture_end_ns` the same day (the thermal host project's `23885b8`, from the Forge implementation: joining on
> the start would put a DVS or IMU frame one frame early). It resolves a witness entry of the thermal
> host project (three disagreeing stamps). RS owns sensor data, so the decision lives here; the
> integration consequences (ROS topics, Forge, the Viewer, the thermal host project's tools) are that
> project's.
> `<host-evidence>` stands for the thermal host project's evidence folder.

## In plain terms

Before this ADR a frame had three clocks that disagreed. Every sensor's metadata said
`timestamp_ns` = the capture instant **plus one nominal timestep** — a time after the image was
taken. `TrackedActors` said `timestamp_ns` = the capture instant. The ROS sink stamped the capture
instant and added its own `stamp_ns`. Beside them sat `world_time` (a float32 copy of the clock,
~4 µs coarse at 40 s) and `delta_time` (the NOMINAL step, even after steps were skipped, which made
tracked-actor velocity and the IMU read high after every skip).

Now every per-frame record says two things: when the data it describes **starts** and when it
**ends**, in integer world-time nanoseconds. For an image both are the moment it was rendered. For
the two sensors whose data genuinely spans time — the event camera (brightness change since the
last render) and the IMU (a finite difference since the last sample) — the start is that previous
render or sample. The END is always this frame's render instant, so it is the same number on every
sensor and on `TrackedActors`: that is the key to join on.

## Decisions

1. **Exactly two time fields on every per-frame record, for every sensor:** `capture_start_ns` and
   `capture_end_ns` — world time (`UWorld::GetTimeSeconds`), int64 nanoseconds.
   `capture_end_ns` **defaults to `capture_start_ns`** (an instant). A sensor overrides the START,
   and only when its data genuinely spans an interval (decisions A, B below).

2. **`capture_end_ns` is THE join key.** It is this frame's render instant — identical for every
   sensor and `TrackedActors` of one frame, and NON-DECREASING through a session: two frames have
   the same end only when world time did not advance between them (a paused world, two captures
   in one tick), and the tie is broken by `frame`. A duration is `end − start`; the gap between
   frames is the difference of consecutive ends.

3. **Removed, with no aliases (pre-release):** `timestamp_ns`, `world_time`, `delta_time` from
   every sensor's per-frame metadata and from `TrackedActors`; `dvs_stats.capture_start_ns` /
   `capture_end_ns` / `capture_world_time` (the window now lives in the frame's own two fields,
   once); the IMU CSV's `timestamp_ns` column; the ROS metadata message's `stamp_ns`.
   `FrameCosts` carries no time field (it never had one). Writers never emit the old names.

4. **The same two fields everywhere:** sensor metadata JSON (`FSensorMetadataBuilder::SetCaptureTime`,
   the one call that writes `frame` + both fields — it replaces `SetFrame` + `SetTiming`),
   `TrackedActors`, the IMU CSV (`capture_start_ns,capture_end_ns,accel_x,…`), the DVS2 binary
   header (its start/end = the event window), the sink seam (`FSensorOutputRecord::CaptureStartNs`
   / `CaptureEndNs`, replacing `StampNs`), and the ROS sink: `header.stamp = capture_end_ns`,
   `/clock` = `capture_end_ns`, and the metadata message passes the sidecar's own two fields
   through verbatim.

5. **Nanoseconds, written as exact JSON integers.** The text is the decimal integer
   (`FJsonValueNumberString`, the idea the ROS plugin already used for `frame_number`), never a
   double: `SetNumberField(double)` prints `%.17g`, which turns to exponent form at 1e17 ns
   (~3.2 years of world time) and rounds any integer that is not on the double grid past 2^53.
   Readers see a plain JSON integer; Python `json` parses it as `int`.

6. **The measured interval is engine-internal.** `FSensorTimingInfo::IntervalNs` is the world time
   since the same capture source's previous capture (world subsystem or controller), MEASURED —
   a skipped timestep shows as a longer interval. It is 0 when the source has none. It drives
   `TrackedActors` velocity and the LiDAR slice; it is not written to any file. The nominal
   `DeltaTime` is gone from `FSensorTimingInfo`, and `FromWorldTime(float, float)` with it.

7. **Every session starts fresh.** A capture source's first capture of a session has no interval
   (`USensorWorldSubsystem::StartRecording` and `USensorController::StartCapturing` reset it), and
   each window sensor resets its window AND its reference state together at
   `OnRecordingSessionStarted` — so a session's first DVS / IMU window is `[this, this]` and its
   first LiDAR capture has no slice, identically in direct mode and in reattach (a takeover).

## Per-sensor semantics (as built)

| Sensor / record | `capture_start_ns` | `capture_end_ns` | Notes |
|---|---|---|---|
| Thermal, RGB (`SceneCaptureSensor`), Depth, Segmentation, Cube | the render instant | = start | Rendered once at the capture; no sensor models exposure. |
| Optical flow | the render instant | = start | Labelled an instant. Its vectors come from UE's velocity buffer (see "What would make it wrong"). |
| **DVS** (decision A) | the **previous render** this generator took | this render | Events are placed inside `[start, end]` — where the brightness change happened (before: `[this render, this + one nominal step]`, after it, overlapping the next window whenever the cadence was shorter than the step). The first render after a generator is created, and the first of every session (the reference resets with the window), has no previous one: the window is empty, `[this, this]`, and the generator only takes its reference — no events. The window start advances only when the generator CONSUMED the render (a failed pixel copy or a missing RT resource is no reference). A zero-length window later on (a paused world) yields an empty batch and leaves the reference untouched, so the change is reported in the next non-empty window. Event times are computed in integer ns (the float32 `t · span` put Uniform's last event past the end). The DVS2 header carries the same window. `UDVSSensor::PreviousRenderNs`. |
| **IMU** (decision B) | this IMU's **own previous sample** | this sample | The gyroscope differences the two orientations of exactly that window. The accelerometer is a three-sample difference: the mean velocity over the previous window and over this one, divided by the distance between the two windows' midpoints, `(dt_prev + dt)/2` — exact for constant acceleration whatever the windows are, so across a skip. Its `Prev*` state is from its own previous sample, so the window is the IMU's own, not the capture source's interval. The first sample of the sensor, and of every session, is the instant `[this, this]` (gravity only, gyro zero — the documented warmup). A second sample at the same world time is a HOLD: window `[T, T]`, the previous reading repeated, flagged `hold` (CSV column, metadata field). CSV row and metadata carry the same window. `UIMUSensor::PrevSampleNs`. |
| **LiDAR** (decision C) | the capture instant | = start | Every ray is cast at the capture instant. The slice labels (`rotation_angle_start_deg` / `_end_deg`, point count, sweep progress) are kept as DESCRIPTIVE fields, computed from the measured interval, capped at one revolution (Rotating) or `IntegrationPeriod` (NonRepetitive, SolidState) with one Warning per sensor when a longer interval is capped. With no interval (a session's first capture, or a second capture at the same world time) there is no slice: no points, no frame (as before for `dt <= 0`). **Amended 2026-10-04:** such a capture now WRITES its frame, with zero points (empty point files, `point_count` 0, a zero slice) and reports captured — "Coverage" below applied to LiDAR; the first frame is declared, `warmup_frames: 1`. |
| `TrackedActors` | the capture instant | = start | Poses are read at the capture. Velocity = displacement since the previous world capture / the MEASURED interval (zero when there is none: a session's first frame, a newly tracked actor, no world time passed). `StartRecording` rediscovers the tracked actors and resets the previous capture, so nothing carries across sessions. |
| `FrameCosts` | — | — | Profiling only; no time field. |

## Coverage

In every recording mode of a `USensorWorldSubsystem` session, every camera sensor writes a record for
**every session frame, from the session's first frame through its last** — the same frames
`TrackedActors` and the IMU write — so the join on `capture_end_ns` finds every sensor on every frame
(an idea of the thermal host project; before it, a FixedTimestep camera stream lacked its first frame and its last
three).

- **The first frame.** The first capture of a session drains the render thread and is recorded, in
  every mode. (The free-running path used to skip it; the reason was never recorded.)
- **The tail.** At session end (`OnRecordingSessionEnded`) the sensor flushes its readbacks and
  exports the frames still in flight — the ~3-frame readback tail, and the DVS generator's pending
  batches — emptying the export queue before each drained frame so the burst cannot overflow it.
  `StopRecording` then flushes the export queue before it returns; the `stop_recording` reply's
  `exports_flushed` says whether that finished in time (and a Warning is logged when it did not).
- **Warm-up is declared, not dropped.** Leading frames that are written but may be unsettled, or
  missing a channel, are declared in `sensor_config.json`: `warmup_frames` (int) and
  `warmup_channels` (`{channel: frames}`), both always present, `0` / `{}` when there is none. Both
  COUNT frames from the session's first frame (a session started at `start_frame_number` k declares
  frames k, k+1, …). The value is the session's, fixed when the session opens. Continuous numbering
  into a reused folder keeps only the LAST session's declaration there. As built:
  - thermal `1` in Material mode (stencil `0`, unmeasured): frame 0 is a warm-up transient (measured
    in the thermal host project). No `material_type` warm-up: the id pass used to land a tick late on frame 0 and be
    read as missed; the readback rendezvous (ADR-0035) now waits for it;
  - segmentation (dual-pass instance) `instance: 0` or `1`: 1 while the sensor's once-per-lifetime
    first instance render is still to come (its first session), 0 after, in every mode. (It was 2
    free-running until ADR-0035 removed the late-first-copy loss);
  - optical flow `1`: frame 0 has no previous frame for its velocity (unmeasured on disk);
  - DVS `0`: its empty first window is the design, not a warm-up;
  - RGB, depth and cube `0`, unmeasured (`TODO(rs-recorder)` at `UCameraSensorBase::ComputeWarmup`
    and in the cube's `ComputeWarmup`);
  - (2026-10-04) LiDAR `1`: a session's first capture has no interval, so its frame is written with
    zero points; IMU `2`: its first two rows are not full readings (no previous sample, then one
    velocity and so no acceleration). Declared through `USensorBase::ComputeWarmup`, the non-camera
    base's twin of the camera hook (test `RealisticSensors.CaptureTime.NonCameraWarmupDeclared`).
  Each value carries its evidence at the line that declares it. `async_warmup_frames`, which counted
  readback latency as if it were absent frames, is gone.

- **Losses are counted where the recorder can see them.** A channel a frame is exported without
  (missed / timed out / copy failed), a frame lost whole to a readback overflow or an incomplete
  required part, and what the session-end drain had to discard are counted per session in
  `sensor_config.json` `session_stats` (`final: true` once the session has ended) — ADR-0035. A loss
  no rule saw (a reroute's Reset, a resolution change, a required enqueue that never happened)
  shows only as `frames_unaccounted` = captured − exported − dropped − discarded; the session-end
  log line is a Warning whenever any of these is non-zero.

A `USensorController` session is covered the same way since 2026-09-25 (follow-ups to an idea of the
thermal host project): `StopCapturing` calls `OnRecordingSessionEnded` on every sensor it drives — the drain —
then flushes the exports, then shuts the sensors down (test
`RealisticSensors.Controller.StopCapturing.DrainsTail`). Not covered: a GPU stall longer than the readback queues can hold loses
WHOLE frames (ADR-0035): they are absent from every channel, which the coverage check sees, and
`session_stats` counts them. During a session, an export is SKIPPED when `FSensorExportUtils::MaxPendingExports` (100)
are already queued — per-tick captures that outrun the writer threads can still hit that. The
skip logs a Warning ("Export skipped - queue full") and the file is lost: a skipped channel is left
out of the frame's `output_files` (the smoke warns on a channel missing mid-session), and a skipped
metadata record is a missing frame (the smoke's coverage check fails).

## Resolution

The clock is `UWorld::TimeSeconds`, a `double` (UE 5.8 `World.h:2010`, read 2026-09-25); it is
advanced by float32 tick deltas, so its increments are float32 values while its sum is double.
`FSensorTimingInfo::WorldSecondsToNs` converts it in double and **truncates toward zero**
(`static_cast<int64>(WorldSeconds * 1e9)`); anything else that stamps world time must convert the
same way to agree at the same world time. The
resolution is therefore the double clock's: its spacing is below 1 ns until 2^22 s (~48.5 days)
and 1.9 ns at 2^53 ns (~104 days). The float32 step the old controller / standalone path took
(`FromWorldTime(float)`, spacing 3.8 µs at 32–64 s) is gone.

NOTE — what the old double writer did and did not lose (analysis; the builder test pins the new
writer, not this). A value made by ONE double multiply of the world clock is on the double grid, so
TrackedActors' old `timestamp_ns` (the capture instant) survived `SetNumberField(double)` below
1e17 ns. The old SENSOR `timestamp_ns` did not have that guarantee: it was a SUM of two int64 —
the instant plus `int64(delta_time · 1e9)` — which need not be on the double grid, so past 2^53 ns
(~104 days) the double write could round it. The old-data recovery below is therefore exact only
below ~104 days of world time. Exact integers (decision 5) keep the writer correct for any int64
(the builder test uses 2^53+1 and 1e17+1, both of which the double writer corrupted) and make the
type an integer for every reader.

## Old data (readers only)

Writers never emit the old fields. A reader of captures made before this ADR decides both fields
in ONE function per language (Forge `common/capture_reader.py`, the Viewer's `timestamps.py`),
then everything downstream uses the new names:

- new fields present → use them;
- else an OLD `TrackedActors` record (by shape: it has an `actors` key, or lives under
  `TrackedActors/`) → `capture_start_ns = capture_end_ns = timestamp_ns` (it always stamped the
  capture instant; it ALSO carries `delta_time` — do not subtract it);
- else OLD sensor metadata → `capture_start_ns = timestamp_ns − int(delta_time · 1e9)` —
  **truncation, not rounding**: RS wrote `timestamp_ns = start + static_cast<int64>(double(DeltaTime)
  · 1e9)` from a float32 `delta_time` printed `%.17g`, so the same multiply and truncation recover
  the start exactly — below ~104 days of world time, where the old double write kept the sum
  exact (see the NOTE above) — (the plan's §3 correction, from the Viewer review, on
  `M2Demo_1790327525`: `round()` is 1 ns early on 39/39 frames at 0.2 s); `capture_end_ns = start`. Old DVS and IMU frames are best-effort and flagged:
  an old DVS batch's events sit AFTER its start, and an old IMU CSV `timestamp_ns` is the capture
  instant plus one nominal step.

It logs once per capture that an old-form capture was converted.

## What would make it wrong

- **A sensor that models exposure or a rolling shutter.** The default "instant" holds only because
  no sensor integrates over time today (`SensorTimingTypes.h` used to claim an "exposure period"
  that nothing modelled). An exposure model makes that sensor's start earlier than its end, which
  this ADR already allows — its end must still be the render instant.
- **Optical flow's interval.** UE's velocity buffer holds motion since the previous ENGINE frame,
  not since the previous capture. If a consumer needs the interval the vectors span, optical flow is
  a window `[previous engine frame, this]` that is not modelled here; it stays labelled an instant.
- **Per-sensor render times inside one frame.** The join key assumes every sensor of a frame
  renders at one world time (true today: one `PerformGlobalCapture` / controller capture per frame,
  one `GetTimeSeconds()`). Per-sensor rates or staggered renders would break "`capture_end_ns`
  identical per frame" and need a separate frame instant.
- **Mixed capture sources.** The world subsystem captures at `OnWorldTickStart`, BEFORE the tick
  advances world time; a controller captures in its component tick, AFTER. A sensor on a controller
  and a sensor on the world subsystem capturing "the same frame" therefore differ by one
  `DeltaSeconds` in `capture_end_ns`, and the join key does not join them. Within one source it holds.
- **A new world restarts the clock.** "Non-decreasing" holds within a world (and so within a
  session); a re-opened map starts again near 0 (the ROS sink re-arms `/clock` for exactly this).
- **The anchor for "double clock":** UE 5.8's `UWorld::TimeSeconds` declaration. If Epic narrows
  it, the resolution section is wrong.

## Considered options

- **Join on `capture_start_ns`** (the plan's first draft) — puts every DVS and IMU frame one frame
  early, because their start is the previous render. Rejected on the Forge implementation's
  finding (the thermal host project's `23885b8`).
- **Keep `delta_time` and stamp the measured gap there** — a per-frame duration that is not the
  data's own duration for any instant sensor, and a third field to keep consistent. Rejected: a
  duration is `end − start`.
- **DVS window after the render** (the old placement) — events labelled after the change they
  encode. Rejected by decision A.
- **IMU as an instant at `this`** — loses the fact that the reading is a difference over a window.
  Rejected by decision B.
- **Drop the LiDAR slice labels** — they describe a rotating sensor's sweep and consumers use them;
  kept as descriptive fields by decision C.

## Consequences

- Every per-frame file changes: the three old keys go, the two new ones arrive. Readers in Forge,
  the Viewer and the thermal host project's tools migrate (plan steps 3–5); a consumer project's verify scripts read
  `TrackedActors` `world_time` and pin their own RS — the owner coordinates.
- **Behaviour changes:** DVS events move to `[previous render, this render]` (decision A), in
  integer ns; a session's first DVS frame is an empty window, and a zero-length window keeps the
  reference; the IMU CSV header (window columns + `hold`) and first row changed, and the IMU
  accelerometer is a three-sample difference over two windows; `TrackedActors` velocity and IMU
  readings are now true across skipped timesteps (they read high before); LiDAR produces no frame
  on a session's first capture (amended 2026-10-04: it writes a zero-point frame, see the LiDAR row
  above) and caps a slice at one revolution / integration period; direct and
  reattach produce the same first frame.
- The ROS header stamp VALUE is unchanged for every image of a world-subsystem capture (the old
  `FrameStartTimeNs` was the render instant converted in double, which is `capture_end_ns`); a
  controller capture's stamp loses its float32 step. The metadata message loses `stamp_ns` and
  gains the files' own two fields.
- The golden (`rs_client/scripts/golden_output.py`, schema 4) normalises the two new keys with an
  exact-integer token and checks them relationally (`stamp_check`).
- Old-format field notes for downstream repos were a separate migration note, kept in the archive;
  decision 3 lists what was removed.

## Verification

- Automation `RealisticSensors.CaptureTime.*` — `AtCaptureIsDoubleExact`, `ExactIntegersPast2e53`,
  `InstantSensorAndTrackedActors`, `MeasuredIntervalAfterSkip`, `SessionStartResets`, `IMUWindow`
  (window, hold, session reset), `IMUReadingsAcrossSkip`, `DVSWindow`, `DVSWindowResets`,
  `DVSZeroWindowKeepsReference`, `DVSEventsInWindow` (every timestamp mode), `LiDARSliceCap` — plus
  `RealisticSensorsROS.Mapping.FrameMetadataJson` / `EveryEncoding` and `Sink.FrameSharesOneStamp` /
  `ClockOncePerNewFrame` (records with start ≠ end: every stamp is the END). Each was seen RED
  against a deliberately broken build before going green: float32 clock, nominal interval, double
  JSON, DVS/IMU window start = end, end + interval, a `world_time` key, header / `/clock` from the
  start; and in a second round no session/controller reset, no LiDAR cap, no zero-window guard,
  the one-window accelerometer divisor, the float Uniform timestamp, no hold flag, no IMU/DVS
  session reset, a window advanced on a refused render.
- Golden re-recorded (schema 4); vs the pre-ADR golden the only differences are the time fields of
  the 16 metadata/`TrackedActors` JSON files — all 88 other files, every image included,
  byte-identical. Offline reds for every capture-time rule (and a consecutive tie that must stay
  green); live reds still red.
- Evidence: `<host-evidence>\ctime_*`, `ctime2_*`, `staircase_ctime\`, `staircase_ctime2\`.
