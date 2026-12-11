"""Pure-logic tests for the thermal-solve raise policy (no engine).

Provenance (observed red, 2026-08-31): the empty-registry case was first
exercised live — red_solve.py on the M1 map returned a quiet no-op pre-fix and
-32007 post-fix; the double-prefix assertion pins a defect diff-review actually
found in the first implementation (RsThermalSolveError(e.code, str(e)) doubled
the "[code] " prefix). These tests keep both closed engine-free.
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


GOOD = {"converged": True, "iterations": 42, "components": 3, "final_max_delta_c": 0.004}
PARTIAL = {"converged": False, "iterations": 1000, "components": 3, "final_max_delta_c": 0.8}

BOTH = pytest.mark.parametrize("method,kwargs", [
    ("solve_thermal_steady_state", {}),
    ("thermal_diurnal_spinup", {"target_hour": 14.0}),
])


@BOTH
def test_converged_returns_report(method, kwargs):
    stub = _StubClient(result=GOOD)
    assert getattr(ThermalOps(stub), method)(**kwargs) == GOOD
    assert stub.calls[0][0] == method  # typed RPC, not exec_console_command


@BOTH
def test_not_converged_raises_unless_allow_partial(method, kwargs):
    with pytest.raises(RsThermalSolveError):
        getattr(ThermalOps(_StubClient(result=PARTIAL)), method)(**kwargs)
    out = getattr(ThermalOps(_StubClient(result=PARTIAL)), method)(
        allow_partial=True, **kwargs)
    assert out == PARTIAL


@BOTH
def test_empty_registry_raises_even_with_allow_partial(method, kwargs):
    err = RsApiError(_ERR_THERMAL_REGISTRY_EMPTY,
                     "thermal solve: 0 dynamic components — nothing to solve")
    with pytest.raises(RsThermalSolveError) as ei:
        getattr(ThermalOps(_StubClient(error=err)), method)(
            allow_partial=True, **kwargs)
    assert ei.value.code == _ERR_THERMAL_REGISTRY_EMPTY
    # the double "[code] [code]" prefix regression
    assert str(ei.value).count(f"[{_ERR_THERMAL_REGISTRY_EMPTY}]") == 1


@BOTH
def test_other_api_errors_pass_through_untouched(method, kwargs):
    err = RsApiError(-32001, "No matching actor")
    with pytest.raises(RsApiError) as ei:
        getattr(ThermalOps(_StubClient(error=err)), method)(**kwargs)
    assert not isinstance(ei.value, RsThermalSolveError)
    assert ei.value.code == -32001


def test_spinup_names_the_cap_when_the_cap_was_hit():
    """iterations == max_steps: the cap, as the message always said."""
    capped = {"converged": False, "iterations": 50, "components": 3, "final_max_delta_c": 0.0}
    with pytest.raises(RsThermalSolveError) as ei:
        ThermalOps(_StubClient(result=capped)).thermal_diurnal_spinup(target_hour=14.0, max_steps=50)
    assert "max_steps cap (50)" in str(ei.value)
    assert "held" not in str(ei.value)


@pytest.mark.parametrize("iterations", [6, 2000])
def test_spinup_names_a_held_value_from_held(iterations):
    """held > 0 (schema 2026-11-01.1): a value was held, whatever the step count — at
    iterations == max_steps too, where inferring from the count would have blamed the cap."""
    held = {"converged": False, "iterations": iterations, "components": 3, "final_max_delta_c": 0.0, "held": 1}
    with pytest.raises(RsThermalSolveError) as ei:
        ThermalOps(_StubClient(result=held)).thermal_diurnal_spinup(target_hour=14.0, max_steps=2000)
    msg = str(ei.value)
    assert "1 thermal value(s) were held" in msg and "UE log" in msg
    assert "max_steps cap" not in msg
    assert ThermalOps(_StubClient(result=held)).thermal_diurnal_spinup(
        target_hour=14.0, max_steps=2000, allow_partial=True) == held


def test_spinup_without_held_is_the_cap():
    """held 0, or absent (an older server): the cap, as before."""
    for capped in ({"converged": False, "iterations": 6, "components": 3, "final_max_delta_c": 0.0, "held": 0},
                   {"converged": False, "iterations": 6, "components": 3, "final_max_delta_c": 0.0}):
        with pytest.raises(RsThermalSolveError) as ei:
            ThermalOps(_StubClient(result=capped)).thermal_diurnal_spinup(target_hour=14.0, max_steps=2000)
        assert "max_steps cap (2000)" in str(ei.value) and "held" not in str(ei.value)


def test_solve_names_a_held_value_from_held():
    held = {"converged": False, "iterations": 3, "components": 2, "final_max_delta_c": 0.0, "held": 2}
    with pytest.raises(RsThermalSolveError) as ei:
        ThermalOps(_StubClient(result=held)).solve_thermal_steady_state()
    msg = str(ei.value)
    assert "2 thermal value(s) were held" in msg and "UE log" in msg
    assert "max_iterations cap" not in msg


def test_solve_without_held_is_the_iteration_cap():
    for capped in ({"converged": False, "iterations": 1000, "components": 2, "final_max_delta_c": 0.8, "held": 0},
                   {"converged": False, "iterations": 1000, "components": 2, "final_max_delta_c": 0.8}):
        with pytest.raises(RsThermalSolveError) as ei:
            ThermalOps(_StubClient(result=capped)).solve_thermal_steady_state()
        assert "max_iterations cap" in str(ei.value) and "held" not in str(ei.value)
