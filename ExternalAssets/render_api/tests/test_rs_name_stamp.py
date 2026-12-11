"""render_api stamps RS_Name with the SANITIZED name.

The plugin refuses an RS_Name value that is not a safe folder name (it names the actor's
folder but was used raw for selection and the thermal level key: one actor, two names). A
render_api actor name is often an editor label with spaces ("Main Camera"), so render_api
stamps the value FSensorExportUtils::SanitizePathName would give it ("Main_Camera"), warns once
naming the original, and wires by that same value — so the folder, the TrackedActors name and
the sequencer wire all agree.
"""
from unittest.mock import MagicMock

import keyframes as kf

# The C++ cases (RealisticSensors.Export.SanitizePathName) — the two rules must not drift.
CASES = [
    ("Cam_1", "Cam_1"), ("Test Actor:1", "Test_Actor_1"), ('a/b\\c*?"<>|', "a_b_c______"),
    ("a\tb\x7f", "a_b_"), (".", "_"), ("..", "__"), ("Cam.", "Cam_"), ("CON", "_CON"),
    ("con.txt", "_con.txt"), ("Nul", "_Nul"), ("COM1", "_COM1"), ("LPT9", "_LPT9"),
    ("COM0", "COM0"), ("CONSOLE", "CONSOLE"), ("", "_"), ("Aux", "_Aux"),
]


def test_sanitize_matches_the_plugin_rule():
    for raw, clean in CASES:
        assert kf.sanitize_path_name(raw) == clean, raw


def test_rs_name_value_sanitizes_and_warns_once_naming_the_original(monkeypatch):
    warn = MagicMock()
    monkeypatch.setattr(kf.unreal, "log_warning", warn)
    assert kf.rs_name_value("Main Camera") == "Main_Camera"
    assert warn.call_count == 1 and "Main Camera" in warn.call_args[0][0]
    warn.reset_mock()
    assert kf.rs_name_value("Drone_1") == "Drone_1"
    warn.assert_not_called()


def test_wire_to_targets_the_stamped_value(monkeypatch):
    made = []

    class Wiring:
        def __init__(self):
            self.props = {}
            made.append(self)

        def set_editor_property(self, k, v):
            self.props[k] = v

    monkeypatch.setattr(kf.unreal, "RSSpawnWiring", Wiring)
    helpers = MagicMock()
    helpers.convert_to_wired_spawnable.return_value = True
    monkeypatch.setattr(kf.unreal, "RSSequencerBindingHelpers", helpers)
    kf._apply_spawn_wiring(object(), {"spawn": {"wire_to": {"actor": "Main Camera", "property": "Target"}}},
                           "Drone", True)
    assert made and made[0].props["target_actor"] == "Main_Camera"


# --- A sanitized RS_Name must name ONE actor (FindWireTarget matches case-insensitively) ---

import pytest


class _Actor:
    def __init__(self, label, tags=()):
        self.tags = list(tags)
        self._label = label

    def get_actor_label(self):
        return self._label


def test_config_names_that_sanitize_to_one_value_are_refused():
    # "Drone A", "Drone_A" and "Drone:A" all become Drone_A; "drone_a" matches it case-insensitively.
    with pytest.raises(kf.RsNameClashError, match="Drone_A"):
        kf.check_config_rs_names(["Drone A", "Drone_A", "Truck"])
    with pytest.raises(kf.RsNameClashError):
        kf.check_config_rs_names(["Drone:A", "drone_a"])
    kf.check_config_rs_names(["Drone A", "Drone B", None])   # distinct: fine


def test_stamping_a_value_another_actor_carries_is_refused():
    me = _Actor("Drone A")
    other = _Actor("Other", ["RS_Track", "RS_Name=drone_a"])
    with pytest.raises(kf.RsNameClashError, match="Other"):
        kf.check_rs_name_free("Drone_A", me, [me, other])
    # the actor's own earlier stamp (a rerun in the same editor session) is not a clash
    me.tags.append("RS_Name:Drone_A")
    kf.check_rs_name_free("Drone_A", me, [me, _Actor("Unrelated", ["RS_Name:Truck"])])
