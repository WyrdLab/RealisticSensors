# 0040 — Every sensor's data goes through the output-sink seam

> **Status (2026-10-05): Accepted and carried out.** Accepted by the owner on 2026-10-04 (all six steps, with the
> recommendation under each of the five **Open questions**); reading the code for step 1 changed three things, under
> **Amendment — what step 1 needs first**, where question 5's answer is corrected. All six steps are built
> (2026-10-05): step 1 the reference; step 2 `16ec8fc`; step 3 `2b9ad40`; step 4 `f339119`; step 5 `c05712c`; step 6
> `e8ae9cc`. Every byte a sensor produces is a record handed to its sink list, no sensor writes a file, and only the
> `files` sink calls a file-writing function. See **As built**.
>
> **Still open — what this ADR did not decide (decision 6):** what the `ros` sink publishes for the records it now
> receives and refuses — raw depth and raw optical flow images, LiDAR point files, DVS event files, optical flow's
> `.flo`, and the rows of IMU samples and of the DVS diagnostic. Which ROS message carries each is the consuming
> project's decision. Also not run in this work: the staircase in both modes (the third gate).

## In plain terms

A sensor does not write files itself any more. It describes each output as a record — which sensor, which frame,
what the data is — and hands it to a list of **sinks**. The `files` sink writes the session tree on disk; the `ros`
sink (in another plugin) publishes ROS 2 topics. A project chooses its sinks by name.

When this was decided that was true for three sensors: thermal, RGB and segmentation. For the other six — depth,
optical flow, DVS, cube, LiDAR and IMU — only the metadata and the config went through the seam. Their actual data
went straight to disk. So a project that listed only `ros` got those sensors' metadata on ROS and their data on
disk, and RS logged a warning saying so.

The decision: move the six onto the seam, so every byte a sensor produces goes through the sink list, and the
`files` sink reproduces exactly the files written before. (Carried out: the rest of this page is the decision as
written, with what was built under **As built**.)

## What writes directly today

Read at `335ded5`. Each site carries a `TODO(scope)` and calls `FSensorOutput::WarnIfDirectPathIgnoresSinks`.

| Sensor | Direct writes | Shape |
|---|---|---|
| Depth | raw EXR, 16-bit PNG, 8-bit PNG, colorized PNG, RGB | image per frame |
| Optical flow | raw EXR (2-channel float), colorized PNG | image per frame |
| Optical flow | Middlebury `.flo` | binary file per frame |
| Cube | six face images per frame, one subfolder per face | image per frame |
| DVS | event visualization, source RGB | image per frame |
| DVS | events as binary, CSV or Prophesee EVT2 | data file per frame; each is written by its own thread-pool task, outside the export queue (see the amendment) |
| DVS | `dvs_diagnostic.csv` (opt-in) | one file, a row appended per frame |
| LiDAR | KITTI `.bin`, CSV, `.label` | data file per frame |
| IMU | `imu_data.csv` | one file per session, rows appended, with its own retry |

The seam already carries four kinds of record: an 8-bit image, a float image, text and binary. Images also carry a
tag saying what the pixels mean (`ESensorPixelEncoding`), so a sink that re-encodes them never guesses from a
channel name.

## Amendment — what step 1 needs first (2026-10-04)

Step 1 says "make the six sensors' output repeatable where it is not". Read from the code, that is more than a
seed, and one statement above was wrong.

**Correction.** The DVS event files (binary, CSV, EVT2) are not written on the game thread. Each is written by a
bare thread-pool task that the export queue does not know about, so a session's flush — and a synchronous
capture's — does not wait for them. They move onto the export queue first, like every other file; question 5's
"keep them synchronous" becomes "a synchronous capture flushes them, as it does every other file". **Done
2026-10-05, commit `9634c11`** (`FSensorExportUtils::ExportEncodedAsync`; RS ADR-0041's review round): the three
writers are queued exports — pending until written, on their file's lane, on RS's export pool — and subject to the
queue's limit as any export is under ADR-0041: the game thread waits for a slot, and a file is refused, and
counted, only when that wait runs out. Before, a full queue dropped them uncounted.

**Not repeatable as written:**

| Sensor | What varies between two identical runs | What changes | Done |
|---|---|---|---|
| LiDAR | point order (hits take the next free slot from a parallel loop) | points are written in ray order | `1760c4d` |
| LiDAR | `instance_id` is the engine's object index | a per-session id, dense, in first-hit order | `1760c4d`; saturated at 65535 in `.label`, `6bf71c1` |
| LiDAR | noise seed is drawn at init; rotation, sweep id and phase carry over from the previous session | a seed property; the scan state restarts at session start | `1760c4d`; noise drawn PER RAY from (seed, session frame, ray), Gaussian range noise, `a7b66fd` |
| IMU | noise comes from the engine's global generator | a seeded stream of its own, restarted at session start | `35cb437` |
| IMU, DVS | their files carry absolute world time, which differs every run | nothing in the sensor: the reference compares those columns by shape | — (the reference's job) |
| DVS | ignores a synchronous request (events arrive two ticks late) | honours it by reading back in the capture | `87dc51f`; the timestamp stream restarts with the session, `f53797f`; `pipeline_latency_frames` is measured, `8470b90` |

(Done 2026-10-05; the second hash in a row is its review round's.)

**A known limit: intervals jitter by a nanosecond.** A capture time is the world clock truncated to whole
nanoseconds, and an interval is the difference of two of them. The same nominal step therefore comes out one
nanosecond longer or shorter depending on where the session's absolute start time falls: two runs that start at
different world times do not see bit-identical intervals. Whatever DIVIDES by an interval inherits that:

- a **moving IMU** differences position over its window, so its printed accelerations and angular rates can differ
  in the last digits between two runs (a static IMU reads gravity and zero whatever the window is);
- a **LiDAR captured faster than about 64 Hz** labels its slice from a 32-bit interval in seconds, where one
  nanosecond is no longer below the float's resolution: slice angles, and at a rounding boundary the point count,
  can differ.

Nothing in the sensors is changed for this. The reference keeps its IMU host static and its LiDAR well under that
rate; a consumer comparing two captures of a moving IMU compares with a tolerance, not byte for byte.

**Outputs a client cannot switch on.** Several of the files in the table at the top are off by default and are
switched on inside an array property (`Outputs`), which the RPC config cannot reach — it sets scalar leaves only.
The config learns to set an array, so a reference run can enable every output without a map baked for it.
(Done 2026-10-05, `da6cb3d`; limited in `e136a0c` to authored arrays of a sensor that is not yet initialized, with
elements of the JSON type their members take.)

**The reference itself (recorded 2026-10-05).** First written here as "a scene the reference script builds over
RPC on a bare stage map (boxes for the LiDAR to hit, one that moves between frames)". What was done instead: the
reference runs on an EXISTING stage map with that map's own actors, and the one actor moved over RPC is the camera
host.

- **Map.** `S09_Outdoor`. The reference was first recorded on `S12_Radiometry`, the smallest stage whose actors
  return LiDAR hits (358 of 2000 rays), and a review with mutated copies of its trees showed that scene could not
  SEE three mistakes the moves can make: its scene-colour lanes (depth RGB, DVS source RGB) had R = G = B on every
  pixel at every hour, so a swapped colour channel wrote the same bytes; five of the cube's six faces were one
  identical black file, so a face in another face's folder changed nothing; and its depth images equalled their own
  mirror. On `S09_Outdoor` (landscape, a wall, cars, bodies, boulders) depth and DVS RGB have |R − B| ≥ 8 on 44–93 %
  of pixels, every cube face on at least 5 % in its best frame, the six faces are six different files in every
  frame, and no image family equals a mirror of itself. The DVS has a raster of its own, so its source RGB — written
  from the same scene colour as the depth sensor's RGB — is never the same file as that one. The spec STATES these as checks, and a capture that does
  not meet them cannot be written as the reference. Nothing of a consuming project is used.
- **Sensors.** The map's own thermal and segmentation sensors are detached (the S12 golden holds those sensors).
  The six are attached over RPC in World mode with every output switched on: depth, optical flow, DVS, cube and
  LiDAR on `S09_Observation`, placed 16 m in front of the stage's row of objects; the IMU on the wall, which never
  moves. The optical-flow sensor alone does not draw the landscape ("Repeatable", below). Lumen is off on every
  camera; LiDAR and IMU noise is on, with fixed seeds (the IMU's noise is added to the reading, not scaled by the
  measured interval).
- **What changes between the seven Manual captures.** The hour (noon, noon, 17 h ×3, noon, noon: the DVS fires on
  brightness alone in frame 2) and the host's pose (a 50 cm side step, then pitched down and rolled, then home).
  Only the host moves: the stage's Static actors cannot be moved by `set_actor_transform`, its movable ones are
  `RS_Track`-ed (a moved one writes a velocity over a wall-clock interval), and an object teleported between Manual
  captures leaves optical flow at exactly ZERO in any case — measured with a Movable actor: depth, RGB, LiDAR and
  DVS events changed, the flow did not, because the scene's previous transform has caught up with the actor long
  before the capture renders. A camera step does show (50 cm reads up to 4.64 px, on the static meshes).
- **The last frame repeats the one before it with nothing changed.** Optical flow is back at zero. The DVS is not
  silent: 10938 events from 2140 pixels for a frame whose input did not change (its `dvs_diagnostic.csv` row is all
  zeros). 2131 of those pixels had reached the generator's limit of 10 events a pixel a frame in the frame before:
  it carries the rest of a large change into later frames, with times inside windows in which nothing changed. The
  other 9 fired once in each of the two frames (a review traced such pixels to float rounding at an exact multiple
  of the threshold); they are the same in every launch. The reference pins that behaviour as it is. It is a finding
  about the sensor, open, and not this ADR's to decide.
- **Tool.** `rs_client/scripts/golden_output.py` takes a spec: `--spec six_sensors` is this reference, and the S12
  golden is `--spec s12_radiometry` (its manifest unchanged). The gate of steps 2–6:
  `run_stage_headless.sh --verify golden_output.py S09_Outdoor --spec six_sensors --check`.
- **Repeatable — with the landscape out of the flow sensor's view.** As first recorded the reference was not: it
  went red in 3 of 12 separate launches, always and only the three optical-flow files of frame 5, on whole landscape
  components. Flow over a primitive that writes its own motion vector (landscape does; world-position-offset
  materials and moving objects may) is not repeatable run to run and, once written, omits the camera's translation.
  The cause is not established. So the flow sensor does not draw the landscape (`ShowFlagSettings`, `Landscape` off,
  on that sensor alone; depth, DVS, cube and LiDAR keep it): it sees the sky behind it and the stage's static meshes
  — a 50 cm side step moves 43 % of its pixels, a turn moves all of them. Measured with a second depth sensor
  carrying the same flag: the flow values are within 0.17 px of the scene without the landscape on every pixel of
  every frame, and follow the landscape on none of the pixels where the two can be told apart; the sensor's own
  `sensor_config.json` says what it does not draw (`show_flag_settings`).
- **Flow that is real, and flow at the limit.** The flow sensor is recorded at `Config.MaxFlow` 1.0: at the default
  the two frames in which the camera turns had dy at the limit on 89 and 94 % of their pixels, so real vertical flow
  was barely held. Now dy is below its 124 px limit on 87.3 and 79.6 % of those frames' pixels and at it on 12.7 and
  20.4 %, and the spec states both as a check (`flow_clamp`) a capture must meet to be written.
- **Re-recorded 2026-10-05**, twice: with optical flow in pixel displacement, +y down (the sensor had written twice
  that, y up) and the landscape out of the flow view, checked from 15 separate engine launches; then with the flow
  sensor's `sensor_config.json` naming its units, limit and show flags and `MaxFlow` 1.0, checked from 12 more
  separate launches. All agree (213 files, 38 directories).
- **Bound to what rendered it.** Images and GPU-generated events are hashed, so the reference holds for the engine
  build, GPU and driver it was recorded on — engine 5.8.3 (CL 58210709), D3D12, NVIDIA GeForce RTX 4090, driver
  581.57 — which the manifest records (`generated.render`, never compared). After an engine or driver update a red
  check prints both, and the reference is re-recorded deliberately, on the code before the change under test.
- **Re-run once first.** If the engine, the GPU driver or a shader (`.usf`) changed since the last run on the
  machine, re-run a red check once before investigating: the capture starts at BeginPlay, which does not wait for
  shaders, so the first run after the shader cache is invalidated may capture while materials are still compiling,
  and be red once. (Not observed; the tool prints this on every red live check instead of sleeping in every run.)

What the reference covers (`N` = each of the seven frames, frame 0 — a declared warm-up of LiDAR, optical flow and
IMU — included):

| Sensor | Files |
|---|---|
| Depth | `raw/N.exr`, `raw_norm16/N.png`, `raw_norm8/N.png`, `raw_colorized/N.png`, `rgb/N.png` |
| Optical flow | `raw/N.exr`, `raw_colorized/N.png`, `flo/N.flo` |
| Cube | `rgb_PosX/N.png` … `rgb_NegZ/N.png` (six faces) |
| DVS | `raw_colorized/N.png`, `rgb/N.png`; for the five frames that have events `raw/N.csv`, `events_bin/N.dvs`, `events_evt2/N.evt2` (and that frames 0 and 1 have none); `dvs_diagnostic.csv` |
| LiDAR | `raw/N.csv`, `points_bin/N.bin`, `raw_labeled/N.label` (frame 0: zero points, empty files) |
| IMU | `imu_data.csv` |
| every sensor | `metadata/N.json`, `sensor_config.json`; and the session's `FrameCosts/N.json`, `TrackedActors/N.json` |

How time is compared. World time differs in every run, so it is never compared as a value:

- the JSON capture times and the IMU CSV's two window columns are reduced to their shape, and each row or file is
  then placed against its frame's metadata;
- an EVENT's time is not free: both DVS generators give a pixel that fires n events in a frame the times
  `start + span·k // (n+1)`, k = 1..n, in integer nanoseconds (`DVSMath::EventTimeAtFraction`, called from
  `CalculateEventTimestamp`), where start is the window's start unless the pixel's previous event plus the
  refractory period lies after it. So with the frame's own window from its metadata every event time is determined,
  and the check holds each one to that value EXACTLY — a time off by one nanosecond fails, whatever the run's world
  time. This is the generators' rule in `TimestampMode` RateBased only (the spec pins it; the check reads the mode,
  the refractory period and the event limit from the sensor's own `sensor_config.json` and fails a tree the rule
  does not apply to). EVT2 is held at its own resolution, whole microseconds modulo 2^34 (4.77 hours): a time error
  under a microsecond that crosses no microsecond boundary leaves an `.evt2` file's bytes unchanged — the CSV and
  the `.dvs` of the same frame hold the nanoseconds;
- the LiDAR CSV and `dvs_diagnostic.csv` carry no time and are hashed whole.

So for every event the reference holds x, y, polarity and its order in the file (hashed), and its exact time
(by the rule), in all three encodings; and within a session the `.dvs` records must equal the CSV rows (to the
nanosecond) and the `.evt2` stream — decoded strictly, as the encoder writes it — must equal them in microseconds.

What it does **not** pin:

- **The bytes of the two binary event encodings** (`.dvs`, `.evt2`): absolute world time sits in every record, and
  an EVT2 file's length depends on it. The manifest says so. The encodings themselves are held by automation tests
  with a fixed batch and hand-derived bytes (`RealisticSensors.DVS.Dvs2.*`,
  `RealisticSensors.DVS.Evt2.BytesAreLittleEndianWords`; the `.flo` and KITTI `.bin` writers have the same kind of
  pin).
- A moving IMU and a LiDAR captured faster than about 64 Hz (the limit above); object motion; Lumen and auto
  exposure; the JPG / BMP / EXR variants of the image outputs; the FixedTimestep and EveryFrame recording modes; a
  tracked actor that moves.

A file a reader cannot parse — an empty EXR after a failed sink write — fails the check and is named; it is not an
error of the tool.

Measured on the way (2026-10-05): the declared warm-ups of RGB, depth and cube (0) and optical flow (1) hold with
Lumen off (the code sites say how); and a Manual `capture` of a DVS with the real GPU generator returns with that
frame's events, visualization and source RGB on disk (`pipeline_latency_frames` 0 in every frame of the reference).

Order: the corrections and repeatability changes, each its own commit with its test; then the array config; then
the reference script and two recordings that must agree with each other before one is kept. (Done 2026-10-05: three
launches agree.)

## As built — steps 2 and 3 (2026-10-05)

- **What moved.** Depth: raw EXR, 16-bit PNG, 8-bit PNG, colorized PNG, RGB (`16ec8fc`). Optical flow: raw EXR,
  colorized image (`16ec8fc`). Cube: the six faces. DVS: event visualization, source RGB (`2b9ad40`). Each is an
  image record in the channel (subfolder) its file was written to, with the frame name, extension, raster and
  encoder settings the direct write used. Depth and the cube have no direct write left; flow keeps one (`.flo`), the
  DVS its event files and `dvs_diagnostic.csv`.
- **Two pixel tags were added, as decision 2 named them:** `FloatDepthCm` (one float: the engine's SceneDepth in
  centimetres) and `FloatFlowPx` (two floats: R = dx, G = dy in pixels, +x right, +y down). Everything else fits a
  tag that existed: `Norm16RG` (depth's 16-bit packing is thermal's: R high byte, G low), `Gray8`, `Bgra8FalseColor`
  (colorized depth and flow, the DVS visualization), `Bgra8Color` (depth RGB, DVS source RGB, cube faces), `FloatRgba`
  (depth RGB written as EXR).
- **One record builder for both sensor bases:** `FSensorOutput::EmitFrameImage`. The camera base's
  `EmitImageChannel` / `EmitHdrChannel` call it, and the cube — a `USensorBase` — calls it directly. A camera
  sensor's record carries the frame's capture-time camera; a cube face's carries none (a per-face pinhole could be
  stated: a `TODO(scope)` at the face's emit). A DVS frame's records carry its event window, and its visualization —
  emitted when the batch returns, captures later — the camera the frame was captured with.
- **The gates.** After each step: RS automation (494, then 496 tests, with the ROS adapter's), the `rs_client`
  suite, and both references `--check` PASS with their manifests untouched — the six-sensor one in three separate
  launches after step 3. No record needed a new field to reproduce a file. Fake-sink tests:
  `RealisticSensors.Sink.RecordsFromDepthFrame`, `.RecordsFromFlowFrame`, `.RecordsFromCubeFrame`,
  `.RecordsFromDVSFrame`. Not run here: the staircase.
- **The fourth gate, rendered:** `rs_client/scripts/verify_sink_routing.py` (`b1ff55b`), launched through
  `ue_world_sinks.sh` with a world list that names no registered sink: no image file anywhere under the session,
  depth's and the cube's folders empty, and on disk only what a sensor still writes itself. It shows that nothing
  reaches the disk. *(Corrected 2026-10-05: this entry said the capture replies showed that the records were
  emitted. They do not — `captured` is true for a sensor that then emits nothing — so at this point the check could
  not fail for a sensor that produced no output at all. It has a positive control since: see the fourth gate under
  steps 4–6.)*
- **The `ros` sink** (RealisticSensorsBridges `cea941e`), per decision 6: it refuses an image tagged `FloatDepthCm`
  or `FloatFlowPx` — no message is decided for them — and publishes the other moved images by tag, as for any
  sensor.
- **`WarnIfDirectPathIgnoresSinks` now names the output** that is still direct, and is called at that write: a
  sensor whose every output follows the list does not warn.

## As built — steps 4, 5 and 6 (2026-10-05)

- **Step 4, per-frame data files (`f339119`).** The LiDAR's point files (KITTI `.bin`, CSV, `.label`), optical
  flow's Middlebury `.flo` and the DVS's event files (CSV, binary `.dvs`, EVT2) are one record per file, kind Text or
  Binary as the bytes are, tagged with `ESensorDataEncoding` (the data-side twin of the pixel tag; each value's
  comment defines the bytes): `LidarPointsKittiBin`, `LidarLabelsSemanticKitti`, `LidarPointsCsv`,
  `FlowMiddleburyFlo`, `DvsEventsCsv`, `DvsEventsDvs2`, `DvsEventsEvt2`. JSON metadata and sidecars stay untagged.
  `FSensorOutput::EmitFrameData` is `EmitFrameImage`'s twin, for both sensor bases. A record that says so
  (`bAllowEmpty`) is written even when empty: a LiDAR frame with no return still has its empty `.bin` and `.label`.
- **A deferred payload was needed, for the DVS only.** Its three event formats are encoded inside the queued write,
  off the game thread. `FSensorPayload::MakeDeferredBinary` / `MakeDeferredText` take a function that runs once, on
  the thread of the payload's first reader; the file sink's write is that reader, so the encode still runs on the
  export pool and a second sink reads the same bytes. The LiDAR and the `.flo` encode on the game thread, as before.
- **Step 5, the row record (`c05712c`).** Kind `Rows`: `Table` (which table: `ImuSamples`, `DvsDiagnostic`), an
  `FSensorRows` payload — columns (name, `Integer` | `Float`, and for a float the decimals of its text form) and
  rows of typed values — named like a sidecar (`imu_data.csv`, `dvs_diagnostic.csv`), with `bSynchronous` (write
  through now), `bClosesTable`, and hints for a sink that writes the file (`FlushEveryRecords`, `MaxBufferedRows`).
  Reproducing the CSV byte for byte needed each float column's precision: the record gained the field (the first
  entry of "What would make it wrong" applied once). ONE piece of code in `FFileSink` writes both tables from the
  columns and values (the third entry did not arise), and everything the IMU did about its file moved into it: the
  header, appending, the buffered flush and the flush of a synchronous record, the retry, the cap, rows kept past a
  close, starting the file again for a new session, and the per-session claim (`FSensorInterfaceUtils::
  ClaimSessionFile` and the capture driver's claim set are deleted; `FFileSink::ClaimTableFile`). The sensors keep
  when a table opens and closes. The IMU's `session_stats` `rows_written` / `rows_dropped` are the file sink's
  account of the table (`FSensorTableAccount`, through the Emit result).
- **Step 6, the direct path (`e8ae9cc`).** `WarnIfDirectPathIgnoresSinks` and every `Export*Async` entry point are
  deleted; `FSensorExportUtils`' writers are private with `FFileSink` their one caller. Outside the sink only the
  session folder's `.rs_session` marker is written directly (the recorder's own mark, wanted whatever the sink list
  is); `FrameCosts` and `TrackedActors` were already session records.
- **Questions 4 and 5, as built.** 4: the general row record, as recommended. 5 (as corrected by the amendment): a
  synchronous capture's files are on disk at its return because the capture flushes the export queue, and its IMU
  row because the row's record is synchronous; nothing was made to block per file.
- **A known gap, unchanged and now in one place:** a table opened under no running session (a sensor nothing
  drives) starts its file again at every open — the FIXME at `FFileSink::ClaimTableFile`, which the IMU carried.
- **The gates.** After each step: RS automation (500, 505, 504 tests, with the ROS adapter's), the `rs_client` suite
  and both references `--check` PASS with their manifests untouched — the six-sensor one in three separate launches
  after step 6, with `verify_optical_flow.py` (12/12). Fake-sink tests: `RealisticSensors.Sink.RecordsFromLiDARFrame`,
  `.DeferredPayloadIsProducedOnceByItsFirstReader`, `.RowsAsCsvText`, `.RowsBecomeTheTableFile`, `.RowsFromIMU`,
  `.RowsFromDVSDiagnostic`, and the flow and DVS frame tests extended. Not run: the staircase.
- **The fourth gate, rendered** (`verify_sink_routing.py`, all six sensors, a world list that names no registered
  sink). What remained in the session folder besides its marker: after step 4, `dvs_diagnostic.csv` and
  `imu_data.csv`; after steps 5 and 6, nothing.
  *Added 2026-10-05, after review:* the check now has a **positive control** and lists **folders**. RS counts what
  each sensor of a session hands to its sink list, per output family, and says it in one log line per sensor at the
  session's end (`FSensorOutput`, next to the refusal counts; `RealisticSensors.Sink.EmittedRecordsAreSaidAtSessionEnd`);
  the script requires a non-zero count for every family of every one of the six sensors — the host is moved between
  captures so the DVS has events — and fails on a family it does not know. And "nothing else" includes empty
  folders: the `capture` reply's path computation used to create each sensor's `metadata/`
  (`FSensorExportUtils::BuildExportFilePath` creates nothing now; only a write does). `tests/test_verify_sink_routing.py`
  holds offline that each line of the check can fail.
- **The `ros` sink** (RealisticSensorsBridges `e30832b`, `a215216`), per decision 6: it refuses a data record
  (before reading its payload: a deferred one must not be encoded on the game thread) and a Rows record, each for
  its own stated reason, and publishes what it published before.

## Decision

1. **Record the files first.** No stage that is checked byte for byte contains any of the six: the S12 golden holds
   thermal, RGB and segmentation only. Before any export code moves, a second golden is recorded from a stage that
   has all six, on the code as it stands. It is the proof for every later step, as the S12 golden was for the first
   three sensors.

2. **Images move as they are.** Every image the six write becomes an image record. The `files` sink writes the same
   bytes to the same path. New pixel tags are added only where an existing one would be wrong:
   - raw depth: one float, with its unit;
   - raw optical flow: two floats per pixel;
   - the rest fit tags that exist (colour, false colour, 8-bit grey, 16-bit value).
   A cube frame is six records, one per face, in the six channels it has today.

3. **Per-frame data files move as binary or text records, with a tag for what they hold.** A LiDAR point cloud, a
   label file, a `.flo` file and a DVS event file each become one record. A new tag on the record
   (the data-side twin of the pixel tag) says what the bytes are — KITTI points, EVT2 events and so on — so a sink
   that wants to publish them knows without parsing a file name. A write that is synchronous today stays
   synchronous; one that is queued stays queued.

4. **Rows get their own record shape.** `imu_data.csv` and `dvs_diagnostic.csv` are not a file per frame; they are
   a table that grows. A new record kind carries one or more **rows**: column names and values, with a tag for the
   table ("IMU samples"). The `files` sink owns turning rows into the CSV — the header, appending, the retry, and
   starting the file again for a new session. The IMU stops writing files itself. A sink that publishes gets each
   sample as values, not as a line of text to parse.

5. **Then the direct path is deleted.** `WarnIfDirectPathIgnoresSinks` goes, and sensors no longer call the file
   export functions; only the `files` sink does.

6. **What this ADR does not decide: what the `ros` sink publishes for the new records.** Which ROS message carries
   a point cloud, an IMU sample or DVS events is a choice about the message set. That is an integration decision and
   belongs in the consuming project's record (the thermal host project), with the adapter plugin. Until it is made, the `ros`
   sink publishes the image records it can already map and refuses the rest, counted and reported, as it does today
   for any record it does not handle.

## Not in this decision

- Typed camera intrinsics on the record (focal length, resolution as fields). Related, and wanted for ROS
  `CameraInfo`, but a separate change.
- Any change to the file layout, file names or file contents. The point of step 1 is that there is none.
- The six sensors' capture timing or readback.

## Order of work

Each step is its own commit, green before the next.

1. The second golden: pick the stage, make the six sensors' output repeatable where it is not, record the manifest.
   — done 2026-10-05.
2. Depth and optical-flow images. — done 2026-10-05, `16ec8fc`.
3. Cube faces; DVS visualization and source RGB. — done 2026-10-05, `2b9ad40`.
4. Per-frame data files: LiDAR, `.flo`, DVS events. — done 2026-10-05, `f339119`.
5. The row record; IMU and the DVS diagnostic file. — done 2026-10-05, `c05712c`.
6. Delete the direct path and its warning. — done 2026-10-05, `e8ae9cc`.

## Gates

- The new golden and the S12 golden: unchanged bytes after every step.
- RS automation, with a fake-sink test for each new record (the pattern the first three sensors use).
- The staircase in both modes.
- One live check per sensor that a sink list WITHOUT `files` writes nothing to disk — the thing this ADR exists to
  make true.

## Open questions (the owner's)

1. **Is this worth doing now?** Nothing on the downstream renderer's path uses these six; their rig and drone carry thermal and
   RGB. The gain is that RS's sink list means what it says for every sensor, and that the six can reach ROS later.
   **Recommendation: do steps 1–3 now** (the golden, then every image) because they are mechanical and the golden
   is worth having regardless; **decide steps 4–6 when a consumer wants LiDAR, IMU or events over ROS.** The warning
   stays until then.

2. **Which stage is the second golden?** It needs all six sensors in one small scene. *Not checked:* which existing
   map has them all (RS's test Blueprint `BP_TestSensor` appears to carry most), and whether a new small stage is
   simpler. **Recommendation: a new small stage built for the purpose**, as S12's golden setup was, so the frame
   content is chosen and not inherited.

3. **A sensor whose output is not repeatable.** LiDAR and IMU add noise from a random generator, and DVS events
   depend on frame-to-frame timing. *Not checked:* whether each is repeatable run to run today. A byte-for-byte
   golden needs it. **Recommendation: make it repeatable (a fixed seed, noise off in the golden's configuration)**
   rather than compare loosely; a golden that tolerates differences does not prove the move.

4. **Rows: a general table record, or a text record that appends?** A general row record (decision 4) lets the
   `files` sink own the CSV and gives other sinks real values. An "append this text" record is smaller but leaves
   the IMU building CSV lines and every other sink parsing them. **Recommendation: the row record.**

5. **The DVS writes that happen on the game thread today** (binary and EVT2 events). Through the seam they could be
   queued like everything else, which is faster but can drop a file when the queue is full. **Recommendation: keep
   them synchronous in this work** (the record already has a flag for it), so the move changes nothing but the
   route. Queuing them is a separate, measurable change.

## What would make it wrong

- **A file the `files` sink cannot reproduce byte for byte from a record.** Then the record is missing something the
  sensor knew — for an image, usually an encoder setting. The record gains the field; the sensor does not go back
  to writing the file.
- **A consumer that needs data and metadata of one frame to arrive together.** Records of a frame are emitted
  one after another today, and a sink sees them in that order. If a sink needs them as one unit, that is a different
  seam (a frame bundle), not this one.
- **The row record growing per-table special cases in the `files` sink.** If the CSV for IMU and the CSV for the DVS
  diagnostic cannot be written by the same code from column names and values, the general record is the wrong
  shape and each table should be its own record kind.

## Consumers

Lines for the RS merge notes as each step lands: which sensors' data now follow the sink list; that a sink list
without `files` no longer writes those sensors' data to disk; any new pixel or data tag a sink author can read.

## Correction (2026-11-01)

Two file formats above are misstated, in the table under the decision ("Depth … 16-bit PNG", "Optical flow … raw EXR
(2-channel float)") and in **As built** ("Depth: … 16-bit PNG"). The lines are left as written; this is what the code
writes (RS `phase2` at testbed 2.1i #32 batch 4):
- depth's "16-bit PNG" (`DepthNormalized16`, and thermal's `TemperatureNorm16` the same) is an 8-bit RGBA PNG carrying
  a 16-bit value: R = high byte, G = low byte, B = 0 (`UDepthSensor::ExportDepthNormalized16PNG`, tag `Norm16RG`; the
  `files` sink's `EncodeAndSaveLdr` in `SensorExportUtils.cpp` writes `ERGBFormat::BGRA, 8`);
- optical flow's raw EXR has four float channels, R = dx, G = dy, B = 0, A = 1 (`UOpticalFlowSensor::ExportFlowRawEXR`;
  `EncodeAndSaveHdr` writes every EXR as `ERGBFormat::RGBAF, 32`).
