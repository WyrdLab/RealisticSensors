"""A session sensor that could not start is named in the recording replies, and the client is loud about it.

A sensor that asks for another data asset or label tag prefix than its world's is refused at its start (RS ADR-0051):
the session took it in, but it is not initialized and records nothing. Its folder was free, so it
is not in ``refused_sensors``; ``start_recording`` and ``get_recording_status`` name it in
``not_initialized_sensors`` (schema 2026-11-15.2). The client carries the ids, warns on start, and reads a reply
without the field (an older server) as none.
"""
from __future__ import annotations

import json
import logging
from pathlib import Path

from rs_client import core as c

_PLUGIN = Path(__file__).resolve().parents[3]
_SCHEMA = _PLUGIN / "Schema" / "rs_api.schema.json"
_STARTED = {"session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1", "refused_sensors": []}


def test_start_recording_reads_and_warns(stub_server, caplog):
    stub_server.behavior = "ok"
    stub_server.result = dict(_STARTED, not_initialized_sensors=["Truck_B::Seg"])
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        session = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1")
    assert session.not_initialized_sensors == ("Truck_B::Seg",)
    assert "Truck_B::Seg" in caplog.text and "NOT STARTED" in caplog.text, "a sensor that did not start is loud"


def test_start_recording_none_and_older_server(stub_server, caplog):
    stub_server.behavior = "ok"
    for result in (dict(_STARTED, not_initialized_sensors=[]), dict(_STARTED)):
        stub_server.result = result
        caplog.clear()
        with caplog.at_level(logging.WARNING, logger="rs_client"):
            session = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1")
        assert session.not_initialized_sensors == ()
        assert "NOT STARTED" not in caplog.text


def test_get_recording_status_reads_it(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"is_recording": True, "refused_sensors": [], "not_initialized_sensors": ["Truck_B::Seg"]}
    status = c.RsClient(stub_server.endpoint, timeout_s=5).get_recording_status()
    assert status.not_initialized_sensors == ("Truck_B::Seg",)
    stub_server.result = {"is_recording": False, "refused_sensors": []}
    assert c.RsClient(stub_server.endpoint, timeout_s=5).get_recording_status().not_initialized_sensors == ()


def test_schema_declares_it_required_in_both_replies():
    methods = json.loads(_SCHEMA.read_text(encoding="utf-8"))["methods"]
    for method in ("start_recording", "get_recording_status"):
        returns = methods[method]["returns"]
        assert "not_initialized_sensors" in returns["required"], method
        assert returns["properties"]["not_initialized_sensors"]["items"] == {"$ref": "#/definitions/sensor_id"}
