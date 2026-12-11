"""wait_for_world_ready polls get_world_status instead of sleeping (the testbed's stage harness
keeps wait_for_frames, with its test).

Driven by the stub server's per-request reply queue (`stub_server.results`);
the poll sleep is monkeypatched to a no-op so there are NO real clock waits —
the test flips the server to ready after N polls and asserts the wait returns
without any wall-time delay.
"""
from __future__ import annotations

import rs_client.testing as testing
from rs_client import RsClient


def test_wait_for_world_ready_polls_until_ready(stub_server, monkeypatch):
    # get_world_status reports not-ready for the first two polls, ready on the third.
    stub_server.behavior = "ok"
    stub_server.results = [
        {"world_ready": False, "world_name": "Stage"},
        {"world_ready": False, "world_name": "Stage"},
        {"world_ready": True, "world_name": "Stage"},
    ]
    # No real waiting: the poll sleep becomes a no-op (monotonic() stays real, so
    # the deadline logic is exercised, but the test finishes in milliseconds).
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)

    rs = RsClient.connect(stub_server.endpoint)
    ready = testing.wait_for_world_ready(rs, timeout_s=5.0, poll_s=0.01)

    assert ready is True
    # All three scripted replies consumed -> it polled exactly until ready.
    assert stub_server.results == []


def test_wait_for_world_ready_rides_out_a_dropped_connection(stub_server, monkeypatch):
    # While `open` swaps the world, the server goes away with the old one: requests are cut off with
    # no answer (a transport error, not a refusal). The wait swallows them and keeps polling.
    rs = RsClient.connect(stub_server.endpoint)
    stub_server.behavior = "drop_then_ok"
    stub_server.drops = 3
    stub_server.result = {"world_ready": True, "world_name": "Stage"}
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)

    ready = testing.wait_for_world_ready(rs, timeout_s=5.0, poll_s=0.01)

    assert ready is True
    assert stub_server.drops == 0      # every cut-off poll happened before the answer


def test_wait_for_world_ready_times_out_when_never_ready(stub_server, monkeypatch):
    # Never flips ready; the wait must return False once the deadline passes.
    stub_server.behavior = "ok"
    stub_server.result = {"world_ready": False, "world_name": "Stage"}
    monkeypatch.setattr(testing.time, "sleep", lambda s: None)
    # Fake the clock so the deadline is crossed after a couple of polls (no real wait).
    ticks = iter([0.0, 0.05, 0.2, 5.0, 10.0])
    monkeypatch.setattr(testing.time, "monotonic", lambda: next(ticks))

    rs = RsClient.connect(stub_server.endpoint)
    ready = testing.wait_for_world_ready(rs, timeout_s=1.0, poll_s=0.01)

    assert ready is False
