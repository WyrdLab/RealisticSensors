"""set_environment / get_environment / clear_environment's wire shape (RS ADR-0048).

The document goes out as given: a ``None`` reaches the server as JSON ``null``, which clears
everything below it, so a client that dropped None-valued keys would turn a clear into "unchanged".
Only the wire shape is checked here; ``test_schema_contract.py`` checks the params against the
schema the server loads.
"""
from __future__ import annotations

import json
from pathlib import Path

import pytest

from rs_client import RsClient

SCHEMA = Path(__file__).resolve().parents[3] / "Schema" / "rs_api.schema.json"


def _capturing(monkeypatch):
    rs = RsClient("127.0.0.1:1")
    calls: list[tuple[str, dict]] = []

    def fake_call(method, params=None):
        calls.append((method, params))
        return {"warnings": []}

    monkeypatch.setattr(rs, "_call", fake_call)
    return rs, calls


def _envelope_body(monkeypatch, invoke) -> dict:
    """The JSON body `invoke(rs)` puts on the wire, read off the request _call builds."""
    rs = RsClient("127.0.0.1:1")
    sent: list[bytes] = []

    class _Stop(Exception):
        pass

    def fake_open(req, timeout=None):
        sent.append(req.data)
        raise _Stop()

    monkeypatch.setattr(rs._opener, "open", fake_open)
    with pytest.raises(_Stop):
        invoke(rs)
    (body,) = sent
    return json.loads(body.decode("utf-8"))


def test_set_environment_sends_the_document_as_given(monkeypatch):
    rs, calls = _capturing(monkeypatch)
    doc = {"world": {"weather": {"humidity_pct": 50.0}},
           "volumes": {"S09_RainFront": {"weather": {"precipitation_rate_mm_per_h": 5.0}}}}
    rs.thermal.set_environment(doc)
    assert calls == [("set_environment", doc)]


def test_wetness_frac_goes_out_and_is_cleared_beside_the_rain(monkeypatch):
    # RS ADR-0066: 0 (dry whatever rains) and null (from the rain again) are two different answers.
    dry = _envelope_body(monkeypatch, lambda rs: rs.thermal.set_environment({"world": {"weather": {"wetness_frac": 0.0}}}))
    assert dry["params"] == {"world": {"weather": {"wetness_frac": 0.0}}}
    back = _envelope_body(monkeypatch, lambda rs: rs.thermal.set_environment({"world": {"weather": {"wetness_frac": None}}}))
    assert back["params"] == {"world": {"weather": {"wetness_frac": None}}}


def test_none_reaches_the_wire_as_null(monkeypatch):
    # The clear is the point: a None stripped on the way would leave the override in place.
    body = _envelope_body(monkeypatch, lambda rs: rs.thermal.set_environment(
        {"world": {"climate": None, "weather": {"humidity_pct": None}}, "volumes": {"A": None}}))
    assert body["method"] == "set_environment"
    assert body["params"] == {"world": {"climate": None, "weather": {"humidity_pct": None}}, "volumes": {"A": None}}


def test_clear_environment_sends_both_nulls(monkeypatch):
    body = _envelope_body(monkeypatch, lambda rs: rs.thermal.clear_environment())
    assert body["method"] == "set_environment"
    assert body["params"] == {"world": None, "volumes": None}


def test_a_key_left_out_is_not_sent(monkeypatch):
    rs, calls = _capturing(monkeypatch)
    rs.thermal.set_environment({"volumes": {"A": {"weather": {"humidity_pct": 40.0}}}})
    ((_, params),) = calls
    assert "world" not in params


def test_set_environment_refuses_an_unknown_top_level_key(monkeypatch):
    rs, calls = _capturing(monkeypatch)
    with pytest.raises(ValueError):
        rs.thermal.set_environment({"world": {}, "volume_name": "A"})
    assert calls == []


def test_get_environment_selection(monkeypatch):
    rs, calls = _capturing(monkeypatch)
    rs.thermal.get_environment()
    rs.thermal.get_environment({"world": True})
    rs.thermal.get_environment({"volumes": ("A", "B")})
    rs.thermal.get_environment({"at": (1, 2, 3)})
    assert calls == [
        ("get_environment", {}),
        ("get_environment", {"world": True}),
        ("get_environment", {"volumes": ["A", "B"]}),
        ("get_environment", {"at": [1.0, 2.0, 3.0]}),
    ]


def test_get_environment_refuses_an_unknown_key(monkeypatch):
    rs, calls = _capturing(monkeypatch)
    with pytest.raises(ValueError):
        rs.thermal.get_environment({"point": [0, 0, 0]})
    assert calls == []


def test_get_environment_refuses_one_string_for_volumes(monkeypatch):
    """A bare name would otherwise go out as its letters, one volume name each."""
    rs, calls = _capturing(monkeypatch)
    with pytest.raises(TypeError):
        rs.thermal.get_environment({"volumes": "S11_Weather"})
    assert calls == []


def test_set_weather_is_gone():
    # Deleted with no alias (RS ADR-0048 decision 9), in the client and in the schema.
    from rs_client.thermal import ThermalOps
    assert not hasattr(ThermalOps, "set_weather")
    methods = json.loads(SCHEMA.read_text(encoding="utf-8"))["methods"]
    assert "set_weather" not in methods
    assert {"set_environment", "get_environment"} <= set(methods)
