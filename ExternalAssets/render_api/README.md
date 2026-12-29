# Level Sequence Automation

Automated creation and rendering of Unreal Engine Level Sequences from JSON configuration files.

## Quick Start

1. Create a JSON config file (see `config_exampleA.json`)
2. Run the workflow:
   ```bash
   python Plugins/RealisticSensors/ExternalAssets/render_api/run_workflow.py path/to/config.json
   ```
   Or in Unreal Editor's Python console:
   ```python
   import sequence
   sequence.run_from_json("D:/path/to/config.json", render=True)
   ```

## File Organization

```
Plugins/RealisticSensors/ExternalAssets/render_api/
├── run_workflow.py      # Workflow launcher (called from terminal)
├── sequence.py          # UE sequence builder & renderer (runs inside editor)
├── keyframes.py         # Core sequencer utilities
├── validate_json.py     # Pre-flight config validation
└── README.md
```

All workflow logic lives in the plugin. Projects only need a JSON config file. Example configs live with the maps
they drive, in the testbed (RealisticSensorsTestbed): `stages/render_api_configs/`.

## JSON Config Structure

```json
{
  "workflow": {
    "ue_path_win": "<drive>:/<folder>/UE_5.9",
    "ue_path_linux": "/<folder>/UE_5.9",
    "render": true,
    "show_editor": true,
    "log_dir": "Saved/RealisticSensors"
  },
  "sequence_settings": {
    "level_path": "/Game/Maps/MyLevel",
    "sequence_path": "/Game/Sequences/MySequence",
    "output_dir": "./Renders",
    "length_seconds": 10.0,
    "fps": 30,
    "render_settings": {
      "resolution": [1920, 1080],
      "overwrite_existing": true
    }
  },
  "actors": [],
  "camera_cuts": [],
  "time_dilation": [],
  "context": [],
  "strict_variables": false
}
```

**`strict_variables`** (default `false`). When `true`, a config that names an actor the
level does not contain, a variable that cannot be set on it, or an **event that cannot
bind to a function on it**, **aborts the run**.
By default all are logged as warnings and the render proceeds — which means the render
silently disagrees with the config that produced it. Turn it on for unattended batches.

Three failures it catches, all observed in real configs: an actor label that matches
nothing (`"BP_ForkLift"` where the level's labels are `BP_ForkLift_In` / `_Out`), a
property that lives on a component rather than the actor
(`VolumetricFogExtinctionScale` is on `HeightFogComponent0`, not on `ExponentialHeightFog`),
and an event track naming a Blueprint function the class does not have yet
(`ApplyAppearance` before the Blueprint gained it — warned 4x, rendered, reported success).
Each warned once and rendered a scene that did not match its own config.

**Sequence asset overwrite safety.** Sequences built by this tool are stamped with a
`RenderAPI.Generated` asset metadata tag. On a re-run, the asset at `sequence_path` is replaced
only when it carries that tag; an untagged asset (hand-authored in the editor, or generated
before 2026-07-07) makes the build fail with an explicit error and the asset is left untouched.
To deliberately replace an untagged asset, set `"force_overwrite_sequence": true` in
`sequence_settings` (it applies to that run; the new asset is tagged, so later runs won't need
it). Note this is separate from `render_settings.overwrite_existing`, which controls overwriting
*output frame files* on disk.

**Actor names (`sequence_settings.actor_names`, default `"report"`).** Every output names an
actor by its `RS_Name` tag, else by its internal name (`StaticMeshActor_4`) — never by its
Outliner label. Once the sequence is built, and before the render (or before a `--no-render`
run finishes), the tool asks the plugin for its audit of the level's exported actors and says
what it finds:

- `"report"` logs it as warnings and renders: one line with the counts, then per kind the
  first three actors with the name they export under today — and, for an untagged one, the
  name a stamp would give it — then the remedy.
- `"refuse"` ends the run before the render with result status `actor_names_error`
  (`run_workflow.py` exits non-zero and says why) when an actor has a naming problem — not for
  an actor only the play world can name, which the end of the render judges (below). It also
  refuses when no audit could be made: it was refused, the call to the plugin failed, or the
  plugin binary is older than the check.

An audit that is **incomplete** — part of the level is not loaded in the editor (a partitioned
level opened without its regions), or a sublevel's map file was missing — and found no problem
in what it saw is a warning in BOTH modes and never ends a run. The names of what is not
loaded are unchecked; the complete check is
`UnrealEditor-Cmd.exe <project> -run=RsActorNames -Map=<map> -Mode=check`. When the audit also
found names shared with no clash (below), the warning is followed by their line and its remedy
line.

There is no third value and no off switch. Counted: actors that are `untagged`, `refused` (a
tag that is not usable), `multi` (several tags) or `shared` — and only what a writer of the level
WILL write (owner's decision 2026-10-19). `shared` is two actors under one name that the level's
writers will write in ONE namespace — the world session's root, a Sensor Controller's resolved
`OutputPath`, a Manual sensor's own folder, or a name-addressed sink such as `ros`, where two hosts
the sink spells alike (`Drone-1`, `Drone_1` as one topic token) are one name — by writers that
clash (property trackers with property trackers, everything else with everything else). Not a
clash: a sharer only another namespace or only a play-time route reaches, an actor beside a
property tracker, a marker tagged like an actor that nothing writes, and an actor whose name only
keys a thermal level (no output's data carries it). The plugin's audit marks such a row
`shared_with_unexported`: the records of a namespace carry the name once, so the data is correct,
but a by-name lookup (`find_sensor host_name`, `find_actors rs_name`) cannot tell them apart, which
the recorder says as a Warning too when a world session holds the written one. It is said in both
modes, in a line of its own (`  shared with no clash (no two actors under the name are written in
one namespace by writers that clash), N actor(s): 'Name' (with '<path>') ...`), and never refuses
the render. (Decided from the level as it is: a sink list, an `OutputPath` or a sensor set at play
is not seen; the end of the render judges what was written.)

**Play-time route only: listed, judged at the end.** The plugin's scope is what a writer MIGHT
write — the actor-alone routes count whatever sensors the level holds, because sensors are often
added at play. A row that only such a route reaches — a tag of the world's label prefix (`RS_Seg=`
by default) with no segmentation sensor of the level that writes instance maps, the default thermal tag on a mesh with
no Stencil-mode sensor of the level that writes its `sensor_config.json`, a property tracker
excluded from capture, an `RS_Track` actor while the recorder writes no TrackedActors
(`bExportActorMetadata` off), or the host of a Group sensor whose controller the level does not
hold — carries `play_time_only_route`: the tagger still stamps a nameable one, but it is never a
problem here. It is said in a
line of its own (`  play-time route only: judged at the end, N actor(s): ...`) and never refuses;
with nothing else found the outcome is `deferred`. The audit says, in its `judged_at_end` line
(said under the headline), that sensors existing only during play are judged at the end of the
render.

A name that differs from the label (`stale`) counts only on a level that carries the mark
`RS_ActorNames=exported` (named from its labels); on any other level — unmarked, or with a mark
of any other value — a name pinned by hand is legitimate and is not mentioned. An actor no
saved tag of the level can name (a child actor, the content of a level instance) is listed with
the reason, which says where to name it: a Tag does not fix that one. A
level with nothing to say gets one quiet log line.

**Named in the play world or not at all: judged at the end of the render, not before it.** A
CHILD actor whose only problems are `untagged`, `refused` or `multi` is not counted here, whatever
sensors the level holds — a Group or Manual sensor it hosts, a Group or Manual segmentation sensor
that labels it, a Stencil-mode thermal sensor that writes it: every output is judged at the end of
the render (owner's decisions 2026-10-14, 2026-10-15). Only the play world can name it (`Set RS
Name` from its parent's BeginPlay), so the editor world's audit could never see it named. The
plugin's audit says which rows these are (`play_world_only`). They are said in both modes, in lines
of their own (`  named in the play world or not at all; the end of the render judges them, N
actor(s): ...` — how many, the first three with their problems and reasons), and they never refuse
the render. Under `"refuse"` the run then fails AT ITS END, after the full render, if the recording
wrote one unnamed — unless the play world names them: `Set RS Name` before the plugin takes them
in (the parent's BeginPlay usually does, but not once the plugin holds the name — a recording that
writes it, or a segmentation sensor that registered it — and `Set RS Name` says why when it
refuses), or a saved name, which passes the check before the render too: a tag in the parent
Blueprint's Child Actor Template (one name per parent class) or a name in the child class's
defaults (one name per child class) (the judgement below). Still refused before the render: other
unnameable actors (an actor of a level instance is named in the instance's own level), `shared`
names, unnameable or not, and every row beside which a counted problem refuses the level — those
lines then say the end of a render judges them only when nothing refuses it before.
Under `"refuse"`, a `--no-render` run on such a level warns that a run that renders would render it
and judge those rows at its end, and its `build_only` result carries `actor_names_deferred` (how
many). The plugin's own checks — `-run=RsActorNames -Mode=check`, `rs.ActorNames.Check` — apply the
same rule from the same audit: they list such an actor as "named in the play world or not at all;
a recording judges them" and do not fail the level for it.

NOTE: the end of the render reads every game world's report of the names its outputs wrote
(below): what a Sensor Controller's session, a Manual sensor or a thermal sensor's
`stencil_allocations` writes is judged there too.

The actors this config **sequences** are named by render_api for the run (`RS_Name:<config
name>`), so they are never `untagged` here. The check is about the OTHER exported actors of
the level, those the config does not sequence: sensor hosts, `RS_Track` actors, property
trackers, actors that carry a tag of the world's label prefix on the actor or on a mesh, whatever
its value, a value of no class included (`RS_Seg=` unless the project sets another), and actors with a mesh that carry a thermal tag —
`RS_Thermal=` whatever sensors the level holds (a Stencil-mode thermal sensor, the class default,
writes such an actor in its `sensor_config.json` `stencil_allocations`, and sensors are often
spawned or attached at play), or the `ThermalTagPrefix` of a Stencil-mode thermal sensor of the
level. A thermal tag is read from the ACTOR's tags only (a segmentation tag also from its mesh
components' tags), its key without case (`rs_thermal=` is `RS_Thermal=`); a bare `RS_Thermal=`
with no value puts an actor with a mesh in the scope, although a Stencil-mode sensor then
allocates nothing for it. A prefix of a sensor that exists only at play time is not seen.
BREAKING under `"refuse"` (owner's decision 2026-10-14): an untagged thermal-tagged mesh actor,
or one labelled by a segmentation sensor's own prefix, is `untagged` and refuses the render.
Before, the check before the render did not see either; after the render, only an actor
labelled by a WORLD-mode segmentation sensor that the world recording records was listed (its
registrations reach the session's lists); one labelled by a Group or Manual segmentation sensor, and the thermal route,
were seen by nothing. To fix what it reports: `rs.ActorNames.Tag` in the editor (`rs.ActorNames.Preview`
shows what it would do), or the plugin's `Content/Python/tag_actor_names.py` without the editor
window, then save the level.

**Actor names, judged again when the render has ended.** The audit above looks at the level as
it is in the EDITOR world, before play. What the PLAY world's outputs write can differ, two ways:

- an actor that a Blueprint *creates while the level plays* is not in the audit, and no level
  tagger reaches it. Unless the Blueprint names it with `Set RS Name`, the plugin writes it under
  its internal name, whose number follows the order actors are created in (`BP_Drone_C_1`) — or,
  if it carries several `RS_Name` tags, under the first of them;
- an actor *of the level* can be named in the editor world and not in the play world. The child
  actor of a placed parent is one: its parent's component creates it again for play, and a placed
  parent's Construction Script does not run again in a level duplicated for play-in-editor — what a
  Movie Render Queue render plays — so a name it was given in the editor world (by hand, or by that
  script) is not there, and the audit above says clean. (A consuming project found, in a saved
  level, the child without the tag its placed parent's Construction Script gave it. No packaged build was run.)

Every output that writes an actor's name — the writers of the plugin's ADR-0024 table
(`docs/adr/0024-actor-identity-by-rs-name-tag.md`, `## The writers`) — records the write in its game
world's ledger, whoever writes it — the world recorder, a Sensor Controller, a Manual sensor. When a
game world ends it hands its whole report
(schema `actor_names_report`) to the process. The tool reads the plugin's counts of game worlds
started and ended before the render and again when it has ended (a render the Movie Render Queue
reports as failed too), with every report handed off since — so it judges the worlds that ended
during this render, all of them, and nothing earlier:

- No game world started or ended during the render: nothing is said.
- Every report has no unnamed object and no shared name, and as many worlds ended as started:
  one quiet log line (`... wrote no object under a name that one usable RS_Name tag of its own did
  not give, and no name for two objects in one namespace`).
- A report lists an object written under a name one usable `RS_Name` tag did not give (`unnamed`:
  `untagged`, `refused`, `multi`; spawned or of the level, the latter with its reason), or a name
  two objects that existed at the same time were written under in ONE namespace (`shared`: a
  session's output root, a Manual sensor's folder, a name-addressed sink such as `ros` — sessions
  one after the other included, owner's decision 2026-10-19). `"report"` logs warnings — a headline
  for what was found, the first three of each with what is wrong, then each remedy — and the run
  is a success. `"refuse"` ends the run with result status `actor_names_error`, `outcome`
  `end_problems`, one `Error` line after the warnings, and `run_workflow.py` exits 1.
- It could not be judged — the plugin binary is older than the check, a read failed, a field is
  missing, a counter went backwards, the reports do not fit the counters, a report of the render's
  is no longer kept (`dropped`: the plugin keeps the last 16), more worlds started than ended
  during the render (a play world still up as it finishes), more ended than started (a world that
  was up as the render started ended during it), or a game world is up as the render finishes.
  `"report"` logs one warning; `"refuse"` ends the run with `actor_names_error`, `outcome`
  `end_unavailable`, exit 1; `run_workflow.py`'s message points at the reason. If that message
  appears although no play world is up, a game world of this editor process began and never ended:
  restart the editor (the counters are per process). Found problems are reported as `end_problems`
  even when the judgement is also incomplete; a line says what was not judged.

The report's Warnings — a written name that live actors nothing wrote carry too, a property tracker
and an actor under one name, a thermal level keyed by a written name another actor's thermal key
also is, one object written under two or more names — are logged in every outcome, one line per
kind with its full count, and never refuse.

In BOTH modes, and on a `render_failed` result too, the result file carries ONE key,
`actor_names_end`: `{"outcome": "none" | "clean" | "problems" | "unavailable", "headline", "worlds_started",
"worlds_ended", "reports"}` — the worlds started and ended during the render (`null` when the
counters could not be read) and the plugin's reports as it gave them (each an `actor_names_report`:
`unnamed`, `shared`, `warnings` with their counts).

Unlike the refusal before the render, a `refuse` at the end comes AFTER the render: what it
wrote is on disk, and the result file still carries `frames_expected`. Read `outcome` to tell
the two apart (`problems` / `refused` / `unavailable`: not rendered; `end_problems` /
`end_unavailable`: the render has ended). The pre-render refusal's `actors` key (export names of
the level's actors) is not written for the end outcomes. A `render_failed` result's warning lines
are logged too (its status stays `render_failed`). To fix `end_problems`:
for an actor created at runtime, call `Set RS Name` in the Blueprint that creates it, before the
plugin writes it — for a child actor from its parent, `Get RS Name` of the parent plus a suffix;
`rs.ActorNames.Tag` does nothing for these, it stamps what a level saves. For an actor of the
level, name it in the play world where its reason says. A child actor of a placed parent: `Set RS
Name` in the play world BEFORE the plugin takes it in — its parent's BeginPlay usually does, but
not once the plugin holds its name (a recording that writes it, or a segmentation sensor that
registered it); `Set RS Name` says why when it refuses — or a saved name: a tag in the parent
Blueprint's Child Actor Template (one name per parent class) or a name in the child class's
defaults (one name per child class). One listed with no reason is fixed by `rs.ActorNames.Tag`
and saving the level. For a shared name, give each object its own `RS_Name` (copies of one
Blueprint whose class defaults carry one `RS_Name` share it: `Set RS Name` with make unique, or a
name built from the parent's), or write them to separate output roots. Or set `actor_names` to
`"report"`.

**A child actor of a placed parent under `"refuse"`.** Named ONLY in the play world (its parent's
BeginPlay), it is untagged in the editor world: the audit before the render warns and renders —
outside a game world, and for child actors only — and the end of the render passes it. Named ONLY
in the editor world, it passes the audit before the render and fails at the end. Named by a name in
the child class's defaults, or by a tag in its parent Blueprint's Child Actor Template, it passes
both.

**What this judgement covers, and what it does not.** It covers every output that writes an
actor's name (ADR-0024's writers table), in every game world that ended during the render. Not seen: the Warning for a written
name that live actors nothing wrote carry too is judged over the actors a world still holds when its
report is built, so such an actor destroyed before that is not said (a Warning only).

**Comments and reserved keys (`.` prefix).** JSON has no comment syntax, so any key beginning
with a **dot** is reserved for this tool and ignored everywhere: the top level,
`sequence_settings`, `render_settings`, an actor entry, a transform keyframe, a camera cut, a
`variables` / `variable_keyframes` entry, a struct value, and an explicit-type value. Use
`".comment"` for free-text notes. (`".struct"` is the other reserved key, a struct marker.)

```json
{
  ".comment": "Orbit rig for the splat capture",
  "actors": [
    {
      "name": "BP_TestSensor",
      ".comment": "Carries the RGB SceneCapture + LiDAR sensors",
      "variables": {
        ".comment": "Focal length is animated below, not set here",
        "FloatValue": 1.5,
        "_DebugScale": 2.0
      }
    }
  ]
}
```

**Why a dot and not an underscore.** `variables`, `variable_keyframes` and struct values key
their entries by Unreal property paths, component labels and struct field names. The dot is the
one character Unreal forbids in *all three*, verified against UE 5.7 engine source: Blueprint
variables (`UE_BLUEPRINT_INVALID_NAME_CHARACTERS` is literally `"."`, `Kismet2NameValidators.h`),
object and component names (`INVALID_OBJECTNAME_CHARACTERS`, `NameTypes.h`), and struct fields
(validated against the same set in `StructureEditorUtils.cpp`). It is also this config's
`Component.Property` separator, so a leading dot can never be a valid name *or* a valid path —
which makes the whole `.`-namespace safe to reserve without further exceptions. An underscore is
**legal** in those names: an `_`-prefix rule would silently drop a real property called
`_DebugScale` — no track, no warning. That is why `_DebugScale` above is animated normally.

Any *other* unknown key is inert at the fixed-vocabulary levels, but inside `variables` /
`variable_keyframes` it is read as a property path and will warn. `validate_json.py` warns
pre-flight on the common near-misses: legacy `_comment` / `_struct` anywhere, and
`comment` / `note` (any casing, no dot) inside `variables` / `variable_keyframes` /
struct values.

Property paths in `variable_keyframes` may also reach one level into a struct property:
`"DVSSensor.PostProcessSettings.DepthOfFieldFocalDistance"` binds a float track to a
struct member (scalars only — whole-struct values still can't be keyframed). Provide an
explicit time-0 keyframe for struct-nested tracks: the automatic current-value key can't
read nested paths and is skipped with a warning. Note for spawned actors: initial
`variables` reach the **playing** instance only with `spawn.persistent: true` — a
sequencer spawnable destroys the configured temp actor and respawns from an
unconfigured template.

### Workflow Settings

The `workflow` block controls how Unreal Engine is launched. Every field is optional and has sensible defaults.

| Field | Default | Description |
|-------|---------|-------------|
| `ue_path` | the engine the `.uproject` names | Path to UE install (universal fallback). Omit to use the project's engine ("ue_path resolution" below) |
| `ue_path_win` | — | Windows-specific UE path (overrides `ue_path`) |
| `ue_path_linux` | — | Linux-specific UE path (overrides `ue_path`) |
| `render` | `true` | Build sequence and render. `false` = build only |
| `show_editor` | `true` | Show the editor window. `false` = render offscreen |
| `log_dir` | `Saved/RealisticSensors` | Log directory (relative to project root, or absolute) |
| `extra_args` | `[]` | Raw engine command-line switches, added to the launch line as written (no space inside one) |

The testbed's MultiCamera example (its `stages/render_api_configs/render_config_MultiCamera.json`) sets its world's
class list this way: its `extra_args` holds `-ini:Game:[/Script/RealisticSensors.SensorWorldSubsystem]:LabelPalette=/Game/Maps/MultiCamera/DA_SEG_CanExample.DA_SEG_CanExample`,
so its run labels by its own can list and the project's settings stay as they are
(`ExternalAssets/docs/README_Segmentation.md`, "Labels are the world's").

**ue_path resolution** (first match wins):
1. `--ue-path` CLI flag (overrides everything)
2. `ue_path_win` / `ue_path_linux` (platform-specific, auto-selected)
3. `ue_path` (universal fallback)
4. `UE_ROOT` environment variable: the engine's folder
5. The registry's folder for the engine, then the Epic Games Launcher's list of installs (Windows)
6. The launcher's default folder, `%ProgramW6432%` or `%ProgramFiles%` + `Epic Games\UE_<version>` (Windows)

The `.uproject`'s `EngineAssociation` says which engine 4 to 6 must be: only one whose own `Build.version` states that
version is taken. A `UE_ROOT` of another version is passed over with a line that says so, since other tools set
`UE_ROOT` to their own engine. When nothing matches, the run ends and names every place it looked at. On Linux only
`UE_ROOT` is looked at.

An `EngineAssociation` that is not a version like `5.9` (a GUID, `MyStudioEngine`) is a custom build: the registry's
entry for that name is taken (Windows), else `UE_ROOT` as it is, with a line that its version could not be checked.

> **Recommended:** leave `ue_path` out of the config entirely. The engine version then lives in
> exactly one place — the `.uproject`'s `EngineAssociation` — so a 5.x→5.y upgrade never silently
> launches the wrong editor against a newer project. Pin `ue_path` only to force a specific engine.

### Output Directory Paths

| Format | Example | Resolves To |
|--------|---------|-------------|
| `null` or `""` | — | `Project/Saved/RealisticSensors/Render/` |
| `/Game/...` | `/Game/../Saved/Output` | Relative to Content folder |
| `./path` | `./Renders` | Relative to JSON file location |
| Absolute | `D:/Renders` | Used as-is |

## CLI Usage

```bash
python run_workflow.py <config.json> [options]
```

| Flag | Description |
|------|-------------|
| `--ue-path PATH` | Override UE install path |
| `--no-render` | Build sequence only, skip rendering |
| `--no-editor` | Render offscreen (hide editor window) |
| `--generate-launcher DIR` | Write a `.bat`/`.sh` shim to DIR and exit |

CLI flags override config values for one-off runs.

**Examples:**
```bash
# Default — render with editor visible
python run_workflow.py configs/my_scene.json

# Skip rendering, just build the sequence
python run_workflow.py configs/my_scene.json --no-render

# Headless render
python run_workflow.py configs/my_scene.json --no-editor

# Override UE version for a quick test
python run_workflow.py configs/my_scene.json --ue-path "C:/Epic/UE_5.5"

# Generate a double-clickable launcher in the project root
python run_workflow.py configs/my_scene.json --generate-launcher <project dir>
```

## Actor Configuration

### Find Existing Actor
```json
{
  "name": "MyCamera",
  "keyframes": []
}
```
Finds actor labeled "MyCamera" in the level.

### Spawn New Actor
```json
{
  "name": "SpawnedCube",
  "spawn": {
    "actor_class": "StaticMeshActor",
    "location": [0, 0, 100],
    "rotation": [0, 0, 45]
  },
  "keyframes": []
}
```

**Built-in class shortcuts:** `StaticMeshActor`, `CineCameraActor`, `CameraActor`, `PointLight`, `SpotLight`, `DirectionalLight`

**Asset paths:** Use full paths for meshes or Blueprints:
- `/Engine/BasicShapes/Cube.Cube`
- `/Game/Blueprints/BP_MyActor.BP_MyActor_C`

### Transform Keyframes
```json
"keyframes": [
  {
    "time": 0.0,
    "location": [0, 0, 100],
    "rotation": [0, 0, 0],
    "scale": [1, 1, 1],
    "interp": "cubic"
  },
  {
    "time": 5.0,
    "location": [500, 0, 100],
    "rotation": [0, 45, 0]
  }
]
```

- `rotation`: `[Roll, Pitch, Yaw]` (matches editor display)
- `interp`: `"linear"`, `"cubic"`, or `"constant"`
- `scale`: Optional, defaults to `[1,1,1]`
- Omitted properties hold their previous value

### Initial Variables
Set properties before playback:
```json
"variables": {
  "FloatValue": 2.5,
  "BoolValue": true,
  "StringValue": "/tmp/data",
  "ExplicitType": {"type": "float", "value": 100},
  "ActorToMove": {"type": "actor", "value": "Vehicle_In"}
}
```

**Actor references** (`{"type": "actor", "value": "<label>"}`) resolve the label to
the live actor at apply time, so OBJECT properties (e.g. a spline's `ActorToMove`)
can point at placed or spawned actors. To reference a spawned actor: the spawn entry
must come BEFORE the referencing actor in the `actors` array (entries are processed
in order) **and the spawn must be `"persistent": true`** — a normal spawn becomes a
Sequencer spawnable whose temp instance is destroyed at build time, so no build-time
object reference to it can exist. Initial variables only; object references cannot
be keyframed. Under `strict_variables`, an unresolvable label aborts the run. If a
property should stay unset, OMIT the key — there is no null value.

**`"persistent": true`** (inside `spawn`): keep the spawned actor as a level actor
and possess it, instead of converting it to a Sequencer spawnable. Use it when other
actors must hold object references to it. It exists for the editor session only
(render_api never saves the level); a rerun in the same session finds and reuses it
by label instead of spawning a duplicate.

**`"wire_to"`** (inside `spawn`): the spawnable-native way to give other actors a
reference to a spawned actor — `{"actor": "Path_In", "property": "ActorToMove"}`,
or a list of such. Installs the plugin's `URSWiredSpawnableBinding`
(a custom spawnable binding; requires the RealisticSensors C++ plugin), whose
`PostSpawnObject` points each target's object property at the spawned instance at
EVERY (re)spawn. Targets are found by their `RS_Name:<label>` tag (present on all
sequenced actors), editor label as fallback. Use this instead of `persistent` +
`{"type": "actor"}` when the actor should be a true Sequencer spawnable (per-range
lifetimes, series segments). Under `strict_variables`, a failed install aborts the
run; a missing target or property logs `LogRSSequencer` errors at spawn time.

### Animated Variables
Keyframe properties during playback:
```json
"variable_keyframes": [
  {"time": 0.0, "FloatValue": 30.0, "BoolValue": true},
  {"time": 5.0, "CineCameraComponent.CurrentFocalLength": 35.0}
]
```

Component properties use dot notation: `ComponentName.PropertyName`

`variable_keyframes` and `events` work for both found (possessed) and spawned actors
(spawned-actor support fixed 2026-07-06 — they were previously dropped silently).

### Blueprint Events
Call Blueprint functions at specific times:
```json
"events": [
  {"time": 0.0, "event": "Initialize"},
  {"time": 5.0, "event": "StartRecording"}
]
```

### Tags
```json
"tags": ["RS_Velocity", "MyCustomTag"]
```
`RS_Track` is automatically added to all sequenced actors.

## Camera Cuts

Switch active camera during playback:
```json
"camera_cuts": [
  {"time": 0.0, "camera": "CameraA"},
  {"time": 4.0, "camera": "CameraB"},
  {"time": 7.0, "camera": "CameraA"}
]
```
Camera names must match actor `name` fields in the `actors` array.

## Time Dilation

Control playback speed (slow-motion/fast-forward):
```json
"time_dilation": [
  {"time": 0.0, "value": 1.0},
  {"time": 3.0, "value": 0.25, "interp": "linear"},
  {"time": 5.0, "value": 1.0}
]
```
- `value`: 1.0 = normal, 0.5 = half speed, 2.0 = double speed
- `interp`: `"linear"` or `"constant"` — `"cubic"` is NOT supported on this track
  (the dilation math needs closed-form integration; `validate_json.py` and the
  editor both reject it)

## Context

Declare values the images do not show (which trial a frame belongs to, a warm-up stretch) on the
sequence timeline (RS ADR-0047). Each value holds from its time until changed or removed:
```json
"context": [
  {"time": 0.0,  "values": {"trial": "t07"}},
  {"time": 33.7, "values": {"trial": "t08", "phase": "settling"}},
  {"time": 40.0, "values": {"phase": ""}}
]
```
- `time`: seconds on the sequence's timeline, a finite number >= 0 and before `length_seconds`, like every other `time`;
  times strictly increase (two entries at one time are refused: put their values in one entry). Two
  times that round to the same tick of the sequence are one key: the later entry's value wins.
- `values`: at least one key. A key is 1-64 characters of `A-Z a-z 0-9 _ -` (no `.`); keys that
  differ only in case are refused. A value is a string of 1-1024 characters (no numbers, booleans,
  null or nesting; no NUL character or lone surrogate). `""` removes the key from that time on; a `""` for a key not set earlier
  changes nothing (a warning).
- render_api spawns one `RsContextKey` actor per key as a sequence spawnable (never a level actor, and
  with no tags, so it is not in `actors[]`) and keys its `Value` on a string track. Every key reads `""`
  (not set) from time 0 until its first value. A key only ever set to `""` gets no actor.
- The values are read at each `TrackedActors` build and written in every frame as
  `properties.rs.context` (`{}` when nothing is held).
- `validate_json.py` checks all of this before the editor starts; the build stops if a key's actor
  would not exist over the whole playback range.
- **When a change lands (measured, 2026-11-10):** in every frame whose sequence time has reached the
  entry's `time`, the same frames in which the sequence's other tracks (a camera's keys, say) have
  reached it. At 30 fps, entries at 1.03 s, 2.51 s and 3.27 s landed on frames 28, 73 and 96, the
  first frames at or past those times (1.033 s, 2.533 s, 3.300 s).
- **Sequence time is not `capture_end_ns`.** The world clock runs ahead of sequence time 0, for every
  track alike: `capture_end_ns` minus sequence time was 0.116667 s on every frame while that sequence played. To turn
  an entry's `time` into a `capture_end_ns`, add that offset, read from your own capture (a keyed
  camera's frames give it). It is measured only at 30 fps, without time dilation, on one machine.
- **A recording does not start at sequence time 0.** In that same measurement `TrackedActors` frame k held
  sequence frame k+3, so sequence frames 0-2 were never recorded. Convert a sequence time to a capture time by the
  offset above, never by frame number. Untested at other rates or with time dilation.
- Frames recorded after playback ends carry `{}`: the key actors are sequence spawnables, so they exist
  only while the sequence plays. Frames recorded before it first plays (warm-up frames) should carry `{}`
  for the same reason (not measured).

## Rendering

Rendering uses **Movie Render Queue** (MRQ). `render_settings` keys:

```json
"render_settings": {
  "resolution": [1920, 1080],
  "output_format": "png",          // "png" (default) or "exr"
  "exr_compression": "zip",        // EXRCompressionFormat name; used when output_format = "exr"
  "exr_multilayer": true,
  "spatial_sample_count": 1,       // raise for better anti-aliasing (e.g. 4)
  "temporal_sample_count": 1,      // raise for motion-blur quality (e.g. 4)
  "overwrite_existing": true,
  "aa_method": "temporal_aa",      // "none"|"fxaa"|"temporal_aa"|"msaa"|"tsr", or "project" = keep project AA settings
  "apply_game_overrides": true,    // false = drop MRQ's GameOverrideSetting (debug; also stops its cvar forcing, e.g. alpha)
  "mrq_alpha_output": null         // true/false = force cvar MoviePipeline.AlphaOutputOverride; null = engine default
}
```

Movie frames are written as `<SequenceAssetName>.NNNN.<ext>` — the literal asset name is baked
into the MRQ filename format because the `{sequence_name}` token resolves empty in headless
renders (frames would land as hidden dotfiles like `.0000.png`).

The render runs non-blocking inside the editor and closes the editor when complete (headless /
unattended). Every run writes a `render_result.json` sentinel next to the log; `run_workflow.py`
turns it into a process exit code, so a failed render exits non-zero (no more silent success).
Every run also writes `timing.json` beside it — on a run that was killed, stalled or failed too:
its cost (`total_s`, `render_s`, `startup_s`, `fps_render`, `fps_job`, frame counts), `exit_code`
— the code `run_workflow.py` EXITS with — and `editor_exit_code`, the editor's (or the watchdog's
124 / 125, 130 for Ctrl+C; `null` when the editor never returned one). They differ when the editor exited 0
and the run failed anyway (no result file, `actor_names_error` after a full render), and the other way when
the result file says success and the editor then exited nonzero: the result file decides, and the exit status
counts only when there is no result file or it is unreadable. A `success` is held to the frames on disk: when the
result file gives `frames_expected` and the output tree can be counted, the two must be equal, or the run fails
naming both numbers. Only files written since this run's launch are counted, so frames an earlier render left in
the shared `output_dir` do not count.

> `use_mrq` is obsolete — MRQ is the only renderer. A config still carrying it is accepted with a
> warning.

## Python API

For use inside the Unreal Editor Python console or scripts:

```python
import sequence
import keyframes as kf

# From JSON
sequence.run_from_json("config.json", render=True)

# Programmatic
seq = sequence.create_sequence("/Game/Seq/MySeq", length_seconds=10, fps=30)
kf.add_animated_actor(seq,
    name="MyActor",
    spawn={"actor_class": "CineCameraActor"},
    keyframes=[
        {"time": 0.0, "location": [0, 0, 100]},
        {"time": 10.0, "location": [1000, 0, 100]}
    ]
)
```
