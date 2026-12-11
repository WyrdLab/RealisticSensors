# 0041 — File exports wait instead of dropping, on a pool RS owns, and a skipped file is counted

> **Status: Accepted 2026-10-04 — owner delegated the session's recommended list.** Built on an RS branch
> named for the thermal host project in three commits (A counted, B the pool, C the wait), then revised by a review round
> on 2026-10-05 (decisions 6–8, the client seam in decision 1, the default in decision 2). It amends
> the "Async export with backpressure" behaviour that predates the ADR set, and adds to ADR-0035's
> per-session accounting.

## In plain terms

Every file a recording writes — an image, a metadata JSON, a point cloud — is queued and written by
worker threads, so the game thread does not stall on the disk. The queue is bounded
(`FSensorExportUtils::MaxPendingExports`, 100) so a recording that outruns the disk cannot eat all
memory.

Until now, a file submitted while the queue was full was **dropped**. The only trace was a Warning
line in the engine log. Every sensor's `session_stats` still read "captured N, exported N, dropped
0", because `frames_exported` counts frames *handed to* export and nothing read the queue's skip
counter. In a packaged build's smoke run of one stage this lost 270 of 935 files, scattered across
streams, behind a reply and a config that both said the session was whole. The same stage in the
editor build lost nothing, because files reached disk more than twice as fast there.

Three things changed:

- a full queue makes the **game thread wait** for a slot, so capture slows to the rate files reach
  disk instead of losing them;
- the writers run on a **thread pool the plugin owns**, with a thread count it chooses, instead of
  on an engine pool that differs between the editor and a packaged game;
- a file that is still refused is **counted where a reader looks** — the `stop_recording` reply and
  the `session_stats` of each camera sensor and the cube — a session that lost one says so in one
  Error line, and the client's `stop_recording` raises on it.

## Decisions

1. **A skipped file is counted where a reader sees it.**
   - *Per session:* `exports_skipped` on `stop_recording`, `get_recording_status` and
     `start_recording`'s `previous_session`, always written (0 when none). It is
     `FSensorCaptureDriver::GetExportAccount()`: the queue's process totals at session end less the
     totals at session start, read after the session-end drain (which can be refused too). A
     controller session has no reply; its count is in the same session-end log lines.
   - *Per sensor:* `session_stats.files_skipped` for every camera sensor (RGB, depth,
     segmentation, thermal, optical flow, DVS — its event files included, decision 8) and the
     cube. The sensor opens an `FScopedExportAccount` around the code that exports its frames
     (its capture and its session-end drain); the queue adds to the calling thread's open
     account. So a file is attributed whether it went through the file sink or a direct-path
     entry point, and the queue still knows nothing about sensors. **In the session total only:**
     the session's own `TrackedActors` records — and, until 2026-10-05, LiDAR, which had no
     `session_stats` (see "What is not covered"). Not subject to the queue at all: the IMU's
     CSV (appended directly, with its own retry) and `FrameCosts` (written synchronously).
   - *At session end* a non-zero count is ONE Error naming the session and the count. The per-file
     line stays and now names the file.
   - *Clients:* the check lives at ONE seam. `rs_client`'s `stop_recording` raises
     `RsExportsSkippedError` (the reply attached; the recording IS stopped) when
     `exports_skipped > 0`, unless the caller passes `allow_skipped_exports=True`; a reply
     without the count raises the client's malformed-reply error. So every caller fails on a
     session with holes in it — `rs.recording()`, the stage harness (which fails the stage when
     its stop raises anything at all), a dataset driver — instead of each having to remember to
     look. A taken-over session's losses (`start_recording(force=True)`) are a warning: that
     session was not the caller's. A first cut put the check in the stage harness alone; a stop
     that timed out, a stage body that stopped its own session, and every other caller passed.
2. **Exports run on a pool RS owns.** Each file's lane (per-file submission order, unchanged) is
   drained on a dedicated `FQueuedThreadPool` ("RsExportPool"), created by the first queued export
   and flushed and destroyed at module shutdown. After shutdown, or on a platform without threads, a
   lane is drained on the submitting thread: nothing is queued to a pool that will not run it. The
   thread count is the console variable `rs.Export.Threads`, read ONCE when the pool is created;
   a later change is ignored and logs a Warning. 0 = the default: **half the logical cores, at
   least 4, at most 32** (see "What is measured"). Because a map that records at BeginPlay
   creates the pool before a script can run, the variable is set at STARTUP:
   `[ConsoleVariables]` `rs.Export.Threads=N` in the project's `DefaultEngine.ini`, or
   `-ini:Engine:[ConsoleVariables]:rs.Export.Threads=N` on the command line (the command-line
   form verified in an editor and a packaged run; the ini-file form is the same section, read by
   the same startup call, and was not run).
3. **The game thread waits for the queue instead of dropping.** A submission on the game thread
   that finds the queue full waits on an event a completing export signals, up to
   `FSensorExportUtils::ExportWaitSeconds` (5 s; 0 or less never waits). Only when the bound runs
   out is the file skipped — an Error naming it, counted as in decision 1. The wait is a cost and is
   accounted: `export_waits` / `export_wait_ms` beside `exports_skipped` in the three replies and in
   each camera sensor's `session_stats`, and one Log line at session end. Unchanged: synchronous
   writes (never queued for later, so not subject to the bound), `FlushPendingExports`, and how a
   stalled game thread already shows — a FixedTimestep session counts the steps it could not
   capture (`timesteps_skipped`). No second mechanism was added for that.
4. **A submitter on any other thread never waits.** It keeps the immediate skip (a Warning,
   counted). An export job that submitted another export would be holding a pool thread while it
   waited for the pool to free a slot. Read at the time of writing: no production code submits off
   the game thread. Every sensor record and session record is emitted from a capture or a
   session-end drain, both on the game thread, and the queued jobs only encode and write.
5. **The drop-on-full path for the game thread is replaced, not kept behind a flag.**
   `bWarnOnSkip` is deleted (nothing set it).
6. **The wait gives up when it cannot help.** (Review, 2026-10-05.) The game thread does not
   wait — the file is skipped and counted at once — (a) while the engine is exiting
   (`IsEngineExitRequested`): a shutdown must not park for the bound on every file; and (b) once
   ONE wait has run out its whole bound and no export has completed since. The queue is then
   not moving (a stalled disk), and waiting the bound again for every file turns that into
   minutes of frozen game thread — 85 s for one 17-file frame. The first export that completes,
   or is abandoned, re-arms the wait. Every file lost either way is counted (decision 1); how it
   is LOGGED differs: (a) a Warning naming the file — a shutdown that gives files up is doing
   what it was asked; (b) an Error naming the first file skipped in a stall, then at most one
   Error a second (`FSensorExportUtils::StalledSkipLogSeconds`) naming the latest file with a
   running count — a stalled queue skips every file of every frame, and an Error for each
   filled the log at capture rate. (This sentence said "each file lost this way is still an
   Error naming it" until 2026-10-05; (a) was a Warning in the code from the start, and (b)
   was changed then.)
7. **A destroyed pool releases what it never started.** (Review.) A lane queued as pool work but
   not started when the pool is destroyed — the destroy's flush ran out of time — is released:
   its path is free again and each of its writes is settled without running (an asynchronous one
   gives its slot back and is counted as skipped, with a Warning naming the file; a synchronous
   hand-off's waiting caller is told it was not written). Before, such a lane stayed owned and
   pending for the rest of the process: every later flush ran to its timeout. The pool is
   re-armed at module startup (`StartupExportPool`), and a pool that could not be CREATED is
   tried — and reported as an Error — again at the start of every capture session.
8. **The DVS event files are queued exports.** (Review; commit `9634c11`.) The binary, CSV and
   EVT2 writers ran as bare tasks on the engine's pool behind a capacity check that dropped
   the file uncounted, unknown to the queue. They submit an encode-and-write job
   (`FSensorExportUtils::ExportEncodedAsync`) like every other file: pending until written, on
   the file's lane, waited for on a full queue, counted when refused. The bytes are unchanged.

## What is measured

Stage `S00_Static`, direct mode, through `run_stage_headless.sh`: one thermal sensor with every
debug output on — 17 files a frame, plus the session's `TrackedActors` and `FrameCosts` (19
streams) — FixedTimestep 0.1 s, so the demand is about 190 small (100×100) files a second. One
64-core Windows workstation, 2026-10-05, the same checkout as an editor build and as a packaged
Development build (RS without the ROS layer), `rs.Export.Threads` set on the command line.
"Files/s" is files landed per second by file modification time over the stage's session (in
brackets: the busiest second). "Waits" are the stage session's `export_waits` and
`export_wait_ms`. "Cost" is the mean `FrameCosts.total_ms` — game-thread time per capture, which
INCLUDES time spent waiting for the queue.

| threads | editor: files/s | waits (ms) | cost ms | packaged: files/s | waits (ms) | cost ms |
|---:|---:|---:|---:|---:|---:|---:|
| 1  | 59 (66)   | 198 (3437) | 174 | 30 (34)  | 223 (7379) | 357 |
| 2  | 109 (120) | 125 (1040) | 69  | 53 (60)  | 231 (4042) | 201 |
| 4  | 169 (196), 169 (193) | 0, 0 | 24, 24 | 84 (99) | 213 (2084) | 117 |
| 8  | 176 (198) | 0 | 24 | 81 (104) | 174 (2323) | 124 |
| 16 | —         | — | —  | 74 (103) | 98 (2405)  | 141 |
| 32 | 181 (204) | 0 | 24 | 88 (115) | 150 (1737) | 103 |

In every one of these runs: no "Export skipped" line, `exports_skipped` 0, no frame the harness
found dropped, and every stream held one file per captured frame (18–25 frames a run; a run that
waits captures fewer frames a second, and the stage reads until it has the ones it needs).

What the numbers say:

- **The wait works.** The packaged build, which lost 270 of 935 files on this stage before, loses
  none at any thread count, 1 included. It pays in game-thread time: about 2 s of waiting in a
  session of about 5 s at 4 threads and up.
- **The default is half the logical cores, at least 4, at most 32.** More threads were never
  worse in any row of the table, in either build, and the editor build's heavier session (last
  point below) kept gaining to 32. A first default of 4 — "the smallest count that keeps up with
  this stage in the editor build" — was the wrong criterion: it made that editor session wait
  where the engine's pool (one concurrent job per worker thread there) had not asked it to, and
  the 5 s flush bounds around the plugin (at session end, per Manual capture, before a folder is
  cleared) were sized when this work ran on that wide pool. Half the cores leaves the game,
  render and task threads the other half; the cap of 32 is the largest count measured.
- **The engine's pool was not why the packaged build is slower.** That was the lead this work
  started from, and the measurement does not support it: on RS's own pool the packaged build
  lands 74–88 files/s at 4 to 32 threads — where it was on the engine's pool (about 80) — while
  the editor build on the same pool code reaches the demand. One file costs about 33 ms on one
  thread in the packaged build against about 17 ms in the editor build, and the packaged build
  does not scale past about 85 files/s. **What bounds it is not known and was not investigated.**
  Net of the waits, a capture costs the game thread about 28–38 ms packaged against 24 ms in the
  editor build; the difference in the table is the waiting.
- **More threads do help a heavier session in the editor build.** The stage map's own
  auto-record session, which runs before the stage takes over (the same sensor in EveryFrame
  mode: one capture per engine frame, so the demand is whatever the frame rate allows), waited
  at 4 threads (about 700 waits, 3 s, in each of three runs) and at 8 (610 waits, 1.2 s) and
  not at all at 32.

At the default on that machine (32 threads), on the final code: the packaged build
captured 24 frames in 19 streams of 24 files each (85 files/s; 114 waits, 1633 ms; mean capture
cost 109 ms), the editor build 19 frames in 19 streams of 19 files (181 files/s; no wait in
the stage session or in the auto-record session before it; mean capture cost 26 ms). In both:
`exports_skipped` 0, no "Export skipped" line, no frame the harness found dropped.

## What is not covered

- **`TrackedActors` records have no per-sensor count**: they belong to no sensor, so one the queue
  refuses is in the session's `exports_skipped` only. (LiDAR was listed here too. Closed
  2026-10-05: `USensorBase` writes a `session_stats` block — `frames_captured`,
  `frames_exported`, `frames_unaccounted`, `files_skipped`, `export_waits`, `export_wait_ms`; the
  IMU adds `rows_written` / `rows_dropped` — fed by an `FScopedExportAccount` around
  `ProcessCapture`, so a LiDAR file the queue refuses is the LiDAR's. Tests
  `RealisticSensors.Export.Queue.NonCameraSkippedFileIsCounted`,
  `RealisticSensors.SensorBase.SessionStats.NonCameraLifecycle`.)
- **The per-session count is the process's count over the session's span.** Two sessions open at
  once (two worlds; a world and a controller) each include the other's — and a client that stops
  one of them fails on the other's losses.
- **A pool that cannot be created** is handled (decision 7) but not exercised by a test.

## Verification

Automation `RealisticSensors.Export.Queue.*` — `GameThreadWaitsForSlot` (the queue is held full by
lane jobs blocked on an event; a helper thread frees it once it sees the wait begin; the file is
written, one wait is counted, nothing skipped), `SkippedFileIsCounted` (held full past a 50 ms bound:
the reply, `session_stats` and the session-end Error each show 1; seen red against the previous
code), `OffGameThreadNeverWaits`, `CleanSessionReportsZero`, `NoWaitWhileExiting`,
`WaitGivesUpUntilTheQueueMoves`, `StalledSkipsAreNotAFlood`, `DVSEventFilesAreQueued`, `DVSEventFileSkipIsCounted` — and
`RealisticSensors.Export.Pool.*` (`WritesRunOnTheExportPool`, `ThreadCountFromCVar`,
`AbandonedLanesAreReleased`, `ShutdownThenInline`). Seen red with the guard removed: the wait's
wake-up signal (`GameThreadWaitsForSlot`: the wait ends at its bound), the stalled-queue rule
(`WaitGivesUpUntilTheQueueMoves`: three waits for one), the abandoned lanes' release
(`AbandonedLanesAreReleased`: two left pending, and every later test's flush timing out with
them). `RealisticSensors.Sink.FileSink.*` (per-file order, the synchronous hand-off) pass
unchanged. Python: `tests/test_exports_skipped.py`.
Live: the table above, and the two runs at the default that close "What is measured" (the stage
passed in both). Setting `rs.Export.Threads=6` by `-ini:Engine:[ConsoleVariables]:…` on the command
line created a 6-thread pool in an editor run and in a packaged run. Not run live: a session
that actually skips a file in a real build (the bound running out needs a queue that stays full
for 5 s; only the automation tests produce it), a controller session under backpressure, a DVS
sensor's event files in a rendered session, a pool destroyed with work queued, and the client's
`stop_recording` raising against a real engine.

## What would make it wrong

- **A consumer that needs a bounded tick time prefers a dropped file to a stalled tick.** A host
  that steps the world against a deadline, or a hardware-in-the-loop run, cannot afford a game
  thread parked for up to 5 s per file. Then the bound is theirs to set:
  `FSensorExportUtils::ExportWaitSeconds` (0 restores the immediate skip, which is now counted). If
  such a consumer appears, the bound belongs in the recording request, not in a static.
- **An interactive editor preview that stalls.** A session recording in PIE while someone works in
  the viewport turns disk pressure into a frozen editor. The wait is right for a headless capture
  and wrong for a preview; a preview that hits it should record fewer outputs or take the bound down.
- **A queue that drains, but slower than the bound.** Decision 6 stops the waiting only while
  NOTHING completes. A disk that completes one file every few seconds re-arms the wait each time:
  the game thread then waits most of the bound for most files, and the session crawls without
  the stalled-queue rule ever applying. `export_wait_ms` shows it; nothing acts on it.
- **The default thread count rests on one machine and one stage** (see above), and on "more was
  never worse" holding up to 32 there. A machine where the writers contend with the renderer for
  cores, or a disk that thrashes under 32 concurrent writers, would want fewer; `export_waits` in
  the stop reply is the signal, and `rs.Export.Threads` the knob.
- **More than one game-thread waiter.** The wake-up is one auto-reset event and one flag, sized for
  one waiting thread. `IsInGameThread()` holds for one thread; if that stops being true the flag
  needs to become a count.

## Note, 2026-10-05: what ADR-0040 changed here

Added after ADR-0040 was carried out (every sensor's output is a record handed to its sink list;
the `files` sink writes the files). The decisions above stand; three of their sentences describe
code that no longer exists, and are left as written:

- **Decision 4, "whether it went through the file sink or a direct-path entry point".** There is
  no direct-path entry point any more. `FSensorExportUtils`' writers are private to the file sink;
  every file a sensor produces is a record the file sink queues. The per-sensor account works as
  described: the sensor's `FScopedExportAccount` is open around its emits.
- **Decision 4, "the IMU's CSV (appended directly, with its own retry)".** The IMU appends nothing
  itself: each sample is a Rows record, and the file sink keeps `imu_data.csv` (and the DVS's
  `dvs_diagnostic.csv`) — the buffering, the retry, the cap. A table is still **not** subject to
  the export queue.
- **Decision 8, `FSensorExportUtils::ExportEncodedAsync`.** The function is gone. A DVS event file
  is a data record whose payload is produced by its first reader — the file sink's queued write,
  on the export pool. It is pending until written, on its file's lane, waited for on a full queue
  and counted when refused, as decision 8 says.

**Table rows are outside this ADR's skip account.** `files_skipped` and the session's "LOST n
file(s)" count files the export QUEUE refused. A row a table had to drop — its file could not be
written and the buffer was full, or rows kept after a failed write were given up — is counted in
the table's own account instead: an IMU's `session_stats.rows_dropped`; for the DVS diagnostic
table one Error when the table closes, and no key (RS `DVSSensor.cpp`, the `TODO(scope)` at
`CloseDiagnosticTable`). A session can therefore report zero skipped files and still have lost
table rows: read `rows_dropped`.

## Amendment, 2026-11-14: what ADR-0049 changed here

Added when a camera sensor's per-pixel work moved to a worker pool (testbed perf 3d; ADR-0049). The decisions above
stand, and the text above is left as written.

- **Decision 4 ("A submitter on any other thread never waits") still binds, and ADR-0049 is shaped by it.** A frame
  computed on the frame worker never submits an export: its computing only builds records, and the game thread hands
  them to the sinks at delivery, one capture later, so a full export queue still makes the GAME thread wait (decision
  3) instead of skipping the file. "Every sensor record ... is emitted from a capture or a session-end drain, both on
  the game thread" still holds: the delivery runs at the start of a capture, or at one of ADR-0049's flush points,
  all on the game thread, and each is inside the sensor's `FScopedExportAccount`.
- **The frame worker has a pool of its own**, `RsFrameWorkerPool` (`rs.FrameWorker.Threads`), beside this ADR's
  `RsExportPool`; neither runs the other's work.
- **The session's backlog policy (`wait` / `drop`) does not reach the export queue:** under either value it waits as
  decision 3 says (ADR-0049 decision 6).

## Note, 2026-11-16: the frame worker's second pool

- Since testbed perf 4 step 1 the frame worker has two pools of its own, `RsFrameWorkerPool`
  (`rs.FrameWorker.Threads`) and `RsPixelLoopPool` (`rs.PixelLoop.Threads`, a frame's per-pixel loops), both beside
  this ADR's `RsExportPool`. The loop pool runs ranges of the loops a frame worker thread starts, and that thread runs
  ranges too (ADR-0049, the 2026-11-15 amendment); neither of the two runs the export pool's work, nor it theirs.
  The 2026-11-14 amendment's "has a pool of its own" is left as written. See ADR-0049, its amendments of 2026-11-15
  and 2026-11-16.
