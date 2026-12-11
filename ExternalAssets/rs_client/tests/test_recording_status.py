"""timesteps_skipped on the recording RPCs: the client reads it, the schema declares it.

FixedTimestep captures at most once per engine tick and carries at most one step
owed; the server counts the steps dropped beyond that. Every recording reply carries
the count, so a caller can tell a tick-bound run from a healthy one.
"""
from __future__ import annotations

import json
import re
from pathlib import Path

from rs_client import core as c

_PLUGIN = Path(__file__).resolve().parents[3]
_SCHEMA = _PLUGIN / "Schema" / "rs_api.schema.json"
_SUBSYSTEM_H = _PLUGIN / "Source" / "RealisticSensors" / "Public" / "Control" / "SensorWorldSubsystem.h"


def _returns(method: str) -> dict:
    return json.loads(_SCHEMA.read_text(encoding="utf-8"))["methods"][method]["returns"]


def test_get_recording_status_reads_timesteps_skipped(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {
        "is_recording": True, "session_id": "S1", "session_name": "S1",
        "output_root": "RealisticSensors", "output_path": "D:/P/Saved/RealisticSensors/S1",
        "frames_captured": 40, "mode": "FixedTimestep", "timestep_seconds": 0.1,
        "timesteps_skipped": 17,
    }
    st = c.RsClient(stub_server.endpoint, timeout_s=5).get_recording_status()
    assert st.timesteps_skipped == 17


def test_get_recording_status_not_recording_reads_zero(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"is_recording": False, "frames_captured": 0, "timesteps_skipped": 0}
    st = c.RsClient(stub_server.endpoint, timeout_s=5).get_recording_status()
    assert st.is_recording is False
    assert st.timesteps_skipped == 0


def test_get_recording_status_tolerates_a_server_without_the_field(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"is_recording": False, "frames_captured": 0}
    st = c.RsClient(stub_server.endpoint, timeout_s=5).get_recording_status()
    assert st.timesteps_skipped is None


def test_previous_session_reads_timesteps_skipped(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {
        "session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1",
        "previous_session": {
            "session_id": "S0", "session_name": "S0", "output_root": "RealisticSensors",
            "output_path": "D:/P/Saved/RealisticSensors/S0", "mode": "FixedTimestep",
            "timestep_seconds": 0.1, "frames_captured": 9, "timesteps_skipped": 3,
        },
    }
    session = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(force=True)
    assert session.previous is not None
    assert session.previous.timesteps_skipped == 3


def test_stop_recording_passes_timesteps_skipped_through(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"frames_captured": 12, "timesteps_skipped": 4,
                          "output_path": "D:/P/Saved/RealisticSensors/S1", "exports_skipped": 0}
    reply = c.RsClient(stub_server.endpoint, timeout_s=5).stop_recording()
    assert reply["timesteps_skipped"] == 4


def test_schema_requires_both_counters_on_every_recording_reply():
    # The server always writes both counters, so the schema requires both, everywhere.
    replies = {
        "get_recording_status": _returns("get_recording_status"),
        "start_recording.previous_session": _returns("start_recording")["properties"]["previous_session"],
        "stop_recording": _returns("stop_recording"),
    }
    for where, obj in replies.items():
        for field in ("frames_captured", "timesteps_skipped"):
            assert field in obj["properties"], f"{where} does not declare {field}"
            assert field in obj.get("required", []), f"{where} does not require {field}"

def test_schema_requires_exports_flushed_on_every_stop_reply():
    # StopRecording flushes the export queue (RS ADR-0034 Coverage); both replies that carry a
    # stopped session always write whether it drained.
    for where, obj in {
        "start_recording.previous_session": _returns("start_recording")["properties"]["previous_session"],
        "stop_recording": _returns("stop_recording"),
    }.items():
        assert obj["properties"]["exports_flushed"]["type"] == "boolean", where
        assert "exports_flushed" in obj.get("required", []), f"{where} does not require exports_flushed"


def test_schema_declares_the_timestep_refusal():
    start = json.loads(_SCHEMA.read_text(encoding="utf-8"))["methods"]["start_recording"]
    assert -32602 in start["errors"]
    schema_min = start["params"]["properties"]["timestep_seconds"]["minimum"]
    # The server refuses below USensorWorldSubsystem::MinFixedTimestep; it must BE the
    # schema's minimum, or the schema promises a floor the server does not enforce.
    m = re.search(r"MinFixedTimestep\s*=\s*([0-9.eE+-]+)f?;", _SUBSYSTEM_H.read_text(encoding="utf-8"))
    assert m, "MinFixedTimestep constant missing from SensorWorldSubsystem.h"
    assert float(m.group(1)) == schema_min
