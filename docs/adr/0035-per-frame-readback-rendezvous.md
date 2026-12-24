# 0035 — One per-frame rendezvous across a sensor's readback queues, with a catch-up budget

> **Status (2026-09-25): Accepted — as built on an RS branch named for the thermal host project.** The owner approved the design
> (an idea of the thermal host project). It extends ADR-0025 (frame pairing belongs in the readback
> layer) from "poll the payload for frame N" to "decide which frame to export, and with what".
> `<host-evidence>` stands for the thermal host project's evidence folder.

## In plain terms

A camera frame can be several GPU readbacks: the primary image plus companion passes (thermal's
material-id pass, segmentation's instance pass), or the cube's six faces. Before this ADR each
sensor exported at most ONE ready readback per tick while it enqueued one, so any hiccup left a
backlog that never shrank, and past `FSensorAsyncReadback::MaxPendingRequests` (6) the queue
dropped its oldest entry — one queue's part of a frame, even a ready one (935 drops under the S10
reattach sweep, in the thermal host project). Companions paired badly: a companion one tick late read as
"missed" (thermal frame 0 lost its material-id mask every free-running session), and segmentation
held its class frame on the CPU for a tick to meet its instance twin.

`FReadbackRendezvous` (`Core/ReadbackRendezvous.h`) now makes one decision per frame for every
queue of a sensor.

## Decisions

1. **Per-frame rendezvous.** Frames export in order. Frame K exports once every REQUIRED queue has
   K landed and every COMPANION has it too — or can never have it (Missed: K absent and a newer
   entry exists, or its enqueue was refused; CopyFailed), or K's own deadline passed, or a queue is full (TimedOut). A frame
   exported without a companion simply lacks that channel. Segmentation's CPU hold
   (`bHasHeldClassFrame`) is gone: the class frame waits in its queue. The synchronous capture and
   the session-end drain (ADR-0034 "Coverage") run the same rule, "flushed": nothing pending will
   still arrive, so companions resolve at once. Companions are named, not positional
   (`FReadbackFrame::Has("material_type")`).
2. **A companion never stalls the frame: a per-frame deadline.** Each frame's companion deadline
   is `CompanionTimeoutTicks = 2` capture ticks counted from the tick all ITS required parts were
   first seen landed — so frame K+1 has been waiting while K did. (A first cut restarted the timer
   whenever a frame became the candidate: with a companion that never arrives it exported about one
   frame per two ticks, only the full-queue release kept up, and a short hitch dropped frames.)
   Measured: a readback lands 3-4 ticks after it is enqueued and a companion at most one tick after
   its primary (the thermal host project's capture-time runs); 2 covers that plus a tick of jitter. Steady depth with a never-
   arriving companion is latency + 2 (5-6 on S12, run b), so `MaxPendingRequests` rose 6 -> 8 to
   leave 2-3 ticks of hitch headroom (unit-tested: a 3-4 tick hitch drops nothing). A full queue
   releases waiting companions earlier.
3. **Catch-up budget, smoothed.** One frame per tick; two when 3+ frames are ready (a backlog);
   ALL ready frames when any queue is one slot from full. S12's readbacks land in PAIRS every other
   tick; a flat budget of 2 exported 0,2,0,2 (per-tick p99 ~2x the old cost). The smoothed budget
   exports one per tick there, and no frame exports later than the first of its pair. After a
   backlog it drains until fewer than 3 are ready, so up to one extra ready frame (one tick of
   latency, no loss) may remain for the rest of the session when readbacks land one per tick;
   paired landings (S12) clear it. Nothing blocks on the GPU mid-session.
4. **Overflow is whole-frame.** Before a capture enqueues, a full queue first exports whatever is
   ready (companions released), then — if still full, i.e. the GPU is behind — drops its oldest
   frame from EVERY queue of the sensor. A frame is whole or absent, never half; an absent frame is
   caught by coverage and counted. Chosen over "export it flagged partial": a half frame's missing
   part is indistinguishable from a warm-up or a companion miss downstream, while an absent frame is
   loud everywhere. The queue's own drop-oldest stays as a backstop that should never fire.
5. **Capture-time state is snapshotted after room is made.** Room-making may export an OLDER frame,
   and an export restores that frame's capture-time state (thermal's `AdoptCaptureViewForFrame`).
   The base therefore runs room-making, THEN `PrepareCapture` (the sensor's per-frame snapshot),
   THEN `CapturePasses`, so a frame's passes always render with its own state.
6. **A stuck companion does not stall a flush.** A synchronous capture and the session-end drain
   flush every queue; a companion queue gets `CompanionFlushTimeoutSeconds = 0.25 s` (measured on
   S12 Manual: companion flushes max 2.7 ms), a required queue keeps 5 s. A companion that never
   completes costs its channel, not ~5 s on every Manual capture.
7. **Nothing outlives a session.** After the session-end drain every queue is emptied and what was
   left is counted, so a leftover companion cannot pair with the next session's frame of the same
   number (numbering restarts at 0; a restart into the same folder does not Reset the queues).
8. **Per-session accounting.** `sensor_config.json` `session_stats`, every field always written:
   `final` (false as the session opens — the numbers are then unknown — true in the session-end
   rewrite), `queue_capacity`, frames captured / exported / complete / exported at session end /
   dropped (overflow, incomplete) / discarded at session end / **unaccounted** (captured − exported
   − dropped − discarded: a loss no rule saw — a reroute's Reset, a resolution change, a required
   enqueue that never happened unreported. Since 2026-10-22 a sensor reports a REFUSED enqueue —
   `FSensorAsyncReadback::EnqueueReadback` false, no render-target resource —
   (`FReadbackRendezvous::NoteEnqueueRefused`): a refused required part is a drop (incomplete), counted
   once per frame, and a refused companion is missed); per companion channel: exported without it, split missed / timed
   out / copy failed; per queue: dropped ready / failed / in flight, orphans discarded (entries
   older than an exported frame), discarded at session end, max depth, depth at session end; the
   most frames exported in one tick. The session-end rewrite is the description as last written
   plus the final stats (a fresh one would restate live-world fields at the session's end). One
   log line at session end, a Warning when anything was lost or unaccounted.
9. **`PlanSeek`: a present-but-late target is Pending, not Missed** (it read as Missed whenever a
   newer entry existed — the frame-0 id-mask loss).

## Test instruments

`rs.Debug.Readback.StallCompanion <n>` (companion readbacks land n ENGINE FRAMES late; n < 0
never), `rs.Debug.Readback.StallCompanionBlocksFlush 1` (the flush waits for those stuck copies, as
it would for a real one — reproduces the Manual flush stall), and `rs.Debug.Readback.HoldPrimary
<k>` (one-shot: primary readbacks held k engine frames) exist only so the live smoke can produce
these faults on demand. All default to off. Engine frames, not capture ticks: FixedTimestep
captures every ~1-2 engine frames on S12, and a Manual session advances the engine only between
captures.

## Verification

Automation `RealisticSensors.ReadbackRendezvous.*` (pure `Decide`; a simulated sensor: a companion
that never arrives, the same plus a 3-4 tick hitch, one always a tick late, overflow while a
companion is pending, catch-up, paired landing, every loss accounted) and
`RealisticSensors.CameraSensor.PrepareCaptureAfterRoomMaking`, each seen red against a broken build;
`RealisticSensors.AsyncReadback.PlanSeek.LateTargetIsPending`. Live: the thermal host project's
`tools/smoke/capture_time_smoke.py` on S12_Radiometry — normal, `--fault stall-companion`,
`--fault backlog`, and `--mode manual --fault stall-companion --stall-blocks-flush` (evidence
`<host-evidence>\i021*`).

## What would make it wrong

- Readback latency above `MaxPendingRequests` − `CompanionTimeoutTicks` − 1 makes the full-queue
  rule release companions early; `session_stats` shows it as timed-out channels. Measured max
  depth: 3 in normal S12 sessions, 4 in a map's auto-record session, 6 with a never-arriving
  companion (run b).
- The smoothing assumes one tick of readback cost is roughly one frame's decode; a sensor whose
  export is cheap but lands in bursts larger than a pair still catches up at two per tick.

## Amendments

- **2026-10-01 (the thermal host project).** `USensorController::bSynchronousCapture` (default false): the controller
  hands its sensors `FSensorTimingInfo::bSynchronous`, so each capture flushes its readback queues and exports under the
  existing flushed rule (decision 6's bounds included) in the tick that captured it — the request the world subsystem's
  Manual recording mode already makes; nothing in the rendezvous changed. Why: a host that steps the world (one tick per
  step, paused between) leaves the last frames in flight until it steps again — measured in the downstream renderer under
  Tempo fixed-step, 22 steps gave 20 exported frames until more steps were sent. Cost: a GPU flush on the game thread per
  capture. It covers camera sensors (thermal / segmentation companions included) and the cube sensor; the DVS sensor
  ignores `bSynchronous` (in world Manual mode too): its GPU generator follows its own `ReadbackMode`, its CPU generator
  delivers in the tick. Worst
  case: a required readback that never lands blocks `RequiredFlushTimeoutSeconds` (5 s) per readback per capture (a
  cube sensor six times that) and the frame is dropped, where an asynchronous capture would have delivered it late.
  One difference from the world's Manual `capture`: that call also blocks until the queued file writes are on
  disk (`FlushPendingExports`); the controller hands the frame to its sinks in the tick and the file sink's writer
  threads finish without a further world tick. The world subsystem's EveryFrame / FixedTimestep modes have the same
  opt-in since the pre-merge fix set (2026-10-01): `USensorWorldSubsystem::bSynchronousCapture` (`Config`, default
  false, no RPC parameter), ORed with "the session is Manual" into the timing info at each global capture. Like the
  controller's option — and unlike the Manual `capture` RPC — an automatic capture does not wait for the files: no
  reply promises them, and a per-tick wait on the export queue could block the game thread up to 5 s.
  Verified by automation (`RealisticSensors.Controller.SynchronousCapture.*`,
  `RealisticSensors.WorldSubsystem.SynchronousCapture.*`: a fake queue under `-nullrhi`) and, for the CONTROLLER
  option, by one live stepped run in a consumer project under Tempo fixed-step: 19 steps after a time jump delivered
  every frame through the last world tick, for two sensors on two actors, with no gap. The world-level option has no
  live stepped run yet.
- **2026-11-14 (testbed perf 3d; ADR-0049).** For a sensor whose frames are computed on the frame worker (RGB,
  segmentation; the DVS's own steps), "export" in the decisions above now means GATHER: the rendezvous's export
  callback polls the frame's queues on the game thread and hands its computing to a worker; its records reach the
  sinks on the game thread at the sensor's next capture, in frame order, or at a flush point (a synchronous capture
  and the session-end drain flush the worker inside the call, so decisions 1, 6 and 7 hold as written). The frame is
  counted as exported at its gather. The export callback returns `FReadbackRendezvous::EExportResult` (`Exported`,
  `Refused`, `DroppedByPolicy`): under a session's `drop` backlog policy a frame whose computing would wait for the
  worker is dropped whole in the export callback, before anything of it is polled, its queues' entries discarded as decision 4 discards a dropped frame,
  counted in `FStats::FramesDroppedByPolicy` (`session_stats` `frames_dropped_by_policy`), not as lost. The readback
  queues' own overflow (decision 4) is unchanged under either policy. Sensors not on the worker (depth, optical flow,
  thermal, the cube) export inside the tick as before.
- **2026-12-24 (ADR-0049's amendment of that day).** Depth, optical flow, thermal and the cube are on the worker too: the
  block above holds for every sensor with readback queues, and none exports inside the tick any more. The code that
  calls the rendezvous moved from `UCameraSensorBase` to `FSensorFramePipeline`.
