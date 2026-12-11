"""exports_skipped: a file the export queue refused fails the caller that stopped the session.

The server's export queue is bounded (``MaxPendingExports``). A file submitted to a full queue
was not written; each sensor's ``frames_exported`` still counted the frame, so a session that
lost files read as complete (RS ADR-0041). The server now makes the game thread wait for the
queue, and counts per session both the waits and the files it still refused.

The check lives at ONE seam: ``RsClient.stop_recording`` raises ``RsExportsSkippedError`` when
the stopped session lost files. Everything that stops a session goes through it — the
``recording()`` context manager, the testbed's stage harness, every script — so none of them has to
remember to look at the reply (the harness's own tests: the testbed's stages/tests/test_runner_exports_skipped.py).
"""
from __future__ import annotations

import json
import logging
from pathlib import Path

import pytest

from rs_client import core as c

_PLUGIN = Path(__file__).resolve().parents[3]
_SCHEMA = _PLUGIN / "Schema" / "rs_api.schema.json"
_START = {"session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1", "refused_sensors": []}


def _returns(method: str) -> dict:
    return json.loads(_SCHEMA.read_text(encoding="utf-8"))["methods"][method]["returns"]


def _stop_reply(skipped) -> dict:
    reply = {"frames_captured": 55, "timesteps_skipped": 0, "output_path": "D:/P/Saved/RealisticSensors/S1",
             "exports_flushed": True, "export_waits": 0, "export_wait_ms": 0.0}
    if skipped is not None:
        reply["exports_skipped"] = skipped
    return reply


def _client(stub_server) -> c.RsClient:
    stub_server.behavior = "ok"
    return c.RsClient(stub_server.endpoint, timeout_s=5)


# ---------------------------------------------------------------------------- stop_recording

def test_stop_recording_returns_a_whole_session(stub_server):
    stub_server.result = _stop_reply(0)
    assert _client(stub_server).stop_recording()["exports_skipped"] == 0


def test_stop_recording_raises_on_a_session_that_lost_files(stub_server):
    stub_server.result = _stop_reply(270)
    with pytest.raises(c.RsExportsSkippedError) as e:
        _client(stub_server).stop_recording()
    assert "IS stopped" in str(e.value) and "270 file(s)" in str(e.value)
    assert e.value.result["exports_skipped"] == 270 and e.value.result["frames_captured"] == 55
    # Not an RsApiError: an `except RsApiError` degradation handler must not swallow it.
    assert not isinstance(e.value, c.RsApiError)


def test_stop_recording_opt_out_returns_the_reply_and_warns(stub_server, caplog):
    stub_server.result = _stop_reply(4)
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        reply = _client(stub_server).stop_recording(allow_skipped_exports=True)
    assert reply["exports_skipped"] == 4
    assert "4 file(s)" in caplog.text and "allowed by the caller" in caplog.text


@pytest.mark.parametrize("allow", [False, True])
def test_stop_recording_refuses_a_reply_without_the_count(stub_server, allow):
    # A server that does not send the count cannot vouch for the files: absence is not "0",
    # and opting out of the skip check does not make a malformed reply well formed.
    stub_server.result = _stop_reply(None)
    with pytest.raises(c.RsApiError) as e:
        _client(stub_server).stop_recording(allow_skipped_exports=allow)
    assert e.value.code == -32603 and "exports_skipped" in e.value.message


def test_stop_recording_refuses_a_count_that_is_not_an_integer(stub_server):
    stub_server.result = dict(_stop_reply(None), exports_skipped=False)
    with pytest.raises(c.RsApiError, match="exports_skipped"):
        _client(stub_server).stop_recording()


# ---------------------------------------------------------------------------- recording()

def test_recording_context_raises_when_the_session_lost_files(stub_server):
    stub_server.results = [dict(_START), _stop_reply(3)]
    with pytest.raises(c.RsExportsSkippedError, match=r"3 file\(s\)"):
        with _client(stub_server).recording(session_name="S1"):
            pass
    assert stub_server.last_request["method"] == "stop_recording"


def test_recording_context_opt_out(stub_server, caplog):
    stub_server.results = [dict(_START), _stop_reply(3)]
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        with _client(stub_server).recording(session_name="S1", allow_skipped_exports=True):
            pass
    assert "3 file(s)" in caplog.text


def test_recording_context_does_not_mask_the_body(stub_server, caplog):
    # The body's own failure propagates; the session is still stopped, and its loss is logged.
    stub_server.results = [dict(_START), _stop_reply(3)]
    with caplog.at_level(logging.ERROR, logger="rs_client"):
        with pytest.raises(ValueError, match="the body's own"):
            with _client(stub_server).recording(session_name="S1"):
                raise ValueError("the body's own")
    assert stub_server.last_request["method"] == "stop_recording"
    assert "3 file(s)" in caplog.text


def test_recording_context_raises_a_stop_that_failed(stub_server):
    # A stop the server refused used to be logged and swallowed: the block then "succeeded"
    # with a session that may still be recording.
    stub_server.results = [dict(_START)]
    client = _client(stub_server)
    with pytest.raises(c.RsApiError):
        with client.recording(session_name="S1"):
            stub_server.behavior = "rpc_error"


# ---------------------------------------------------------------------------- the other replies

def test_get_recording_status_reads_the_export_account(stub_server):
    stub_server.result = {"is_recording": True, "session_id": "S1", "frames_captured": 40,
                          "timesteps_skipped": 0, "exports_skipped": 3, "export_waits": 12,
                          "export_wait_ms": 480.5}
    status = _client(stub_server).get_recording_status()
    assert (status.exports_skipped, status.export_waits, status.export_wait_ms) == (3, 12, 480.5)


def test_a_taken_over_session_that_lost_files_is_a_warning_not_an_error(stub_server, caplog):
    # That session was not this caller's: start_recording reports its loss and carries on.
    stub_server.result = dict(_START, previous_session={
        "session_id": "S0", "session_name": "S0", "output_root": "RealisticSensors",
        "output_path": "D:/P/Saved/RealisticSensors/S0", "mode": "FixedTimestep",
        "timestep_seconds": 0.1, "frames_captured": 9, "timesteps_skipped": 0,
        "exports_flushed": True, "exports_skipped": 2, "export_waits": 7, "export_wait_ms": 91.0})
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        session = _client(stub_server).start_recording(force=True)
    prev = session.previous
    assert prev is not None
    assert (prev.exports_skipped, prev.export_waits, prev.export_wait_ms) == (2, 7, 91.0)
    assert "S0" in caplog.text and "LOST 2 file(s)" in caplog.text


def test_a_taken_over_session_that_lost_nothing_is_silent(stub_server, caplog):
    stub_server.result = dict(_START, previous_session={
        "session_id": "S0", "session_name": "S0", "frames_captured": 9, "timesteps_skipped": 0,
        "exports_flushed": True, "exports_skipped": 0, "export_waits": 0, "export_wait_ms": 0.0})
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        _client(stub_server).start_recording(force=True)
    assert "LOST" not in caplog.text


def test_schema_requires_the_export_account_on_every_recording_reply():
    # The server always writes the counts (0 when nothing was refused or waited for), so the
    # schema requires them.
    for where, obj in {
        "get_recording_status": _returns("get_recording_status"),
        "start_recording.previous_session": _returns("start_recording")["properties"]["previous_session"],
        "stop_recording": _returns("stop_recording"),
    }.items():
        for field, kind in (("exports_skipped", "integer"), ("export_waits", "integer"),
                            ("export_wait_ms", "number")):
            assert obj["properties"][field]["type"] == kind, f"{where}.{field}"
            assert field in obj.get("required", []), f"{where} does not require {field}"
