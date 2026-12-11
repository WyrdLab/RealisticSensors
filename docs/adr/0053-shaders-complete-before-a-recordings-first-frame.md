# 0053 — Shaders complete before a recording's first frame (segmentation, thermal; editor builds)

> **Status: Accepted 2026-11-24 — the owner's decisions in the testbed's item 5 design ("the first frames of a first
> recording", three rounds of rulings and a fourth on the probe's findings, all 2026-11-24).** The wording below is
> the building session's; where a choice was the building session's or the main session's and not the owner's it
> says so. Built on branch `work/labels` (piece 1: the early ask, the rounds, the switch, the Warnings, the tests).
> Thermal's own shader step (`UThermalSensor::CompletePassShadersOncePerSession`) is unchanged by piece 1; a later
> piece replaces it with the same engine call (decision 10).
> 2026-11-24, after the independent review of piece 1: the wording of what the ask takes and what the wait waits for
> corrected to the engine source (decisions 1 and 2), two citations corrected, the wait-off Log line added (decision
> 3), and decisions 7 and 8 and the owner's ruling on the grey frames added.
> 2026-11-24, later the same day: decision 9 added (the ask also asks for each used material's own shader map, the
> parent's for an instance; the end-of-frame update of decision 2b removed). It supersedes the sentences of
> decisions 1, 2 and 2b that say otherwise, which stay as written.
> 2026-11-24, later the same day: decision 10 added (thermal's own shader step replaced by the rounds, after its
> material swap; the owner's decision 10 of the design). It supersedes the sentences above and in decision 6 that say
> thermal's step stays.
> 2026-11-24, after the independent review of decisions 9 and 10: decision 11 added (a map nothing is building is no
> work and has a Warning of its own; material-mode thermal asks for its pass material at its start; the walk split
> out and tested). Dated lines under decision 9 (what "found work" counts; the end-of-frame update's cause) and under
> "What it does not do" (a material that never compiles).

## In plain terms

In the editor (which is what every `-game` run of the testbed is), the engine does not build a material's shaders when
the material loads. It builds each shader the first time something draws with it, and until that shader arrives it
draws the mesh with its default material: opaque, no cut-outs, no wind. A segmentation or thermal sensor draws such
meshes in a way nothing else in the process does, so its first capture was the first use of those shaders: for one or
two frames unlabelled grass was drawn as solid cards and hid labelled things behind it, and the picture looked like
data.

Now such a sensor asks the engine to build every missing shader of the world when it starts (without waiting), and
at the first frame of every recording it asks again and waits until nothing is missing. The wait is a switch, on by
default. With it off the sensor says so in the log, asks once, and says in a Warning when shaders were still to be
built.

## Context

- The cause, read in the UE 5.8 source: a material's shaders are built on first use (the help text of the console
  variable `r.ShaderCompiler.JobCacheDDC`, `ShaderCompilerJobCache.cpp:77-81`: "relies on on-demand shader
  compilation to compile what is needed");
  a draw that finds a shader missing submits its build and draws with the fallback (`MaterialShared.cpp:4251`,
  `DepthRendering.cpp:1095`); in the depth pass a masked or vertex-moving mesh needs its own material's shaders
  (`DepthRendering.cpp:961`); a view that is a camera cut has no velocity pass (`VelocityRendering.cpp:848`), so
  wind-moved meshes go to the depth pass. Segmentation and thermal cut the camera on every render (ADR-0052 decision
  9, ADR-0023), so only they showed it.
- The testbed's records of 2026-11-19, on a large outdoor scene: frame 0 was lost in 27 of 27 first recordings of a
  launch; 10 s of idle beforehand cured frame 1 and not frame 0; later recordings in the same launch were clean, 25 of 25.
- The engine's own offline recorder (Movie Render Queue) solves this before every frame it renders: it asks for every
  missing shader of the world and blocks until the work is done, under the comment "This way we will never render
  with the default material." (`MoviePipelineRendering.cpp:647`, in `:630-653`), with a switch that turns the wait off.
- A packaged game holds every shader and cannot build one at run time (the build asserts it is not cooked,
  `ShaderCompiler.cpp:1530`, `:2840`).

## Decision

1. **The early ask.** When a sensor that cuts the camera on every render (`CutsCameraOnEveryRender`: segmentation,
   thermal) is initialized, it asks the engine to build every missing shader of every material used by the world's
   primitives, and also of every loaded UI and post-process material and every decal component in the whole process
   (`UMaterialInterface::SubmitRemainingJobsForWorld`, engine `MaterialInterface.cpp:904-959`), compiled in the
   background. No wait. (`UCameraSensorBase::InitializeSensor`.)
   - 2026-11-24, later: that call alone misses every material instance whose parent has missing shaders; the ask now
     also walks the world's primitives itself (decision 9).
2. **The rounds, at the first capture of every recording.** With the wait on (the default): ask; if the ask found work,
   one Log line before waiting (it names the sensor, and says the game thread now waits with no time limit of the
   sensor's own, so if the wait stalls it is the log's last line); wait (`GShaderCompilingManager->FinishAllCompilation`,
   which in an editor build first finishes every texture still being built, engine `ShaderCompiler.cpp:2833-2835`,
   so a recording start with shader work to wait for also waits for textures still being built; then the world's
   end-of-frame updates, decision 2b); ask again; repeat until an ask finds nothing, at most 4 rounds.
   After the rounds one Log line with the rounds and the milliseconds. If the 4th round's ask still found work (it is
   waited for too): one Warning, the first frames may be drawn with the default material (a material that does not
   compile never gets its shaders). When the first ask finds nothing: no line at all. "Found work" here is any work
   after the ask (jobs remaining, or shader maps not yet applied), so work an earlier ask left outstanding is waited
   for as well; it can cost one cheap round more than needed, never a frame drawn early.
   - 2b. **The end-of-frame update between rounds** (`UWorld::SendAllEndOfFrameUpdates`, after each wait). Built
     without it first: the rendered test was red (one round, then an ask that found nothing, frame 0 drawn with the
     default material); with it, green in two rounds. The cause is inferred, not traced: the ask's material update
     recreates the render state of the meshes it touches at the end of the frame, and the engine's ask walks only
     meshes whose render state exists. A scene capture makes the same call before it draws. (The building session's,
     on the brief's allowance.)
     - 2026-11-24, later: removed; with the ask's own walk the rendered tests are green without it (decision 9).
   - 2c. **Once per recording, by its own flag.** The rounds run at the first capture after every recording start, a
     start that keeps the frame counter running (`StartFrameNumber` -1) included: a flag set where the session's
     account resets (`ResetRendezvousSession`: an init, a session start, a reroute to the next session's folder) and
     cleared by the next capture, as thermal's own step does. Not the first-capture render flush's flag, which a
     continued numbering does not set; where both fall on one capture the rounds run after the flush. (The main
     session's ruling.)
3. **The switch.** `USensorWorldSubsystem::bWaitForShadersAtRecordingStart`, default true, a `Config` value
   (`bWaitForShadersAtRecordingStart=False` under `[/Script/RealisticSensors.SensorWorldSubsystem]`), no RPC, written
   into no output file. With it off: one Log line per recording per sensor that says the wait is off and names the ini
   key (whether or not anything is left to build), one ask at the first frame, no wait, and one Warning per recording
   per sensor, naming the frame, when **jobs remain to be built after the ask** (`GetNumRemainingJobs() > 0`),
   whatever the state before it. A recording start with the switch on (the default) logs nothing about it.
   - What the condition catches: work still to build at the first frame, from this ask or an earlier one (the early
     ask's above all).
   - What it can miss: shader maps already built and waiting to be applied (`HasShaderJobs()` true, 0 remaining)
     count as nothing.
   - What it can report wrongly: the ask takes every material of the world's primitives and every loaded UI,
     post-process and decal material, so work for a mesh the sensor does not see, or a pass it does not draw, warns
     while frame 0 is right.
   - Not the change across the ask (the brief's first version): on the rendered test the jobs remaining FELL across
     the ask (262 to 248, 79 to 48) while frame 0 was drawn wrong, because the early ask's work was still compiling.
     Not `HasShaderJobs()` alone: on the large scene that state stood at frame 0 of recordings whose frame 0 was right.
     (The main session's ruling, on those numbers.)
4. **Testable without a GPU.** The rounds take the ask, the wait and the read as callables (`RS::FirstFrameShaders`,
   `FirstFrameShaders.h`); a sensor passes the engine's (`UCameraSensorBase::GetFirstFrameShaderCalls`, virtual for the
   tests alone).
5. **Editor builds only.** Every engine call of this ADR is inside `#if WITH_EDITOR`. A packaged game runs exactly what
   it ran; the switch is declared in every build and read in none but the editor's.
6. **Nothing else changes.** No new key in `sensor_config.json`, metadata or `session_stats`; no extra render; nothing
   for a sensor that does not cut the camera; thermal's own shader step stays as it was. Frame 0's existing per-sensor
   `cost_ms` (the session's `FrameCosts`, measured by the capture driver around the whole capture) now includes the
   ask and the wait.
   - 2026-11-24, later: thermal's own shader step is replaced (decision 10).
7. **Per sensor, not once for the world.** The design said once for the whole world; as built each sensor that cuts the
   camera makes its own early ask and its own rounds (a second such sensor's ask usually finds nothing and logs
   nothing). Kept so because thermal's own materials appear after its start (the evidence below): one world-wide step
   could run before them. (The building session's.)
8. **A capture outside any recording** (a sensor driven directly, with no running session holding it) also makes the
   rounds, once, at its first capture after the sensor's init (the flag of decision 2c is set at init). Its lines name
   it "this sensor's first capture outside a recording", not a recording's first frame. (The building session's.)

9. **The ask also asks for each used material's own shader map** (2026-11-24, later the same day; the main
   session's ruling, after the building session found the gap). The engine's call alone misses every material
   instance without a shader map of its own (every dynamic instance, and a constant instance without static
   parameters) whose parent has missing shaders: it skips a material whose `IsComplete()` is true
   (`MaterialInterface.cpp:923`), and `UMaterialInstance::IsComplete()` checks only the instance's own
   static-permutation map (`MaterialInstance.cpp:3015`). The engine says so in `UMaterialInterface::EnsureIsComplete`
   ("IsComplete isn't checking for readiness of the parent", `MaterialInterface.cpp:2591-2598`). Found when thermal's
   own step was to be replaced by the rounds: its pass draws only dynamic instances of its material, and that
   material's map was still incomplete after them (a real-GPU test, red).
   - **The ask now** makes the engine's call (it still covers UI, post-process and decal materials) and then walks
     the world's primitives itself (`SubmitIncompleteMapsOfWorld`, `FirstFrameShaders.cpp`): every registered primitive
     component of the world that renders (`ShouldRender`), whatever the state of its render state; every material it
     uses, once; the material resource its draw takes on the world's shader platform (`GetMaterialResource`, which
     for an instance without its own map is the parent's); for each resource whose game-thread map is not complete,
     its compile jobs submitted once (`FMaterial::SubmitCompileJobs_GameThread`, the engine's own route in
     `EnsureIsComplete`, at the priority the engine's ask uses, `High`, `MaterialShared.cpp:3259`), without blocking:
     the early ask stays a background request. Not walked: materials of things that are not primitive components
     (the engine's call takes the decals), of a primitive of another world, of one not registered or not rendered.
   - **The ask knows what it found.** "Found work" with the wait on is now the walk's count of incomplete maps above
     0, or the manager's state as before. With the wait off the Warning fires when the walk found an incomplete map
     (still to be built when the frame is drawn) or jobs remain. Both Warnings name up to 8 of the materials that own
     those maps and count the rest; the Log line after the rounds gives the first ask's count.
     - 2026-11-24, after the review: "an incomplete map" in this bullet now means an incomplete map with a build in
       progress; one that nothing is building is no work and has its own Warning (decision 11).
   - **The end-of-frame update of decision 2b is removed**: the walk does not need a mesh's render state.
     - 2026-11-24, after the review, the cause as read in the UE 5.8 source (not traced): in an editor the engine's
       ask reads a component's materials from a table (`FObjectCacheContext::GetUsedMaterials`,
       `ObjectCacheContext.cpp:904-910`, with `Editor.ObjectReverseLookupMode` at its default 1, `:42`) that is
       emptied when the component's render state is recreated (`ActorComponent.cpp:2260`,
       `ObjectCacheContext.cpp:1609-1615`) and filled when its render proxy is made (`PrimitiveSceneProxy.cpp:562`,
       `ObjectCacheContext.cpp:1601-1607`). So a material set on a component, or updated by an ask, is invisible to the
       ENGINE's ask until an end-of-frame update makes the proxy; the plugin's walk calls `GetUsedMaterials` on the
       component itself. The evidence stays the three runs without the update, below. Still uncovered: a compile set
       off when a proxy is made after the rounds (at that capture's own end-of-frame update) is not waited for.
   - Evidence (2026-11-24, editor build, a real GPU, a fresh process each): new rendered tests with the cut-out plate
     carrying a dynamic instance and a constant instance (no static parameters) of the run-time material, the
     material itself on no primitive (`...FirstFrameShaders.DynamicInstancePlateShowsTheLabelBehindIt`,
     `...ConstantInstancePlateShowsTheLabelBehindIt`): red with the engine's call alone, 0 of 16 pixels each, one
     round of ask and wait; green with the walk, 16 of 16, one round, "1 incomplete material shader map(s) found by
     the first ask". `...CutOutPlateShowsTheLabelBehindIt` green in one round (two before), and the three green
     again without the end-of-frame update; `...WaitOffWarnsAndTheFirstFrameIsNotData` green, its Warning naming the
     plate's material.

10. **Thermal's own shader step is replaced by the rounds, after its material swap** (2026-11-24, later the same
    day; the owner's decision 10 of the design: "replaced by the same call, last and in its own commit"). Until now a
    material-mode thermal sensor, once per session and after its swap, gathered the materials its pass draws and
    blocked on each incomplete one (`UThermalSensor::CompletePassShadersOncePerSession`, `EnsureIsComplete` per
    material). That step, its gather, its flag, its counter, its log lines and its tests are deleted.
    - **Where the rounds run for material mode**: once per recording, in `CaptureThermalPass` after the swap is in
      place (`UCameraSensorBase::MakeFirstFrameShaderRoundsIfPending`), because the materials the pass draws are on
      the meshes only from there (the probe saw thermal still asking for 18 to 266 jobs at its first frame after the
      early ask). The base's own rounds before the passes are SKIPPED for this mode
      (`UThermalSensor::MakesFirstFrameShaderRoundsItself`), so the wait is paid once; the early ask at the sensor's
      start is unchanged, so a recording start costs no extra ask. Stencil-mode thermal and segmentation keep the
      base's rounds, unchanged. (The building session's choice.)
    - 2026-12-09 (UTC), RS ADR-0055: with the true-depth check on, a material-mode thermal sensor draws a distance
      picture with the scene's OWN materials before the swap, and frame 0's picture was drawn before any wait (the
      early ask only asks). At a recording's first capture the rounds now also run there, before that picture, with
      every mesh in its own material (`UThermalSensor::RenderTrueDepthPicture`, through
      `UCameraSensorBase::MakeFirstFrameShaderRoundsFor`; their lines name the sensor "(its distance picture, before
      the swap)"); the rounds after the swap still run, so with work in both places there are two waits. Test:
      `RealisticSensors.Thermal.FirstFrameShaders.OwnMaterialsBeforeTheDistancePicture` (under `-nullrhi`, fakes; red
      without the call). Not measured on a real GPU: what the extra ask costs, and frame 0's pixels.
    - **The switch governs it**: with `bWaitForShadersAtRecordingStart` off, thermal's pass is no longer waited for:
      one ask after the swap, the line that says the wait is off, and the Warning when anything was left to build.
    - **The Warning**: the old step's named up to 8 materials still incomplete. The rounds' Warnings name up to 8
      too (decision 9), but they name what the ask found, not what stayed incomplete after the wait, and they say
      nothing of "will not try again in this session".
    - **What was measured on the old step stays with the code** that now does its work (the NOTE at the call in
      `CaptureThermalPass`): frames 0 and 1 of a fresh editor process drawn with the fallback on S12 (38,988 px, up
      to 34.47 K; 2026-10-08) and frames 0 to 5 right with the step; its wait 1.3 s the first time and 43 ms after
      (2026-10-08), 169 ms for 8 of 431 materials on a large map (date not recorded). None of it was measured again
      with the rounds. Its reasoned note on world time in a real-time session is now at
      `MakeFirstFrameShaderRoundsIfPending`, and its note on the wait's lack of a bound at the wait's Log line.
    - Evidence (2026-11-24, editor build): `RealisticSensors.Thermal.FirstFrameShaders.PassMaterialCompleteAfterFirstCapture`
      (a real GPU, a fresh process) green: one round after the swap, "1 incomplete material shader map(s) found by the
      first ask"; red with the call after the swap removed, and red with the rounds after the swap while the ask was
      the engine's call alone (which led to decision 9). Under `-nullrhi` the rounds run after the swap, once per
      recording and again at the next (`...MaterialModeAfterTheSwapOncePerRecording`), and with the switch off one
      ask after the swap (`...MaterialModeReadsTheWorldSwitch`); stencil mode makes the base's rounds only
      (`...StencilModeAsTheBase`).
    - Both goldens CHECK PASS with no re-record on that build (2026-11-24, `-NoTextureStreaming`): `s12_radiometry` and
      `six_sensors`. In each engine log the rounds' lines appear once, for the map's own thermal sensor at its own
      recording's first frame: one round, "1 incomplete material shader map(s) found by the first ask", 66.5 ms on
      S12 and 949.0 ms on S09 (ask, wait and ask together; one run each, the walk's own share not measured).

11. **A map nothing is building is no work; thermal asks for its pass material at its start** (2026-11-24, after the
    independent review of decisions 9 and 10; the main session's rulings).
    - **Two kinds of incomplete map.** The walk's request does nothing for a map with no build in progress: the
      engine submits a map's jobs only while it has a compiling id (`MaterialShared.cpp:4486`); a material that
      failed to translate keeps no map (`:3224`), and a failed shader job releases the id (`ShaderCompiler.cpp:2279-2283`,
      `:2318-2322`). Such a map made the rounds run out (4 asks, 4 waits, the Warning) at every recording start, and
      with the wait off it was reported as "still being built". The walk now sorts each incomplete map after its
      request by the engine's read of whether a build is in progress (`FMaterial::IsCompilationFinished`,
      `MaterialShared.cpp:876`, which does not block). One being built is work, as before. One that nothing is
      building is NOT work for the rounds (no wait completes it): it is counted and named apart, in ONE Warning per
      recording per sensor, from the last ask, saying that these materials have missing shaders and nothing is
      building them, so their pixels are drawn with the engine's default material. Read, not run: no test makes a
      material that fails to compile; the `-nullrhi` tests drive both kinds with fakes.
    - **The pass material at a material-mode thermal sensor's start.** It is on no mesh before the first capture's
      swap, so the early ask never reached it, and with the wait off frame 0 of the first recording of a launch was
      always drawn with the fallback, however long the level ran first. At its start the sensor now asks for the pass
      material's map directly (`FEngineCalls::AskFor`, the walk's own request), without waiting. The landscape's
      thermal material needs no such request: it is the landscape's own material, which the early ask's walk takes.
    - **The walk is split and tested**: `MaterialsTheWalkTakes` (which materials, game thread only) and
      `MapADrawTakes` (which map a draw of one takes); `...FirstFrameShaders.WalkTakesWhatTheWorldDraws` leaves out a
      primitive of another world, an unregistered one and a hidden one, each by one condition of the walk, takes a
      material used twice once, and on a real RHI checks that a dynamic instance resolves to its parent's map.

## The owner's rulings, 2026-11-24 (in the design's words)

- Fix frame 0; do not only warn. Only segmentation and thermal get it; colour, depth, the cube and optical flow do not.
- Packaged builds get nothing and stay unverified for wind-moved meshes.
- Use the engine's "complete every material in the world, then wait" ("5. yes though we need to check that this is
  valid for in editor and packaged games"). Once at the first frame of every recording, for the whole world ("6. yes").
- A blocking wait with no limit of our own, announced in the log; the early ask without waiting at a sensor's start;
  the wait as a switch, default on, an ini value, in no output file; a Warning when frames are captured with the wait
  off and shaders still building ("7 yes and yes"; "i presuem we will add RPC later"). The reason for the switch, in
  the owner's words: "i can imagine scenes for example where we start the level and then start recording at some point
  in the level (i.e., 10s or 100s of frames or more into the level or perhaps on/off like in a game when certain events
  happen)".
- Editor-only code. Thermal's hand-made step is replaced by the same call, last and in its own commit. The test that
  fails without the fix is a rendered C++ test; no new stage.
- The grey instance frames seen on 2026-11-16 are not chased: the code they were seen on is deleted.
- On the probe's findings ("yes on each"): the first-time freeze of 10.8 s on a large scene is accepted, the switch is
  the way out; the ask and the wait run at a recording's first frame only, not before every frame; with the wait off,
  ask once at the first frame and warn if anything was missing; "ask, wait" repeats until an ask finds nothing, at most
  a few rounds, with a Warning if it runs out.

## Evidence (the testbed's probe records, 2026-11-24, editor build, unless marked)

- It cures the fault: large outdoor scene, first recording of a launch, frame 0 clean in 10 of 10 launches with the
  engine's call, lost in 3 of 3 without it, the last of them after every shader had been built and cached (the cache
  alone does not cure it). The early ask with no wait gave a clean frame 0 in 4 of 4 on a filled shader cache.
- Cost: on the large scene the first ask of a launch 0.85 to 1.14 s of game-thread time with nothing missing; the
  first-time wait 9.7 s for 853 jobs (10.8 s with the ask); later launches about 0.18 s. On S12 and S09 the first ask
  about 130 ms and every wait 69 ms or less. The ask before every frame would cost about 1 ms a frame on the large
  scene (0.2 ms on S12), above the owner's 0.5 ms bar: first frame only.
- Thermal asks for more at its first frame even after the early ask (18 jobs on S12 and S09; 59 and 266 on the large
  scene), so the first-frame ask stays after the sensor's start.
- One round is not always enough (the probe: red with one ask and wait, green with two); piece 1's rendered test,
  `RealisticSensors.CameraSensor.FirstFrameShaders.CutOutPlateShowsTheLabelBehindIt`, green with the rounds (two
  rounds, 16 of 16 pixels), red with the rounds' body disabled (0 of 16), and red without the end-of-frame update.
- With the wait off, the same scene's frame 0 had 0 of its 16 pixels behind the cut-out plate labelled, in every run
  (`...FirstFrameShaders.WaitOffWarnsAndTheFirstFrameIsNotData`), and the Warning fires.
- No golden moved in the probe (both pass with the early ask and the wait at the first frame).
- 2026-11-24, the built fix on the large scene (the testbed's records, 2026-11-24; editor build, RS `85ac9724`, a
  fixed engine step, 1024x1024, a segmentation sensor and a stencil-mode thermal sensor on the scene's partly labelled
  variant).
  - The first recording of a launch, the wait on: frame 0 right in 3 of 3 launches (the labelled pixels that an
    unlabelled wind-moved mesh used to hide are there); wrong on the build without the fix the same day.
  - The first launch after the build: one sensor's first ask found 6 material shader maps being built; one round;
    4,220 ms. That launch's shader cache had been partly filled by the earlier probe, so this is not an empty-cache
    figure: an empty shader cache was not measured with the walk. (The probe, with the engine's call alone: 9.7 s of
    wait for 853 jobs plus a 1.1 s ask the first time on that machine.)
  - Later launches: in the four launches after the first that were recorded with the wait on (two of the partly
    labelled variant, one with a material-mode thermal sensor, one of the whole scene) the log holds no line of the
    rounds: the ask made at the sensors' start had its work built before the first frame.
  - The wait switched off: frame 0 right in 4 of 4 launches (two with 10 s of idle between the sensors' start and the
    first frame, two with none), with the wait-off Log line and no Warning.
  - A material-mode thermal sensor recorded with a segmentation sensor: no wait at its first frame (one launch);
    whether its frame 0 was right was not measured there (no reference).
  - The whole scene with every mesh labelled (1,089 labelled meshes, every frame drawn twice): the exported pictures,
    points, labels and TrackedActors equal a recording made before the fix on 45 of 45 frames (the instance picture on
    44 of 45: one pixel that differs run to run), and the two-draw mismatch count is 0.
  - The small stage maps on the same build: the two golden launches logged the rounds of the map's own thermal sensor
    at 33.5 ms on S12 (one round, 1 map being built found by the first ask) and 43.3 ms on S09 (one round, 0 found),
    one run each. The 66.5 ms and 949.0 ms of decision 10 were measured before decision 11.
  - Not measured: the game-thread time of the ask at a sensor's start with the walk (the probe measured 0.85 to
    1.14 s for the engine's call alone at a launch's first ask); play-in-editor; a packaged build.

## What it does not do

- The lit sensors' three frames after a camera move; optical flow's first frame; material-mode thermal's declared
  warm-up frame. Colour, depth, the cube and optical flow are not in scope; the world-wide ask also builds the shaders
  they use, which may help them (not measured, not claimed).
- A capture made outside any recording gets the early ask and, at the sensor's first capture after its init, the
  rounds (decision 8); nothing after that until the next recording begins.
- A material that never compiles: the rounds end (the 4th round's Warning) and the picture stays wrong. Any such
  material in the set the ask takes (decision 1: the world's, and every loaded UI, post-process and decal material of
  the process) costs 4 asks, 4 waits and that Warning at every recording start, whether or not the sensor draws it,
  as long as each ask submits it again (by the engine's ask, which takes every material that is not complete; not run).
  - 2026-11-24, after the review: superseded by decision 11. A map nothing is building is no work: no wait and no
    extra round, and one Warning per recording per sensor names it. It still costs one ask, and its pixels stay wrong.
- Packaged builds. Texture streaming.

## What would make it wrong

- A frame 0 of a first recording drawn with the default material while the rounds logged that they ran: the ask
  missed a mesh (a kind of primitive the engine's walk does not visit), or the work arrived after the rounds.
- A wait-off recording whose frame 0 is wrong with no Warning: work built and not yet applied that did matter (the
  condition's stated miss).
- The end-of-frame update's cause, if traced, turning out to be something else that a scene can defeat.
