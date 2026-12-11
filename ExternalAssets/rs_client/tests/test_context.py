"""set_context / get_context (RS ADR-0047, "The control API, live") against the stub server: what goes
on the wire, the entries that come back, and how a refusal is raised."""
from __future__ import annotations

import types

import pytest

from rs_client import ContextEntry, RsApiError, RsClient

_ENTRIES = {"entries": [
    {"key": "phase", "value": "warmup", "owner": "Ctx_Phase"},
    {"key": "scene", "value": "", "owner": "Ctx_Scene"},
    {"key": "trial", "value": "t07", "owner": "store"},
]}

_REFUSED = {"code": -32602,
            "message": "set_context refused - 'bad.key': '.' is not allowed in a key: it would read as nesting; "
                       "nothing changed (RS ADR-0047)",
            "data": {"reason": "context_refused", "field": "values",
                     "refusals": ["'bad.key': '.' is not allowed in a key: it would read as nesting"]}}


def _client(stub_server) -> RsClient:
    return RsClient(stub_server.endpoint, timeout_s=5)


def test_set_context_sends_the_values_and_clear(stub_server):
    stub_server.result = _ENTRIES
    _client(stub_server).set_context({"trial": "t07", "run-id": None, "phase": ""})
    assert stub_server.last_request["method"] == "set_context"
    assert stub_server.last_request["params"] == {"values": {"trial": "t07", "run-id": None, "phase": ""}, "clear": False}


def test_set_context_sends_clear_when_asked(stub_server):
    stub_server.result = _ENTRIES
    _client(stub_server).set_context({}, clear=True)
    assert stub_server.last_request["params"] == {"values": {}, "clear": True}


@pytest.mark.parametrize("call", [
    lambda rs: rs.set_context({"trial": "t07"}),
    lambda rs: rs.get_context(),
], ids=["set_context", "get_context"])
def test_the_reply_is_every_held_key_in_order(stub_server, call):
    stub_server.result = _ENTRIES
    entries = call(_client(stub_server))
    assert list(entries) == ["phase", "scene", "trial"]   # the server's order, kept
    assert entries == {"phase": ContextEntry(value="warmup", owner="Ctx_Phase"),
                       "scene": ContextEntry(value="", owner="Ctx_Scene"),
                       "trial": ContextEntry(value="t07", owner="store")}


def test_get_context_sends_no_params(stub_server):
    stub_server.result = {"entries": []}
    assert _client(stub_server).get_context() == {}
    assert stub_server.last_request["method"] == "get_context"
    assert stub_server.last_request.get("params") in (None, {})


def test_a_refused_set_raises_the_servers_error(stub_server):
    stub_server.behavior = "rpc_error"
    stub_server.error = _REFUSED
    with pytest.raises(RsApiError) as e:
        _client(stub_server).set_context({"ok": "fine", "bad.key": "v"})
    assert e.value.code == -32602
    assert e.value.data["reason"] == "context_refused"
    assert e.value.data["refusals"] == _REFUSED["data"]["refusals"]


def test_two_spellings_of_one_key_are_refused_before_sending(stub_server):
    # The server's JSON object matches keys ignoring case, so it would read one key of the two.
    stub_server.result = _ENTRIES
    with pytest.raises(ValueError, match="differ only in case"):
        _client(stub_server).set_context({"trial": "t07", "Trial": "t08"})
    assert stub_server.requests == []


@pytest.mark.parametrize("key", [5, None, ("a", "b"), b"trial"], ids=["int", "None", "tuple", "bytes"])
def test_a_key_that_is_not_a_str_is_refused_before_sending(stub_server, key):
    stub_server.result = _ENTRIES
    with pytest.raises(TypeError, match=r"every key is a str; .* is a "):
        _client(stub_server).set_context({key: "v"})   # type: ignore[dict-item]
    assert stub_server.requests == []


def test_a_mapping_of_str_to_str_is_sent(stub_server):
    # A Mapping, not only a dict[str, Optional[str]] (dict is invariant: a caller's dict[str, str] failed mypy).
    stub_server.result = _ENTRIES
    _client(stub_server).set_context(types.MappingProxyType({"trial": "t07"}))
    assert stub_server.last_request["params"] == {"values": {"trial": "t07"}, "clear": False}
