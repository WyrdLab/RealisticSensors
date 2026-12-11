# 0052 — Instances by stencil draws: the world lends the stencil, records name the part and its owner

> **Status: Accepted 2026-11-18 — the owner's decisions in the testbed's label plan (stage 2: "instances by stencil
> draws; parts with owners; kinds deleted") and the owner's answers to the stage 2 design ("yes to all", two
> rounds).** The wording below is the building session's; where a choice was the design's or the building
> session's and not the owner's it says so. Being built on branch `work/labels`, one commit at a time; "Built so far"
> at the foot says how far. ADR-0051 (the world owns the labels) stays in force; this ADR adds stage 2's decisions.
> ADR-0050 stays in force until stage 2 deletes the one-draw kind.
> 2026-11-18, commit 4: the one-draw kind is deleted (decision 11); ADR-0050's refusal and its live guard went with
> it. ADR-0050 is marked superseded later in the stage; its unlisted-class Warning (its decision 6) stays.
> 2026-11-18, commit 5: the world numbers its instances again at a quiet recording start (decision 12); decisions 4
> and 5 gain a dated line each.
> 2026-11-18, commit 6: the material swap and its two materials are deleted (decision 9 gains a dated line).
> 2026-11-18, commit 7: the segmentation settings `InstanceMaterial` and `bAutoLabelOnInit` are deleted (decision 11
> gains a dated line).
> 2026-11-19, commit 8: the tracked components registered for numbers go when the last instance reader leaves, never in
> the middle of a world recording (decision 14).
> 2026-11-19, commit 9: two Warnings and no custom primitive data (decisions 12 and 14 gain a dated line each).
> 2026-11-19, commit 10: ADR-0050 is marked superseded by this ADR (its decision 6 stays); "What ran, and where" at the
> foot closes the stage. No behaviour changed in this commit.
> 2026-11-20: both instance draws of a frame are camera cuts (decision 9 gains a dated line).
> 2026-11-23: the two draws of a frame are checked against each other (decision 15).
> 2026-11-24: ADR-0053 supersedes the sentences that say frames 0 and 1 of the first recording after a launch are not
> data and that one throw-away recording removes it ("What would make it wrong", and "What ran, and where"): in an editor
> run segmentation and thermal now ask the engine for every missing shader of the world's materials at their start,
> and wait for them before every recording's first frame, so frame 0 is data. README_Segmentation.md's section is now
> "Shaders before the first frame (editor runs)".
> 2026-11-30: decision 14's "never in the middle of a world recording" is superseded by ADR-0054 (the sweep is made at
> once; the stream lists the parts as left); the sentence stays as written.

## In plain terms

A segmentation sensor that writes an instance picture used to make it by swapping every labelled mesh's material for
one that draws the mesh's number, drawing, and swapping back: slow, and it also slowed the sensor captured after it.

Stage 2 draws the instance picture with the same stencil draw the class picture uses. Inside one sensor's capture the
world LENDS the stencils: it writes each labelled mesh's instance number into its stencil (the low byte, and in a
world with more than 255 numbers the high byte in a second draw), the sensor draws, and the world puts back what
rests there before anything else draws. The class picture is then looked up from the number. Each instance record
also names the class of the part (the mesh's own tag) and the class of its owner (the actor's tag).

## Context

- A stencil holds one byte. An instance number needs up to 16 bits, so a world with more than 255 numbers draws
  twice (the plan: never three).
- Captures run one after another on the game thread, and each stencil write and each render is a render command
  queued in call order, so the render thread sees one sensor's loan, its draws and the return before the next
  sensor's draws (the design's reading of the engine; stage 0 measured thermal, LiDAR, depth and TrackedActors
  byte-equal beside the probe's two-draw variant).

## Decision

1. **The world lends, inside one capture** (owner, plan item 7). `USensorWorldSubsystem::LendInstanceStencils(Low or
   High)` writes one byte of each live numbered mesh's number into its stencil; `ReturnLentStencils` writes back the
   value its record rests on. Only `SetCustomDepthStencilValue` is called. The loan set is the world's records, not a
   sensor's list of what it draws; a dead mesh is skipped. A mesh with no number that shows custom depth (a
   thermal-only mesh, a mesh tagged with class 0) is lent 0. A mesh that shows no custom depth (a hand-stencilled mesh
   switched off) is not touched.
2. **No world write during a loan** (the design's choice). While a loan is out every world function that writes or
   reads a live stencil `check`s that it is not (`WriteRestingLabel`, `AcquirePrivateStencil`, `RelabelWorld`,
   `RestoreAllLabels`, `TouchMeshLabel`, `RelabelActorMeshes`).
3. **The instance tables** (the design's choice). `GetInstanceTables` gives each number's class (the class its mesh
   shows: the actor's under an actor tag) and the draws; it is built from the records the first time it is asked for
   after the label generation moved, never per frame, in a block never written again, so a frame keeps its pointer.
   One generation counter for labels and numbers: a number handed out, taken up again or given back moves it.
4. **Draws** (owner, plan section 8, Q19; the rule as ruled for the build). 2 when the world's `Config` setting
   `bStartInstancesInTwoDraws` (default false) was set when the numbering began, when a number above 255 has been
   handed out since it began, or when a labelled mesh got no number (decision 5); back to 1 only when the last
   instance reader leaves. The setting is read when the numbering
   begins (the first instance reader); a change while an instance reader lives does nothing until it begins again.
   No RPC sets it.
   2026-11-18, commit 5: the draws also go back to 1 at a quiet session start, where the numbering begins again and
   the setting is read again (decision 12).
5. **The limit** (owner, round 2, question 2). A world hands out numbers 1 to 65,279. Numbers with high byte 255 mean
   "the low byte is a class; no instance": a labelled mesh past the limit gets no number and no record, and wears its
   class with high byte 255 during a loan, so it keeps its class in every picture. That pair reads only with two
   draws, so a world that lends it draws twice, whatever the count of numbers (the main session's ruling after the
   review). One Warning per numbering, the world's, with the count; a segmentation sensor adds none. Numbers
   are handed out, never reused, so a host that spawns and destroys labelled actors reaches 256 (and in a long run the
   limit) in a world that never held that many.
   2026-11-18, commit 5: within one numbering; a quiet session start numbers the world again from 1 (decision 12).
6. **A world numbered per actor** (until the one-draw kind is deleted). Its numbers rest in the stencil, so it has
   nothing to lend: no number in the instance tables, one draw, and `LendInstanceStencils` writes nothing and returns
   false, as it does in a world with no instance reader (the building session's choice; nothing calls them there).
   2026-11-18, commit 4: paid off. No world numbers per actor any more (decision 11).
7. **Every part knows its owner** (owner, plan item 5; the plan's defect 10). Under an actor tag a mesh's own tag is
   read too. The world's record of a mesh, and each `instance_map.json` record, names the part's class (its own tag's,
   else its actor's) and its owner's class (the actor tag's; null when the actor carries none), beside `class_id`,
   which keeps its meaning: what the mesh shows (the actor's class under an actor tag). The stencil and the class
   picture do not change. An own tag that names no class under an actor tag gives the actor's class, with one Warning
   (the design's choice). `schema_version` stays 2: keys are only added.
8. **A part-tag edit takes a new number** (owner, round 2, question 8; the owner's half is the main session's
   ruling after the review). The key of a mesh's number is its component name, its class, its part class and its
   owner (the actor tag's class, or none). A mesh wears the number of its key as it is now: the number first given
   to that key, else the next. So a part tag edited under an actor tag, or an actor tag added or removed (also one
   whose class equals the part's own), takes another number, and a tag edited back puts the mesh back on its key's
   first number; a record never changes what it says. A segmentation sensor sees a mesh that wears another number
   than when the actor's period opened as a change: it closes the period ("reclassified") and opens another.

9. **The instance picture is drawn by stencil draws** (owner, plan item 7; the design's sections 3 and 5 with its
   corrections C1, C2, C3, C9). For a segmentation sensor with instances (`bUseDualPassInstance`, the kind that was
   two-draw):
   - **A frame's draws** are recorded with its settings at `RecordFrameSettings`, before the draws: 0, 1 or 2
     (`FSegFrameSettings::InstanceDraws`), with the pointer to the world's instance tables taken at the same point
     (`FSegFrameTables::InstanceTables`). It is 0 (the class read at rest, no loan, no instance image) whenever the
     sensor is not one of the world's instance readers (`IsInstanceReader`, read-only, new), whatever its live switch
     says, and when its live instance switch is off (C3). Whether a sensor is an instance reader is decided at its
     START and nowhere else (the main session's ruling after the review of this commit): only a sensor started with
     instance output on asks the world for its numbers, at its start and at its rescans; one switched on later never
     does, a rescan included, so its frames stay at rest with a right class picture in a world drawn once or twice.
     A reader whose second target or queue could not be made records 0, not 2, in a world drawn twice (one Warning
     per start: its class picture is right, it has no instance picture). Before the lend the sensor compares the world's tables with
     the frame's; if the labels moved in between, the frame is recorded again, so its tables and the loan list are
     of one generation (the building session's choice of the two ways the review offered).
   - **The capture** (`CapturePasses`), one game-thread function: lend the low byte; the class render and its readback;
     with two draws lend the high byte, one more render into the second target with the class render's state (no
     show-only list, no material), its readback; return the loan through a scope guard, so every exit returns it.
   - **The second target and its queue** are made at the start for every sensor started with instances on, used only
     while the world draws twice (the design's choice 5). Its slot ("instance") is listed while this sensor is an
     instance reader of a world that draws twice: in a world drawn once `session_stats` has no `instance` block.
   - **A frame knows which pictures it expects** (C1). A rendezvous slot can say, per frame, whether the frame was
     captured with its pass (`FReadbackQueueSlot::IsPartOfFrame`); a frame drawn once is not waited for, dropped or
     counted for the second picture (`ECompanion::NotPart`), so frames in flight when the world switches from one draw
     to two export whole and complete, with no LOST DATA line.
   - **The second picture of a frame drawn twice is a REQUIRED part** (owner, round 2, question 4). It is waited for
     like any required part: free-running, until it lands or a full queue drops the frame whole
     (`frames_dropped_overflow`); at a synchronous flush or the session-end drain, up to the long bound
     (`RequiredFlushTimeoutSeconds`, 5 s), after which the frame is dropped whole (`frames_dropped_incomplete`, a
     Warning "a required part never landed"). A frame is never written with half its numbers.
   - **The decode**, one walk making the class-id, colour and instance images (`MakeLookupImages`): number = low + 256
     x high (high 0 with one draw); high byte 255: the low byte is the class, no instance (what a labelled mesh past
     the limit wears during a loan, decision 5: the decode and the loan agree); else the class is the tables' class of
     the number, 0 for a number with no entry. The instance image is (class, high, low), black for no instance. A frame
     drawn at rest decodes as before.
   - **Frame 0** has its instance picture: nothing swaps a material, so the swap's warm-up discard is deleted and
     `warmup_channels.instance` is no longer declared (owner, round 2, question 1).
   - **Files**: each frame drawn with instances says `instance_draws` (1 or 2) in its metadata (through
     `FSensorTimingInfo::InstanceDraws`, as the grass counts go); `instance_method` reads `stencil_draws` in
     `instance_map.json` and `sensor_config.json`.
   - **The sensor's own render target** now holds the low byte of each pixel's instance number for such a sensor, not
     its class: a host that shows or samples it directly sees numbers.
   - The swap's code (`CaptureInstancePass`, `InstanceMaterial`) is called by nothing and goes later in the stage.
     2026-11-18, commit 6: deleted with the materials `MI_InstanceID` and `M_InstanceID`: `CaptureInstancePass`,
     `IsSeeThroughToStencil` (the swap kept a see-through slot on its own material, ADR-0045; the stencil draws use
     the class render's materials, so both pictures see through such a slot), the sensor's show-only list of labelled
     meshes (`ShowOnlyComponents`, filled only for the swap's render; with it the sensor's `ReleaseActorAllocations`,
     which only emptied it; the building session's choice) and the constructor's default for `InstanceMaterial`. The
     property stays this commit, read by nothing and with no default; the next commit deletes it. The plugin's
     Showcase map held the one other user: the cube `CubeA3` (tagged `RS_Seg=car`) had `MI_InstanceID` as its override
     material, a swap material saved into the map by accident (the design's C8); its override is cleared, so it
     draws its mesh's own material, and its external-actor file is the only content file changed (owner, round 2,
     question 13).
     2026-11-19, commit 10 (a consequence of commit 6, written down then): with the show-only list gone, a segmentation sensor that a
     host puts in show-only render mode (`PRM_UseShowOnlyList`, by editor, Blueprint or an RPC config key) draws only
     what the host lists; before, a sensor with instances filled the list with labelled meshes and emptied the host's
     entries at each start. An empty list gives empty pictures, with no message. No content, stage, test or script
     uses the mode.
     2026-11-20: **both draws of a frame are camera cuts**, so the two bytes of a number come from pictures made under
     the same conditions (`RenderCapturePass(bCutThisRender)`, asked by `CapturePasses` for the second draw; test
     `RealisticSensors.CameraSensor.FirstRenderCut.Segmentation`: two cuts per two-draw capture). What was wrong: in a
     world drawn twice only the first draw was a cut. On one consumer's scene, at trees whose two material sections
     use a masked, two-sided, wind-moved material with a pixel depth offset, rendered through the Movie Render Queue,
     the second draw read 0 where the first read the tree; the joined number named another mesh and the class picture
     took that mesh's class (0.24% of the pixels, every frame). How it was found: a consumer's trial compared its old
     and new class pictures, and a class-only sensor beside the instance sensor was right on every pixel. The fix was
     shown on that consumer's scene: 65,788 differing pixels in 90 sampled frames became 0 (one render). NOT known:
     the engine mechanism; the testbed's own label scene never showed the defect, also with temporal anti-aliasing,
     motion blur, vertex-deformation velocity and LOD 0 forced, and with masked, wind-moved, depth-offset meshes
     added. Correction, 2026-11-20: forcing the anti-aliasing and motion blur console variables is no test, because a
     segmentation view switches both off itself (the anti-aliasing show flags in the sensor's constructor, the motion
     blur show flag where its post-process material is added), so they changed nothing in that view. The label scene WAS tried with masked,
     wind-moved, depth-offset meshes, with one mesh whose opaque section stands behind such a section, static and
     movable, and with velocity from vertex deformation and LOD 0 forced; NOT tried: rendering through the Movie
     Render Queue, and a trunk section that itself uses the masked, wind-moved, depth-offset material. Cost, a look
     only (the testbed's label scene at 1024 x 1024, one run each): the instance sensor's median
     capture cost 0.87 to 1.16 ms a frame (another two-draw sensor's 0.49 to 0.84; the class-only twin's, unchanged
     code, 0.61 to 0.54); on a large scene it is measured separately. Measured, 2026-11-20: one large outdoor scene,
     1,089 labelled meshes, a colour camera and a segmentation sensor with instances at 1024 x 1024, untraced, editor
     Development build, three runs a side on the same day: before the fix 23.20, 22.97, 23.31 frames a second, with
     it 23.03, 23.30, 23.47; with 161 labelled meshes 32.39, 33.15, 33.55 against 33.84, 33.45, 33.34. The runs
     overlap: no cost found. The segmentation sensor's own capture cost 1.03 against 0.98 ms (medians). On that
     scene, one recording with the fix against one made before it: the class picture, thermal, depth, LiDAR and
     tracked-object files byte-equal on 45 of 45 frames, the instance picture on 44 of 45 (one pixel between two meshes
     of one class, which also differs between two runs of one build).
     2026-11-23: the `RenderCapturePass(bCutThisRender)` named above is now `RenderCapturePass()`, and the virtual
     `CutsCameraOnFirstRender` is `CutsCameraOnEveryRender`: once thermal's material-id render became a cut too
     (ADR-0023, 2026-11-23), every render of every sensor that asks for cuts was one, so the parameter distinguished
     nothing. A refactor, no behaviour change; the test `RealisticSensors.CameraSensor.FirstRenderCut.Segmentation`
     keeps its name and its two cuts per two-draw capture.
10. **The hand-stencil rule reaches every primitive the walk meets** (owner, round 2, question 3). A primitive that is
    not a mesh (a landscape's surface, a particle system, a text component) and shows a stencil typed by hand has its
    custom depth switched off while a label reader lives, again at every walk that meets it after its host switched
    it on, and on again when the last reader leaves; its stencil is never written. One Warning per walk counts meshes
    and other components together and names the first: they show a custom depth stencil that is not an RS label; a
    mesh is labelled by a tag on its actor or on itself; a component that is not a mesh cannot be labelled. It so
    leaves the class pictures and stencil-mode thermal too, where it showed as a class.
11. **One kind of segmentation sensor** (owner, plan item 9; the design's section 6; 2026-11-18, commit 4). Every
    segmentation sensor with instances is the stencil-draw kind of decision 9: one number per labelled mesh, numbered
    by the world, the class looked up from the number.
    - **Deleted:** the setting `Config.bUseDualPassInstance` and its frame copy; the one-draw (per-actor) numbering,
      its 254-number pool, its records and its files' branches (`unique_stencil`, `reserved_stencils`, `instance_unit`
      "actor", a null `component_name`, `instance_method` "per_instance_stencil"); the reader uses `TwoDraw` and
      `OneDraw` (one `Instances`); ADR-0050's refusal of a start that would mix kinds, the live guard against a change
      of kind (`KeepClaimedLabelSlotUse`, `RefusesChangeOfKind`, configure_sensor's `FindSegKindChange`) and the kind
      type `ESegLabelSlotUse`. A label reader is still refused for another data asset or tag prefix than its world's
      (ADR-0051), and `not_initialized_sensors` still names such a sensor.
    - **A removed setting** in an `attach_sensor` or `configure_sensor` config names no property: the strict pass
      refuses the whole call, -32004 `config_path_invalid`, nothing applied, with no special text (the design's choice
      9). A saved Blueprint or map that carries it loads without it, with no message (owner, round 2, question 9).
      2026-11-18, commit 7: two more settings are removed the same way, `Config.InstanceMaterial` (read by nothing
      since commit 6) and `Config.bAutoLabelOnInit` (ignored since ADR-0051: the world labels while a reader lives),
      with the Warning a false value logged and the `auto_label_on_init` key of `sensor_config.json` (written true
      since ADR-0051). Thermal's own `Config.bAutoLabelOnInit` is another setting and stays. No content file of the
      plugin or the testbed holds either property.
    - **What rests in a stencil** (the world's order): thermal's private number, else the class, else the mesh's own
      values. The world's label tables lose `InstanceOfStencil`; `ClassOfStencil` and `OwnerOfStencil` speak only of
      private numbers.
    - **Thermal's private numbers** are handed out from 255 down, skipping 0, the data asset's classes and every
      number the records rest on or hold (each tagged record's class, each private number), no longer read from the
      live stencils (equal at rest: every mesh the world writes is a record). Their order and `stencil_allocations`
      do not change.
      2026-11-18, review of commit 4: "equal at rest" is not true in one case, and `stencil_allocations` can change
      there. A tagged mesh whose class is a bare number outside the data asset (S09's 220, say) and that wears its own
      private number shows no stencil of that class; the live read then handed the class out as another mesh's
      private number (a number its class comes back to when the override goes), and the records skip it. Also
      skipped now: a tagged mesh whose host switched custom depth off, a record whose mesh is dead; no longer skipped:
      an untagged mesh a host stencilled by hand after the walk ("What would make it wrong" lists that). Tests:
      `RealisticSensors.Labels.Numbers.PrivateNumberSkipsATaggedClassOutsideTheAsset`, and private numbers given back
      and handed to another actor's override, `.PrivateNumberGivenBackGoesToAnotherOverride`.
    - **`instance_output_enabled`** in `sensor_config.json`, and whether teardown writes a final instance map, read the
      instance switch as the sensor last recorded it: at its start, at each capture (`RecordFrameSettings`) and at a
      session's start and end (`RecordedEnableInstanceOutput`; the building session's choice: the points where the
      deleted guard wrote it, so the files say what they said for a sensor that was two-draw).
      2026-11-18, fix of the review of commit 4: superseded by decision 13 (the files follow whether the sensor reads
      instances; teardown's final map too).
      Also not true as written: the deleted guard also ran at `Rescan`, `RescanActor`, `RegisterInstanceActor` and
      `AssignInstanceIDs`, which did not write the recorded switch after commit 4.

12. **The world numbers its instances again at a quiet recording start** (owner, round 2, question 12, answered
    yes; the design's C11; the main session's rulings on frames in flight and on a continued folder). When a recording
    session starts, the world recorder's or a controller's, the capture driver asks its world first, in
    `FSensorCaptureDriver::BeginSession` (one place for every owner), before the session runs in the ledger of names
    and before any of its sensors is given its folder, initialized or opened
    (`USensorWorldSubsystem::NumberInstancesAgainAtSessionStart`). The start is QUIET when all of these hold:
    - the session does not continue a folder's frame numbering: its start frame number is 0 (a start frame above 0,
      or -1 for "go on counting", is the user's one recording going on, and its earlier frames carry the old numbers;
      the main session's ruling);
    - no session of any owner runs in the world (the world's own ledger of names, in which every owner's driver notes
      its session, read before this one is added: `FRsNameLedger::HasRunningSession`);
    - no instance reader holds a frame captured and not yet delivered (`UCameraSensorBase::HoldsUndeliveredFrame`: an
      entry in a readback queue its rendezvous lists, or a frame in its frame worker; a session's end lands its own
      tail before the session leaves the ledger, so only a capture outside a session, or a driver destroyed
      mid-session, can leave one);
    - no instance reader has its records open outside a session (a hand-driven, Manual sensor writing its own
      folder, whose map names the numbers its frames were drawn with; the building session's choice, the
      conservative side of the rule, kept until the owner decides at the first stop).

    At a quiet start the world first dispatches the rescans still pending (an actor spawned or retagged since the last
    dispatch is labelled, so it takes its place in name order, as a fresh start of the same scene gives it); then it
    numbers every labelled mesh again from 1 in actor name order, and actor ids from 1 (`RenumberInstances`, as a full
    rescan does); it reads `bStartInstancesInTwoDraws` again, so the draws go back to 1 at 255 numbers or fewer unless
    the setting is on; every instance reader rebuilds its records from the new numbers in memory (`AssignInstanceIDs`,
    its own request spent, as in `rescan_world`); the label generation moves. Then the sensors initialized by the
    start read the new numbers, and each segmentation sensor's session start writes `instance_map.json` and
    `sensor_config.json` with them, so the map a session opens with matches its first frame; TrackedActors'
    per-component `instance_id` follows from the session's first frame (the tracked components are registered again
    under the new numbers). A reader the starting session does not take in (another owner's sensor between its
    sessions) keeps its last folder's map with the old numbers: its next capture writes the map again with the new
    numbers, with one Warning that the folder now holds frames numbered before and after a renumbering (start a new
    folder to keep them apart); its next session start writes the map anyway.

    A start that is not quiet keeps the numbers, with one Log line (not a Warning) that names every reason that held
    and the first sensor it held for. Two of them can last: a reader with its records open keeps every start from
    numbering again until that sensor shuts down, and a frame left in a hand-driven sensor's queue until that sensor
    captures again; the review of this commit asked for that to be said, and the owner decides at the first stop
    whether a Log is enough. A world with no instance reader numbers nothing. Inside a recording nothing changes: a
    number is never given to another mesh. What a user sees: a still-live actor's `actor_id` and instance ids are no
    longer kept from one recording to the next; a recording's ids depend only on what is in the scene at its start
    (spawns the start has not yet dispatched included). A driver with no ledger (a test owner) keeps the numbers; a
    controller's resume from Paused is no session start.
    2026-11-19, commit 9 (a rule since that date): when the reasons include an instance reader with its records open
    outside any running session (a sensor in Manual control mode, or one started by hand, that stays started: the one
    reason that can last for good), the line is a Warning, once per start, that names the sensor and its control mode
    and says that it keeps the numbers for every recording in this world until it shuts down; the other reasons stay a
    Log line. A reader whose records are open INSIDE another owner's running session was named as "outside a session"
    until this commit (a World sensor of the world's running recording, beside a controller's start); it is now named
    as "in a running session" (a Log reason beside "another session runs"). Which starts keep the numbers is unchanged. And a recording that starts at frame 0 into folders that
    already hold frame files (a sensor's folder, or the world recorder's `TrackedActors`) says ONE Warning for the
    session: how many folders, the first, and that the older frames stay on disk and belong to the earlier recording
    (their instance ids are the earlier recording's map's). A session that continues a folder's numbering (start frame
    not 0) says nothing. The test is made where each folder is given (`FSensorCaptureDriver::BeginSession`), once per
    folder per session start, never per frame: a folder that does not exist costs one check, and the walk below a used
    one stops at its first file whose name is six or more digits (`HoldsFrameFiles`; the owner's own folders through
    `ISensorCaptureDriverOwner::GetOwnFrameFolders`). The session's `FrameCosts` folder is not looked at.
    2026-11-19, the fix of commit 9: a reader with open records that the STARTING session takes in (a World or Group
    sensor started before its owner's first recording) keeps the numbers for that recording only, since its records
    close when it ends and the next start numbers again with no shutdown: it is named on a Log line ("was started
    before this session, which takes it in"), and the Warning is for a reader that no running or starting session
    takes in. Which starts keep the numbers is unchanged. Test:
    `RealisticSensors.Labels.Numbers.ReaderStartedBeforeItsOwnersSessionKeepsNumbersOnce`.
13. **Files and records follow whether the sensor reads instances, not its live switch** (the main session's ruling
    after the review of commit 4; 2026-11-18). A segmentation sensor READS instances when it was started with
    instance output on (`bInstancesAtStart`, decided at its start and nowhere else, decision 9); its live switch
    (`Config.bEnableInstanceOutput`) decides only whether a frame is drawn with instances and its instance image
    written.
    - A sensor that does not read instances writes no `instance_map.json` and registers no instance, whatever its
      switch says later; its `sensor_config.json` says `instance_output_enabled` false.
    - A sensor that reads instances keeps its records current whatever its switch says (a spawn, a retag, a destroy
      while the switch is off: the world keeps numbering for it), so a frame drawn after the switch goes on again
      finds every id in its map; it closes its records and writes the final map at a session's end and at its
      teardown whatever its switch says.
    - `instance_output_enabled` is true only for a sensor that reads instances whose switch, as last recorded (its
      start, each capture, a session's start and end), is on; the map's keys (`instance_count`, `instance_method`, ...)
      and the tracked-component pose tolerance are written for every sensor that reads instances.
    Both cases were older than commit 4 (a change "within one kind" stood for a sensor that was two-draw) and became
    every sensor's with it.
14. **The tracked components go with the last instance reader, never in the middle of a world recording** (what
    stage 1 left registered: ADR-0051, "Not covered at stage 1"). TrackedActors cannot say that a component is gone: a
    component absent from a frame holds its last emitted pose (`ExportActorMetadata`'s delta rule), so a removal
    inside a recording would leave a replaying reader with an id no mesh wears and a pose that no longer follows the
    actor. The world recorder is the one writer of TrackedActors (`ExportActorMetadata` runs only in its own capture
    hook, `BeforeSensorsCapture`; no sink publishes the tracked components), so only its recording holds a removal back:
    - **The sweep.** It gives back the number of every tracked component the numbering registered whose mesh carries
      no number NOW (`SweepNumberedComponents`, `InstanceIDOfMesh` 0): with no instance reader that is every one; with
      one, only the stale ones (a mesh that lost its label while nothing numbered). An entry goes, or goes back to its
      host's id (below).
    - **When.** When the last instance reader leaves (`StopNumbering`) the sweep is made at once if the world recorder
      is not recording, whatever a controller's session does; otherwise it is OWED and made when that recording ends
      (`StopRecording`, after the driver's `EndSession`). Every world recording ends there, so none starts with the
      sweep owed, and a recording's start resets the emit history: the next world recording's frame 0 lists none of
      them, and nothing in the format has to say "gone". Nothing cancels an owed sweep: a numbering that begins again
      in the same recording (a new instance reader) registers its meshes again (each adopts its new number and keeps
      its pose history), and the sweep at the recording's end drops what carries no number then. A controller's
      session neither holds the sweep back nor makes it.
    - **A host's registration is the host's** (`RegisterTrackedComponent`; `FTrackedComponent::bByHost` and
      `HostInstanceID`). The numbering may show its number on the entry while the mesh carries one
      (`FTrackedComponent::bForNumber`); when the number goes (the sweep, a relabel, an untag, a renumbering:
      `GiveBackNumber`), the entry goes back to the host's id and stays. A host that registers a component already
      numbered makes the entry the host's too: the number shows while numbered, the host's id after. The numbering
      never removes a host's entry; an actor's destruction removes all of its entries.
    Custom primitive data slots 0 and 1 keep the number and the class (2026-11-19, commit 9: no longer; see the line
    below). What a user sees: a world recording made after
    the last instance reader left lists no `components[].instance_id` for the numbers it left. The golden `six_sensors`
    moves in two files: `TrackedActors/000000.json` loses the four actors' `components`, and `000001.json` no longer
    repeats the four actors (their record no longer changes between frames 0 and 1, so the delta rule writes it once).
    2026-11-19, commit 8: gaps of the same kind stay, each under a `FIXME:` at its place: inside a recording, an actor
    untagged to no class, and a renumbering at a rescan (an old id that no longer exists is never marked gone; a
    relabel that takes new numbers is the same case), each unregister components that TrackedActors then shows as
    unchanged; and in a recording where the numbering begins again, or for a host's component at a renumbering, an
    unmoved component keeps its old id in the files (its new number is written only when it moves). The format has no
    way to mark a removal or an id change of an unmoved component; adding one is a format change, the owner's.
    2026-11-19, commit 9 (a rule since that date): the world writes NO custom primitive data. Slots 0 and 1 (the
    number and the class) were written on every numbered mesh for the material swap, and nothing reads them since the
    swap went (decision 9): no C++ reader in the plugin, and no material or other asset in the plugin's or the
    testbed's `Content/` holds the name (a byte search, ASCII and UTF-16; the one hit was the Showcase cube's saved
    values, cleared in this commit). What is left on a mesh: whatever its own asset or its host gave it. RS wrote the
    component's runtime values (`SetCustomPrimitiveDataFloat`, the engine's transient `CustomPrimitiveDataInternal`),
    which no save keeps, so a process that runs this code carries no stale RS value; a saved asset can still hold
    values saved as its defaults (`CustomPrimitiveData`), as the Showcase cube did (how they got there is not known).
    A mesh's number is read from the world (`InstanceIDOfMesh`).
15. **The two draws of a frame are checked against each other** (owner, 2026-11-23). The two bytes of a number
    were joined per pixel on trust: where the two draws saw different surfaces the joined number named a third
    mesh and the pixel took its class, silently (the defect of 2026-11-20 on a consumer's scene was one cause;
    both draws being camera cuts removed that cause only). Now each draw also writes the depth of the labelled
    surface it saw: the stencil material puts the custom depth into green (times `DepthTokenScale`, 1/2048) and its
    remainder within 16 cm into blue, both tested as the label is (under the label's occlusion test while
    `bEnableOcclusionCorrection` is on, untested while it is off). Where nothing labelled is seen the custom depth is
    the engine's far value, which is OUT of a half-float's range at either scale: about 1e13 cm on UE 5.8 (read in
    the engine's source: `r.SceneDepthFudgeFactor`, default 1e-13, `SceneView.cpp`; engines up to 5.7 used 1e-8). So
    the token of such a pixel is whatever the render target makes of an out-of-range value; the join needs only that
    both draws of a frame make the same of it, which they do through one shader and one conversion. Measured on
    D3D12 with the throw-away probe: it read back as 65504 in both draws and no such pixel ever differed; not
    measured on Vulkan. (Correction, 2026-11-23: this text first said the far value was 1e8 cm and that 1/2048
    brought it inside a half-float; that was a reading of an older engine's number. The scale is a power of two and
    has no other meaning: 1/1024 at `0a85b87d`, 1/2048 since `3bfd8670`.) In a frame drawn
    twice a pixel whose green or blue differs in its bits between the two pictures is written with no label (class
    0, no instance) and counted: `instance_mismatch_pixels` in the frame's metadata beside `instance_draws`, and
    `instance_mismatch_pixels` and `instance_mismatch_frames` in the sensor's `session_stats`; one Warning per
    session names the first such frame. The keys exist only where a frame was drawn twice and checked (the
    owner: no golden moves). The compare is by the BITS of green and blue, with no tolerance and no floating-point
    compare: both pictures are half-float and come from one shader in one frame, so equal tokens are bit-equal; a
    not-a-number against a number differs, and one not-a-number pattern on both sides agrees (the shipped material
    writes none). The material asked is the one the renders draw with, applied at the sensor's start, not a
    `Config.StencilMaterial` written later without a restart (the review of this decision's first build, 2026-11-23:
    asked of `Config`, a sensor started with a material that writes no token and switched to the shipped one would
    have been checked against its labels). A stencil material without a scalar parameter `DepthTokenScale` above 0
    writes no token; its sensor's draws are joined unchecked, as before, and it says so in one Warning (the owner).
    So is one that carries the parameter and whose compiled shaders read more than depth and stencil
    (`ReadsOnlyDepthAndStencil`, the predicate the capture already asks for its lighting-off state): the shipped
    material's debug view (`bEnableSceneView`) reads the scene's colour and writes no token, and a compare there
    would unlabel nearly every labelled pixel (the main session's ruling on the review of the material,
    2026-11-23). So is one with no compiled shaders on the platform yet: what it writes cannot be told, and its
    frames are checked from the first one drawn after its shaders are there. The Warning names the one reason that
    applies. What the check cannot see: a fault both draws share, any fault in a world drawn once, and two labelled
    surfaces at the same depth at one pixel. Measured before the build with a throw-away probe (plain centimetres in green): no pixel
    differed between the two draws in four recordings of the label stage and four of a large outdoor scene with
    wind-moved foliage (1,089 meshes), and a mesh hidden between the two draws was caught on exactly its 6,198
    pixels; among that scene's foliage 0.8% of neighbouring pixel pairs of different meshes shared a green value
    and 0.011% shared green and blue, which is why both channels are compared.

## What would make it wrong

- Something that shows a stencil the world does not know of would be read as an instance byte (another mesh's class
  and id). Since decision 10 the kinds a walk meets are covered; not covered: a mesh that a host switches custom
  depth on for after the walk, or a primitive spawned between a walk and a capture, until the next walk; a BSP
  brush, whose surface is a model component the level owns and no actor walk meets; and the actors that arrive with
  a streamed level or a World Partition cell, which raise no spawn event, so their stencil-showing primitives (a
  landscape streaming proxy's surface included) are met by no walk until the next segmentation start or
  `rescan_world`.
- A Nanite mesh's stencil is not shown to land before each of two renders of one frame (not settled by reading).
  2026-11-19: two Nanite cases ran on a real GPU without a wrong pixel ("What ran, and where"); the general case
  stays unsettled.
- (2026-11-19.) The first capture after a launch, in an editor binary, can draw UNLABELLED wind-animated meshes
  (landscape grass, foliage) as solid cards while the engine fetches their depth-only shaders, so labelled things
  behind them lose their label: on such a scene frames 0 and 1 of the first recording after a launch are not data
  for the class picture, the instance picture or stencil-mode thermal. Measured on a large outdoor scene; later
  recordings in the same launch are clean; it is not caused by the instance draws (the earlier material swap had the
  same frame 0). One throw-away recording first removes it. A packaged build was not run.
- One edge pixel can take its two bytes from two meshes in a world drawn twice (measured 1 to 3 in about 67 million;
  accepted by the owner).
- (Decision 12.) A frame or a map that can name an old number after a quiet start: a sensor that reads instance
  numbers and is not one of the world's instance readers (none today: only a segmentation sensor started with
  instance output asks for them), a readback queue a sensor holds a frame in and does not list to its rendezvous, or a
  consumer that joins two recordings by `actor_id` or instance id. A session whose sensors are opened without
  `FSensorCaptureDriver::BeginSession` would not number again (none today).
- (Decision 15.) Two labelled surfaces whose depths at one pixel agree to the token's step (about 0.008 cm, or,
  beyond about 300 m, an exact multiple of 16 cm) pass the check as one surface: a pixel the two draws took from
  them is joined on trust, as before the check. A fault both draws share, and any fault in a world drawn once, is not
  seen at all.
- (Decision 15.) The marker is the parameter's presence, not what the material writes. A user's stencil material that
  carries `DepthTokenScale` above 0, reads only depth and stencil, and writes something else in green or blue (the
  label copied into all three channels, as the material did before 2026-11-23) would have most labelled pixels of a
  frame drawn twice written unlabelled and counted. The debug view is kept out by the second test, which reads the
  drawn material's compiled shaders. A material with no game-thread shader map yet is joined unchecked, with the
  Warning, until its shaders are there; a started sensor's own material is not expected to meet that at a real
  capture (its start compiles it in an editor; a cooked build loads it). The material asked is the one applied at
  the start: a host that swaps the drawn post-process material by another route than a restart would be asked about
  the wrong one. Not run: a real material with the debug view on in a world drawn twice, and a packaged build.
- (Decision 15.) The bit compare holds while both pictures are the same format and come from one shader in one
  frame. A change that renders either target in another format, or the two draws with different post-process
  settings, would make equal surfaces differ. Under `-nullrhi` the tests land the second picture as 32-bit floats,
  with tokens a half-float holds exactly (and, for the not-a-number case, the pattern the half lands as).

## Built so far

- Commit 1 (2026-11-18): the world lends the stencil (`GetInstanceTables`, `LendInstanceStencils`,
  `ReturnLentStencils`, `InstanceDraws`, `bStartInstancesInTwoDraws`, `FRsInstanceTables`, `ERsInstanceByte`,
  `RS::Labels::MaxInstanceNumber` and `ClassOnlyHighByte`; the lent flag and its checks; the limit and its Warning).
  Nothing calls the loan yet: no picture or file changes. Tests: `RealisticSensors.Labels.Loan.*` (3),
  `RealisticSensors.Labels.Instances.*` (6).
- Commit 2 (2026-11-18): records name the part's class and the owner's (`FRsMeshLabel::PartClassID`,
  `bOwnerTagged`, `OwnerClassID`; `PartClassOf`, `OwnerClassOf`; the reuse key gains the part class). Each
  `instance_map.json` record gains `part_class_id`, `part_class_name`, `owner_class_id`, `owner_class_name`; a
  segmentation sensor's own match of an actor against its registration compares the part class too, so its map
  follows a part-tag edit. A one-draw (per-actor) record, until that kind is deleted: its part class is its own
  class, its owner the actor's tag (null when the actor carries none). Tests:
  `RealisticSensors.Labels.Records.PartTagIsReadUnderAnActorTag`, `.OwnerClassIsNullWithoutAnActorTag`,
  `.PartRetagMintsANewNumber`.
- Fix 1 of the review (2026-11-18): a mesh wears the number of its key as it is now (the world's keep test asks for
  that, not for a number in the history), and the owner is part of the key (decision 8 as it now reads). The sensor's
  match reads the record of the number each mesh wears and compares it with the numbers worn when the actor's period
  opened (`FSegActorInfo::WornIDs`). Tests: `RealisticSensors.Labels.Records.PartTagEditedBackTakesItsFirstNumberAgain`,
  `.ActorTagAddedThenRemovedPutsPartsBackOnTheirOwnNumbers`, `.OwnerChangeAloneTakesANewNumber` (each run red on the
  code before the fix).
- Fix 2 of the review (2026-11-18): the class-only pair implies two draws (decisions 4 and 5); a segmentation sensor
  no longer warns per mesh past the limit; the return of a loan clamps as the resting write does. Tests:
  `RealisticSensors.Labels.Instances.ALabelledMeshWithoutANumberMakesTheWorldDrawTwice`,
  `RealisticSensors.Labels.Loan.AMeshTaggedClassZeroIsLentZero`, `.AWorldNumberedPerActorLendsNothingAndDrawsOnce`.
- Commit 3 (2026-11-18): the instance picture is drawn by stencil draws (decision 9) and the hand-stencil rule reaches
  every primitive (decision 10). Tests: `RealisticSensors.Segmentation.Lookup.*` (10),
  `RealisticSensors.Labels.HandStencilled.NonMeshPrimitiveIsSwitchedOff`; the swap's warm-up and dual-pass decode tests
  are replaced by them.
- Fix of the review of commit 3 (2026-11-18): an instance reader is decided at the start; a reader with no second
  target draws at rest; a non-mesh primitive switched on again is switched off again; the Warning's words. Tests:
  `RealisticSensors.Segmentation.Lookup.SwitchedOnAfterStartStaysAtRestAfterARescan`,
  `.TwiceDrawnFrameWithoutItsSecondPictureIsANamedLoss`, `.RealCaptureLendsEachByteAndReturnsTheRest`,
  `RealisticSensors.Labels.HandStencilled.NonMeshPrimitiveSwitchedOnAgainIsSwitchedOffAtTheNextWalk`.
- Commit 4 (2026-11-18): one kind (decision 11). Tests deleted with the kind: `RealisticSensors.Segmentation.LabelSlot.*`
  but the ones kept below (`ClassThenNumberRefused`, `NumberThenClassRefused`, `SameKindAccepted`,
  `LiveChangeOfKindRefused`, `KindFixed.*`); `RealisticSensors.Labels.Numbers.SecondOneDrawSensorReadsTheFirstsNumbers`,
  `.OneDrawLeavingPutsClassesBackWhileAReaderStays`, `.DryOneDrawPoolStillRelabelsNumberedActors`,
  `.ThermalStartAfterOneDrawLeftKeepsEachClassItsValues`, `.OverrideOnAOneDrawNumberIsTakenBack`;
  `RealisticSensors.Labels.Readers.LidarReadsClassBesideOneDraw`,
  `.ThermalReadsClassOfAPerActorNumberWhicheverStartedFirst`;
  `RealisticSensors.Labels.Tables.PerActorNumberOverPrivateNumberOverItself`;
  `RealisticSensors.Labels.Loan.AWorldNumberedPerActorLendsNothingAndDrawsOnce`. Kept on a sensor refused for another
  data asset, under `RealisticSensors.Labels.Lifetime.`: `GivenBackAtShutdown`, `GivenBackAtEndPlay`,
  `StaleHolderDropped`, `SecondWorldIndependent`, `RefusedHoldsNoClaim`, `RefusedSessionSensorHoldsNoFolder`,
  `NotStarted.*` (7); `RealisticSensors.Api.StartRecording.NotInitializedSensorsListed` likewise. New:
  `RealisticSensors.Api.AttachWithARemovedSegmentationSettingIsRefused`.
- Commit 5 (2026-11-18): the world numbers its instances again at a quiet recording start (decision 12). Tests:
  `RealisticSensors.Labels.Numbers.QuietSessionStartNumbersAgain`, `.SessionStartBesideALiveSessionKeepsNumbers`,
  `.SessionStartWithAFrameInFlightKeepsNumbers`, `.SpawnAndDestroyOverManySessionsStaysAtTheLiveCountAndOneDraw`,
  `.QuietSessionStartPutsTheDrawsBackToOne`. Its review's fix (2026-11-18): pending rescans dispatched first, a start
  that continues a folder is not quiet, a reader outside the starting session writes its map at its next capture,
  the Log line names every reason; tests `RealisticSensors.Labels.Numbers.
  QuietSessionStartNumbersASpawnOfTheSameTickInNameOrder` (red before the fix), `.SessionStartThatContinuesAFolderKeepsNumbers`,
  `.SessionStartBesideAHandDrivenReaderKeepsNumbers`, `.ReaderOutsideAQuietStartWritesItsMapAtItsNextCapture`;
  `.QuietSessionStartPutsTheDrawsBackToOne` (survivors that sort last, the setting's arm) and
  `RealisticSensors.WorldSubsystem.Takeover.SameFolderRestartRebases` (the numbering from 1) strengthened.
- Fix 1 of the review of commit 4 (2026-11-18): files and records follow whether the sensor reads instances
  (decision 13). Tests: `RealisticSensors.Segmentation.Instances.StartedOffSwitchedOnWritesNoMapAndSaysOff`,
  `.StartedOnSwitchedOffStillWritesItsFinalMap`, `.SpawnWhileSwitchedOffIsInTheMapWhenSwitchedOnAgain` (each run red
  on the code before the fix).
- Commit 4, the tests it rewrote (named here, not in "Built so far" above, where its commit message pointed; review of
  commit 4): per mesh, `RealisticSensors.Segmentation.RescanKeepsInstanceStencil` (renamed in fix 2 below),
  `.UntagRetagRescanKeepsIdentity`, `.FrameTables.ReleaseInFlight`, `.FrameTables.SpawnInFlight`,
  `RealisticSensors.WorldSubsystem.Takeover.SameFolderRestartRebases`; on a private number,
  `RealisticSensors.Labels.Numbers.RelabelKeepsALiveNumber`, `.OverrideFallbackIsTheActorsClass`,
  `RealisticSensors.Labels.Readers.ThermalOverrideFollowsItsActor`, `RealisticSensors.Labels.Tables.
  GenerationMovesWhenANumberChangesHands`, `.ClassNumberIsItself`, `.ZeroIsUnlabelled`; at rest only,
  `RealisticSensors.Segmentation.PixelResolve.EveryStencilAndRemap`; on the lookup, `RealisticSensors.Segmentation.
  OnWorker.*`, `.CaptureTimeSettings.InstanceConfig`, `.InPlace.*` (the single-pass case gone),
  `RealisticSensors.Sink.RecordsFromSegFrame`, `.ImageRecordsCarryIntrinsics`; the one-draw arm removed,
  `RealisticSensors.Labels.Readers.ManualPolicySensorFollowsALateSpawn`, `.ManualPolicySensorFollowsARetag`,
  `RealisticSensors.Segmentation.RetagActiveToNewClass`, `.InvalidRetagIsUnlabeled`,
  `RealisticSensors.ActorOrder.SegIdsIgnoreSpawnOrder`. In the list of "Built so far" the tests named after
  "`Segmentation.LabelSlot.*` but the ones kept below" are the DELETED ones; of the tests kept under
  `Labels.Lifetime.`, `GivenBackAtShutdown`, `GivenBackAtEndPlay`, `StaleHolderDropped` and `SecondWorldIndependent`
  use no refused sensor.
- Fix 2 of the review of commit 4 (2026-11-18): tests `RealisticSensors.Labels.Numbers.
  PrivateNumberSkipsATaggedClassOutsideTheAsset`, `.PrivateNumberGivenBackGoesToAnotherOverride`; renamed:
  `RealisticSensors.Labels.Numbers.SecondTwoDrawSensorReadsTheFirstsIds` to `.SecondSensorReadsTheFirstsIds`,
  `RealisticSensors.BacklogPolicy.Drop.SegmentationDualPassWholeFrame` to `.SegmentationWholeFrame`,
  `RealisticSensors.Segmentation.RescanKeepsInstanceStencil` to `.RescanKeepsInstanceNumber`; the segmentation
  sensor's `ClaimLabelSlot` / `ReleaseLabelSlot` / `bHoldsLabelSlot` are `JoinWorldLabels` / `LeaveWorldLabels` /
  `bIsWorldLabelReader` (the "label slot" was ADR-0050's contended stencil).
- Commit 6 (2026-11-18): the swap and its materials deleted (decision 9's dated line). Tests deleted with it:
  `RealisticSensors.Segmentation.InstancePass.TranslucentSlotIsSeeThrough`, `.ShippedMaterialUsageFlags`; their file
  holds the two `RealisticSensors.Segmentation.CaptureState.*` tests and is renamed `SegmentationCaptureStateTests.cpp`.
- Commit 7 (2026-11-18): `InstanceMaterial` and `bAutoLabelOnInit` deleted (decision 11's dated line).
  `RealisticSensors.Api.AttachWithARemovedSegmentationSettingIsRefused` covers all three removed keys (run red on the
  code before the deletion for the two new ones: both applied); `RealisticSensors.Labels.Definition.
  ConfigStatesTheWorldsValues` loses its `bAutoLabelOnInit` half and asserts the key is no longer written.
- Commit 8 (2026-11-19): the tracked components go with the last instance reader (decision 14). Tests:
  `RealisticSensors.Labels.Numbers.TrackedComponentsGoWithTheLastInstanceReader` (it replaces
  `.TrackedComponentsLeftAtLastInstanceReader`, which pinned the old behaviour) and
  `.TrackedComponentsGoWhenTheRecordingEnds`, both run red on the code before it.
- Fix of the review of commit 8 (2026-11-19): an owed removal is a sweep that nothing cancels; a host's registration
  is kept; the world recorder's recording is the gate, not every owner's session (decision 14 as written above). Tests:
  `RealisticSensors.Labels.Numbers.TrackedComponentsAHostRegisteredAreKept`,
  `.StaleTrackedComponentIsSweptWhenTheRecordingEnds` (it reads a TrackedActors frame 0),
  `.ControllerSessionNeitherHoldsNorPaysTheTrackedSweep`, each run red on commit 8.
- Commit 9 (2026-11-19): the leftovers of stage 2. The keep line names a reader with its records open outside any
  running session in a Warning (decision 12's dated line); a recording that starts at frame 0 into folders holding
  older frames says one Warning (the same line); the world writes no custom primitive data (decision 14's dated line);
  the Showcase cube `CubeA3` loses its saved custom primitive data `[42.0, 14.0]` in an editor session (its material
  stays the engine's grid). Tests: `RealisticSensors.CaptureDriver.UsedFolder.OlderFramesWarnOnce` and
  `.ContinuedFolderSaysNothing` (new); `RealisticSensors.Labels.Numbers.SessionStartBesideAHandDrivenReaderKeepsNumbers`
  expects the Warning, `.SessionStartBesideALiveSessionKeepsNumbers` the in-session wording,
  `.TrackedComponentsGoWithTheLastInstanceReader` a mesh with no custom primitive data; the tests that read a mesh's
  number from its custom primitive data read the world's record instead, and their checks of slots 0 and 1 went.
  `RealisticSensors.Labels.Lifetime.NotStarted.AssignInstanceIDsWritesNothing` takes the world's numbering line as its
  positive control. The OlderFramesWarnOnce, HandDriven and TrackedComponents tests were run red on a build without
  the change.
- Fix of commit 9 (2026-11-19): the Warning of a kept numbering is only for a reader no running or starting session
  takes in (decision 12's dated line). Test: `RealisticSensors.Labels.Numbers.
  ReaderStartedBeforeItsOwnersSessionKeepsNumbersOnce`, run red on commit 10. Corrections of words: the segmentation
  header, the used-folder comment, `README_Segmentation.md` (a `fresh` start clears its folder; the kept-number cases;
  the dual-pass paragraph; "edited back" within one numbering), this ADR's process words and its "Not run" list.
- Commit 10 (2026-11-19): the records and READMEs (no behaviour change): ADR-0050 marked superseded; dated lines in
  ADR-0045 (its deleted test) and ADR-0051 (`bAutoLabelOnInit`); decision 9's line on show-only render mode; the
  frame-1 line under "What would make it wrong"; `README_Segmentation.md` and the schema's wording of the three removed
  settings; the section below.
- Item 4, piece 1 (2026-11-23, decision 15's material): `M_SemanticStencil` writes the depth token in green and blue
  and carries the scalar parameter `DepthTokenScale` (default 1/1024 at `0a85b87d`, 1/2048 since `3bfd8670`), the
  token tested as the label is, through the label's own nodes; red's part of the graph is unchanged, `MI_SemanticStencil` overrides nothing, and nothing
  reads green or blue yet. Both goldens CHECK PASS without a re-record; the label stage 71 of 71 checks in both modes.
- Item 4, piece 2 (2026-11-23): the join checks the two draws (decision 15): `FSegFrameSettings::bDrawsChecked`
  (set at capture: `StencilMaterialWritesDepthToken`, asked once per material object, and
  `StencilMaterialShaders`, asked per frame drawn twice), the compare in
  `MakeLookupImages`, `FSensorTimingInfo::InstanceMismatchPixels` and the frame key, the session account and its keys
  (`OnFrameDelivered`, `SessionStatsToJson`, reset in `OnSessionStatsReset`), and the two Warnings. Tests:
  `RealisticSensors.Segmentation.Lookup.DisagreeingTokensAreUnlabelledAndCounted`,
  `.DisagreeingClassOnlyPairIsUnlabelled`, `.MismatchCountOnlyOnACheckedFrame`, `.SessionStatsTotalTheMismatches`,
  `.MismatchWarnsOncePerSession`, `.MaterialWithoutTheTokenJoinsUnchecked` and `.MaterialReadingTheSceneJoinsUnchecked`
  (the debug view's case through the test sensor's seam: under `-nullrhi` no material is compiled); the test sensor's
  two pictures carry tokens that agree unless a test says otherwise, so the earlier lookup tests run with the check
  on. Run red on a build with the join's new branch disabled: the first three; the two session tests failed there
  too but were changed after that run; the two material tests were not run red. No rendered test of the token yet.
- Item 4, piece 2, the review's fixes (2026-11-23): the material asked is the one drawn (`AppliedStencilMaterial`,
  set where `ApplyStencilMaterial` applies it at the start); the tokens are compared by their bits, with no
  floating-point compare; one decode of a pixel's two bytes serves both walks; the "joined unchecked" Warning names
  the one reason (no material, no parameter above 0, no compiled shaders yet: `StencilMaterialShaders` asks for the
  shader map, or the debug view); the two older tests that make a real two-draw sensor expect that Warning under
  `-nullrhi` only. Tests: `RealisticSensors.Segmentation.Lookup.MaterialAskedIsTheOneDrawn` and
  `.CheckedFrameWithNoImageIsCounted` (new); `.DisagreeingTokensAreUnlabelledAndCounted` (one not-a-number pattern on
  both sides agrees); `.MaterialWithoutTheTokenJoinsUnchecked` (started with the material); the session test's first
  config must have its `session_stats`. Run red in this round: the new material test and the changed not-a-number
  test on the code before the fixes; on the fixed code with the join's checked branch disabled, the three
  "disagreeing" and count tests, the two session tests and the no-image test; with every frame drawn twice marked
  checked, the three material tests.

## What ran, and where

Written 2026-11-19 at the end of stage 2 (commit 10). Each line names what ran and on which build; "real GPU" means a
rendering launch, not `-nullrhi`.

- **The staircase** (the testbed's stage maps, each stage's own checks): 18 of 18 in direct and 18 of 18 in reattach
  mode on commit 7 (`812de6d7`) and again in the full lane on commit 8's fix (`7cbe3ce1`), with the segmentation
  checker green on 14 of 14 segmentation folders; the C++ suite on a real GPU in that lane, 1,259 of 1,259.
- **Both goldens.** `s12_radiometry` was re-recorded on commit 7 (only stage 2's JSON keys moved: the records' part and
  owner classes, `instance_method`, `instance_draws`, the gone `auto_label_on_init` and the one-draw session's
  `instance` blocks; all 81 pictures byte-equal to the run before stage 2), and `six_sensors` on commit 8's fix (two
  `TrackedActors` files, decision 14). Both CHECK PASS on commit 9.
- **A recording across 255 numbers** (commit 7, real GPU, map `S07_AutoRealism`, two launches): labelled cubes spawned
  in bursts from 7 to 327 numbers; one draw up to the frame after number 256 was handed out, two after it; 124 of 124
  frames whole in both sensors, every loss counter 0, both checkers green, the two sensors equal on every frame. A
  second session after 161 destroys numbered again from 1 (166 numbers, one draw), and its `TrackedActors` frame 0
  agrees with its map.
- **The plugin's Showcase map** (commit 7 against commit 2's fix, real GPU): both sensors' class pictures, thermal,
  depth and `TrackedActors` equal across the builds; the instance pictures equal but frame 0, which only the new build
  writes; no id outside the map in any launch. Colour differs in every frame, as between two launches of one build.
- **A large outdoor scene** (1,089 labelled components, real GPU, commit 7 against stage 1's head): every class,
  thermal, depth and LiDAR file equal across 45 frames; no instance pixel outside the map on the first launch after
  the material change (frames 0 to 17); the speed rig from 12.0 to 23.5-23.9 frames a second (the material swap against the stencil draws; one scene;
  resolution and run count not recorded here; measured while the second draw was not yet a camera cut: the figures
  with it are decision 9's line of 2026-11-20). Frames 0 and 1 of
  the first recording after a launch can lose labels behind unlabelled wind-animated meshes in an editor binary (the
  engine fetches their depth-only shaders at the first capture and draws them as solid cards); later recordings in
  the same launch are clean, and the earlier material swap had the same frame 0, so the instance draws do not cause
  it (README_Segmentation.md, "The first recording after a launch").
- **Nanite on a real GPU**, two cases: five foliage components of one tree kind drawn twice (the large outdoor
  scene); and one Nanite landscape component across the switch from one draw to two (the recording across 255
  numbers: it kept id 1 through both sessions, with no pixel wrong).
- 2026-11-20: a consumer's trial found a defect that none of the runs above showed: in a world drawn twice, its trees'
  second draw disagreed with the first (decision 9's dated line of that day).

Not run: a packaged build; a Linux build at run time (only the full lane's clang compile); a Nanite mesh's stencil
landing before each of two renders in general (decision 3's watch item: the two cases above only); actors that
arrive with a streamed level or a World Partition cell during a recording; a BSP brush beside the stencil draws;
consumers' own content (a saved override of the deleted `MI_InstanceID` there was not searched for, nor a material
of theirs that reads custom primitive data slots 0 and 1, which the world no longer writes).
