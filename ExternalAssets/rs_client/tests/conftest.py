"""Shared fixtures: a stdlib HTTP stub standing in for the RS server — and the ENGINE-LAUNCH GUARD.

Engine-launch guard. ``test_runner_launch.py`` / ``test_engine_pin.py`` drive the
REAL ``run_stage_headless.sh`` over fake engines. A case that falls through to the runner's DEFAULT engine — a runner
older than the case under test (a red run against HEAD), or a refusal that did not fire — launched the REAL
UnrealEditor and orphaned it. So, for the whole session:
  * ``RS_UE_DEFAULT_EXE`` points at a path that is not an engine (the runner refuses it before launching anything);
  * the session REFUSES to run if the runner's pin script does not honour that override;
  * the session FAILS if a new engine process (an editor, or a packaged game) appeared on Windows while it ran.
"""
from __future__ import annotations

import http.server
import json
import os
import pathlib
import shutil
import subprocess
import threading
import time

import pytest

_GUARD_EXE = "/nonexistent/rs-pytest-engine-guard/Engine/Binaries/Win64/UnrealEditor.exe"
_PIN = pathlib.Path(__file__).resolve().parents[1] / "scripts" / "ue_engine_pin.sh"
# The editor (UnrealEditor*), the engine's own game binary (UnrealGame*), and the packaged game a runner case could
# launch: RS_PACKAGED_EXE's file name, when set. A host project's packaged game has its own name, which the guard
# cannot know: RS_ENGINE_GUARD_IMAGES (comma-separated image names, e.g. from the testbed's tools/lanes/local.env)
# adds this machine's.
_PACKAGED_IMAGE = pathlib.PureWindowsPath(os.environ.get("RS_PACKAGED_EXE", "")).stem.lower()
_EXTRA_IMAGES = tuple(n.strip().lower().removesuffix(".exe")
                      for n in os.environ.get("RS_ENGINE_GUARD_IMAGES", "").split(",") if n.strip())
_ENGINE_IMAGES = ("unrealeditor", "unrealgame") + ((_PACKAGED_IMAGE,) if _PACKAGED_IMAGE else ()) + _EXTRA_IMAGES
_engine_pids_at_start: set | None = None
# The schema copy rs_client ships: the stub's `describe` answers with its version, as a matching server does.
_SCHEMA_COPY = pathlib.Path(__file__).resolve().parents[1] / "rs_client" / "schema" / "rs_api.schema.json"


def _engine_processes():
    """(image, pid) of every engine process (``_ENGINE_IMAGES``) on Windows; None when tasklist.exe is unavailable."""
    if shutil.which("tasklist.exe") is None:
        return None
    try:
        out = subprocess.run(["tasklist.exe", "/FO", "CSV", "/NH"], capture_output=True, text=True, timeout=30).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    procs = set()
    for line in out.splitlines():
        cols = [c.strip('"') for c in line.strip().split('","')]
        if len(cols) > 1 and cols[0].lower().startswith(_ENGINE_IMAGES):
            procs.add((cols[0], cols[1]))
    return procs


def pytest_configure(config):
    global _engine_pids_at_start
    os.environ["RS_UE_DEFAULT_EXE"] = _GUARD_EXE           # every test's subprocess env is copied from os.environ
    if 'RS_UE_DEFAULT_EXE="${RS_UE_DEFAULT_EXE:-' not in _PIN.read_text(encoding="utf-8"):
        pytest.exit(f"REFUSING to run: {_PIN} does not honour RS_UE_DEFAULT_EXE, so a runner test could launch the "
                    "REAL UnrealEditor.", returncode=3)
    _engine_pids_at_start = _engine_processes()


def pytest_sessionfinish(session, exitstatus):
    if _engine_pids_at_start is None:
        return
    now = _engine_processes()
    new = sorted((now or set()) - _engine_pids_at_start)
    if new:
        print(f"\nENGINE-LAUNCH GUARD: these engine processes appeared during the test session: {new}. A test "
              "launched a real engine (or someone else started one meanwhile — one engine user at a time).")
        session.exitstatus = 1


class _StubHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        srv = self.server
        length = int(self.headers.get("Content-Length", 0))
        raw = self.rfile.read(length)
        srv.last_request = json.loads(raw) if raw else None
        srv.requests.append(srv.last_request)
        srv.last_headers = {k.lower(): v for k, v in self.headers.items()}

        # `describe` is what RsClient.connect asks first (the schema-version check): answered from
        # `srv.describe`, whatever the behaviour, and without spending a scripted reply.
        if isinstance(srv.last_request, dict) and srv.last_request.get("method") == "describe" and srv.describe is not None:
            self._send(200, json.dumps({"jsonrpc": "2.0", "id": srv.last_request.get("id"),
                                        "result": srv.describe}).encode("utf-8"))
            return

        if srv.delay_s:
            time.sleep(srv.delay_s)   # a slow server: the call's reply comes this late
        if srv.behavior == "ok":
            # A per-request queue (`srv.results`) lets a test script a sequence of
            # distinct replies — e.g. get_world_status returning not-ready, not-ready,
            # ready across three polls. When the queue is empty we fall back to the
            # single static `srv.result` (the shape existing transport tests use).
            # `srv.by_method` (method -> result) answers a method by name, once the queue is empty.
            method = srv.last_request.get("method")
            if getattr(srv, "results", None):
                result = srv.results.pop(0)
            elif method in srv.by_method:
                result = srv.by_method[method]
            else:
                result = srv.result
            body = json.dumps({
                "jsonrpc": "2.0",
                "id": srv.last_request["id"],
                "result": result,
            }).encode("utf-8")
            self._send(200, body)
        elif srv.behavior == "rpc_error":
            body = json.dumps({
                "jsonrpc": "2.0",
                "id": srv.last_request["id"],
                "error": srv.error,
            }).encode("utf-8")
            self._send(200, body)
        elif srv.behavior == "truncate":
            # Advertise more bytes than we send, then slam the connection:
            # the client's resp.read() raises http.client.IncompleteRead.
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", "4096")
            self.end_headers()
            self.wfile.write(b'{"jsonrpc": "2.0"')
            self.wfile.flush()
            self.connection.close()
        elif srv.behavior == "not_json":
            self._send(200, b"<html>proxy error</html>")
        elif srv.behavior == "http_error":
            # The server's own HTTP refusals (401 unauthorized, 403 browser_origin, 415 content_type)
            # carry a full JSON-RPC error envelope, id null; `srv.http_body` overrides it (a proxy's page).
            body = srv.http_body if srv.http_body is not None else json.dumps({
                "jsonrpc": "2.0", "id": None, "error": srv.error}).encode("utf-8")
            self._send(srv.http_status, body)
        elif srv.behavior == "drop_then_ok":
            # The first `srv.drops` requests are cut off with no reply at all (what a client sees while
            # the server's world is swapped out under it), then requests are answered as "ok".
            if srv.drops > 0:
                srv.drops -= 1
                self.close_connection = True
                self.connection.close()
                return
            result = srv.results.pop(0) if getattr(srv, "results", None) else srv.result
            self._send(200, json.dumps({"jsonrpc": "2.0", "id": srv.last_request["id"],
                                        "result": result}).encode("utf-8"))

    def _send(self, code: int, body: bytes) -> None:
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):  # keep pytest output clean
        pass


class StubRsServer(http.server.ThreadingHTTPServer):
    daemon_threads = True
    behavior = "ok"
    result: dict = {}
    results: list = []   # optional per-request reply queue (popped left-to-right); see _StubHandler
    error: dict = {}     # the `error` object behavior "rpc_error" / "http_error" sends; see stub_server
    http_status = 401    # behavior "http_error": the HTTP status
    http_body = None     # behavior "http_error": a raw body instead of the envelope
    drops = 0            # behavior "drop_then_ok": how many requests are cut off first
    describe = None      # the `describe` result (stub_server: a matching server's); None = handled as any call
    delay_s = 0.0        # seconds every reply but `describe` waits before it is sent
    last_request = None
    requests: list = []  # every request received, in order (stub_server: fresh per test)
    by_method: dict = {}  # behavior "ok", queue empty: the result for a method by name (stub_server: fresh)
    last_headers = None


@pytest.fixture
def stub_server():
    srv = StubRsServer(("127.0.0.1", 0), _StubHandler)
    srv.results = []   # fresh per test (never mutate the shared class-level default)
    srv.requests = []
    srv.by_method = {}
    srv.error = {"code": -32001, "message": "No matching actor"}   # an error with no data, as a test may replace it
    srv.describe = {"schema_version": json.loads(_SCHEMA_COPY.read_text(encoding="utf-8"))["version"],
                    "methods": [], "build_config": "editor", "world_name": "Stub", "net_mode": "standalone"}
    # poll_interval: shutdown() waits up to one poll, and the 0.5 s default put that wait on every test.
    threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True).start()
    srv.endpoint = f"127.0.0.1:{srv.server_address[1]}"
    yield srv
    srv.shutdown()
    srv.server_close()
