"""rs_client.relay: the forwarder in WSL and its line protocol to the Windows half (testbed relay design, 2026-11-06).

The Windows half is played by tests/fake_windows_relay.py, which speaks the protocol relay_windows.ps1 speaks, so
these run with no Windows. A stand-in RS on 127.0.0.1 records what reached it. The real PowerShell half is proven
by the testbed's lanes, which run through the relay by default in WSL.
"""
import base64
import http.server
import json
import os
import socket
import sys
import threading
import time
from pathlib import Path

import pytest

from rs_client import relay
from rs_client.core import RsClient, RsTransportError

class _FakeRs(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, status=200):
        super().__init__(("127.0.0.1", 0), _FakeRsHandler)
        self.status = status
        self.seen = []
        threading.Thread(target=self.serve_forever, daemon=True).start()

    @property
    def port(self):
        return self.server_address[1]


class _FakeRsHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        self.server.seen.append((dict(self.headers.items()), body))
        req = json.loads(body or b"{}")
        out = json.dumps({"jsonrpc": "2.0", "id": req.get("id"), "result": {"recording": False}}).encode()
        self.send_response(self.server.status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)

    def log_message(self, *args):
        pass


@pytest.fixture
def fake_exe(tmp_path):
    """The fake as one program (start_relay takes a program, as powershell.exe is): a launcher in the test's own
    folder, where the executable bit holds (it may not on a Windows drive)."""
    exe = tmp_path / "powershell.exe"
    exe.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{Path(__file__).with_name("fake_windows_relay.py")}" "$@"\n')
    exe.chmod(0o755)
    return str(exe)


def _post(endpoint, body, headers, path="/rpc"):
    import urllib.error
    import urllib.request
    req = urllib.request.Request(f"http://{endpoint}{path}", data=body, method="POST", headers=headers)
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    try:
        with opener.open(req, timeout=20) as r:
            return r.status, r.headers.get("Content-Type"), r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get("Content-Type"), e.read()


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def test_the_encoded_command_carries_the_port_and_the_windows_script():
    script = base64.b64decode(relay._encoded_command(8991)).decode("utf-16-le")
    assert script.startswith("$Port = 8991\n")
    assert script.endswith(relay.WINDOWS_SCRIPT.read_text(encoding="utf-8"))
    assert "http://127.0.0.1:$Port/rpc" in script


def test_a_request_reaches_rs_with_the_headers_rs_reads_and_comes_back_verbatim(fake_exe):
    rs = _FakeRs(status=401)
    with relay.start_relay(rs.port, powershell=fake_exe) as r:
        assert r.endpoint.startswith("127.0.0.1:")
        status, ctype, body = _post(r.endpoint, b'{"jsonrpc": "2.0", "id": 3, "method": "x"}',
                                    {"Content-Type": "application/json", "Authorization": "Bearer t0k",
                                     "Origin": "http://evil.example", "Accept": "application/json",
                                     "X-Not-Forwarded": "1"})
    assert status == 401 and ctype == "application/json"   # RS's own answer, its refusal included
    assert json.loads(body)["id"] == 3
    headers, sent = rs.seen[-1]
    assert sent == b'{"jsonrpc": "2.0", "id": 3, "method": "x"}'
    assert headers["Authorization"] == "Bearer t0k"
    assert headers["Origin"] == "http://evil.example"      # RS's browser refusal still sees it
    assert headers["Content-Type"] == "application/json"
    assert "X-Not-Forwarded" not in headers
    rs.shutdown()


def test_rs_client_works_through_the_relay(fake_exe):
    rs = _FakeRs()
    with relay.start_relay(rs.port, powershell=fake_exe) as r:
        assert RsClient(r.endpoint, token="abc")._call("get_recording_status") == {"recording": False}
    assert rs.seen[-1][0]["Authorization"] == "Bearer abc"
    rs.shutdown()


def test_engine_down_is_a_clear_transport_error_not_a_hang(fake_exe):
    """The wire exercise observed failing (rs_client AGENTS "Testing"): the relay is up, nothing listens behind it."""
    with relay.start_relay(_free_port(), powershell=fake_exe) as r:
        t0 = time.monotonic()
        with pytest.raises(RsTransportError, match="502"):
            RsClient(r.endpoint, timeout_s=10)._call("get_recording_status")
        assert time.monotonic() - t0 < 10
        status, _, body = _post(r.endpoint, b"{}", {"Content-Type": "application/json"})
        assert status == 502 and body.startswith(b"rs_client relay: ")
        answered, why = relay.probe(r.endpoint)
        assert not answered and why.startswith("rs_client relay: ")


def test_a_dead_windows_half_answers_502_and_never_hangs(monkeypatch, tmp_path, fake_exe):
    rs = _FakeRs()
    monkeypatch.setenv("FAKE_RELAY_EXIT_AFTER", "1")
    with relay.start_relay(rs.port, powershell=fake_exe) as r:
        assert _post(r.endpoint, b"{}", {"Content-Type": "application/json"})[0] == 200
        status, _, body = _post(r.endpoint, b"{}", {"Content-Type": "application/json"})
        assert status == 502 and b"exited" in body
        assert not r.alive
    rs.shutdown()


def test_probe_is_true_for_any_answer_from_rs_and_false_for_nothing(fake_exe):
    rs = _FakeRs(status=401)                  # a refusal is still RS answering
    with relay.start_relay(rs.port, powershell=fake_exe) as r:
        assert relay.probe(r.endpoint) == (True, "HTTP 401")
    assert not relay.probe(f"127.0.0.1:{_free_port()}", timeout_s=1)[0]
    rs.shutdown()


def test_only_post_rpc_is_relayed(fake_exe):
    rs = _FakeRs()
    with relay.start_relay(rs.port, powershell=fake_exe) as r:
        assert _post(r.endpoint, b"{}", {"Content-Type": "application/json"}, path="/other")[0] == 404
    assert rs.seen == []
    rs.shutdown()


def test_close_ends_the_windows_half(monkeypatch, tmp_path, fake_exe):
    pid_file = tmp_path / "relay.pid"
    monkeypatch.setenv("FAKE_RELAY_PID", str(pid_file))
    r = relay.start_relay(_free_port(), powershell=fake_exe)
    for _ in range(50):
        if pid_file.exists() and pid_file.read_text():
            break
        time.sleep(0.05)
    r.close()
    assert not r.alive
    with pytest.raises(OSError):
        os.kill(int(pid_file.read_text()), 0)


def test_no_powershell_is_a_relay_error(monkeypatch):
    monkeypatch.setenv("PATH", "/nonexistent")
    with pytest.raises(relay.RelayError, match="powershell.exe"):
        relay.start_relay(8991)


def test_close_never_waits_for_an_engine_that_does_not_answer(fake_exe):
    """An engine that accepts the connection and never answers (a hung game thread): a request is stuck in the
    Windows half. close() must still return at once, and the stuck client gets the relay's 502, not a hang; the
    runner's cleanup, and with it the engine's kill, waits on close() (testbed review, 2026-11-06)."""
    hung = socket.socket()
    hung.bind(("127.0.0.1", 0))
    hung.listen(8)                      # accepts (the backlog) and never answers
    r = relay.start_relay(hung.getsockname()[1], powershell=fake_exe)
    got = {}
    t = threading.Thread(target=lambda: got.update(answer=_post(r.endpoint, b"{}", {"Content-Type": "application/json"})))
    t.start()
    time.sleep(1.0)                     # the request is now inside the Windows half, waiting on the engine
    t0 = time.monotonic()
    r.close()
    assert time.monotonic() - t0 < 5, "close() waited for the request in flight"
    t.join(timeout=5)
    assert not t.is_alive(), "the stuck client never got an answer"
    assert got["answer"][0] == 502
    hung.close()
