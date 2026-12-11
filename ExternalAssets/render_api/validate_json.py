"""Pre-flight JSON config validator for RealisticSensors workflows.

Run before launching Unreal to catch config errors early: run_workflow.py runs it, and stops on a
failure, before it starts the editor.

Usage: ``python validate_json.py <config.json>``. Exit code 0 = valid, 1 = invalid (a FAIL line and
the errors are printed); warnings are printed and never fail.
"""

import json
import math
import re
import sys
import os

def _is_number(v):
    """Tell whether a JSON value is a number: an int or a float, never a bool (Python's bool is an int)."""
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _check_vec3(errors, ctx, val):
    if not (isinstance(val, list) and len(val) == 3
            and all(_is_number(v) for v in val)):
        errors.append(f"{ctx} must be [x, y, z] numbers, got {val!r}")


# Note keys are dot-prefixed ('.comment' / '.struct' — the reserved namespace,
# ignored everywhere; README "Comments and reserved keys"). Inside 'variables' /
# 'variable_keyframes' / struct dicts every non-dot key is an Unreal property
# path, so a note spelled without the dot becomes a property lookup that only
# warns at UE runtime, deep in a render log.
_LEGACY_NOTE_KEYS = ('_comment', '_struct')
_NOTE_SPELLINGS = ('comment', 'note')
_PROPERTY_PATH_KEYS = ('variables', 'variable_keyframes')


def _warn_note_keys(node, ctx, in_props, warnings):
    """Collect warnings for note-like keys that are missing the '.' prefix."""
    if isinstance(node, dict):
        for k, v in node.items():
            if k.startswith('.'):
                continue  # reserved namespace — ignored by the tool
            kctx = f"{ctx}.{k}" if ctx else k
            if k in _LEGACY_NOTE_KEYS:
                warnings.append(f"'{kctx}' uses the legacy '_' prefix — reserved "
                                f"keys are dot-prefixed; write '.{k[1:]}'")
            elif in_props and k.lower() in _NOTE_SPELLINGS:
                warnings.append(f"'{kctx}' will be read as an Unreal property path, "
                                f"not a note — write '.comment' (ignore this if "
                                f"{k!r} is a real property)")
            _warn_note_keys(v, kctx, in_props or k in _PROPERTY_PATH_KEYS, warnings)
    elif isinstance(node, list):
        for i, item in enumerate(node):
            _warn_note_keys(item, f"{ctx}[{i}]", in_props, warnings)


# --- context (RS ADR-0047, "Keys and values") ---
# NOTE: the second copy of the C++ rules (USensorWorldSubsystem::CheckContextKey / CheckContextValue,
# MaxContextKeyLength / MaxContextValueLength). tests/test_context_rules_equal.py reads the C++ source and
# fails when the two differ: change them together.
CONTEXT_KEY_MAX_LENGTH = 64
CONTEXT_VALUE_MAX_LENGTH = 1024
CONTEXT_KEY_PATTERN = re.compile(r"[A-Za-z0-9_-]+")


def check_context_key(key: object):
    """Check one context key against the key rule: 1 to 64 characters of ``[A-Za-z0-9_-]``.

    Parameters
    ----------
    key : object
        The key, as read from the config.

    Returns
    -------
    str or None
        Why the key is refused, or None for a good key.
    """
    if not isinstance(key, str) or not key:
        return f"a key is 1 to {CONTEXT_KEY_MAX_LENGTH} characters of [A-Za-z0-9_-], got {key!r}"
    if len(key) > CONTEXT_KEY_MAX_LENGTH:
        return f"a key is 1 to {CONTEXT_KEY_MAX_LENGTH} characters of [A-Za-z0-9_-]; this one has {len(key)}"
    if '.' in key:
        return "'.' is not allowed in a key: it would read as nesting"
    if not CONTEXT_KEY_PATTERN.fullmatch(key):
        return "only A-Z, a-z, 0-9, '_' and '-' are allowed in a key"
    return None


def check_context_value(value: object):
    """Check one context value: a string of 0 characters (remove the key) or 1 to 1024.

    Characters are counted as Python's ``len()`` counts them, in code points, as the C++ copy does.

    Parameters
    ----------
    value : object
        The value, as read from the config.

    Returns
    -------
    str or None
        Why the value is refused, or None for a good value ("" included).
    """
    if not isinstance(value, str):
        return f"a value is a string (no numbers, booleans, null or nesting), got {value!r}"
    if len(value) > CONTEXT_VALUE_MAX_LENGTH:
        return f"a value is 1 to {CONTEXT_VALUE_MAX_LENGTH} characters; this one has {len(value)}"
    # NOTE: the editor's str -> FString conversion (PyConversion.cpp, PyUnicode_AsUTF8 + UTF8_TO_TCHAR)
    # stops at a NUL, so "abc\u0000def" would be written as "abc"; a lone surrogate has no UTF-8 form, so
    # the build would fail on it. Both are refused here, before any render.
    if '\x00' in value:
        return "a value may not contain a NUL character (U+0000): the editor would cut the value there"
    if any('\ud800' <= c <= '\udfff' for c in value):
        return "a value may not contain a lone surrogate (U+D800-U+DFFF): it has no UTF-8 form"
    return None


def check_context(context: object, length_seconds: object = None):
    """Check a config's top-level ``context`` list before any render (RS ADR-0047, the render route).

    The shape is a list of ``{"time": <seconds>, "values": {key: string}}``. Each entry's ``time`` is a
    finite number >= 0, and the times strictly increase: two entries at one time are an error (put their
    values in one entry), so no entry's order decides a value. ``values`` is an object with at least one
    key; every key passes check_context_key and every value check_context_value. Keys that differ only
    in case are refused (the C++ refuses the second claimant: decision B). A ``""`` removes the key from
    that time on; one for a key no earlier entry set changes nothing and is allowed, with a warning (a
    misspelled key looks like this). Keys with a leading ``.`` are notes, ignored in an entry and in
    ``values``, as everywhere in the config. With ``length_seconds``, a time at or after the sequence's
    end is an error: its value would never reach a frame.

    Parameters
    ----------
    context : object
        The config's ``context`` value; None (no key) is fine.
    length_seconds : object
        The sequence's world-time length (``sequence_settings.length_seconds``); optional, and not
        checked when it is None or not a positive number.

    Returns
    -------
    tuple
        (errors, warnings): two lists of str, each naming the entry index and the key.
    """
    errors, warnings = [], []
    if context is None:
        return errors, warnings
    if not isinstance(context, list):
        return [f"'context' must be an array, got {type(context).__name__}"], warnings
    previous_time = None
    set_keys = set()                    # keys some earlier entry gave a non-empty value
    spellings = {}                      # key.lower() -> the first spelling seen
    for i, entry in enumerate(context):
        ctx = f"context[{i}]"
        if not isinstance(entry, dict):
            errors.append(f"{ctx} must be an object with 'time' and 'values'")
            continue
        for k in entry:
            if not (isinstance(k, str) and k.startswith('.')) and k not in ('time', 'values'):
                errors.append(f"{ctx} has an unknown key {k!r}: an entry is {{'time': ..., 'values': {{...}}}}")
        t = entry.get('time')
        # float(): a huge JSON integer makes math.isfinite raise OverflowError instead of answering.
        try:
            finite = _is_number(t) and math.isfinite(float(t))
        except OverflowError:
            finite = False
        if not finite or t < 0:
            errors.append(f"{ctx}.time must be a finite number >= 0, got {t!r}")
        elif _is_number(length_seconds) and length_seconds > 0 and t >= length_seconds:
            errors.append(f"{ctx}.time {t!r} is at or after the sequence's end (length_seconds "
                          f"{length_seconds!r}): its values would never reach a frame")
        else:
            if previous_time is not None and t <= previous_time:
                errors.append(f"{ctx}.time {t!r} must be later than the entry before it ({previous_time!r}): "
                              f"times strictly increase, so two entries at one time are one entry")
            previous_time = t
        values = entry.get('values')
        if not isinstance(values, dict):
            errors.append(f"{ctx}.values must be an object of key: string, got {values!r}")
            continue
        keys = [k for k in values if not (isinstance(k, str) and k.startswith('.'))]
        if not keys:
            errors.append(f"{ctx}.values must hold at least one key")
        for key in keys:
            why = check_context_key(key)
            if why:
                errors.append(f"{ctx}.values key {key!r}: {why}")
                continue
            first = spellings.setdefault(key.lower(), key)
            if first != key:
                errors.append(f"{ctx}.values key {key!r} differs only in case from {first!r}: "
                              f"keys that differ only in case are refused")
                continue
            value = values[key]
            why = check_context_value(value)
            if why:
                errors.append(f"{ctx}.values[{key!r}]: {why}")
            elif value == "":
                if key not in set_keys:
                    warnings.append(f"{ctx}.values[{key!r}] is \"\" (remove) but no earlier entry set "
                                    f"{key!r}: it changes nothing")
            else:
                set_keys.add(key)
    return errors, warnings


def validate(json_path: str):
    """Check one render config and print what is wrong with it.

    Checked: the file exists, is UTF-8 and is a JSON object; `sequence_settings` with its required
    `level_path` and `sequence_path` and the types of its optional keys (`render_settings`,
    `force_overwrite_sequence`, `actor_names` through actor_names.parse_mode, `length_seconds`,
    `fps`); `time_dilation` through the editor's own DilationMap.from_config; the shapes of the
    `actors` entries (keyframes, variable_keyframes, events, spawn), of `context` (check_context) and of
    `camera_cuts`.
    Note-like keys missing the reserved `.` prefix, and an obsolete `render_settings.use_mrq`,
    are printed as WARNING lines and never fail.

    Parameters
    ----------
    json_path : str
        Path to the config file.

    Returns
    -------
    int
        0 when the config passed (an OK line is printed), 1 otherwise (a FAIL line, then one line
        per error).
    """
    errors = []

    # --- File exists ---
    if not os.path.isfile(json_path):
        print(f"FAIL: File not found: {json_path}")
        return 1

    # --- Encoding, then JSON syntax ---
    try:
        with open(json_path, 'r', encoding='utf-8') as f:
            raw = f.read()
    except UnicodeDecodeError as e:
        print(f"FAIL: {json_path} is not UTF-8 (save it as UTF-8)")
        print(f"  {e}")
        return 1
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as e:
        print(f"FAIL: JSON syntax error in {json_path}")
        print(f"  Line {e.lineno}, Column {e.colno}: {e.msg}")
        # Show the offending line for context
        lines = raw.splitlines()
        if 0 < e.lineno <= len(lines):
            print(f"  >>> {lines[e.lineno - 1]}")
        return 1

    # --- Top-level must be a dict ---
    if not isinstance(data, dict):
        print(f"FAIL: Top-level JSON must be an object, got {type(data).__name__}")
        return 1

    # --- note-key near-misses (warnings, never errors: a real property named
    #     'comment' is legal — see README "Comments and reserved keys") ---
    note_warnings = []
    _warn_note_keys(data, '', False, note_warnings)
    for w in note_warnings:
        print(f"WARNING: {w}")

    # --- sequence_settings ---
    ss = data.get('sequence_settings')
    if ss is None:
        errors.append("Missing required key: 'sequence_settings'")
    elif not isinstance(ss, dict):
        errors.append(f"'sequence_settings' must be an object, got {type(ss).__name__}")
    else:
        if not ss.get('level_path'):
            errors.append("Missing required key: 'sequence_settings.level_path'")
        if not ss.get('sequence_path'):
            errors.append("Missing required key: 'sequence_settings.sequence_path'")

        # Render settings (optional, but validate if present)
        rs = ss.get('render_settings')
        if rs is not None:
            if not isinstance(rs, dict):
                errors.append(f"'render_settings' must be an object, got {type(rs).__name__}")
            else:
                res = rs.get('resolution')
                if res is not None:
                    if not isinstance(res, list) or len(res) != 2:
                        errors.append(f"'render_settings.resolution' must be [width, height], got {res}")
                if 'use_mrq' in rs:
                    # Soft warning, not an error: old configs keep working.
                    print("WARNING: 'render_settings.use_mrq' is obsolete and ignored — "
                          "Movie Render Queue is the only renderer (legacy capture removed 2026-07-06)")
                aa = rs.get('aa_method')
                if aa is not None:
                    _aa_valid = {'project', 'none', 'fxaa', 'temporal_aa', 'msaa', 'tsr'}
                    if not isinstance(aa, str) or \
                            (aa.lower() not in _aa_valid and not aa.upper().startswith('AAM_')):
                        errors.append(f"'render_settings.aa_method' must be one of "
                                      f"{sorted(_aa_valid)} or a raw AAM_* enum name, got {aa!r}")
                ago = rs.get('apply_game_overrides')
                if ago is not None and not isinstance(ago, bool):
                    errors.append(f"'render_settings.apply_game_overrides' must be true/false, got {ago!r}")
                mao = rs.get('mrq_alpha_output')
                if mao is not None and not isinstance(mao, bool):
                    errors.append(f"'render_settings.mrq_alpha_output' must be true/false or null, got {mao!r}")

        fos = ss.get('force_overwrite_sequence')
        if fos is not None and not isinstance(fos, bool):
            errors.append(f"'sequence_settings.force_overwrite_sequence' must be "
                          f"true/false, got {fos!r}")

        # actor_names: "report" | "refuse" — judged by the module the editor side uses.
        if 'actor_names' in ss:
            import importlib.util
            import pathlib
            _an = pathlib.Path(__file__).resolve().parent / "actor_names.py"
            _an_spec = importlib.util.spec_from_file_location("actor_names", _an)
            _an_mod = importlib.util.module_from_spec(_an_spec)
            _an_spec.loader.exec_module(_an_mod)
            try:
                _an_mod.parse_mode(ss['actor_names'])
            except ValueError as e:
                errors.append(str(e))

        # length_seconds / fps (consumed by create_sequence + DilationMap)
        # NOTE: 10.0 and 30 are the editor's defaults, dilation_map.DEFAULT_LENGTH_SECONDS / DEFAULT_FPS,
        # written out here because this file loads dilation_map only to check a time_dilation.
        ls = ss.get('length_seconds', 10.0)
        if not _is_number(ls) or ls <= 0:
            errors.append(f"'sequence_settings.length_seconds' must be a positive number, got {ls!r}")
        # A whole number: the engine's frame rate is an integer (unreal.FrameRate truncates 29.97 to 29).
        # 30.0 passes; the editor takes int(fps).
        fps = ss.get('fps', 30)
        if not _is_number(fps) or fps <= 0 or not float(fps).is_integer():
            errors.append(f"'sequence_settings.fps' must be a positive whole number (no fractional "
                          f"frame rates), got {fps!r}")

    # --- time_dilation (validated through the same engine-free math the editor uses) ---
    td = data.get('time_dilation')
    if td is not None and isinstance(ss, dict):
        try:
            import importlib.util
            import pathlib
            _dm = pathlib.Path(__file__).resolve().parent / "dilation_map.py"
            _spec = importlib.util.spec_from_file_location("dilation_map", _dm)
            _mod = importlib.util.module_from_spec(_spec)
            _spec.loader.exec_module(_mod)
            length_for_dm = ss.get('length_seconds', 10.0)
            if _is_number(length_for_dm) and length_for_dm > 0:
                _mod.DilationMap.from_config(td, length_for_dm)   # raises ValueError on bad curves
        except ValueError as e:
            errors.append(f"'time_dilation' invalid: {e}")
        except Exception as e:                                    # import/other — surface, don't crash
            errors.append(f"'time_dilation' could not be validated: {e}")

    # --- actors (optional, but validate entries if present) ---
    actors = data.get('actors')
    if actors is not None:
        if not isinstance(actors, list):
            errors.append(f"'actors' must be an array, got {type(actors).__name__}")
        else:
            for i, actor in enumerate(actors):
                if not isinstance(actor, dict):
                    errors.append(f"actors[{i}] must be an object")
                    continue
                if not actor.get('name'):
                    errors.append(f"actors[{i}] missing required 'name' field")

                # keyframes: consumed by convert_keyframes (kf['time'] raw KeyError)
                # and add_actor_transform_track (tangent_in[0..8] raw IndexError) — M4.
                kfs = actor.get('keyframes')
                if kfs is not None and not isinstance(kfs, list):
                    errors.append(f"actors[{i}].keyframes must be an array")
                elif kfs:
                    for j, k in enumerate(kfs):
                        ctx = f"actors[{i}].keyframes[{j}]"
                        if not isinstance(k, dict):
                            errors.append(f"{ctx} must be an object")
                            continue
                        t = k.get('time')
                        if not _is_number(t) or t < 0:
                            errors.append(f"{ctx}.time must be a non-negative number, got {t!r}")
                        for prop in ('location', 'rotation', 'scale'):
                            if prop in k:
                                _check_vec3(errors, f"{ctx}.{prop}", k[prop])
                        for prop in ('tangent_in', 'tangent_out'):
                            tv = k.get(prop)
                            if tv is not None and not (isinstance(tv, list) and len(tv) == 9
                                    and all(_is_number(v) for v in tv)):
                                errors.append(f"{ctx}.{prop} must be exactly 9 numbers "
                                              f"(one per transform channel), got {tv!r}")
                        if 'interp' in k and k['interp'] not in ('linear', 'cubic', 'constant'):
                            errors.append(f"{ctx}.interp must be linear|cubic|constant, "
                                          f"got {k['interp']!r}")

                vkfs = actor.get('variable_keyframes')
                if vkfs is not None and not isinstance(vkfs, list):
                    errors.append(f"actors[{i}].variable_keyframes must be an array")
                elif vkfs:
                    for j, k in enumerate(vkfs):
                        if not isinstance(k, dict) or not _is_number(k.get('time')):
                            errors.append(f"actors[{i}].variable_keyframes[{j}] must be an "
                                          f"object with a numeric 'time'")

                evs = actor.get('events')
                if evs is not None and not isinstance(evs, list):
                    errors.append(f"actors[{i}].events must be an array")
                elif evs:
                    for j, e in enumerate(evs):
                        if (not isinstance(e, dict)
                                or not _is_number(e.get('time'))
                                or not e.get('event')):
                            errors.append(f"actors[{i}].events[{j}] must be an object with "
                                          f"numeric 'time' and non-empty 'event'")

                spawn = actor.get('spawn')
                if spawn is not None:
                    if not isinstance(spawn, dict):
                        errors.append(f"actors[{i}].spawn must be an object")
                    else:
                        if not (spawn.get('actor_class') or spawn.get('class')):
                            errors.append(f"actors[{i}].spawn missing 'actor_class' (or 'class')")
                        for prop in ('location', 'rotation'):
                            if prop in spawn:
                                _check_vec3(errors, f"actors[{i}].spawn.{prop}", spawn[prop])

    # --- context (consumed by keyframes.add_context_keys) ---
    context_errors, context_warnings = check_context(
        data.get('context'), ss.get('length_seconds', 10.0) if isinstance(ss, dict) else None)
    errors.extend(context_errors)
    for w in context_warnings:
        print(f"WARNING: {w}")

    # --- camera_cuts (consumed by add_camera_cut_track: cut['time'], cut['camera']) ---
    cuts = data.get('camera_cuts')
    if cuts is not None:
        if not isinstance(cuts, list):
            errors.append(f"'camera_cuts' must be an array, got {type(cuts).__name__}")
        else:
            for i, cut in enumerate(cuts):
                if (not isinstance(cut, dict)
                        or not _is_number(cut.get('time'))
                        or not cut.get('camera')):
                    errors.append(f"camera_cuts[{i}] must be an object with numeric 'time' "
                                  f"and non-empty 'camera'")

    # --- Report ---
    if errors:
        print(f"FAIL: Config validation errors in {os.path.basename(json_path)}:")
        for e in errors:
            print(f"  - {e}")
        return 1

    print(f"OK: {os.path.basename(json_path)} passed validation")
    return 0


if __name__ == '__main__':
    if len(sys.argv) < 2:
        print("Usage: python validate_json.py <config.json>")
        sys.exit(1)
    sys.exit(validate(sys.argv[1]))
