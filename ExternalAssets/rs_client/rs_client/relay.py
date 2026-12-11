"""Reach RS's RPC on Windows from WSL with no firewall rule: a relay through WSL interop.

To Windows, WSL is another machine, so a WSL client reaching a Windows engine needs RS to listen on every
interface and the firewall to let WSL in, which needs an admin step, and on a machine whose group policy
ignores local rules even that does nothing. The relay goes round it. WSL starts a small Windows PowerShell
program through interop (no admin step); it talks to RS over 127.0.0.1, which no firewall rule touches, and to
WSL over its stdin and stdout. So RS keeps its loopback bind.

The relay is presented as an ADDRESS in WSL (``Relay.endpoint``, ``127.0.0.1:<port>``), not as a transport inside
:class:`~rs_client.core.RsClient`: every tool that reaches RS by ``host:port`` (RsClient, the stage harness, the
runner's readiness check) uses it unchanged. Its Windows half starts in about 1 s, once. Measured through this module
against a real engine, 300 calls each (2026-11-06): median 41.6 ms through the relay, 44.7 ms over the network
path (here a VPN route); the time is the engine's own.

Use :func:`start_relay` from Python, or the command line: ``python -m rs_client.relay serve --port 8991`` prints
the endpoint and runs until killed; ``python -m rs_client.relay probe <endpoint>`` exits 0 once RS answers.

Only ``POST /rpc`` is relayed, with the request headers RS reads (``Authorization``, ``Content-Type``,
``Origin``) and ``Accept`` passed through as sent, so RS's own refusals (a missing token, a browser origin, a
wrong content type) still apply. One request at a time: RS answers on its game thread anyway.
"""
from __future__ import annotations

import argparse
import base64
import http.server
import os
import shutil
import signal
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path
from types import TracebackType

from .core import RsError

__all__ = ["Relay", "RelayError", "start_relay", "probe"]

#: The request headers passed to RS as sent: the three RS reads, and Accept. Anything else is dropped.
FORWARDED_HEADERS = ("authorization", "content-type", "origin", "accept")

#: The Windows half (Windows PowerShell 5.1), shipped beside this module.
WINDOWS_SCRIPT = Path(__file__).with_name("relay_windows.ps1")

#: The largest request body relayed (RPC bodies are small; this only bounds a runaway client).
MAX_BODY_BYTES = 64 * 1024 * 1024


class RelayError(RsError, RuntimeError):
    """The relay could not start: no ``powershell.exe`` (WSL interop off), or its Windows half died at once."""


class Relay:
    """A running relay: a forwarder on ``127.0.0.1`` in WSL, and the Windows process it talks through.

    Made by :func:`start_relay`. Closing it (or leaving its ``with`` block) stops both.

    Parameters
    ----------
    server : http.server.ThreadingHTTPServer
        The forwarder, already bound.
    process : subprocess.Popen[bytes]
        The Windows half, started.
    """

    def __init__(self, server: http.server.ThreadingHTTPServer, process: subprocess.Popen[bytes]) -> None:
        self._server = server
        self._process = process
        self._lock = threading.Lock()          # one request at a time through the pipes
        self._closed = threading.Event()
        self._thread = threading.Thread(target=server.serve_forever, name="rs_client-relay", daemon=True)
        self._thread.start()

    @property
    def endpoint(self) -> str:
        """The ``host:port`` to give a client in place of RS's address."""
        host, port = self._server.server_address[:2]
        return f"{host!s}:{port}"

    @property
    def alive(self) -> bool:
        """Whether the Windows half still runs."""
        return self._process.poll() is None

    def roundtrip(self, headers: list[tuple[str, str]], body: bytes) -> tuple[int, str, bytes]:
        """Send one request through the Windows half and wait for its answer.

        Parameters
        ----------
        headers : list[tuple[str, str]]
            The request headers to pass on.
        body : bytes
            The request body.

        Returns
        -------
        tuple of (int, str, bytes)
            RS's HTTP status, its Content-Type and its body; status 0 when the request failed (the body is then
            the error text: RS not listening, say).
        """
        # A header value keeps no line break of its own (an obs-fold): one header per line on the Windows side.
        text = "\n".join(f"{k}: {' '.join(v.splitlines())}" for k, v in headers)
        line = base64.b64encode(text.encode("latin-1", "replace")) + b"\t" + base64.b64encode(body) + b"\n"
        with self._lock:
            if self._closed.is_set() or not self.alive:
                return 0, "", b"the relay's Windows process is not running"
            stdin, stdout = self._process.stdin, self._process.stdout
            assert stdin is not None and stdout is not None
            try:
                stdin.write(line)
                stdin.flush()
                answer = stdout.readline()
            except OSError as e:
                return 0, "", f"the relay's Windows process could not be reached: {e!r}".encode()
        if not answer:
            return 0, "", b"the relay's Windows process exited"
        try:
            status, ctype, payload = answer.rstrip(b"\r\n").split(b"\t", 2)
            return int(status), base64.b64decode(ctype).decode(), base64.b64decode(payload)
        except ValueError:
            return 0, "", b"the relay's Windows process sent a malformed answer: " + answer[:200]

    def close(self) -> None:
        """Stop the forwarder and end the Windows half.

        Never waits for a request in flight: the Windows half is ended (its stdin closed, then killed after a
        second), which ends a request stuck on an engine that does not answer with a 502.
        """
        if self._closed.is_set():
            return
        self._closed.set()
        # NOTE: not under the request lock. A request in flight holds it, and with an engine that never answers
        # it would hold it forever (testbed review, 2026-11-06).
        if self._process.stdin is not None:
            try:
                self._process.stdin.close()
            except OSError:
                pass
        try:
            self._process.wait(timeout=1)
        except subprocess.TimeoutExpired:
            self._process.kill()
            self._process.wait(timeout=5)
        self._server.shutdown()
        self._server.server_close()

    def __enter__(self) -> Relay:
        """Enter a ``with`` block.

        Returns
        -------
        Relay
            This relay.
        """
        return self

    def __exit__(self, exc_type: type[BaseException] | None, exc: BaseException | None,
                 tb: TracebackType | None) -> None:
        """Leave a ``with`` block: :meth:`close`; an exception from the block propagates.

        Parameters
        ----------
        exc_type : type[BaseException] | None
            The block's exception type, or None.
        exc : BaseException | None
            The block's exception, or None.
        tb : TracebackType | None
            Its traceback, or None.
        """
        self.close()


class _Forwarder(http.server.ThreadingHTTPServer):
    daemon_threads = True
    relay: Relay


class _Handler(http.server.BaseHTTPRequestHandler):
    server: _Forwarder
    timeout = 60   # seconds to read a request from the client; a stalled client does not hold a thread forever

    def do_POST(self) -> None:  # noqa: N802 (the stdlib's name)
        if self.path.split("?", 1)[0] != "/rpc":
            self._reply(404, "text/plain", b"rs_client relay: only POST /rpc is relayed\n")
            return
        try:
            length = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            length = -1
        if not 0 <= length <= MAX_BODY_BYTES:
            self._reply(400, "text/plain", b"rs_client relay: a bad or too large Content-Length\n")
            return
        body = self.rfile.read(length)
        headers = [(k, v) for k, v in self.headers.items() if k.lower() in FORWARDED_HEADERS]
        status, ctype, payload = self.server.relay.roundtrip(headers, body)
        if status == 0:
            self._reply(502, "text/plain", b"rs_client relay: " + payload + b"\n")
        else:
            self._reply(status, ctype, payload)

    def _reply(self, status: int, ctype: str, payload: bytes) -> None:
        try:
            self.send_response(status)
            if ctype:
                self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
        except OSError:
            pass   # the client gave up (its own timeout) before the answer came

    def log_message(self, format: str, *args: object) -> None:  # noqa: A002 (the stdlib's name)
        pass


def _encoded_command(rs_port: int) -> str:
    script = f"$Port = {int(rs_port)}\n" + WINDOWS_SCRIPT.read_text(encoding="utf-8")
    return base64.b64encode(script.encode("utf-16-le")).decode()


def start_relay(rs_port: int, *, listen_port: int = 0, powershell: str | None = None) -> Relay:
    """Start a relay to RS's RPC on this Windows machine's loopback, from WSL.

    Parameters
    ----------
    rs_port : int
        RS's RPC port on Windows (the project's ``HttpPort``, 8991 by default).
    listen_port : int
        The forwarder's port on ``127.0.0.1`` in WSL; 0 (the default) picks a free one.
    powershell : str | None
        The program that runs the Windows half; default ``powershell.exe`` on ``PATH`` (WSL interop).

    Returns
    -------
    Relay
        The running relay; give clients ``Relay.endpoint``.

    Raises
    ------
    RelayError
        When there is no ``powershell.exe`` (WSL interop disabled, or not in WSL), or its process ends at once.
    """
    exe = powershell or shutil.which("powershell.exe")
    if not exe:
        raise RelayError("no powershell.exe on PATH: WSL interop is off, or this is not WSL")
    try:
        # stderr is this process's: a Windows half that cannot run (a constrained-language policy, say) says why.
        process = subprocess.Popen(
            [exe, "-NoProfile", "-NonInteractive", "-EncodedCommand", _encoded_command(rs_port)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    except OSError as e:
        raise RelayError(f"could not start {exe} (is WSL interop on?): {e}") from e
    time.sleep(0.05)
    if process.poll() is not None:
        raise RelayError(f"the relay's Windows process exited at once (status {process.returncode})")
    server = _Forwarder(("127.0.0.1", listen_port), _Handler)
    relay = Relay(server, process)
    server.relay = relay
    return relay


def probe(endpoint: str, timeout_s: float = 5.0) -> tuple[bool, str]:
    """Tell whether RS answers through ``endpoint``: any HTTP answer from RS, a refusal included.

    Parameters
    ----------
    endpoint : str
        A relay's ``host:port`` (or RS's own).
    timeout_s : float
        How long to wait for the answer.

    Returns
    -------
    tuple of (bool, str)
        True when RS answered; False when nothing listens or the relay answered 502 (RS did not), with why: the
        relay's own message, which names what failed on the Windows side.
    """
    request = urllib.request.Request(f"http://{endpoint}/rpc", data=b"{}", method="POST",
                                     headers={"Content-Type": "application/json"})
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    try:
        with opener.open(request, timeout=timeout_s) as resp:
            return True, f"HTTP {resp.status}"
    except urllib.error.HTTPError as e:
        if e.code != 502:
            return True, f"HTTP {e.code}"
        return False, e.read().decode(errors="replace").strip()
    except OSError as e:
        return False, repr(e)


def _serve(args: argparse.Namespace) -> int:
    try:
        relay = start_relay(args.port, listen_port=args.listen_port)
    except RelayError as e:
        print(f"rs_client relay: {e}", file=sys.stderr)
        return 2
    stop = threading.Event()
    for sig in (signal.SIGTERM, signal.SIGINT):
        signal.signal(sig, lambda *_: stop.set())
    parent = os.getppid()
    print(relay.endpoint, flush=True)
    if args.endpoint_file:
        tmp = f"{args.endpoint_file}.tmp"
        Path(tmp).write_text(relay.endpoint + "\n")
        os.replace(tmp, args.endpoint_file)
    while not stop.wait(0.5):
        if not relay.alive:
            print("rs_client relay: the Windows process exited", file=sys.stderr)
            relay.close()
            return 1
        # With --with-parent, the relay ends when whoever started it is gone (a runner killed with SIGKILL, whose
        # cleanup never ran), rather than outliving it and holding what it held.
        if args.with_parent and os.getppid() != parent:
            break
    relay.close()
    return 0


def main(argv: list[str] | None = None) -> int:
    """Run the relay's command line: ``serve`` or ``probe``.

    Parameters
    ----------
    argv : list[str] | None
        The arguments; default ``sys.argv[1:]``.

    Returns
    -------
    int
        The exit status.
    """
    parser = argparse.ArgumentParser(prog="python -m rs_client.relay", description=__doc__.split("\n", 1)[0])
    sub = parser.add_subparsers(dest="cmd", required=True)
    serve = sub.add_parser("serve", help="run a relay until killed; print its endpoint")
    serve.add_argument("--port", type=int, default=8991, help="RS's RPC port on Windows (default 8991)")
    serve.add_argument("--listen-port", type=int, default=0, help="the forwarder's port in WSL (default: free)")
    serve.add_argument("--endpoint-file", help="also write the endpoint to this file once it listens")
    serve.add_argument("--with-parent", action="store_true", help="end when the process that started it ends")
    check = sub.add_parser("probe", help="exit 0 when RS answers through <endpoint>; else print why, exit 1")
    check.add_argument("endpoint")
    check.add_argument("--timeout", type=float, default=5.0)
    args = parser.parse_args(argv)
    if args.cmd == "serve":
        return _serve(args)
    answered, why = probe(args.endpoint, args.timeout)
    if not answered:
        print(why)
    return 0 if answered else 1


if __name__ == "__main__":
    sys.exit(main())
