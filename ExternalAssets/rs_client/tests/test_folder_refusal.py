"""A sensor whose output folder is already taken is REFUSED, and the reply names it.

Two hosts carrying one RS_Name value (or one FName in two sublevels) would put two sensors on
one folder, where they overwrite each other's files. The server refuses the second for the
session: start_recording lists every refused sensor in
``refused_sensors``, attach_sensor gives the new sensor's refusal in ``refused`` (null when it
was not). The client surfaces both, and the schema declares both.
"""
from __future__ import annotations

import json
import logging
from pathlib import Path

import pytest

from rs_client import core as c

_PLUGIN = Path(__file__).resolve().parents[3]
_SCHEMA = _PLUGIN / "Schema" / "rs_api.schema.json"

_REFUSAL = {
    "sensor_id": "Truck_B::Cam",
    "folder": "D:/P/Saved/RealisticSensors/S1/Truck/Cam",
    "taken_by": "Truck_A::Cam",
}


def _returns(method: str) -> dict:
    return json.loads(_SCHEMA.read_text(encoding="utf-8"))["methods"][method]["returns"]


def test_start_recording_reads_refused_sensors(stub_server, caplog):
    stub_server.behavior = "ok"
    stub_server.result = {"session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1",
                          "refused_sensors": [_REFUSAL]}
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        session = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1")
    assert session.refused_sensors == (c.RefusedSensor(**_REFUSAL),)
    assert "Truck_B::Cam" in caplog.text, "a refusal is loud on the client too"


def test_start_recording_nothing_refused(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1",
                          "refused_sensors": []}
    session = c.RsClient(stub_server.endpoint, timeout_s=5).start_recording(session_name="S1")
    assert session.refused_sensors == ()


def test_attach_sensor_reads_its_refusal(stub_server, caplog):
    stub_server.behavior = "ok"
    stub_server.result = {"sensor_id": "Truck_B::Cam", "is_initialized": False, "refused": _REFUSAL}
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        handle = c.RsClient(stub_server.endpoint, timeout_s=5).attach_sensor("Truck_B", "IMUSensor", name="Cam")
    assert handle.refused == c.RefusedSensor(**_REFUSAL)
    assert "Truck_A::Cam" in caplog.text


def test_attach_sensor_not_refused(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"sensor_id": "Truck_A::Cam", "is_initialized": True, "refused": None}
    handle = c.RsClient(stub_server.endpoint, timeout_s=5).attach_sensor("Truck_A", "IMUSensor", name="Cam")
    assert handle.refused is None


def test_schema_declares_the_refusal_fields():
    start = _returns("start_recording")
    assert "refused_sensors" in start["required"], "the server always writes refused_sensors"
    item = start["properties"]["refused_sensors"]["items"]
    assert item == {"$ref": "#/definitions/folder_refusal"}
    attach = _returns("attach_sensor")
    assert "refused" in attach["required"], "the server always writes refused (null when not refused)"
    # Strict attach (testbed 2.1d A2): a path that does not apply refuses the call, so no reply lists one.
    assert "skipped" not in attach["properties"]
    defs = json.loads(_SCHEMA.read_text(encoding="utf-8"))["definitions"]
    assert set(defs["folder_refusal"]["required"]) == {"sensor_id", "folder", "taken_by"}


def test_get_recording_status_reads_refused_sensors(stub_server):
    # A sensor refused on a MID-SESSION registration (an attach, a spawned actor's BeginPlay)
    # appears in no start_recording reply: the running session's status carries it.
    stub_server.behavior = "ok"
    stub_server.result = {"is_recording": True, "session_id": "S1", "frames_captured": 3,
                          "timesteps_skipped": 0, "refused_sensors": [_REFUSAL]}
    st = c.RsClient(stub_server.endpoint, timeout_s=5).get_recording_status()
    assert st.refused_sensors == (c.RefusedSensor(**_REFUSAL),)


def test_list_and_find_sensor_read_refused(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"sensors": [
        {"sensor_id": "Truck_A::Cam", "type_name": "IMUSensor", "is_initialized": True, "refused": None},
        {"sensor_id": "Truck_B::Cam", "type_name": "IMUSensor", "is_initialized": False, "refused": _REFUSAL},
    ]}
    rs = c.RsClient(stub_server.endpoint, timeout_s=5)
    listed = rs.list_sensors()
    assert [s.refused for s in listed] == [None, c.RefusedSensor(**_REFUSAL)]
    stub_server.result = {"sensor_id": "Truck_B::Cam", "type_name": "IMUSensor", "is_initialized": False,
                          "refused": _REFUSAL}
    assert rs.find_sensor("Truck_B", sensor_name="Cam").refused == c.RefusedSensor(**_REFUSAL)


def test_schema_declares_refused_on_status_and_sensor_listings():
    schema = json.loads(_SCHEMA.read_text(encoding="utf-8"))
    status = schema["methods"]["get_recording_status"]["returns"]
    assert "refused_sensors" in status["required"]
    assert status["properties"]["refused_sensors"]["items"] == {"$ref": "#/definitions/folder_refusal"}
    # list_sensors items and find_sensor's reply are both definitions.sensor_info.
    assert schema["methods"]["find_sensor"]["returns"] == {"$ref": "#/definitions/sensor_info"}
    assert schema["methods"]["list_sensors"]["returns"]["properties"]["sensors"]["items"] == {"$ref": "#/definitions/sensor_info"}
    info = schema["definitions"]["sensor_info"]
    assert "refused" in info["required"]
