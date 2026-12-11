"""The plugin's actor-name report on the recording replies, and how the client reads and says it.

Every output that writes an actor's name records the write in its game world's ledger, whoever
writes it — the world recorder, a Sensor Controller, a Manual sensor. The start_recording,
get_recording_status and stop_recording replies carry ``actor_names`` (schema
``actor_names_report``), built from the begin of the session the reply is about (``since_seq``):
``unnamed`` (objects written while one usable RS_Name tag did not name them), ``shared`` (names two
objects that existed at the same time were written under in one namespace) and four kinds of
Warning. The server refuses nothing for any of it. The client reads it into
:class:`~rs_client.core.ActorNamesReport` (the plugin's dicts kept as read) and never raises on it.
(How the testbed's stage harness says it: the testbed's stages/tests/test_warn_actor_names.py.) Replaces the shared-name and unnamed-actor lists of schema 2026-10-14.1.
"""
from __future__ import annotations

import json
import logging
from pathlib import Path

import pytest

from rs_client import core as c
import rs_client

_PLUGIN = Path(__file__).resolve().parents[3]
_SCHEMA = _PLUGIN / "Schema" / "rs_api.schema.json"

_WARNING_KINDS = ("shared_with_unwritten", "tracker_and_actor", "thermal_key", "renamed")

_CYL = {"actor": "/Game/Maps/Yard.Yard:PersistentLevel.BP_Drone_C_1", "name": "BP_Drone_C_1", "writers": ["tracked_actor"],
        "owners": ["world"], "spawned": True, "problems": "untagged", "reason": ""}
_BAD = {"actor": "/Game/Maps/Yard.Yard:PersistentLevel.BP_Crate_C_3", "name": "BP_Crate_C_3", "writers": ["sensor_host"],
        "owners": ["controller"], "spawned": True, "problems": "refused", "reason": ""}
_REASON = ("a child actor: its parent's component creates it again, so a tag set on it is not saved (... name it in "
           "the play world with Set RS Name ...)")
_CHILD = {"actor": "/Game/Maps/Yard.Yard:PersistentLevel.ChildActor_GEN_VARIABLE_Payload_CAT_0",
          "name": "ChildActor_GEN_VARIABLE_Payload_CAT_0", "writers": ["segmentation_instance"], "owners": ["world"],
          "spawned": False, "problems": "untagged", "reason": _REASON}
_GATE = {"actor": "/Game/Maps/Yard.Yard:PersistentLevel.StaticMeshActor_4", "name": "StaticMeshActor_4",
         "writers": ["tracked_actor"], "owners": ["world"], "spawned": False, "problems": "untagged", "reason": ""}


def _shared(name, namespace="folder|D:/P/Saved/RealisticSensors/S1", count=2):
    return {"name": name, "namespace": namespace, "actor_count": count,
            "actors": [{"actor": f"/Game/Maps/Yard.Yard:PersistentLevel.{name}_{chr(65 + i)}", "writers": ["sensor_host"],
                        "owners": ["controller"]} for i in range(min(count, 16))]}


_TRUCK = _shared("Truck")


def _report(unnamed=(), shared=(), unnamed_count=None, shared_count=None, since_seq=7, warnings=None):
    warnings = {k: list((warnings or {}).get(k, ())) for k in _WARNING_KINDS}
    counts = {k: len(v) for k, v in warnings.items()}
    return {"schema": "2026-10-19.1", "world": "/Game/Maps/UEDPIE_0_Yard.Yard", "since_seq": since_seq, "objects": 4,
            "unnamed_count": len(unnamed) if unnamed_count is None else unnamed_count, "unnamed": list(unnamed),
            "shared_count": len(shared) if shared_count is None else shared_count, "shared": list(shared),
            "warning_count": sum(counts.values()), "warning_counts": counts, "warnings": warnings,
            "thermal_keys_judged": True}


def _parsed(report: dict) -> c.ActorNamesReport:
    return c.actor_names_of({"actor_names": report})


_START = {"session_id": "S1", "output_path": "D:/P/Saved/RealisticSensors/S1", "refused_sensors": [],
          "cleared_existing": False, "landscape_grass": "engine"}
_STATUS = {"is_recording": True, "frames_captured": 0, "timesteps_skipped": 0, "exports_skipped": 0, "export_waits": 0,
           "export_wait_ms": 0.0, "refused_sensors": []}
_STOP = {"frames_captured": 55, "timesteps_skipped": 0, "output_path": "D:/P/Saved/RealisticSensors/S1",
         "exports_flushed": True, "exports_skipped": 0, "export_waits": 0, "export_wait_ms": 0.0}


def _schema() -> dict:
    return json.loads(_SCHEMA.read_text(encoding="utf-8"))


def _client(stub_server) -> c.RsClient:
    stub_server.behavior = "ok"
    return c.RsClient(stub_server.endpoint, timeout_s=5)


# ---------------------------------------------------------------------------- the three replies

def test_start_recording_reads_the_report_and_a_shared_name_is_loud(stub_server, caplog):
    stub_server.result = dict(_START, actor_names=_report([_CYL, _CHILD], [_TRUCK]))
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        session = _client(stub_server).start_recording(session_name="S1")
    names = session.actor_names
    assert isinstance(names, c.ActorNamesReport)
    assert names.since_seq == 7 and names.schema == "2026-10-19.1" and names.world.endswith("Yard")
    # The plugin's dicts, as read: spawned and placed side by side, the reason with the child.
    assert names.unnamed == (_CYL, _CHILD) and names.unnamed_count == 2
    assert names.shared == (_TRUCK,) and names.shared_count == 1 and not names.is_clean
    assert session.refused_sensors == (), "a shared name refuses nothing"
    for needle in ("Truck", "Truck_A", "Truck_B", "Nothing was refused", "folder|D:/P/Saved/RealisticSensors/S1"):
        assert needle in caplog.text, f"the shared name is loud on the client too ({needle!r})"


def test_start_recording_a_clean_report_is_quiet(stub_server, caplog):
    stub_server.result = dict(_START, actor_names=_report())
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        session = _client(stub_server).start_recording(session_name="S1")
    assert session.actor_names.is_clean and session.actor_names.shared == ()
    assert caplog.text == ""


def test_a_crowd_is_one_entry_with_its_count_and_its_first_paths(stub_server, caplog):
    # More objects than the server names: the count is of all of them, and the log line says so.
    stub_server.result = dict(_START, actor_names=_report(shared=[_shared("Pallet", count=1000)]))
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        session = _client(stub_server).start_recording(session_name="S1")
    (shared,) = session.actor_names.shared
    assert shared["actor_count"] == 1000 and len(shared["actors"]) == 16
    assert "1000 objects" in caplog.text and "Pallet_P, ..." in caplog.text


def test_get_recording_status_reads_the_report(stub_server):
    # An actor that joins MID-SESSION (a late spawn, a sensor attached to a second host) appears
    # in no start_recording reply: the status carries it.
    stub_server.result = dict(_STATUS, actor_names=_report([_CYL, _BAD, _CHILD], [_TRUCK]))
    st = _client(stub_server).get_recording_status()
    assert st.actor_names.unnamed == (_CYL, _BAD, _CHILD) and st.actor_names.unnamed_count == 3
    assert st.actor_names.unnamed[2]["reason"] == _REASON
    assert st.actor_names.shared == (_TRUCK,) and st.refused_sensors == ()


def test_stop_recording_returns_the_report_and_actor_names_of_reads_it(stub_server):
    # The stop reply is the one in which the report is complete. It is the server's dict as it is;
    # actor_names_of is how it is read.
    stub_server.result = dict(_STOP, actor_names=_report([_CYL, _BAD, _GATE]))
    reply = _client(stub_server).stop_recording()
    names = c.actor_names_of(reply)
    assert names.unnamed == (_CYL, _BAD, _GATE) and names.unnamed_count == 3 and names.shared_count == 0


def test_the_count_is_of_all_and_the_list_is_capped(stub_server):
    listed = [dict(_CYL, name=f"BP_Unit_C_{i}", actor=f"/L.L:PersistentLevel.BP_Unit_C_{i}") for i in range(64)]
    stub_server.result = dict(_STATUS, actor_names=_report(listed, unnamed_count=1000))
    st = _client(stub_server).get_recording_status()
    assert st.actor_names.unnamed_count == 1000 and len(st.actor_names.unnamed) == 64


def test_the_warnings_and_their_counts_are_kept_as_read():
    # A held name live actors nothing writes carry too (schema 2026-10-14.1's not_held) is now the
    # report's `shared_with_unwritten` Warning: one output, an ambiguous lookup.
    unwritten = {"name": "Gate", "actor": "/Game/Maps/Yard.Yard:PersistentLevel.Runner",
                 "others": ["/Game/Maps/Yard.Yard:PersistentLevel.PlacedGate"], "other_count": 1}
    names = _parsed(_report(warnings={"shared_with_unwritten": [unwritten]}))
    assert names.warnings["shared_with_unwritten"] == [unwritten] and names.warning_count == 1
    assert names.warning_counts == {"shared_with_unwritten": 1, "tracker_and_actor": 0, "thermal_key": 0, "renamed": 0}
    assert names.is_clean, "a Warning is not a problem"
    assert names.thermal_keys_judged is True


def test_a_reply_without_the_report_reads_as_none(stub_server):
    # Old data, not old code: a server older than schema 2026-10-19.1 sends no actor_names.
    stub_server.results = [dict(_START), dict(_STATUS), dict(_STOP)]
    rs = _client(stub_server)
    assert rs.start_recording(session_name="S1").actor_names is None
    assert rs.get_recording_status().actor_names is None
    assert c.actor_names_of(rs.stop_recording()) is None
    # ...and so do the dataclasses' own defaults, and a reply that is not a dict or whose report is not one.
    assert c.RecordingSession(session_id="S", output_path="/x").actor_names is None
    assert c.RecordingStatus(is_recording=False).actor_names is None
    assert c.actor_names_of(None) is None and c.actor_names_of({"actor_names": "x"}) is None


@pytest.mark.parametrize("bad", [
    {"unnamed": None}, {"warnings": None}, {"unnamed_count": "x"}, {"shared": "x", "shared_count": -3},
    {"warning_counts": [1], "since_seq": True, "objects": 2.5, "schema": 7, "thermal_keys_judged": "yes"},
])
def test_actor_names_of_reads_a_malformed_report_as_nothing_and_never_raises(bad):
    names = c.actor_names_of({"actor_names": dict(_report([_CYL], [_TRUCK]), **bad)})
    for key, value in bad.items():
        attr = getattr(names, key)
        assert attr in (0, (), {}, "", False), (key, value, attr)
    # What was well formed is read as it was.
    if "unnamed" not in bad:
        assert names.unnamed == (_CYL,)
    if "warnings" not in bad:
        assert set(names.warnings) == set(_WARNING_KINDS)


def test_previous_session_carries_no_report(stub_server):
    # force=true over a running session: what it wrote stays in its world's ledger. The following
    # session's replies (since_seq) show only entries written after that session began, plus clashes
    # of those against older objects; an object only the earlier session wrote shows in the world-end
    # hand-off (get_ended_world_actor_names). previous_session carries no names.
    stub_server.result = dict(_START, actor_names=_report([_CYL]),
                              previous_session={"session_id": "S0", "session_name": "S0", "frames_captured": 9})
    session = _client(stub_server).start_recording(session_name="S1", force=True)
    assert session.previous is not None and session.previous.actor_names is None
    assert session.actor_names.unnamed == (_CYL,)


def test_the_type_is_exported_from_the_package():
    assert rs_client.ActorNamesReport is c.ActorNamesReport and rs_client.actor_names_of is c.actor_names_of
    assert "ActorNamesReport" in rs_client.__all__ and "actor_names_of" in rs_client.__all__
    for gone in ("SharedActorName", "UnnamedSpawnedActor", "UnnamedPlacedActor"):
        assert not hasattr(rs_client, gone) and gone not in rs_client.__all__


# ---------------------------------------------------------------------------- the schema

def test_schema_declares_actor_names_on_all_three_replies():
    schema = _schema()
    for method in ("start_recording", "get_recording_status", "stop_recording"):
        returns = schema["methods"][method]["returns"]
        assert "actor_names" in returns["required"], f"{method}: the server always writes it"
        assert returns["properties"]["actor_names"]["$ref"] == "#/definitions/actor_names_report"
        for gone in ("shared_actor_names", "unnamed_spawned_actor_count", "unnamed_spawned_actors",
                     "unnamed_placed_actor_count", "unnamed_placed_actors"):
            assert gone not in returns["properties"], f"{method}: {gone} was replaced by actor_names"
    item = schema["definitions"]["actor_names_report"]
    assert item["additionalProperties"] is False
    assert set(item["required"]) == set(item["properties"]), "the server always writes every field"
    assert item["properties"]["unnamed"]["maxItems"] == 64 and item["properties"]["shared"]["maxItems"] == 64
    assert set(item["properties"]["warning_counts"]["required"]) == set(_WARNING_KINDS)
    assert set(item["properties"]["warnings"]["required"]) == set(_WARNING_KINDS)


def test_schema_previous_session_carries_no_actor_names():
    prev = _schema()["methods"]["start_recording"]["returns"]["properties"]["previous_session"]
    for gone in ("actor_names", "unnamed_spawned_actors", "unnamed_placed_actors"):
        assert gone not in prev["properties"]


def test_the_client_type_carries_exactly_the_schema_fields():
    item = _schema()["definitions"]["actor_names_report"]
    assert set(c.ActorNamesReport.__dataclass_fields__) == set(item["properties"])


# ---------------------------------------------------------------------------- the client says a shared name

def test_start_recording_logs_a_shared_entry_whose_actors_is_not_a_list(stub_server, caplog):
    stub_server.result = dict(_START, actor_names=_report(shared=[dict(_TRUCK, actors=5)]))
    with caplog.at_level(logging.WARNING, logger="rs_client"):
        session = _client(stub_server).start_recording(session_name="S1")   # does not raise
    assert session.actor_names.shared_count == 1
    assert "'Truck' (2 objects in folder|D:/P/Saved/RealisticSensors/S1: , ...)" in caplog.text
    assert not hasattr(c, "describe_shared_names"), "private: nothing outside core.py says it"
