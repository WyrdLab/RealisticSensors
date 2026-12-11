"""attach_controller takes a required name, and the handle keeps the server's controller_id
(testbed 2.1d D4): a second call with that name returns the same controller, so the id is how a
caller tells it got the one it asked for."""
from __future__ import annotations

import inspect

from rs_client import core as c


def test_the_name_is_sent_and_the_controller_id_kept(stub_server):
    stub_server.result = {"controller_id": "Truck::Ctl", "actor_id": "Truck", "is_capturing": False,
                          "tick_policy": "FixedInterval", "capture_rate_hz": 10.0}
    handle = c.RsClient(stub_server.endpoint, timeout_s=5).attach_controller(
        "Truck", "Ctl", tick_policy="FixedInterval", capture_rate_hz=10.0, auto_start=False)
    assert stub_server.last_request["params"] == {"actor_id": "Truck", "name": "Ctl", "tick_policy": "FixedInterval",
                                                  "capture_rate_hz": 10.0, "auto_start": False}
    assert handle.controller_id == "Truck::Ctl"
    assert (handle.actor_id, handle.tick_policy, handle.capture_rate_hz) == ("Truck", "FixedInterval", 10.0)


def test_the_name_has_no_default():
    name = inspect.signature(c.RsClient.attach_controller).parameters["name"]
    assert name.default is inspect.Parameter.empty and name.kind is inspect.Parameter.POSITIONAL_OR_KEYWORD
