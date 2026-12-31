"""Pure-logic tests for the thermal level pin/release/inspect wrappers (no engine).

What these pin down is the WIRE SHAPE, which is the half a live run cannot check
cheaply: a level is addressed by value-identity, so sending `name` on a class
scope (or omitting `class_id` on one) addresses a different key than the caller
meant — the server GUARDS against this
(ParseThermalLevelKey zeroes name outside type/actor_override), so the wire
shape these tests pin is the client half of that same discipline. The registry read is
unwrapped here too, so `get_levels()` returning the envelope instead of the array
fails engine-free rather than at a stage.
"""
import pytest

from rs_client.thermal import ThermalOps


class _StubClient:
    """Stands in for RsClient: records every _call, replays one canned result."""

    def __init__(self, result=None):
        self._result = result
        self.calls = []

    def _call(self, method, params=None):
        self.calls.append((method, params))
        return self._result


PIN_OK = {"pinned": True, "existed": False}


def test_pin_level_class_sends_class_id_and_no_name():
    stub = _StubClient(result=PIN_OK)
    assert ThermalOps(stub).pin_level("class", 90.0, class_id=7) == PIN_OK
    assert stub.calls == [("pin_thermal_level",
                           {"scope": "class", "temp_c": 90.0, "class_id": 7})]


def test_pin_level_type_sends_name_and_no_class_id():
    stub = _StubClient(result=PIN_OK)
    ThermalOps(stub).pin_level("type", 45.5, name="Engine")
    assert stub.calls[0] == ("pin_thermal_level",
                             {"scope": "type", "temp_c": 45.5, "name": "Engine"})


def test_pin_level_actor_override_sends_name():
    stub = _StubClient(result=PIN_OK)
    ThermalOps(stub).pin_level("actor_override", -3.0, name="BP_Truck_2")
    assert stub.calls[0] == ("pin_thermal_level",
                             {"scope": "actor_override", "temp_c": -3.0,
                              "name": "BP_Truck_2"})


def test_pin_level_landscape_sends_key_params_only():
    stub = _StubClient(result=PIN_OK)
    ThermalOps(stub).pin_level("landscape", 12.0)
    assert stub.calls[0] == ("pin_thermal_level",
                             {"scope": "landscape", "temp_c": 12.0})


def test_pin_level_coerces_numeric_types():
    stub = _StubClient(result=PIN_OK)
    ThermalOps(stub).pin_level("class", 20, class_id=True)
    _, params = stub.calls[0]
    assert isinstance(params["temp_c"], float) and params["temp_c"] == 20.0
    assert params["class_id"] == 1 and not isinstance(params["class_id"], bool)


@pytest.mark.parametrize("kwargs,expected", [
    ({"class_id": 7}, {"scope": "class", "class_id": 7}),
    ({"name": "Engine"}, {"scope": "type", "name": "Engine"}),
    ({}, {"scope": "landscape"}),
])
def test_release_level_omits_temp_c(kwargs, expected):
    scope = expected["scope"]
    stub = _StubClient(result={"released": True})
    out = ThermalOps(stub).release_level(scope, **kwargs)
    assert out == {"released": True}
    method, params = stub.calls[0]
    assert method == "release_thermal_level"
    assert params == expected
    assert "temp_c" not in params


def test_release_level_absent_key_is_false_not_an_exception():
    # released:false is a no-op by design (design note 2026-08-31), so the
    # wrapper must NOT translate it into a raise the way the solves do.
    stub = _StubClient(result={"released": False})
    assert ThermalOps(stub).release_level("type", name="Nope") == {"released": False}


def test_get_levels_unwraps_the_array_and_sends_no_params():
    levels = [
        {"scope": "landscape", "name": "", "class_id": 0, "t_c": 11.2,
         "pinned": False, "pinned_t_c": 0.0, "last_thermal_seconds": 3600.0},
        {"scope": "type", "name": "Engine", "class_id": 0, "t_c": 90.0,
         "pinned": True, "pinned_t_c": 90.0, "last_thermal_seconds": 3600.0},
    ]
    stub = _StubClient(result={"levels": levels})
    assert ThermalOps(stub).get_levels() == levels
    assert stub.calls[0][0] == "get_thermal_levels"
    assert stub.calls[0][1] is None


def test_get_levels_empty_registry_is_an_empty_list():
    assert ThermalOps(_StubClient(result={"levels": []})).get_levels() == []


# ---------------------------------------------------------------------------
# get_thermal_inputs — the resolved-inputs read (design note 2026-09-02).
#
# The wire shape is the half a live run cannot check cheaply: 'actor' and 'scope'
# select DIFFERENT things (components vs one level key) and the server refuses
# both together, so a wrapper that quietly sent both would turn a caller's typo
# into a -32602 at a stage rather than at the call site. The envelope is returned
# WHOLE here (unlike get_levels, which unwraps) because a caller asking for
# everything needs both arrays plus the clock they were read at.
# ---------------------------------------------------------------------------

INPUTS_OK = {"thermal_seconds": 3600.0, "time_of_day_h": 12.0,
             "components": [], "levels": []}


def test_get_inputs_no_args_sends_no_params():
    stub = _StubClient(result=INPUTS_OK)
    assert ThermalOps(stub).get_inputs() == INPUTS_OK
    assert stub.calls[0] == ("get_thermal_inputs", None)


def test_get_inputs_actor_sends_only_actor():
    stub = _StubClient(result=INPUTS_OK)
    ThermalOps(stub).get_inputs(actor="S09_Pond")
    assert stub.calls[0] == ("get_thermal_inputs", {"actor": "S09_Pond"})


@pytest.mark.parametrize("kwargs,expected", [
    ({"scope": "landscape"}, {"scope": "landscape"}),
    ({"scope": "type", "name": "Stone"}, {"scope": "type", "name": "Stone"}),
    ({"scope": "class", "class_id": 7}, {"scope": "class", "class_id": 7}),
])
def test_get_inputs_level_key_params(kwargs, expected):
    stub = _StubClient(result=INPUTS_OK)
    ThermalOps(stub).get_inputs(**kwargs)
    assert stub.calls[0] == ("get_thermal_inputs", expected)


def test_get_inputs_returns_the_whole_envelope_not_one_array():
    # Both arrays plus the clock: a caller comparing a component against the level
    # it sits on needs them from the SAME resolution instant.
    payload = {
        "thermal_seconds": 43200.0, "time_of_day_h": 12.0,
        "components": [{"key": {"actor": "Pond", "rs_name": "S09_Pond", "component": "ThermalObject"},
                        "inputs": {"t_self_c": 21.0}, "outputs": {"t_eq_c": 22.0},
                        "provenance": {"air_c": 20.0, "surface_conditions": []}}],
        "levels": [{"key": {"scope": "landscape", "name": "", "class_id": 0},
                    "inputs": {"t_self_c": 30.0}, "outputs": {"t_eq_c": 31.0},
                    "provenance": {"air_c": 20.0, "surface_conditions": []}}],
    }
    out = ThermalOps(_StubClient(result=payload)).get_inputs()
    assert out is payload
    assert out["components"] and out["levels"]


def test_get_inputs_hands_on_a_levels_wet_surface():
    # RS ADR-0066: only a level that rain has wetted has the entry; the dry one beside it has none.
    wet = {"water_mm": 0.25, "wet_share": 1.0, "t_c": 16.5}
    levels = [{"key": {"scope": "type", "name": "Asphalt", "class_id": 0}, "outputs": {"t_now_c": 24.0}, "wet": wet},
              {"key": {"scope": "type", "name": "Skin", "class_id": 0}, "outputs": {"t_now_c": 33.0}}]
    out = ThermalOps(_StubClient(result={**INPUTS_OK, "levels": levels})).get_inputs()
    assert [level.get("wet") for level in out["levels"]] == [wet, None]


def test_get_inputs_empty_actor_is_sent_not_swallowed():
    # actor="" is a caller bug the SERVER refuses (-32602, "must be a NON-EMPTY
    # string"). The client's job is to let it reach that refusal: dropping it here
    # — or letting it fall through as `if actor:` — would answer the typo with the
    # WHOLE WORLD, which is the one reply a caller who typed a selector cannot use.
    stub = _StubClient(result=INPUTS_OK)
    ThermalOps(stub).get_inputs(actor="")
    assert stub.calls[0] == ("get_thermal_inputs", {"actor": ""})


def test_get_inputs_coerces_class_id_out_of_bool():
    stub = _StubClient(result=INPUTS_OK)
    ThermalOps(stub).get_inputs(scope="class", class_id=True)
    params = stub.calls[0][1]
    assert params["class_id"] == 1 and not isinstance(params["class_id"], bool)
