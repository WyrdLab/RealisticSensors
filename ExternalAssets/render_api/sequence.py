# -*- coding: utf-8 -*-
"""Build a Level Sequence from a render config in the editor, and render it with Movie Render Queue.

Runs in the editor's embedded Python: run_workflow.py starts the editor with
`py sequence.py <config.json> [--render] [--result-file <path>]` in its -ExecCmds, and
run_from_json does the work. A run ends in _finish, which writes the result file run_workflow.py
reads (when --result-file was given) and quits an editor whose command line carries -unattended
or -RenderOffscreen (run_workflow.py always passes -unattended). A render ends there when the MRQ
executor has finished (_on_mrq_finished).

Created on Fri Jan 16 08:45:27 2026

@author: Scott Greenwood
"""

import unreal
import sys
from pathlib import Path

script_dir = Path(__file__).parent.resolve()
if str(script_dir) not in sys.path:
    sys.path.insert(0, str(script_dir))
    
import importlib
# Before keyframes, which imports it: a re-run in one editor session then reloads both.
import validate_json as _validate_json
importlib.reload(_validate_json)
import keyframes as kf
importlib.reload(kf)
import dilation_map as _dilation_map
importlib.reload(_dilation_map)
import actor_names as _actor_names
importlib.reload(_actor_names)
DilationMap = _dilation_map.DilationMap

# --- Default Render Settings ---

DEFAULT_RENDER_SETTINGS = {
    'resolution': [1920, 1080],
    'overwrite_existing': True,
    # Force every level-used texture fully resident before rendering. The texture
    # streamer only serves views it tracks — SceneCapture sensors feed it nothing,
    # and an occluded cinematic camera keeps "hidden" textures at minimal mips, so
    # offline renders come out mip-starved (32px-resident walls on a 2K asset).
    # Streaming cvars (FullyLoadUsedTextures, PoolSize 0, Boost) do NOT fix this;
    # r.TextureStreaming 0 crashes mid-render. In-memory NeverStream does.
    'force_full_texture_mips': True,
    # Pin every landscape component at LOD0 for offline renders. Distant landscape
    # otherwise renders at coarse LODs (faceted silhouettes); the cvar route
    # (landscape.OverrideLOD0ScreenSize) proved ineffective here — the per-component
    # forced_lod editor property is what works. In-memory only, never saved.
    'force_landscape_lod0': True,
    # MRQ output format + quality knobs (were hardcoded; now config-driven).
    'output_format': 'png',          # 'png' | 'exr'
    'exr_compression': 'zip',        # unreal.EXRCompressionFormat name (ZIP/PIZ/...); used when output_format == 'exr'
    'exr_multilayer': True,
    'spatial_sample_count': 1,       # raise for better AA (e.g. 4)
    'temporal_sample_count': 1,      # raise for motion-blur quality (e.g. 4)
    # MRQ debug knobs — the 2026-07-06 sensor-alpha hunt
    # needed scratch-copy code edits to toggle these; now config-driven.
    'aa_method': 'temporal_aa',      # 'none'|'fxaa'|'temporal_aa'|'msaa'|'tsr' (or raw AAM_* name); 'project' = don't override project AA
    'apply_game_overrides': True,    # False: drop MoviePipelineGameOverrideSetting — also stops its cvar forcing (e.g. alpha)
    'mrq_alpha_output': None,        # True/False: set cvar MoviePipeline.AlphaOutputOverride pre-render; None: engine default (True)
}

# Friendly aa_method names -> unreal.AntiAliasingMethod attribute names.
_AA_METHOD_ATTR = {
    'none': 'AAM_NONE',
    'fxaa': 'AAM_FXAA',
    'temporal_aa': 'AAM_TEMPORAL_AA',
    'msaa': 'AAM_MSAA',
    'tsr': 'AAM_TSR',
}

# --- Path Resolution ---

def resolve_output_path(output_dir: str | None, json_path: str | None = None):
    """Resolve the config's output directory to the path the render writes to.

    Parameters
    ----------
    output_dir : str | None
        One of: None or "" (the default, <project>/Saved/RealisticSensors/Render/); "/Game/PATH"
        (under the project's Content folder); an absolute path ("D:/PATH"); a relative path
        ("./PATH" or "PATH"), resolved against the config file's folder - or, with no json_path,
        under the project's Saved folder.
    json_path : str | None
        The config file, for a relative output_dir.

    Returns
    -------
    str
        The directory, ending in "/". The default, /Game/ and no-json_path forms are built on the
        engine's project paths; the others are resolved here, with backslashes made forward.
    """
    # Default path
    if output_dir is None or output_dir == "":
        return unreal.Paths.project_saved_dir() + "RealisticSensors/Render/"
    
    # /Game/ path - relative to project content folder
    if output_dir.startswith("/Game/"):
        # /Game/ maps to ProjectDir/Content/
        relative_part = output_dir[6:]  # Remove "/Game/"
        return unreal.Paths.project_content_dir() + relative_part + "/"
    
    # Check if it's an absolute path
    output_path = Path(output_dir)
    if output_path.is_absolute():
        # Ensure trailing slash and forward slashes for Unreal
        result = str(output_path).replace("\\", "/")
        return result + ("/" if not result.endswith("/") else "")
    
    # Relative path - resolve relative to config file location
    if json_path:
        config_dir = Path(json_path).parent.resolve()
        resolved = (config_dir / output_dir).resolve()
        result = str(resolved).replace("\\", "/")
        return result + "/"
    
    # Fallback: treat as relative to project saved dir
    return unreal.Paths.project_saved_dir() + output_dir.replace("\\", "/") + "/"


# --- Exit handling ---

import json as _json

# Module-level globals (set from __main__ / the render dispatch).
_RESULT_FILE = None          # path to the render-result sentinel (--result-file)
_mrq_executor = None         # kept alive to prevent GC while the render runs
_EXPECTED_FRAMES = {}         # filled by the render dispatch so success carries frame counts
_ACTOR_NAMES_MODE = _actor_names.DEFAULT_MODE   # sequence_settings.actor_names of the run being rendered
_WORLDS_BEFORE = None         # the plugin's counts of game worlds started / ended just before the render started


def _write_result(status, **fields):
    """Write the render-result sentinel run_workflow.py reads. Best-effort; never raises."""
    if not _RESULT_FILE:
        return
    payload = {"status": status, **fields}
    try:
        with open(_RESULT_FILE, "w") as f:
            _json.dump(payload, f)
        unreal.log(f"Wrote render result: {payload}")
    except Exception as e:
        unreal.log_error(f"Failed to write result file {_RESULT_FILE}: {e}")


def _expected_frames_payload():
    return dict(_EXPECTED_FRAMES)


def _finish(status, **fields):
    """Single terminal path: record the outcome, then quit if headless."""
    _write_result(status, **fields)
    cmd = unreal.SystemLibrary.get_command_line()
    if '-unattended' in cmd or '-RenderOffscreen' in cmd:
        unreal.log(f"Headless mode — closing editor (status={status}).")
        unreal.SystemLibrary.quit_editor()


def _on_mrq_finished(executor, success):
    """Judge and record the render's outcome when the MRQ executor has finished (its delegate)."""
    global _mrq_executor
    unreal.log(f"MRQ render finished. Success: {success}")
    _mrq_executor = None

    # The second judgement of actor names (actor_names.py): what the PLAY world's outputs wrote,
    # which no audit made before the render could see - the actors the level CREATED while it
    # played, and actors of the level named in the editor world and not in the play world (the
    # child actor of a placed parent), and one name written for two live objects. Every output
    # records its writes in its game world's ledger, whoever writes - the world recorder, a Sensor
    # Controller, a Manual sensor - and a game world that ends hands its report to the process,
    # which counts the game worlds started and ended: the reports outlive the play world.
    # A render the executor reports as FAILED is judged too: a pipeline that failed part way may
    # have written frames, and its result file says what names its outputs wrote. Its status stays
    # render_failed, and no `refuse` Error is logged: the run fails on the render already.
    # NOTE: this rests on the play world being torn down BEFORE this callback runs - the
    # teardown is what ends the world (USensorWorldSubsystem::OnWorldEndPlay, else Deinitialize,
    # stops a session nobody stopped and hands the world's report off) and so what counts it ended.
    # Ref: UE 5.8 source. MoviePipelinePIEExecutor.cpp:410-437 OnPIEMoviePipelineFinished calls
    # GEditor->RequestEndPlayMap() ("The End Play will happen on the next frame");
    # EditorEngine.cpp:2463,2505-2507 runs EndPlayMap() at the end of that tick; PlayLevel.cpp:306
    # broadcasts FEditorDelegates::EndPIE (-> MoviePipelinePIEExecutor.cpp:507 OnPIEEnded, which
    # at :539 only SCHEDULES DelayedFinishNotification for the next tick) and then, still inside
    # EndPlayMap, PlayLevel.cpp:344 TeardownPlaySession -> :912 PlayWorld->CleanupWorld() ->
    # World.cpp:6486 SubsystemCollection.Deinitialize(). One tick later
    # MoviePipelinePIEExecutor.cpp:550-556 DelayedFinishNotification ->
    # MoviePipelineLinearExecutor.cpp:79-84 OnIndividualPipelineFinished -> :98-104
    # OnExecutorFinishedImpl -> MoviePipelineExecutor.h:255-259 broadcasts this delegate.
    # A pipeline that finishes UNSUCCESSFULLY takes the same path: OnPIEMoviePipelineFinished
    # (:410-437) reports the error (OnPipelineErrored, :417) and then asks for the same end of play
    # (:437); so do the job-index failures at :278-282 and :362-363.
    # NOTE: the executor also finishes WITHOUT that teardown when a render never got going, and
    # it can report success there (success is "no job had a fatal error"):
    #   MoviePipelinePIEExecutor.cpp:111, :128  before play was asked for (a null sequence, an
    #                                           unsaved map): there is no play world;
    #   :250-256                                play was asked for and NO play world was found;
    #   :266-271                                the pipeline class did not load: the play world
    #                                           IS up, and nothing asks it to end.
    # In the first two no game world started (the counters do not move: "none"). In the third the
    # play world is still up: more worlds started than ended, and end_summary calls it
    # "unavailable" - its report is not in. So a "success" here does not prove that frames were
    # written: the messages below say the render has ENDED, and claim frames only where a world
    # ended (which needs the play world gone).
    # Read from the engine source; the order was not run under a debugger or in a render.
    since = _WORLDS_BEFORE.get("ended") if isinstance(_WORLDS_BEFORE, dict) else None
    try:
        names = _actor_names.end_summary(_WORLDS_BEFORE, _world_counters(), _ended_world_names(since))
    except Exception as e:
        # end_summary is written never to raise; if it does all the same, the run must still write its
        # result file and quit: a judgement that could not be made.
        names = _actor_names.end_unavailable(f"judging them failed: {e!r}")
    if names.quiet:
        unreal.log(names.quiet)
    for line in names.lines:
        unreal.log_warning(line)
    found = _actor_names.end_result_fields(names)
    if not success:
        _finish("render_failed", error="MRQ executor reported failure", **found)
        return
    frames = _expected_frames_payload()
    if _actor_names.should_refuse_end(_ACTOR_NAMES_MODE, names):
        # ONE Error, after the Warning lines above: true of every finding, and of a judgement that
        # could not be made.
        unreal.log_error('sequence_settings.actor_names is "refuse": the render has ENDED - what it wrote, if '
                         'anything, is on disk - and the run fails on the names its outputs wrote: an object under '
                         'a name that one usable RS_Name tag of its own did not give, one name for two objects, or '
                         'names that could not be judged')
        # NOTE: the fields are end_result_fields', the same as a `report` success carries - not
        # the pre-render refusal's `actors` (export names of the LEVEL's actors).
        outcome = "end_problems" if names.outcome == "problems" else "end_unavailable"
        _finish("actor_names_error", outcome=outcome, error=names.headline, **found, **frames)
        return
    _finish("success", **frames, **found)


# --- Actor names ---

def _audit_actor_names():
    """Ask the plugin for its audit of the open level's actor names, as an actor_names.Summary.

    Never raises: a plugin binary that has no such
    function, or a call that fails, is an outcome of its own — one warning in "report" mode,
    the end of the run in "refuse" mode.
    """
    library = getattr(unreal, "RsActorNameLibrary", None)
    audit = getattr(library, "audit_actor_names", None)
    if audit is None:
        return _actor_names.unavailable(
            "this plugin binary has no RsActorNameLibrary.audit_actor_names (a build of the plugin older than the check)")
    try:
        world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
        return _actor_names.summarize(_json.loads(audit(world, "exported", False)))
    except Exception as e:
        return _actor_names.unavailable(f"the audit failed: {e}")


def _judge_level_names(mode):
    """Run the check BEFORE the render: say what the level's audit found, and end a refused run.

    The run ends (`actor_names_error`) when `mode` refuses it. Returns (whether the run goes on,
    the Summary).
    NOTE: going on does not mean clean - a level whose only rows can be named in the play world
    alone ("deferred", owner's decision 2026-10-14) is warned and rendered, and the end of the
    render (_on_mrq_finished) judges what its recording wrote. Tests: tests/test_sequence_pure.py
    test_before_the_render_*.
    """
    names = _audit_actor_names()
    if names.quiet:
        unreal.log(names.quiet)
    for line in names.lines:
        unreal.log_warning(line)
    if _actor_names.should_refuse(mode, names):
        unreal.log_error('sequence_settings.actor_names is "refuse": the level is not rendered')
        _finish("actor_names_error", error=names.headline, actors=names.actors, outcome=names.outcome)
        return False, names
    return True, names


def _finish_build_only(mode, names):
    """Finish a --no-render run that built its sequence, as `build_only`.

    Under `refuse`, rows left to the end
    of the render (names.deferred) are said plainly - a run that renders would render this level and
    judge them only at its end, and this run judged nothing of them - and counted in the result
    (`actor_names_deferred`). Test: tests/test_sequence_pure.py test_build_only_under_refuse_*.
    """
    if mode == "refuse" and names.deferred:
        unreal.log_warning(
            'actor names: sequence_settings.actor_names is "refuse" and %d actor(s) of the level are named in the play '
            'world or not at all: a run that renders would render this level and judge them at the end of the render '
            '(and fail there if its recording wrote one unnamed); --no-render judged nothing of them' % names.deferred)
        _finish("build_only", actor_names_deferred=names.deferred)
        return
    _finish("build_only")


def _world_counters():
    """Read the plugin's counts of game worlds begun and ended in this process.

    (`RsActorNameLibrary.get_worlds_started()` / `get_worlds_ended()`), as `{"started", "ended"}` -
    or `{"error": reason}` when they cannot be read: a plugin binary without the functions, a call
    that fails. Never raises; actor_names.end_summary turns either into what the end of a render says.
    """
    library = getattr(unreal, "RsActorNameLibrary", None)
    started = getattr(library, "get_worlds_started", None)
    ended = getattr(library, "get_worlds_ended", None)
    if started is None or ended is None:
        return {"error": "this plugin binary has no RsActorNameLibrary.get_worlds_started / get_worlds_ended (a "
                         "build of the plugin older than the check)"}
    try:
        return {"started": started(), "ended": ended()}
    except Exception as e:
        return {"error": f"reading the plugin's counts of game worlds failed: {e}"}


def _ended_world_names(since):
    """Read the actor-name reports of the game worlds that ended after the `since`-th.

    (`RsActorNameLibrary.get_ended_world_actor_names(since)`), as a dict - or `{"error": reason}`
    when they cannot be read: no count to read from (the counters were not read before the render),
    a plugin binary without the function, a call that fails, JSON that does not parse. Never raises.
    """
    if not isinstance(since, int) or isinstance(since, bool):
        return {"error": "the plugin's counts of game worlds were not read before the render, so the reports of "
                         "the worlds that ended during it cannot be asked for"}
    library = getattr(unreal, "RsActorNameLibrary", None)
    read = getattr(library, "get_ended_world_actor_names", None)
    if read is None:
        return {"error": "this plugin binary has no RsActorNameLibrary.get_ended_world_actor_names (a build of the "
                         "plugin older than the check)"}
    try:
        record = _json.loads(read(since))
    except Exception as e:
        return {"error": f"reading the plugin's reports of the ended game worlds failed: {e}"}
    if not isinstance(record, dict):
        return {"error": "the plugin's reports of the ended game worlds are not a JSON object"}
    return record


# --- Level/Sequence Management ---

def load_level(level_path: str):
    """Load the specified level in the editor.

    NOTE: LevelEditorSubsystem.load_level warns-and-noops on a missing map yet still
    returns True (verified 2026-07-06 headless — 'Can't find file ...DOES_NOT_EXIST.umap'
    followed by a truthy return). So gate on the asset registry first, else a typo'd
    level_path silently renders whatever level happened to be open (review H4).

    Parameters
    ----------
    level_path : str
        The level's asset path ("/Game/Maps/MyMap").

    Returns
    -------
    bool
        True when it loaded; False (with an error logged) when no such asset exists or the load
        failed.
    """
    if not unreal.EditorAssetLibrary.does_asset_exist(level_path):
        unreal.log_error(f"Level asset does not exist: {level_path}")
        return False
    level_subsys = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    if level_subsys.load_level(level_path):
        unreal.log(f"Loaded level: {level_path}")
        return True
    unreal.log_error(f"Failed to load level: {level_path}")
    return False

def force_full_texture_mips():
    """Set never_stream on every texture the loaded level's materials use (in memory, never saved).

    So offline renders never sample mip-starved textures (see
    DEFAULT_RENDER_SETTINGS['force_full_texture_mips']).

    Walks actors -> primitive components -> material slots, collecting the base
    material's textures AND the instance-override chain — get_used_textures() on
    the base alone misses instance overrides.
    """
    mel = unreal.MaterialEditingLibrary
    seen = set()
    forced = 0

    def force(tex):
        nonlocal forced
        if tex is None or tex in seen:
            return
        seen.add(tex)
        try:
            if isinstance(tex, unreal.Texture2D) and not tex.get_editor_property('never_stream'):
                tex.set_editor_property('never_stream', True)
                forced += 1
        except Exception:
            pass

    def walk(mat):
        if mat is None:
            return
        try:
            for tex in mel.get_used_textures(mat.get_base_material()):
                force(tex)
        except Exception:
            pass
        mi = mat
        while isinstance(mi, unreal.MaterialInstance):
            try:
                for tpv in mi.get_editor_property('texture_parameter_values'):
                    force(tpv.get_editor_property('parameter_value'))
            except Exception:
                pass
            mi = mi.get_editor_property('parent')

    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors()
    for actor in actors:
        try:
            comps = actor.get_components_by_class(unreal.PrimitiveComponent)
        except Exception:
            continue
        for comp in comps:
            try:
                slots = comp.get_num_materials()
            except Exception:
                continue
            for i in range(slots):
                try:
                    walk(comp.get_material(i))
                except Exception:
                    pass
    unreal.log(f"force_full_texture_mips: {forced} texture(s) set never_stream "
               f"({len(seen)} seen) across {len(actors)} actors")


def force_landscape_lod0():
    """Pin landscape geometry at full detail (in memory, never saved).

    forced_lod=0 on every LandscapeComponent of an actor whose class name contains "Landscape",
    plus never_stream on every loaded texture in the terrain heightmap / weightmap LOD groups —
    landscape geometry is built FROM the heightmap texture, so a mip-starved
    heightmap renders as giant facets no LOD setting can fix. Heightmaps are not
    material parameters, so the material texture walk never reaches them.
    """
    forced = 0
    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors()
    for actor in actors:
        if "Landscape" not in actor.get_class().get_name():
            continue
        try:
            comps = actor.get_components_by_class(unreal.LandscapeComponent)
        except Exception:
            continue
        for comp in comps:
            try:
                comp.set_editor_property('forced_lod', 0)
                forced += 1
            except Exception:
                pass

    # Heightmaps/weightmaps are bare UPROPERTYs (not Python-readable via the
    # component), but they sit in dedicated texture LOD groups — find them by
    # iterating every loaded texture.
    terrain_groups = (unreal.TextureGroup.TEXTUREGROUP_TERRAIN_HEIGHTMAP,
                      unreal.TextureGroup.TEXTUREGROUP_TERRAIN_WEIGHTMAP)
    maps_forced = 0
    try:
        for tex in unreal.ObjectIterator(unreal.Texture2D):
            try:
                if tex.get_editor_property('lod_group') in terrain_groups \
                        and not tex.get_editor_property('never_stream'):
                    tex.set_editor_property('never_stream', True)
                    maps_forced += 1
            except Exception:
                pass
    except Exception as e:
        unreal.log_warning(f"force_landscape_lod0: texture iteration failed: {e}")
    unreal.log(f"force_landscape_lod0: forced_lod=0 on {forced} component(s), "
               f"never_stream on {maps_forced} heightmap/weightmap texture(s)")


SEQUENCE_TICK_RESOLUTION = 60000

# Asset metadata tag stamped on every sequence this tool creates. Overwrite
# safety (review M5) keys off it: assets WITHOUT the tag are treated as
# hand-authored and are never deleted unless the config forces it. Sequences
# generated before 2026-07-07 predate the tag — re-point the config, delete
# them once by hand, or set force_overwrite_sequence for one run.
SEQUENCE_GENERATED_TAG = "RenderAPI.Generated"


def _sequence_overwrite_action(exists, is_generated, force_overwrite):
    """Pure decision for create_sequence's collision handling (unit-tested).

    Returns 'create' (path free), 'replace' (safe or forced to delete), or
    'refuse' (existing asset is not ours and the config didn't force it).
    """
    if not exists:
        return 'create'
    if is_generated or force_overwrite:
        return 'replace'
    return 'refuse'


def create_sequence(sequence_path: str, length_seconds: float, fps: int, openSequence: bool = True,
                    force_overwrite: bool = False):
    """Create a new level sequence, its playback range the config's world time.

    Overwrite safety (review M5): an existing asset at `sequence_path` is
    replaced only if it carries the SEQUENCE_GENERATED_TAG metadata tag (i.e.
    this tool made it) or `force_overwrite` is True; otherwise the function
    logs the reason and returns None, leaving the asset untouched.

    Semantics:
        - `length_seconds` is the total GAME/WORLD time the sequence should simulate.
          Actors' GetDeltaSeconds accumulates to this value over the full render.
        - `fps` is the OUTPUT frame rate (frames written to disk per real second of
          playback of the rendered video).
        - Time dilation does NOT change the playback range: the timeline is
          built 1:1 with world time and the slomo track natively slows playback
          AND world ticking through dilated spans (verified on UE 5.7 legacy
          capture, 2026-06-12 — see dilation_map.py docstring). Rendered video
          length is dilation.expected_frames(fps) / fps, logged by run_from_json.

    Playback range: playback_end_frame(fps, length_seconds) display frames, `length_seconds * fps`
    rounded to a whole frame (== world time).
    Rendered frame count: dilation.expected_frames(fps) — one frame per step of v/fps world
    seconds across that range.

    Parameters
    ----------
    sequence_path : str
        The asset path of the sequence ("/Game/Seq/MySeq").
    length_seconds : float
        Total world time.
    fps : int
        Output frame rate; also the sequence's display rate.
    openSequence : bool
        Open the new sequence in the Sequencer editor.
    force_overwrite : bool
        Replace an existing asset at sequence_path that render_api did not create.

    Returns
    -------
    unreal.LevelSequence or None
        The saved sequence, tagged SEQUENCE_GENERATED_TAG; None (with an error logged) when an
        existing asset was refused or the asset could not be created.
    """
    package_path = "/".join(sequence_path.rsplit("/", 1)[:-1])
    name = sequence_path.rsplit("/", 1)[-1]

    exists = unreal.EditorAssetLibrary.does_asset_exist(sequence_path)
    is_generated = False
    if exists:
        existing_asset = unreal.EditorAssetLibrary.load_asset(sequence_path)
        is_generated = bool(existing_asset) and str(
            unreal.EditorAssetLibrary.get_metadata_tag(
                existing_asset, SEQUENCE_GENERATED_TAG)) == "true"

    action = _sequence_overwrite_action(exists, is_generated, force_overwrite)
    if action == 'refuse':
        unreal.log_error(
            f"Refusing to overwrite existing asset at {sequence_path}: it does not "
            f"carry the {SEQUENCE_GENERATED_TAG} tag, so it was not created by "
            f"render_api (hand-authored, or generated before the tag existed). "
            f"Point sequence_path elsewhere, delete the asset yourself, or set "
            f"sequence_settings.force_overwrite_sequence = true.")
        return None
    if action == 'replace':
        unreal.EditorAssetLibrary.delete_asset(sequence_path)
        unreal.log(f"Deleted existing {'render_api' if is_generated else 'FORCED (untagged)'} "
                   f"sequence: {sequence_path}")

    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    factory = unreal.LevelSequenceFactoryNew()
    sequence = asset_tools.create_asset(
        asset_name=name,
        package_path=package_path,
        asset_class=unreal.LevelSequence,
        factory=factory
    )

    if not sequence:
        unreal.log_error("Failed to create sequence")
        return None

    unreal.log(f"Created sequence: {sequence_path}")

    # TickResolution (internal time quantization) is independent of output fps.
    # DisplayRate is the nominal play rate (what the UI shows and what offline
    # capture uses to step the playhead). custom_frame_rate in render_sequence()
    # still overrides the output sample rate.
    sequence.set_tick_resolution(unreal.FrameRate(SEQUENCE_TICK_RESOLUTION, 1))
    sequence.set_display_rate(unreal.FrameRate(fps, 1))

    sequence.set_playback_start(0)
    # set_playback_end takes DISPLAY-RATE frames (display rate == output fps).
    # The playback range IS world time: the slomo track natively slows capture
    # playback through dilated spans, so the range must NOT be pre-compressed
    # (that double-applies dilation — verified empirically 2026-06-12).
    # The end is a whole frame (playback_end_frame), the same rule expected_frames counts to.
    sequence.set_playback_end(_dilation_map.playback_end_frame(fps, length_seconds))

    # Mark the asset as ours so future runs may replace it without ceremony
    # (and so create_sequence refuses to touch anything unmarked — review M5).
    unreal.EditorAssetLibrary.set_metadata_tag(
        sequence, SEQUENCE_GENERATED_TAG, "true")

    unreal.EditorAssetLibrary.save_asset(sequence_path)
    unreal.log(
        f"Sequence configured: {length_seconds}s game time, {fps}fps output "
        f"(rendered frame count = dilation.expected_frames(fps); see dilation plan)"
    )

    if openSequence:
        unreal.LevelSequenceEditorBlueprintLibrary.open_level_sequence(sequence)

    return sequence


# --- Rendering ---

def render_sequence_mrq(sequence_path: str, map_path: str, output_dir: str, fps: int, render_settings: dict):
    """Render using Movie Render Queue — the only render path.

    MRQ honors the time-dilation (slomo) track like the legacy capture did:
    verified 2026-07-06 by tests/manual/compare_dilation_parity.py (equal frame
    counts matching the harmonic-integral model, and per-frame whole-image
    temporal alignment at shift 0 across a 1.0->0.25->1.0 dilation curve).

    Queues one job (replacing this tool's earlier jobs, leaving others in the queue), configures
    it from render_settings, reads the plugin's game-world counters, and starts the PIE executor.
    It returns as the render starts: _on_mrq_finished judges and records the outcome.

    Parameters
    ----------
    sequence_path : str
        The sequence's asset path; its last segment names the frames.
    map_path : str
        The level's asset path.
    output_dir : str
        Where MRQ writes (resolve_output_path).
    fps : int
        Output frame rate.
    render_settings : dict
        DEFAULT_RENDER_SETTINGS updated with the config's `render_settings`; a key it lacks takes
        the default.
    """
    global _mrq_executor

    resolution = render_settings.get('resolution', DEFAULT_RENDER_SETTINGS['resolution'])
    overwrite = render_settings.get('overwrite_existing', DEFAULT_RENDER_SETTINGS['overwrite_existing'])
        
    subsystem = unreal.get_editor_subsystem(unreal.MoviePipelineQueueSubsystem)
    queue = subsystem.get_queue()

    # Remove only jobs this tool created on a previous run (tagged by comment),
    # rather than wiping the user's whole MRQ UI queue (review §5.1(c)).
    _RS_JOB_TAG = "RealisticSensors/render_api"
    existing = list(queue.get_jobs())
    removed = 0
    for j in existing:
        if j.comment == _RS_JOB_TAG:
            queue.delete_job(j)
            removed += 1
    if removed:
        unreal.log(f"Removed {removed} prior render_api job(s) from the MRQ queue")
    other = len(existing) - removed
    if other:
        unreal.log_warning(f"{other} non-render_api job(s) left in the MRQ queue untouched")

    # Create job
    job = queue.allocate_new_job(unreal.MoviePipelineExecutorJob)
    job.comment = _RS_JOB_TAG
    job.map = unreal.SoftObjectPath(map_path)
    job.sequence = unreal.SoftObjectPath(sequence_path)
    
    # Get or create config
    config = job.get_configuration()
    
    # --- Output Settings ---
    output_setting = config.find_or_add_setting_by_class(unreal.MoviePipelineOutputSetting)
    output_setting.output_directory = unreal.DirectoryPath(output_dir)
    # MRQ's {sequence_name} token resolves EMPTY in headless renders — frames
    # came out as hidden dotfiles ".0000.png". Bake the
    # literal asset name in instead of trusting token resolution.
    seq_name = str(sequence_path).rstrip('/').rsplit('/', 1)[-1].split('.')[0] or 'render'
    output_setting.file_name_format = f"{seq_name}.{{frame_number}}"
    output_setting.output_resolution = unreal.IntPoint(resolution[0], resolution[1])
    output_setting.use_custom_frame_rate = True
    output_setting.output_frame_rate = unreal.FrameRate(fps, 1)
    output_setting.override_existing_output = overwrite
    output_setting.zero_pad_frame_numbers = 4
    
    # --- Output format: PNG (default) or EXR ---
    fmt = str(render_settings.get('output_format',
                                  DEFAULT_RENDER_SETTINGS['output_format'])).lower()
    if fmt == 'exr':
        exr = config.find_or_add_setting_by_class(unreal.MoviePipelineImageSequenceOutput_EXR)
        exr.multilayer = bool(render_settings.get('exr_multilayer',
                                                  DEFAULT_RENDER_SETTINGS['exr_multilayer']))
        _comp = str(render_settings.get('exr_compression',
                                        DEFAULT_RENDER_SETTINGS['exr_compression'])).upper()
        _comp_enum = getattr(unreal.EXRCompressionFormat, _comp, None)
        if _comp_enum is not None:
            exr.compression = _comp_enum
        else:
            unreal.log_warning(f"Unknown exr_compression '{_comp}'; using MRQ default")
        unreal.log(f"MRQ output: EXR (multilayer={exr.multilayer}, compression={_comp})")
    else:
        config.find_or_add_setting_by_class(unreal.MoviePipelineImageSequenceOutput_PNG)
        unreal.log("MRQ output: PNG")

    # --- Deferred Rendering (main beauty pass) ---
    config.find_or_add_setting_by_class(unreal.MoviePipelineDeferredPassBase)

    # --- Anti-Aliasing / Quality (sample counts are config-driven) ---
    aa_setting = config.find_or_add_setting_by_class(unreal.MoviePipelineAntiAliasingSetting)
    aa_setting.spatial_sample_count = int(render_settings.get(
        'spatial_sample_count', DEFAULT_RENDER_SETTINGS['spatial_sample_count']))
    aa_setting.temporal_sample_count = int(render_settings.get(
        'temporal_sample_count', DEFAULT_RENDER_SETTINGS['temporal_sample_count']))
    aa_method = str(render_settings.get('aa_method',
                                        DEFAULT_RENDER_SETTINGS['aa_method'])).lower()
    if aa_method == 'project':
        aa_setting.override_anti_aliasing = False
        unreal.log("MRQ AA: project settings (no override)")
    else:
        method = getattr(unreal.AntiAliasingMethod,
                         _AA_METHOD_ATTR.get(aa_method, aa_method.upper()), None)
        if method is None:
            unreal.log_warning(f"Unknown aa_method '{aa_method}'; using temporal_aa")
            method = unreal.AntiAliasingMethod.AAM_TEMPORAL_AA
        aa_setting.override_anti_aliasing = True
        aa_setting.anti_aliasing_method = method
        unreal.log(f"MRQ AA: {method}")

    # --- Game Overrides (equivalent to the legacy cinematic_mode settings) ---
    if bool(render_settings.get('apply_game_overrides',
                                DEFAULT_RENDER_SETTINGS['apply_game_overrides'])):
        game_setting = config.find_or_add_setting_by_class(unreal.MoviePipelineGameOverrideSetting)
        game_setting.cinematic_quality_settings = True
        game_setting.disable_hlods = True      # was disable_hlo_ds
        game_setting.use_lod_zero = True
        game_setting.texture_streaming = unreal.MoviePipelineTextureStreamingMethod.DISABLED
    else:
        # Debug escape hatch: GameOverrideSetting also force-sets engine cvars
        # for the render window (r.PostProcessing.PropagateAlpha among them —
        # the 2026-07-06 sensor-alpha hunt), so dropping it removes that global state too.
        existing_go = config.find_setting_by_class(unreal.MoviePipelineGameOverrideSetting)
        if existing_go:
            config.remove_setting(existing_go)
        unreal.log("MRQ GameOverrides: disabled (apply_game_overrides=false)")

    # --- Alpha cvar (tri-state) --- the GameOverrideSetting forces
    # r.PostProcessing.PropagateAlpha globally while this cvar is true (engine
    # default), which is what turned sensor PNGs transparent.
    alpha_override = render_settings.get('mrq_alpha_output',
                                         DEFAULT_RENDER_SETTINGS['mrq_alpha_output'])
    if alpha_override is not None:
        _v = 1 if alpha_override else 0
        unreal.SystemLibrary.execute_console_command(
            None, f"MoviePipeline.AlphaOutputOverride {_v}")
        unreal.log(f"MRQ alpha: cvar MoviePipeline.AlphaOutputOverride={_v}")


    # --- High Res (optional, for tiled rendering beyond GPU limits) ---
    # highres = config.find_or_add_setting_by_class(unreal.MoviePipelineHighResSetting)
    # highres.tile_count = 2  # 2x2 tiles = 4x resolution
    
    # --- Render ---
    unreal.log(f"Starting MRQ render to: {output_dir} at {resolution[0]}x{resolution[1]}")
    
    # # PIE executor runs in editor, PythonHostExecutor for more control
    # executor = unreal.MoviePipelinePIEExecutor()
    # subsystem.render_queue_with_executor_instance(executor)
    
    # Create executor and keep it alive globally
    _mrq_executor = unreal.MoviePipelinePIEExecutor()
    _mrq_executor.on_executor_finished_delegate.add_callable_unique(_on_mrq_finished)

    # The plugin's counts of game worlds started and ended so far, just before the render:
    # _on_mrq_finished reads them again, and every report handed off since the "ended" count read
    # here is a world that ended during THIS render (actor_names.end_summary).
    global _WORLDS_BEFORE
    _WORLDS_BEFORE = _world_counters()
    
    # Start render (non-blocking - returns immediately)
    subsystem.render_queue_with_executor_instance(_mrq_executor)
    
    unreal.log("MRQ render started - will exit when complete")
    
# --- Main Entry Point ---

def _warn_if_dilation_exceeds_world_settings(dilation):
    """Warn when a dilation value lies outside the level's WorldSettings clamp.

    The engine clamps global time dilation to the level's WorldSettings
    [min_global_time_dilation, max_global_time_dilation] (defaults 0.0001/20)
    AT RUNTIME — an out-of-range slomo value renders with silently wrong world
    timing (the 942caf0 commit message hit the 20x cap). Warn loudly; raising
    the clamp is a level-side edit in WorldSettings.
    """
    lo, hi = 0.0001, 20.0
    try:
        world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
        ws = unreal.GameplayStatics.get_actor_of_class(world, unreal.WorldSettings)
        if ws:
            lo = float(ws.get_editor_property('min_global_time_dilation'))
            hi = float(ws.get_editor_property('max_global_time_dilation'))
    except Exception as e:  # property not exposed / no world yet — use defaults
        unreal.log(f"Could not read WorldSettings dilation clamps ({e}); "
                   f"assuming engine defaults [{lo}, {hi}]")
    # world_keys(): the timeline the render uses is world time (add_time_dilation_track writes these).
    for world_time, value, _interp in dilation.world_keys():
        if not (lo <= value <= hi):
            unreal.log_warning(
                f"time_dilation value {value} (at t={world_time:.3f}s on the timeline) is "
                f"outside the level's WorldSettings clamp [{lo}, {hi}] — the engine "
                f"will SILENTLY clamp it and the render's world timing will be wrong. "
                f"Raise Min/MaxGlobalTimeDilation in WorldSettings or change the value.")


def run_from_json(json_path: str, render: bool = False):
    """Run the full pipeline from a JSON config: build the sequence, then render it or finish.

    Loads the level, builds the sequence and its tracks, judges the level's actor names, then
    starts the render (render=True) or finishes as `build_only`. A missing level_path,
    sequence_path or level, a bad actor_names, an fps that is not a positive whole number, a refused overwrite or failed asset creation and an actor-names refusal end
    the run in _finish (config_error, build_error, actor_names_error) and return; so do a `context` that
    breaks validate_json.check_context (config_error) and a context key that cannot be built
    (keyframes.ContextBuildError: build_error). Errors raised by
    what it calls propagate: the config's read and parse, DilationMap.from_config's ValueError,
    keyframes' RsNameClashError and StrictVariableError, an engine call's; run as a script,
    __main__ records them as `crashed`.

    JSON structure:
        sequence_settings:
            level_path: Asset path to level (required)
            sequence_path: Asset path for sequence (required)
            output_dir: Output directory (supports /Game/, relative, absolute paths)
            length_seconds: Sequence duration (default: dilation_map.DEFAULT_LENGTH_SECONDS, 10.0)
            fps: Frame rate, a positive whole number (default: dilation_map.DEFAULT_FPS, 30)
            force_overwrite_sequence: bool (default: false) — allow replacing an
                asset at sequence_path that render_api did not create (untagged);
                without it such a collision is a build_error, asset untouched
            actor_names: 'report' | 'refuse' (default: 'report') — what to do
                about exported actors of the level that are not named by an
                RS_Name tag (actor_names.py): warn and render, or end the run
                before the render with status actor_names_error. Judged a
                second time when the render has ended, on what every output
                of the play world wrote (its report, handed off when the
                world ends): the actors the level created while it played,
                actors of the level named in the editor world and not in the
                play world (a child actor of a placed parent), and one name
                written for two live objects. 'refuse' then ends the run
                with actor_names_error, outcome end_problems or
                end_unavailable — AFTER the render, with what it wrote on
                disk. The result file carries the judgement under
                actor_names_end in both modes, and on a render_failed result
                too
            render_settings:
                resolution: [width, height] (default: [1920, 1080])
                overwrite_existing: bool (default: true)
                output_format: 'png' | 'exr' (default: 'png')
                aa_method: 'none'|'fxaa'|'temporal_aa'|'msaa'|'tsr'|'project'
                    (default: 'temporal_aa'; 'project' = no AA override)
                apply_game_overrides: bool (default: true; false drops the
                    MRQ GameOverrideSetting and its cvar forcing)
                mrq_alpha_output: true|false|null (default: null = engine
                    default; sets cvar MoviePipeline.AlphaOutputOverride)
        actors: List of actor configs
        camera_cuts: List of {time, camera} for camera cut track
        time_dilation: List of {time, value, interp} for time dilation track
        context: List of {time, values} for the context key spawnables (keyframes.add_context_keys)

    Parameters
    ----------
    json_path : str
        Filesystem path to the JSON config file.
    render : bool
        Render after creating the sequence.

    Returns
    -------
    None
        The outcome goes to the result file (_finish), at once or when the render has finished.
    """
    data = kf.load_animation_data(json_path)
    settings = data.get('sequence_settings', {})
    
    level_path = settings.get('level_path')
    sequence_path = settings.get('sequence_path')
    
    if not level_path:
        unreal.log_error("No level_path in JSON sequence_settings")
        _finish("config_error", error="no level_path")
        return
    if not sequence_path:
        unreal.log_error("No sequence_path in JSON sequence_settings")
        _finish("config_error", error="no sequence_path")
        return
    try:
        actor_names_mode = _actor_names.parse_mode(settings.get('actor_names'))
    except ValueError as e:
        unreal.log_error(str(e))
        _finish("config_error", error=str(e))
        return
    
    length_seconds = settings.get('length_seconds', _dilation_map.DEFAULT_LENGTH_SECONDS)
    fps = settings.get('fps', _dilation_map.DEFAULT_FPS)
    # No fractional frame rates: unreal.FrameRate's numerator is an integer, so 29.97 would render at 29
    # (UE 5.8 PyConversion.cpp NativizeSigned truncates a float) while the playback range and the frame count
    # used 29.97. validate_json.py refuses it too; this is for a run that skipped it (`py sequence.py`).
    if isinstance(fps, bool) or not isinstance(fps, (int, float)) or not fps > 0 or not float(fps).is_integer():
        error = f"sequence_settings.fps must be a positive whole number (no fractional frame rates), got {fps!r}"
        unreal.log_error(error)
        _finish("config_error", error=error)
        return
    fps = int(fps)      # 30.0 passes validate_json; everything below takes the int
    output_dir = resolve_output_path(settings.get('output_dir'), json_path)

    # Merge render settings with defaults
    render_settings = {**DEFAULT_RENDER_SETTINGS}
    if settings.get('render_settings'):
        render_settings.update(settings['render_settings'])

    unreal.log(f"Output directory resolved to: {output_dir}")

    # Validate the dilation curve and compute the render plan up front. All
    # `time` fields in the JSON — actor keyframes, variable keyframes, events,
    # camera cuts, and the dilation track's own keys — are GAME/WORLD time and
    # are written to the timeline 1:1: the slomo track natively slows capture
    # playback and world ticking through dilated spans (slomo-native model;
    # see dilation_map.py docstring — pre-compressing here double-applies
    # dilation, verified 2026-06-12).
    time_dilation_list = data.get('time_dilation')
    dilation = DilationMap.from_config(time_dilation_list, length_seconds)
    for line in dilation.notes:
        unreal.log(line)
    for line in dilation.warnings:
        unreal.log_warning(line)
    unreal.log("Time dilation plan:")
    for line in dilation.describe():
        unreal.log(line)
    played_world = _dilation_map.playback_end_frame(fps, length_seconds) / fps
    frames = dilation.expected_frames(fps)
    unreal.log(
        f"Expected render: {frames} frames @ {fps}fps = {frames / fps:.4f}s video "
        f"for {played_world:.4f}s world time ({length_seconds}s rounded to a whole frame)"
    )

    # The context's rules (RS ADR-0047), before the level is touched: validate_json.py ran them already
    # unless this is a run that skipped it (`py sequence.py`).
    context = data.get('context')
    context_errors, context_warnings = _validate_json.check_context(context, length_seconds)
    for line in context_warnings:
        unreal.log_warning(line)
    if context_errors:
        error = "context is invalid: " + "; ".join(context_errors)
        unreal.log_error(error)
        _finish("config_error", error=error)
        return

    if not load_level(level_path):
        _finish("config_error", error=f"level not found: {level_path}")
        return
    _warn_if_dilation_exceeds_world_settings(dilation)

    # Quality forcing must run right after level load — applied immediately before
    # the render it does NOT take effect (the landscape needs editor ticks between
    # the property change and PIE duplication to rebuild its render state; verified
    # empirically on ScenarioA: pre-build = detailed peak, pre-render = faceted).
    if render and render_settings.get('force_full_texture_mips',
                                      DEFAULT_RENDER_SETTINGS['force_full_texture_mips']):
        force_full_texture_mips()
    if render and render_settings.get('force_landscape_lod0',
                                      DEFAULT_RENDER_SETTINGS['force_landscape_lod0']):
        force_landscape_lod0()

    sequence = create_sequence(
        sequence_path, length_seconds, fps,
        force_overwrite=bool(settings.get('force_overwrite_sequence', False)))

    if sequence:
        actors_config = data.get('actors', [])
        camera_cuts = data.get('camera_cuts')

        # Opt-in: abort on an actor the level lacks, or a variable that won't set.
        # Off by default — a warning becoming fatal would break existing consumers.
        # Unattended batches should turn it on: a misspelled actor label otherwise
        # renders a scene that quietly disagrees with the config that produced it.
        kf.STRICT_VARIABLES = bool(data.get('strict_variables', False))
        if kf.STRICT_VARIABLES:
            unreal.log("strict_variables: missing actors/properties/event endpoints will ABORT this run")

        # Validate camera_cuts reference actors that exist in actors_config
        if camera_cuts:
            actor_names = {kf.to_dict(cfg).get('name') for cfg in actors_config if kf.to_dict(cfg).get('name')}
            for cut in camera_cuts:
                cut_dict = kf.to_dict(cut)
                camera_name = cut_dict.get('camera')
                if camera_name and camera_name not in actor_names:
                    unreal.log_warning(f"Camera '{camera_name}' in camera_cuts but not in actors array - will be skipped")

        # Keyframe times go to the timeline 1:1 (world time) — no conversion.
        actors, bindings_map = kf.populate_sequence(sequence, actors_config)

        # The context key spawnables (RS ADR-0047). A key actor that cannot be built as the ADR
        # requires stops the build: a render would carry a context other than the one declared.
        try:
            kf.add_context_keys(sequence, context)
        except kf.ContextBuildError as e:
            unreal.log_error(str(e))
            _finish("build_error", error=str(e))
            return

        # Add camera cut track
        if camera_cuts:
            kf.add_camera_cut_track(sequence, camera_cuts, bindings_map)

        # Add time dilation track — keys already converted to sequence time by
        # the map. Skipped when the config has no time_dilation (identity).
        if time_dilation_list:
            kf.add_time_dilation_track(sequence, dilation)
        
        unreal.LevelSequenceEditorBlueprintLibrary.refresh_current_level_sequence()
        unreal.EditorAssetLibrary.save_asset(sequence_path)

        # The level's actor names, by the plugin's own rules — AFTER populate_sequence, so
        # that the actors this config sequences already carry the name render_api gives them
        # for the run. What is left is the level's own: exported actors nobody named. Said
        # before a render and before a build-only run finishes; "refuse" ends the run here -
        # except on rows that only the play world can name, which the end of the render judges.
        goes_on, names = _judge_level_names(actor_names_mode)
        if not goes_on:
            return

        if render:
            global _EXPECTED_FRAMES, _ACTOR_NAMES_MODE
            _EXPECTED_FRAMES = {"frames_expected": dilation.expected_frames(fps)}
            # ...and the mode judges once more when the render has finished (_on_mrq_finished).
            _ACTOR_NAMES_MODE = actor_names_mode
            render_sequence_mrq(sequence_path, level_path, output_dir, fps, render_settings)
        else:
            # Build-only run (--no-render): a successfully built sequence is a success.
            _finish_build_only(actor_names_mode, names)
    else:
        _finish("build_error",
                error="create_sequence failed (see log — overwrite refusal on an "
                      "asset not created by render_api, or asset creation error)")


# --- Example Usage ---

if __name__ == "__main__":
    # CLI usage: sequence.py <config.json> [--render] [--result-file <path>]
    argv = sys.argv[1:]

    result_file = None
    if "--result-file" in argv:
        i = argv.index("--result-file")
        result_file = argv[i + 1]
        del argv[i:i + 2]
    _RESULT_FILE = result_file

    if not argv:
        unreal.log_error("sequence.py: no config path given")
        _finish("config_error", error="no config path")
    else:
        json_path = argv[0]
        render_flag = '--render' in argv
        try:
            run_from_json(json_path, render=render_flag)
        except Exception as e:
            unreal.log_error(f"run_from_json crashed: {e}")
            _finish("crashed", error=str(e))