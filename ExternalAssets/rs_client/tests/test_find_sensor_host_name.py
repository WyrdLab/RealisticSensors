"""find_sensor addresses its host by the ADR-0024 name: a string is sent
as-is, an ActorHandle sends the server-spelled `addressable_name` -- never its label, never a name
re-derived from `tags` -- and a handle without one is refused locally instead of guessing."""
from __future__ import annotations

import pytest

from rs_client import ActorHandle, RsClient
from rs_client.core import RsClient as _CoreClient

_REPLY = {"sensor_id": "Actor_UAID_1::Cam", "type_name": "ThermalSensor", "is_initialized": True,
          "refused": None}


def _recording(monkeypatch):
    rs = RsClient("127.0.0.1:1")
    sent: list = []

    def _call(method, params=None):
        sent.append((method, params))
        return dict(_REPLY)

    monkeypatch.setattr(rs, "_call", _call)
    return rs, sent


def test_handle_sends_its_addressable_name(monkeypatch):
    rs, sent = _recording(monkeypatch)
    host = ActorHandle(actor_id="Actor_UAID_1", name="Actor_UAID_1", class_name="Actor",
                       addressable_name="S09_Observation", label="Some Editor Label",
                       tags=("RS_Name:Something_Else",))
    rs.find_sensor(host, sensor_name="Cam")
    assert sent == [("find_sensor", {"host_name": "S09_Observation", "sensor_name": "Cam"})]


def test_string_host_is_sent_verbatim(monkeypatch):
    rs, sent = _recording(monkeypatch)
    rs.find_sensor("S10_Spectator", type_name="ThermalSensor")
    assert sent == [("find_sensor", {"host_name": "S10_Spectator", "type_name": "ThermalSensor"})]


def test_handle_without_addressable_name_raises(monkeypatch):
    rs, sent = _recording(monkeypatch)
    host = ActorHandle(actor_id="A_1", name="A_1", class_name="Actor", label="Looks Addressable")
    with pytest.raises(ValueError, match="addressable_name"):
        rs.find_sensor(host, sensor_name="Cam")
    assert sent == []   # nothing reached the wire


def test_find_actors_reply_carries_addressable_name_into_the_handle():
    h = _CoreClient._actor_handle_from_dict(
        {"actor_id": "A_1", "name": "A_1", "class_name": "Actor", "addressable_name": "S14_Sphere"})
    assert h.addressable_name == "S14_Sphere"
