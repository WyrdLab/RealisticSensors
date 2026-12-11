# 0051 — The world owns the labels: one writer, one table, one data asset and tag prefix per world

> **Status: Accepted 2026-11-17 — the owner's decisions in the testbed's label plan (stage 1: "one writer, one
> table; the numbers on meshes unchanged"), as the plan and its stage 1 design state them.** The wording below is
> the building session's; where a choice was the design's and not the owner's it says so. Being built on branch
> `work/labels`, one commit at a time; "Built so far" at the foot says how far. ADR-0050 stays in force for its
> kind rule (one segmentation kind per world, the refusal and its wording) until stage 2 deletes the one-draw kind;
> this ADR folds that claim into the world's list of label readers and changes nothing about it.

## In plain terms

Every sensor that needs labels (segmentation, LiDAR, thermal in its stencil mode) reads one small number on each
mesh, the custom stencil. Until now each segmentation sensor wrote that number itself, from its own data asset and
its own tag prefix, and the last writer won with no word: two sensors could overwrite each other, LiDAR and thermal
read whatever was left, and a sensor's start or shutdown changed what the others saw.

From now on the world writes the labels and nothing else does. The world's recorder (`USensorWorldSubsystem`)
holds one data asset and one tag prefix for the whole world; while any sensor that reads labels is alive it labels
every mesh from its `RS_Seg` tags, and when the last such sensor leaves it puts each mesh's own stencil and custom
depth switch back. Sensors only read.

## Context

- The stencil is one value per mesh (`UPrimitiveComponent::CustomDepthStencilValue`), shown in a picture only while
  the mesh's custom depth switch is on, and shared by every sensor of the world.
- The plan lists ten ways today's arrangement gave wrong labels (two segmentation kinds, two one-draw sensors
  numbering differently, LiDAR and thermal beside a one-draw sensor, a thermal sensor's private number read as a
  class, sensors with different data assets or prefixes) and the cost of the two-draw instance picture. Stage 1
  makes the world the one writer and keeps the numbers on meshes as they are; stage 2 changes how instances are
  drawn and deletes the one-draw kind.

## Decision

1. **One writer, one table** (owner, plan item 1). The world's recorder is the only thing that reads label tags and
   writes label state onto meshes (stencil, custom depth switch). It keeps one record per mesh it touched. Every
   sensor reads through it.
2. **One data asset and one tag prefix per world** (owner, plan item 2). `USensorWorldSubsystem::LabelPalette`
   (default the CARLA palette in the plugin's content) and `LabelTagPrefix` (default `RS_Seg=`), `Config` under
   `[/Script/RealisticSensors.SensorWorldSubsystem]` in `DefaultGame.ini`, so a project or a launch
   (`-ini:Game:[...]`) sets them; at runtime `SetLabelDefinition`, refused while a sensor that reads labels is
   alive. No RPC (the design's choice, accepted: one can be added later without changing anything). A sensor's own
   asset or prefix setting (segmentation's `Config.PaletteAsset` and `Config.AutoLabelTagPrefix`, thermal's
   `Config.PaletteAsset`, LiDAR's `LabelConfig.PaletteAsset`) no longer chooses: empty means the world's, a value
   equal to the world's is accepted silently, and another value is refused at the sensor's start with one Error
   that says where to set it (the design's choice, accepted). Thermal's own override tag prefix (`RS_Thermal=`)
   stays per sensor.
   2026-11-20 (owner's yes): a `LabelPalette` that is NOT empty and does not load (a typing error, or an asset left
   out of a package's cook) used to log the same Error once per mesh (1,879 times in one packaged run), and the
   sensors started anyway: the recording held class pictures of 0, an instance map with no instances and no palette,
   and looked finished. Now the world says it in ONE Error per world (`GetLabelPalette`, which still tries the load
   at each ask), and every sensor that reads the class list is refused at its start, by the route an asset of the
   sensor's own takes (`JudgeLabelDefinition`: one Error per sensor, not initialized; `attach_sensor` replies
   `is_initialized` false, `start_recording` lists it in `not_initialized_sensors`): segmentation, LiDAR with semantic
   labels, thermal in stencil mode, and thermal in material mode, which reads each class's thermal values and the
   class names in tags from the list. A sensor that reads no list (a LiDAR with labels off, RGB, depth) starts. An
   EMPTY path stays legal: no list, a number in a tag still labels, nothing refused. A list that loads later (the
   path set again, or `SetLabelDefinition`, which takes a loaded asset and so cannot be given a path that does not
   load) lets a sensor started after it start. Tests: `RealisticSensors.Labels.Definition.ListThatDoesNotLoadRefusesItsReaders`,
   `.EmptyListRefusesNothing`, `.ListThatLoadsLaterLetsANewSensorStart`.
   2026-11-20, corrections from the review of that line: the Error is one per world AND path (another path that does
   not load is said too), and a path that failed is asked again at a later start
   (`.ListThatFailedIsAskedAgainAtALaterStart`). A LiDAR started with labels off and switched on while the list does
   not load is refused the JOIN, not its start: it stays started, its points carry class 0, and its Warning now names
   the world's list and the cure that works (a list that loads, then a new recording session or a `configure_sensor`
   write of a `LabelConfig` key); `configure_sensor` still replies success (the `FIXME:` at `FollowLabelSwitch`).
   Test: `RealisticSensors.Labels.Readers.LidarSwitchedOnUnderAListThatDoesNotLoadSaysWhy`. The plugin's default
   list is in every package: the segmentation and thermal sensor classes load it at startup, and a package built with
   no always-cook entry for its folder held it and labelled with it; the plugin's other lists are cooked only if the
   host cooks them.
3. **Labels come only from tags** (owner, plan item 3). A stencil typed onto a mesh by hand with no label tag is not
   a label. Because the pictures read whatever stencil a mesh shows, the world switches such a mesh's custom depth
   off while a label reader is alive, puts it back when the last one leaves, and says so in one Warning per world
   walk with the count. A host effect that uses that stencil is off while sensors record. A mesh with a thermal
   override tag and no label tag is unlabelled for segmentation and LiDAR.
4. **What a mesh carries at rest** (owner, plan item 4). Its class number from the world's data asset, as before:
   its actor's class when the actor is tagged, else the class of its own tag. The exceptions are the numbers that
   are not classes and that the table explains to every reader: a one-draw segmentation sensor's per-object number
   (until stage 2) and thermal's private number for a mesh with a per-actor override.
5. **Who reads labels, and the lifetime** (owner, plan items 1 and 10; thermal's material mode was decided while
   stage 1 was built). A reader is a started sensor that needs labels: every segmentation sensor, a LiDAR with semantic
   labels on, a thermal sensor in stencil mode. Thermal in material mode is NOT a reader: it takes a mesh's class
   through the world (the record while one exists, else the world's own tag resolution, which writes nothing), so
   a world with only material-mode thermal does not switch custom depth on anywhere. The first reader to start makes
   the world label every mesh from its tags; a later LiDAR or thermal reader adds no walk, and a later segmentation
   sensor's start labels the world from its tags again (decided 2026-11-17: a host that edits tags without telling
   RS relies on a segmentation sensor's start picking them up, as it always did; the walk changes no number that is
   still valid). A late spawn or a tag edit
   (`NotifyActorMutated`) relabels that actor before the sensors rescan it.
6. **The restore** (owner, plan item 11). When the last reader leaves, every mesh the world touched gets its
   original stencil and custom depth switch back. A mesh whose tag is removed mid-session gets its original back at
   that moment (before, it got 0).
7. **The kind claim folds in.** The world's list of readers holds each segmentation reader's kind (ADR-0050); the
   refusal of a start that would mix the kinds, and its wording, are unchanged.

## Not covered at stage 1

- Instance ids that a sensor that has gone left in the tracked-component table stay there (one golden pins them);
  they go at stage 2, with that golden re-recorded on the owner's go.
  2026-11-19: paid at stage 2 by ADR-0052 decision 14 (never in the middle of a world recording).

## What would make it wrong

- A content path that writes a mesh's stencil or custom depth switch outside the world (a host's own code) is not
  seen; the world reads a mesh's originals the first time it touches the mesh and restores those.
- A sensor destroyed without its teardown leaves the world labelling until the world next looks at its readers.

## Built so far

- Commit 1 (2026-11-17): the world's `LabelPalette` and `LabelTagPrefix`, `GetLabelPalette`, `GetLabelTagPrefix`,
  `SetLabelDefinition`, and `ResolveLabelPalette` / `ResolveLabelTagPrefix` for a sensor in a world with no
  recorder (`Private/Control/SensorWorldLabels.cpp`, `Public/Control/RsWorldLabels.h`). Nothing reads them yet.
  Test: `RealisticSensors.Labels.Definition.DefaultIsCarlaAndRsSeg`.
- Commit 2 (2026-11-17): the world labels from tags while a reader is alive, and restores
  (`USensorWorldSubsystem::AddLabelReader` / `RemoveLabelReader`, the per-mesh records `FRsMeshLabel`, `RelabelWorld`,
  `RelabelActor`, `ForgetActorLabels`, the restore). ADR-0050's claim is the reader list now (`ClaimSegLabelSlot`,
  `ReleaseSegLabelSlot` and `HasSegLabelSlotHolder` are gone; the refusal and its wording are unchanged). Segmentation
  (every kind), LiDAR with semantic labels and thermal in stencil mode join at the start of their `InitializeSensor`
  and leave at the end of their `TeardownSensor`, whichever route reaches it (a Manual caller's `ShutdownSensor`, a
  controller-driven sensor's `EndPlay`, a World sensor's). Thermal in material mode is no reader and takes a mesh's
  class through the world (`FindMeshLabel`, else `ResolveTagClass`). Every sensor reads the world's asset and prefix;
  the constructors no longer load the CARLA asset into a sensor's own setting, and segmentation's `AutoLabelTagPrefix`
  defaults to empty. Segmentation's `bAutoLabelOnInit` is ignored (one Warning when false) and `sensor_config.json`
  keeps its keys with the world's values (`auto_label_on_init` true). A sensor not started labels nothing, holder or
  not.
  2026-11-19: segmentation's `bAutoLabelOnInit` was deleted at stage 2 (ADR-0052 decision 11, its commit 7): a call
  that passes it is refused, and `auto_label_on_init` is no longer written. Thermal's own `bAutoLabelOnInit` (its
  `RS_Thermal=` scan) is a different setting and stays.
  - **How the two writers coexist until commits 3 to 5.** The world writes every class label and every restore; the
    sensors still write their numbers: a two-draw sensor its instance ids into custom primitive data, a one-draw
    sensor its per-object stencil over the world's class, thermal its private stencil (each a `TODO(labels):` at the
    site). Segmentation's registration and thermal's material mode read a mesh's class from the world's record
    (`ClassOfMesh`), never from the stencil; what the pictures and points carry is still read from the stencil until
    the reads move to the world's tables (the stage's commits 6 to 8): segmentation's class picture (the stencil
    through its own tables and the remap registry), stencil-mode thermal (its LUT, indexed by the raw stencil) and
    LiDAR (the raw stencil of the mesh a ray hits). The world
    relabels an actor before the sensors rescan it (`DispatchActorRescan`); a one-draw sensor then stamps its number
    back, as before. A sensor's own request (`RequestRelabelActor` / `RequestRelabelWorld`, from a direct
    `RescanActor`, `Rescan` or `AutoLabelActorsFromTags`) is honoured only for a started reader, and is spent for the
    actor or world the world has just labelled itself. Thermal puts a mesh it gave a private number back to what the
    world says the mesh carries (`PutBackMeshLabel`), not to the value it recorded, which an untag makes stale; the
    hand-stencilled rule skips a stencil thermal declared as its own (the remap registry).
    *(Added in the second review round, 2026-11-17: `PutBackMeshLabel` went with commit 5, where the world's
    `ReleasePrivateStencils` took its place, and the remap registry named here went with commit 6. This entry is left as
    it was written.)*
  - **Mesh components only**, as segmentation always labelled: a shape component (a collision box) is never labelled,
    though LiDAR reads the stencil of whatever primitive a ray hits.
  - **The name audit** (`FRsNameRegistry`) reads the world's prefix; its "a mesh shows a stencil" route is left as an
    over-approximation (a `TODO(labels):`), since no sensor registers such a mesh without a tag now.
  - Tests: `RealisticSensors.Labels.Definition.*` (6), `.Lifetime.*` (10, `GroupSensorLeavesItsReader` and
    `ManualSensorLeavesItsReader` among them), `.HandStencilled.*` (4). Replaced: `Segmentation.PrestenciledFirstMeshNoReclassify`,
    `.PrestenciledRetagReclassifies`, `.LabelSlot.NotStarted.LabelsWhileNoSensorHolds`.
- Commit 3 (2026-11-17): the world numbers two-draw instances (`USensorWorldSubsystem::NumberInstances`,
  `InstanceIDOfMesh`, `RebaseInstanceNumbers`; `FRsActorLabel` per numbered actor). It writes each labelled mesh's
  number into custom primitive data slot 0 and its class into slot 1 (2026-11-19: no longer, since the stage 2
  leftovers, ADR-0052 decision 14's dated line), and registers the mesh as a tracked component under that number; the segmentation sensor builds its records from those numbers and writes nothing on a mesh. The
  numbering for one sensor is the one it made itself: the first two-draw sensor makes the world number in actor name
  order from 1, mesh order within an actor; a relabelled actor keeps its numbers while every labelled mesh still has a
  number of its component name and class, and is numbered again otherwise (each mesh takes the number its name and
  class had before, else the next); a session start forgets the numbers of untagged actors and of components that are
  gone, as the sensor's records do. A second two-draw sensor reads the numbers that exist, so two sensors agree.
  - **A rescan.** rescan_world numbers the world again from 1, once, before every sensor rescans and reads the new
    numbers. A sensor's own Rescan (rescan_sensor, its Blueprint AssignInstanceIDs) restarts the numbering from 1 only
    while no other sensor reads it; beside another it keeps them, so the two go on agreeing (the building session's
    choice; the design names the restart only for a world rescan).
  - **The last instance reader leaving** leaves the numbers in the data slot and the tracked components registered,
    as a sensor's shutdown always did (`DEBT:` at `StopNumbering`; the golden `six_sensors` pins them). A destroyed
    actor's tracked components go with it, whoever numbered it.
  - Tests: `RealisticSensors.Labels.Numbers.SecondTwoDrawSensorReadsTheFirstsIds`,
    `.TrackedComponentsLeftAtLastInstanceReader`; the identity tests (`Segmentation.RescanKeepsInstanceStencil`,
    `.RetagActiveToNewClass`, `.UntagRetagRescanKeepsIdentity`, `.InvalidRetagIsUnlabeled`,
    `ActorOrder.SegIdsIgnoreSpawnOrder`) pass unchanged.
- Commit 4 (2026-11-17): the world numbers one-draw actors (`NumberInstances` in the first instance reader's kind,
  `ObjectNumberOf`, `ReservedObjectStencilsOf`). It gives each actor with a labelled mesh one per-actor number (1..254,
  skipping 0 and the data asset's classes, never handed out twice in one numbering; 254 at most, with today's Errors when
  the pool runs dry) and one instance number, writes the number into the stencil of its labelled meshes and the
  instance and its class (the first labelled mesh's) into custom primitive data, as the one-draw sensor did; an actor
  keeps its number while every tagged mesh has the class it had then, and gets a fresh one otherwise. The sensor
  builds its records and tables from those numbers; its own allocator, reserved set and `RestoreInstanceStencil` are
  deleted (the `FIXME:` about two one-draw sensors numbering differently goes with them).
  - **What rests in a stencil**, written by the world alone (`WriteRestingLabel`): the actor's per-actor number while a
    one-draw sensor numbers it, else the mesh's class, else its own values. The world's own relabel (a tag edit, a late
    spawn, a world rescan) writes that, so a live per-actor number survives a relabel whichever sensors are told of it.
  - **The last one-draw sensor leaving** puts every per-actor number back to the mesh's class at once, whatever other
    reader stays (a class-only or two-draw sensor started next must not read one as a class).
  - Tests: `RealisticSensors.Labels.Numbers.SecondOneDrawSensorReadsTheFirstsNumbers`,
    `.OneDrawLeavingPutsClassesBackWhileAReaderStays`, `.RelabelKeepsALiveNumber`.
- Commit 5 (2026-11-17): the world hands out thermal's private numbers (`AcquirePrivateStencil`,
  `ReleasePrivateStencils`; the record's `PrivateStencil` and its holders). After it every write of label state to a
  mesh (stencil, custom depth switch, custom primitive data) is the world's.
  - **Every mesh with a per-actor thermal override takes a private number** (the main session's ruling R6), labelled or
    not, where thermal before reused a class number that no other mesh shared: thermal's `sensor_config.json` lists one
    more `stencil_allocations` entry in that case (`original_stencil_id` is the mesh's class, 0 for an unlabelled
    mesh). The world hands them out from 255 down, skipping 0, the data asset's classes and every number at rest or
    handed out, in thermal's request order; a mesh that has one keeps it, and a second thermal sensor holds the same
    number. It rests in the stencil unless a one-draw per-actor number rests there (thermal then writes its override
    on that number's slot too, as when it reused the number); it is declared in the remap registry as the mesh's class
    (segmentation reads that registry until its frame tables are a copy of the world's).
  - **What rests**, in order: the per-actor number, the private number, the class, the mesh's own values. A
    segmentation start or a world relabel no longer writes a class over a private number.
  - **The record is made before the first write**, so a mesh with only a thermal override that is labelled later gets
    its true originals back when every reader has left.
  - A thermal sensor is handed numbers only while started (a label reader); thermal's own allocator, its two world
    walks per rescanned actor (and their `DEBT:`) and its put-back are deleted.
  - Tests: `RealisticSensors.Labels.Numbers.PrivateNumberSurvivesASegmentationStart`, `.RelabelKeepsALiveNumber` (its
    thermal half), `RealisticSensors.Labels.Lifetime.ThermalOnlyMeshTaggedLaterRestoresItsTrueOriginal`.
    `ActorNames.ThermalStencilAllocationIsTheExportName` now starts its sensor (its assertions unchanged).
- Fixes after the review of commits 1 and 2 (2026-11-17), each its own commit:
  - An actor whose component tags all resolve to no class (no actor tag) is unlabelled: each mesh gets its own values
    back and a segmentation record closes, as before the world labelled. An invalid component tag keeps its mesh's
    label only while another component tag of the actor labels (the `FIXME:` at `ResolveMeshTagClass`). Test:
    `RealisticSensors.Labels.Lifetime.WhollyInvalidComponentRetagUnlabels`.
  - A class name the data asset lists twice resolves to its last entry, as a segmentation sensor's scan of the world
    always read it. Test: `RealisticSensors.Labels.Definition.DuplicateClassNameLastEntryWins`.
    *(Corrected in the second review round: at `0e41ae0a` only the world scan took the LAST entry; the per-actor route
    (a late spawn, `rescan_actor`) took the FIRST. Since this fix every route takes the last, so a late spawn or a
    rescanned actor tagged with a duplicated name changes class against `0e41ae0a`.)*
  - A destroyed actor's records are dropped through its own meshes, not a walk of every record. Test:
    `RealisticSensors.Labels.Lifetime.DestroyedActorIsForgotten`.
  - Thermal in material mode keeps each mesh's class (read through the world once, then one hash lookup per mesh and
    capture) and each class's pooled slot. They go for an actor at its rescan or removal, all at a rescan, and all
    when the world's `GetLabelGeneration` moves (checked once per capture): it counts every change of a class in the
    records, the first reader's start, the last reader's leave and `SetLabelDefinition`. Test:
    `RealisticSensors.Labels.Readers.ThermalMaterialClassFollowsATagEdit`.
- Fixes after the second review (2026-11-17), each its own commit:
  - An actor's given two-draw numbers are a map keyed by component name and class, looked up in one pass (they were
    compared with every mesh by a name string per compare). No behaviour change.
  - With the one-draw pool dry, the world's relabel (a segmentation start, a world walk) still judges every actor that
    holds a per-actor number, so one whose class changed gives it up and rests on its class; it stopped at the first
    actor, leaving every later actor's stale number read with its old class. Test:
    `RealisticSensors.Labels.Numbers.DryOneDrawPoolStillRelabelsNumberedActors`.
  - The actor id a segmentation sensor exports (`instance_map.json` `actor_id`) is the world's (`ActorIDOf`, on the
    actor's record), and the `RS_Track` tag a sensor's `bAutoTrackInstances` asks for is added by the world
    (`MarkActorTracked`), as section 2 of the stage's design says; each sensor's own `NextActorID` is gone. The id is
    handed out at the first registration that asks, from 1, so one sensor's ids are the ones it numbered by itself
    (name order from its start, a later actor next; checked against `0e41ae0a`), and a second sensor started later
    reads the same. It goes back to 1 wherever the instance numbers do, and an actor's id goes when it is destroyed or
    at a session start while it carries no number, as a sensor dropped it. Test:
    `RealisticSensors.Labels.Numbers.TwoSensorsExportTheSameActorIds`.
  - The label generation moves on a tag edit RS is told of (`NotifyActorMutated`, a late spawn) also while no label
    reader lives: nothing is labelled then, but thermal in material mode, which reads tags through the world without
    being a reader, drops its kept classes when it moves, told of the edit or not (its RescanPolicy Manual). Before, a
    Manual-policy material thermal with no reader alive kept the old class until a rescan. Test:
    `RealisticSensors.Labels.Readers.ThermalMaterialClassFollowsATagEdit` (its second half now reads the class at the
    generation of the moment before each edit, so only the edit can move it).
  - `SetLabelDefinition` is refused while a started thermal sensor in material mode lives (`AddLabelDefinitionUser`
    at its start, `RemoveLabelDefinitionUser` at its teardown): it is no reader, and its class materials stay built from
    the asset it started with. Test: `RealisticSensors.Labels.Definition.ChangeRefusedWhileAMaterialThermalLives`.
- Commit 6 (2026-11-17): segmentation's frame tables are a copy of the world's (`USensorWorldSubsystem::GetLabelTables`,
  `FRsLabelTables`). The world builds them from its records the first time they are asked for after its label
  generation moved, never per frame: a value it did not hand out reads as itself, a one-draw per-actor number as its
  actor's class (and names its instance), thermal's private number as its mesh's class as the record says it now (0 for
  a mesh no tag labels). `BuildFrameTables` copies them at each capture, so a frame decodes with what each value stood
  for when it was drawn. The remap registry (`RegisterStencilRemap`, `ClearStencilRemap`, `ResolveStencilRemap`),
  segmentation's `ResolveClassID` and its `UniqueStencilToClassID` / `UniqueStencilToInstanceID` are deleted.
  - **The generation moves when a number changes hands**, not only a class: a private number handed out or given
    back, a one-draw number handed out or retired, the numbering done again or ended, an actor with a record destroyed.
    Thermal's table at commit 8 is rebuilt on it.
  - **A class change under a private number** (review finding D-A: the number's class was declared once, at hand-out)
    reaches every reader on every route: `set_actor_tags`, a silent edit and `rescan_world`, a silent edit and a
    segmentation start, a thermal-only mesh labelled later. Thermal's `stencil_allocations[].original_stencil_id` is
    the mesh's class as the world's record says it when the file is written.
  - Tests: `RealisticSensors.Labels.Tables.PrivateNumberReadsItsClass`, `.ThermalOnlyMeshReadsUnlabelled`,
    `.ClassNumberIsItself`, `.ZeroIsUnlabelled`, `.ReleasedNumberIsItselfAgain` (they replace the five
    `StencilRemap.*`), `.GenerationMovesWhenANumberChangesHands`,
    `RealisticSensors.Labels.Numbers.PrivateNumberFollowsAClassChange`. The kept `Segmentation.PixelResolve.*`,
    `.FrameTables.*`, `.OnWorker.*` and the identity tests read the world's tables now (the pixel tests hold their own
    model as the world's tables, `FRsLabelTablesTestAccess`); their assertions are unchanged.
- Fixes after the second review, continued (after commit 6), each its own commit:
  - Stencil-mode thermal's start gives a value that is not a class (a one-draw per-actor number, another thermal's
    private number) the values of the class the world's tables say it stands for, never what a mesh's custom primitive
    data slot 1 says: a segmentation sensor that left keeps its old class there, and a class number read as a per-actor
    number copied one class's values over another's for the sensor's life (review finding D-B). Test:
    `RealisticSensors.Labels.Numbers.ThermalStartAfterOneDrawLeftKeepsEachClassItsValues`.
  - Thermal's override on a one-draw per-actor number's slot is held by actor and written, and taken back, with the
    number: when the override goes (the tag removed, the actor untagged, thermal's rescan), and when the number moves
    to another actor (checked once per capture against the label generation, and at thermal's rescan). Its fallback
    emissivity and absorptivity are the class the number stands for, as at `0e41ae0a`, never the last mesh's or an
    unfilled private slot's (review finding D-C). An actor of one labelled mesh is fixed by the same code. Tests:
    `RealisticSensors.Labels.Numbers.OverrideOnAOneDrawNumberIsTakenBack`, `.OverrideFallbackIsTheActorsClass`.
  - **A sensor's RescanPolicy no longer decides whether it follows a label change** (the main session's ruling, second
    review round: labels are the world's). The world labels and numbers on every dispatch, as built; every started
    label reader the dispatch did not reach (RescanPolicy Manual, or not in the world's sensor list) is then told
    (`TellLabelReaders`: a segmentation sensor's `RescanActor`; LiDAR and thermal read the world's), so its own records
    match what the meshes show. When a segmentation sensor's start relabels the world, every OTHER started segmentation
    reader is told of each actor whose class or number the walk changed, so no picture carries a number its
    `instance_map.json` lacks. `RescanPolicy::Manual` keeps its meaning for a sensor's own state that is not a label
    (thermal's overrides, materials, levels); `ERescanPolicy`'s comment says so (review finding D-D). Tests:
    `RealisticSensors.Labels.Readers.ManualPolicySensorFollowsALateSpawn`, `.ManualPolicySensorFollowsARetag`,
    `RealisticSensors.Labels.Numbers.StartRelabelReachesTheOtherSensorsMap`.
- Commit 7 (2026-11-17): a LiDAR point's class is its mesh's record (`ClassOfMesh` of the hit component), never the
  stencil the mesh shows: beside a one-draw sensor (its per-actor numbers) and on a mesh with thermal's private number,
  a point carries the mesh's class; a mesh with only a thermal override tag gives class 0. The lookup is made in the
  ray-order gather on the game thread, once per run of rays on one component; no frozen copy is needed, since the
  traces and the read are one blocking call and labels change only on the game thread. Its cost, measured on a scene
  of 1,000 labelled cubes and 100,000 rays a frame: about 0.7 ms a frame against a frame of 130 to 190 ms, below the
  spread of the frame time between runs.
  - **Anything that is not a mesh** (a shape component, a landscape) gives class 0: the world labels mesh components
    only. Before, a point carried the stencil of whatever primitive the ray hit, so a non-mesh primitive whose custom
    depth a host switched on gave its stencil.
  - Tests: `RealisticSensors.Labels.Readers.LidarReadsClassOfAPrivateNumber`, `.LidarReadsClassBesideOneDraw`.
- Commit 8 (2026-11-17): thermal in stencil mode reads the frame's table. It keeps the data asset's values by CLASS and
  its overrides by ACTOR (an `RS_Thermal=` tag's values, the ones the tag leaves out unset), and builds from them and
  the world's tables a stencil table of 256 entries: for each value, the override of its owner when the sensor holds
  one (the world's tables now name the owner of every value that is not a class: `OwnerOfStencil`, a private number's
  mesh's actor, a one-draw per-actor number's actor), with the emissivity and absorptivity the tag leaves out taken
  from the class the value stands for; else the values of that class. The table is built again only when the world's
  label generation moved or the sensor's overrides changed (its apply, release, rescan), in a block of its own that is
  never written after; each capture's view keeps a pointer to the block in force, and the export reads THAT block, so
  a label or override changed between a capture and its export reaches only later frames. No per-frame build and no
  world walk. Thermal's own start-time copy (`PropagateUniqueStencilThermalProperties`) and the override-on-a-number
  bookkeeping of the second review round (`SyncOneDrawOverrides`) are deleted.
  - **Whichever started first**: a one-draw per-actor number reads its actor's class values whether thermal started
    before the one-draw sensor or after it (before, thermal started first read the data asset's default values for the
    number; plan defect 4).
  - **An override follows its actor**: it reads on every value the actor owns, and a number the actor gives up reads its
    next owner's values. Review finding R1 of the second round (an override left on a number the world retired when
    `set_actor_tags` took the label off before thermal's release, then handed to another actor by a renumbering) has
    no state left to go stale.
  - **A rescan reads every override again** from the tags as they are: an actor whose tag went without RS being told
    loses its override at thermal's rescan (before, a rescan took it off a one-draw per-actor number but left it on the
    actor's private numbers until a rescan of that actor).
  - Material mode already took a mesh's class through the world (commit 2 and the fixes after it); nothing of it reads a
    stencil.
  - Tests: `RealisticSensors.Labels.Readers.ThermalReadsClassOfAPerActorNumberWhicheverStartedFirst`,
    `.ThermalOverrideFollowsItsActor`, `.ThermalMaterialReadsComponentTagClass`,
    `.ThermalFrameExportsWithTheTableOfItsCapture`; `RealisticSensors.Labels.Numbers.OverrideOnAOneDrawNumberIsTakenBack`
    now takes the label off by `set_actor_tags`' route before the renumbering, and the second half of
    `.ThermalStartAfterOneDrawLeftKeepsEachClassItsValues` runs without the first half's actor.
- Commit 9 (2026-11-17), the stage's clean-up, in small commits:
  - **The name audit reads only the world's prefix and tags** (`FRsNameRegistry`): an actor is in a segmentation
    sensor's instance map exactly when a tag of the world's label prefix labels it, asked of the actor alone. A
    sensor's own prefix, a stencil a mesh shows with no tag, and a stencil-mode thermal sensor's private number no
    longer bring an actor into the `exported` scope (the `TODO(labels):` at the stencil route is paid off). The rigs
    that gave a sensor a prefix of its own set the world's instead (an editor level's audit reads the recorder's class
    default); `ActorNames.Scopes` now finds a hand-stencilled untagged mesh out of scope,
    `ActorNames.ExportedScope.CustomSegmentationPrefixOfASensor` finds an actor of the world's own prefix in scope
    with no sensor (a play-time route), and `Names.Predict.EachWriter` no longer predicts a segmentation write for a
    hand-stencilled mesh or for a thermal-only mesh.
  - **A destroyed actor reaches every segmentation reader**: one the world's dispatch does not reach (RescanPolicy
    Manual, or not in the world's sensor list) is told as it is of a label change (`TellLabelReaders`), so its record
    of the actor closes as destroyed at once; before, it stayed open until its session's end marked it unresolved.
    Test: `RealisticSensors.Labels.Readers.ManualPolicySensorIsToldOfADestroyedActor`.
  - **Two owners, two session starts, one id**: a session start no longer makes the world forget an untagged actor's
    numbers while another instance reader (a sensor of another owner whose session runs on) still holds a record of
    it (`RebaseInstanceNumbers`, `USemanticSegmentationSensor::GetRecordedActors`): that sensor reopens it at a retag
    under the ids it holds, and the world now gives every sensor the same actor id and instance ids. With no other
    reader holding it, the actor is forgotten as before, so one sensor's numbers are unchanged. Test:
    `RealisticSensors.Labels.Numbers.TwoSessionStartsNameAnActorByOneId`.
  - **Tests that can fail**: the world's tables are pinned as BUILT from records (`FRsLabelTablesTestAccess` hands out
    per-actor and private numbers as the world's records), so a one-draw per-actor number is shown to win over a
    private number of the same value (the two pools can meet: the per-actor pool skips only the data asset's classes;
    the comment that said they never meet is corrected); `Segmentation.PixelResolve.EveryStencilAndRemap` gives the
    world records instead of tables, so its per-stencil check compares the real build with its model; and
    `Labels.Numbers.SecondOneDrawSensorReadsTheFirstsNumbers` checks each number against its actor's class by
    construction, not one sensor's copy against the other's. Test:
    `RealisticSensors.Labels.Tables.PerActorNumberOverPrivateNumberOverItself`.
  - **The READMEs** (`README_Segmentation.md` "Labels are the world's", and the thermal and LiDAR READMEs where they
    describe labels) say what a user now sets on the world, what a sensor's own setting means, the rule for a
    stencil typed by hand, and the restore.
  - **The stage's decisions, complete** (true of the code at this commit; the numbered decisions above stand, and
    these say what the build added to them):
    - Decision 5, a reader's policy: labels are the world's, so a sensor's `RescanPolicy` does not decide whether it
      follows a label change; every started reader the world's dispatch does not reach is told of a relabel and of a
      destroyed actor. `RescanPolicy::Manual` keeps its meaning for a sensor's own state that is not a label (the main
      session's ruling, second review round).
    - How each reader reads: segmentation copies the world's tables at each capture (the frame decodes with them);
      stencil-mode thermal keeps a pointer to an immutable stencil table built from the world's tables, its class
      values and its overrides by actor; LiDAR reads the hit mesh's record inside its blocking trace (commits 6 to 8).
      No reader walks the world per frame.
    - The main session's rulings on the stage's design (its section 11), where they stand: R1, the tracked-component
      instance ids a gone sensor left stay (above, "Not covered at stage 1"; a `DEBT:` at `StopNumbering`); R2,
      material-mode thermal is no reader (decision 5); R3, no RPC for the world's definition (decision 2); R4, a mesh
      with only a thermal override tag is unlabelled and gets no instance record (decision 3); R5, this ADR was opened
      with the first commit and ADR-0050 stays in force for the kind rule; R6, every mesh with a thermal override
      takes a private number (commit 5); R7, segmentation's `bAutoLabelOnInit` stays this stage, ignored, one Warning
      when false (a `DEBT:` at the sensor and at its `sensor_config.json` key); R8, a sensor's empty asset or prefix
      means the world's and an equal one is accepted (decision 2); R9, LiDAR's lookup in the gather, measured (commit
      7); R10, a Group and a Manual sensor's teardown each remove their reader (commit 2's tests).
    - Left for stage 2, each at its code: the one-draw kind and ADR-0050's refusal; `bAutoLabelOnInit` and the
      `auto_label_on_init` key; the tracked components a gone instance reader leaves; the instance picture's material
      swap.
- Stage 1 is built (2026-11-17, at this commit): every write of label state to a mesh is the world's, and every
  reader reads through it. Stage 2 completes this ADR.
- Fixes after the review of commits 7 to 9 (2026-11-18), each its own commit; the entries above stay as written, and
  these lines correct them:
  - **Thermal's rescan gives an untold override's private numbers back** (correcting commit 8's "A rescan reads every
    override again"): an actor that held a private number and no longer carries the `RS_Thermal=` tag gives its
    numbers back through the world at `rescan_world` or `rescan_sensor`, as a rescan of that actor already did. Before,
    the override went and the number stayed: an unlabelled mesh showed it and exported class 0's values where it must
    be NaN, and `stencil_allocations` still listed it. Test:
    `RealisticSensors.Labels.Numbers.ThermalRescanReleasesAnUntoldOverride`.
  - **A left-out emissivity** (correcting commit 8's "taken from the class the value stands for"): that holds for a
    value of a class; for an unlabelled mesh's private number (class 0) the emissivity and absorptivity the tag leaves
    out are the data asset's entry AT THAT NUMBER, as before the world held the labels.
  - **The table is rebuilt by the generation alone**: `ThermalReadsClassOfAPerActorNumberWhicheverStartedFirst` now
    reads thermal's table before the one-draw sensor starts in its thermal-first half, so a table that missed the
    world's label generation fails it.
  - **A LiDAR whose labels are switched on after its start** joins the world's readers at the change when the write
    goes through `configure_sensor` or an editor edit (`ULiDARSensor::FollowLabelSwitch`, the call its start makes),
    and leaves them when they are switched off (the last reader's leave restores the meshes). A plain write of the
    field (Blueprint, C++, a sequencer track) reaches no code of RS: the sensor stays no reader, its points carry class
    0, and its first capture says so in one Warning (a `FIXME:` at its start). Test:
    `RealisticSensors.Labels.Readers.LidarLabelsSwitchedOnLaterJoinsTheReaders`.
  - **The name audit's segmentation route** (correcting commit 9's "exactly when a tag of the world's label prefix
    labels it"): the audit asks only whether the actor carries a tag of the world's label prefix; a tag whose value is
    no class, or class 0, counts. It is a scope (what might be written), not the sensor's rule.
  - **The LiDAR cost** (commit 7's line): measured by a scratch automation test, not kept in the repository and not an
    RSPerf benchmark, in the editor under `-nullrhi`, six runs: 99,968 lookups took 0.70 to 0.71 ms a frame against
    0.08 ms for the stencil read it replaced (the worst case, no run of rays on one component). The whole-frame times
    of the same runs (before 132 to 193 ms, after 133 to 191 ms) do not settle it by themselves. No real GPU run.
  - **Citations**: where the entries above cite "the main session's ruling", a "review finding" or "the stage's
    design (its section 11)", they name decisions and findings of the build's own review rounds, kept outside this
    repository; each rule is stated where it is cited, and the code now cites this ADR alone.
  - Stage 2's work is marked at its code with `TODO(labels-stage2):` (the one-draw kind, at the world's numbering of
    an actor; the material swap, at the instance pass), beside the `DEBT:` markers named above.
- Fixes after the review of those fixes (2026-11-18), each its own commit; the lines above stay as written, and these
  correct them:
  - **A private number is held only while an override is held** (correcting "no longer carries the `RS_Thermal=`
    tag" above): a rescan releases, after it has read every override again, every actor that holds a private number
    of this sensor and got no override, so a tag edited without telling RS to a value the apply refuses (an empty
    one, `RS_Thermal=`) gives the numbers back too; an actor still overridden keeps its numbers and its place in
    `stencil_allocations`. A mesh another stencil-mode thermal sensor holds keeps its number for that sensor. Test:
    `RealisticSensors.Labels.Numbers.ThermalRescanReleasesAnUntoldOverride`, cases (c) and (d).
  - **What a LiDAR that is no label reader reads** (correcting "its points carry class 0" above): it reads the
    world's records like any LiDAR with labels on, so its points carry classes while another sensor that reads labels
    keeps the world labelled, and class 0 otherwise; it does not keep the world labelled itself. Its Warning says so.
    Two gaps stay, each a `FIXME:` at the LiDAR: a join that `configure_sensor` asks for and the world refuses still
    replies success; a plain write that switches labels off leaves the sensor a reader until its teardown.
  - **The LiDAR cost's runs** (correcting "the whole-frame times of the same runs" above): the whole-frame ranges are
    the medians of twelve runs, six before and six after; the lookup times are from the last six of them.
- A LiDAR follows its labels switch at every capture (2026-11-18), its own commit; the lines above stay as written,
  and this corrects them ("a plain write of the field ... reaches no code of RS" and "a plain write that switches
  labels off leaves the sensor a reader until its teardown"): every LiDAR capture first compares
  `LabelConfig.bEnableSemanticLabels` with the sensor's place among the world's label readers, on the game thread
  before its traces, and calls `FollowLabelSwitch` when they disagree, so a write by any route takes effect at the
  next capture: switched on, the sensor joins (the world labels before that capture reads a class); switched off, it
  leaves (the last reader's leave restores every mesh). A join the world refuses (a data asset of its own that is not
  the world's) is latched and not asked again until the switch goes off or `configure_sensor` or an editor edit names
  it: one Error from the world and one Warning from the sensor per refusal. The gap that stays is a refused join
  through `configure_sensor` still replying success (a `FIXME:` at the LiDAR). Test:
  `RealisticSensors.Labels.Readers.LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture`.
- Two standing benchmarks (2026-11-18), their own commit; the line on the LiDAR cost above stays as written: the
  costs of reading the world's labels are now RSPerf benchmarks, run by the testbed's full lane under `-nullrhi`, which
  print their numbers and judge only behaviour. `RSPerf.Labels.LidarClassLookup`: two LiDARs, labels on and off, cast
  the same rays at about 1,000 tagged boxes, interleaved, until each has 100,000 hits or more; it prints the traces'
  and class reads' ms per 100,000 hits each way and their difference. `RSPerf.Labels.ThermalTableRebuild`: a
  stencil-mode thermal sensor among about 1,000 tagged meshes and 20 overrides follows 200 moves of the label
  generation; it prints the us per table rebuild, and the ms per 640x512 frame of the export's per-pixel lookup of a
  synthetic picture. Each has a small twin in the fast lane for its assertions (`RealisticSensors.Labels.
  LidarClassLookup`, `RealisticSensors.Labels.ThermalTableRebuild`). No GPU benchmark of the export.
- A refused LiDAR join is asked again when its cause can have changed (2026-11-18), its own commit; the lines above
  stay as written, and this corrects them ("not asked again until the switch goes off or `configure_sensor` or an
  editor edit names it" and "one Error from the world and one Warning from the sensor per refusal"): a write that
  turns the switch off and on again between two captures is seen by no capture, so it never asked again. The latch
  now keeps the `PaletteAsset` it refused, and a capture asks again once the switch is seen off or
  `LabelConfig.PaletteAsset` is no longer that asset (cleared, or set to the world's); every new recording session
  clears the latch, so a refused sensor is asked once per session (one Error and one Warning per session at most,
  as the LiDAR's other once-per-session Warnings). `configure_sensor` asks again only when it wrote a `LabelConfig`
  key (it asked after a write of any key, which repeated the refusal's Error); an editor edit of `LabelConfig` and
  the sensor's init ask again as before. The Warning says what recovers. Test:
  `RealisticSensors.Labels.Readers.LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture`, cases (c) to (e).
