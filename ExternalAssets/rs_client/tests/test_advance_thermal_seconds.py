"""Pure-logic tests for the deterministic thermal time advance (no engine).

Provenance (2026-09-01): S03/S04/S05 advanced the sim by sleeping
wall-clock seconds under a time multiplier, so the simulated span — and every
delta asserted against it — depended on frame rate and machine load. S04's
Tier-2 windy bound had already been lowered once and still read 3.44 in a
back-to-back staircase against 3.66 standalone. These tests keep the client half
of the replacement closed engine-free: the span the server reports is the span
the stage is allowed to believe.
"""
import pytest

from rs_client.core import RsApiError
from rs_client.thermal import (
    ThermalOps,
    RsThermalSolveError,
    _ERR_THERMAL_REGISTRY_EMPTY,
)


class _StubClient:
    """Stands in for RsClient: replays one canned _call outcome."""

    def __init__(self, result=None, error=None):
        self._result, self._error = result, error
        self.calls = []

    def _call(self, method, params=None):
        self.calls.append((method, params))
        if self._error is not None:
            raise self._error
        return self._result


def _reply(seconds_advanced, steps, components=4, internal_step_s=0.0333):
    return {"seconds_advanced": seconds_advanced, "steps": steps,
            "components": components, "internal_step_s": internal_step_s}


# --------------------------------------------------------------- ThermalOps wrapper

def test_typed_rpc_and_params():
    stub = _StubClient(result=_reply(150.0, 1500, internal_step_s=0.1))
    out = ThermalOps(stub).advance_thermal_seconds(150.0, internal_step_s=0.1)
    assert out["seconds_advanced"] == 150.0
    assert stub.calls == [("advance_thermal_seconds",
                           {"seconds": 150.0, "internal_step_s": 0.1})]


def test_step_is_omitted_so_the_server_owns_the_default():
    # The client must NOT carry its own copy of FixedStep_s: omitting the key is
    # what makes the engine the single home for that default.
    stub = _StubClient(result=_reply(250.0, 7508))
    ThermalOps(stub).advance_thermal_seconds(250.0)
    assert stub.calls[0][1] == {"seconds": 250.0}


@pytest.mark.parametrize("seconds,step", [(0.0, 1.0), (-5.0, 1.0), (10.0, 0.0), (10.0, -1.0)])
def test_non_positive_args_rejected_before_the_wire(seconds, step):
    stub = _StubClient(result=_reply(10.0, 10))
    with pytest.raises(ValueError):
        ThermalOps(stub).advance_thermal_seconds(seconds, internal_step_s=step)
    assert stub.calls == []   # nothing was sent


def test_empty_registry_raises_solve_error():
    err = RsApiError(_ERR_THERMAL_REGISTRY_EMPTY, "nothing to advance")
    with pytest.raises(RsThermalSolveError):
        ThermalOps(_StubClient(error=err)).advance_thermal_seconds(150.0)


def test_other_api_errors_propagate_unchanged():
    err = RsApiError(-32603, "internal")
    with pytest.raises(RsApiError) as ei:
        ThermalOps(_StubClient(error=err)).advance_thermal_seconds(150.0)
    assert not isinstance(ei.value, RsThermalSolveError)
