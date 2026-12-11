import importlib.util, json, pathlib

_DIR = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("validate_json", _DIR / "validate_json.py")
vj = importlib.util.module_from_spec(spec); spec.loader.exec_module(vj)


def _write(tmp_path, obj):
    p = tmp_path / "c.json"; p.write_text(json.dumps(obj)); return str(p)


def _ok_base():
    return {"sequence_settings": {"level_path": "/Game/Maps/M", "sequence_path": "/Game/Seq/S"}}


def test_valid_config_passes(tmp_path):
    assert vj.validate(_write(tmp_path, _ok_base())) == 0


def test_bad_length_seconds_fails(tmp_path):
    c = _ok_base(); c["sequence_settings"]["length_seconds"] = 0
    assert vj.validate(_write(tmp_path, c)) == 1


def test_non_numeric_fps_fails(tmp_path):
    c = _ok_base(); c["sequence_settings"]["fps"] = "thirty"
    assert vj.validate(_write(tmp_path, c)) == 1


def test_cubic_time_dilation_rejected_preflight(tmp_path):
    c = _ok_base()
    c["time_dilation"] = [{"time": 0.0, "value": 1.0},
                          {"time": 2.0, "value": 0.25, "interp": "cubic"}]
    assert vj.validate(_write(tmp_path, c)) == 1   # DilationMap raises on cubic


def test_nonpositive_dilation_value_rejected(tmp_path):
    c = _ok_base()
    c["time_dilation"] = [{"time": 0.0, "value": 0.0}]
    assert vj.validate(_write(tmp_path, c)) == 1


def test_valid_linear_dilation_passes(tmp_path):
    c = _ok_base(); c["sequence_settings"]["length_seconds"] = 5.0
    c["time_dilation"] = [{"time": 0.0, "value": 1.0},
                          {"time": 2.0, "value": 0.5, "interp": "linear"},
                          {"time": 4.0, "value": 1.0}]
    assert vj.validate(_write(tmp_path, c)) == 0


def _with_rs(**rs):
    c = _ok_base(); c["sequence_settings"]["render_settings"] = rs; return c


def test_aa_method_friendly_names_pass(tmp_path):
    for aa in ("none", "fxaa", "temporal_aa", "msaa", "tsr", "project", "TSR"):
        assert vj.validate(_write(tmp_path, _with_rs(aa_method=aa))) == 0, aa


def test_aa_method_raw_enum_name_passes(tmp_path):
    assert vj.validate(_write(tmp_path, _with_rs(aa_method="AAM_TEMPORAL_AA"))) == 0


def test_aa_method_unknown_fails(tmp_path):
    assert vj.validate(_write(tmp_path, _with_rs(aa_method="ultra"))) == 1
    assert vj.validate(_write(tmp_path, _with_rs(aa_method=4))) == 1


def test_apply_game_overrides_must_be_bool(tmp_path):
    assert vj.validate(_write(tmp_path, _with_rs(apply_game_overrides=False))) == 0
    assert vj.validate(_write(tmp_path, _with_rs(apply_game_overrides="no"))) == 1


def test_mrq_alpha_output_tristate(tmp_path):
    assert vj.validate(_write(tmp_path, _with_rs(mrq_alpha_output=None))) == 0
    assert vj.validate(_write(tmp_path, _with_rs(mrq_alpha_output=True))) == 0
    assert vj.validate(_write(tmp_path, _with_rs(mrq_alpha_output=0))) == 1


# --- M4: malformed-config shapes must die in pre-flight, not in-editor ---

def _with_actor(**actor):
    c = _ok_base(); actor.setdefault("name", "A"); c["actors"] = [actor]; return c


def test_keyframe_missing_time_fails(tmp_path):
    c = _with_actor(keyframes=[{"location": [0, 0, 0]}])
    assert vj.validate(_write(tmp_path, c)) == 1


def test_keyframe_negative_time_fails(tmp_path):
    c = _with_actor(keyframes=[{"time": -1.0}])
    assert vj.validate(_write(tmp_path, c)) == 1


def test_keyframe_bad_vec3_fails(tmp_path):
    c = _with_actor(keyframes=[{"time": 0.0, "location": [1, 2]}])
    assert vj.validate(_write(tmp_path, c)) == 1
    c = _with_actor(keyframes=[{"time": 0.0, "rotation": "up"}])
    assert vj.validate(_write(tmp_path, c)) == 1


def test_keyframe_short_tangent_fails(tmp_path):
    # code indexes tangent_in[0..8] — anything but 9 numbers is an in-editor IndexError
    c = _with_actor(keyframes=[{"time": 0.0, "tangent_in": [1, 2, 3]}])
    assert vj.validate(_write(tmp_path, c)) == 1


def test_keyframe_bad_interp_fails(tmp_path):
    c = _with_actor(keyframes=[{"time": 0.0, "interp": "smooth"}])
    assert vj.validate(_write(tmp_path, c)) == 1


def test_good_keyframes_pass(tmp_path):
    c = _with_actor(keyframes=[
        {"time": 0.0, "location": [0, 0, 0], "rotation": [0, 0, 0], "interp": "cubic",
         "tangent_in": [0] * 9, "tangent_out": [0] * 9},
        {"time": 1.0, "location": [10, 0, 0]}])
    assert vj.validate(_write(tmp_path, c)) == 0


def test_variable_keyframe_missing_time_fails(tmp_path):
    c = _with_actor(variable_keyframes=[{"FloatValue": 1.0}])
    assert vj.validate(_write(tmp_path, c)) == 1


def test_event_missing_fields_fails(tmp_path):
    c = _with_actor(events=[{"time": 0.0}])              # no 'event'
    assert vj.validate(_write(tmp_path, c)) == 1
    c = _with_actor(events=[{"event": "Init"}])          # no 'time'
    assert vj.validate(_write(tmp_path, c)) == 1


def test_spawn_missing_class_and_bad_vectors_fail(tmp_path):
    c = _with_actor(spawn={"location": [0, 0, 0]})       # no actor_class/class
    assert vj.validate(_write(tmp_path, c)) == 1
    c = _with_actor(spawn={"actor_class": "CineCameraActor", "rotation": [0, 0]})
    assert vj.validate(_write(tmp_path, c)) == 1


def test_camera_cut_shapes(tmp_path):
    c = _ok_base(); c["camera_cuts"] = [{"camera": "Cam"}]          # no time
    assert vj.validate(_write(tmp_path, c)) == 1
    c = _ok_base(); c["camera_cuts"] = [{"time": 0.0}]              # no camera
    assert vj.validate(_write(tmp_path, c)) == 1
    c = _ok_base(); c["camera_cuts"] = [{"time": 0.0, "camera": "Cam"}]
    assert vj.validate(_write(tmp_path, c)) == 0


def test_force_overwrite_sequence_must_be_bool(tmp_path):
    c = _ok_base(); c["sequence_settings"]["force_overwrite_sequence"] = "yes"
    assert vj.validate(_write(tmp_path, c)) == 1
    c = _ok_base(); c["sequence_settings"]["force_overwrite_sequence"] = True
    assert vj.validate(_write(tmp_path, c)) == 0
    c = _ok_base(); c["sequence_settings"]["force_overwrite_sequence"] = False
    assert vj.validate(_write(tmp_path, c)) == 0


def test_actor_names_must_be_report_or_refuse(tmp_path):
    for good in ("report", "refuse"):
        c = _ok_base(); c["sequence_settings"]["actor_names"] = good
        assert vj.validate(_write(tmp_path, c)) == 0
    # No third value and no off switch: a level's names are always looked at.
    for bad in ("off", "Refuse", "", True, False, 0):
        c = _ok_base(); c["sequence_settings"]["actor_names"] = bad
        assert vj.validate(_write(tmp_path, c)) == 1, bad
    assert vj.validate(_write(tmp_path, _ok_base())) == 0          # absent: the default


# --- note-key near-misses: warn (never fail) on notes missing the '.' prefix ---

def test_legacy_underscore_comment_warns_anywhere_but_passes(tmp_path, capsys):
    c = _ok_base(); c["_comment"] = "old-style note"
    assert vj.validate(_write(tmp_path, c)) == 0
    out = capsys.readouterr().out
    assert "WARNING" in out and "'_comment'" in out and "'.comment'" in out


def test_legacy_underscore_struct_warns_in_struct_dict(tmp_path, capsys):
    c = _with_actor(variables={"Schedule": {"_struct": True, "Hours": 14}})
    assert vj.validate(_write(tmp_path, c)) == 0
    out = capsys.readouterr().out
    assert "'.struct'" in out and "Schedule._struct" in out


def test_legacy_key_warns_once_not_twice_inside_variables(tmp_path, capsys):
    # '_comment' inside variables matches both rules — must produce ONE warning
    c = _with_actor(variables={"_comment": "note", "FloatValue": 1.0})
    assert vj.validate(_write(tmp_path, c)) == 0
    assert capsys.readouterr().out.count("WARNING") == 1


def test_note_like_key_in_variables_warns(tmp_path, capsys):
    c = _with_actor(variables={"comment": "silently a property path", "FloatValue": 1.0})
    assert vj.validate(_write(tmp_path, c)) == 0
    out = capsys.readouterr().out
    assert "property path" in out and "'.comment'" in out


def test_note_like_key_in_variable_keyframes_warns(tmp_path, capsys):
    c = _with_actor(variable_keyframes=[{"time": 0.0, "note": "hi", "FloatValue": 1.0}])
    assert vj.validate(_write(tmp_path, c)) == 0
    out = capsys.readouterr().out
    assert "variable_keyframes[0].note" in out


def test_note_like_key_case_insensitive_in_struct_dict(tmp_path, capsys):
    c = _with_actor(variables={"Schedule": {"Note": "cased", "Hours": 14}})
    assert vj.validate(_write(tmp_path, c)) == 0
    assert "Schedule.Note" in capsys.readouterr().out


def test_note_like_keys_inert_outside_property_contexts(tmp_path, capsys):
    # fixed-vocabulary levels ignore unknown keys — no warning there
    c = _with_actor(comment="actor-level unknown key is inert",
                    keyframes=[{"time": 0.0, "note": "inert here too"}])
    c["note"] = "top-level inert"
    assert vj.validate(_write(tmp_path, c)) == 0
    assert "WARNING" not in capsys.readouterr().out


def test_dot_prefixed_keys_never_warn(tmp_path, capsys):
    c = _with_actor(variables={".comment": "proper note", "FloatValue": 1.0,
                               "Schedule": {".struct": True, ".comment": "n", "Hours": 14}})
    c[".comment"] = "top-level note"
    assert vj.validate(_write(tmp_path, c)) == 0
    assert "WARNING" not in capsys.readouterr().out


def test_a_file_that_is_not_utf8_fails_with_a_fail_line_not_a_traceback(tmp_path, capsys):
    # A UTF-16 file, as Notepad can save one: its byte-order mark is not UTF-8.
    p = tmp_path / "c.json"; p.write_bytes(b"\xff\xfe{}")
    assert vj.validate(str(p)) == 1
    out = capsys.readouterr().out
    assert out.startswith("FAIL: ") and "not UTF-8" in out


# --- a JSON true/false is not a number (Python's bool is an int) ---

import pytest


def _actor(**fields):
    return {"name": "A", **fields}


@pytest.mark.parametrize("where, edit", [
    ("keyframe location", lambda c: c.update(actors=[_actor(keyframes=[{"time": 0, "location": [True, 0, 0]}])])),
    ("spawn rotation", lambda c: c.update(actors=[_actor(spawn={"actor_class": "X", "rotation": [0, False, 0]})])),
    ("tangent_in", lambda c: c.update(actors=[_actor(keyframes=[{"time": 0, "tangent_in": [True] + [0] * 8}])])),
    ("variable_keyframes time", lambda c: c.update(actors=[_actor(variable_keyframes=[{"time": True, "P": 1}])])),
    ("events time", lambda c: c.update(actors=[_actor(events=[{"time": False, "event": "Go"}])])),
    ("camera_cuts time", lambda c: c.update(camera_cuts=[{"time": True, "camera": "A"}])),
    ("length_seconds", lambda c: c["sequence_settings"].update(length_seconds=True)),
    ("fps", lambda c: c["sequence_settings"].update(fps=True)),
])
def test_a_bool_is_refused_where_a_number_is_due(tmp_path, where, edit):
    c = _ok_base(); edit(c)
    assert vj.validate(_write(tmp_path, c)) == 1, where


def test_the_numbers_beside_the_bool_cases_still_pass(tmp_path):
    c = _ok_base()
    c["sequence_settings"].update(length_seconds=2, fps=30)
    c["actors"] = [_actor(keyframes=[{"time": 0, "location": [1, 0.5, 0], "tangent_in": [0.0] * 9}],
                          spawn={"actor_class": "X", "rotation": [0, 0, 90]},
                          variable_keyframes=[{"time": 1, "P": True}], events=[{"time": 0.5, "event": "Go"}])]
    c["camera_cuts"] = [{"time": 0, "camera": "A"}]
    assert vj.validate(_write(tmp_path, c)) == 0


def test_a_bool_time_dilation_value_is_refused(tmp_path):
    c = _ok_base(); c["time_dilation"] = [{"time": 0.0, "value": True}]
    assert vj.validate(_write(tmp_path, c)) == 1


# --- fps: a positive whole number (no fractional frame rates: the engine's frame rate is an integer) ---

@pytest.mark.parametrize("fps, rc", [(30, 0), (30.0, 0), (24, 0), (29.97, 1), (0.5, 1), (True, 1), (0, 1), (-30, 1)])
def test_fps_must_be_a_positive_whole_number(tmp_path, fps, rc):
    c = _ok_base(); c["sequence_settings"]["fps"] = fps
    assert vj.validate(_write(tmp_path, c)) == rc


# --- context (RS ADR-0047, "Keys and values"): checked before any render ---

def _ctx(*entries):
    c = _ok_base(); c["context"] = list(entries); return c


def test_a_good_context_passes(tmp_path, capsys):
    c = _ctx({"time": 0.0, "values": {"trial": "t07"}},
             {"time": 33.7, "values": {"trial": "t08", "phase": "settling", ".comment": "a note"}},
             {"time": 40, "values": {"phase": ""}, ".comment": "phase ends"})
    c["sequence_settings"]["length_seconds"] = 60.0     # every time before the end
    assert vj.validate(_write(tmp_path, c)) == 0
    assert "WARNING" not in capsys.readouterr().out


def test_no_context_and_an_empty_context_pass():
    assert vj.check_context(None) == ([], [])
    assert vj.check_context([]) == ([], [])


@pytest.mark.parametrize("why, context, needle", [
    ("not a list", {"time": 0, "values": {"a": "b"}}, "'context' must be an array"),
    ("an entry not an object", ["x"], "context[0] must be an object"),
    ("an unknown entry key", [{"time": 0, "values": {"a": "b"}, "value": "c"}], "context[0] has an unknown key 'value'"),
    ("no time", [{"values": {"a": "b"}}], "context[0].time"),
    ("a negative time", [{"time": -0.5, "values": {"a": "b"}}], "context[0].time"),
    ("a bool time", [{"time": True, "values": {"a": "b"}}], "context[0].time"),
    ("a string time", [{"time": "1", "values": {"a": "b"}}], "context[0].time"),
    ("an infinite time", [{"time": float("inf"), "values": {"a": "b"}}], "context[0].time"),
    ("a NaN time", [{"time": float("nan"), "values": {"a": "b"}}], "context[0].time"),
    ("values not an object", [{"time": 0, "values": ["a"]}], "context[0].values must be an object"),
    ("no values", [{"time": 0}], "context[0].values must be an object"),
    ("empty values", [{"time": 0, "values": {}}], "context[0].values must hold at least one key"),
    ("only a note in values", [{"time": 0, "values": {".comment": "x"}}], "context[0].values must hold at least one key"),
    ("an empty key", [{"time": 0, "values": {"": "b"}}], "context[0].values key ''"),
    ("a dot in a key", [{"time": 0, "values": {"a.b": "c"}}], "would read as nesting"),
    ("a space in a key", [{"time": 0, "values": {"a b": "c"}}], "context[0].values key 'a b'"),
    ("a non-ASCII letter in a key", [{"time": 0, "values": {"trïal": "c"}}], "only A-Z, a-z, 0-9"),
    ("a 65-character key", [{"time": 0, "values": {"k" * 65: "c"}}], "this one has 65"),
    ("a number value", [{"time": 0, "values": {"a": 1}}], "context[0].values['a']: a value is a string"),
    ("a bool value", [{"time": 0, "values": {"a": True}}], "context[0].values['a']: a value is a string"),
    ("a null value", [{"time": 0, "values": {"a": None}}], "context[0].values['a']: a value is a string"),
    ("a nested value", [{"time": 0, "values": {"a": {"b": "c"}}}], "context[0].values['a']: a value is a string"),
    ("a 1025-character value", [{"time": 0, "values": {"a": "v" * 1025}}], "this one has 1025"),
    ("two entries at one time", [{"time": 1, "values": {"a": "b"}}, {"time": 1, "values": {"c": "d"}}],
     "context[1].time 1 must be later"),
    ("times out of order", [{"time": 2, "values": {"a": "b"}}, {"time": 1, "values": {"a": "c"}}],
     "context[1].time 1 must be later"),
    ("keys that differ only in case", [{"time": 0, "values": {"trial": "a"}}, {"time": 1, "values": {"Trial": "b"}}],
     "context[1].values key 'Trial' differs only in case from 'trial'"),
])
def test_a_bad_context_is_refused_naming_the_entry_and_key(tmp_path, why, context, needle):
    errors, _ = vj.check_context(context)
    assert any(needle in e for e in errors), (why, errors)
    c = _ok_base(); c["context"] = context
    assert vj.validate(_write(tmp_path, c)) == 1, why


def test_the_value_and_key_lengths_at_the_limits_pass():
    # 64-character key, 1024-character value; and a value counted in code points, as Python's len():
    # 1024 emoji are 1024 characters (2048 UTF-16 units), as the C++ counts them.
    assert vj.check_context([{"time": 0, "values": {"k" * 64: "v" * 1024}},
                             {"time": 1, "values": {"e": "\U0001F600" * 1024}}]) == ([], [])
    errors, _ = vj.check_context([{"time": 0, "values": {"e": "\U0001F600" * 1025}}])
    assert errors and "this one has 1025" in errors[0]


def test_every_key_character_class_passes():
    assert vj.check_context([{"time": 0, "values": {"Az09_-": "x"}}]) == ([], [])


def test_a_removal_of_a_key_never_set_is_allowed_with_a_warning(tmp_path, capsys):
    errors, warnings = vj.check_context([{"time": 0, "values": {"phase": ""}},
                                         {"time": 1, "values": {"phase": "warmup"}},
                                         {"time": 2, "values": {"phase": ""}}])
    assert errors == []
    assert len(warnings) == 1 and "context[0].values['phase']" in warnings[0]
    assert vj.validate(_write(tmp_path, _ctx({"time": 0, "values": {"trail": ""}}))) == 0
    assert "WARNING: context[0].values['trail']" in capsys.readouterr().out


@pytest.mark.parametrize("value, why", [
    ("abc\u0000def", "NUL"),
    ("\u0000x", "NUL"),
    ("a\ud800b", "surrogate"),
])
def test_a_value_the_editor_would_cut_or_fail_on_is_refused(value, why):
    """A NUL would cut the value in the editor's str -> FString conversion; a lone surrogate fails it."""
    errors, _ = vj.check_context([{"time": 0, "values": {"k": value}}])
    assert len(errors) == 1 and why in errors[0] and "context[0]" in errors[0]


def test_a_huge_integer_time_is_refused_not_a_crash():
    """math.isfinite raises OverflowError on an int too large for a float: the check must answer."""
    errors, _ = vj.check_context([{"time": 10 ** 400, "values": {"k": "v"}}])
    assert len(errors) == 1 and "finite number" in errors[0]


def test_a_time_at_or_after_the_end_is_refused():
    """A key at or past length_seconds is outside the string section: it would never reach a frame."""
    ok = [{"time": 0, "values": {"k": "v"}}, {"time": 9.99, "values": {"k": "w"}}]
    assert vj.check_context(ok, 10.0) == ([], [])
    for t in (10.0, 11):
        errors, _ = vj.check_context([{"time": 0, "values": {"k": "v"}}, {"time": t, "values": {"k": "w"}}], 10.0)
        assert len(errors) == 1 and "context[1]" in errors[0] and "end" in errors[0]
    # Not checked without a usable length.
    assert vj.check_context([{"time": 99, "values": {"k": "v"}}]) == ([], [])
    assert vj.check_context([{"time": 99, "values": {"k": "v"}}], "x") == ([], [])
