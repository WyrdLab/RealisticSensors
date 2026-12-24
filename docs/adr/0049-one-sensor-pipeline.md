# 0049 — One sensor pipeline: collect on the game thread, compute on a worker, deliver a capture later

> **Status (2026-11-14): Accepted and built; the full lane not run.** The owner agreed the plan of testbed perf 3d
> on 2026-11-13 ("agree to plan", no corrections). The plan lists nine decisions, worded by the session (the plan's
> author) and agreed by the owner with the plan; they are cited below as "owner's decision N", and their wording is the
> plan's, not the owner's own. The plan also carried the session's own calls (a standalone worker class, a pool RS owns,
> one frame at a time per sensor, the cube and the DVS readback left for later, this ADR); the owner agreed them with
> the plan. Every other choice, made while building without the owner, is marked "the session's" where it appears. Built
> in steps 1-8 (RS `6dec481e` to the commits of step 8, on branch `5.8`, not pushed at the time of writing). **Not
> done:** step 9's full lane (its repeated, untraced measurements were taken on 2026-11-14, under "Measured result",
> and changed the pool's default to one thread, decision 5) and step 10 (the ROS hand-over off the game thread, a
> design note for the owner first). Two deviations from the plan are listed under
> "Deviations from the plan". Amends ADR-0035 and ADR-0041 (dated blocks at their foot).
>
> **Amended 2026-11-15 (testbed perf 4 step 1):** a frame's per-pixel loops run on a second pool RS owns, not on the
> engine's task workers, and both pools are sized from the core count (decision 5); a sentence of "Measured result"
> is corrected. The text below is left as written; the amendment is at the foot.
>
> **Amended 2026-11-16 (testbed perf 4 step 2):** segmentation and the event camera's source picture are read where
> they landed instead of converted, segmentation makes its images in one walk, and whole-picture arrays are reused
> (`RS::RecycledArrays`); with the measured result, what was not done, and what a consumer sees for steps 1 and 2
> together. The amendment is at the foot; it names the earlier sentences it replaces.
>
> **Amended 2026-12-24:** depth, optical flow, thermal, the cube and the LiDAR's file contents are on the pipeline; only
> the IMU is not. The pipeline is a class of its own, `FSensorFramePipeline`, which a sensor owns. The amendment is at the
> foot; it names the earlier sentences it replaces.

## In plain terms

A camera sensor renders a frame, the GPU copies it back a few frames later, and then something has to turn those
pixels into files: tonemap them, look up class ids, paint an event image, build the metadata. Until this work every
camera sensor did that per-pixel work itself, in its own code, on the game thread, the thread that also runs the
game. On the testbed's "issue rig" (one RGB, one DVS and two segmentation sensors at 1024x1024) the game thread
spent most of each frame on it.

Now there is one shared pipeline. Each frame goes through three steps:

1. **Collect** (game thread): the frame's landed pixels are taken from the readback queue, with a copy of the
   settings the frame was captured with.
2. **Compute** (a worker thread): one function turns those pixels and settings into finished records. It touches
   nothing else.
3. **Deliver** (game thread, at the sensor's next capture): the finished records go to the sinks, in frame order,
   and the live view and the counters are updated.

A sensor that joins the pipeline writes only what is its own: which readbacks make its frame, what it copies at
capture, and the compute function. The threading, the order, the waiting and the dropping are shared. Frames reach
the sinks one capture later than before; every byte written is the same.

When the pipeline falls behind the capture rate, a recording session chooses one of two behaviours for the whole
session: **wait** (the default: the capture slows down and nothing is lost) or **drop** (the capture keeps its rate,
and whole frames are dropped before they are computed, and counted).

## The problem, as measured

The testbed's traced run of its issue rig (one RGB, one DVS and two segmentation sensors at 1024x1024, EveryFrame,
109 traced frames, Unreal Insights), game thread, per frame. The trace was taken on 2026-11-13 (exported 09:57 local
time) on the perf 3c build (RS `96a9f8f7`; its review fixes, `22eba25f`, were committed at 10:46); the audit then
READ the code at RS `330c4042` (committed 13:13), the start of this work:

- the sensor capture: **74.3 ms**, of which 64.3 ms was handling frames already back from the GPU
  (`RS_Camera_ProcessCapturedData`) and 2.6 ms issuing the captures (`RS_Camera_CaptureScene`);
- inside it (nested, they do not add up): segmentation's export 29.1 ms (two sensors), the half-to-float widen in the
  readback poll 14.6 ms, the DVS's source RGB 13.1 ms, the live-view upload 5.9 ms, room-making 4.6 ms, and about
  10 ms of `ParallelFor.Wait` under segmentation: the parallel loops were fork-join, so the game thread waited for
  its own loops.

The same run's frame time was 77.5 ms per frame; its render thread, 68.3 ms (the median of the run's per-frame
render-thread time), of which 46.6 ms the six sensor renders. Three traced runs before this work (this one and the two
file-only runs of step 0) read 68.1 to 68.7 ms of render thread and 12.79 to 12.85 fps. The capture base already shared
the capture, the readback queues, the frame pairing and the session-end drain (ADR-0035); what was not shared was the
per-pixel stage.

The ROS sink's own cost was measured first (step 0, owner's decision 8: above about 5 ms per frame, back to the
owner): handing the issue rig's frames to the ROS sink cost the game thread about 31 ms per frame with nobody
subscribed and about 78 ms with a subscriber on the raw image topics. The gate tripped. The owner: "continue as
planned ros in a new step"; the session read that as this plan unchanged, with the ROS hand-over as step 10 (not
done).

## Decisions

1. **The shape (owner's decision 1).** Three steps per frame.
   - **Collect, on the game thread.** The sensor's readback queues are polled for the frame the rendezvous decided
     (ADR-0035), raw: `FSensorAsyncReadback::PollRawForFrame` hands the landed bytes over by move, unconverted. The
     frame's capture-time copies are taken out of their stores. *Why here:* a poll issues render commands
     (`SensorAsyncReadback.cpp`), and the rendezvous discards a companion its export did not poll, so segmentation's
     instance pass is polled inside the same collect.
   - **Compute, on a worker.** One function per frame returns the finished output (`FCameraFrameOutput`: its timing,
     its records, its live-view pixels, the sensor's own extension). It converts the bytes
     (`FSensorAsyncReadback::ConvertToColor` / `ConvertToLinear`) and runs the per-pixel work. It touches no engine
     object, no sink, no export queue, no shared counter and no live member of the sensor, and it never waits on the
     game thread. *Why:* the ROS sink is game-thread only (`check(IsInGameThread())` in the ROS bridge's transport);
     an export submitted from any thread but the game thread is skipped at once when the queue is full (ADR-0041
     decision 4), so a worker that emitted would lose files where the game thread waits; the sensor, its sinks and
     the export queue are game-thread objects with no lock; and the game thread may itself be blocked waiting on
     this very function (a cap wait, a flush), so a function that waited on the game thread would deadlock.
   - **Deliver, on the game thread, in frame order, one capture tick later (owner's decision 6).** At the start of
     the sensor's next capture the finished frames are handed to the sinks in the order they were collected, the
     live view is uploaded and the frame metadata written; a frame not finished yet waits for a later capture. One
     sensor's frames compute one at a time, in order; different sensors compute in parallel (the session's call in
     the plan: it keeps the state a sensor carries from frame to frame safe).

   Where it lives: `TSensorFrameWorker<Result>` (`Public/Core/SensorFrameWorker.h`, a standalone class any sensor
   can own) and, for camera sensors, `UCameraSensorBase` (`Public/CameraSensors/CameraSensorBase.h`): the rendezvous
   export callback gathers (`GatherAndSubmitFrame` → the sensor's `GatherFrame` → `SubmitFrameCompute`), and the
   capture's start delivers (`CollectFinishedFrames` → `DeliverFrame`).

2. **The sensor contract.** (The plan's decision 1 says a sensor supplies what to render and one function from
   buffers and a settings copy to finished outputs; the virtuals below are the session's design of that.) A camera
   sensor gets the pipeline by default when it says so and supplies its own parts:
   - `ComputesFramesOnWorker()` returns true (a class decision, read at init).
   - `GatherReadbackSlots` lists the queues one frame is made of (unchanged from ADR-0035), and `CapturePasses`
     enqueues them through `EnqueueSlotReadback`.
   - `RecordFrameSettings(Frame)`: Super first (the base's `FCameraFrameSettings`: identity, sink list, raster,
     `bIsHDR`, the frame-metadata switch), then the sensor's own copy of whatever its compute reads, into a
     `TCapturedFrameStore<T>` (`Public/Core/CapturedFrameStore.h`) of the base's capacity
     (2 x `FSensorAsyncReadback::MaxPendingRequests`). `ReleaseFrameSettings(Frame)` releases its own copy and calls
     Super; `TeardownSensor` empties its store.
   - `GatherFrame(const FReadbackFrame&, FCameraFrameCompute& OutCompute)`: on the game thread, inside the frame's
     export scope (`GetFrameSettings`, `IsFrameHDR` and `GetFrameRaster` read the frame's capture-time settings).
     Poll each slot the frame `Has()` raw (`PollAsyncRawFrameForFrame` for the base queue), take the sensor's own
     copy, read the live-view switch, and hand back a function that owns everything it reads by value (or as shared
     read-only payloads). Nothing landed: leave `OutCompute` unset, return true. A copy missing: an Error, return
     false (the frame is refused: decision 3).
   - The compute function returns `FCameraFrameOutput` with its `Records` (`FCameraFrameRecord`: an image, or with a
     `DataEncoding` a data file), optionally `Visualization` (an LdrImage payload at the frame's raster, which may
     be one of the records' payloads, shared) and an `Extension` (`FCameraFrameExtension`, for the sensor's own
     delivery). The base fills `Settings`.
   - Optional, on the game thread at delivery: `DeliverFrameMetadata` (the base writes the frame metadata with the
     records' `output_files`) and `OnFrameDelivered` (what the sensor does per delivered frame). Neither may flush
     or collect the worker (a nested delivery is refused).
   - **What the compute function must never do:** touch a UObject, a sink, the export queue or a live sensor member;
     write a shared counter; wait on the game thread; or wait for another sensor's frame (decision 7). Its result
     must be safe to destroy on any thread (a frame cancelled at destruction is freed where it finished). And what
     runs at delivery (`DeliverFrameMetadata`, and `PopulateFrameMetadata` under it) runs one capture after the
     frame's capture: it reads the frame's own data (its output, its settings copy), never the sensor's live members.
   - A sensor whose frames do not come through the rendezvous (the DVS: its generator owns the frame) collects its
     own: it takes its copies (`TakeFrameSettings`) and hands each step over with `SubmitFrameCompute`; the base's
     delivery, flush points and accounting are the same.

   Sensors on the pipeline: RGB (step 4), segmentation (step 5), the DVS's source RGB and batch work (step 6)
   (owner's decision 2). Not on it: depth, optical flow, thermal, the cube, LiDAR and IMU (decision 2 put thermal,
   the cube and LiDAR later, thermal first; depth and flow: see "Deviations from the plan").

3. **Capture-time settings (owner's decision 3), and the refusal (the session's).** A frame is written with the settings
   in force when it was CAPTURED: everything its export reads of the sensor is copied at its capture and travels with
   it. A setting changed mid-session applies from the frame captured after the change. The session's choices, made while
   building: a frame whose copy is missing is not exported (one Error naming the sensor and the frame), never exported
   with the settings of the moment: built from the sensor now, its records could go to another frame's sinks, folder or
   outputs, and once the work runs on a worker that read of the live sensor would be a data race; and a refused frame
   counts as lost (`session_stats` `frames_unaccounted`, the LOST DATA line), not as exported (it first counted as
   exported; changed in step 4). Segmentation's class, instance and colour tables are among the copies (step 1: a frame
   in flight when a tracked actor was released or registered was decoded with the later tables; two tests were red
   before the fix). Recording the settings per frame in the output is not part of this (owner's decision 3).

4. **Handed to the worker = exported; the flush points.** (The session's design rule for steps 4-6, so the output
   stays byte-identical.) A frame counts as exported when it is collected, as it did when it was written in the same
   tick. So every place that used to find it already written now flushes the worker first and delivers it, under
   the folder, session and frame number of its capture: a synchronous capture (inside the call), a session start,
   a session end (before the final `session_stats` and before the sinks hear the session ended), an export-path
   change, `SetFrameCounter`, teardown, and a sensor's own points that must follow the frames already collected
   (segmentation's `instance_map.json`, the DVS's `FlushPendingEvents` and its diagnostic table's close). Only the
   destruction of the sensor without `EndPlay` cancels what is in flight. All of them call
   `UCameraSensorBase::FlushFrameWorker`.

5. **The pool and `rs.FrameWorker.Threads`.** One pool for every worker, `RsFrameWorkerPool`, owned by RS (as the
   export pool is, ADR-0041), created by the first submitted frame and destroyed at module shutdown; with no pool a
   frame is computed on the submitting thread. Its size is the console variable `rs.FrameWorker.Threads`, read
   once when the pool is created (set it at startup: an ini's `[ConsoleVariables]` or
   `-ini:Engine:[ConsoleVariables]:rs.FrameWorker.Threads=N`). 0 = the default: **one thread**, at slightly below
   normal priority. The default is the session's choice on 2026-11-14, made while the owner was away, from the
   pool-size sweep under "Measured result"; the owner may reverse it, and the variable overrides it (any value from
   1, at most 64). It replaced the default built in steps 3-8, a quarter of the logical cores, at least 2, at most
   16, which had not been measured when it was built and was never published. A worker holds at most 8 computings
   submitted and not yet collected (the readback queues' depth; the session's choice, not measured); at the cap the
   submitter waits for the oldest (decision 6).
   **Known limit:** the computes fan their per-pixel loops out through the engine's `ParallelFor`
   (`RS::ForEachPixelParallel`), that is onto the engine's task workers. So `rs.FrameWorker.Threads` bounds how many
   frames are computed at once, NOT how many cores their loops use: the pipeline's load beside the render thread is
   not set by this variable alone. The sweep is this limit's consequence: more pool threads put more frames' loops
   onto the same task workers at once, where they compete with each other and with the render thread's tasks. With
   16 threads the render thread was about 5 ms per frame slower on the issue rig, and about 37 ms on an eleven-sensor
   rig, than with one; one thread kept up on both (no cap wait, nothing lost).
   *Amended 2026-11-15:* the known limit is gone (the loops run on RS's loop pool, `RsPixelLoopPool`,
   `rs.PixelLoop.Threads`) and the default is no longer one thread: both pools are sized from the logical core
   count. See "Amendment, 2026-11-15" at the foot.

6. **Falling behind: the session's backlog policy (owner's decision 4).** The owner's decision 4, as the plan records
   it: *one session-level setting, "wait" (default: capture slows, nothing lost) or "drop" (capture keeps its rate,
   whole frames dropped and counted). In 3d it governs the new worker stage and DVS. The GPU readback queue (drops,
   ADR-0035) and the file export (waits, ADR-0041) keep their fixed behaviour for now. One setting, no per-sensor or
   per-stage choice.*

   As built: `ESensorBacklogPolicy` (`Wait` / `Drop`), set by `start_recording`'s `backlog_policy` (`"wait"` /
   `"drop"`), `USensorWorldSubsystem::StartRecording`, or a `USensorController`'s `BacklogPolicy`; the capture driver
   hands it to every sensor it takes in and gives `Wait` back when the sensor leaves or the session ends. Every
   `sensor_config.json` states it (`backlog_policy`). Every name is the session's, not the owner's: the parameter
   and its values, the `session_stats` keys and the reply fields below. So is everything under this decision that
   the owner's text does not say: where and how a frame is dropped, what is never dropped, and the DVS rules.
   - **Wait:** at the worker's cap the capture waits for the oldest frame and delivers it; counted in
     `session_stats` `frame_worker_waits` / `frame_worker_wait_ms`. The DVS's own full queues wait, counted in
     `generator_waits` / `generator_wait_ms` and `source_rgb_waits` / `source_rgb_wait_ms`. One of those waits is
     NEW in this work, the session's choice (RS `892e70eb`), which the owner may reverse: the CPU generator's
     empty-window captures (several captures at one world instant) now wait for room at its limit, as its other
     captures did; before, they queued without limit, and a burst past 16 lost the oldest frames' capture-time copies.
   - **Drop:** a frame is dropped WHOLE, before anything of it is polled or computed, and only where "wait" would have
     blocked (the session's rule): the frames that have finished are delivered first
     (`UCameraSensorBase::MakeFrameWorkerRoom`; for the DVS also `UDVSSensor::HasRoomForStep`). The camera base decides
     it in `ExportDecidedFrame` (`FReadbackRendezvous::EExportResult::DroppedByPolicy`); its companions are discarded
     with it; its number is skipped; its capture-time copies are released (`ReleaseFrameSettings`); it is counted in
     `session_stats` `frames_dropped_by_policy` and the `stop_recording` reply, with one Warning per sensor at session
     end (not the LOST DATA line). A synchronous capture and the session-end drain never drop.
   - **The DVS under drop.** A frame is dropped at its capture, before its generator takes it
     (`UDVSSensor::DropsFrameByPolicy`), when the worker has no room for its steps, the frames taken and not yet
     handed over would exceed `UDVSSensor::MaxFramesTakenAhead`, the generator's queue is full, or its source RGB
     would reach the in-flight limit. **A frame the generator took is always delivered whole** (the session's
     invariant, set after the first review of step 7 found taken frames could be lost). The bound of 8
     frames taken ahead is the session's choice (the readback queues' depth: each such frame holds an entry in two
     stores of 16); it counts batches the generator has READY as well as those not ready, which both generators'
     own limits leave out. No event window is lost across a dropped frame: the next frame's window starts at the
     last render the generator took. The event stream after the gap equals a session without the drop only when
     every pixel changes monotonically across it, no refractory period or event cap suppresses an event, and the
     timestamps are not a Global stochastic stream.
   - **What drop does not guarantee:** that a readback which never lands is given up (it needs a hung GPU readback;
     untested); that a taken frame keeps its copy when 8 or more readback failures pile up behind it (loud: Errors
     and the LOST DATA line; untested); a bounded tick time on the readback queues or the export queue, which keep
     their own behaviour. `drop` has run only in unit tests, never in a rendered session.

7. **Derived sensors (owner's decision 9: build nothing, keep it possible).** A derived sensor reads another
   sensor's frame (a depth-from-RGB, events from another camera). Nothing is built for it. What keeps it possible:
   - the worker is a standalone class (`TSensorFrameWorker`), not code inside the camera base: any sensor can own
     one, whatever its base class;
   - what a frame shares is read-only: payloads are `FSensorPayloadRef` / `TSharedPtr<const ...>`, never changed
     once made, safe to read from any thread (the live view and the file sink already share one payload; the DVS's
     batch is shared by its compute and its deferred file encodes).

   How one would join, as built today: at the source sensor's delivery (game thread), hand the derived sensor the
   delivered output's payloads and timing; the derived sensor copies its own settings and submits its own compute
   to its own worker, keyed by the source frame's number. As built, the worker's input is a frame key and a function
   that owns what it reads, not a table of named buffers as the plan worded it; and a source's landed readback bytes
   are moved into its own compute, so a derived sensor reads the source's OUTPUT, not its raw readback, unless the
   source shares that buffer too. **The one thing it must not do:** wait inside a compute function for another
   sensor's frame. The pool has a fixed number of threads; a compute blocked on a frame that is queued behind it, or
   on a sensor whose frame is blocked in turn, can hold the threads that frame needs. A compute function that never
   returns hangs `Flush`, the cap wait and module shutdown (no timeout, by the worker's contract).

8. **One shared place per optimization (the owner's aim for this work).** Each optimization lives in one place every
   sensor on the pipeline uses; where a sensor keeps its own path, the code says why (`NOTE:`) or what the proper
   version is (`DEBT:`).

   | Optimization | The one place | Used by | Exceptions, and why |
   |---|---|---|---|
   | Raw poll, conversion on the worker | `FSensorAsyncReadback::PollRawForFrame`, `ConvertToColor` / `ConvertToLinear` | RGB (`PollAsyncRawFrameForFrame`), segmentation (both passes), the DVS source RGB | The DVS polls its own source RGB queue (its frames are not the rendezvous's; `LandSourceRgb` NOTE). The GPU DVS generator's own buffer readback: `DEBT` in `DVSEventGenerator_GPU.cpp`. |
   | Capture-time settings | `FCameraFrameSettings` in `TCapturedFrameStore`, `RecordFrameSettings` / `TakeFrameSettings` / `ReleaseFrameSettings` | every camera sensor | A sensor's own copy is its own store (RGB `CapturedOutputs`, segmentation `CapturedFrames`, DVS `CapturedDvsFrameSettings`), of the same template and capacity. The DVS records its copy in `ProcessCapturedData` (it carries the capture's camera). |
   | Collect → compute → deliver | `UCameraSensorBase::GatherAndSubmitFrame`, `SubmitFrameCompute`, `DeliverFrame` on `TSensorFrameWorker` | RGB, segmentation; the DVS through `SubmitFrameCompute` and `DeliverFrame` | The DVS hands over two steps per frame (source RGB, then batch) from its own hold/order logic, because its frame is completed by its generator, not by the rendezvous (NOTE at `UDVSSensor::SubmitFrameStep`). |
   | Flush points | `UCameraSensorBase::FlushFrameWorker`, called by the base's lifecycle hooks | every sensor on the pipeline | Sensors add their own calls before what must follow the collected frames (segmentation's map writes; the DVS's `FlushPendingEvents`, teardown and diagnostic table). |
   | The drop decision | `UCameraSensorBase::ExportDecidedFrame` + `MakeFrameWorkerRoom` + `ReleaseFrameSettings` | RGB, segmentation | The DVS decides at its capture (`UDVSSensor::DropsFrameByPolicy`), before its generator takes the frame; it uses the same `MakeFrameWorkerRoom` and `ReleaseFrameSettings` (NOTE there). |
   | Refusal and accounting | `TakeFrameSettings` (the Error), `FReadbackRendezvous` stats (`EExportResult`, `FramesDroppedByPolicy`) | every camera sensor | The DVS counts through the same rendezvous (`NoteExportedWithoutQueues`, `NoteLostWithoutQueues`, `NoteDroppedByPolicy`) because its frames do not pass its queues. |
   | Frame order, pairing, room-making, drain | `FReadbackRendezvous` (ADR-0035) | every camera sensor | The cube carries a copy of the camera base's rendezvous capture/export/drain code: `DEBT` in `SceneCaptureCubeSensor.cpp`, for the cube's own step. |

## Deviations from the plan

1. **The worker's input.** The plan (decisions 1 and 9, and its step 3) described the stage's input as named,
   read-only, shareable buffers plus a settings copy. As built, the worker takes a frame key and a function that
   owns everything it reads; the raw landed readback buffer is MOVED into that function, not shared. For a derived
   sensor (decision 7) this means it can read another sensor's delivered OUTPUT payloads, which are shared
   read-only, but not its raw readback, unless the source sensor is changed to share that buffer.
2. **Depth and optical flow.** The plan's decision 2 said depth and optical flow join "only if cheap once the stage
   exists". They were not moved, and no assessment of their cost was made during the build. Both export like the
   RGB sensor did before (one readback, per-pixel loops, colorized images), so they follow the RGB pattern and are
   candidates for the next sensor step.

## Not in this work

Sharing one scene update across sensors (bounded at about 10 ms of the render thread on the issue rig, by a reading
of the engine source, not a run; its own idea, measured first, owner's decision 5); moving thermal, depth, optical
flow, the cube or LiDAR onto the pipeline; a ROS thread (step 10); per-pixel work on the GPU; recording the settings
of each frame in its output; the engine's cube capture; a larger change to how sensors are built; the backlog policy
reaching the GPU readback queues and the file export.

## Known debts this work left

- `DEBT:` the GPU DVS generator's own GPU readback and event assembly on the game thread
  (`Private/CameraSensors/DVS/DVSEventGenerator_GPU.cpp`): about 3.7 ms per frame of what is left of the DVS on the
  issue rig's game thread; the proper version reads the event buffer back through the shared `FSensorAsyncReadback`.
- `DEBT:` segmentation's instance slot list is read live, on the game thread, at each tick
  (`Private/CameraSensors/Segmentation/SemanticSegmentationSensor.cpp`): a pass-mode switch while a frame is in flight
  exports it without its instance image or waits one capture.
- `DEBT:` optical flow's `.flo` header raster is the sensor's now, not the frame's
  (`Private/CameraSensors/OpticalFlowSensor.cpp`).
- `DEBT:` the cube's copy of the rendezvous capture/export/drain code
  (`Private/CameraSensors/SceneCaptureCubeSensor.cpp`).
- `FIXME:` part of the tail of a sensor detached mid-session goes to the wrong sink list
  (`Private/Core/SensorOutput.cpp`, `FSensorOutput::ResolveSinks`).
- Open, not marked in code: a paused controller session holds the frames it last collected until resume or stop; a
  capture made outside any session is written at the next session start; with a `ros` sink a sensor on the pipeline
  delivers frame N after the sensors not on it delivered frame N+1 and after `/clock` moved on (per-sensor order and
  stamps are unchanged: pair by `capture_end_ns`); a synchronous capture now waits on a pool thread of slightly
  below normal priority (its cost unmeasured).

## Measured result

**The traced runs, per step (with the old default pool).** The testbed's traced runs of the issue rig (one run per
column, each a single traced run; 2026-11-13 and 2026-11-14): before this work (the audit's run, the perf 3c build) →
after step 4 (RGB) → after step 5 (segmentation) → after step 6 (the DVS) → the step 8 build. Every build after
"before" ran with the pool's old default (a quarter of the logical cores, 2 to 16; decision 5). Milliseconds per frame
(medians), and frames per second:

| | before | step 4 | step 5 | step 6 | step 8 |
|---|---:|---:|---:|---:|---:|
| game thread, sensor capture scope (`RS_Driver_Capture`) | 74.3 | 73.2 | 50.5 | 18.1 | 17.0 |
| of it: RGB | 4.1 | 2.2 | 0.5 | 0.8 | 0.8 |
| of it: segmentation (two sensors) | 47.0 | 47.3 | 4.8 | 5.1 | 4.4 |
| of it: DVS | 21.3 | 21.9 | 42.9 | 7.7 | 7.7 |
| game thread, whole frame | 66.1 | 63.0 | 54.2 | 22.2 | 21.6 |
| render thread | 68.3 | 66.7 | 70.4 | 72.7 | 73.5 |
| frames per second | 12.8 | 13.1 | 13.8 | 13.5 | 13.2 |

(Two instruments: the game-thread and render-thread rows are medians of the run's per-frame CSV values, the scope
rows the trace's per-frame averages; they are not directly comparable.)
The DVS's rise at step 5 was a side effect (its remaining fork-join loops lost the engine's task workers to
segmentation's compute) and was gone after step 6, measured. On the 640x480 rig (RGB, segmentation, DVS; one traced
run each) the game thread went 15.7 → 15.8 → 12.8 → 9.4 → 9.5 ms (before, step 4, step 5, step 6, step 8) and the
frame rate 21.8 → 22.2 fps (before → step 8).

In these single runs the game thread went from about 66 to about 22 ms per frame (the traced capture scope 74.3 → 17
to 18 ms): it no longer grows with the per-pixel work of a sensor on the pipeline. The frame rate stayed about 13 fps,
within the run-to-run spread of single runs, and the render thread was 4-5 ms SLOWER than before (68 → 73 ms), the
cause then unproven. The pool-size sweep below accounts for it.

**The repeated, untraced runs (step 9; the testbed's untraced runs of 2026-11-14).** The final step 8 build,
EveryFrame on real time, on a machine with 128 logical cores, where the old default evaluates to 16 threads. Medians;
milliseconds per frame.

The `small` set, with the OLD default (16 threads), three repeats, against before this work (two repeats):

| rig | fps | game thread | render thread |
|---|---:|---:|---:|
| issue rig | 13.0 → 13.5 | 66.1 → 22.0 | 67.6 → 72.9 |
| issue rig without the DVS source RGB | 14.6 → 14.2 | 53.0 → 22.3 | 68.1 → 69.5 |
| the 640x480 rig (RGB, segmentation, DVS) | 21.8 → 22.3 | 15.2 → 9.7 | 45.8 → 45.0 |
| one RGB sensor | 60.5 → 58.1 | (not quoted) | 16.5 → 17.0 |

On the issue rig the per-sensor capture cost, all sensors together, went 71.1 → 13.3 ms.

The pool-size sweep on the issue rig, three interleaved runs per setting (an earlier three-run pair gave the same:
the old default 13.5 fps, render thread 73.1, game thread 22.0; one thread 14.5 fps, 67.9, 18.6):

| `rs.FrameWorker.Threads` | fps | render thread | game thread |
|---|---:|---:|---:|
| 1 | 14.6 | 67.7 | 18.3 |
| 2 | 13.9 | 71.3 | 21.8 |
| 4 | 13.5 | 73.4 | 21.7 |
| 0, the old default (16) | 13.5 | 73.3 | 22.0 |

Eleven sensors at 1024x1024 on one pose (5 RGB, 5 segmentation with instances, 1 DVS), two interleaved runs per
setting:

| `rs.FrameWorker.Threads` | fps | frame | render thread | game thread |
|---|---:|---:|---:|---:|
| 0, the old default (16) | 5.3 | 187.3 | 187.3 | 47.7 |
| 1 | 6.6 | 150.1 | 150.1 | 28.7 |

In every run of both rigs, at every setting, `frame_worker_waits` 0, `frame_worker_wait_ms` 0 and
`frames_unaccounted` 0: one thread kept up, nothing waited and nothing was lost.

What it shows: with the old default the computes slowed the render thread by about 5 ms per frame on the issue rig
and about 37 ms on the eleven-sensor rig, the size of the slowdown the traced runs showed; one pool thread removes it.
Why one is enough: each compute already spreads its per-pixel loops over the engine's task workers (decision 5's known
limit), so more pool threads only add frames computed at once, which compete with each other and with the render
thread's tasks for the same workers. So the default is now one thread (decision 5).

**The fps statement, for the build as shipped (default one thread):** the issue rig measured 14.5 to 14.6 fps
against 13.0 before this work; its render thread is back at its earlier level (67.7 to 67.9 ms against 67.6), and its
game thread went 66.1 → 18.3 to 18.6 ms. The plan had expected about 13 → about 15. The eleven-sensor rig measured
6.6 fps against 5.3 with the old default (not compared with before this work). More frames per second on the issue
rig need render-thread work (the scene update, the number of renders).

The same untraced set on the shipped build (default one thread, three repeats; the testbed's runs of 2026-11-14)
against before this work (two repeats), medians:

| Rig | fps | game thread ms | render thread ms |
|---|---|---|---|
| Issue rig | 13.0 → 14.6 | 66.1 → 18.2 | 67.6 → 67.5 |
| Issue rig without the DVS source RGB | 14.6 → 15.0 | 53.0 → 17.8 | 68.1 → 66.1 |
| 640x480 three-sensor rig | 21.8 → 22.2 | 15.2 → 9.2 | 45.8 → 44.8 |
| 640x480 rig without the DVS source RGB | 23.0 → 22.3 | 12.8 → 9.0 | 43.3 → 44.6 |
| One RGB sensor | 60.5 → 59.3 | 6.0 → 5.4 | 16.5 → 16.8 |

Every one of these rigs is paced by its render thread, before and after: where the frame rate moved by less than the
run-to-run spread (the three smaller rigs, spread up to 2.2%), this work did not make the rig faster; it made the
game thread cheaper.
*Amended 2026-11-15:* that sentence is wrong for two rows of the table. See "Amendment, 2026-11-15" at the foot.

Not measured: machines with few cores; rigs where a compute is serial and long (none on the stage today); the old
default on an 8-core machine (it evaluates to 2 there).

Output: the old build does not repeat itself byte for byte on RGB, depth, optical flow and the DVS (1-4 pixels, or
one event, in a few frames, with Lumen off); thermal, segmentation, LiDAR, the Lumen-off cube and TrackedActors
repeat exactly. At step 1 only segmentation, the one sensor step 1 touches, was judged: identical old-vs-old and
step-1-vs-old in both recording modes; two files of other sensors (optical flow frame 23 in EveryFrame, the GPU DVS
frame 42 in FixedTimestep) matched neither old run. From step 2 on, each step's capture was compared against a POOL
of earlier runs (two of the old build plus the accepted earlier steps' runs) with a per-file "equals one of the
pool" test, in both recording modes, and every file matched one; both goldens passed at each step. Step 3 touched no
sensor. Step 7's comparison differed only in `sensor_config.json`, by its new keys, and both goldens were re-recorded
for it, each then passing a separate check. Step 8's build passed both goldens and its capture comparison matched
the pool in both modes (the testbed's runs of 2026-11-14).

## What would make it wrong

- **A sink that must be fed from the frame's own tick.** Delivery is one capture later; a consumer that pairs
  sensors by arrival, or drops a ROS message older than `/clock`, sees the pipeline's sensors one tick late. Pair by
  `capture_end_ns` (ADR-0034).
- **A compute function that breaks the rule.** Nothing checks it; the result is a data race or a deadlock, not an
  Error. A reviewer reads every new compute function for what it captures.
- **A machine with few cores.** The pool competes with the game, render and RHI threads; its default of one thread
  is measured only on a machine with 128 logical cores, and a synchronous capture waits on its thread.
- **A compute that is serial and long.** One pool thread computes one frame at a time for every sensor; a compute
  that does not spread its loops over the task workers would hold the others back (none on the stage today; not
  measured).
- **The render thread.** Once it limits, moving more work off the game thread does not raise the frame rate.

## Verification

Automation (`-nullrhi`, the fast lane): `RealisticSensors.Core.FrameWorker.*` (order, cap, wait, flush, cancel, the
pool, nested calls; each checked red against a deliberately broken worker),
`RealisticSensors.CameraSensor.RgbOnWorker.*`, `RealisticSensors.Segmentation.OnWorker.*`,
`RealisticSensors.DVS.OnWorker.*`, `RealisticSensors.CameraSensor.CaptureTimeSettings.*`,
`RealisticSensors.Segmentation.FrameTables.*`, `RealisticSensors.DVS.CaptureTimeSettings.*`,
`RealisticSensors.CameraSensor.RefusedFrameIsLost.*`, `RealisticSensors.BacklogPolicy.*` (the test files are in
`Source/RealisticSensorsTests/Private/Tests/`; their headers say what each test pins and, for most groups, which
deliberate breaks turned them red). On a real GPU: the DVS group's output-pin tests (step 6). Live: the goldens and
capture A/B above, per step; the full lane is step 9.

## Consumers

What a consumer sees: RGB, segmentation and DVS records reach the sinks one capture later; the capture-time
settings rule; refused frames counted as lost; the backlog policy's parameter, keys and reply fields (decision 6);
the DVS's `generator_frames_dropped_overflow` key deleted; the new pure virtuals `ISensorInterface::
SetSessionBacklogPolicy` / `GetSessionBacklogPolicy` and `IDVSEventGenerator::HasRoomForFrame` / `GetRoomWaitStats`;
and `rs.FrameWorker.Threads`.

## Amendment, 2026-11-15: the loops on RS's own threads (testbed perf 4 step 1)

Added by testbed perf 4 step 1, built by the session from a brief the owner's agreed plan led to (the plan's call
"where the loops run"; the owner's decision 8 there: the perf 3d worker settings, the one-thread default and the
setting names, may change). The text above is left as written.

**What changed.** Decision 5's known limit is removed. A per-pixel loop (`RS::ForEachPixelParallel`) started inside a
frame's compute on a frame worker pool thread now runs its ranges on a second pool RS owns, the loop pool
(`RsPixelLoopPool`), with the calling thread taking part, and never on the engine's task workers, which the render
thread also needs. "Inside a frame's compute" is a thread-local scope the frame worker opens around a job's run on a
pool thread (`RS::PixelLoop::FFrameComputeScope`, `Private/Core/PixelParallel.h`); a frame computed inline (no pool,
or the pool's shutdown computing a frame it never started) is outside it. Every loop outside it (thermal's export
loops, the CPU event generator and the DVS diagnostic log on the game thread, any other thread) is the engine's
`ParallelFor` exactly as before, same chunk size. A loop's ranges are 16,384 pixels, a fixed constant; the caller
hands at most one helper per loop pool thread to the pool, takes ranges itself from the start, and waits only for
ranges a helper has started, so a busy loop pool slows a loop but never stops it, and two frames looping at once never
wait on each other. Output bytes cannot change: each output pixel of such a loop is a function of its own input pixel
(the loop's contract), so any split gives the serial loop's bytes.

The loop pool is created and destroyed with the frame worker pool (the first submit; module shutdown, after the frame
worker pool, whose running frames use it), at the same priority (slightly below normal); if it cannot be created,
one Error, and every loop of a frame's compute runs on the frame's own thread. Its size is `rs.PixelLoop.Threads`,
read once at creation like `rs.FrameWorker.Threads`; for both, 0 now means automatic: `RS::PixelLoop::
AutomaticThreadCounts(logical cores)`, in three tiers: below 16 logical cores 1 frame thread and 2 loop threads, 16 to
127 cores 2 and 4, 128 and more 4 and 8 (4 and 8 on the measured machine). The tiers were set after the runs below;
the step was first committed with `clamp(cores / 32, 1, 4)` frame threads and `clamp(cores / 16, 1, 8)` loop
threads, which the core-limit runs below showed slower at 16 and 32 cores. Only the 128-core machine was run; the
smaller tiers rest on runs that limit the cores the engine sees (below). New trace scopes: `RS_PixelLoop` (a loop on
the loop pool, on the calling thread), `RS_PixelLoop_Wait` (the caller waiting for ranges a loop pool thread took),
`RS_PixelLoop_Range` (one range on a loop pool thread), and inside the parts that were unexplained "self" time:
`RS_FrameWorker_Function` and `RS_FrameWorker_ReleaseInputs` in a job's run, `RS_Seg_FreeClassPassWiden` and
`RS_Seg_FreeInstancePassWiden` in segmentation's compute. Tests: `RealisticSensors.Core.PixelLoop.*` (each seen red
first against a stub that took the engine path everywhere; `.AutomaticThreadCounts` pins the tiers at 0, 1, 2, 4,
8, 15, 16, 32, 64, 127, 128 and 256 cores, seen red against the first rule) and
`RealisticSensors.Core.FrameWorker.DefaultIsAutomatic` (was `.DefaultIsOneThread`).

**The settings measured at 128 cores** (the testbed's measurement tool, 2026-11-15, this build, EveryFrame on real
time, 1024x1024, two interleaved runs per setting; `rs.FrameWorker.Threads` / `rs.PixelLoop.Threads` set on the
command line). The count for this machine, (4, 8), was written before these runs; they test it against five
neighbours. Per run: frames per second, median render thread ms, frame worker waits.

The issue rig with both render switches on (the game window's world render off, segmentation single pass):

| frame, loop threads | fps | render thread | waits |
|---|---|---|---|
| 1, 8 | 19.60, 20.40 | 33.0, 33.5 | 504, 488 |
| 2, 4 | 22.31, 21.17 | 35.9, 33.6 | 406, 405 |
| 2, 8 | 22.98, 21.46 | 36.7, 34.8 | 345, 393 |
| 4, 4 | 21.91, 23.09 | 35.9, 37.9 | 287, 142 |
| **4, 8** | **22.82, 23.84** | **39.8, 39.6** | **44, 36** |
| 4, 16 | 22.54, 20.69 | 42.6, 41.7 | 0, 181 |

The issue rig with defaults (no waits in any run):

| frame, loop threads | fps | render thread |
|---|---|---|
| 1, 8 | 15.12, 15.26 | 64.7, 64.0 |
| 2, 8 | 15.15, 15.23 | 64.5, 64.8 |
| **4, 8** | **15.04, 15.05** | **65.0, 65.2** |
| 4, 16 | 14.69, 14.78 | 67.3, 66.8 |

These runs do not single out (4, 8). Its waits in this sweep were 44 and 36, and in its later runs 0, 288, 0 (the
three after-runs below), 124 (the traced run) and 0, 264, 23 (the second after-set below): as split as (4, 16)'s 0
and 181. Its 22.82 fps is below (2, 8)'s 22.98 and (4, 4)'s 23.09. What does hold at 128 cores, and no more: with
the switches on, (4, 8)'s eight untraced runs are 22.82, 23.84, 24.62, 22.61, 23.85, 24.89, 21.14, 24.10 fps, and
seven of the eight are above both (4, 16) runs (22.54, 20.69); its waits in those runs were 44, 36, 0, 288, 0, 0,
264, 23 (six of the eight under 50), where every run of a setting with fewer than four frame threads waited 345
times or more; with defaults no setting up to 8 loop threads differs by more than 1.5%; 16 loop threads were
slower on both rigs. The render thread is SLOWER the more RS threads run (with the switches on, 33 ms at one frame
thread to 40 at four with eight loop threads, 42 with sixteen): the cause is not known; RS's threads no longer share
the engine's task workers, so it is not the competition decision 5 described.

**The settings measured by core limit, and why the rule has tiers** (2026-11-15, the same tool and rig, two runs
each). The engine's `-corelimit=N` makes the engine and RS both see N logical cores, so the engine starts fewer task
workers and the automatic counts are those of an N-core machine; the machine itself keeps its 128 cores. These runs
therefore show thread COUNTS only, never the contention of a real smaller machine, and no real smaller machine was
run. "Old build" is RS `5a0d6bff`; "first rule" is this step's first commit, `27907291`, with the `clamp` counts
above. Per run:

| cores | rig | first rule's counts | fps, old build | fps, first rule | render thread, old build | render thread, first rule | waits, old build | waits, first rule |
|---|---|---|---|---|---|---|---|---|
| 8 | both switches | 1, 1 | 12.61, 12.59 | 12.69, 12.67 | 33.3, 34.1 | 30.1, 29.6 | 0, 0 | 45, 35 |
| 8 | defaults | 1, 1 | 12.51, 12.59 | 12.75, 12.62 | 65.6, 64.9 | 58.6, 61.6 | 0, 0 | 122, 44 |
| 16 | both switches | 1, 1 | 21.20, 21.21 | 16.07, 16.31 | 37.9, 37.4 | 29.6, 30.1 | 426, 399 | 492, 488 |
| 16 | defaults | 1, 1 | 14.83, 14.98 | 12.96, 13.05 | 67.4, 66.7 | 61.3, 61.0 | 0, 0 | 426, 425 |
| 32 | both switches | 1, 2 | 20.30, 18.77 | 17.50, 18.17 | 37.6, 36.4 | 31.5, 31.6 | 441, 458 | 515, 491 |
| 32 | defaults | 1, 2 | 14.98, 14.64 | 14.23, 14.41 | 66.6, 66.8 | 63.3, 62.2 | 0, 0 | 249, 389 |

Overrides on `27907291` (frame, loop threads), per run: fps | render thread | waits:
- both switches, 8 cores: (1, 2) 12.79, 12.59 | 28.6, 28.2 | 24, 19; (1, 4) 12.64, 12.65 | 30.5, 30.0 | 18, 23
- both switches, 16 cores: (1, 2) 18.23, 18.14 | 30.5, 30.0 | 498, 509; (1, 4) 19.12, 18.93 | 30.3, 31.1 | 450, 433;
  (2, 4) 22.52, 22.17 | 30.3, 32.1 | 70, 102; (4, 8) 22.01, 22.48 | 30.9, 31.3 | 15, 0
- both switches, 32 cores: (1, 4) 18.99, 18.77 | 32.1, 31.9 | 460, 458; (2, 4) 21.25, 22.16 | 34.1, 32.3 | 401, 430;
  (2, 8) 23.32, 23.07 | 35.6, 35.7 | 353, 333; (4, 8) 22.82, 22.30 | 35.0, 36.0 | 314, 308
- both switches, 64 cores: (2, 4) 23.22, 21.97 | 35.0, 32.6 | 399, 409; (4, 8) 22.83, 21.12 | 36.1, 36.8 | 289, 302
- defaults, 16 cores: (2, 4) 16.04, 15.99 | 62.3, 62.1 | 0, 0
- defaults, 32 cores: (2, 4) 15.96, 15.72 | 62.6, 63.1 | 0, 0; (4, 8) 15.43, 15.26 | 64.1, 64.6 | 0, 0

At 16 and 32 cores the first rule made both rigs SLOWER than the old build (every run below every old run); two
frame threads repair it: (2, 4) is above every old run at 16 and at 32 cores on both rigs. At 8 cores no setting
differs from the old build (about 12.6 fps whatever the setting). So the rule is three tiers, each resting on
measured rows: below 16 cores (1, 2) [8 measured]; 16 to 127 (2, 4) [16, 32 and 64 measured; against (4, 8), every
(2, 4) run is above every (4, 8) run on the default rig at 32 cores, the two overlap with both switches at 16 and
64 cores, and (4, 8) is ahead with both switches at 32]; 128 and more (4, 8) [128 measured, the only real machine].
The counts between the measured rows are the tier's, not measured.

*Lead, not tested:* with fewer engine cores the render thread's own time is lower (both switches, this build: about
30 ms at 8 and 16 cores, 32-36 at 32 and 64, 38.8-39.7 at 128) but the frame rate is not higher: at 16 cores with
(4, 8) the render thread is 31 ms, almost nothing waits on a frame worker (15 and 0 waits), and the median frame is
still 44 ms (game thread
12.6, GPU 16.4). What holds the frame there was not measured.

**Before and after, with the automatic counts** (2026-11-15; "before" is RS `5a0d6bff`, the same machine and tool, the
testbed's sets `small` and `render_switches`, started at 02:19Z and 02:40Z that day, about four hours before the
after-runs and not interleaved with them; "after" this build, no override, three interleaved runs). Per run:

| rig | fps before | fps after | render thread before | render thread after | waits before | waits after |
|---|---|---|---|---|---|---|
| issue rig, defaults | 14.39, 14.52, 14.37; 14.77, 14.54, 14.80 | 15.09, 14.93, 15.15 | 67.9, 67.9, 68.7; 66.8, 68.0, 67.2 | 65.4, 65.2, 65.2 | 0 | 0 |
| issue rig, both switches | 19.32, 19.53, 19.67 | 24.62, 22.61, 23.85 | 35.9, 35.8, 34.9 | 39.1, 37.5, 39.9 | 478, 513, 483 | 0, 288, 0 |
| 640x480 rig (RGB, segmentation, DVS) | 22.32, 21.68, 22.19 | 22.37, 22.19, 22.20 | 44.6, 46.0, 44.9 | 44.7, 44.9, 45.0 | 0 | 0 |
| one RGB sensor, 640x480 | 59.19, 59.50, 58.55 | 58.05, 57.49, 58.78 | 16.8, 16.8, 17.0 | 17.2, 17.4, 16.9 | 0 | 0 |

A second after-set, three runs per rig on the committed build `27907291` (the same sets, `small` and
`render_switches`, run after the commit), against the same before-sets. Per run: fps | render thread | waits:
- issue rig, defaults: 15.26, 15.17, 15.20 and 15.23, 15.19, 14.96 | 64.9-65.3 | 0
- issue rig, main view off: before 14.65, 14.87, 14.83 | 48.4, 48.2, 48.7 | 442, 428, 408 → after 18.25, 18.63,
  18.46 | 50.7, 50.1, 50.1 | 0, 0, 0
- issue rig, segmentation single pass: before 19.24, 19.39, 18.85 | 44.2, 44.2, 43.2 | 377, 335, 383 → after
  22.41, 22.30, 21.94 | 44.6, 44.4, 45.2 | 0, 0, 0
- issue rig, both switches: 24.89, 21.14, 24.10 | 38.8, 38.9, 39.7 | 0, 264, 23 (three more before-runs on
  `5a0d6bff`, from the testbed's set `drop` under the wait policy: 18.59, 17.96, 19.04 fps)
- 640x480 rig: 21.77, 22.07, 22.00 | 45.9, 45.2, 45.3; without the DVS source RGB, before 23.27, 22.41, 22.62 →
  after 22.78, 22.37, 22.55
- one RGB sensor: 59.05, 58.80, 59.04 | 16.8, 17.0, 16.8

The issue rig is about 3% faster with defaults (its render thread about 2.5 ms per frame cheaper) and about 22% faster
with both switches, where the event camera's waits mostly went (one run of the first three still waited 288 times,
one of the second three 264). With the main view off the render thread got SLOWER in every run (both switches
34.9-35.9 → 37.5-39.9 ms; main view off alone 48.2-48.7 → 50.1-50.7), and faster with it on (66.8-68.7 → 64.9-65.4).
No difference was found on the 640x480 rig, with or without the DVS source RGB (before and after runs overlap). One
RGB sensor is not slower by the plan's bar (every after-run below every before-run): pooled, the six after-runs span
57.49-59.05 fps against 58.55-59.50 before, so they overlap.

**Where the time went** (one traced run each, 100 frames, `-statnamedevents`, the automatic counts; against the
traced runs of 2026-11-14 on `5a0d6bff`, frame worker pool at 1 and 4 threads). Milliseconds per frame, summed over a
group's threads:

| | defaults, 1 thread (before) | defaults, 4 threads (before) | defaults (after) | switches, 1 thread (before) | switches, 4 threads (before) | switches (after) |
|---|---|---|---|---|---|---|
| frame worker pool, busy | 62.9 | 141.0 | 130.2 | 53.1 | 137.4 | 124.1 |
| of it, waiting for a loop's last ranges | 15.3 | 24.1 | 2.8 | 10.0 | 30.2 | 2.4 |
| of it, running its own ranges | (in chunks) | (in chunks) | 73.2 | (in chunks) | (in chunks) | 72.4 |
| loop pool, in ranges (8 threads) | - | - | 311.2 | - | - | 299.8 |
| engine task workers, all work | 1475.8 | 2433.5 | 207.1 | 1081.7 | 2486.5 | 154.3 |
| wall time per traced frame | 73.3 | 84.3 | 72.1 | 56.5 | 53.4 | 44.6 |

The engine's task workers now do no RS loop work inside a frame's compute (by construction: the export counts only
an engine `ParallelFor` opened on a frame worker pool thread, and this build opens none there; their `ParallelFor Task` time in
all is 7.5 ms per frame with defaults and 0.24 with the switches) and their own work fell from 1.1-2.5 s to 0.15-0.21 s of thread time per frame. But the loops cost much more thread time spread than one
thread would: with defaults, a frame's loops take about 384 ms of RS thread time per frame (73 on the frame threads,
311 on the loop pool). The widen to 16 bytes per pixel (`RS_Readback_WidenToLinear`), a plain copy into a freshly
allocated 16 MB array, is the largest: with both switches on its wall time on the frame threads went from 14.5 ms per
frame (the perf 4 baseline: one frame thread, chunks on the engine's workers) to 47.4, and it takes about 158 ms of
RS thread time per frame (32 on the frame threads, 126 on the loop pool). So the rise of the same work's cost with
more threads, which the baseline saw, is still there with the engine's workers out of the picture, and the plain
copies still rise most.
Freeing those arrays is now named: with defaults, segmentation's widened copies 7.0 and 5.9 ms per frame
(`RS_Seg_FreeClassPassWiden`, `RS_Seg_FreeInstancePassWiden`), which leaves `RS_Seg_ComputeFrame` no own time, and the
frame's captured inputs 10.7 ms (`RS_FrameWorker_ReleaseInputs`), which leaves `RS_FrameWorker_Compute` none. Why parallel copies into new memory cost so much thread time is not
known; first-touch page faults on fresh allocations are a lead, not tested. It is step 2's starting point (keep the
buffers between frames, or skip the copies).

**The correction to "Measured result".** The sentence "where the frame rate moved by less than the run-to-run spread
(the three smaller rigs, spread up to 2.2%), this work did not make the rig faster" is wrong for two rows of its
table: the 640x480 rig without the DVS source RGB (23.0 → 22.3) and one RGB sensor (60.5 → 59.3) measured 3% and 2%
SLOWER, against a "before" taken a day earlier on another commit, so the spread did not cover them. A same-day pair on
2026-11-15, RS `330c4042` (where perf 3d started) → `5a0d6bff` (perf 3d's last) → `330c4042`, three runs per leg, found
no difference: one RGB sensor, old 59.97, 58.76, 57.57, 60.16, 58.97, 59.07 fps, new 58.37, 60.83, 57.01; the 640x480
rig without the DVS source RGB, old 22.25, 22.80, 22.71, 22.80, 22.69, 21.80, new 22.57, 23.04, 22.52. The pair
covered two of the three smaller rigs (not the 640x480 rig with the DVS source RGB), and the RGB sensor's runs in it
spread 57.0-60.8 fps, wider than the 2% in question: on those two rigs no difference was found, which is not the
same as "did not move"; the game thread got cheaper.

**What a consumer sees.** No output byte changes. A new console variable, `rs.PixelLoop.Threads`; 0 in
`rs.FrameWorker.Threads` now means automatic, in tiers: 1 frame thread below 16 logical cores, 2 from 16, 4 from 128
(it was 1 everywhere before this step), with 2, 4 and 8 loop threads; a new pool of threads, `RsPixelLoopPool #N`;
the new trace scopes above.

**What would make this wrong.** A real machine with fewer cores: only the 128-core machine was run, and the smaller
tiers rest on `-corelimit` runs, which give the engine and RS a smaller machine's thread counts but none of its
contention (at 8 cores one frame thread and two loop threads run beside the game, render and RHI threads); the
counts between the measured rows (8, 16, 32, 64, 128) are the tier's, not measured. A loop that is not a pure
per-pixel function (nothing checks it: the split would then change bytes); the render thread's rise with more RS
threads, whose cause is unknown; one range size (16,384) was measured.

## Amendment, 2026-11-16: step 2 — reads in place, one walk, reused arrays (testbed perf 4 step 2)

Added by testbed perf 4 step 7 (its documents). Step 2 was built by the session from briefs the owner's agreed plan led
to (the plan's step 2, "no widening, no repeated passes"), in two batches: RS `efb35041`, `0d2034c7`, `46aadbe7`
(2026-11-15), then `077d8688`, `d1cd147b`, `cf6063bc`, `de08b918`, `22f136c4`, and the review's fixes `dbb18d5f`,
`f9febe91`, `6bae1dbf` (2026-11-15). The text above, the 2026-11-15 amendment included, is left as written; the
sentences this one replaces are listed at its end.

**What changed.**

- **Segmentation reads its pictures where they landed.** The class pass and the dual-pass instance pass come back
  as RGBA16f (8 bytes a pixel). Until step 2 each was first copied into a new array of 16-byte pixels
  (`FSensorAsyncReadback::ConvertToLinear`, the "widen": 16 MB a pass a frame at 1024x1024), of which one to three
  channels were read. Now each pixel is widened on its own, by the same call the widen made, as it is read
  (`FLandedHdrPixels` in `SemanticSegmentationExport.cpp`; `efb35041`). No widened array is made.
- **The class pass makes its images in one walk** (`USemanticSegmentationSensor::MakeClassPassImages`, `0d2034c7`).
  The stencil, the class-id image, the colorized image and the single-pass instance image were four walks of the
  picture through a separate stencil array; now one walk writes every image the frame needs, each pixel still a
  function of its own input pixel. The stencil array is made only for the dual-pass decode, which masks by it.
- **The event camera's source picture is read in place** (`46aadbe7`). Its queue is RGBA32f, whose bytes ARE
  `FLinearColor`, so the tonemap reads a view of the landed bytes (`FPixelProcessingUtils::ViewHdr32f`) instead of a
  16 MB copy. An RGBA16f frame is still widened. The same branch was written for the colour camera and then deleted
  (`077d8688`): its HDR queue is always RGBA16f (`CameraSensorBase.cpp`, the base queue's `Initialize`), so the
  branch never ran.
- **Whole-picture arrays are reused** (`RS::RecycledArrays`, `Private/Core/RecycledArrays.h`; `d1cd147b`,
  `cf6063bc`, `de08b918`). A frame's big arrays (the landed picture's bytes, the images that become its payloads, a
  compute's temporaries such as the auto-exposure's logs and a widened RGBA16f picture) are taken from a small
  store and given back when their last user lets them go: a landed frame (`FSensorReadbackFrame`) when it is
  destroyed, a payload (`FSensorPayload`) when its last reference goes, a temporary at the end of its scope. Why:
  after step 2's first batch the trace showed the cost was writing into newly allocated memory, not the passes; a
  scratch probe that reused only the event camera generator's 4 MB readback array took the render thread's
  `DVSReadbackLockCopy` from a median 5.94 ms to 0.27 ms a call (one traced run each, RS `46aadbe7`; the NOTE in
  `RecycledArrays.h`). A taken array's contents are not cleared: every taker writes all of it before anything reads
  it. The store's limits, all fixed constants: an array under 256 KiB is never kept (`MinKeptBytes`); at most 16
  idle arrays of one element type and count (`MaxIdlePerCount`); at most 256 MiB idle in all (`MaxIdleBytes`); an
  array is kept only for a type and count a take has already asked for. A give that would pass 256 MiB first frees
  idle arrays of OTHER sizes, the size taken least recently first (`dbb18d5f`), so a later session at another
  resolution is not shut out by the sizes of the one before. The store is emptied at a game world's end
  (`USensorWorldSubsystem::Deinitialize`) and at module shutdown. It is one store for the process: when one of two
  worlds alive at once ends, the other loses its idle arrays (a frame of reuse, never output).
- **The poison switch**, `rs.Debug.PoisonRecycledArrays` (default 0; not in Shipping builds; read at every give).
  At 1 every array the store keeps is first filled with the byte 0xA5, so a taker that read an element it did not
  write would read that, not the zeros of fresh memory, and the output would change. Its two log lines
  (`LogRealisticSensors`, Log, once each per module start): "RecycledArrays: poison is on; every array kept from now
  on is first filled with byte 0xA5 ..." at the first poisoned keep, and "RecycledArrays: a take was served by a
  poisoned array (<type>, <count> elements)" at the first take that reuses one. **Why the lines exist:** the switch
  was first declared a cheat variable (`ECVF_Cheat`, `d1cd147b`), and the engine refuses a cheat variable set from the
  command line ("... marked with ECVF_Cheat, this is only allowed in consolevariables.ini"). The first "poisoned"
  proof therefore ran unpoisoned, and only reading its engine logs showed it (the testbed's perf 4 decisions log).
  The switch is now `ECVF_Default` (settable at launch with
  `-ini:Engine:[ConsoleVariables]:rs.Debug.PoisonRecycledArrays=1`), and the second line is a run's proof that
  poison was both applied and reused (`f9febe91`). The proof that followed read both lines, once each, in all four
  engine logs of its poisoned runs (the testbed's perf 4 runs of 2026-11-15).

**Exactness.** Both goldens (`s12_radiometry`, 105 files; `six_sensors`, 213 files) passed, and the moving-scene
capture comparison was identical against the pool of reference runs in both recording modes, after each batch and
on the final build `6bae1dbf` twice: once normally and once with `rs.Debug.PoisonRecycledArrays=1`, the poison
proven applied and reused by the two log lines in each poisoned run's engine log (the testbed's runs of
2026-11-15). Tests: `RealisticSensors.Segmentation.InPlace.*` (every half-float bit pattern, the RGBA32f rounding
edges, whole frames against the old computation), `RealisticSensors.DVS.SourceRgb.ReadInPlaceMatchesCopy`,
`RealisticSensors.Core.RecycledArrays.*` (its `.Owners.*` for the gives of frames, queues and payloads), and the
`*.UnderPoisonedRecycler` tests of the colour camera, the event camera, segmentation and the raw poll.

**The measured result** (the plan's step 4 checkpoint: the testbed's measurement tool, 2026-11-15, RS `6bae1dbf`,
game window 1920x1080, three interleaved runs per rig; the issue rigs record EveryFrame on real time; "before" is RS `5a0d6bff`, the start
of perf 4, same machine (128 logical cores) and tool, its runs from 2026-11-15 as listed in the 2026-11-15 amendment).
Per run: frames per second | median render thread ms. In every checkpoint (after) run of every set the frame worker
waited 0 times.

| issue rig (1024x1024) | fps before | fps after | render thread before | render thread after |
|---|---|---|---|---|
| defaults | 14.39, 14.52, 14.37; 14.77, 14.54, 14.80 | 16.72, 16.73, 16.60 | 67.9, 67.9, 68.7; 66.8, 68.0, 67.2 | 58.9, 58.8, 59.3 |
| main view off | 14.65, 14.87, 14.83 | 23.45, 22.92, 23.48 | 48.4, 48.2, 48.7 | 38.7, 39.5, 37.9 |
| segmentation single pass | 19.24, 19.39, 18.85 | 26.98, 27.42, 27.26 | 44.2, 44.2, 43.2 | 36.8, 35.4, 36.5 |
| both switches | 19.32, 19.53, 19.67 | 31.80, 33.14, 31.28 | 35.9, 35.8, 34.9 | 30.1, 28.6, 30.3 |

The `small` set on the same build (the one-sensor and 640x480 rigs record FixedTimestep at the tool's fixed 30 fps
engine step; only the issue rigs are EveryFrame on real time): one RGB sensor (640x480) 59.74, 58.84, 58.23; the 640x480 rig (RGB,
segmentation, DVS) 22.25, 22.39, 22.30, and without the DVS source RGB 23.02, 22.62, 22.69; the issue rig 16.83,
16.51, 16.47, and without the DVS source RGB 16.90, 16.95, 17.13 (before: 14.90, 14.95, 14.96). The one-sensor and
640x480 rigs overlap their "before" runs: they are paced by the render thread's draws, which per-pixel work does not
touch. With both switches on the issue rig passes the plan's aim (about 29 fps), against 19.3-19.7 at the start.

By batch, the issue rig, per run (fps): with defaults, step 1 (`27907291`) 15.23, 15.19, 14.96 → first batch
(`46aadbe7`) 15.82, 15.93, 15.88 → second batch before its fixes (`22f136c4`) 16.26, 16.44, 16.29 → final
(`6bae1dbf`) 16.72, 16.73, 16.60; with both switches, 24.89, 21.14, 24.10 → 26.13, 26.52, 26.03 → 30.59, 30.85,
32.23 → 31.80, 33.14, 31.28. So with both switches on, the reused arrays are the larger part of step 2's gain. The `22f136c4` and
`6bae1dbf` sets ran hours apart, not interleaved, and nothing that takes an array changed between them: their
difference is not claimed as a gain. After the first batch the render thread got faster although no render-thread
code changed: the background work's fresh allocations were slowing it. The second batch also changed what the render
thread itself does: its copy of the event camera generator's readback (`DVSReadbackLockCopy`) now writes into an array
taken from the store (`cf6063bc`, `DVSEventGenerator_GPU.cpp`).

Guard rails, same build: the "drop" recording on the both-switches rig dropped 1, 0 and 1 frames by policy (the
event camera's), against 369, 369 and 353 on `5a0d6bff`; the downstream renderer's shape (one thermal camera at
640x480, not on the pipeline; main view 1280x720) measured unchanged, median frame 74.95, 75.06, 74.72 ms with its
ROS output, against 76.01, 74.93, 74.06 at the start.

**What was not done, and why** (the testbed's perf 4 decisions log).
- The plan's step 3 (compute no output that nothing takes) was skipped, as the plan allows: after step 2 nothing
  waits on the background work, so skipping an unused image would save thread time, not frame time.
- The plan's step 6 (one scene update per tick for all sensors) was not built: the plan allowed it only if both
  goldens stayed byte-identical, and in the investigation one golden picture changed, repeatably, for a reason two
  attempts did not explain; it went to the owner.
- The event camera's own auto-exposure and tonemap arithmetic was left as it was: after step 2 it bounds nothing.
  Thermal still reads its classes from a whole widened picture (`UThermalSensor::ExtractClassIDs`, after the
  converting poll, whose array now comes from the store); it was not moved to a read in place. LiDAR's code takes no
  array from the store; its file payloads go back through `FSensorPayload`'s destructor, which keeps an array only
  for a type and size a take has asked for. Thermal and LiDAR are not on the pipeline.

**What a consumer sees, steps 1 and 2 together** (RS `5a0d6bff..6bae1dbf`, 13 commits).
- **Output:** no file, no metadata field, no `sensor_config.json` key and no `session_stats` key changed, and no
  output byte (above).
- **Console variables:** `rs.FrameWorker.Threads` 0 now means automatic: 1, 2 or 4 frame threads below 16, from 16,
  and from 128 logical cores (it was one thread everywhere); `rs.PixelLoop.Threads` is new, 0 = automatic: 2, 4 or 8
  loop threads by the same tiers. Both: 1 to 64 overrides, read once when the first frame creates the pools, a later
  change ignored with a Warning. `rs.Debug.PoisonRecycledArrays` is new (above): default 0, not in Shipping builds.
- **Public C++, loud (a consumer's code may stop compiling):**
  - `FSensorReadbackFrame` (`Public/Core/SensorAsyncReadback.h`) now declares its constructors, assignments and
    destructor (user-declared, most of them defaulted), so it is no longer an aggregate: initialising it by listing
    its member values in braces no longer compiles (an empty `{}` still does). Read from the header, not compiled as
    a test. Its destructor gives its `Bytes` to the store; a copy gives its own copy.
  - `FPixelProcessingUtils::ExtractRGBFromHDR` and `ComputeAutoExposure` take `TConstArrayView<FLinearColor>` where
    they took `const TArray<FLinearColor>&`. A call with an array compiles as before; code that names the
    function's type (a function pointer, an overload set) does not.
- **Public C++, silent:** `FSensorPayload` has a destructor that gives its image or binary array to the store when
  its last reference goes (a payload made through the `Make*` functions, as the ROS bridge makes them, needs
  nothing); new `FPixelProcessingUtils::ViewHdr32f`; `TSensorFrameWorker`'s header includes
  `ProfilingDebugging/CpuProfilerTrace.h`. Segmentation's changed statics are private. `RecycledArrays.h` and
  `PixelParallel.h` are under `Private/`.
- **Trace scopes:** added `RS_PixelLoop`, `RS_PixelLoop_Wait`, `RS_PixelLoop_Range`, `RS_FrameWorker_Function`,
  `RS_FrameWorker_ReleaseInputs` (step 1) and `RS_Seg_ClassPassImages` (step 2); deleted `RS_Seg_ExtractClassIDs`,
  `RS_Seg_Colorize`, `RS_Seg_PrepareClassIDPixels`, `RS_Seg_GenerateInstancePixels` (step 2). `RS_Seg_FreeClassPassWiden`
  and `RS_Seg_FreeInstancePassWiden` were added in step 1 and deleted in step 2, before either was pushed.
  `RS_Readback_WidenToLinear` remains, but no longer runs for segmentation or for the event camera's RGBA32f source
  picture.
- **Log lines** (`LogRealisticSensors`): changed, Log: "SensorFrameWorker: frame worker pool created with %d
  thread(s) (rs.FrameWorker.Threads=%d; 0 = automatic, %d)" (was "0 = the default"). New, Log: "SensorFrameWorker:
  loop pool created with %d thread(s) (rs.PixelLoop.Threads=%d; 0 = automatic, %d)"; Error: "SensorFrameWorker: could
  not create the loop pool (%d threads); every frame's per-pixel loops run on the frame's own thread"; Warning:
  "SensorFrameWorker: rs.PixelLoop.Threads set to %d AFTER the loop pool was created with %d thread(s): ignored. Set
  it before the first submitted frame."; and the poison switch's two Log lines (above).
- **Threads and memory:** a new pool, `RsPixelLoopPool`; `RsFrameWorkerPool` has 1, 2 or 4 threads by default.
  The store holds up to 256 MiB of idle arrays between frames and after a session, until the world ends or the
  module shuts down.
- **Tests:** 36 more C++ tests (1109 to 1145 in the testbed's count); `RealisticSensors.Core.FrameWorker.DefaultIsOneThread`
  is now `.DefaultIsAutomatic`.

**What would make this wrong.** A taker that does not write every element it takes (the poison switch shows one: a
changed output under poison); nothing in the build checks it. A sensor that keeps a raw view of a payload's array
after its reference goes. The store's limits were sized for the issue rig (72 to 80 MiB of arrays a frame, the NOTE
at `MaxIdleBytes`) and measured on one 128-core machine; other sensors reach the store through the shared functions
(thermal through `ConvertToLinear`, depth through `ExtractRGBFromHDR`, the cube through `ConvertToColor`), and the
bounds' arithmetic counts only the issue rig. That the cost is fresh memory rests on one probe and the traces, not
on a measurement of the allocator.

**Earlier sentences this replaces.**
- The status block (top): it named step 1 only; this amendment's line is added to it.
- Decision 1, "Compute, on a worker", "It converts the bytes (`FSensorAsyncReadback::ConvertToColor` /
  `ConvertToLinear`)": segmentation and the event camera's RGBA32f source picture now read the bytes where they
  landed; the RGB sensor and an RGBA16f source picture still convert.
- Decision 8's table, row "Raw poll, conversion on the worker" (used by RGB, segmentation, the DVS source RGB): the
  same; conversion is now for the RGB sensor and an RGBA16f source picture.
- "What would make it wrong", "A machine with few cores ... its default of one thread is measured only on a machine
  with 128 logical cores": the default is 1, 2 or 4 frame threads by the core count (step 1); the 2026-11-15
  amendment's "What would make this wrong" says what is measured.
- "What would make it wrong", "A compute that is serial and long. One pool thread computes one frame at a time ...
  a compute that does not spread its loops over the task workers": a frame's loops now run on the loop pool, and
  the frame worker has 1 to 4 threads.
- "Measured result", "Why one is enough: each compute already spreads its per-pixel loops over the engine's task
  workers ... So the default is now one thread (decision 5)", and "the build as shipped (default one thread)": true
  of the perf 3d build; since step 1 a frame's loops run on RS's loop pool, never on the engine's task workers, and
  the default is 1, 2 or 4 frame threads by the core count.
- "Consumers", "... and `rs.FrameWorker.Threads`": replaced by "What a consumer sees, steps 1 and 2 together" above.
- The 2026-11-15 amendment, "What changed", "`RS_Seg_FreeClassPassWiden` and `RS_Seg_FreeInstancePassWiden` in
  segmentation's compute": both scopes were deleted with the widened arrays they timed (`efb35041`).
- The 2026-11-15 amendment, "Where the time went", "The widen to 16 bytes per pixel (`RS_Readback_WidenToLinear`), a
  plain copy into a freshly allocated 16 MB array, is the largest": true of RS `27907291`; the widen no longer runs
  for segmentation or the event camera's RGBA32f picture, and where it runs its array comes from the store.
- The same paragraph, "Freeing those arrays is now named ... (`RS_Seg_FreeClassPassWiden`,
  `RS_Seg_FreeInstancePassWiden`)": those arrays and scopes are gone.
- The same paragraph, "It is step 2's starting point (keep the buffers between frames, or skip the copies)": step 2
  did both; its result is above.
- The 2026-11-15 amendment, "What a consumer sees": it lists the two deleted scopes and leaves out step 2; replaced
  by "What a consumer sees, steps 1 and 2 together" above.

## Amendment, 2026-12-24: every sensor but the IMU, and one class

**What was decided.** The owner agreed on 2026-12-24 to move the remaining sensors, knowing that ROS messages of these
sensors then come one capture later (same stamps), that the cube gains no speed, and that of the LiDAR only the building
of its files moves: its rays stay inside the capture.

**What changed.**
- Depth, optical flow and thermal compute their frames as decision 1 says. What a frame carries over to the next (depth's
  range, thermal's previous picture and noise stream, its background) lives in one object only the computing touches, in
  frame order. Values a Blueprint reads (`LastMinTemperature` and the like) are set at delivery.
- The pipeline left `UCameraSensorBase` for `FSensorFramePipeline` (`Public/Core/SensorFramePipeline.h`): no UObject, owned
  by a sensor, which answers it through `ISensorFrameSource`. The cube's own older copy of the code is deleted. The frame
  structs are `FSensorFrame...` (were `FCameraFrame...`). There is no second way: the export inside the tick is gone.
- The cube lists six required queues: six faces or nothing. A frame with a face that does not poll is counted lost.
- The LiDAR has no readback queue. Its capture casts the rays, then hands over the points and a description of the scan
  taken before the sweep moves on. Under `drop` it decides AFTER the rays, so the rotation, the noise and the instance ids
  go on, and every frame that is written equals the one a session without a drop writes. The price: a dropped frame
  still costs its rays.
- `session_stats` of the five sensors gains `frame_worker_waits`, `frame_worker_wait_ms` and `frames_dropped_by_policy`; the
  LiDAR's keeps its seven other keys.

**Measured result.** One machine (128 logical cores, a desktop graphics card with its clock held), one large outdoor scene,
each sensor alone, three runs each, median frame time in ms:

| Sensor | Before | After |
|---|---|---|
| Thermal, every layer written | 45.9 / 44.8 / 45.0 | 34.0 / 35.6 / 36.0 |
| LiDAR | 38.0 / 37.9 / 37.0 | 24.0 / 18.1 / 18.6 |
| Optical flow | 24.0 / 23.9 / 24.0 | 17.9 / 17.9 / 17.8 |
| Depth | 17.8 / 17.9 / 17.9 | 17.9 / 18.1 / 17.4 |
| Cube | 46.0 / 46.9 / 47.0 | 46.1 / 46.9 / 45.3 |

Depth and the cube were limited by the render thread before and still are; depth's game thread fell from about 14 ms to 6.
Why the LiDAR's first run was slower than the other two was not looked into.

**Output.** A moving scene with every sensor, recorded with a fixed step and in real time before and after: every file
identical but `sensor_config.json`, whose only new keys are the three counters (in some recordings the material-mode
thermal camera had one more frame in flight at the session's end; none was lost). The three reference recordings differ
in those keys alone. Not compared: a packaged game, which compiles the plugin with other floating-point rules than the
editor; and a LiDAR in its NonRepetitive and SolidState modes on a real recording (unit tests and reading only).

**What a consumer sees.** Files, live view and ROS messages of the five sensors one capture later. After ONE asynchronous
capture made by hand, a LiDAR's files are no longer there when the call returns; they go out at the next capture, a session's
start or end, or the sensor's shutdown (`FlushPendingExports` does not bring them out). A synchronous capture, and so
every recorded Manual session, delivers inside the call as before. The LiDAR's `OnCaptureComplete` fires before an
asynchronous frame's files go out. `drop` now acts on these sensors. C++ subclasses of `UCameraSensorBase`:
`ExportReadbackFrame`, `ComputesFramesOnWorker`, `PollAsyncPixelsHDRForFrame`, `EmitImageChannel`, `EmitHdrChannel`,
`UploadVisualizationPixels`, `ExportWithCapturedSettings` and `GenerateVisualizationPixels` are gone; a sensor implements
`GatherFrame`.

**What would make this wrong.** What the first version names, now for five more sensors. The worker holds up to 8 frames
per sensor: a cube with very large faces holds a lot of memory when the worker falls behind (not measured).

**Tests.** `RealisticSensors.FramePipeline.*` (the class, on a sensor that is no camera), `.Depth.OnWorker.*`,
`.OpticalFlow.OnWorker.*`, `.Thermal.OnWorker.*`, `.CubeSensor.OnWorker.*`, `.LiDAR.OnWorker.*`.

**Earlier sentences this replaces.**
- Decision 2, "Not on it: depth, optical flow, thermal, the cube, LiDAR and IMU": the IMU alone.
- Decision 8's table, row "Frame order, pairing, room-making, drain", "The cube carries a copy": it does not.
- "Deviations from the plan" 2 and "Not in this work", on moving these sensors: done.
- "Known debts": the `.flo` header now takes the frame's own raster, and the cube's copy is deleted; both `DEBT` notes are gone.
- "Known debts", "a sensor on the pipeline delivers frame N after the sensors not on it": among frame-producing sensors none
  is off it now; the IMU and `/clock` still go out in their own tick.
- Decision 2, "`ComputesFramesOnWorker()` returns true (a class decision, read at init)": the function is gone; every camera
  sensor does.
- Wherever the text names `UCameraSensorBase::GatherAndSubmitFrame`, `SubmitFrameCompute`, `DeliverFrame`, `FlushFrameWorker`,
  `ExportDecidedFrame` or `MakeFrameWorkerRoom` (decisions 1, 4, 6 and 8): they are `FSensorFramePipeline`'s now.
