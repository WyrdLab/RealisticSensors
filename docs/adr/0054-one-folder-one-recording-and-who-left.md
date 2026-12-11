# 0054 — One folder, one recording; and every TrackedActors frame says who left

> **Status: Accepted 2026-11-30 — the owner's decisions in the testbed's item 6 design ("one folder, one recording;
> and who left in the actor files", three rounds of rulings on 2026-11-30, and the owner's "build" the same day).**
> The wording below is the building session's; where a choice was the building session's and not the owner's it says
> so. Built on branch `work/labels` in four pieces: the one start and the folder rule (`ec86e6d8` to `20d49d57`),
> "continuing" removed (`7ce4b6c9` to `5d11e607`), and `removed` (`1e16aa40` to `94620979`).
> 2026-11-30: decision 10 supersedes the sentence of ADR-0052 decision 14 that holds the numbering's sweep back
> "never in the middle of a world recording"; ADR-0052 keeps it as written, with a dated line that points here.
> 2026-12-01: evidence added below (the testbed's full lane in both modes; one packaged run).
> 2026-12-01: the KNOWN line under "What it does not do" (a destroyed PLACED actor ends "unresolved" in
> `instance_map.json`) no longer holds from the commit that adds this line: the world's actor-destroyed broadcast binds
> the destroy dispatch to every actor it destroys (`USensorWorldSubsystem::ArmActorDestroyDispatch`).

## In plain terms

A recording writes numbered files (`000000`, `000001`, ...) into its session folder. A second recording that started
in the same folder wrote over the numbers it reached and left the rest: the folder then held two recordings mixed,
and only a Warning said so. Now a recording never starts in a session folder that already holds frames unless the
start asks for a fresh start, which deletes the old recording first. A map's own recording (the placed blueprint)
asks for one, so it replaces its folder at every launch. "Continuing" a recording, a start that numbered its frames
from somewhere other than 0, is gone: a recording is one start to one stop.

The per-frame actor files (`TrackedActors/`) list only what changed, so a reader replays them and carries each record
forward. Nothing said that an actor or a part was gone, so a replay kept it at its last pose for ever. Now every frame
carries `removed`: who left in that frame, and why, empty when nobody did.

Words used here. A **session folder** is `<output root>/<session name>/`, the folder one recording of the world's
recorder (`USensorWorldSubsystem`) writes into; the plugin marks it with a `.rs_session` file. A **frame file** is a
file whose name before its extension is six or more digits. The **placed blueprint** is `BP_SensorWorldSubsystem`, the
blueprint a map places to record by itself (its default session name is `SensorSystem`). A **per-actor recorder** is a
`USensorController`; it has no session folder. A **part** is an actor's tracked component, written in its actor's
record under `components` with an `instance_id`.

## Context

The problem, in five lines (the testbed's item 6 design):

1. A recording that starts at frame 0 in a folder that already holds frames overwrites the files whose numbers it
   reaches and leaves the rest. The folder then holds two recordings mixed, and only a Warning says so.
2. A map's own recording folder was never cleared: on the testbed's machine it held 791,553 files (21 GB) from
   launches nothing ever cleared.
3. Two projects that use the plugin each hit this and each worked around it (delete first; never reuse a name).
4. TrackedActors cannot say that something is gone: a destroyed actor, or a component that lost its number, stays in a
   reader's state at its last pose for the rest of the recording.
5. A one-file container for a recording (planned after this record) needs both answered: what one recording is, and
   how a stream says "gone".

What existed before (read in the code at `ee9ad39b`):

- Over the RPC, `start_recording(fresh=true)` deleted the named session folder before recording. It deleted only a
  folder inside the output roots, with one plain name, that carried `.rs_session` and held no link.
- A folder that exists and the plugin did not make was refused on every route of the world's recorder.
- Without `fresh`, a start at frame 0 into a used folder recorded anyway and logged one Warning.
- The C++ and Blueprint `StartRecording` had no `fresh` at all, so a map's own recording could never clear its folder.
- An actor's end was written, at the end of a recording, into `instance_map.json` (`periods[].end_reason`), only when
  a segmentation sensor recorded. A part had nothing.
- ADR-0052 decision 14 held the numbering's sweep of its tracked parts back to a world recording's end, because
  TrackedActors could not say that a part is gone.

## Decision

Decisions 1 to 9 are the owner's (2026-11-30), in the words of the testbed's decided plan; under each, how it is built.
Decisions 10 to 14 are the building session's, not the owner's.

The rounds. Round 1, the owner's "1. yes 2. yes 3. yes": decisions 1, 5 and 7. Round 2, "4. yes 5. yes": decisions 2
and 3. Then, after two questions were explained again in plain words, one "yes", read by the building session as yes
to both and said back to the owner: decisions 4 and 6. Round 3, "8. yes 9. yes 10. yes 11. no. you can just do it 12.
yes": decisions 8 and 9; the reference recordings re-recorded without a stop to show the owner the difference first;
the work built in pieces with a brief and one independent review each. The plan's row 10 (an old folder on one machine
deleted from outside the engine) is about one machine and is not a plugin decision.

1. **A start into a folder that holds frames is refused unless `fresh` is asked for. The plugin never picks another
   folder** (the owner's). Why: mixing is the bug; a moved recording would be invisible to a project that uses the
   plugin, which looks only where it asked. What it costs: a script that reused a name without `fresh` now gets an
   error and must say what it wants.
   - **One start.** `USensorWorldSubsystem::StartRecordingSession` (`SensorWorldRecording.cpp`) is the one start that
     every route calls, and every folder decision of a start is made there. Its two doors: the Blueprint and C++
     `StartRecording(Mode, Timestep, SessionName, OutputPath, LandscapeGrass, BacklogPolicy, bFresh)`, a thin call that
     builds an `FRSStartRecordingRequest`; and the `start_recording` RPC handler (`RecordingHandlers.cpp`), which calls
     it once and maps its `FRSStartRecordingResult` to the reply: `ERSStartRefusal::SessionFolderInUse` to -32602
     `session_folder_in_use`, field `session_name`; `FreshClear` to `fresh_refused`, field `fresh` (-32603 for a folder
     held open, else -32602); `ExportDrainTimeout` to -32603 `export_drain_timeout`; any other refusal to -32602
     `start_refused`. The delete-first logic of `fresh` moved there from the RPC handler, with no change in what it
     deletes.
   - **The order of refusals** (`StartRecordingSession`'s doc in `SensorWorldSubsystem.h`). The RPC first applies its
     own rules: the params schema, a `session_name` that is one plain folder name on every start, `fresh` only with a
     `session_name`, an `output_path` inside the output roots, `force` to take over a running session, and a
     landscape-grass hold another holder refuses (`landscape_grass_refused`). Then the one start: (1) the timestep (a
     Warning), then, with `bFresh`, a session name that is not one plain folder; (2) the folder: a start that deletes
     nothing (`bFresh` false, or an empty session name) is refused for a folder that exists without the marker
     (`CanMarkSessionFolder`), then for a session folder that holds a frame file (`SessionFolderInUse`); a fresh start
     is refused for a folder it may not delete (no marker, or a link inside); (3) a landscape-grass hold another holder
     or a higher priority refuses; (4) a fresh start that will delete: the export queue must drain (5 s), then the
     folder is deleted, before a running session is stopped, unless that session writes into, under or over it; (5)
     the next session's landscape grass is begun while the running session still runs, and a write that does not land
     is refused; (6) a running session is stopped; (7) when it wrote into, under or over the folder: the queue must
     drain, then the folder is deleted.
   - **What a refused start touches.** Nothing is stopped, flushed, deleted or marked, with these exceptions, all of a
     fresh start. The two refusals of step 7, after the stop of a session that writes into the folder being cleared
     (the queue does not drain after that stop; the folder cannot be deleted after it): that session stays stopped and
     none starts. And a refusal at step 5 after a delete at step 4: the folder stays deleted and the running session
     runs on (`FRSStartRecordingResult::bClearedExisting` says so). On the two refusals of step 7 a deterministic
     landscape-grass request has by then begun its hold, and gives it back (a NOTE at the code).
   - **The refusal.** For a start that deletes nothing, `StartRecordingSession` asks
     `FSensorCaptureDriver::HoldsFrameFiles` once for the session folder; a frame file found is
     `ERSStartRefusal::SessionFolderInUse`, with one Error (adding "; the running session was not stopped" when one
     runs). The message, with a session name: "`<folder>` already holds recorded frames, and a start that does not ask
     for a fresh start does not record into it (one folder, one recording). Ask for a fresh start, which deletes those
     frames first (fresh=true over the RPC, bFresh in C++ and Blueprint); or use another session name; or give no
     session name and get a new folder named by the time". With no session name (a fresh start deletes nothing there,
     and the RPC refuses `fresh` without a name): "`<folder>`, the folder named by the time for this start (no session
     name was given), already holds recorded frames: the name is the time to the second, so a start in the same second
     (or with the clock set back) names the same folder, and one folder holds one recording. Start again a moment
     later, or give a session name". The running session's own folder is refused the same way once it holds a frame.
     The schema's version is `2026-11-30.2` (`USensorApiSubsystem::SchemaVersion`; both copies of the schema).
   - Tests: `RealisticSensors.Api.StartRecording.Recorder.*` (among them `.PlainStartRefusesAUsedFolder`,
     `.UsedFolderRefusedOnEveryDoor`, `.PlainRestartIntoTheRunningFolder`, `.TimeNamedFolderInUse`,
     `.FreshDeletesAUsedSessionFolder`, `.FreshIntoTheRunningFolder`, `.RefusalAfterTheStopClearsNothing`).

2. **A map's own recording (the placed blueprint) asks for `fresh`: it replaces its folder at every start** (the
   owner's). Why: the path stays the same, so no consumer changes anything, and the testbed's stages and reference
   recordings keep working. What it costs: opening a map deletes the last auto-recording in `SensorSystem`, with
   anything a tool wrote inside it.
   - The call of `StartRecording` in `Content/Blueprints/BP_SensorWorldSubsystem.uasset` has its `bFresh` pin's
     default set to true in the asset (no link to the pin). The test
     `RealisticSensors.Api.StartRecording.PlacedBlueprintAsksForFresh` reads the saved asset back: it loads with no
     compile error, calls `USensorWorldSubsystem::StartRecording` exactly once with its exec input linked, and the
     `bFresh` pin's default is true with nothing linked to it.

3. **"Continuing" a recording (a start frame other than 0) is removed** (the owner's). Why: nothing on the testbed's
   machine uses it; a container file cannot be added to; a recording becomes one start to one stop. What it costs: a
   stop followed by more frames in the same folder is no longer possible. It reverses the line of an earlier idea that
   continuing "stays the explicit way to add to one".
   - Gone from every layer: the RPC's `start_frame_number`, the C++ and Blueprint `StartFrameNumber`,
     `FRSStartRecordingRequest`'s, `FSensorCaptureDriver::BeginSession`'s parameter (for the world's recorder and the
     per-actor recorder alike), and rs_client's `start_recording` and `recording()` parameter. Every session numbers its
     frames from 0. A request that still sends `start_frame_number`, any value, is refused as any undeclared key is:
     -32602 `unknown_param`, field `start_frame_number`, and no session starts. The schema's version for this was
     `2026-11-30.1`.
   - **A finding** (read in the code by the building sessions, not run): a driven recording's file numbers always came
     from the driver's own counter, which every start set to 0 (`FSensorCaptureDriver::Capture` hands its frame number
     to each sensor's capture), so the removed argument never moved file numbers past a first capture. What it did:
     kept the world's instance numbers, skipped the older-frames Warning, and (-1) skipped a queue reset (the flush of
     the frame worker and the reset of the readback queues and captured settings).
   - ADR-0053 decision 2c names a start that keeps the frame counter running (`StartFrameNumber` -1); no such start
     exists now. The case of that decision that remains is an initialized sensor joining a running recording
     (`RealisticSensors.CameraSensor.FirstFrameShaders.AgainForASensorThatJoinsARunningRecording`).

4. **The per-actor recorders are left as they are** (the owner's). Why: their folder is shared on purpose and
   unmarked, so nothing there can be deleted safely (ADR-0039, the owner's decision 4); the one known user writes no
   files. What it costs: the mixing can still happen there, with today's Warning (the capture driver's older-frames
   Warning, unchanged). Noted as an idea for later.

5. **"Who left" is a list of its own, `removed`, beside the actor list** (the owner's). Why: an entry without a pose
   in the actor list would crash four readers that were found; none minds a key it does not know. What it costs: none
   found.
   - The format, after `actors` and before `properties` in every frame:

     ```json
     { "frame": 448, "capture_start_ns": 0, "capture_end_ns": 0,
       "actors":  [ "...records that changed, as before..." ],
       "removed": { "actors":     [ {"name": "Vehicle_run03", "reason": "destroyed"} ],
                    "components": [ {"actor": "Forklift_2", "instance_id": 41, "reason": "untagged"} ] },
       "properties": { "...": "as before" } }
     ```

   - The rules:
     1. The key is in EVERY frame of a recording that can say "gone"; both lists are empty when nothing left. A
        recording whose frames do not carry the key is an OLD recording: it cannot say "gone", and it reads as before.
     2. An entry means: FROM THIS FRAME ON that actor, or that part, is not in the recording. Its last record is the
        one before this frame.
     3. An actor that leaves takes its parts with it: only the actor is listed.
     4. Something that comes back is written again IN FULL in its first frame back, as a first appearance is.
     5. Within one frame the removals come first, then that frame's records. So a part listed as removed under number
        41 and a record for number 41 in the same frame means: the old holder of 41 left, a new holder is here. (The
        plugin does this when it renumbers: the part is listed under its old number and written again under its new
        one in the same frame.)
     6. `reason` is a word for people and for checks; a reader treats every reason alike and does not depend on the
        list of reasons.
     7. A reader must ignore keys it does not know, as before.

6. **The list is in every frame, empty when nobody left** (the owner's). Why: a tool can tell "nobody left" from "this
   recording cannot say". What it costs: both reference recordings' actor files change: one planned re-record, no
   further stop ("you can just do it").

7. **The per-frame files are the truth; the instance map stays as it is; the testbed's full lane checks that they
   agree** (the owner's). Why: the frame files say it when it happens, for actors and parts, with any sensor set.
   What it costs: one more check in the lane. `instance_map.json` is unchanged by this record.

8. **What counts as "left"** (the owner's): an actor when destroyed; a part when destroyed, when its actor loses its
   label, when the world renumbers (gone under the old number, written again under the new one in the same frame), or
   when its registration is taken back. What returns is written in full. An actor takes its parts with it. Why: every
   way the plugin stops tracking something is covered. What it costs: none found.
   - **The writer** (`USensorWorldSubsystem::ExportActorMetadata`, `SensorWorldTrackedActors.cpp`) compares what is
     tracked now with what this recording's stream wrote: an actor under the name its records were written under
     (`FTrackedActor::WrittenName`), a part under that name and the `instance_id` its last record carried
     (`FTrackedActor::WrittenParts`). Only what the stream wrote can leave: something that leaves before any frame
     wrote it is not listed. Where a registration ends, the code notes why (`NotePartLeaving`); the notes are kept only
     while the world's recorder records with TrackedActors on, and cleared at every frame build, start and stop.
   - **The reasons**, as the comment above `ExportActorMetadata` has them:

     ```
     The one list of reasons (the code path that ends the tracking -> `reason`):
      actors (`removed.actors`; the actor's parts go with it, none of them is listed):
       its weak pointer is no longer valid at a frame's build (destroyed; see the NOTE below)  -> "destroyed"
       the name it is written under now differs, with case, from the one its records were written under (an RS_Name tag
         edited): the OLD name is listed and the actor is written in full under the new one in the same frame, its parts
         too (a first appearance under the new name)                                          -> "renamed"
      parts (`removed.components`, under the id the part's last record carried):
       its component is destroyed (it no longer resolves at the frame's build), whatever note it has -> "destroyed"
       its label went: NumberActorInstances finds no labelled mesh on the actor (UnregisterNumberedComponents, bLabelLost),
         or this mesh lost its own label while a sibling keeps one (UnregisterUnlabelledNumberedComponents), or a relabel
         of the actor leaves this mesh without one; LabelLostReason: no label tag key left    -> "untagged",
         a key left that resolves to no class                                                -> "unlabeled"
       its label changed: a relabel (RelabelActor, RelabelWorld; NumberActorInstances with Reclassified) gives the mesh
         another number, its label's key being another                                        -> "reclassified"
       the world renumbers (RenumberInstances: rescan_world, a lone sensor's own rescan, the first instance reader, a
         quiet session start) and the mesh's number changes                                   -> "renumbered"
       a host's id replaced by a world number (the written id is the part's HostInstanceID and it is numbered now) -> "renumbered"
       a host registering its part again under another id                                     -> "renumbered"
       a labelled part left without a number: the numbering stopped (StopNumbering's sweep, at once, inside a recording
         too), or the world is past its number limit (NumberActorInstances); its label stands -> "unnumbered"
       a host takes its registration back (UnregisterTrackedComponents)                       -> "unregistered"
       (a part no longer tracked, alive, with no note: no path does that today; it is written as "unregistered")
      A changed id is listed under the OLD id and the part is written again under the new one in the same frame, moved or
      not: so is a number going back to the host's id (GiveBackNumber on a part a host registered too), with the reason of
      what took the number ("untagged" / "unlabeled" / "unnumbered").
      The reason is the LAST cause noted for the part before the frame is built: a rescan_world that finds a label change
      numbers the world again after the relabel, so that part reads "renumbered"; and any later NumberActorInstances on the
      actor notes each of its labelled meshes again (a rescan, then a sibling's retag before the frame: "reclassified" for
      a part that was only renumbered).
     "destroyed", "untagged", "unlabeled" and "reclassified" are the instance map's words for the same events (an actor
     period's end_reason, SemanticSegmentationInstances.cpp); "renamed", "renumbered", "unnumbered" and "unregistered" are
     this file's, the map has none.
     ```

   - **The sort**, so that two runs give the same bytes: actors by name; parts by actor name, then `instance_id`, then
     reason; names by `FRsActorOrder::Less` (ignoring case, then with case), the rule the plugin orders actor names by.
   - **After the last frame.** What leaves after a recording's last frame is never written (no frame follows). A new
     recording starts with nothing pending and no memory of the last one.
   - Tests: `RealisticSensors.TrackedActors.Removed.*` (17), among them `.ReplayEndsAtTheTrackedSet`: one recording in
     which an actor is destroyed, a label removed, the world renumbered, a number given back to a host's id, a host
     registration taken back, the last instance reader leaving and a new one numbering again, and an actor renamed;
     after every frame a replay of the frames so far holds exactly what the world's recorder tracks.

9. **A folder is "used" only when it holds a frame file** (the owner's). Why: a folder with only the plugin's marker
   (a recording that went to ROS, or wrote nothing) is not a recording to protect. What it costs: none found.
   - `FSensorCaptureDriver::HoldsFrameFiles` (a public static since `9ff45108`, the one test of a used folder): a file,
     at any depth, whose name before its extension is six or more digits. `sensor_config.json`, the marker and the
     tables are no frame files, so a folder with only them is taken. A tool's file so named counts too (a
     `20261130.log`, or a tool's own numbered frames inside the folder), and makes a start without `fresh` refuse the
     folder. Test: `RealisticSensors.CaptureDriver.UsedFolder.WhatIsAFrameFile`.

10. **The numbering's sweep is made at once, inside a recording too** (the building session's, in the review fixes of
    `removed`; read by it as inside the owner's decision 8 on what counts as left; told to the owner on 2026-11-30; not
    yet answered by the owner). 2026-11-30, later: told to the owner again with the ask for `5.8`, as a choice that
    stays unless he says otherwise; he gave the go for `5.8` and did not object; he has not said yes to it in words. When the last instance reader leaves, `USensorWorldSubsystem::StopNumbering`
    (`SensorWorldLabels.cpp`) gives back the numbering's tracked parts at once (`SweepNumberedComponents`; a host's
    part goes back to the host's id), whether or not the world's recorder is recording. The next TrackedActors frame
    lists each written part as "unnumbered", and writes a host's part again under its id. This SUPERSEDES the sentence
    of ADR-0052 decision 14 "never in the middle of a world recording", whose one stated reason was that TrackedActors
    could not say a part is gone. Kept, it let parts be written under numbers no mesh wore, and two parts hold one id
    when a numbering began again in the same recording. The sweep owed to the recording's end is gone. Tests:
    `RealisticSensors.Labels.Numbers.TrackedComponentsGoAtOnceInsideARecording`,
    `.NumberingStoppedInsideARecordingSweepsAtOnce`, `.LastReaderLeavingSweepsAtOnceWhateverSessionRuns`,
    `RealisticSensors.TrackedActors.Removed.NumberingStoppedInsideARecordingIsListed`.

11. **`bFresh` is false by default in C++; the placed blueprint's is true in the asset** (the building session's). A
    used folder is replaced only when the caller asks; the map's own recording asks (decision 2).

12. **A renamed actor leaves under its old name; a part that loses its own label leaves; the reason is the last cause
    noted before the frame** (the building session's). An actor whose `RS_Name` is edited is listed under its old name
    ("renamed") and written in full under the new one in the same frame, its parts too. A mesh of an actor labelled by
    component tags that loses its own label while a sibling keeps one gives its number back and is listed ("untagged"
    or "unlabeled"). Tests: `RealisticSensors.TrackedActors.Removed.RenamedActorLeavesUnderItsOldName`,
    `.PartThatLosesItsOwnLabelIsListed`, `.RelabelReasonsAreReclassifiedOrUnnumbered`.

13. **A rescan no longer writes again a part whose number did not change** (the building session's). Before, a rescan
    wrote every numbered part again. A part registered again under the id it was written with is neither listed nor
    written; under another id it is listed and written again. Test:
    `RealisticSensors.TrackedActors.Removed.RenumberedPartIsListedAndWrittenAgain`.

14. **The fresh refusal on the Blueprint route logs one Error** (the building session's). The one start logs most
    refusals itself; the fresh refusals the RPC only replies (a folder it may not delete, other than an empty one
    without the marker; the export queue not draining) are logged by the Blueprint and C++ door `StartRecording`, once
    (`FRSStartRecordingResult::bRefusalLogged`). The RPC's own lines are unchanged. Test:
    `RealisticSensors.Api.StartRecording.Recorder.BlueprintDoorLogsAFreshRefusal`.

## What a user meets

- **A map's own recording now meets the delete's fences at every launch**, where a plain start used to record. A file
  of the last recording held open by another program (about 1 s of retries, a partial delete, then refused), a session
  name that is not one plain folder name, or a link in the folder means ONE Error and NO recording for that launch.
  Read in the code, not run.
- **Opening a map deletes its last recording**, and anything a tool wrote inside that folder.
- **The delete runs on the game thread at the map's start.** Measured once: 13.6 s for 21,166 files (231 MB), an upper
  bound that includes world start-up; 4.1 s at 6,438 files; 0.42 s at 651 files.
- **An older rs_client fails every `start_recording` against this plugin**: it sent `start_frame_number` on every
  start (0 by default), and the server refuses that key (-32602 `unknown_param`). rs_client ships inside the plugin; a
  machine-wide install owned by another checkout is the case that breaks. Read in the code, not run against an old
  client.
- **A recording with a rescan inside it differs from an older build's by more than the new key** (decision 13).

## Evidence (the testbed's records, 2026-11-30)

- The fast lane ran at the end of each piece; its C++ test counts were 1,314, 1,312, 1,317 and 1,334.
- Both reference recordings (`s12_radiometry`, `six_sensors`) were unchanged through the folder pieces. After
  `removed` they differ in TrackedActors frame files only (4 and 7 files), each of which hashes back to the old
  reference with the key cut out (59 bytes each); each was re-recorded in its own commit.
- A stage map launched twice.
- A real recording in which an actor is destroyed and another untagged, replayed by a separate Python reader of the
  actor files to the same state at every frame.
- 2026-12-01: the testbed's full lane passed in both modes on `0f36ee88`: 18 of 18 stages in each mode; the
  segmentation check green on 14 of 14 sensor folders, with who left compared against the instance map (one part's
  leave per mode, in the labels stage; no lane stage removes an actor, so an actor's removal is compared only on the
  real recording above); both reference recordings; the C++ suite on a GPU, 1,334 tests; a clang compile.
- 2026-12-01: one packaged run (Windows, Development, the game target), read from its files and the game's log. The
  game target compiles and the cook has no error. A map's own recording replaces its folder in the package: the
  game was launched twice, the second launch logged the fresh start's delete and left no file older than itself, so
  the COOKED blueprint asks for a fresh start. Over the RPC a second plain start by one name is refused
  (`session_folder_in_use`), the same start with `fresh` is taken, and `start_frame_number` is refused as an unknown
  parameter. The labels stage attached to the packaged game passes 92 of 92 checks; its actor files carry `removed`
  in every frame and list the same entries as the editor's (four parts "unnumbered" at a sensor swap, then one
  "untagged" and two "reclassified"). Not run in the package: reattach mode; the second packaged map.

## What it does not do

- The per-actor recorders get no folder of their own (decision 4).
- No container, no packer, no reader of one.
- A tool's output inside the session folder is not moved out: `fresh` deletes it with the recording.
- `instance_map.json` is unchanged. KNOWN: it ends a destroyed actor that was PLACED in a level as "unresolved" at the
  recording's end, where the per-frame files say `destroyed` at the right frame: the destroy hook reaches spawned
  actors only (seen in one real recording; the cause read in the code).
  2026-12-01: no longer so from the commit that adds this line. The world's actor-destroyed broadcast binds the destroy
  dispatch to the actor's own `OnDestroyed`, which runs it after the actor's EndPlay as before, so a placed actor's
  period ends `destroyed` at its frame (`USensorWorldSubsystem::ArmActorDestroyDispatch`; tests
  `RealisticSensors.Lifecycle.Destroy.*`).
- An actor whose level is unloaded leaves at a frame the engine's garbage collection chooses, and is written until
  then (a NOTE at the writer, read in the engine source).
- A host's own id equal to a world number can still give one id two holders (the id space is shared; older than this
  record).
- A session name that is not one plain folder name is still taken by a plain (not fresh) C++ or Blueprint start; the
  RPC refuses it on every start.
- Two starts with no session name in one second name one folder: the second is refused once the first has written a
  frame there.
- A sensor detached and attached again under one name inside a recording continues at the recording's frame number
  (its frames are not overwritten) and rewrites its `sensor_config.json` (read, not run).
