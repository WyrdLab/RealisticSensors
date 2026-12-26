"""The wrappers over the typed methods that replaced exec_console_command (testbed 2.1d D3/C3),
against the stub server: what goes on the wire, what comes back, and how a refusal is raised.

The thermal-clock writes no longer read a "REFUSED:" line out of a console reply: the server refuses
with -32010 clock_owned_elsewhere, and the client raises it as it came, data included.
"""
from __future__ import annotations

import pytest

import rs_client.testing as testing
from rs_client import RsApiError, RsClient

_CLOCK = {"time_of_day_hours": 14.0, "rate_hours_per_sec": 0.0, "time_multiplier": 0.0, "time_owner": "RS"}

_CLOCK_OWNED = {"code": -32010,
                "message": "set_time_of_day refused: the time of day is owned by Tempo (ADR-0037), so this call "
                           "changed nothing — move the owner's clock instead.",
                "data": {"reason": "clock_owned_elsewhere"}}


def _client(stub_server) -> RsClient:
    return RsClient(stub_server.endpoint, timeout_s=5)


# ---- the thermal clock ------------------------------------------------------------------------

@pytest.mark.parametrize("call", [
    lambda rs: rs.thermal.set_time_of_day(14.0, rate_hours_per_sec=0.0),
    lambda rs: rs.thermal.set_thermal_time_multiplier(60.0),
], ids=["set_time_of_day", "set_thermal_time_multiplier"])
def test_a_refused_clock_write_raises_the_servers_error(stub_server, call):
    stub_server.behavior = "rpc_error"
    stub_server.error = _CLOCK_OWNED
    with pytest.raises(RsApiError) as e:
        call(_client(stub_server))
    assert e.value.code == -32010
    assert e.value.data == {"reason": "clock_owned_elsewhere"}
    assert "Tempo" in e.value.message


def test_set_time_of_day_sends_the_hour_and_the_rate(stub_server):
    stub_server.result = _CLOCK
    assert _client(stub_server).thermal.set_time_of_day(14, rate_hours_per_sec=0) == _CLOCK
    assert stub_server.last_request["method"] == "set_time_of_day"
    assert stub_server.last_request["params"] == {"hours": 14.0, "rate_hours_per_sec": 0.0}


def test_set_time_of_day_leaves_the_rate_out_when_not_given(stub_server):
    # Omitted means "leave the rate as it is" on the server; sending 0 would freeze the clock.
    stub_server.result = _CLOCK
    _client(stub_server).thermal.set_time_of_day(6.5)
    assert stub_server.last_request["params"] == {"hours": 6.5}


def test_set_thermal_time_multiplier_sends_the_multiplier(stub_server):
    stub_server.result = dict(_CLOCK, rate_hours_per_sec=1.0 / 36.0, time_multiplier=100.0)
    reply = _client(stub_server).thermal.set_thermal_time_multiplier(100)
    assert stub_server.last_request["method"] == "set_time_multiplier"
    assert stub_server.last_request["params"] == {"multiplier": 100.0}
    assert reply["time_multiplier"] == 100.0


def test_get_time_of_day_returns_the_clock(stub_server):
    stub_server.result = dict(_CLOCK, time_owner="Tempo")
    assert _client(stub_server).thermal.get_time_of_day()["time_owner"] == "Tempo"
    assert stub_server.last_request["method"] == "get_time_of_day"


# ---- the other thermal operations -------------------------------------------------------------

def test_set_source_enabled_sends_the_name_and_returns_the_match_count(stub_server):
    stub_server.result = {"matched": 1}
    # A name with a space is the server's to match (the console split on spaces; the RPC does not).
    assert _client(stub_server).thermal.set_source_enabled("My Source", True) == {"matched": 1}
    assert stub_server.last_request["method"] == "set_source_enabled"
    assert stub_server.last_request["params"] == {"actor_name": "My Source", "enabled": True}


def test_set_use_sends_only_what_is_given_and_null_for_the_measured_speed(stub_server):
    stub_server.result = {"spots": []}
    thermal = _client(stub_server).thermal
    thermal.set_use("Car")
    assert stub_server.last_request["method"] == "set_thermal_use"
    assert stub_server.last_request["params"] == {"actor": "Car"}
    thermal.set_use("Car", engine=False, speed_kmh=40, rise=0.5)
    assert stub_server.last_request["params"] == {"actor": "Car", "engine": False, "speed_kmh": 40.0, "rise": 0.5}
    thermal.set_use("Car", measured_speed=True)
    assert stub_server.last_request["params"] == {"actor": "Car", "speed_kmh": None}
    with pytest.raises(ValueError, match="not both"):
        thermal.set_use("Car", speed_kmh=40, measured_speed=True)


def test_add_print_sends_only_what_is_given(stub_server):
    stub_server.result = {"id": 3}
    thermal = _client(stub_server).thermal
    assert thermal.add_print("Wall", (1, 2, 3), (0, 1, 0)) == {"id": 3}
    assert stub_server.last_request["method"] == "add_thermal_print"
    assert stub_server.last_request["params"] == {
        "actor": "Wall", "shape": "box", "position": [1.0, 2.0, 3.0], "normal": [0.0, 1.0, 0.0]}
    thermal.add_print("Pipe", (1, 2, 3), (0, 1, 0), shape="picture", picture="/Game/T_Hand", picture_lay="wrapped",
                      layout_to=(1, 0.5), touch_c=0, toucher="can", material="Glass")
    assert stub_server.last_request["params"] == {
        "actor": "Pipe", "shape": "picture", "position": [1.0, 2.0, 3.0], "normal": [0.0, 1.0, 0.0],
        "picture": "/Game/T_Hand", "picture_lay": "wrapped", "layout_to": [1.0, 0.5], "touch_c": 0.0,
        "toucher": "can", "material": "Glass"}


def test_clear_prints_returns_the_count(stub_server):
    stub_server.result = {"removed": 2}
    thermal = _client(stub_server).thermal
    assert thermal.clear_prints() == 2
    assert stub_server.last_request["method"] == "clear_thermal_prints"
    assert stub_server.last_request["params"] == {}
    thermal.clear_prints("Wall", print_id=4)
    assert stub_server.last_request["params"] == {"actor": "Wall", "id": 4}


def test_cold_start_levels_returns_the_count(stub_server):
    stub_server.result = {"levels_reseeded": 3}
    assert _client(stub_server).thermal.cold_start_levels() == 3
    assert stub_server.last_request["method"] == "thermal_cold_start_levels"


def test_left_out_returns_the_sensors_list(stub_server):
    sensors = [{"sensor": "Cam.Thermal", "resolved": True,
                "left_out": [{"object": "Dome.Mesh", "material": "/Game/M_Sky.M_Sky", "reason": "a sky material"}]}]
    stub_server.result = {"sensors": sensors}
    assert _client(stub_server).thermal.left_out() == sensors
    assert stub_server.last_request["method"] == "get_thermal_left_out"
    assert stub_server.last_request["params"] == {}


def test_attach_sun_driver_sends_only_the_settings_given(stub_server):
    stub_server.result = {"added": True}
    _client(stub_server).thermal.attach_sun_driver(azimuth_deg_per_hour=10)
    assert stub_server.last_request["method"] == "attach_sun_driver"
    assert stub_server.last_request["params"] == {"azimuth_deg_per_hour": 10.0}


def test_attach_sun_driver_without_a_light_raises(stub_server):
    stub_server.behavior = "rpc_error"
    stub_server.error = {"code": -32001, "message": "attach_sun_driver: no directional light",
                         "data": {"reason": "actor_not_found"}}
    with pytest.raises(RsApiError) as e:
        _client(stub_server).thermal.attach_sun_driver()
    assert e.value.code == -32001
    assert e.value.data == {"reason": "actor_not_found"}


# ---- the generic ones -------------------------------------------------------------------------

def test_clear_all_stage_authoring_sends_the_skip_list_and_returns_the_count(stub_server):
    stub_server.result = {"components_destroyed": 7}
    assert _client(stub_server).clear_all_stage_authoring(skip=["BP_SensorWorldSubsystem"]) == 7
    assert stub_server.last_request["method"] == "clear_stage_authoring"
    assert stub_server.last_request["params"] == {"strip_tags": True, "skip": ["BP_SensorWorldSubsystem"]}


def test_set_cvar_sends_a_bool_as_the_console_takes_it_and_returns_the_read_back(stub_server):
    stub_server.result = {"name": "rs.Thermal.LandscapePatternMeanOcclusion", "value": "0"}
    assert _client(stub_server).set_cvar("rs.Thermal.LandscapePatternMeanOcclusion", False) == "0"
    assert stub_server.last_request["method"] == "set_cvar"
    assert stub_server.last_request["params"] == {"name": "rs.Thermal.LandscapePatternMeanOcclusion", "value": "0"}


def test_get_cvar_refused_for_a_name_outside_rs(stub_server):
    stub_server.behavior = "rpc_error"
    stub_server.error = {"code": -32602, "message": "get_cvar: 'r.ScreenPercentage' is not an rs.* variable",
                         "data": {"reason": "param_invalid", "field": "name"}}
    with pytest.raises(RsApiError) as e:
        _client(stub_server).get_cvar("r.ScreenPercentage")
    assert e.value.code == -32602
    assert e.value.data == {"reason": "param_invalid", "field": "name"}


def test_open_map_returns_the_map_the_engine_will_open(stub_server):
    stub_server.result = {"map": "/Game/Stages/ThermalSublevels/S05_SourceWarmup"}
    assert _client(stub_server).open_map("S05_SourceWarmup") == "/Game/Stages/ThermalSublevels/S05_SourceWarmup"
    assert stub_server.last_request["params"] == {"map": "S05_SourceWarmup"}


# ---- open_map_and_wait: the reply, the old world's server gone, the new world's reached --------

_MAP = "/Game/Stages/ThermalSublevels/S05_SourceWarmup"
_WS = {"actor_id": "WorldSettings", "name": "WorldSettings", "class_name": "WorldSettings"}


def _before_the_open(world_name: str = "S05_SourceWarmup") -> list:
    """The replies up to and including open_map's: the WorldSettings actor found, marked, seen
    marked, the old world's status, then the open_map reply."""
    return [{"actors": [_WS]}, {"tags": ["rs_open_map_probe_x"]}, {"actors": [_WS]},
            {"world_ready": True, "world_name": world_name}, {"map": _MAP}]


def test_open_map_and_wait_returns_at_the_new_worlds_first_unmarked_ready_answer(stub_server, monkeypatch):
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)
    stub_server.results = _before_the_open() + [
        {"actors": [_WS]},                                         # the old world still answers, marked
        {"actors": []}, {"world_ready": True, "world_name": "S05_SourceWarmup"},   # the new world
    ]
    proof = testing.open_map_and_wait(_client(stub_server), _MAP, timeout_s=5.0, poll_s=0.0)
    assert stub_server.results == []                               # it stopped at the new world's answer
    assert (proof.map, proof.old_world_name, proof.world_name) == (_MAP, "S05_SourceWarmup", "S05_SourceWarmup")
    assert proof.old_answers == 1
    assert proof.unreachable == 0
    assert proof.marker.startswith("rs_open_map_probe_")


def test_open_map_and_wait_marks_the_old_world_with_a_merge(stub_server, monkeypatch):
    # The mark must ADD a tag (merge), never replace the WorldSettings actor's tags, and the polls
    # look for that same tag.
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)
    stub_server.results = _before_the_open() + [{"actors": []}, {"world_ready": True, "world_name": "S05_SourceWarmup"}]
    proof = testing.open_map_and_wait(_client(stub_server), _MAP, timeout_s=5.0, poll_s=0.0)
    calls = [(r["method"], r.get("params")) for r in stub_server.requests]
    assert ("set_actor_tags", {"actor_id": "WorldSettings", "tags": [proof.marker], "mode": "merge"}) in calls
    assert [m for m, p in calls if m == "find_actors" and p == {"tag": proof.marker}] == ["find_actors"] * 2
    assert calls.index(("open_map", {"map": _MAP})) > calls.index(("find_actors", {"tag": proof.marker}))


def test_open_map_and_wait_never_takes_the_old_worlds_ready_answer(stub_server, monkeypatch):
    # The old world is ready and has the same name (a re-opened map): if the travel never happens it
    # keeps answering, marked, and the wait times out instead of returning.
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)
    stub_server.results = _before_the_open()
    stub_server.by_method = {"find_actors": {"actors": [_WS]},     # every later poll: the marked old world,
                             "get_world_status": {"world_ready": True, "world_name": "S05_SourceWarmup"}}
    ticks = iter([0.0] + [0.1 * i for i in range(1, 6)] + [99.0] * 10)
    monkeypatch.setattr(testing.time, "monotonic", lambda: next(ticks))
    with pytest.raises(TimeoutError, match=r"[1-9]\d* poll\(s\) answered by the OLD world"):
        testing.open_map_and_wait(_client(stub_server), _MAP, timeout_s=1.0, poll_s=0.0)


def test_open_map_and_wait_refuses_a_new_world_with_another_name(stub_server, monkeypatch):
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)
    stub_server.results = _before_the_open() + [{"actors": []}, {"world_ready": True, "world_name": "Untitled"}]
    with pytest.raises(RuntimeError, match="'Untitled'"):
        testing.open_map_and_wait(_client(stub_server), _MAP, timeout_s=5.0, poll_s=0.0)


def test_open_map_and_wait_waits_out_a_new_world_that_is_not_ready(stub_server, monkeypatch):
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)
    stub_server.results = _before_the_open() + [
        {"actors": []}, {"world_ready": False, "world_name": "S05_SourceWarmup"},
        {"actors": []}, {"world_ready": True, "world_name": "S05_SourceWarmup"},
    ]
    testing.open_map_and_wait(_client(stub_server), _MAP, timeout_s=5.0, poll_s=0.0)
    assert stub_server.results == []


# ---- the raw escape hatch ---------------------------------------------------------------------

# A command nothing handles is the SERVER's error (testbed 2.1d A1): -32603, reason
# command_not_handled, what the command wrote in data.output. The client passes it on as it came.
_NOT_HANDLED = {"code": -32603,
                "message": "console command not handled: 'bogus' (a typo, or no such console object in this build)",
                "data": {"reason": "command_not_handled", "field": "command", "output": "Command not recognized: bogus"}}


def test_exec_not_handled_raises_with_the_servers_data(stub_server):
    stub_server.behavior = "rpc_error"
    stub_server.error = _NOT_HANDLED
    with pytest.raises(RsApiError) as e:
        _client(stub_server).exec_console_command("bogus")
    assert e.value.code == -32603
    assert e.value.data == _NOT_HANDLED["data"]
