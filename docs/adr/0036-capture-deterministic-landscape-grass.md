# 0036 — Capture-deterministic engine-spawned landscape grass

> **Status (2026-09-26): Accepted — as built on an RS branch named for the thermal host project.** The owner approved
> productionizing "mode 3" of the thermal host project's grass spikes (a follow-up to one of its ideas): deterministic
> landscape grass at the engine's own (×1) cull distance, with the member-level fix. Engine: UE 5.8.2
> (CL 56702186); the semantics below are pinned by `RealisticSensors.LandscapeGrass.EngineFreeze`, to the patch
> level. Re-verified on 5.8.3 (CL 58210709, 2026-09-30, the thermal host project): of the cited sources, LandscapeGrass.cpp
> changed by one comment line and the rest are unchanged; the defensive component-validity changes are in the uncited
> LandscapeGrassMapsBuilder.cpp. Re-verified on 5.8.4 (CL 58902052, 2026-10-29, the testbed) against the same 5.8.2
> copy: the cited sources differ exactly as in 5.8.3; Runtime/Landscape differs in 18 files, none in a grass,
> guard-band, cull-distance or tick-interval line. Re-verified on 5.9.0 (CL 61469031, 2026-12-28, the testbed) against
> 5.8.4: `UpdateGrass` skips a landscape component that is not registered, and `RegenerateGrass` waits while every
> component is being re-registered; the bands, keep-alive, trim, caps, tick interval and cameras are unchanged. The pin
> now names 5.9.0 only.

## In plain terms

A landscape material's *Landscape Grass Output* node makes the engine spawn grass (HISM components)
around the cameras it knows of — and it knows only the GAME VIEWPORT, never a SceneCapture — a few
components per frame, and it throws them away by distance and by WALL-CLOCK time. So whether a
capture's ground showed grass depended on where the viewport had been a few frames earlier and on
how long ago: up to 8.5 K by day on M1, and day/night pairs drew different ground (an idea of the thermal host project).

`start_recording(landscape_grass="deterministic")` makes RS own the grass for a world recording
session: before every capture it builds the grass synchronously around every session sensor and
keeps nothing else, and the engine's own grass tick can neither add nor remove any meanwhile. The resident
grass SET is then a function of the camera-sensor positions (pixels carry other history — see below).

## The engine mechanism (UE 5.8.2 source)

- `ULandscapeSubsystem::Tick` takes its cameras from the streaming manager's views
  (`Landscape/Private/LandscapeSubsystem.cpp` ~727-752) and calls `ALandscapeProxy::UpdateGrass`
  with them, amortised (~895-901). Only a drawn viewport registers a view origin
  (`Engine/Private/UnrealClient.cpp` ~1771-1780); SceneCaptures do not feed grass.
- `UpdateGrass` (`Landscape/Private/LandscapeGrass.cpp` ~2856): a subsection is CREATED inside
  `grass.GuardBandMultiplier` (1.3) × EndCull × `grass.CullDistanceScale` (~3009, ~3116) and KEPT
  (touched) inside `grass.GuardBandDiscardMultiplier` (1.4) × EndCull — that 1.3/1.4 gap is history.
  Untouched components are trimmed after `grass.MinFramesToKeepGrass` (30) frames AND
  `grass.MinTimeToKeepGrass` (5 s) (~3290). Without `bForceSync`: per-frame creation caps (~3129) and
  one discard per frame (~3350). With it: no caps, every stale component destroyed, every async task
  waited (~3369) and the render state recreated (~3399), so the grass is drawable on return.
- Instances are seeded per (landscape component, subsection, variety) (~3153): a subsection kept from
  an earlier build is the one a rebuild would make.
- `grass.TickInterval` is clamped to 1..60 (~989): the tick cannot be switched off, only starved.
- `FlushGrassComponents(…, bFlushGrassMaps)` (~2666) must pass `false`: a game world without runtime
  grass-map generation never rebuilds the maps (why `grass.FlushCache` was a one-way switch in I018).

## Decisions

1. **The option.** `start_recording` param `landscape_grass`: `"engine"` (default — today's
   behaviour) | `"deterministic"`; `StartRecording(…, ERSLandscapeGrassMode)` for C++/Blueprint. Absent
   from the request → cvar `rs.Capture.LandscapeGrass` (0 engine, 1 deterministic). Schema
   `2026-09-26.2`. No other modes: the spike's per-capture flush and whole-landscape prebuild are gone
   (prebuild made every capture walk ~6,700 grass components: thermal p50 160 → 2,700 ms on M1).
2. **The hold — four cvars.** For the session, held at SetByCode: `GuardBandMultiplier` −1 (every
   must-have distance negative: the engine creates nothing), `GuardBandDiscardMultiplier` −1 (every
   discard distance negative: the engine TOUCHES nothing — a touch re-dates a component to the engine's
   frame, and RS's trim keeps whatever was touched in the current frame), `MinTimeToKeepGrass` 1e9 s
   (the trim's time condition never holds: the engine discards nothing), `MinFramesToKeepGrass` as found.
   Restored at `StopRecording` — value AND original SetBy priority (`Unset(SetByCode)` falls back to the
   cvar's history; a cvar that was itself last set at SetByCode gets its value written back; any residue
   is a Warning). ONE holder per process: a second world's deterministic session is refused while
   another world holds, and a control destroyed while holding (world teardown, PIE stop) restores.
3. **The build.** Before every world capture (`PerformGlobalCapture`, before any sensor renders; every
   camera sensor's `CaptureScene` is immediate, so no engine tick intervenes) RS calls
   `UpdateGrass(every session CAMERA sensor's position, bForceSync)` on every landscape proxy — ONE call
   for all cameras (`UCameraSensorBase` and the cube sensor; IMU, GPS and LiDAR positions build nothing)
   — with the discard band set to the create band and keep-alive 0 frames / 0 s, so exactly the
   subsections inside some camera's create band are resident. NO camera sensor → nothing is resident (an
   empty camera list would make the engine build the WHOLE landscape with instance culling off,
   LandscapeGrass.cpp ~3222). A second capture in the same engine frame flushes and rebuilds instead —
   the same set by construction. Frame order, measured in the engine source: `UGameEngine::Tick` runs
   the world (and the landscape's grass tick), then the viewport draw increments `GFrameNumber`
   (`FRendererModule::PostRenderAllViewports`, SceneRendering.cpp ~5552, GameEngine.cpp ~2067), and the
   HTTP server that serves a `capture` RPC ticks later, on the core ticker (LaunchEngineLoop.cpp ~6103,
   after `GEngine->Tick` ~5859): a Manual capture lands one frame after that tick's touches; a
   FixedTimestep capture runs at world-tick start, before them. The −1 discard band makes neither
   ordering matter.
4. **Refuse, never half-freeze.** Only SetByTemp (0x0F) and SetByConsole (0x10) outrank SetByCode
   (0x0E) — an ini's `[SystemSettings]` (0x05), a device profile (0x07) and the command line (0x0D) are
   below it. A held cvar last set at Temp/Console would refuse RS's write, so deterministic is refused:
   `start_recording` with -32602 before any takeover; `StartRecording` returns false
   (`GetLastStartRefusal`) BEFORE it stops a running session. Every write is read back, per capture too:
   a hold that fails mid-session (a console command) logs one Error and every such frame records
   `held: false` — it never claims to be deterministic.
5. **The member-level fix.** The thermal walk is world-wide, so any resident grass component mints the
   landscape's grass MEMBER level (ADR-0027 2b). Unfixed, it was minted at the first capture that saw
   grass and swept whenever none was resident — re-created cold at a moment set by the route ORDER
   (0.031 K on the demo route's f29, spike 2). Once per WORLD, on its first owned capture (normally a
   session's warm-up frame, before any spin-up), RS also builds grass around ONE landscape component —
   the one farthest from every camera, on one proxy — and only if it lies beyond everything a camera
   could draw (component radius + (create band + 1) × end cull × cull scale); otherwise the seed is
   refused with a Warning and the level is minted at the first capture that sees grass. The seed is
   part of that first frame's grass record; the next build trims it. `UThermalSensor::SweepMemberMIDs`
   keeps ALL member levels of a landscape actor while grass is owned — the grass level and also the
   landscape's other member levels, e.g. its road spline-mesh levels (I025), which it would otherwise
   sweep only if they stopped resolving.
6. **Records.** Every camera `sensor_config.json` carries `landscape_grass`: `"engine"`,
   `"deterministic"`, or `"none"` (the world has no landscape grass — nothing to own, both requests
   identical — for every sensor, so a grass-free world writes the same bytes in either mode); a
   controller (Group) or Manual sensor records `"uncovered"` while a world session owns the grass,
   `"engine"` otherwise, and gets NO per-frame record. Each world frame's resident set (`set_hash` —
   order-independent over the cache keys, qualified by landscape PROXY and component NAMES so stable
   across processes and collision-free across proxies; `components`; `instances`; and, in a
   deterministic session, `held`) rides `FSensorTimingInfo::LandscapeGrass` into thermal and
   segmentation frame metadata as `landscape_grass`, whenever the world has landscape grass (either
   mode) and never otherwise. The set is SESSION-wide: built around every camera of the session, so
   every sensor of a frame reports the same `set_hash`. FrameCosts gets `landscape_grass_ms` (in
   `total_ms`) while owning.
7. **No-op without grass.** A world without landscape grass holds nothing and writes no grass key per
   frame: S12's output is byte-identical between the two requests (704/704 images, the thermal host project's grass_prod2 run).

## What is covered, and what is not

Covered: world recording sessions (World/WorldPriority sensors — *note 2026-10-02: `WorldPriority` was deleted,
ADR-0039; `World` sensors*), Manual / FixedTimestep / EveryFrame,
headless `-game -RenderOffScreen`, a live `-game -windowed` viewport, and PIE (stop restores — tested);
several camera sensors (one build for all).

What is PROVEN is the SET: the resident grass set is a function of the camera positions — identical
per frame across runs and across visiting orders (render set and grass set 30/30 on M1's low route, day
and night, forward vs reversed). Pixels are not order-independent: on M1 (low route: flight_c descent +
18 low stations, grass in view on 28/30, +20.7 pt Vegetation over grass-off), same-order pairs show 0
material-id flips and 0 value-class vegetation pixels over 0.05 K (what remains is surface-swap jitter,
I026); REVERSED-order pairs show 42 id flips (40 vegetation, at f25/f26/f29), attributed — as a HYPOTHESIS, not shown —
to I028-class flight-order history: the grass-off control's reversed pairs show 24–31 flips of the same
kind but only 4 vegetation, so a grass contribution to the reversed-order flips is not ruled out. Cost: +0.3 ms p50 / ~4 ms p99 per capture for one rig.

With a live viewport the viewport's OWN grass stops following it while a deterministic session runs
(the engine creates, touches and discards nothing): it shows the grass RS built around the cameras; at
stop the engine resumes.

Several camera rigs: each rig is repeatable, but the grass set is the UNION around all cameras, so a
rig's frames can depend on where the other rigs are. Measured (two M1 rigs 10 m apart): removing rig B
changed rig A's frames on 2 of 30 (26 vegetation-id flips, ~620 swaps on id 8); rigs 500 m apart: no
change beyond the repeat noise. The build cost grows with the area the cameras spread over (500 m
apart, moving: 6.8 ms p50 / 18-24 ms p99).

NOT covered:
- **Controller (Group) sessions** — their captures build nothing and carry no per-frame record; while a
  world session owns the grass they see what was built around the world session's cameras (config
  records `"uncovered"`; warned once per session).
- **Unverified**: platforms other than Win64, cooked/packaged builds, World Partition / streamed
  landscape proxies (the member seed covers one proxy), runtime grass-map generation, engines other than
  5.9.0 (the pinned test fails).
- **Many widely separated cameras** — the build and the thermal walk grow with the resident area.

**RULE: for those cases, use placed instanced foliage or static-mesh actors.** They are stable in every
capture (I018) and need none of this.

## Tests

`RealisticSensors.LandscapeGrass.*` on a hand-built grassy landscape (no editor tools, no GPU grass-map
render; runs under -nullrhi): EngineFreeze (engine-pinned: held → no creation, no discard, restored with
its priority at stop; each with an unheld control), IncrementalMatchesOracle (every pose, three visiting
orders, equals a flush + force-sync build), SameFrameFallback, EngineTouchSameFrame,
EmptyCameraListBuildsNothing, HoldFailureMarksFrames, OneHolderPerProcess, RestoresPriority,
SeedOnlyWhereHidden, RefusesHigherPriority (control, StartRecording before it stops a running session,
and the RPC before its takeover), NoOpWithoutLandscape, ApiParamAndEcho, FrameMetadataOnlyWithGrass,
GlobalCaptureRecordsGrass (PerformGlobalCapture: camera-only positions, TimingInfo → thermal/seg
metadata), ControllerCaptureWarns, and PieStopRestores (a real PIE session on the editor's startup
map) — each seen red first. rs_client: `tests/test_landscape_grass.py`.
