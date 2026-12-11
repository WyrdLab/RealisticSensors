from __future__ import annotations

import pytest

from rs_client import RsApiError, RsClient, RsError, RsTransportError


def test_ok_result_unwrapped(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {"actors": []}
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    assert rs.find_actors() == []


def test_rpc_error_raises_rsapierror(stub_server):
    stub_server.behavior = "rpc_error"
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsApiError) as ei:
        rs.find_actors()
    assert ei.value.code == -32001
    assert ei.value.data is None          # the server sent no data
    assert not isinstance(ei.value, RsTransportError)


def test_rpc_error_data_is_filled_from_the_reply(stub_server):
    # testbed 2.1d A1/A3: the server's error.data reaches the caller as RsApiError.data, as sent.
    data = {"reason": "session_fixed", "field": "config.ImageWidth",
            "fields": ["config.ImageWidth", "config.ImageHeight"]}
    stub_server.behavior = "rpc_error"
    stub_server.error = {"code": -32011, "message": "'ImageWidth/ImageHeight' is fixed for a session",
                         "data": data}
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsApiError) as ei:
        rs.configure_sensor("Host::Seg", {"ImageWidth": 32, "ImageHeight": 24})
    assert ei.value.code == -32011
    assert ei.value.data == data
    assert ei.value.message == "'ImageWidth/ImageHeight' is fixed for a session"


def test_connection_refused_raises_transport_error():
    rs = RsClient("127.0.0.1:1", timeout_s=1)   # nothing listens on port 1
    with pytest.raises(RsTransportError):
        rs.find_actors()


def test_mid_read_abort_raises_transport_error(stub_server):
    # Finding 1.2: IncompleteRead is an http.client.HTTPException, NOT a
    # URLError — the old `except URLError` let it escape RsApiError entirely.
    stub_server.behavior = "truncate"
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsTransportError):
        rs.find_actors()


def test_non_json_body_raises_transport_error(stub_server):
    stub_server.behavior = "not_json"
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsTransportError):
        rs.find_actors()


def test_transport_error_is_an_rs_error_not_an_api_error():
    # The server said nothing, so there is no code or data to read: a transport failure is an
    # RsError (which the runner's degradation paths catch), never an RsApiError.
    rs = RsClient("127.0.0.1:1", timeout_s=1)
    with pytest.raises(RsError) as ei:
        rs.find_actors()
    assert isinstance(ei.value, RsTransportError)
    assert not isinstance(ei.value, RsApiError)


def test_every_client_error_is_an_rs_error():
    # testbed 2.1d A3: one base. `except RsError` catches whatever rs_client raises: every exception
    # class the package exports, and every one defined in its modules (an unexported one is still raised
    # at callers). A builtin base kept beside it (TimeoutError, ValueError) keeps old handlers working.
    import importlib
    import inspect
    import pkgutil
    import rs_client
    exported = {o for o in (getattr(rs_client, n) for n in rs_client.__all__) if inspect.isclass(o)}
    defined = set()
    for mod_info in pkgutil.iter_modules(rs_client.__path__):
        mod = importlib.import_module(f"rs_client.{mod_info.name}")
        defined |= {c for _, c in inspect.getmembers(mod, inspect.isclass) if c.__module__ == mod.__name__}
    errors = {c for c in exported | defined if issubclass(c, BaseException)}
    assert {e.__name__ for e in errors} >= {"RsApiError", "RsTransportError",
                                             "SessionViewportError"}, sorted(e.__name__ for e in errors)
    assert sorted(e.__name__ for e in errors if not issubclass(e, RsError)) == []
    from rs_client.testing import SessionViewportError
    assert issubclass(SessionViewportError, ValueError)


@pytest.mark.parametrize("status, reason", [(401, "unauthorized"), (403, "browser_origin"), (415, "content_type")])
def test_an_http_refusal_with_an_envelope_is_an_api_error(stub_server, status, reason):
    # The server refuses a request on its headers or token with an HTTP status AND a full JSON-RPC
    # error envelope (USensorApiSubsystem::HandleRpcRequest). urllib raises HTTPError for the status;
    # the envelope is the server's answer, so the caller gets its code and data, not a transport error.
    data = {"reason": reason}
    stub_server.behavior = "http_error"
    stub_server.http_status = status
    stub_server.error = {"code": -32600, "message": "refused", "data": data}
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsApiError) as ei:
        rs.find_actors()
    assert ei.value.code == -32600
    assert ei.value.data == data
    assert ei.value.message == "refused"


def test_an_http_error_without_an_envelope_is_a_transport_error(stub_server):
    # A status whose body is not a JSON-RPC error (a proxy's page) is not the server's answer.
    stub_server.behavior = "http_error"
    stub_server.http_status = 502
    stub_server.http_body = b"<html>bad gateway</html>"
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsTransportError):
        rs.find_actors()


@pytest.mark.parametrize("body", [
    b'{"jsonrpc": "2.0", "id": 1, "error": "x"}',                        # an error that is not an object
    b'{"jsonrpc": "2.0", "id": 1, "error": {"message": "no code"}}',     # an error object with no integer code
    b'[]',                                                                 # not an object at all
    b'"text"',
    b'{"jsonrpc": "2.0", "id": 1, "result": "\xff\xfe"}',                # not UTF-8 (raised UnicodeDecodeError)
    # The server always answers a success with an OBJECT result (USensorApiSubsystem::RespondJsonRpcResult). An
    # envelope with no result or error came back as {} and a null result as None: a reply that looked like data.
    b'{}',
    b'{"jsonrpc": "2.0", "id": 1}',
    b'{"jsonrpc": "2.0", "id": 1, "result": null}',
    b'{"jsonrpc": "2.0", "id": 1, "result": [1, 2]}',
])
def test_a_malformed_body_on_http_200_is_a_transport_error(stub_server, body):
    # A 200 whose JSON body is not a JSON-RPC envelope is not the server's answer. It used to escape as an
    # AttributeError (err.get on a string, response.get on a list), which no `except RsError` catches.
    stub_server.behavior = "http_error"
    stub_server.http_status = 200
    stub_server.http_body = body
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsTransportError):
        rs.find_actors()


@pytest.mark.parametrize("var", ["http_proxy", "HTTP_PROXY"])
def test_a_proxy_in_the_environment_is_never_used(stub_server, monkeypatch, var):
    # testbed 2.3 (1.5 review F18): the RPC target is never meant to be proxied. With a proxy set and the host not in
    # no_proxy (urllib's no_proxy matches no CIDR range, so a WSL host IP is easy to miss), urllib's default opener sent
    # every call -- the bearer token with it -- to the proxy. Here the proxy is dead: the call must still reach the server.
    for v in ("no_proxy", "NO_PROXY", "http_proxy", "HTTP_PROXY", "all_proxy", "ALL_PROXY"):
        monkeypatch.delenv(v, raising=False)
    monkeypatch.setenv(var, "http://127.0.0.1:9")    # discard port: nothing proxies there
    stub_server.behavior = "ok"
    stub_server.result = {"actors": []}
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    assert rs.find_actors() == []
