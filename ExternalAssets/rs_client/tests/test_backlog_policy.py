"""start_recording's `backlog_policy` (testbed perf 3d step 7, owner's decision 4): "wait" (the default) or "drop",
checked by the client before anything is sent, sent always; the replies' `frames_dropped_by_policy` and the status's
`backlog_policy` read back; a session that dropped frames by its policy is not refused at stop (it asked for them)."""
from __future__ import annotations

import json
import logging
from pathlib import Path

import pytest

from rs_client import core as c

_SCHEMA = Path(__file__).resolve().parents[3] / "Schema" / "rs_api.schema.json"
_OK = {"session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1", "refused_sensors": []}
_STOPPED = {"frames_captured": 4, "timesteps_skipped": 0, "output_path": "x", "exports_flushed": True,
            "exports_skipped": 0, "export_waits": 0, "export_wait_ms": 0.0}


def _client(stub_server):
    return c.RsClient(stub_server.endpoint, timeout_s=5)


def test_wait_is_the_default_and_is_sent(stub_server):
    stub_server.result = dict(_OK)
    _client(stub_server).start_recording(session_name="S1")
    assert stub_server.last_request["params"]["backlog_policy"] == "wait"


def test_drop_is_sent(stub_server):
    stub_server.result = dict(_OK)
    _client(stub_server).start_recording(session_name="S1", backlog_policy="drop")
    assert stub_server.last_request["params"]["backlog_policy"] == "drop"


@pytest.mark.parametrize("bad", ["sometimes", "Drop", "WAIT", "", None, 1])
def test_anything_else_is_refused_before_the_wire(stub_server, bad):
    with pytest.raises(ValueError, match="backlog_policy"):
        _client(stub_server).start_recording(session_name="S1", backlog_policy=bad)
    assert stub_server.requests == [], "nothing was sent"


def test_recording_passes_it_through(stub_server):
    stub_server.results = [dict(_OK), dict(_STOPPED, frames_dropped_by_policy=0)]
    with _client(stub_server).recording(session_name="S1", backlog_policy="drop"):
        pass
    assert stub_server.requests[0]["params"]["backlog_policy"] == "drop"
    assert stub_server.requests[-1]["method"] == "stop_recording"


def test_status_reports_the_policy_and_the_drops(stub_server):
    stub_server.result = {"is_recording": True, "session_id": "S1", "frames_captured": 9, "timesteps_skipped": 0,
                          "exports_skipped": 0, "export_waits": 0, "export_wait_ms": 0.0,
                          "frames_dropped_by_policy": 3, "backlog_policy": "drop", "refused_sensors": []}
    status = _client(stub_server).get_recording_status()
    assert status.backlog_policy == "drop"
    assert status.frames_dropped_by_policy == 3


def test_an_older_reply_reads_as_none(stub_server):
    stub_server.result = {"is_recording": False, "frames_captured": 0, "timesteps_skipped": 0, "exports_skipped": 0,
                          "export_waits": 0, "export_wait_ms": 0.0, "refused_sensors": []}
    status = _client(stub_server).get_recording_status()
    assert status.backlog_policy is None and status.frames_dropped_by_policy is None


def test_previous_session_carries_them(stub_server):
    stub_server.result = dict(_OK, previous_session=dict(
        _STOPPED, session_name="Auto", output_root="RealisticSensors", frames_dropped_by_policy=2, backlog_policy="drop"))
    s = _client(stub_server).start_recording(session_name="S1", force=True)
    assert s.previous is not None
    assert s.previous.backlog_policy == "drop" and s.previous.frames_dropped_by_policy == 2


def test_stop_returns_the_drops_and_does_not_raise(stub_server, caplog):
    stub_server.result = dict(_STOPPED, frames_dropped_by_policy=5)
    with caplog.at_level(logging.INFO, logger=c.logger.name):
        reply = _client(stub_server).stop_recording()
    assert reply["frames_dropped_by_policy"] == 5
    assert any("dropped 5 whole frame(s)" in r.getMessage() for r in caplog.records)


def test_stop_still_raises_on_skipped_files(stub_server):
    stub_server.result = dict(_STOPPED, exports_skipped=1, frames_dropped_by_policy=5)
    with pytest.raises(c.RsExportsSkippedError):
        _client(stub_server).stop_recording()


def test_the_schema_declares_the_parameter_and_the_reply_fields():
    methods = json.loads(_SCHEMA.read_text(encoding="utf-8"))["methods"]
    param = methods["start_recording"]["params"]["properties"]["backlog_policy"]
    assert param["enum"] == ["wait", "drop"] and param["default"] == "wait"
    assert "frames_dropped_by_policy" in methods["stop_recording"]["returns"]["required"]
    assert "frames_dropped_by_policy" in methods["get_recording_status"]["returns"]["required"]
    previous = methods["start_recording"]["returns"]["properties"]["previous_session"]
    assert {"frames_dropped_by_policy", "backlog_policy"} <= set(previous["required"])
