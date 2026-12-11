"""Pure-logic tests for keyframes.py under the fake unreal module (conftest.py).
Engine behavior is covered by tests/manual/ live runs, not here."""
import sys

import keyframes as kf


def test_make_rotator_maps_config_order_to_named_axes():
    # Config rotation is [Roll, Pitch, Yaw] (README). Kwargs make the mapping
    # immune to the C++-vs-Python positional-order trap (review M3).
    kf.make_rotator((1.0, 2.0, 3.0))
    sys.modules['unreal'].Rotator.assert_called_with(roll=1.0, pitch=2.0, yaw=3.0)


# --- H3: omitted keyframe properties hold the PREVIOUS keyframe ---

INIT_LOC, INIT_ROT, INIT_SCALE = (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), (1.0, 1.0, 1.0)


def _values(kfs):
    return [vals for _, vals in
            kf.resolve_keyframe_values(kfs, INIT_LOC, INIT_ROT, INIT_SCALE)]


def test_omitted_property_holds_previous_keyframe_not_initial():
    vals = _values([
        {'time': 0.0, 'location': (1, 1, 1), 'rotation': (0, 0, 90)},
        {'time': 1.0, 'rotation': (0, 0, 180)},       # location omitted
        {'time': 2.0, 'location': (5, 5, 5)},          # rotation omitted — must hold 180
    ])
    assert vals[1][:3] == [1, 1, 1]                    # location held from t0
    assert vals[2][3:6] == [0, 0, 180]                 # held from t1; old code snapped to initial (0,0,0)


def test_scale_holds_previous():
    vals = _values([
        {'time': 0.0, 'scale': (2, 2, 2)},
        {'time': 1.0, 'location': (1, 0, 0)},          # scale omitted — must stay 2
    ])
    assert vals[1][6:] == [2, 2, 2]


def test_first_keyframe_defaults_seed_from_initial():
    vals = _values([{'time': 0.0, 'location': (3, 3, 3)}])
    assert vals[0][3:6] == [0, 0, 0]                    # rotation from initial
    assert vals[0][6:] == [1, 1, 1]                     # scale from initial


def test_keyframes_are_sorted_by_time_before_holding():
    vals = _values([
        {'time': 2.0, 'location': (9, 9, 9)},           # arrives first, belongs last
        {'time': 0.0, 'location': (1, 1, 1), 'rotation': (0, 0, 45)},
        {'time': 1.0, 'rotation': (0, 0, 90)},
    ])
    assert vals[0][:3] == [1, 1, 1]
    assert vals[2][:3] == [9, 9, 9]
    assert vals[2][3:6] == [0, 0, 90]                    # held from the t=1 key


# --- Reserved `.` prefix: tool-only keys, never passed to the engine ---
#
# `variables` / `variable_keyframes` / struct dicts key their entries by Unreal
# property paths, component labels and struct fields. The dot is the ONE character
# Unreal forbids in all of those, so a leading dot reserves a namespace that
# provably cannot collide. An "_" prefix would NOT: `_DebugScale` is a legal name.

from unittest.mock import MagicMock


def test_reserved_prefix_is_the_dot_not_the_underscore():
    assert kf.is_reserved_key('.comment')
    assert kf.is_reserved_key('.struct')
    assert kf.is_reserved_key('.anything_we_add_later')   # open namespace
    assert not kf.is_reserved_key('_DebugScale')          # a legal UE property
    assert not kf.is_reserved_key('_comment')             # old name, no longer special
    assert not kf.is_reserved_key('CameraComponent.CurrentFocalLength')


def test_struct_text_omits_reserved_keys_but_keeps_underscore_named_fields():
    text = kf.dict_to_struct_text(
        {'.comment': 'note', '.struct': True, 'Hours': 14, '_Raw': 2})
    assert '.comment' not in text and 'note' not in text
    assert '.struct' not in text
    assert 'Hours=14' in text
    assert '_Raw=2' in text                       # underscore field survives


def test_explicit_type_dict_tolerates_a_comment():
    v = {'type': 'float', 'value': 100, '.comment': 'focal length'}
    assert kf.is_explicit_type(v)
    assert not kf.is_struct_dict(v)               # still not a struct
    assert kf.parse_variable_value(v) == (100.0, 'float')


def test_comment_in_variables_never_reaches_the_engine():
    actor = MagicMock()
    kf.apply_initial_variables(actor, {'.comment': 'why this rig', 'FloatValue': 1.5})
    names = [c.args[0] for c in actor.set_editor_property.call_args_list]
    assert names == ['FloatValue']                # comment dropped, real var set


def test_underscore_named_variable_still_reaches_the_engine():
    actor = MagicMock()
    kf.apply_initial_variables(actor, {'_DebugScale': 2.0})
    names = [c.args[0] for c in actor.set_editor_property.call_args_list]
    assert names == ['_DebugScale']               # the prefix-rule regression


def test_comment_in_variable_keyframes_creates_no_track():
    """A note inside a variable_keyframes entry must not become a junk
    MovieSceneStringTrack bound to a nonexistent property.

    CHARACTERIZATION, not a regression guard: a DOTTED key also fails the
    Component.Property split, so this still passes with is_reserved_key stubbed
    out. It had teeth under the old exact-`_comment` rule. What actually pins the
    `.` prefix is test_struct_text_omits_reserved_keys... (the leak) and
    test_reserved_key_is_skipped_before_path_resolution_no_warning (the rule).
    """
    seq, binding, actor = MagicMock(), MagicMock(), MagicMock()
    kf.add_variable_tracks(seq, binding, [
        {'time': 0.0, '.comment': 'ramp the focal length', 'FloatValue': 1.0},
        {'time': 1.0, 'FloatValue': 2.0},
    ], actor)
    track = binding.add_track.return_value
    named = [c.args[0] for c in track.set_property_name_and_path.call_args_list]
    assert '.comment' not in named
    assert named == ['FloatValue']


def test_reserved_key_is_skipped_before_path_resolution_no_warning():
    """A leading-dot key must be skipped by RULE, not by accidentally failing the
    Component.Property split (which logged `Component '' not found`)."""
    import sys as _s
    fake = _s.modules['unreal']
    fake.log_warning.reset_mock()
    actor = MagicMock()
    kf.apply_initial_variables(actor, {'.comment': 'a note'})
    msgs = [str(c.args[0]) for c in fake.log_warning.call_args_list]
    assert not any("not found" in m for m in msgs), msgs


# --- DVS optical mode: dotted struct paths must keep passing through ---

def test_resolve_property_target_passes_dotted_struct_path_through(monkeypatch):
    # Contract (DVS optical mode; EDVSInputMode in DVSTypes.h): the FIRST path
    # segment selects the component; the ENTIRE remainder — including further dots
    # into structs like PostProcessSettings — is handed to sequencer untouched
    # (set_property_name_and_path resolves nested struct paths engine-side).
    comp = object()
    monkeypatch.setattr(kf, 'find_component_by_label', lambda actor, ref: None)
    monkeypatch.setattr(kf, 'find_component_by_class_name',
                        lambda actor, ref: comp if ref == 'DVSSensor' else None)
    target, prop = kf.resolve_property_target(
        object(), 'DVSSensor.PostProcessSettings.DepthOfFieldFocalDistance')
    assert target is comp
    assert prop == 'PostProcessSettings.DepthOfFieldFocalDistance'


# --- TimeDilationKey: its default interp is what DilationMap gives a key without one ---

def test_time_dilation_key_default_interp_is_dilation_maps_default():
    from dilation_map import DilationMap
    from_dataclass = DilationMap.from_config([kf.TimeDilationKey(0.0, 0.5), kf.TimeDilationKey(4.0, 2.0)], 10)
    from_dict = DilationMap.from_config([{'time': 0.0, 'value': 0.5}, {'time': 4.0, 'value': 2.0}], 10)
    assert from_dataclass.world_keys() == from_dict.world_keys() == [(0.0, 0.5, 'constant'), (4.0, 2.0, 'constant')]


# --- resolve_actor: a spawned actor gets the config's name as its label, never a suffixed one ---

class _FakeActor:
    def __init__(self, label):
        self.label = label

    def get_actor_label(self):
        return self.label

    def set_actor_label(self, label):
        self.label = label

    def get_fname(self):
        return self.label


def test_resolve_actor_keeps_the_name_when_the_spawned_default_label_equals_it(monkeypatch):
    # {"name": "CineCameraActor", "spawn": {"actor_class": "CineCameraActor"}}: no level actor has the label, and
    # the spawned one's default label IS the name. It used to be relabelled "CineCameraActor_1" with a warning.
    level = []

    def spawn(cfg):
        level.append(_FakeActor(cfg["actor_class"]))
        return level[-1]

    warned = []
    monkeypatch.setattr(kf, "unreal", type("U", (), {"log": staticmethod(lambda m: None),
                                                     "log_warning": staticmethod(warned.append),
                                                     "log_error": staticmethod(lambda m: None)}))
    monkeypatch.setattr(kf, "find_actor_by_label", lambda label: next((a for a in level if a.label == label), None))
    monkeypatch.setattr(kf, "spawn_actor", spawn)
    monkeypatch.setattr(kf, "_stamp_rs_name", lambda actor, name, tags: None)
    monkeypatch.setattr(kf, "apply_initial_variables", lambda actor, variables: None)
    actor, spawnable = kf.resolve_actor({"name": "CineCameraActor", "spawn": {"actor_class": "CineCameraActor"}})
    assert actor.get_actor_label() == "CineCameraActor" and spawnable is True
    assert warned == []


# --- apply_initial_variables: every variable that does not set stops the run under strict_variables ---

import pytest


class _Comp:
    """A component named "Comp" whose properties cannot be read (so no struct sets)."""

    def get_name(self):
        return "Comp"

    def get_class(self):
        return type("C", (), {"get_name": staticmethod(lambda: "SomeComponent")})()

    def get_editor_property(self, name):
        raise RuntimeError(f"no property {name}")


class _VarActor(_FakeActor):
    def get_components_by_class(self, cls):
        return [_Comp()]


_UNSET_VARIABLES = [
    {"NoSuchComp.Prop": 1},                       # the component is not found
    {"Comp.Config.LogEpsilon": 0.001},            # a struct field that does not set
    {"Comp.MyStruct": {"Hours": 14}},             # a struct dict that does not set
    {"Comp.Config.LogEpsilon": {"Hours": 14}},    # a dict on a struct-field path: nothing can set it
]


def _quiet_unreal(monkeypatch, warned):
    monkeypatch.setattr(kf, "unreal", type("U", (), {"log": staticmethod(lambda m: None),
                                                     "log_warning": staticmethod(warned.append),
                                                     "log_error": staticmethod(lambda m: None),
                                                     "ActorComponent": object}))


@pytest.mark.parametrize("variables", _UNSET_VARIABLES)
def test_a_variable_that_does_not_set_stops_the_run_under_strict_variables(monkeypatch, variables):
    _quiet_unreal(monkeypatch, [])
    monkeypatch.setattr(kf, "STRICT_VARIABLES", True)
    with pytest.raises(kf.StrictVariableError):
        kf.apply_initial_variables(_VarActor("A"), variables)


@pytest.mark.parametrize("variables", _UNSET_VARIABLES)
def test_a_variable_that_does_not_set_warns_without_strict_variables(monkeypatch, variables):
    warned = []
    _quiet_unreal(monkeypatch, warned)
    monkeypatch.setattr(kf, "STRICT_VARIABLES", False)
    kf.apply_initial_variables(_VarActor("A"), variables)
    assert any(next(iter(variables)) in w for w in warned)


# --- context key actors (RS ADR-0047, the render route) ---

from types import SimpleNamespace

_TICKS = SimpleNamespace(numerator=24000, denominator=1)   # UE's default tick resolution


def _plan(context):
    return {p.key: p.keys for p in kf.plan_context_keys(context, _TICKS)}


def test_context_plan_one_actor_per_key_each_with_an_empty_key_at_zero():
    plan = _plan([{"time": 0.0, "values": {"trial": "t07"}},
                  {"time": 33.7, "values": {"trial": "t08", "phase": "settling"}}])
    assert list(plan) == ["phase", "trial"]                   # sorted by key
    # A key declared at 0 REPLACES the "" key: one key at tick 0, not two.
    assert plan["trial"] == [(0, "t07"), (808800, "t08")]
    # A key first declared late reads "" from 0, not its first value (the string channel's first-key rule).
    assert plan["phase"] == [(0, ""), (808800, "settling")]


def test_context_plan_a_removal_keys_an_empty_value_from_its_time_on():
    plan = _plan([{"time": 1.0, "values": {"phase": "warmup"}},
                  {"time": 2.5, "values": {"phase": ""}}])
    assert plan["phase"] == [(0, ""), (24000, "warmup"), (60000, "")]


def test_context_plan_a_key_only_ever_removed_gets_no_actor():
    # It changes nothing, and an actor would claim the key for the whole sequence (decision A).
    assert _plan([{"time": 0, "values": {"phase": ""}}, {"time": 1, "values": {"trial": "a"}}]) == \
        {"trial": [(0, ""), (24000, "a")]}


def test_context_plan_a_removal_before_the_first_set_is_harmless():
    assert _plan([{"time": 1, "values": {"phase": ""}}, {"time": 2, "values": {"phase": "x"}}])["phase"] == \
        [(0, ""), (24000, ""), (48000, "x")]


def test_context_plan_times_go_to_ticks_as_every_other_track_does():
    # world_time_to_frame's number (world time 1:1: the slomo track does dilation at playback).
    plan = _plan([{"time": 1.0 / 3.0, "values": {"k": "v"}}])
    assert plan["k"][1][0] == kf.world_time_to_ticks(1.0 / 3.0, _TICKS) == 8000


def test_context_plan_ignores_notes_and_plans_nothing_for_no_context():
    assert kf.plan_context_keys(None, _TICKS) == [] and kf.plan_context_keys([], _TICKS) == []
    assert list(_plan([{"time": 0, ".comment": "n", "values": {"k": "v", ".comment": "n"}}])) == ["k"]


def test_context_plan_refuses_a_context_that_breaks_the_rules():
    with pytest.raises(kf.ContextConfigError, match=r"context\[0\]\.values key 'a\.b'"):
        kf.plan_context_keys([{"time": 0, "values": {"a.b": "c"}}], _TICKS)


class _FakeUnreal:
    class MovieSceneSpawnTrack:
        pass

    class MovieSceneStringTrack:
        pass

    MovieSceneTimeUnit = SimpleNamespace(TICK_RESOLUTION="ticks")
    FrameNumber = staticmethod(lambda v: SimpleNamespace(value=v))
    Vector = staticmethod(lambda *a: a)
    Rotator = staticmethod(lambda *a: a)
    EditorActorSubsystem = object
    log = log_warning = log_error = staticmethod(lambda m: None)


class _SpawnTrack(_FakeUnreal.MovieSceneSpawnTrack):
    def __init__(self, sections):
        self._sections = sections

    def get_sections(self):
        return self._sections


class _StringTrack:
    def __init__(self, keys):
        self.keys = keys

    def set_property_name_and_path(self, name, path):
        assert (name, path) == ("Value", "Value")

    def add_section(self):
        keys = self.keys
        channel = SimpleNamespace(add_key=lambda frame, value, sub, unit: keys.append((frame.value, value)))
        return SimpleNamespace(set_range=lambda s, e: None, get_all_channels=lambda: [channel])


def _spawn_section(active=True, start=None, end=None, default=True, key_values=()):
    return SimpleNamespace(
        is_active=lambda: active,
        has_start_frame=lambda: start is not None, get_start_frame_seconds=lambda: start,
        has_end_frame=lambda: end is not None, get_end_frame_seconds=lambda: end,
        get_all_channels=lambda: [SimpleNamespace(
            has_default=lambda: True, get_default=lambda: default,
            get_keys=lambda: [SimpleNamespace(get_value=lambda v=v: v) for v in key_values])])


class _KeyActor:
    """Records every property set on it; a tag write by any route marks it."""

    def __init__(self):
        self.props, self.tags_touched, self.label = {}, False, None

    def set_actor_label(self, label):
        self.label = label

    def set_editor_property(self, name, value):
        if name.lower() == "tags":
            self.tags_touched = True
        self.props[name] = value

    def get_editor_property(self, name):
        return self.props.get(name)

    def __setattr__(self, name, value):
        if name == "tags":
            object.__setattr__(self, "tags_touched", True)
        object.__setattr__(self, name, value)


class _Binding:
    def __init__(self, spawn_sections):
        self.spawn = _SpawnTrack(spawn_sections)
        self.strings = []

    def is_valid(self):
        return True

    def get_tracks(self):
        return [self.spawn]

    def add_track(self, cls):
        assert cls is _FakeUnreal.MovieSceneStringTrack
        self.strings.append([])
        return _StringTrack(self.strings[-1])


def _build(monkeypatch, context, spawn_sections=None, seen=None, class_path=None):
    """Run add_context_keys against fakes. `seen` gets 'spawned', 'destroyed' (actors) and 'templates' (the
    properties each actor held when it was bound); returns add_context_keys' bindings."""
    seen = {} if seen is None else seen
    seen.update(spawned=[], destroyed=[], templates=[])

    class Subsystem:
        def spawn_actor_from_class(self, cls, loc, rot):
            assert cls == "RsContextKeyClass"
            seen["spawned"].append(_KeyActor()); return seen["spawned"][-1]

        def destroy_actor(self, actor):
            seen["destroyed"].append(actor)

    fake = _FakeUnreal()
    loads = class_path or kf.CONTEXT_KEY_CLASS_PATH
    fake.load_class = lambda outer, path: "RsContextKeyClass" if path == loads else None
    fake.get_editor_subsystem = lambda cls: Subsystem()
    monkeypatch.setattr(kf, "unreal", fake)

    def bind(sequence, actor, spawnable=False, name=None):
        assert spawnable, "a key actor is only ever a spawnable"
        seen["templates"].append(dict(actor.props))     # what the spawnable's template is copied from
        return _Binding(spawn_sections if spawn_sections is not None else [_spawn_section()])

    monkeypatch.setattr(kf, "create_actor_binding", bind)
    sequence = SimpleNamespace(get_tick_resolution=lambda: _TICKS,
                               get_playback_start=lambda: 0, get_playback_end=lambda: 300,
                               get_playback_start_seconds=lambda: 0.0, get_playback_end_seconds=lambda: 10.0)
    return kf.add_context_keys(sequence, context)


_CONTEXT = [{"time": 0.0, "values": {"trial": "t07"}}, {"time": 33.7, "values": {"trial": "t08", "phase": "s"}}]


def test_context_build_one_spawnable_per_key_its_key_set_before_binding_and_no_tags(monkeypatch):
    seen = {}
    bindings = _build(monkeypatch, _CONTEXT, seen=seen)
    assert list(bindings) == ["phase", "trial"]
    assert seen["templates"] == [{"key": "phase"}, {"key": "trial"}]   # Key is in the template; nothing else
    assert not any(a.tags_touched for a in seen["spawned"])             # no RS_Track, no RS_Name
    assert seen["destroyed"] == seen["spawned"]                         # no temp actor stays in the level
    assert bindings["phase"].strings == [[(0, ""), (808800, "s")]]
    assert bindings["trial"].strings == [[(0, "t07"), (808800, "t08")]]


def test_context_build_never_goes_through_resolve_actor(monkeypatch):
    def refuse(*a, **k):
        raise AssertionError("key actors bypass resolve_actor and its tagging")

    monkeypatch.setattr(kf, "resolve_actor", refuse)
    monkeypatch.setattr(kf, "apply_tags", refuse)
    monkeypatch.setattr(kf, "_stamp_rs_name", refuse)
    assert set(_build(monkeypatch, _CONTEXT)) == {"phase", "trial"}


@pytest.mark.parametrize("why, sections", [
    ("a section that starts late", [_spawn_section(start=1.0)]),
    ("a section that ends early", [_spawn_section(end=9.0)]),
    ("an inactive section", [_spawn_section(active=False)]),
    ("a section that spawns nothing by default", [_spawn_section(default=False)]),
    ("a section keyed off", [_spawn_section(key_values=(True, False))]),
    ("no section", []),
])
def test_context_build_stops_when_the_spawnable_does_not_exist_from_the_first_frame(monkeypatch, why, sections):
    seen = {}
    with pytest.raises(kf.ContextBuildError, match="first recorded frame"):
        _build(monkeypatch, _CONTEXT, spawn_sections=sections, seen=seen)
    # The build stopped at the first key, and its temp actor did not stay in the editor level.
    assert len(seen["spawned"]) == 1 and seen["destroyed"] == seen["spawned"], why


def test_context_build_passes_a_section_bounded_exactly_on_the_playback_range(monkeypatch):
    assert set(_build(monkeypatch, _CONTEXT, spawn_sections=[_spawn_section(start=0.0, end=10.0)])) == \
        {"phase", "trial"}


def test_context_build_stops_when_the_key_class_does_not_load(monkeypatch):
    seen = {}
    with pytest.raises(kf.ContextBuildError, match="does not load"):
        _build(monkeypatch, _CONTEXT, seen=seen, class_path="/Script/Elsewhere.NotTheKeyClass")
    assert seen["spawned"] == []


def test_context_build_with_no_context_spawns_nothing(monkeypatch):
    seen = {}
    assert _build(monkeypatch, None, seen=seen) == {} and seen["spawned"] == []
