# -*- coding: utf-8 -*-
"""Sequencer animation utilities for Unreal Engine: build a Level Sequence's actors and tracks.

Adds actors and transform keyframes to Level Sequences, with optional JSON input. Runs in the
editor's embedded Python (sequence.py imports it); the tests import it under a fake `unreal`.

Main functions:
    populate_sequence(sequence, actors_config) - Add actors/keyframes from Python dicts or dataclasses
    populate_sequence_from_json(sequence, json_path) - Add actors/keyframes from JSON file
    add_animated_actor(sequence, spawn=, keyframes=, name=, ...) - Single actor helper
    add_camera_cut_track(sequence, camera_cuts, bindings_map) - Add camera cuts
    add_time_dilation_track(sequence, dilation_map) - Add time dilation
    add_context_keys(sequence, context) - Add the context key spawnables (RS ADR-0047)

Dataclasses:
    Keyframe(time, location=, rotation=, scale=, interp=, tangent_in=, tangent_out=)
    SpawnConfig(actor_class, location=, rotation=)
    ActorConfig(keyframes=, name=, spawn=, variables=, variable_keyframes=, events=, tags=)
    Event(time, event)
    CameraCut(time, camera)
    TimeDilationKey(time, value=, interp=)

Actor config format (dict or ActorConfig):
    {
        'name': str,                    # Finds the level actor with this label; else names the spawned one
        'spawn': {                      # Or spawn new actor (also 'persistent', 'wire_to': README; 'lifetime': _apply_spawn_lifetime)
            'actor_class': str,         # Built-in name, or a mesh / Blueprint / class path
            'location': [x, y, z],
            'rotation': [x, y, z]       # As shown in editor (Roll, Pitch, Yaw)
        },
        'tags': [str, ...],             # Tags to add; 'RS_Track' is always added
        'variables': {                  # Initial values set before playback
            'MyFloat': 10.5,
            'MyBool': true,
            'ComponentLabel.Property': 42,
            'ComponentLabel.Struct.Field': 0.001,  # Struct sub-property (preserves other fields)
            'ExplicitType': {'type': 'float', 'value': 100},
            'MyStruct': {'Hours': 14, 'Minutes': 30, 'Seconds': 0}
        },
        'variable_keyframes': [         # Animated during sequence
            {'time': 0.0, 'MyFloat': 0.0, 'MyBool': true},
            {'time': 5.0, 'MyFloat': 100.0},
            {'time': 5.0, 'CineCameraComponent.CurrentFocalLength': 35.0}  # Component properties
        ],
        'events': [                     # Blueprint events called during sequence
            {'time': 0.0, 'event': 'Initialize'},
            {'time': 5.0, 'event': 'ComponentLabel.StartRecording'}  # Skipped, with a warning: not supported yet
        ],
        'keyframes': [
            {
                'time': float,          # World seconds
                'location': [x, y, z],  # Each of the three optional: omitted, it holds the previous keyframe's
                'rotation': [x, y, z],  # As shown in editor (Roll, Pitch, Yaw)
                'scale': [x, y, z],     # (before the first keyframe: the actor's own transform)
                'interp': str,          # 'linear' | 'cubic' | 'constant'
                'tangent_in': [...],    # Optional, 9 floats
                'tangent_out': [...]    # Optional, 9 floats
            }
        ]
    }

Built-in class shortcuts:
    StaticMeshActor, CineCameraActor, CameraActor, PointLight, SpotLight, DirectionalLight

Created on Fri Jan 16 08:08:21 2026

@author: Scott Greenwood
"""

from __future__ import annotations

import unreal
import json
import re
import validate_json as _validate_json
from dataclasses import dataclass, field, asdict
from typing import List, Tuple, Dict, Any

# --- Dataclasses ---

@dataclass
class SpawnConfig:
    """A spawn entry: what to spawn, and where.

    Attributes
    ----------
    actor_class : str
        A built-in shortcut (BUILTIN_CLASSES), or an asset or class path (resolve_asset_to_class).
    location : Tuple[float, float, float]
        Spawn location.
    rotation : Tuple[float, float, float]
        [Roll, Pitch, Yaw] as shown in the editor (make_rotator).
    """

    actor_class: str
    location: Tuple[float, float, float] = (0, 0, 0)
    rotation: Tuple[float, float, float] = (0, 0, 0)  # [X, Y, Z] as shown in editor


@dataclass
class Keyframe:
    """One transform keyframe; a None field is held from the previous keyframe (resolve_keyframe_values).

    Attributes
    ----------
    time : float
        World time, seconds.
    location : Tuple[float, float, float]
        Location, or None.
    rotation : Tuple[float, float, float]
        [Roll, Pitch, Yaw] as shown in the editor, or None.
    scale : Tuple[float, float, float]
        Scale, or None.
    interp : str
        'linear' | 'cubic' | 'constant': the curve leaving this key.
    tangent_in : Tuple[float, ...]
        9 arrive tangents, one per transform channel, or None.
    tangent_out : Tuple[float, ...]
        9 leave tangents, or None.
    """

    time: float
    location: Tuple[float, float, float] = None
    rotation: Tuple[float, float, float] = None  # [X, Y, Z] as shown in editor
    scale: Tuple[float, float, float] = None
    interp: str = 'cubic'
    tangent_in: Tuple[float, ...] = None
    tangent_out: Tuple[float, ...] = None


@dataclass
class Event:
    """A Blueprint event called at a time (add_event_track).

    Attributes
    ----------
    time : float
        World time, seconds.
    event : str
        The actor's function to call; a "ComponentLabel.FunctionName" is skipped with a warning.
    """

    time: float
    event: str  # "FunctionName" ("ComponentLabel.FunctionName" is not supported yet)


@dataclass
class CameraCut:
    """A cut to a camera at a time (add_camera_cut_track).

    Attributes
    ----------
    time : float
        World time, seconds.
    camera : str
        The `name` of the camera's actor entry in the same config.
    """

    time: float
    camera: str  # the `name` of an actor entry in the same config (bindings_map's key)


@dataclass
class TimeDilationKey:
    """A time dilation key, as DilationMap.from_config reads one.

    Attributes
    ----------
    time : float
        World time, seconds.
    value : float
        Dilation, > 0.
    interp : str
        'constant' | 'linear' (the segment leaving this key); 'constant' by default, as
        DilationMap.from_config reads a key without one.
    """

    time: float
    value: float = 1.0
    interp: str = 'constant'


@dataclass
class ActorConfig:
    """One actor entry of a config, as a dataclass (populate_sequence takes it or the dict).

    Attributes
    ----------
    keyframes : List[Keyframe]
        Transform keyframes.
    name : str
        The level actor's label to find, else the spawned actor's label; sanitized (rs_name_value), its RS_Name.
    spawn : SpawnConfig
        What to spawn when no actor has that label, or None.
    variables : Dict[str, Any]
        Initial property values (apply_initial_variables), or None.
    variable_keyframes : List[Dict[str, Any]]
        Animated property values (add_variable_tracks), or None.
    events : List[Event]
        Blueprint events (add_event_track), or None.
    tags : List[str]
        Tags to add, or None for ['RS_Track'] (RS_Track is always added).
    """

    keyframes: List[Keyframe] = field(default_factory=list)
    name: str = None
    spawn: SpawnConfig = None
    variables: Dict[str, Any] = None
    variable_keyframes: List[Dict[str, Any]] = None
    events: List[Event] = None
    tags: List[str] = None


# --- Constants ---

BUILTIN_CLASSES = {
    'StaticMeshActor': unreal.StaticMeshActor,
    'CineCameraActor': unreal.CineCameraActor,
    'CameraActor': unreal.CameraActor,
    'PointLight': unreal.PointLight,
    'SpotLight': unreal.SpotLight,
    'DirectionalLight': unreal.DirectionalLight,
}


# --- Helpers ---

def world_time_to_frame(time_seconds: float, tick_resolution: unreal.FrameRate):
    """Convert a world/game time (as authored in the render-config JSON) to a sequence FrameNumber.

    Author intent: all `time` fields in the JSON (transform keyframes, variable
    keyframes, events, camera cuts) are GAME/WORLD time — i.e. what actors
    experience via GetDeltaSeconds.

    Times go to the timeline 1:1 (slomo-native model, see dilation_map.py):
    MRQ respects the slomo track (parity-verified 2026-07-06, matching the
    legacy capture verified 2026-06-12), so the timeline IS world time and any
    extra world→sequence conversion here would double-apply dilation.

    Parameters
    ----------
    time_seconds : float
        World time, seconds.
    tick_resolution : unreal.FrameRate
        The sequence's tick resolution.

    Returns
    -------
    unreal.FrameNumber
        The time in ticks, rounded to the nearest (world_time_to_ticks).
    """
    return unreal.FrameNumber(world_time_to_ticks(time_seconds, tick_resolution))


def world_time_to_ticks(time_seconds: float, tick_resolution: Any):
    """Convert a world time to a whole number of sequence ticks: world_time_to_frame's number.

    Parameters
    ----------
    time_seconds : float
        World time, seconds.
    tick_resolution : Any
        The sequence's tick resolution: anything with `numerator` and `denominator`
        (an unreal.FrameRate in the editor).

    Returns
    -------
    int
        The time in ticks, rounded to the nearest.
    """
    sequence_seconds = float(time_seconds)
    return int(round(sequence_seconds * tick_resolution.numerator / tick_resolution.denominator))


def to_dict(obj: Any):
    """Convert a dataclass or dict to a dict, dropping None values at every depth.

    Parameters
    ----------
    obj : Any
        A dataclass, a dict, a list, or anything else.

    Returns
    -------
    Any
        A dataclass or dict as a dict without its None values, a list with each item converted;
        any other value unchanged.
    """
    if hasattr(obj, '__dataclass_fields__'):
        d = asdict(obj)
    else:
        d = obj
    
    # Recursively filter None values
    if isinstance(d, dict):
        return {k: to_dict(v) for k, v in d.items() if v is not None}
    elif isinstance(d, list):
        return [to_dict(item) for item in d]
    return d


def load_animation_data(json_path: str):
    """Load animation data from a JSON file.

    Parameters
    ----------
    json_path : str
        The config file.

    Returns
    -------
    Any
        The parsed JSON: a dict for a config.
    """
    # NOTE: no `encoding` is needed in the editor: UE 5.8 starts its Python in UTF-8 mode
    # (PythonScriptPlugin.cpp:1148, `PreConfig.utf8_mode = 1`), so this reads UTF-8 as validate_json.py does.
    with open(json_path, 'r') as f:
        return json.load(f)


def find_actor_by_label(label: str):
    """Find an existing actor in the level by its label.

    Parameters
    ----------
    label : str
        The actor's label, compared exactly.

    Returns
    -------
    unreal.Actor or None
        The first level actor with that label, or None.
    """
    actor_subsys = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    all_actors = actor_subsys.get_all_level_actors()
    
    for actor in all_actors:
        if actor.get_actor_label() == label:
            return actor
    return None


def resolve_asset_to_class(class_ref: str):
    """Resolve an asset path or class name to an actor class and optional asset.

    Tried in order: a BUILTIN_CLASSES shortcut; the asset (and, for a path without a '.', the
    path plus '.<last segment>'); the class (a Blueprint `_C` path). A StaticMesh or SkeletalMesh
    asset gives its mesh actor class and the mesh; a Blueprint its generated class.

    Parameters
    ----------
    class_ref : str
        A shortcut name, or an asset or class path.

    Returns
    -------
    tuple
        (actor_class, asset_to_assign); asset_to_assign is None except for a mesh. (None, None),
        with an error logged, when nothing loads, a Blueprint has no generated class, or the
        asset is of another type.
    """
    # Check if it's a built-in shorthand first
    if class_ref in BUILTIN_CLASSES:
        return BUILTIN_CLASSES[class_ref], None
    
    # Try to load the asset and detect its type
    asset = unreal.load_asset(class_ref)
    
    # If failed, try appending asset name (for paths like /Engine/BasicShapes/Cube -> /Engine/BasicShapes/Cube.Cube)
    if asset is None and '.' not in class_ref:
        asset_name = class_ref.rsplit('/', 1)[-1]
        full_path = f"{class_ref}.{asset_name}"
        asset = unreal.load_asset(full_path)
        
    if asset is None:
        # Maybe it's a Blueprint class path with _C suffix
        actor_class = unreal.load_class(None, class_ref)
        if actor_class:
            return actor_class, None
        unreal.log_error(f"Could not load asset or class: {class_ref}")
        return None, None
    
    # Detect asset type
    if isinstance(asset, unreal.StaticMesh):
        return unreal.StaticMeshActor, asset
    
    elif isinstance(asset, unreal.SkeletalMesh):
        return unreal.SkeletalMeshActor, asset
    
    elif isinstance(asset, unreal.Blueprint):
        bp_class = asset.generated_class()
        if bp_class:
            return bp_class, None
        unreal.log_error(f"Blueprint has no generated class: {class_ref}")
        return None, None
    
    else:
        unreal.log_error(f"Unsupported asset type: {type(asset).__name__} for {class_ref}")
        return None, None


def make_rotator(rotation: List[float] | Tuple[float, ...]):
    """Build an unreal.Rotator from a config rotation, [Roll, Pitch, Yaw] (editor display order — README).

    KEYWORD args on purpose: the C++ FRotator constructor is (Pitch, Yaw, Roll)
    but the Python unreal.Rotator initializer is (roll, pitch, yaw) — probe-
    verified 2026-07-06 on UE 5.7: Rotator(1,2,3) -> roll=1 pitch=2 yaw=3.
    The old positional call passed C++ order into the Python init, scrambling
    all three axes for any nonzero spawn rotation (review M3).

    Parameters
    ----------
    rotation : List[float] | Tuple[float, ...]
        [Roll, Pitch, Yaw], degrees.

    Returns
    -------
    unreal.Rotator
        The rotator.
    """
    return unreal.Rotator(roll=rotation[0], pitch=rotation[1], yaw=rotation[2])


def spawn_actor(spawn_config: Dict[str, Any]):
    """Spawn a new actor from a spawn config dict, auto-detecting the asset type.

    A mesh asset is assigned to the spawned actor's StaticMeshComponent / SkeletalMeshComponent.

    Parameters
    ----------
    spawn_config : Dict[str, Any]
        'actor_class' (or 'class'), and optional 'location' and 'rotation' (SpawnConfig).

    Returns
    -------
    unreal.Actor or None
        The spawned actor; None when no class is named or it cannot be resolved (an error is
        logged), or when the editor spawned nothing.
    """
    actor_subsys = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    
    class_ref = spawn_config.get('actor_class') or spawn_config.get('class')
    if not class_ref:
        unreal.log_error("spawn config missing 'actor_class' or 'class'")
        return None
    
    location = spawn_config.get('location', (0, 0, 0))
    rotation = spawn_config.get('rotation', (0, 0, 0))
    
    actor_class, asset = resolve_asset_to_class(class_ref)
    if not actor_class:
        return None
    
    rotator = make_rotator(rotation)
    
    actor = actor_subsys.spawn_actor_from_class(
        actor_class,
        unreal.Vector(*location),
        rotator
    )
    
    # Assign asset if needed
    if actor and asset:
        if isinstance(asset, unreal.StaticMesh):
            actor.get_component_by_class(unreal.StaticMeshComponent).set_static_mesh(asset)
        elif isinstance(asset, unreal.SkeletalMesh):
            actor.get_component_by_class(unreal.SkeletalMeshComponent).set_skeletal_mesh(asset)
    
    return actor


# The RS_ identity tag KEY, either separator (ADR-0024, owner decision 2026-09-01).
# Mirrors FSensorExportUtils::GetRsTagKey; matched against a STRIPPED string because
# the C++ splitter trims before matching.
_RS_NAME_KEY = re.compile(r"rs_name[=:]", re.IGNORECASE)


# FSensorExportUtils::SanitizePathName, mirrored (test_rs_name_stamp.py pins the C++ cases).
_UNSAFE_PATH_CHARS = set(' /\\:*?"<>|')
_DEVICE_NAMES = {"CON", "PRN", "AUX", "NUL"} | {f"{p}{d}" for p in ("COM", "LPT") for d in "123456789"}


def sanitize_path_name(name: str):
    """One safe folder segment: the plugin's SanitizePathName rule, character for character.

    Separators, space, Windows-forbidden and control characters become '_'; trailing dots
    become '_'; a Windows device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9, any case, with or
    without an extension) gets a leading '_'. Never empty.

    Parameters
    ----------
    name : str
        The name.

    Returns
    -------
    str
        The safe segment.
    """
    clean = "".join("_" if (ord(c) < 0x20 or ord(c) == 0x7F or c in _UNSAFE_PATH_CHARS) else c for c in name)
    if not clean:
        return "_"
    stripped = clean.rstrip(".")
    clean = stripped + "_" * (len(clean) - len(stripped))
    if clean.split(".", 1)[0].upper() in _DEVICE_NAMES:
        clean = "_" + clean
    return clean


def rs_name_value(name: str):
    """Return the RS_Name value render_api stamps for an actor named `name`.

    The plugin REFUSES an RS_Name that is not a safe folder name: it names the actor's folder
    but was also used raw for selection and the thermal level key, so one actor had two names.
    A render_api name is often an editor label with spaces, so stamp its sanitized form
    ("Main Camera" -> "Main_Camera") and say so once; wiring uses the same value
    (_apply_spawn_wiring), so folder, TrackedActors name and sequencer wire agree.

    Parameters
    ----------
    name : str
        The config's actor name.

    Returns
    -------
    str
        sanitize_path_name(name); a warning is logged when it differs from `name`.
    """
    clean = sanitize_path_name(name)
    if clean != name:
        unreal.log_warning(
            f"render_api: actor name '{name}' is not a safe folder name; its RS_Name is stamped "
            f"as '{clean}' (its folder, TrackedActors name and wire target)")
    return clean


class RsNameClashError(ValueError):
    """Two actors would carry one RS_Name value (after sanitizing, compared case-insensitively)."""


def _rs_name_values(actor):
    """Return the RS_Name values an actor's tags carry (either separator, key case-insensitive)."""
    out = []
    for t in actor.tags:
        t = str(t).strip()
        if _RS_NAME_KEY.match(t):
            out.append(re.split(r"[=:]", t, maxsplit=1)[1].strip())
    return out


def check_config_rs_names(names: List[str | None]):
    """Refuse a config whose actor names sanitize to ONE RS_Name value.

    "Drone A", "Drone_A" and "Drone:A" all stamp Drone_A, and the plugin's wire resolution
    (FindWireTarget) and folders compare case-insensitively — two such actors would share a
    folder and a wire would bind whichever came first.

    Parameters
    ----------
    names : List[str | None]
        The config's actor names; an empty or None name is passed over.

    Raises
    ------
    RsNameClashError
        If two names sanitize to one value, compared case-insensitively (an error is logged too).
    """
    seen = {}
    for name in names:
        if not name:
            continue
        seen.setdefault(sanitize_path_name(name).lower(), []).append(name)
    clashes = {k: v for k, v in seen.items() if len(v) > 1}
    if clashes:
        detail = "; ".join(f"{v} -> {sanitize_path_name(v[0])}" for v in clashes.values())
        unreal.log_error(f"render_api: actor names collide as RS_Name: {detail}")
        raise RsNameClashError(f"actor names collide once sanitized to an RS_Name (case-insensitive): {detail}; "
                               f"rename one")


def check_rs_name_free(value: str, actor: unreal.Actor, level_actors: List[unreal.Actor]):
    """Refuse to stamp RS_Name `value` on `actor` when ANOTHER actor already carries it.

    Compared case-insensitively, as FindWireTarget matches.

    Parameters
    ----------
    value : str
        The RS_Name value to stamp.
    actor : unreal.Actor
        The actor it is for; its own tags are not compared.
    level_actors : List[unreal.Actor]
        The level's actors.

    Raises
    ------
    RsNameClashError
        If another actor's tags carry `value` (an error is logged too).
    """
    for other in level_actors:
        if other is actor:
            continue
        if any(v.lower() == value.lower() for v in _rs_name_values(other)):
            label = other.get_actor_label()
            unreal.log_error(f"render_api: RS_Name '{value}' is already carried by actor '{label}'")
            raise RsNameClashError(f"RS_Name '{value}' is already carried by actor '{label}' — two actors "
                                   f"would share one folder and wire target; rename one")


def _stamp_rs_name(actor, name, tags):
    """Stamp the sanitized RS_Name (refusing a clash with another level actor), then the tags."""
    value = rs_name_value(name)
    actor_subsys = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    check_rs_name_free(value, actor, actor_subsys.get_all_level_actors())
    apply_tags(actor, [f"RS_Name:{value}"] + tags)


def apply_tags(actor: unreal.Actor | None, tags: List[str] | None):
    """Add tags to an actor.

    Skips exact duplicates, and dedupes RS_Name by KEY rather than by string: an actor
    hand-tagged `RS_Name=Foo` must NOT also receive `RS_Name:<label>`. Two RS_Name tags
    are two identity claims for one actor, and every reader takes the FIRST match — so
    which one wins would come down to tag order. The engine reads either separator, so
    an exact-string dedupe could not see the collision.

    Parameters
    ----------
    actor : unreal.Actor | None
        The actor; None does nothing.
    tags : List[str] | None
        The tags to add, in order; None or empty does nothing.

    Returns
    -------
    None
        The tags are appended to actor.tags.
    """
    if not actor or not tags:
        return
    existing = [str(t) for t in actor.tags]
    has_rs_name = any(_RS_NAME_KEY.match(t.strip()) for t in existing)
    for tag in tags:
        if tag in existing:
            continue
        if _RS_NAME_KEY.match(str(tag).strip()):
            if has_rs_name:
                unreal.log_warning(
                    f"apply_tags: actor already carries an RS_Name tag "
                    f"({[t for t in existing if _RS_NAME_KEY.match(t.strip())]}); "
                    f"skipping '{tag}' rather than adding a second identity")
                continue
            has_rs_name = True
        actor.tags.append(tag)
        existing.append(str(tag))


# Keys beginning with "." are RESERVED for this tool (`.comment` free-text notes,
# `.struct` marker) and are never passed to the engine.
#
# The dot is the one character Unreal forbids in EVERY name that can occupy a key
# position here. Verified against UE 5.7 engine source:
#   Blueprint variables  -- #define UE_BLUEPRINT_INVALID_NAME_CHARACTERS TEXT(".")
#                           Editor/UnrealEd/Public/Kismet2/Kismet2NameValidators.h:14
#   object/component     -- INVALID_OBJECTNAME_CHARACTERS excludes "."
#                           Runtime/Core/Public/UObject/NameTypes.h:179
#   struct fields        -- FName::IsValidXName(NameBase, INVALID_OBJECTNAME_CHARACTERS)
#                           Editor/UnrealEd/Private/Kismet2/StructureEditorUtils.cpp:242
# The dot is also this config's own Component.Property separator, so a leading dot
# can never start a valid path either (the first segment would be empty). Hence a
# "."-prefix reserves a whole namespace that provably cannot collide.
#
# Do NOT reserve an "_" prefix instead: an underscore is LEGAL in those names, so
# the rule would silently drop a real property called `_DebugScale` -- no track,
# no warning. See test_underscore_named_variable_still_reaches_the_engine.
#
# The skips below are NOT dead code, though a leading-dot key in `variables` /
# `variable_keyframes` also happens to fail the Component.Property split. Struct
# dicts have no such accident: unskipped, `.comment` leaks into the struct text as
# `(.comment="note",Hours=14)` and import_text drops the whole assignment.
COMMENT_KEY = '.comment'


def is_reserved_key(key: Any):
    """Tell whether a key is tool-reserved: anything with a leading dot (see above).

    Parameters
    ----------
    key : Any
        A config key.

    Returns
    -------
    bool
        True for a str that starts with '.'.
    """
    return isinstance(key, str) and key.startswith('.')


# --- Struct Handling Helpers ---

def dict_to_struct_text(d: Dict[str, Any]):
    """Convert a dict to Unreal struct text format: (Key=Value,Key2=Value2).

    Reserved keys are left out; a str value is quoted, a dict value nested, anything else
    written with str() (a bool as True / False).

    Parameters
    ----------
    d : Dict[str, Any]
        Field name -> value.

    Returns
    -------
    str
        The struct text.
    """
    parts = []
    for k, v in d.items():
        if is_reserved_key(k):
            continue  # `.struct` marker, `.comment` note, etc.
        if isinstance(v, bool):
            parts.append(f"{k}={v}")
        elif isinstance(v, str):
            parts.append(f'{k}="{v}"')
        elif isinstance(v, dict):
            parts.append(f"{k}={dict_to_struct_text(v)}")
        else:
            parts.append(f"{k}={v}")
    return "(" + ",".join(parts) + ")"


def is_explicit_type(value: Any):
    """Tell whether a value is in explicit type format: {"type": "float", "value": 100}.

    Reserved keys are ignored. An actor reference ({"type": "actor", ...}) has this format too.

    Parameters
    ----------
    value : Any
        A config value.

    Returns
    -------
    bool
        True for a dict whose keys, reserved ones aside, are exactly 'type' and 'value'.
    """
    if not isinstance(value, dict):
        return False
    keys = {k for k in value if not is_reserved_key(k)}
    return keys == {'type', 'value'}


def is_struct_dict(value: Any):
    """Tell whether a value is treated as a struct dict.

    Parameters
    ----------
    value : Any
        A config value.

    Returns
    -------
    bool
        True for a dict that is not in explicit type format.
    """
    if not isinstance(value, dict):
        return False
    if is_explicit_type(value):
        return False
    return True


def try_set_struct_from_dict(target: unreal.Object, prop_name: str, value_dict: Dict[str, Any]):
    """Set a struct property from a dict through import_text, keeping the fields the dict leaves out.

    Parameters
    ----------
    target : unreal.Object
        The object that holds the property.
    prop_name : str
        The struct property.
    value_dict : Dict[str, Any]
        Field name -> value (dict_to_struct_text).

    Returns
    -------
    bool
        True once import_text and set_editor_property ran without raising; False when the value
        has no import_text or a step raised (a warning is logged).
    """
    try:
        current = target.get_editor_property(prop_name)
        if not hasattr(current, 'import_text'):
            return False
        
        current.import_text(dict_to_struct_text(value_dict))
        target.set_editor_property(prop_name, current)
        return True
    except Exception as e:
        unreal.log_warning(f"Struct assignment failed for '{prop_name}': {e}")
        return False


def try_set_struct_field(target: unreal.Object, struct_name: str, field_name: str, value: Any):
    """Set a single field on a struct property via get-modify-set, keeping its other fields.

    A number is set as a float, and as an int when the float is refused.

    Parameters
    ----------
    target : unreal.Object
        The object that holds the struct property.
    struct_name : str
        The struct property.
    field_name : str
        The field.
    value : Any
        The value.

    Returns
    -------
    bool
        True when set; False when a step raised (a warning is logged).
    """
    try:
        struct_val = target.get_editor_property(struct_name)
        
        if isinstance(value, bool):
            struct_val.set_editor_property(field_name, value)
        elif isinstance(value, (int, float)):
            try:
                struct_val.set_editor_property(field_name, float(value))
            except Exception:
                struct_val.set_editor_property(field_name, int(value))
        else:
            struct_val.set_editor_property(field_name, value)
        
        target.set_editor_property(struct_name, struct_val)
        return True
    except Exception as e:
        unreal.log_warning(f"Struct field set failed for '{struct_name}.{field_name}': {e}")
        return False


# --- Variable/Event Helpers ---

def find_component_by_label(actor: unreal.Actor, label: str):
    """Find a component on an actor by its name.

    Parameters
    ----------
    actor : unreal.Actor
        The actor.
    label : str
        The component's object name (get_name()), compared exactly.

    Returns
    -------
    unreal.ActorComponent or None
        The first component with that name, or None.
    """
    components = actor.get_components_by_class(unreal.ActorComponent)
    for comp in components:
        # Try get_name() which returns the component's name/label
        if comp.get_name() == label:
            return comp
    return None


def find_component_by_class_name(actor: unreal.Actor, class_name: str):
    """Find a component on an actor by class name.

    For 'CineCameraComponent' the actor's get_cine_camera_component() is tried first (an actor
    without it falls through). Otherwise the first component whose class name is `class_name`.

    Parameters
    ----------
    actor : unreal.Actor
        The actor.
    class_name : str
        The component class's name, e.g. 'CineCameraComponent'.

    Returns
    -------
    unreal.ActorComponent or None
        The component, or None.
    """
    # Special case for CineCameraComponent - use dedicated getter if available
    if class_name == 'CineCameraComponent':
        try:
            return actor.get_cine_camera_component()
        except Exception:
            pass
    
    # Try to find by class name
    components = actor.get_components_by_class(unreal.ActorComponent)
    for comp in components:
        comp_class_name = comp.get_class().get_name()
        if comp_class_name == class_name:
            return comp
    
    return None


def resolve_property_target(actor: unreal.Actor, path: str):
    """Parse dot notation to find the target object and property name.

    The path splits at its FIRST dot: "Comp.Struct.Field" is component "Comp", property
    "Struct.Field". The component is found by name (find_component_by_label), else by class
    name (find_component_by_class_name).

    Parameters
    ----------
    actor : unreal.Actor
        The actor to search.
    path : str
        "PropertyName", or "ComponentName.PropertyName" where ComponentName is the component's
        name ("StaticMeshComponent0") or class name ("CineCameraComponent").

    Returns
    -------
    tuple
        (target_object, property_name): the actor itself for a path without a dot; (None, None),
        with a warning logged, when the component is not found.
    """
    if '.' in path:
        parts = path.split('.', 1)
        component_ref = parts[0]
        
        # First try by label
        component = find_component_by_label(actor, component_ref)
        
        # If not found, try by class name
        if component is None:
            component = find_component_by_class_name(actor, component_ref)
        
        if component is None:
            unreal.log_warning(f"Component '{component_ref}' not found on {actor.get_actor_label()}")
            return None, None
        return component, parts[1]
    else:
        return actor, path


def is_actor_ref(value: Any):
    """{"type": "actor", "value": "<actor label>"} — an OBJECT REFERENCE value.

    Object properties (e.g. BP_SplinePath.ActorToMove) cannot be set from JSON
    literals; this explicit type resolves a LABEL to the live actor at apply
    time. Works for actors spawned by the same config: spawns happen per actor
    entry, in config order, before later entries' variables are applied — so
    put the spawned vehicle BEFORE the path that points at it.
    Initial `variables` only; object refs cannot be keyframed.

    Parameters
    ----------
    value : Any
        A config value.

    Returns
    -------
    bool
        True for a dict whose 'type' is 'actor', in any case.
    """
    return isinstance(value, dict) and str(value.get('type', '')).lower() == 'actor'


def resolve_actor_ref(label: str):
    """Find a level actor (placed or previously spawned) by its actor label.

    Parameters
    ----------
    label : str
        The label, compared exactly.

    Returns
    -------
    unreal.Actor or None
        The first level actor with that label, or None.
    """
    for a in unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors():
        if a.get_actor_label() == label:
            return a
    return None


def parse_variable_value(value: Any):
    """Parse a variable value, handling both inferred and explicit types.

    Explicit types: 'float', 'bool', 'str' / 'string', and 'asset' (the asset is loaded; an empty
    path is (None, 'asset'), and one that does not load goes through _fail, which under
    strict_variables raises StrictVariableError and otherwise warns and gives (None, 'asset')).
    Another explicit type is a str, with a warning. Inferred: a bool, a number (as a float), a
    str; anything else becomes a str, with a warning. An explicit 'float' value float() refuses
    raises float()'s ValueError or TypeError.

    Parameters
    ----------
    value : Any
        A raw value (number, bool, str) or a dict with 'type' and 'value'.

    Returns
    -------
    tuple
        (parsed_value, type_string), type_string one of 'float', 'bool', 'str', 'asset'.
    """
    # Explicit type specification
    if is_explicit_type(value):
        type_str = value['type'].lower()
        raw_value = value['value']
        if type_str == 'float':
            return float(raw_value), 'float'
        elif type_str == 'bool':
            return bool(raw_value), 'bool'
        elif type_str in ('str', 'string'):
            return str(raw_value), 'str'
        elif type_str == 'asset':
            # Object-reference property (e.g. VolumetricCloud.Material, a
            # TSoftObjectPtr): load the asset so set_editor_property receives a
            # UObject -- a path STRING TypeErrors at nativization. Twin of the
            # asset branch in the plugin's rs_property_paths.parse_variable_value;
            # the two copies diverged once (2026-07-14: this one lacked 'asset',
            # str-coerced the value, and crashed the first cloud-material batch).
            # Under strict_variables an unloadable path ABORTS the run (the W004
            # rule: every config surface fails through the same gate); permissive
            # mode warns and sets None.
            path = str(raw_value).strip()
            if not path:
                return None, 'asset'
            obj = unreal.load_asset(path)
            if obj is None:
                _fail(f"asset '{path}' failed to load (parse_variable_value)")
            return obj, 'asset'
        else:
            unreal.log_warning(f"Unknown explicit type '{type_str}', treating as string")
            return str(raw_value), 'str'
    
    # Type inference - check bool BEFORE int/float since bool is subclass of int
    if isinstance(value, bool):
        return value, 'bool'
    elif isinstance(value, (int, float)):
        return float(value), 'float'
    elif isinstance(value, str):
        return value, 'str'
    else:
        unreal.log_warning(f"Cannot infer type for value {value}, treating as string")
        return str(value), 'str'


def get_current_property_value(target: unreal.Object, prop_name: str):
    """Get the current value of a property from an object.

    Parameters
    ----------
    target : unreal.Object
        The object.
    prop_name : str
        The property.

    Returns
    -------
    Any
        The value, or None (with a warning logged) when it cannot be read.
    """
    try:
        return target.get_editor_property(prop_name)
    except Exception as e:
        unreal.log_warning(f"Could not get property '{prop_name}': {e}")
        return None


# When true, an actor named in the config but absent from the level, or a variable that
# cannot be set on it, ABORTS the run instead of logging a warning and rendering anyway.
#
# Default off: this module is shared, and consumers rely on the permissive behaviour.
# Turn it on (config key `strict_variables: true`) for unattended batches, where a
# misspelled actor label silently produces a scene that does not match its label. A
# real instance: a hand-written config named "BP_ForkLift" while the level's labels are
# "BP_ForkLift_In" / "BP_ForkLift_Out". It matched nothing, warned once, and rendered.
STRICT_VARIABLES = False


class StrictVariableError(RuntimeError):
    """A config named something the level does not have, with strict_variables on."""


def _fail(message):
    """Abort under strict_variables; otherwise warn and carry on."""
    if STRICT_VARIABLES:
        unreal.log_error(message)
        raise StrictVariableError(message)
    unreal.log_warning(message)


def apply_initial_variables(actor: unreal.Actor, variables: Dict[str, Any] | None):
    """Apply initial variable values to an actor before sequence playback.

    Per path, reserved keys aside: a struct field ("Struct.Field" after the component) is set by
    try_set_struct_field; an actor reference by resolve_actor_ref; a struct dict by
    try_set_struct_from_dict; anything else is parsed (parse_variable_value) and set, an integral
    float retried as an int and as the property's enum. A path whose component is not found, a
    dict on a struct-field path, a struct field or struct dict that does not set, an unresolved
    actor reference and a value no attempt sets go through _fail, which under strict_variables
    raises StrictVariableError and otherwise warns.

    Parameters
    ----------
    actor : unreal.Actor
        The actor to modify.
    variables : Dict[str, Any] | None
        property_path -> value. Paths: "Property", "Component.Property",
        "Component.Struct.Field". Values: a struct as a dict ({"Hours": 14, "Minutes": 30}), an
        explicit type ({"type": "float", "value": 100}), an actor reference ({"type": "actor",
        "value": "<label>"}). None or empty does nothing.

    Returns
    -------
    None
        The values are set on the actor and its components.
    """
    if not variables:
        return
    
    for path, raw_value in variables.items():
        if is_reserved_key(path):
            continue
        target, prop_name = resolve_property_target(actor, path)
        if target is None:
            _fail(f"Failed to set '{path}' on {actor.get_actor_label()}: its component is not found")
            continue
        
        # Struct sub-property via dot: e.g., prop_name = "Config.LogEpsilon"
        if '.' in prop_name:
            struct_name, field_name = prop_name.split('.', 1)
            if is_struct_dict(raw_value):
                # A dict value on a struct-field path cannot be set
                _fail(f"Cannot use dict value with struct field path '{path}'")
                continue
            value, _ = parse_variable_value(raw_value)
            if try_set_struct_field(target, struct_name, field_name, value):
                unreal.log(f"Set {path} = {value} on {actor.get_actor_label()}")
            else:
                _fail(f"Failed to set struct field '{path}' on {actor.get_actor_label()}")
            continue
        
        # Actor references resolve by label at apply time (see is_actor_ref).
        if is_actor_ref(raw_value):
            label = str(raw_value.get('value', ''))
            ref = resolve_actor_ref(label)
            if ref is None:
                _fail(f"Actor reference {label!r} for '{path}' matches no actor in the "
                      f"level (is the spawn entry BEFORE this actor in the config?)")
                continue
            try:
                target.set_editor_property(prop_name, ref)
                unreal.log(f"Set {path} = actor:{label} on {actor.get_actor_label()}")
            except Exception as e:
                _fail(f"Failed to set actor reference '{path}' on {actor.get_actor_label()}: {e}")
            continue

        # Handle struct values FIRST (before parse_variable_value)
        if is_struct_dict(raw_value):
            if try_set_struct_from_dict(target, prop_name, raw_value):
                unreal.log(f"Set struct {path} on {actor.get_actor_label()}")
                continue
            # If struct assignment failed, fail and skip (don't fall through)
            _fail(f"Could not set struct property '{path}' on {actor.get_actor_label()}")
            continue
        
        value, _ = parse_variable_value(raw_value)
        
        try:
            target.set_editor_property(prop_name, value)
            unreal.log(f"Set {path} = {value} on {actor.get_actor_label()}")
        # NOTE: `e` IS used: the `else:` below reports it when no candidate was tried. ruff's F841
        # resolves that use to the later `e = e2` binding and calls this one unused; dropping
        # `as e` turns a float that is not integral into an UnboundLocalError there.
        except Exception as e:  # noqa: F841
            # Numbers parse to float, but int/byte/enum UPROPERTYs reject a float.
            # For integral values, retry as int (IntProperty), then as the enum value
            # (ByteProperty/enum needs unreal.<Enum>.cast(index), not an int) — so enum
            # indices set without callers needing an explicit type.
            candidates = []
            if isinstance(value, float) and value.is_integer():
                candidates.append(int(value))
                try:
                    candidates.append(type(target.get_editor_property(prop_name)).cast(int(value)))
                except Exception:
                    pass
            for cand in candidates:
                try:
                    target.set_editor_property(prop_name, cand)
                    unreal.log(f"Set {path} = {cand} on {actor.get_actor_label()}")
                    break
                except Exception as e2:
                    e = e2
            else:
                _fail(f"Failed to set property '{path}' on {actor.get_actor_label()}: {e}")


def get_track_class_for_type(type_str: str):
    """Get the appropriate MovieScene track class for a variable type.

    Parameters
    ----------
    type_str : str
        A parse_variable_value type string.

    Returns
    -------
    type or None
        MovieSceneFloatTrack, MovieSceneBoolTrack or MovieSceneStringTrack for 'float', 'bool',
        'str'; None for any other type.
    """
    if type_str == 'float':
        return unreal.MovieSceneFloatTrack
    elif type_str == 'bool':
        return unreal.MovieSceneBoolTrack
    elif type_str == 'str':
        return unreal.MovieSceneStringTrack
    return None


def add_variable_tracks(sequence: unreal.LevelSequence, binding: unreal.MovieSceneBindingProxy,
                        variable_keyframes: List[Dict[str, Any]] | None, actor: unreal.Actor):
    """Add property tracks for animated variables.

    One track per property path, its type taken from the path's first value; a component's
    property goes on a component binding under `binding`. A path with no key at time 0 gets one
    holding the property's current value. A keyframe's `.interp` ('constant' | 'linear' |
    'cubic', default cubic) sets its float keys' interpolation. Struct values cannot be
    interpolated: they get no track, and a warning. A step that fails is a warning; only
    parse_variable_value goes through _fail, for an 'asset' value that does not load.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        The LevelSequence.
    binding : unreal.MovieSceneBindingProxy
        The actor binding in the sequence.
    variable_keyframes : List[Dict[str, Any]] | None
        Dicts like {'time': 0.0, 'VarName': value, ...}, component properties included:
        {'time': 0.0, 'CineCameraComponent.CurrentFocalLength': 35.0}. None or empty does
        nothing.
    actor : unreal.Actor
        The actor (for resolving component paths and getting current values).

    Returns
    -------
    None
        The tracks are added to the sequence.
    """
    if not variable_keyframes:
        return
    
    # Collect all unique variable names and their types (from first occurrence)
    var_info = {}  # path -> (type_str, target, prop_name, is_struct)
    for kf in variable_keyframes:
        for key, value in kf.items():
            if key == 'time' or is_reserved_key(key):
                continue
            if key in var_info:
                continue
            
            target, prop_name = resolve_property_target(actor, key)
            if target is None:
                continue
            
            # Check if this is a struct property
            if is_struct_dict(value):
                try:
                    current = target.get_editor_property(prop_name)
                    if hasattr(current, 'import_text'):
                        var_info[key] = ('struct', target, prop_name, True)
                        continue
                except Exception:
                    pass
            
            _, type_str = parse_variable_value(value)
            var_info[key] = (type_str, target, prop_name, False)
    
    # Check which variables have keyframes at time 0
    has_time_zero = {}
    for kf in variable_keyframes:
        if kf.get('time', -1) == 0.0:
            for key in kf.keys():
                if key != 'time' and not is_reserved_key(key):
                    has_time_zero[key] = True
    
    tick_resolution = sequence.get_tick_resolution()
    start_frame = sequence.get_playback_start()
    end_frame = sequence.get_playback_end()
    
    # Cache for component bindings (component -> binding)
    component_bindings = {}
    
    # Struct properties: collect for warning (Sequencer can't interpolate structs)
    struct_keyframes = {}  # path -> list of (time, value_dict)
    
    # Create tracks for non-struct variables
    tracks = {}  # path -> (track, section, channel, type_str)
    for path, (type_str, target, prop_name, is_struct) in var_info.items():
        if is_struct:
            struct_keyframes[path] = []
            continue
            
        track_class = get_track_class_for_type(type_str)
        if track_class is None:
            unreal.log_warning(f"No track type for '{type_str}' variable '{path}', skipping")
            continue
        
        # Determine which binding to use
        if target == actor:
            target_binding = binding
        else:
            if target not in component_bindings:
                try:
                    comp_binding = sequence.add_possessable(target)
                    comp_binding.set_parent(binding)
                    component_bindings[target] = comp_binding
                    unreal.log(f"Created component binding for '{target.get_class().get_name()}'")
                except Exception as e:
                    unreal.log_warning(f"Failed to create component binding for '{path}': {e}")
                    continue
            target_binding = component_bindings[target]
        
        try:
            track = target_binding.add_track(track_class)
            track.set_property_name_and_path(prop_name, prop_name)
            
            section = track.add_section()
            section.set_range(start_frame, end_frame)
            
            channels = section.get_all_channels()
            if channels:
                tracks[path] = (track, section, channels[0], type_str)
                unreal.log(f"Created {type_str} track for '{path}'")
                
                # Add keyframe at time 0 with current value if not provided
                if path not in has_time_zero:
                    current_value = get_current_property_value(target, prop_name)
                    if current_value is not None:
                        frame_zero = unreal.FrameNumber(0)
                        try:
                            channels[0].add_key(frame_zero, current_value, 0.0, unreal.MovieSceneTimeUnit.TICK_RESOLUTION)
                            unreal.log(f"Added time 0 keyframe for '{path}' with current value: {current_value}")
                        except Exception as e:
                            unreal.log_warning(f"Failed to add time 0 keyframe for '{path}': {e}")
            else:
                unreal.log_warning(f"No channels found for track '{path}'")
        except Exception as e:
            unreal.log_warning(f"Failed to create track for '{path}': {e}")
    
    # Add keyframes from config
    for kf in variable_keyframes:
        time_seconds = kf.get('time', 0.0)
        frame = world_time_to_frame(time_seconds, tick_resolution)
        # ".interp": "constant" | "linear" | "cubic" (default cubic, UE's float-key
        # default). Constant matters when a keyframed value is READ at an arbitrary
        # time rather than sampled continuously — e.g. per-segment PathSpeed in
        # series mode: StartSplineMovement reads the value mid-window, and cubic
        # keys would hand it an interpolated blend of two segments' speeds.
        interp_name = str(kf.get('.interp', 'cubic')).lower()
        key_interp = {
            'constant': unreal.RichCurveInterpMode.RCIM_CONSTANT,
            'linear': unreal.RichCurveInterpMode.RCIM_LINEAR,
            'cubic': unreal.RichCurveInterpMode.RCIM_CUBIC,
        }.get(interp_name, unreal.RichCurveInterpMode.RCIM_CUBIC)

        for path, value in kf.items():
            if path == 'time' or is_reserved_key(path):
                continue

            # Collect struct keyframes for warning
            if path in struct_keyframes:
                struct_keyframes[path].append((time_seconds, value))
                continue
            
            if path not in tracks:
                continue
            
            track, section, channel, type_str = tracks[path]
            parsed_value, _ = parse_variable_value(value)
            
            try:
                key_handle = channel.add_key(frame, parsed_value, 0.0, unreal.MovieSceneTimeUnit.TICK_RESOLUTION)
                if type_str == 'float' and hasattr(key_handle, 'set_interpolation_mode'):
                    key_handle.set_interpolation_mode(key_interp)
            except Exception as e:
                unreal.log_warning(f"Failed to add keyframe for '{path}' at {time_seconds}s: {e}")
    
    # Warn about struct keyframes - can't be interpolated by Sequencer
    for path, keyframes in struct_keyframes.items():
        if keyframes:
            unreal.log_warning(
                f"Struct property '{path}' has {len(keyframes)} keyframe(s). "
                f"Structs cannot be interpolated - only initial values are supported. "
                f"Consider using event triggers to change struct values at runtime."
            )


def add_event_track(sequence: unreal.LevelSequence, binding: unreal.MovieSceneBindingProxy,
                    events: List[Event | Dict[str, Any]] | None, actor: unreal.Actor):
    """Add an event track for Blueprint event calls.

    Each event is a quick binding to the actor's function (call in editor) keyed at its time. An
    event without a name is passed over; a "ComponentLabel.FunctionName" is skipped with a
    warning. An endpoint that is not valid, an event that cannot be created and a track that
    cannot be built go through _fail.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        The LevelSequence.
    binding : unreal.MovieSceneBindingProxy
        The actor binding in the sequence.
    events : List[Event | Dict[str, Any]] | None
        Event dataclasses or dicts like {'time': 0.0, 'event': 'FunctionName'}. None or empty does
        nothing.
    actor : unreal.Actor
        The actor (for event binding).

    Returns
    -------
    None
        The track is added to the binding.

    Raises
    ------
    StrictVariableError
        Under strict_variables, from _fail: re-raised here rather than reported as a failed event
        or track.
    """
    if not events:
        return
    
    try:
        event_track = binding.add_track(unreal.MovieSceneEventTrack)
        section = event_track.add_section()
        
        start_frame = sequence.get_playback_start()
        end_frame = sequence.get_playback_end()
        section.set_range(start_frame, end_frame)
        
        channels = section.get_all_channels()
        if not channels:
            unreal.log_warning("No channels found on event section")
            return
        
        event_channel = channels[0]
        tick_resolution = sequence.get_tick_resolution()
        
        for evt in events:
            evt_dict = to_dict(evt)
            time_seconds = evt_dict.get('time', 0.0)
            event_name = evt_dict.get('event', '')
            
            if not event_name:
                continue
            
            # Handle component.event notation
            if '.' in event_name:
                unreal.log_warning(f"Component events not yet supported: '{event_name}', skipping")
                continue
            
            frame = world_time_to_frame(time_seconds, tick_resolution)

            try:
                # Create quick binding to the actor's function
                endpoint = unreal.SequencerTools.create_quick_binding(
                    sequence, 
                    actor, 
                    event_name, 
                    True  # call_in_editor
                )
                
                if not unreal.SequencerTools.is_event_endpoint_valid(endpoint):
                    # Under strict_variables this ABORTS: an event that binds to
                    # nothing fires into nothing, and the run renders green with a
                    # world that ignored the config (observed 2026-07-10: a series
                    # config's ApplyAppearance events on a BP lacking the function
                    # warned 4x and reported status=success).
                    _fail(f"Event endpoint not valid for '{event_name}' on {actor.get_actor_label()}")
                    continue
                
                # Create the event
                movie_event = unreal.SequencerTools.create_event(
                    sequence,
                    section,
                    endpoint,
                    []  # empty payload for parameter-less events
                )
                
                # Add to channel at specific time
                event_channel.add_key(frame, movie_event, 0.0, unreal.MovieSceneTimeUnit.TICK_RESOLUTION)
                unreal.log(f"Added event '{event_name}' at {time_seconds}s")
                
            except StrictVariableError:
                raise
            except Exception as e:
                _fail(f"Failed to create event '{event_name}' at {time_seconds}s: {e}")

    except StrictVariableError:
        raise
    except Exception as e:
        _fail(f"Failed to create event track: {e}")


# --- Camera Cut Track ---

def add_camera_cut_track(sequence: unreal.LevelSequence, camera_cuts: List[CameraCut | Dict[str, Any]] | None,
                         bindings_map: Dict[str, unreal.MovieSceneBindingProxy]):
    """Add a camera cut track to control which camera is active.

    Cut times land on the timeline 1:1 (the timeline is world time under the
    slomo-native model — see world_time_to_frame). Each cut, in time order, lasts until the next
    one's time, the last until the playback end; a cut whose camera has no binding is skipped
    with a warning.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        The LevelSequence.
    camera_cuts : List[CameraCut | Dict[str, Any]] | None
        CameraCut or dicts with 'time' (WORLD/GAME time) and 'camera'. None or empty does
        nothing.
    bindings_map : Dict[str, unreal.MovieSceneBindingProxy]
        populate_sequence's map from a config actor's `name` to its binding.

    Returns
    -------
    None
        The track is added to the sequence.
    """
    if not camera_cuts:
        return

    # Debug: log available bindings
    unreal.log(f"Camera cut track: available bindings = {list(bindings_map.keys())}")

    # Add camera cut track directly on the sequence (master track)
    camera_cut_track = sequence.add_track(unreal.MovieSceneCameraCutTrack)

    # get_playback_end() is in DISPLAY RATE frames (== output fps), NOT
    # ticks — the old /tick_resolution division collapsed the last cut's
    # end to milliseconds.
    display_rate = sequence.get_display_rate()
    playback_end_sequence_sec = (sequence.get_playback_end()
                                 * display_rate.denominator / display_rate.numerator)
    playback_end_world_sec = playback_end_sequence_sec

    # Sort cuts by time (world time)
    cuts = [to_dict(c) for c in camera_cuts]
    cuts.sort(key=lambda x: x['time'])

    unreal.log(
        f"Camera cut track: processing {len(cuts)} cuts; sequence ends at "
        f"{playback_end_sequence_sec}s sequence / {playback_end_world_sec}s world"
    )

    for i, cut in enumerate(cuts):
        time_seconds = cut['time']  # world time
        camera_name = cut['camera']

        # Find the binding for this camera
        binding = bindings_map.get(camera_name)
        if not binding:
            unreal.log_warning(f"Camera '{camera_name}' not found in bindings, skipping cut at {time_seconds}s")
            unreal.log_warning(f"  Available bindings: {list(bindings_map.keys())}")
            continue

        # Calculate end time (world time → sequence time)
        if i + 1 < len(cuts):
            end_seconds_world = cuts[i+1]['time']
        else:
            end_seconds_world = playback_end_world_sec
        # set_*_frame_seconds expects SEQUENCE seconds (== world seconds, 1:1).
        time_seconds_sequence = time_seconds
        end_seconds_sequence = end_seconds_world
        
        # Create section - MUST set end frame BEFORE start frame
        # (new sections have default range, setting start > end fails)
        section = camera_cut_track.add_section()
        section.set_end_frame_seconds(end_seconds_sequence)
        section.set_start_frame_seconds(time_seconds_sequence)

        # Set camera binding
        camera_binding_id = sequence.get_binding_id(binding)
        section.set_camera_binding_id(camera_binding_id)

        unreal.log(
            f"Added camera cut: '{camera_name}' from {time_seconds}s to {end_seconds_world}s world time "
            f"(sequence: {time_seconds_sequence}s to {end_seconds_sequence}s)"
        )


# --- Time Dilation Track ---

def add_time_dilation_track(sequence: unreal.LevelSequence, dilation_map: Any):
    """Add a time dilation (slomo) track from a DilationMap.

    Keys are written at their WORLD times (world_keys()): the timeline is
    built 1:1 with world time and the slomo track natively slows playback and
    world ticking through dilated spans (slomo-native model — see
    dilation_map.py). Validation (values > 0, interp constant/linear only,
    t=0 key present) already ran in DilationMap.from_config(); cubic never
    reaches here.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        The LevelSequence.
    dilation_map : Any
        A DilationMap (dilation_map.py); its world_keys() are written.

    Returns
    -------
    None
        The track is added to the sequence; a section with no channel is a warning.
    """
    # Add slomo track directly on the sequence (master track)
    slomo_track = sequence.add_track(unreal.MovieSceneSlomoTrack)

    # Add section spanning full sequence
    section = slomo_track.add_section()
    section.set_range(sequence.get_playback_start(), sequence.get_playback_end())

    channels = section.get_all_channels()
    if not channels:
        unreal.log_warning("No channels found on slomo track section")
        return

    channel = channels[0]  # Float channel

    tick_resolution = sequence.get_tick_resolution()
    interp_modes = {
        'linear': unreal.RichCurveInterpMode.RCIM_LINEAR,
        'constant': unreal.RichCurveInterpMode.RCIM_CONSTANT,
    }

    for world_time, value, interp in dilation_map.world_keys():
        frame = unreal.FrameNumber(
            int(round(world_time * tick_resolution.numerator / tick_resolution.denominator)))
        key_handle = channel.add_key(frame, value, 0.0,
                                     unreal.MovieSceneTimeUnit.TICK_RESOLUTION)
        key_handle.set_interpolation_mode(interp_modes[interp])
        unreal.log(f"Added time dilation keyframe: {value} at world "
                   f"t={world_time:.4f}s ({interp})")


# --- Actor Resolution ---
    
def resolve_actor(actor_config: ActorConfig | Dict[str, Any]):
    """Find or spawn an actor based on its config, then name it, tag it and set its variables.

    Logic:
        1. If 'name' provided, try to find existing actor with that label
        2. If not found and 'spawn' provided, spawn new actor and label it with that name (step 1
           found no actor with that label, so the name is free).
    Either way the actor gets its RS_Name stamp (_stamp_rs_name: the config name, or
    "actor_<fname>" for an unnamed spawn) and the config's tags with RS_Track always among them,
    then its initial `variables`. _stamp_rs_name's RsNameClashError and apply_initial_variables'
    StrictVariableError propagate.

    Parameters
    ----------
    actor_config : ActorConfig | Dict[str, Any]
        One actor entry.

    Returns
    -------
    tuple
        (actor, is_spawnable): a found actor is possessed (False); a spawned one is a sequencer
        spawnable (True) unless spawn.persistent; (None, False), with an error logged, when it
        was neither found nor spawned.
    """
    config = to_dict(actor_config)
    name = config.get('name')
    tags = config.get('tags', ['RS_Track'])
    if 'RS_Track' not in tags:
        tags.append('RS_Track')
        
    # Try to find existing actor by name
    if name:
        actor = find_actor_by_label(name)
        if actor:
            unreal.log(f"Found actor: {name}")
            _stamp_rs_name(actor, name, tags)
            # Apply initial variables
            apply_initial_variables(actor, config.get('variables'))
            return actor, False  # Possessable
    
    # Not found - try to spawn
    # this is kind of wonky at the moment "spawns" then deletes then spawns in sequence.
    if 'spawn' in config:
        actor = spawn_actor(config['spawn'])
        if actor:
            if name:
                actor.set_actor_label(name)
            
            # Apply RS_Name tag and any additional tags
            actor_name = name if name else f"actor_{actor.get_fname()}"
            _stamp_rs_name(actor, actor_name, tags)

            # Apply initial variables
            apply_initial_variables(actor, config.get('variables'))

            # spawn.persistent=true: keep the actor as a LEVEL actor and possess it,
            # instead of converting to a Sequencer spawnable (which DESTROYS the temp
            # instance — so no other actor's object reference can ever point at it,
            # and the real instance exists only during playback). A persistent spawn
            # is referenceable via {"type": "actor", ...} exactly like a placed actor.
            # It lives for the editor session only — render_api never saves the level,
            # and a rerun in the same session finds and reuses it by label.
            persistent = bool(config['spawn'].get('persistent', False))
            unreal.log(f"Spawned actor: {actor.get_actor_label()}"
                       + (" (persistent, possessed)" if persistent else " (sequencer spawnable)"))
            return actor, not persistent
    
    unreal.log_error(f"Could not resolve actor: {name or 'unnamed'}")
    return None, False


def convert_keyframes(keyframes_data: List[Keyframe | Dict[str, Any]]):
    """Convert keyframes (list of dicts or Keyframes) to standard format.

    Parameters
    ----------
    keyframes_data : List[Keyframe | Dict[str, Any]]
        The keyframes; each needs a 'time' (a KeyError otherwise).

    Returns
    -------
    list
        One dict per keyframe: 'time', and those of location / rotation / scale / tangent_in /
        tangent_out (as tuples) and interp that it carries.
    """
    keyframes = []
    for kf in keyframes_data:
        kf_dict = to_dict(kf)
        keyframe = {'time': kf_dict['time']}
        
        if 'location' in kf_dict:
            keyframe['location'] = tuple(kf_dict['location'])
        if 'rotation' in kf_dict:
            # User specifies [X, Y, Z] as shown in editor = [Roll, Pitch, Yaw]
            # This matches the channel order, so pass through directly
            keyframe['rotation'] = tuple(kf_dict['rotation'])
        if 'scale' in kf_dict:
            keyframe['scale'] = tuple(kf_dict['scale'])
        if 'interp' in kf_dict:
            keyframe['interp'] = kf_dict['interp']
        if 'tangent_in' in kf_dict:
            keyframe['tangent_in'] = tuple(kf_dict['tangent_in'])
        if 'tangent_out' in kf_dict:
            keyframe['tangent_out'] = tuple(kf_dict['tangent_out'])
        
        keyframes.append(keyframe)
    return keyframes


def get_actor_transform(actor: unreal.Actor):
    """Get the current transform from an actor.

    Parameters
    ----------
    actor : unreal.Actor
        The actor.

    Returns
    -------
    tuple
        ((x, y, z), (roll, pitch, yaw), (sx, sy, sz)): the rotation in the transform track's
        channel order.
    """
    transform = actor.get_actor_transform()
    location = transform.translation
    rotation = transform.rotation.rotator()
    scale = transform.scale3d
    # Return rotation as (roll, pitch, yaw) to match channel order in MovieScene3DTransformTrack
    return (
        (location.x, location.y, location.z),
        (rotation.roll, rotation.pitch, rotation.yaw),
        (scale.x, scale.y, scale.z)
    )


# --- Core Sequencer Functions ---

def create_actor_binding(sequence: unreal.LevelSequence, actor: unreal.Actor, spawnable: bool = False,
                         name: str | None = None):
    """Create the sequencer binding WITHOUT destroying the temp instance.

    For spawnables the CALLER destroys the actor after ALL tracks are added —
    variable/event tracks resolve their targets against the live instance,
    which is why they were silently dropped for spawnables before (review M1).

    Parameters
    ----------
    sequence : unreal.LevelSequence
        The sequence.
    actor : unreal.Actor
        The actor to bind.
    spawnable : bool
        Bind a spawnable made from the actor (add_spawnable_from_instance), else possess it.
    name : str | None
        The spawnable binding's display name (a possessable keeps its own).

    Returns
    -------
    unreal.MovieSceneBindingProxy
        The binding.
    """
    if spawnable:
        binding = sequence.add_spawnable_from_instance(actor)
        if name:
            binding.set_display_name(name)
    else:
        binding = sequence.add_possessable(actor)
    return binding


def resolve_keyframe_values(keyframes: List[Dict[str, Any]], initial_loc: Tuple[float, float, float],
                            initial_rot: Tuple[float, float, float], initial_scale: Tuple[float, float, float]):
    """Compute per-keyframe 9-channel values with HOLD-PREVIOUS semantics.

    An omitted location/rotation/scale takes the value of the previous keyframe (sorted by
    time), seeded from the actor's initial transform. This is the documented
    contract (README "Omitted properties hold their previous value"); defaulting
    to the INITIAL transform instead silently snapped animations back and
    corrupted exported sensor extrinsics (review H3). Pure — unit-tested in
    tests/test_keyframes_pure.py.

    Parameters
    ----------
    keyframes : List[Dict[str, Any]]
        convert_keyframes' dicts.
    initial_loc : Tuple[float, float, float]
        The actor's location, held until a keyframe gives one.
    initial_rot : Tuple[float, float, float]
        Its (roll, pitch, yaw).
    initial_scale : Tuple[float, float, float]
        Its scale.

    Returns
    -------
    list
        [(keyframe_dict, [locX,locY,locZ, roll,pitch,yaw, sclX,sclY,sclZ])], sorted by time.
    """
    out = []
    prev_loc, prev_rot, prev_scale = initial_loc, initial_rot, initial_scale
    for kf in sorted(keyframes, key=lambda k: k['time']):
        loc = kf.get('location', prev_loc)
        rot = kf.get('rotation', prev_rot)
        scale = kf.get('scale', prev_scale)
        out.append((kf, [loc[0], loc[1], loc[2], rot[0], rot[1], rot[2],
                         scale[0], scale[1], scale[2]]))
        prev_loc, prev_rot, prev_scale = loc, rot, scale
    return out


def add_actor_transform_track(sequence: unreal.LevelSequence, actor: unreal.Actor,
                              keyframes: List[Keyframe | Dict[str, Any]], spawnable: bool = False,
                              name: str | None = None, binding: unreal.MovieSceneBindingProxy | None = None):
    """Add an actor with transform keyframes to a sequence.

    With no keyframe at time 0, one holding the actor's current transform (cubic) is added.
    Every keyframe keys all nine channels (resolve_keyframe_values), with its interp and any
    tangents.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        The LevelSequence to add to.
    actor : unreal.Actor
        The actor to animate.
    keyframes : List[Keyframe | Dict[str, Any]]
        Keyframe dicts or Keyframe dataclasses.
    spawnable : bool
        If True, actor is spawned/despawned with sequence playback.
    name : str | None
        Display name for the binding in sequencer.
    binding : unreal.MovieSceneBindingProxy | None
        Pre-created binding (see create_actor_binding). When provided,
        the caller owns the temp actor's lifecycle; when None, this function
        creates the binding and — for spawnables — destroys the temp
        instance itself (legacy behavior for external callers).

    Returns
    -------
    unreal.MovieSceneBindingProxy
        The binding for the actor.
    """
    # Capture current transform BEFORE potentially destroying the actor
    current_loc, current_rot, current_scale = get_actor_transform(actor)

    owns_actor = binding is None
    if binding is None:
        binding = create_actor_binding(sequence, actor, spawnable=spawnable, name=name)
    if owns_actor and spawnable:
        # Legacy path (no pre-made binding): nothing else needs the temp
        # instance, destroy it now as before.
        actor_subsys = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
        actor_subsys.destroy_actor(actor)

    transform_track = binding.add_track(unreal.MovieScene3DTransformTrack)
    transform_section = transform_track.add_section()
    
    start_frame = sequence.get_playback_start()
    end_frame = sequence.get_playback_end()
    transform_section.set_range(start_frame, end_frame)
    
    channels = transform_section.get_all_channels()
    
    interp_modes = {
        'linear': unreal.RichCurveInterpMode.RCIM_LINEAR,
        'cubic': unreal.RichCurveInterpMode.RCIM_CUBIC,
        'constant': unreal.RichCurveInterpMode.RCIM_CONSTANT,
    }
    
    tick_resolution = sequence.get_tick_resolution()
    keyframes = convert_keyframes(keyframes)
    
    # Check if there's a keyframe at time 0
    has_time_zero = any(kf.get('time', -1) == 0.0 for kf in keyframes)
    
    # If no keyframe at time 0, add one with current transform
    if not has_time_zero:
        time_zero_kf = {
            'time': 0.0,
            'location': current_loc,
            'rotation': current_rot,
            'scale': current_scale,
            'interp': 'cubic'
        }
        keyframes.insert(0, time_zero_kf)
        unreal.log("Added time 0 transform keyframe with current transform")
    
    for kf, values in resolve_keyframe_values(keyframes, current_loc, current_rot, current_scale):
        frame = world_time_to_frame(kf['time'], tick_resolution)
        interp = interp_modes.get(kf.get('interp', 'cubic'), unreal.RichCurveInterpMode.RCIM_CUBIC)
        tangent_in = kf.get('tangent_in')
        tangent_out = kf.get('tangent_out')

        for i, channel in enumerate(channels[:9]):
            key_handle = channel.add_key(frame, values[i], 0.0, unreal.MovieSceneTimeUnit.TICK_RESOLUTION)
            key_handle.set_interpolation_mode(interp)

            if tangent_in is not None:
                key_handle.set_arrive_tangent(tangent_in[i])
            if tangent_out is not None:
                key_handle.set_leave_tangent(tangent_out[i])

    return binding


def _apply_spawn_wiring(binding, actor_config, name, is_spawnable):
    """spawn.wire_to: {"actor": <label>, "property": <object property>} or a list.

    Replaces the spawnable's custom binding with the plugin's
    URSWiredSpawnableBinding, which points the target actor's object property at
    the spawned instance at every (re)spawn — the only moment a spawnable can be
    referenced (object-property tracks store soft PATHS, and a spawnable has none
    until it exists; see plugin Sequencer/RSWiredSpawnableBinding.h). For placed
    or persistent actors use a {"type": "actor"} variable instead.
    """
    wire_to = (actor_config.get('spawn') or {}).get('wire_to')
    if not wire_to:
        return
    if not is_spawnable:
        _fail(f"spawn.wire_to on {name!r}: only sequencer spawnables need wiring — "
              "a persistent spawn can be referenced directly via a "
              '{"type": "actor"} variable on the other actor')
        return
    if not hasattr(unreal, 'RSSequencerBindingHelpers'):
        _fail(f"spawn.wire_to on {name!r}: RSSequencerBindingHelpers missing — "
              "rebuild the RealisticSensors C++ plugin (module MovieScene support)")
        return

    entries = wire_to if isinstance(wire_to, list) else [wire_to]
    wirings = []
    for entry in entries:
        wiring = unreal.RSSpawnWiring()
        # The target's STAMPED RS_Name (rs_name_value) — the plugin resolves it by that value,
        # with the editor label as a fallback for actors render_api did not stamp.
        wiring.set_editor_property('target_actor', sanitize_path_name(str(entry.get('actor', '')).strip()))
        wiring.set_editor_property('target_property', str(entry.get('property', '')))
        wirings.append(wiring)

    if unreal.RSSequencerBindingHelpers.convert_to_wired_spawnable(binding, wirings):
        unreal.log(f"Wired spawnable {name!r}: "
                   + ", ".join(f"{e.get('actor')}.{e.get('property')}" for e in entries))
    else:
        _fail(f"spawn.wire_to on {name!r} failed — see LogRSSequencer errors above")


def _apply_spawn_lifetime(sequence, binding, actor_config, name, is_spawnable):
    """Apply spawn.lifetime: [start_seconds, end_seconds] — the spawnable exists ONLY inside it.

    It is spawned at start and destroyed at end. Implemented by
    re-ranging the spawn track section that CreateSpawnable added. Times land on
    DISPLAY-RATE frames (same rounding as the sequence's playback range); a run
    boundary therefore snaps to its frame, which is the same quantization the
    rest of the pipeline lives with. Used by series mode: one vehicle per run
    segment, appearance baked into each template at spawn.
    """
    lifetime = (actor_config.get('spawn') or {}).get('lifetime')
    if not lifetime:
        return
    if not is_spawnable:
        _fail(f"spawn.lifetime on {name!r}: persistent spawns live for the whole "
              "sequence — remove 'persistent' to use a lifetime")
        return
    if not (isinstance(lifetime, (list, tuple)) and len(lifetime) == 2):
        _fail(f"spawn.lifetime on {name!r} must be [start_seconds, end_seconds]")
        return

    spawn_tracks = [t for t in binding.get_tracks()
                    if isinstance(t, unreal.MovieSceneSpawnTrack)]
    if not spawn_tracks:
        _fail(f"spawn.lifetime on {name!r}: no spawn track on the binding")
        return
    sections = spawn_tracks[0].get_sections()
    if not sections:
        _fail(f"spawn.lifetime on {name!r}: spawn track has no section")
        return

    rate = sequence.get_display_rate()
    fps = rate.numerator / rate.denominator
    start_frame = int(round(lifetime[0] * fps))
    end_frame = int(round(lifetime[1] * fps))
    sections[0].set_range(start_frame, end_frame)
    unreal.log(f"Spawn lifetime for {name!r}: [{lifetime[0]}s, {lifetime[1]}s) "
               f"= display frames [{start_frame}, {end_frame})")


# --- Context keys (RS ADR-0047, the render route) ---

# The plugin's key actor: one per context key, its Value keyed on a string track.
CONTEXT_KEY_CLASS_PATH = '/Script/RealisticSensors.RsContextKey'


class ContextConfigError(ValueError):
    """A config's `context` breaks validate_json.check_context's rules."""


class ContextBuildError(RuntimeError):
    """A context key actor could not be put in the sequence as ADR-0047 requires."""


@dataclass
class ContextKeyPlan:
    """One context key's actor (plan_context_keys).

    Attributes
    ----------
    key : str
        The context key: the actor's Key.
    keys : List[Tuple[int, str]]
        Its Value's string keys, as (tick, value) in tick order; the first is at tick 0.
    """

    key: str
    keys: List[Tuple[int, str]]


def plan_context_keys(context: List[Dict[str, Any]] | None, tick_resolution: Any):
    """Plan the context key actors for a config's `context` list, without touching the engine.

    One actor per key that some entry gives a non-empty value, in key order. A key only ever
    removed ("") gets no actor: it changes nothing, and an actor would claim the key for the
    whole sequence (ADR-0047 decision A). Every actor's keys start with ("" at tick 0): UE 5.8's
    string channel returns its FIRST key's value for any time before that key
    (MovieSceneStringChannel.cpp, FMovieSceneStringChannel::Evaluate), so without it a key first
    declared at 33.7 s would read as declared from 0. A key declared at time 0 replaces that
    key (one key at tick 0, not two). Times go to ticks as every other track's do
    (world_time_to_ticks: world time 1:1, dilation included); two times that round to one tick
    keep the later entry's value.

    Parameters
    ----------
    context : List[Dict[str, Any]] | None
        The config's `context`: a list of {"time": seconds, "values": {key: string}}. None or
        empty plans nothing.
    tick_resolution : Any
        The sequence's tick resolution (`numerator`, `denominator`).

    Returns
    -------
    list
        One ContextKeyPlan per actor, sorted by key.

    Raises
    ------
    ContextConfigError
        When `context` breaks validate_json.check_context's rules (all its errors, one per line).
    """
    errors, _ = _validate_json.check_context(context)
    if errors:
        raise ContextConfigError("context is invalid:\n  " + "\n  ".join(errors))
    if not context:
        return []
    declared = {}   # key -> {tick: value}, in entry order
    for entry in context:
        tick = world_time_to_ticks(entry['time'], tick_resolution)
        for key, value in entry['values'].items():
            if is_reserved_key(key):
                continue
            declared.setdefault(key, {})[tick] = value
    plans = []
    for key in sorted(declared):
        by_tick = declared[key]
        if not any(by_tick.values()):
            continue
        keys = {0: ""}
        keys.update(by_tick)
        plans.append(ContextKeyPlan(key=key, keys=sorted(keys.items())))
    return plans


def _check_spawn_covers_playback(sequence, binding, key):
    """Raise ContextBuildError unless the binding's spawn track spawns it over the whole playback range.

    ADR-0047: a key actor must exist from the first recorded frame (and stay), else frames would
    miss its value with no error. Passes only when one active spawn section covers [playback
    start, playback end) and its bool channel spawns everywhere (default true, no false key).
    UE 5.8 creates that section unbounded (UMovieSceneBoolSection) with default true
    (UMovieSceneSpawnSection); this check is what stops a build when that is not so.
    """
    spawn_tracks = [t for t in binding.get_tracks() if isinstance(t, unreal.MovieSceneSpawnTrack)]
    if len(spawn_tracks) != 1:
        raise ContextBuildError(f"context key {key!r}: the spawnable has {len(spawn_tracks)} spawn tracks, "
                                f"expected 1, so it cannot be shown to exist from the first recorded frame")
    # In seconds, not display frames: get_start_frame floors to a display frame, so a section that
    # starts a few ticks late would pass. Equal ticks give equal seconds.
    start, end = sequence.get_playback_start_seconds(), sequence.get_playback_end_seconds()
    for section in spawn_tracks[0].get_sections():
        if not section.is_active():
            continue
        if section.has_start_frame() and section.get_start_frame_seconds() > start:
            continue
        if section.has_end_frame() and section.get_end_frame_seconds() < end:
            continue
        channels = section.get_all_channels()
        if len(channels) != 1:
            continue
        channel = channels[0]
        if not (channel.has_default() and channel.get_default()):
            continue
        if any(not k.get_value() for k in channel.get_keys()):
            continue
        return
    raise ContextBuildError(
        f"context key {key!r}: its spawnable is not spawned over the whole playback range "
        f"([{start}, {end}) s) - no active spawn section covers it with spawn on - so it "
        f"would not exist from the first recorded frame (RS ADR-0047)")


def add_context_keys(sequence: unreal.LevelSequence, context: List[Dict[str, Any]] | None):
    """Add one ARsContextKey spawnable per context key, its Value keyed on a string track (ADR-0047).

    For each plan_context_keys entry: spawn a temporary ARsContextKey in the editor level, set its
    Key (read once, at BeginPlay, so it must be in the spawnable's template), make it a sequence
    spawnable (create_actor_binding), check that it is spawned from the first recorded frame
    (_check_spawn_covers_playback), key Value on a string track, and destroy the temporary actor
    (always, failure or not). Key actors go through none of resolve_actor: they carry no tags (no
    RS_Track, no RS_Name), so they never appear in TrackedActors `actors[]` nor in the name audits.
    There is no persistent or possessable route: a persistent actor would stay in the editor level
    and a rerun would reuse its keys.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        The sequence, its playback range already set.
    context : List[Dict[str, Any]] | None
        The config's `context`. None or empty adds nothing.

    Returns
    -------
    dict
        Context key -> its binding.

    Raises
    ------
    ContextBuildError
        When the class does not load, an actor does not spawn or does not take its Key, the
        spawnable or its string track cannot be made, or the spawnable is not spawned from the
        first recorded frame. Nothing is rendered with a context that is not as declared.
    """
    plans = plan_context_keys(context, sequence.get_tick_resolution())
    if not plans:
        return {}
    key_class = unreal.load_class(None, CONTEXT_KEY_CLASS_PATH)
    if not key_class:
        raise ContextBuildError(f"context: the class {CONTEXT_KEY_CLASS_PATH} does not load - rebuild the "
                                f"RealisticSensors plugin")
    actor_subsys = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    start_frame, end_frame = sequence.get_playback_start(), sequence.get_playback_end()
    bindings = {}
    for plan in plans:
        # NOTE: spawned directly, not through spawn_actor/resolve_asset_to_class: that loads an
        # ASSET path first, and this is a native class path.
        actor = actor_subsys.spawn_actor_from_class(key_class, unreal.Vector(0, 0, 0), unreal.Rotator(0, 0, 0))
        if not actor:
            raise ContextBuildError(f"context key {plan.key!r}: the key actor did not spawn")
        try:
            actor.set_actor_label(f"RsContextKey_{plan.key}")
            actor.set_editor_property('key', plan.key)
            if actor.get_editor_property('key') != plan.key:
                raise ContextBuildError(f"context key {plan.key!r}: the key actor did not take its Key")
            binding = create_actor_binding(sequence, actor, spawnable=True, name=f"Context_{plan.key}")
            if not binding or not binding.is_valid():
                raise ContextBuildError(f"context key {plan.key!r}: the spawnable could not be made")
            _check_spawn_covers_playback(sequence, binding, plan.key)
            try:
                track = binding.add_track(unreal.MovieSceneStringTrack)
                track.set_property_name_and_path('Value', 'Value')
                section = track.add_section()
                section.set_range(start_frame, end_frame)
                channels = section.get_all_channels()
                if not channels:
                    raise ContextBuildError(f"context key {plan.key!r}: the string track has no channel")
                for tick, value in plan.keys:
                    channels[0].add_key(unreal.FrameNumber(tick), value, 0.0,
                                        unreal.MovieSceneTimeUnit.TICK_RESOLUTION)
            except ContextBuildError:
                raise
            except Exception as e:
                raise ContextBuildError(f"context key {plan.key!r}: the string track could not be made: {e}") from e
            bindings[plan.key] = binding
            unreal.log(f"Context key {plan.key!r}: a spawnable with {len(plan.keys)} string key(s)")
        finally:
            # The temp instance never stays in the editor level (see create_actor_binding, review M1).
            actor_subsys.destroy_actor(actor)
    return bindings


def populate_sequence(sequence: unreal.LevelSequence, actors_config: List[ActorConfig | Dict[str, Any]]):
    """Add actors and keyframes to a sequence.

    Names that sanitize to one RS_Name are refused before the level is touched
    (check_config_rs_names' RsNameClashError propagates). Per entry: resolve_actor, a binding,
    spawn wiring and lifetime, the transform track (when the entry has 'keyframes'), the
    variable and event tracks; a spawnable's temp instance is destroyed last. An entry that
    resolves to no actor goes through _fail. StrictVariableError from _fail, and
    RsNameClashError from resolve_actor, propagate.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        LevelSequence to populate.
    actors_config : List[ActorConfig | Dict[str, Any]]
        ActorConfig dataclasses or dicts.

    Returns
    -------
    tuple
        (the resolved actors, in config order - a spawnable's is its temp instance, destroyed by
        then; dict of config name -> binding, for the named entries).
    """
    actors = []
    bindings_map = {}  # actor_label -> binding

    # One RS_Name per actor: refuse names that sanitize to one value before touching the level.
    check_config_rs_names([to_dict(c).get('name') for c in actors_config])

    for config in actors_config:
        actor_config = to_dict(config)
        actor, is_spawnable = resolve_actor(actor_config)

        if not actor:
            # A config entry naming an actor the level does not contain. Silently
            # skipping it renders a scene that does not match the config.
            _fail(f"Actor {actor_config.get('name')!r} not found in level and has no spawn config")
            continue

        name = actor_config.get('name')

        # Bind first, add ALL tracks, destroy the temp instance LAST (M1):
        # variable/event tracks resolve targets against the live instance.
        binding = create_actor_binding(sequence, actor, spawnable=is_spawnable, name=name)
        _apply_spawn_wiring(binding, actor_config, name, is_spawnable)
        _apply_spawn_lifetime(sequence, binding, actor_config, name, is_spawnable)

        if 'keyframes' in actor_config:
            add_actor_transform_track(
                sequence, actor, actor_config['keyframes'],
                spawnable=is_spawnable, name=name, binding=binding,
            )
            mode = "spawnable" if is_spawnable else "possessable"
            unreal.log(f"Added {len(actor_config['keyframes'])} keyframes for {name or actor.get_actor_label()} ({mode})")

        # Store binding in map
        if binding and name:
            bindings_map[name] = binding
            unreal.log(f"Stored binding for '{name}' (spawnable={is_spawnable})")

        # Variable + event tracks for BOTH possessables and spawnables (M1 —
        # they were silently dropped for spawnables before).
        if binding:
            add_variable_tracks(sequence, binding, actor_config.get('variable_keyframes'), actor)
            add_event_track(sequence, binding, actor_config.get('events'), actor)

        if is_spawnable:
            actor_subsys = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
            actor_subsys.destroy_actor(actor)

        actors.append(actor)

    return actors, bindings_map


def populate_sequence_from_json(sequence: unreal.LevelSequence, json_path: str):
    """Load from JSON file and populate sequence.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        LevelSequence to populate.
    json_path : str
        The config file; its 'actors' entries are added.

    Returns
    -------
    tuple
        populate_sequence's (actors, bindings_map).
    """
    data = load_animation_data(json_path)
    return populate_sequence(sequence, data.get('actors', []))


def add_animated_actor(sequence: unreal.LevelSequence, spawn: SpawnConfig | Dict[str, Any] | None = None,
                       keyframes: List[Keyframe | Dict[str, Any]] | None = None, name: str | None = None,
                       variables: Dict[str, Any] | None = None, variable_keyframes: List[Dict[str, Any]] | None = None,
                       events: List[Event | Dict[str, Any]] | None = None, tags: List[str] | None = None):
    """Add a single animated actor: a convenience wrapper around populate_sequence.

    Parameters
    ----------
    sequence : unreal.LevelSequence
        LevelSequence to add to.
    spawn : SpawnConfig | Dict[str, Any] | None
        SpawnConfig or dict with spawn settings.
    keyframes : List[Keyframe | Dict[str, Any]] | None
        Keyframe or dicts; None is none (a transform track with only the time-0 key).
    name : str | None
        The level actor's label to find, else the label to give the spawned actor.
    variables : Dict[str, Any] | None
        Initial property values.
    variable_keyframes : List[Dict[str, Any]] | None
        Dicts for animated properties.
    events : List[Event | Dict[str, Any]] | None
        Event or dicts for event calls.
    tags : List[str] | None
        Tags to apply (RS_Track is always added).

    Returns
    -------
    unreal.Actor or None
        The resolved actor (for a spawnable, its temp instance, already destroyed), or None.
    """
    config = ActorConfig(
        name=name,
        spawn=spawn,
        keyframes=keyframes or [],
        variables=variables,
        variable_keyframes=variable_keyframes,
        events=events,
        tags=tags
    )

    actors, _ = populate_sequence(sequence, [config])
    return actors[0] if actors else None
