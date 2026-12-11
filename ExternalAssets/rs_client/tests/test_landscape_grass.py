"""start_recording's `landscape_grass` option (RS ADR-0036): the client sends it only when asked,
as given (the server checks it), reads the session's record back, and refuses a server that ignored it. (The
testbed's stage runner passes stage.json's value through: its stages/tests/test_runner_landscape_grass.py.)"""
from __future__ import annotations

import json
from pathlib import Path

import pytest

from rs_client import core as c

_SCHEMA = Path(__file__).resolve().parents[3] / "Schema" / "rs_api.schema.json"
_OK = {"session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1", "refused_sensors": []}


def test_sends_the_mode_and_reads_the_record(stub_server):
    stub_server.result = dict(_OK, landscape_grass="deterministic")
    s = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1", landscape_grass="deterministic")
    assert stub_server.last_request["params"]["landscape_grass"] == "deterministic"
    assert s.landscape_grass == "deterministic"


def test_absent_sends_nothing_and_reads_the_servers_record(stub_server):
    stub_server.result = dict(_OK, landscape_grass="none")
    s = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1")
    assert "landscape_grass" not in stub_server.last_request["params"]
    assert s.landscape_grass == "none", "a world without landscape grass records none"


def test_the_mode_goes_to_the_server_as_given(stub_server):
    # The server's params check matches it ignoring case and refuses another word: one place for the
    # check (testbed 2.1d T3a). The client refused "Deterministic" before the wire, which the server takes.
    stub_server.result = dict(_OK, landscape_grass="deterministic")
    s = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1", landscape_grass="Deterministic")
    assert stub_server.last_request["params"]["landscape_grass"] == "Deterministic"
    assert s.landscape_grass == "deterministic"


def test_a_server_that_ignored_it_is_refused_and_the_session_stopped(stub_server):
    stub_server.results = [dict(_OK),
                           {"frames_captured": 0, "timesteps_skipped": 0, "output_path": "x", "exports_flushed": True,
                            "exports_skipped": 0}]
    with pytest.raises(c.RsApiError, match="landscape_grass"):
        c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1", landscape_grass="deterministic")
    assert stub_server.last_request["method"] == "stop_recording"


def test_previous_session_carries_its_record(stub_server):
    stub_server.result = dict(_OK, landscape_grass="engine", previous_session={
        "session_name": "Auto", "output_root": "RealisticSensors", "frames_captured": 3,
        "timesteps_skipped": 0, "exports_flushed": True, "landscape_grass": "deterministic"})
    s = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1", force=True)
    assert s.previous.landscape_grass == "deterministic"


def test_recording_context_passes_it_through(stub_server):
    stub_server.results = [dict(_OK, landscape_grass="deterministic"),
                           {"frames_captured": 0, "timesteps_skipped": 0, "output_path": "x", "exports_flushed": True,
                            "exports_skipped": 0}]
    with c.RsClient(stub_server.endpoint, timeout_s=5).recording(session_name="S1", landscape_grass="deterministic") as s:
        assert s.landscape_grass == "deterministic"


def test_schema_declares_the_option_and_the_record():
    m = json.loads(_SCHEMA.read_text(encoding="utf-8"))["methods"]["start_recording"]
    assert m["params"]["properties"]["landscape_grass"]["enum"] == ["engine", "deterministic"]
    assert "landscape_grass" in m["returns"]["required"]
    assert m["returns"]["properties"]["landscape_grass"]["enum"] == ["engine", "deterministic", "none"]
    assert m["returns"]["properties"]["previous_session"]["properties"]["landscape_grass"]["enum"] == \
        ["engine", "deterministic", "none"]
