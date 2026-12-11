# 0025 — Frame pairing belongs in the readback layer, not in each sensor

> **Status (2026-08-13): Accepted (as built).** Implemented on an RS branch named for the thermal host project across commits
> `942d750` (PlanSeek core + tests) · `f7f13af` (the API over it) · `610a4ae` (Showcase gate) ·
> `f79b0b2` (cube) · `ac57acf` (thermal) · `acfa625` (segmentation). The as-built API and the
> decisions taken during implementation are recorded below; the sweep results are at the end.
>
> **Partly superseded 2026-09-25 by ADR-0035:** the per-sensor pairing (segmentation's one-tick hold,
> thermal's seek, the cube's two-phase gate over `ComputeRendezvousFrame` / `QueryFrame` /
> `PeekOldestReadyFrame`) is now one `FReadbackRendezvous` decision per frame; those three calls are
> deleted. `PlanSeek` and the frame-targeted polls remain, and `PlanSeek` now reads a present-but-late
> target as Pending.

## In plain terms

Several sensors capture the same instant into **more than one GPU readback queue** and must then
pair the results back together — a thermal frame with its material-id mask, a class mask with its
instance mask, six cube faces with each other. Each queue completes independently, so the pairing
has to be by **frame number**, never by "whatever arrived most recently".

Four sensors do this today. Each invented its own pairing. **Two of the four are broken on 5.8, in
the same way**, and the way they break is silent: the guard correctly refuses to emit mispaired
data, so the sensor produces *nothing* rather than something wrong, and an exit code stays 0.

This ADR proposes moving the pairing into `FSensorAsyncReadback` — the one place that already owns
queue ordering — so a sensor asks for "the payload for frame N" instead of re-deriving alignment.

## The evidence

| Sensor | Queues | Pairing today | State on 5.8 |
|---|---|---|---|
| `UThermalSensor` | primary + `ThermalDataRT` + `ThermalIdRT` | single `if` poll, equality, discard | **was broken** — fixed by porting seg's seek |
| `USemanticSegmentationSensor` | primary + `InstanceRT` | `while` seek + a deliberate one-tick hold | correct — the only one |
| `USceneCaptureCubeSensor` | 6 peer face queues | poll each once, compare to face 0, skip frame on disagreement | **broken now** — wrote 1 file vs 23–53 for every other sensor in the same session; 19 skipped exports in one short run |
| `UDVSSensor` | own generator queue + `TMap<FrameNumber, …>` sidecars | key by frame number | correct, and by a different mechanism |

The shared failure mode, measured on thermal and identical on cube: two queues drift apart by one
frame **once**, during warmup, because one side's copy completes a tick later than the other. A
poll that cannot *seek* never closes a gap it never noticed opening. It is permanent from that
instant, and every subsequent frame is discarded.

`USceneCaptureCubeSensor`'s own comment already names the remedy it does not implement: *"Skipping
this frame does not resynchronise them — draining the ahead queues would."*

## Decision (as built)

**1. A pure decision core, unit-tested without an RHI.** `FSensorAsyncReadback::PlanSeek` is a
public static taking a snapshot of `(frame, complete, failed)` triples and returning what to drop,
where the match is, and a verdict. This is the `DePitchRows` pattern: the part that can be wrong in
a way nothing else catches is a free function with no RHI in its signature, so it can be tested
directly. Five tests cover exact match, stale-then-match, pending, missed, and failed copy
(`RealisticSensors.AsyncReadback.PlanSeek.*`).

```cpp
enum class EFramePollVerdict : uint8 { Matched, Pending, Missed };
struct FFrameEntrySnapshot { int64 Frame; bool bComplete; bool bFailed; };
struct FSeekPlan { TArray<int32,TInlineAllocator<8>> DropIndices; int32 MatchIndex;
                   EFramePollVerdict Verdict; int32 StaleDropped; int32 FailedDropped; };
static FSeekPlan PlanSeek(const TArray<FFrameEntrySnapshot>& Entries, int64 TargetFrame);
```

**2. Thin instance methods apply the plan under the existing lock.**

```cpp
bool              PeekOldestReadyFrame(int64& OutFrame);           // non-destructive
EFramePollVerdict QueryFrame(int64 TargetFrame);                   // non-destructive classify
EFramePollVerdict PollResultForFrame   (int64, TArray<FColor>&,       FSensorTimingInfo&, int32* = nullptr);
EFramePollVerdict PollResultForFrameHDR(int64, TArray<FLinearColor>&, FSensorTimingInfo&, int32* = nullptr);
static bool ComputeRendezvousFrame(TArrayView<FSensorAsyncReadback* const>, int64& OutFrame);
```

`PollResultForFrame[HDR]` never returns a payload whose frame differs from the target — the equality
guarantee moved *into* the layer. A payload **newer** than the target is left in place, not consumed.

**3. The cube uses a two-phase gate over a rendezvous.** `ComputeRendezvousFrame` returns the
*highest oldest-ready* frame across the six queues — the earliest frame every queue could still
serve. Phase 1 calls `QueryFrame` on all six non-destructively; only when all six report `Matched`
does phase 2 poll destructively. Partial consumption — the cube's actual bug — becomes impossible.
A face reporting `Missed` is polled for the rendezvous anyway, which drains its stale entries
(consuming nothing at or beyond the rendezvous) so the set re-converges next tick.

**4. Per-sensor guards stay.** The frame-number equality checks remain at each call site. They are
why both defects produced *no* output rather than per-pixel-wrong output, which is what made them
findable. The layer is the belt; the guards are the braces. The cube's guard was re-aimed: it now
fires only if the query-then-poll soundness argument is violated, which is a readback-layer bug.

**5. `UDVSSensor` is out of scope.** Its `TMap`-keyed sidecar lookup solves a different problem
(metadata attached to a frame, not a second pixel payload) and is not broken. Left alone.

### Decisions taken during implementation

- **D1 — "missed" beats "lost".** When a follower's payload is *ahead* of the requested frame, the
  primitive leaves it in the queue (`Missed`, nothing consumed). The old thermal and seg loops
  consumed it and warned it was lost. Strictly better, and the log text changes accordingly.
- **D2 — a failed copy of the target frame ⇒ `Missed`.** It can never become readable, so callers
  treat it exactly like "ahead exists": skip this frame, stay aligned.
- **D3 — incomplete entries are never dropped**, whatever their frame. Their render-thread copy may
  still be in flight into that payload buffer. They become droppable only once complete.
- **D4 — the cube's two-phase gate is race-free** because there is a single game thread and
  readiness only ever advances between the query and the poll.
- **D5 — the Showcase gate's degeneracy proxy is file size.** A healthy 640×480 PNG here is ~300 KB;
  a black or transparent one compresses to a few KB. Full pixel statistics stay in the
  render-validator lane.

### One consequence of D1+D3 worth knowing

Both migrated sensors now emit exactly **one** "ahead" warning per session, at frame 1, immediately
followed by a stale-drop line at frame 2. The old destructive polls were silent there because a
destructive poll only ever sees *completed* entries, whereas `PlanSeek` treats an **incomplete**
newer entry as proof the target can never arrive. The streams re-pair on the next frame and the
ahead payload survives, where the old code consumed and lost it. This is the designed behaviour,
not a defect — but it is a log diff against the pre-ADR-0025 baseline.

## Considered options

- **Fix the cube sensor locally** — a third hand-written seek. Cheapest now; makes the count four
  implementations of one idea, and the next multi-queue sensor starts from zero again. Rejected as
  the default, but it is the honest fallback if the shared change is judged too risky mid-migration.
- **Hold the primary until followers are ready** (segmentation's extra mechanism). Works, but it
  couples export latency to the slowest queue and its own comment admits it only terminates because
  of the hold. Seek-with-drain achieved the same result in thermal *without* the hold (measured:
  one stale drop at warmup, lockstep thereafter).
- **Key everything by frame number in a map** (DVS's shape). Removes ordering assumptions entirely
  and is arguably the cleanest, but it buffers whole pixel payloads keyed by frame, which is a
  materially larger memory change than seeking an existing FIFO. Worth revisiting if seek proves
  insufficient.

## Consequences

- **Blast radius is every camera sensor.** `FSensorAsyncReadback` is used by all of them, and
  **A consumer project consumes this same branch mid-5.8 migration**. That is the main argument for a
  plan pass rather than a direct edit.
- **The cube sensor now has regression coverage.** `test_showcase.py` asserts per-sensor output,
  a pixel-size floor, and cube frames relative to rgb frames, and exits 1 when they fail. Before
  this it exited 0 through a session where the cube wrote one frame.
- **Thermal and segmentation migrated with one intended behaviour change** (D1: an ahead payload is
  retained rather than consumed). Their pre-existing implementations were correct and served as the
  reference for what the primitive had to do.
- **The natural trigger is rare and regime-dependent**, so this defect class cannot be regression-
  tested by waiting for it. The Showcase gate catches the *symptom* on any run where it does fire;
  proving the mechanism needs the injection described under Verification.

## Verification

**Proven by neutralization, not by passing.** The natural trigger is a startup race: at frame 0 a
face's RT may not be RHI-ready, so `EnqueueReadback` returns without enqueuing. Measured across 19
Showcase runs on 2026-08-13, the desync fires only when that miss is **partial** — 1 or 4 of the 6
faces. A miss of 0 or of all 6 leaves the queues aligned. It fired in 3 of the first 11 runs and
then stopped firing for 8 consecutive runs, so waiting on it is not a verification strategy.

A temporary injection forcing faces 2–5 to skip the frame-0 enqueue — the exact seed of the cube's broken state above —
made it deterministic. The injection was reverted before the cube commit (`f79b0b2` contains none
of it).

| Condition | Cube frames vs rgb | `Face readbacks disagree` | Gate |
|---|---|---|---|
| injection, pre-fix code | 1 vs 27 | 70 | **FAILED** (rc=1) |
| injection, post-fix code | 18 vs 22 | 0 | PASSED |
| no injection, natural partial miss (4) | 8 vs 13 | 0 | PASSED |

### Final sweep (all against the post-fix build)

| Check | Result |
|---|---|
| `S13_MultiMaterial` direct / reattach | 25/25 · 25/25 |
| `S07_AutoRealism` direct / reattach | 10/10 · 10/10 |
| `S08_Weather` direct / reattach | 9/9 · 9/9 |
| `S11_SnowLine` direct | 2/2 |
| Showcase gate | PASSED — cube 169 files (24 frames), 0 disagreements, 0 committed-poll failures |
| `RealisticSensors.AsyncReadback.*` | 9/9 Success (5 PlanSeek + 4 DePitch), 0 Fail |

Every one of these is an execution, not an inference.

### What the Showcase gate needed beyond the plan

The gate as originally specified did not detect the broken cube, for two reasons found only once
the defect was made reproducible:

1. **The harness never clears `Saved/RealisticSensors/RsShowcase`** (it clears `<Stage>_*` only), so
   a broken run counted 127 files inherited from earlier runs. The gate now counts only files whose
   mtime post-dates an anchor taken just before `start_recording`.
2. **A desynced cube writes exactly one frame** however long the run is — 6 face PNGs + metadata +
   `sensor_config` = 8 files — which clears any small absolute floor. The gate now asserts cube
   frames *relative to* the plain RGB sensor's frame count in the same run.

`test_showcase.py` also raced the level's BeginPlay auto-session: when the script won
the race, its session was displaced ~1 ms after starting (`Stopped recording - 0 frames captured`)
and `stop_recording` threw `-32005` before any assertion ran. It now waits for the auto-session and
takes it over, which is the ordering every healthy run had taken by luck.
