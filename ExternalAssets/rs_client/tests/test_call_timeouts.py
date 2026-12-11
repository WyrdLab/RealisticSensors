"""The client's per-call timeout comes from the schema it ships (RS ADR-0044 decision 10).

A method whose schema entry carries ``x-worst-case-seconds`` waits the LONGER of that worst case times the
schema's ``x-timeout-margin`` and the client's ``timeout_s``; every other method waits ``timeout_s``
(default 30 s). An explicit ``timeout_s`` can only lengthen a call's wait, never shorten it below the
schema's bound: a caller knows things the schema cannot bound (a first capture's shader compile).
"""
from __future__ import annotations

import json
import pathlib

import pytest

from rs_client import RsClient, RsTransportError, method_timeout_s

_SCHEMA = json.loads((pathlib.Path(__file__).resolve().parents[1] / "rs_client" / "schema" / "rs_api.schema.json")
                     .read_text(encoding="utf-8"))

#: The schema's worst cases, written out (testbed 2.1d T3b; detach_sensor and start_recording's fresh
#: delete T3c; clear_stage_authoring, one destroyed sensor as detach_sensor's, T4a), so a change to one is a
#: change to this test too.
_WORST_S = {"solve_thermal_steady_state": 221, "thermal_diurnal_spinup": 45, "advance_thermal_seconds": 221,
            "capture": 6, "stop_recording": 6, "start_recording": 20, "detach_sensor": 51,
            "clear_stage_authoring": 51}


def test_the_schema_carries_exactly_these_worst_cases_and_margin_3():
    worst = {m: e["x-worst-case-seconds"] for m, e in _SCHEMA["methods"].items() if "x-worst-case-seconds" in e}
    assert worst == _WORST_S
    assert _SCHEMA["x-timeout-margin"] == 3


@pytest.mark.parametrize(("method", "default_s", "expected_s"), [
    # capture: 6 s x 3 = 18 s, longer than a 10 s client timeout ...
    ("capture", 10.0, 18.0),
    # ... and shorter than the default 30 s or a caller's 120 s (a golden's), which win.
    ("capture", 30.0, 30.0),
    ("capture", 120.0, 120.0),
    # solve: 221 s x 3 = 663 s, longer than 120 s; a caller's 900 s is longer still.
    ("solve_thermal_steady_state", 120.0, 663.0),
    ("solve_thermal_steady_state", 900.0, 900.0),
    # detach_sensor: 51 s x 3 = 153 s; S09's 240 s keeps its 240 s.
    ("detach_sensor", 30.0, 153.0),
    ("detach_sensor", 240.0, 240.0),
])
def test_a_method_with_a_worst_case_waits_the_longer_of_it_times_3_and_the_client_timeout(method, default_s, expected_s):
    assert method_timeout_s(method, default_s) == expected_s


def test_the_default_client_timeout_is_30_s():
    assert method_timeout_s("capture") == 30.0
    assert method_timeout_s("thermal_diurnal_spinup") == 135.0


def test_every_other_method_waits_the_client_timeout():
    others = sorted(set(_SCHEMA["methods"]) - set(_WORST_S))
    assert others
    for m in others:
        assert method_timeout_s(m) == 30.0
        assert method_timeout_s(m, 120.0) == 120.0
        assert method_timeout_s(m, 0.3) == 0.3


def test_a_slow_reply_within_the_computed_timeout_arrives(stub_server):
    # The client's own timeout is 0.3 s and the server answers after 1 s: a method without a worst case
    # times out, and a thermal march — whose timeout is its worst case times 3, minutes — gets its reply.
    stub_server.delay_s = 1.0
    stub_server.result = {"converged": True, "iterations": 5, "components": 1, "final_max_delta_c": 0.0}
    rs = RsClient(stub_server.endpoint, timeout_s=0.3)
    with pytest.raises(RsTransportError):
        rs.find_actors()
    assert rs.thermal.solve_thermal_steady_state(max_iterations=5) == stub_server.result
