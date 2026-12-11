"""Engine-free tests for the mover RPCs' client side: set_actor_target / get_movement_state /
wait_until_reached against the stdlib stub server (conftest.stub_server). The dispatch itself is
fenced in C++ (RealisticSensors.Api.ControllableActor.*); the motion in the thermal host
project (its own mover tests)."""
from __future__ import annotations

import pytest

from rs_client import MovementState, Pose, RsClient, RsTargetLostError


def _state(seq, reached, loc=(0.0, 0.0, 0.0), target=True):
    r = {
        "actor_id": "Mover", "has_target": target, "reached": reached, "target_seq": seq,
        "location": list(loc), "rotation_pyr": [0.0, 90.0, 0.0], "velocity": [0.0, 0.0, 0.0],
    }
    if target:
        r["target_location"] = [100.0, 0.0, 0.0]
        r["target_rotation_pyr"] = [0.0, 90.0, 0.0]
    return r


def test_set_actor_target_sends_the_whole_target_and_returns_the_seq(stub_server):
    stub_server.result = {"actor_id": "Mover", "target_seq": 3}
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    seq = rs.set_actor_target("Mover", Pose((100.0, -2.0, 300.0), (-10.0, 45.0, 0.0)),
                              speed_cm_s=500, tolerance_cm=2.5)
    assert seq == 3
    req = stub_server.last_request
    assert req["method"] == "set_actor_target"
    assert req["params"] == {"actor_id": "Mover", "location": [100.0, -2.0, 300.0],
                             "rotation_pyr": [-10.0, 45.0, 0.0], "speed": 500.0, "tolerance": 2.5}


def test_get_movement_state_is_typed_and_target_is_none_without_one(stub_server):
    stub_server.result = _state(0, False, loc=(1.0, 2.0, 3.0), target=False)
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    st = rs.get_movement_state("Mover")
    assert isinstance(st, MovementState)
    assert st.has_target is False and st.target is None and st.target_seq == 0
    assert st.current == Pose((1.0, 2.0, 3.0), (0.0, 90.0, 0.0))


def test_wait_until_reached_polls_until_this_seq_is_reached(stub_server):
    stub_server.results = [_state(4, False), _state(4, False), _state(4, True, loc=(100.0, 0.0, 0.0))]
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    st = rs.wait_until_reached("Mover", 4, timeout_s=5, poll_s=0.0)
    assert st.reached and st.target_seq == 4
    assert st.target == Pose((100.0, 0.0, 0.0), (0.0, 90.0, 0.0))


def test_wait_until_reached_does_not_accept_an_older_targets_arrival(stub_server):
    # seq 3 reached, seq 4 not yet commanded server-side: must keep waiting, not return.
    stub_server.results = [_state(3, True), _state(4, True)]
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    st = rs.wait_until_reached("Mover", 4, timeout_s=5, poll_s=0.0)
    assert st.target_seq == 4


def test_wait_until_reached_raises_when_superseded(stub_server):
    stub_server.results = [_state(4, False), _state(5, False)]
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsTargetLostError) as ei:
        rs.wait_until_reached("Mover", 4, timeout_s=5, poll_s=0.0)
    assert ei.value.target_seq == 4 and ei.value.state.target_seq == 5 and ei.value.reason == "superseded"


def test_wait_until_reached_raises_when_the_actor_cancels(stub_server):
    # The thermal host project's mover drops its target when teleported: has_target false, target_seq still 4.
    stub_server.results = [_state(4, False), _state(4, False, target=False)]
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsTargetLostError) as ei:
        rs.wait_until_reached("Mover", 4, timeout_s=5, poll_s=0.0)
    assert ei.value.reason == "cancelled" and ei.value.state.has_target is False


def test_wait_until_reached_times_out(stub_server):
    stub_server.result = _state(4, False)
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(TimeoutError):
        rs.wait_until_reached("Mover", 4, timeout_s=0.2, poll_s=0.01)
