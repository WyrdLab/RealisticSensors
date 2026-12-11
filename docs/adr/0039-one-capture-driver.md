# 0039 — One capture driver for the world recorder and the controller

> **Status (2026-10-02): Accepted** (owner, in a design session the same day). All five steps under **Order of
> work** are built: the shared cadence (`FSensorCaptureCadence`), the driver (`FSensorCaptureDriver`,
> `Control/SensorCaptureDriver.h`) with the world recorder moved onto it and no behaviour change, the controller
> moved onto it, its own copy deleted, with the behaviour changes of decision 6 (see the correction there), and the
> lookup by which a sensor asks the driver that drives it (decision 5: frame number, per-session file claims, and
> `capture_point` in `sensor_config.json`), and `WorldPriority` deleted (owner's decision 2, carried out: see
> "As built" there).
> As built, the driver is a `USTRUCT` held as a `UPROPERTY` (so its sensor list stays visible to the garbage
> collector), its owner is passed to each call rather than stored, and the sink list and the synchronous flag stay
> with the owner, which passes them in; the owner has a fourth hook, at session end (decision 3); the driver RECORDS
> the sensors a session took in — ONE set, on which the session is opened, captured and closed, for both owners,
> instead of computing it from each sensor's mode at the time; and the controller does supply hooks (decision 3):
> its landscape-grass Warning before a capture, and after it the timing record it broadcasts as `OnCaptureComplete`
> once the capture has returned. Paused stays with the controller; the driver knows only whether a session is
> active. The owner's answers to the five questions the draft asked are under **Owner's decisions**.

## In plain terms

RS captures sensors in two ways that matter here:

- the **world recorder** (`USensorWorldSubsystem`): one recording session for the whole level, started by
  `start_recording`;
- the **controller** (`USensorController`): a component on one actor that captures that actor's sensors, with no RPC
  needed. The downstream renderer's drone and sensor rig use it.

Both do the same job — open a session, decide on each tick whether to capture, capture every sensor, close the
session — and each has its own copy of the code for it. Features landed in the world recorder first and reached the
controller only when something broke. Every controller defect found while putting RS into the downstream renderer came
from that gap.

The decision: write that job **once**, as a capture driver, and have both use it. The world recorder becomes "the
driver plus the things only a whole-level session has". The controller becomes "the same driver, for one actor".

## What is duplicated today

Read side by side at `bad997e` (`Control/SensorWorldSubsystem.cpp`, `Control/SensorController.cpp`):

| Job | World recorder | Controller | Same? |
|---|---|---|---|
| Sensor list, duplicate check, prune dead entries | `RegisteredSensors` | `ControlledSensors` | same code twice |
| Give each sensor its folder; refuse a taken folder | `AssignSensorExportPath`, `SessionFolderRefusals` | `AssignSensorExportPath`, `FolderRefusals` | same rule, two copies; the world judges per session, the controller per registration |
| Which sensors are in the session | `IsSessionSensor` (computed from mode) | `SessionSensors` (a recorded set) | different mechanism |
| A sensor joining mid-session | init, or `OnRecordingSessionStarted` | the same two branches | same code twice |
| A sensor leaving mid-session | `OnRecordingSessionEnded`, cannot rejoin | `OnRecordingSessionEnded`, may rejoin | differs |
| Frame counter and previous-capture time | `TotalFramesCaptured`, `PreviousGlobalCaptureNs` | `CurrentFrameNumber`, `PreviousCaptureNs` | same idea twice |
| When to capture | follows WORLD time, carries the remainder, never captures one instant twice, counts skips | adds the tick delta, drops the remainder, no instant check | **differs — the controller's is wrong** |
| Synchronous capture flag | `bSynchronousCapture` | `bSynchronousCapture` | same |
| Write stale metadata once per tick | `FlushSensorMetadata` (tick and before each capture) | loop in `TickComponent` (tick only) | differs |
| Tell the output sinks a session opened / closed | `NotifySessionStarted/Ended` | the same | same |
| Stop order: close sensors, flush files, tell sinks | `StopRecording` | `ShutdownSensors` + `StopCapturing` | same order; the controller also shuts its sensors down |

Only the world recorder has: tracked actors, frame costs, deterministic landscape grass, the session folder marker
and `fresh`, per-session file claims, the per-sensor capture report, and start / stop / status / capture over RPC.
Only the controller has: pause and resume.

## Decision

1. **One class, `FSensorCaptureDriver`** (plain C++, in `Control/`), owned by value by the world recorder and by each
   controller. It owns:
   - the member sensors, the folder each was given, and the refusals;
   - the session: whether one is active, root folder, id (as built: Paused is the controller's own state, and the
     sink list stays with the owner, which passes it in);
   - the frame counter and the previous capture's time;
   - the cadence (below);
   - the synchronous flag;
   - join and leave during a session;
   - the per-tick metadata flush, and the same flush before every capture;
   - the stop order: every sensor closes the session, queued files are flushed, the sinks are told.

   **As built (testbed 2.1c B1).** The per-tick work is one call, `FSensorCaptureDriver::Tick(Owner, WorldNow, Mode,
   Step, bSynchronous)`: the metadata flush every tick, the cadence (an invalid step is one Error per session and a
   rebase), the one copy of the skip lines, and the capture. `Capture` also dispatches the world's pending late-spawn
   rescans first, for every owner — the world's Manual `capture` included, which did not dispatch them before.

2. **One cadence.** The world recorder's, moved into the driver unchanged: `ConsumeFixedTimestep` on the WORLD-time
   difference between ticks, one step carried, extra steps skipped and counted, and an instant already captured is
   never captured again. The controller's own accumulator is deleted. This is the fix for "30 Hz asked, 25 Hz
   delivered at 100 Hz ticks".

3. **The owner says who belongs and what is extra.** The driver takes two things from whoever owns it:
   - a rule for "do I drive this sensor" (world: mode `World`; controller: mode `Group`; owner's decision 2);
   - hooks around a capture: before the sensors render (world: tracked actors, grass), per sensor (world: cost and
     report), after (world: the frame-cost file);
   - one hook at session end, after the sinks are told and before the session stops being active (world: grass goes
     back to the engine, the skipped-step summary). Added while building step 2, so that ending a session is one call.
   The controller supplies two (as built; the draft said none): before a capture, its Warning that deterministic
   landscape grass does not cover it (ADR-0036); after, it keeps the capture's timing record and broadcasts
   `OnCaptureComplete` once the driver's capture has returned. Nothing whole-level moves into the driver.

4. **The driver does not decide when in the tick it runs.** Whoever owns it calls it: the world recorder at tick
   start, the controller from its component tick (owner's decision 1).
   **As built (testbed 2.1c B1).** Each owner keeps only this policy: WHEN it calls `FSensorCaptureDriver::Tick`, and
   which `ESensorCadenceMode` its own setting maps to (`Manual` for the world's Manual mode, a controller's Manual
   policy, or a paused controller).

5. **A sensor asks its driver for the frame number.** Segmentation stamps "this actor appeared at frame N" from the
   world recorder's counter even when a controller drives it. It will ask the driver that drives it, through one
   helper in `FSensorInterfaceUtils`, so a controller session's lifetimes are in its own frame numbers.

   **As built (step 4).** The helper is `FSensorInterfaceUtils::FindCaptureDriver(Sensor, OutOwner)`, which returns
   the driver read-only. Its rule, in order: the driver whose RUNNING session holds the sensor
   (`FSensorCaptureDriver::HoldsInRunningSession`: the recorded set, initialized or not) — the sensor's target
   controller's first, then the world subsystem's — whatever the sensor's mode says by now; with no session holding
   it, the owner its mode names (`FSensorInterfaceUtils::FindOwnerByMode`, which the sink resolution and
   `IsInRunningSession` now use too; each owner's `DrivesSensor`, `RegisterSensorWithControllers`, segmentation's
   `HasTickFlush` and the camera's `landscape_grass` record still decide from the mode themselves); null for a
   sensor nothing drives — Manual, or Group with no controller. Three things go through it:
   - segmentation's lifetime frame numbers (`GetRecordingFrameNumber`); with no driver, the frame numbers the
     sensor's caller captures with (the next number after its last capture);
   - per-session file claims (the IMU's CSV): `FSensorInterfaceUtils::ClaimSessionFile` claims on the driver found
     (the one write a sensor makes into its driver), so a controller session has them (the second correction under
     decision 6). A Group IMU asked the WORLD's claims before, so this changes two things: a replacement inside one
     controller session appends, and a second controller session inside one running world session starts the file
     again where it appended. With no driver the file is started on every pin;
   - `capture_point` in every `sensor_config.json` (owner's decision 1), from the driver's owner
     (`ISensorCaptureDriverOwner::GetCapturePoint`): `tick_start` (world, EveryFrame / FixedTimestep),
     `tick_pre_physics` / `tick_post_physics` (controller: the tick group in force, not the policy as written),
     `on_request` (the world's Manual `capture`, a controller's Manual policy), `caller` (no driver). It labels the
     session, not a frame, and is the owner's configuration when that config was written — at session end
     segmentation and cube restate it from the configuration then in force, other cameras repeat the opening value.
   A sensor leaving a running session is removed from the recorded set AFTER it closed the session, so what it
   writes while closing still finds its driver. Not routed through the lookup, on purpose: the sink list
   (`FSensorOutput::ResolveSinks`) and the mode-change refusal (`IsInRunningSession`) stay on the mode ladder alone —
   "the session that holds it wins" would change their results (a session sensor whose mode was written to Manual
   emits to its own sink list; a sensor its session refused is still refused a mode change).

6. **Session behaviour is the same in both**, taking the world recorder's rule wherever they differ:
   - folders are judged per session;
     > **Note, 2026-10-05.** "Per session" is one driver's view, and it left a gap between drivers: two
     > spawned copies of one Blueprint carry the same class-default `RS_Name`, each with its own
     > controller, and neither session saw the other. A world-level set of claims
     > (`FSensorExportClaims`, held by `USensorWorldSubsystem`) now sits beside the per-session rule:
     > while a session RUNS it holds each of its sensors' resolved folder and, for every sink in the
     > sensor's list that addresses records by export name (`ISensorSink::GetExportNameAddress`: `ros`,
     > not `files`), the address that sink gives the sensor; a sensor of another driver's session that
     > would take either is refused exactly as a taken folder is. The folder rule inside one session
     > is unchanged; the sink-address rule holds within a session as well as across them (two sensors
     > of one session that `ros` gives one topic prefix — `Cam-1` and `Cam_1` — are two folders and
     > one destination: the second is refused whole). A session that has ended holds nothing.
   - a sensor that left a running session does not rejoin it;
   - starting from Paused resumes; it does not reset the frame counter;
   - per-session file claims (`ClaimSessionFile`) and the `.rs_session` folder marker come from the driver, so a
     controller session gets them too;
   - pending late-spawn rescans are dispatched before a capture, so a controller capture in the tick an actor
     spawned sees it labelled.

   **Correction (2026-10-02, while building step 3).** Two parts of the fourth bullet did not land with step 3:
   - *The `.rs_session` marker is withdrawn for a controller session.* Nothing reads it there: it exists so
     `start_recording(fresh=true)` can tell a session folder it may delete, and a controller session has no `fresh`
     (see "Not in this decision"). And a controller's root is its `OutputPath` itself, with no session level
     (owner's decision 4), so the folder is shared with whatever else writes there — a marker would name it
     deletable. The world recorder still writes it for its own sessions. The line under **Consumers** is corrected
     to match.
   - *Per-session file claims move to step 4.* The claims live in the driver (`ClaimSessionFile`), but a sensor
     still asks the world recorder for them, so a controller-driven sensor does not reach its own driver's. That is
     the same lookup as decision 5 (a sensor finds the driver that drives it), so it lands with it. (Built with
     step 4: see "As built" under decision 5.)

   Built in step 3 beyond the list above, each taking the world recorder's rule: `StopCapturing` no longer shuts the
   sensors down (owner's decision 3); the metadata flush runs before every capture; a capture never initializes a
   sensor, and captures the sensors the session took in (a driven sensor outside that set is named in a Warning,
   once per session); `CaptureNow` needs a running session, as the world's `capture` does; a folder refusal is
   reported only while its session runs; and the shared cadence no longer counts skipped intervals when a
   controller's interval is changed mid-session.

7. **What stays frozen.** The RPC surface: no new method, and `attach_controller`'s `tick_policy` strings
   (`EveryFrame`, `FixedInterval`, `PostPhysics`, `Manual`) keep their names and meaning. The controller keeps its
   public C++ / Blueprint functions (`StartCapturing`, `StopCapturing`, `CaptureNow`, …); they call the driver.
   *Amended 2026-10-22 by ADR-0044:* the RPC surface is no longer frozen — the schema is its contract, and new
   methods, tighter checks and structured errors are allowed. The `tick_policy` strings keep their names and meaning.

## Not in this decision

Left as they are, each already marked at its code line:

- DVS ignores the synchronous request (its GPU generator has its own readback mode). *(Closed 2026-10-05, commit
  `87dc51f`, under RS ADR-0040's amendment: a synchronous capture reads that frame back on the generator's blocking
  path and exports it before the capture returns.)*
- Only the world's Manual `capture` waits for files to be on disk; the two synchronous options hand frames to the
  sinks and return. The driver exposes the flush; who waits is unchanged.
- `rescan_controller` reconciles a changed thermal tag value only for its own sensors.
- Auto-start is native on the controller and a content Blueprint for the world.
- A controller session has no RPC for start / stop / status / capture, and no `fresh` (both are RPC features).
- Deterministic landscape grass still covers world sessions only (ADR-0036).

## Owner's decisions (2026-10-02)

1. **The controller keeps capturing inside the tick; the world keeps capturing at tick start.** Both stay, and the
   difference is named: the driver records which point it was called at in `sensor_config.json`. Reason: a host that
   steps the level (the downstream renderer) needs the frame of step N to exist when step N returns; a capture at tick start would
   hand back step N-1. `PostPhysics` exists only because the controller captures inside the tick.
   Verified by `RealisticSensors.DrivenBy.ControllerFrameJoinsNextWorldFrame`: a controller frame and the NEXT tick's
   world frame carry the same `capture_end_ns`, and within one tick the controller's is one `DeltaSeconds` later.
   Its two limits: the fixture writes the engine's order itself (the tick-start broadcast at T, `TimeSeconds = T + dt`,
   then `TickComponent`; `UWorld::Tick` is not run), so it holds only while the engine keeps that order; and it checks
   the STAMPS, not that the two frames show the same world state.

2. **`WorldPriority` is deleted; the default mode becomes `World`.** Traced before deciding: it was written
   (`d9d87065`, 2026-01-15) as "the controller is the fallback if there is no world subsystem". The subsystem exists
   in every game world (`ShouldCreateSubsystem` = `IsGameWorld()`, older than the mode), and a controller starts only
   at `BeginPlay`, which a non-game world never reaches — so the fallback has never fired in a running game and the
   mode has only ever behaved like `World`. Owner: if a "no world recorder" case is wanted later, it is built
   deliberately then. Saved maps and Blueprints carry the old name: a name redirect and a resave, in its own commit.

   **As built (step 5) — carried out.** `ESensorControlMode` is `Manual`, `Group`, `World`; `World` is the default.
   The two owners' rules are one mode each (`USensorWorldSubsystem::DrivesSensor`: `World`; `USensorController::
   DrivesSensor`: `Group`), `RegisterSensorWithControllers` registers a sensor with one owner, and
   `FSensorInterfaceUtils::FindOwnerByMode` has no "without a subsystem" arm. One thing a consumer can see follows
   from "one owner": a default-mode sensor is no longer a MEMBER of its actor's controller (it was a member the
   controller never captured), so that controller no longer rescans, counts or tick-flushes it, and a controller
   with no `Group` sensor has no members and runs no capture at all (`docs/merge-to-5.8.md`; test
   `RealisticSensors.Core.ControlMode.OneOwnerPerMode`). The redirect is one enum VALUE
   redirect (`WorldPriority` → `World`) in the plugin's `Config/DefaultRealisticSensors.ini`, kept as data tolerance
   (test `RealisticSensors.Core.ControlMode.StoredWorldPriorityLoadsAsWorld`). The resave was not needed where this
   was built: no `.uasset` / `.umap` under the plugin's `Content` or the building project's stores the name (the
   default is not serialized). `attach_sensor`'s `control_mode` no longer accepts the string, and an unrecognised
   or non-string value is now refused (-32602) where it silently attached a `World` sensor. `sensor_config.json` `control_mode`
   reads `ESensorControlMode::World` for a default-mode sensor (it read `...::WorldPriority`).
   Correction 2026-11-02: `docs/merge-to-5.8.md` (the RS merge notes) is archived and is not in the public repository.

3. **Stopping a controller no longer shuts its sensors down.** The world's rule for both: stop closes the session;
   shutdown happens when the sensor or the controller leaves play.

4. **A controller's folder stays `<output>/<actor>/<sensor>`, with no session level — on purpose.** A controller is
   actor-specific and its output sits outside the world session's tree so that is plain to see; a user who wants a
   subfolder sets the controller's `OutputPath`. Consequence accepted: two runs into one output share a folder.

5. **Order of work**, each step its own commit and green before the next:
   1. the cadence into a shared place; the controller uses it (fixes 25 Hz; test red first);
   2. the driver, with the world recorder moved onto it and **no** behaviour change — the S12 golden and the
      staircase in both modes must come out identical;
   3. the controller moved onto it; each behaviour change in decision 6 with its own test, red first;
   4. segmentation's frame number from the driver;
   5. `WorldPriority` deleted.

## Gates

- RS automation (351 today) plus the new tests; every new test red before its fix.
- The staircase, 15 stages, direct and reattach.
- The S12 golden check: unchanged bytes after step 2. If it must change later, the diff is named line by line.
- The thermal host project's `tools/drive/verify_mover.py` (16 checks).
- For the controller path: a rendered stepped run in the downstream renderer (rig and `BP_Iris`), every frame through
  the last tick, no gap.

## What would make it wrong

- **A hook that needs to reach back into the driver's state mid-capture.** If the world's extras cannot be written as
  "before / per sensor / after" hooks (plus the one at session end), the split is in the wrong place. Tracked actors and grass read only the timing
  record and the member list today; frame costs read only the per-sensor timings.
- **A third way to drive sensors** with a different idea of a session (for example a host that captures sensors one
  at a time at different world times). The join key in ADR-0034 assumes one capture per frame for all members.
- **The golden changing in step 2.** That step is meant to move code, not behaviour. A changed byte means the two
  copies differed somewhere this table does not list, and the table is to be corrected before going on.

## Consumers

Lines for the RS merge notes when this lands: the controller's fixed-interval rate is now what was asked for;
`StopCapturing` no longer shuts sensors down; `WorldPriority` is gone (`World` is the default); a controller's output
folder does NOT gain `.rs_session` (withdrawn: the correction under decision 6).
