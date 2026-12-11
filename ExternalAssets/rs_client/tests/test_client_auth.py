from __future__ import annotations

from rs_client import RsClient


def test_token_sent_as_bearer_header(stub_server, monkeypatch):
    monkeypatch.delenv("RS_API_TOKEN", raising=False)
    stub_server.behavior = "ok"
    stub_server.result = {"actors": []}
    rs = RsClient(stub_server.endpoint, timeout_s=5, token="s3cret")
    rs.find_actors()
    assert stub_server.last_headers.get("authorization") == "Bearer s3cret"


def test_token_from_env(stub_server, monkeypatch):
    monkeypatch.setenv("RS_API_TOKEN", "envtoken")
    stub_server.behavior = "ok"
    stub_server.result = {"actors": []}
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    rs.find_actors()
    assert stub_server.last_headers.get("authorization") == "Bearer envtoken"


def test_no_token_no_header(stub_server, monkeypatch):
    monkeypatch.delenv("RS_API_TOKEN", raising=False)
    stub_server.behavior = "ok"
    stub_server.result = {"actors": []}
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    rs.find_actors()
    assert "authorization" not in stub_server.last_headers
