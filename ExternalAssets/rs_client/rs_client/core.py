"""
RsClient — small synchronous HTTP+JSON-RPC client for the RealisticSensors API.

Uses Python stdlib (urllib.request + json). No external dependencies.

The class is sync and context-manager-shaped (shape α from the M3 design):

    with RsClient.connect("localhost:8991") as rs:
        drone = rs.find_actor(class_name_contains="UnrealRobot")
        cam = rs.attach_sensor(drone, "ThermalSensor", config={...})
        with rs.recording(output_path="./out"):
            time.sleep(5)

The class wraps the JSON-RPC methods declared in
RealisticSensors/Schema/rs_api.schema.json. Errors from the server raise
RsApiError with the JSON-RPC code preserved.
"""

from __future__ import annotations

import functools
import http.client
import importlib.resources
import json
import logging
import os
import pathlib
import platform
import subprocess
import time
import urllib.error
import urllib.request
from contextlib import contextmanager
from dataclasses import dataclass
from typing import Any, Iterable, Iterator, Mapping, Optional, Sequence, cast, overload

logger = logging.getLogger("rs_client")


def default_endpoint(port: int = 8991) -> str:
    """Resolve the default RS endpoint for the current host.

    ``$RS_ENDPOINT``, when set, is returned verbatim on every host, with no probe.
    Otherwise, on native Windows / macOS / non-WSL Linux: ``localhost:<port>``.

    On WSL, several Windows-host IPs are candidates and not all of them work
    on every host: the vEthernet (WSL) gateway is typically right, but some
    corporate-managed Windows machines have a Connection Security / IPsec /
    Always-On-VPN WFP filter that silently drops inbound packets on the WSL
    vNIC. On those hosts the VPN-tunnel IP is the only path that gets
    through. We probe candidates in order, returning the first whose TCP
    handshake completes within ~250ms.

    Order on WSL, after ``$RS_ENDPOINT``:

    1. ``$RS_HOST_IP`` (env override — ``<ip>:<port>`` verbatim, no probe).
    2. The vEthernet (WSL) gateway (``ip route`` ``default`` ``via``), probed.
    3. Other Windows IPv4 addresses ``ipconfig.exe`` lists (not ``127.*``), if available, probed.

    Falls back to ``localhost:<port>`` if nothing answers.

    NOTE: reaching UE from WSL requires the server to bind beyond loopback.
    RS defaults to localhost; the host UE project must opt in via its
    DefaultEngine.ini:
    [/Script/RealisticSensors.SensorApiSubsystem] HttpBindAddress=any
    together with an ApiToken (the client reads it from ``$RS_API_TOKEN``): a
    bind other machines can reach does not listen without one.

    Parameters
    ----------
    port : int
        The server's port. Default 8991.

    Returns
    -------
    str
        ``host:port``.
    """
    override = os.environ.get("RS_ENDPOINT")
    if override:
        return override

    if not _is_wsl():
        return f"localhost:{port}"

    explicit_host = os.environ.get("RS_HOST_IP")
    if explicit_host:
        return f"{explicit_host}:{port}"

    candidates: list[str] = []

    # Gateway from `ip route default`
    try:
        route = subprocess.check_output(["ip", "route"], stderr=subprocess.DEVNULL, text=True)
        for line in route.splitlines():
            if line.startswith("default"):
                parts = line.split()
                if "via" in parts:
                    candidates.append(parts[parts.index("via") + 1])
                    break
    except (OSError, subprocess.CalledProcessError):
        pass

    # ipconfig.exe — gives every Windows IP including VPN tunnels.
    try:
        ipconfig_out = subprocess.check_output(
            ["/mnt/c/Windows/System32/ipconfig.exe"],
            stderr=subprocess.DEVNULL, text=True, timeout=3,
        )
        import re
        for line in ipconfig_out.splitlines():
            m = re.search(r"IPv4[\w. ]*\.\s*:\s*(\d+\.\d+\.\d+\.\d+)", line)
            if m:
                ip = m.group(1)
                if ip not in candidates and not ip.startswith("127."):
                    candidates.append(ip)
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired):
        pass

    import socket
    for ip in candidates:
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
                s.settimeout(0.25)
                if s.connect_ex((ip, port)) == 0:
                    return f"{ip}:{port}"
        except OSError:
            continue

    return f"localhost:{port}"


def _is_wsl() -> bool:
    """Tell whether this process runs inside WSL (Windows Subsystem for Linux)."""
    if platform.system() != "Linux":
        return False
    try:
        with open("/proc/version", "r", encoding="utf-8", errors="ignore") as f:
            return "microsoft" in f.read().lower()
    except OSError:
        return False


@overload
def wslpath_from_windows(path: str) -> str: ...
@overload
def wslpath_from_windows(path: None) -> None: ...
def wslpath_from_windows(path: Optional[str]) -> Optional[str]:
    r"""Translate a Windows-style path (``D:/foo`` or ``D:\foo``) to a WSL path when inside WSL.

    The WSL form is ``/mnt/d/foo``. On native Windows / macOS / non-WSL Linux this is a
    pass-through, and so it is for a path that does not start with a drive letter.

    UE always returns paths in Windows format on Windows hosts (``D:/...``),
    and WSL Python's ``os.path`` / ``glob`` do not interpret drive letters —
    so without this, every path returned by the server is unusable from
    WSL-side tests. Applied automatically inside :class:`RecordingSession`
    and :func:`RsClient.get_recording_status` so callers don't have to think
    about it.

    Parameters
    ----------
    path : Optional[str]
        The server's path, or None.

    Returns
    -------
    str or None
        The translated path; ``path`` itself when there is nothing to translate (None included).
    """
    if path is None or not _is_wsl():
        return path
    import re
    m = re.match(r"^([A-Za-z]):[\\/](.*)$", path)
    if not m:
        return path
    drive, rest = m.group(1).lower(), m.group(2).replace("\\", "/")
    return f"/mnt/{drive}/{rest}"


class RsError(Exception):
    """Base of rs_client's own errors (testbed 2.1d A3); a few builtins are raised too (below).

    ``except RsError`` catches the server's refusals (:class:`RsApiError`), a
    server that could not be reached (:class:`RsTransportError`), a server built for another schema
    (:class:`RsSchemaMismatch`, from :meth:`RsClient.connect`), and the client's own checks
    on a reply that succeeded (:class:`RsPoseError`, :class:`RsCaptureError`,
    :class:`RsExportsSkippedError`, :class:`RsTargetLostError`,
    :class:`~rs_client.thermal.RsThermalSolveError`, and
    :class:`~rs_client.testing.SessionViewportError`, which keeps its builtin base too,
    ``ValueError``). Catch a subclass to handle one kind. Code built on rs_client derives its
    own errors from it too (the testbed stage harness's ``FrameDroppedError``, also a
    ``TimeoutError``).

    Not an RsError: a builtin ``ValueError`` / ``TypeError`` / ``RuntimeError`` raised for a
    caller's mistake in the arguments it passed (a programmer error, not a run's outcome); the
    builtin ``TimeoutError`` of a wait that ran out (:meth:`RsClient.wait_until_reached`,
    :func:`~rs_client.testing.open_map_and_wait`); the builtin ``RuntimeError`` of
    :func:`~rs_client.testing.open_map_and_wait` when the old world cannot be marked or the new
    one answers under another name, and of :mod:`rs_client.exr` when OpenEXR is not installed;
    the ``OSError`` :mod:`rs_client.exr` raises for an incomplete EXR; and an exception from
    below rs_client that it lets through (an ``OSError`` reading a file).
    """


class RsApiError(RsError):
    """The server answered with a JSON-RPC error: it received the call and refused it.

    Its HTTP refusals are this too: a request refused on its token (HTTP 401, data.reason
    ``unauthorized``) or its headers (403 ``browser_origin``, 415 ``content_type``) comes back
    with a JSON-RPC error envelope (-32600) beside the status.

    ``code``, ``message`` and ``data`` are kept as attributes, as passed.

    Parameters
    ----------
    code : int
        The JSON-RPC error code (the schema's ERROR CONVENTIONS: -32001.. are RS's own).
    message : str
        The server's message.
    data : Optional[dict]
        The error's ``data`` object as the server sent it: ``reason`` (what went wrong, a word
        to branch on), ``field`` (the params path of the value at fault, when one is) and any
        keys that reason carries -- the schema's ``definitions.error_data`` lists each. None
        (the default) when the server sent none (an error the client raises itself).
    """

    def __init__(self, code: int, message: str, data: Optional[dict] = None) -> None:
        super().__init__(f"[{code}] {message}")
        self.code = code
        self.message = message
        self.data = data


class RsTransportError(RsError):
    """The call never got the server's answer.

    The server is unreachable, the connection dropped mid-response, or the body was not one:
    not JSON, JSON that is not an object (a list, a string), or an ``error`` member that is not
    a well-formed JSON-RPC error -- an HTTP error status included, when its body is not a
    JSON-RPC error (a proxy's page), and an envelope with neither an ``error`` nor a ``result``
    object (a missing, null or non-object ``result``).

    Not an :class:`RsApiError`: no JSON-RPC answer reached the client, so there is no code and
    no data. The server's own HTTP refusals (401, 403, 415) DO carry one and are
    :class:`RsApiError`. A handler that should survive both a refusal and an unreachable server
    catches :class:`RsError`.
    """


class RsSchemaMismatch(RsError):
    """The server serves another contract than the one this rs_client was written against.

    :meth:`RsClient.connect` asks the server's ``describe`` for its ``schema_version`` and raises
    this when it is not the ``version`` of the schema copy rs_client ships
    (``rs_client/schema/rs_api.schema.json``, the plugin's ``Schema/rs_api.schema.json`` byte for
    byte; RS ADR-0044). Use an rs_client from the same RS commit as the server.

    ``server_version`` and ``client_version`` are kept as attributes, as passed.

    Parameters
    ----------
    server_version : Optional[str]
        The server's ``schema_version``; None when its ``describe`` reply carried none.
    client_version : str
        The shipped schema copy's ``version``.
    """

    def __init__(self, server_version: Optional[str], client_version: str) -> None:
        super().__init__(
            f"the server serves schema {'<none>' if server_version is None else server_version}, "
            f"this rs_client was written against schema {client_version}: use an rs_client from the "
            "server's RS commit")
        self.server_version = server_version
        self.client_version = client_version


@functools.lru_cache(maxsize=1)
def _shipped_schema() -> dict:
    """Load the schema copy shipped as package data (``rs_client/schema``), parsed once."""
    text = importlib.resources.files("rs_client").joinpath("schema", "rs_api.schema.json").read_text(encoding="utf-8")
    return json.loads(text)


def _shipped_schema_version() -> str:
    """Return the ``version`` of the schema copy shipped as package data (``rs_client/schema``)."""
    return _shipped_schema()["version"]


def method_timeout_s(method: str, default_s: float = 30.0) -> float:
    """Return the client's timeout for one call of ``method``, in seconds (RS ADR-0044 decision 10).

    A method whose shipped schema entry carries ``x-worst-case-seconds`` gets the LONGER of that worst case
    times the schema's ``x-timeout-margin`` and ``default_s``; every other method gets ``default_s``. The
    worst case is the bound of the parts its ``x-worst-case-basis`` lists, on the machine and date the
    schema's top-level ``x-measured-on`` names — not the longest the call can take: each basis names what it
    leaves out (a GPU readback wait, a first capture's shader compile in an editor build, a large fresh
    folder). The margin is there because the measurement is the measuring machine's: on a slower one a call
    that would have finished would otherwise time out. ``default_s`` can only lengthen a call's wait: a
    caller that knows its call pays something the schema cannot bound passes a longer ``timeout_s``.

    Parameters
    ----------
    method : str
        The JSON-RPC method name.
    default_s : float
        The client's ``timeout_s``: the timeout of a method the schema gives no worst case, and the least
        any method waits. Default 30.0.

    Returns
    -------
    float
        Seconds.
    """
    schema = _shipped_schema()
    worst = schema["methods"].get(method, {}).get("x-worst-case-seconds")
    return default_s if worst is None else max(float(worst) * float(schema["x-timeout-margin"]), default_s)


def _error_of(body: bytes) -> "Optional[RsApiError]":
    """Build the :class:`RsApiError` a JSON-RPC error envelope in ``body`` carries.

    None when the body is not one (not JSON, not an object, no ``error`` object with an
    integer ``code``).
    """
    try:
        response = json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None
    err = response.get("error") if isinstance(response, dict) else None
    if not isinstance(err, dict) or not isinstance(err.get("code"), int):
        return None
    data = err.get("data")
    return RsApiError(err["code"], str(err.get("message", "unknown error")),
                      data if isinstance(data, dict) else None)

class RsPoseError(RsError):
    """Raised when an actor did not end up where it was told to go.

    Two distinct failures share this type because they are the same defect at
    the call site — the caller believes the rig moved and it did not:

    - ``moved=False``: the server refused the move (a Static-mobility actor is
      the common case). ``set_actor_transform`` still returns success.
    - ``moved=True``: the move happened but landed outside tolerance (physics
      pushed back, a collision blocked the teleport, an attachment overrode it).

    ``requested`` / ``actual`` are both carried so the message can print the
    gap rather than making the caller re-query the pose. All three are kept as
    attributes, as passed.

    Parameters
    ----------
    requested : Pose
        Where the actor was sent.
    actual : Pose
        Where the server says it is.
    moved : bool
        The server's ``moved``: False when it refused the move.
    """

    def __init__(self, requested: "Pose", actual: "Pose", moved: bool) -> None:
        super().__init__(
            f"actor did not reach the requested pose (moved={moved}): "
            f"requested loc={requested.location} rot={requested.rotation_pyr_deg}; "
            f"actual loc={actual.location} rot={actual.rotation_pyr_deg}")
        self.requested = requested
        self.actual = actual
        self.moved = moved


class RsCaptureError(RsError):
    """Raised when a ``capture`` came back incomplete, or a ``set_pose`` reply lacks the pose.

    The capability's whole value is that one call yields ONE complete,
    co-registered, on-disk frame across every World-mode sensor. A capture that
    is missing a sensor, or whose exports never drained, breaks that invariant —
    and a ``CaptureRecord.path`` built from it would name a file that is not
    there (or is another frame's). Raising is the only honest answer; the raw
    server result is kept on ``.result`` so a caller can inspect which sensor
    dropped out.

    :meth:`RsClient.set_pose` raises it too, when the ``set_actor_transform`` reply lacks
    ``location`` or ``rotation_pyr`` (the reply on ``.result``).

    Parameters
    ----------
    message : str
        What was incomplete.
    result : dict
        The server's reply, kept on ``.result``.
    """

    def __init__(self, message: str, result: dict) -> None:
        super().__init__(message)
        self.result = result

@dataclass(frozen=True)
class ActorHandle:
    """An actor in the server's world, as ``find_actors`` returns it.

    Attributes
    ----------
    actor_id : str
        The server's id for the actor; what the client sends as ``actor_id``.
    name : str
        The actor's FName (``GetName()``).
    class_name : str
        The actor's class.
    addressable_name : Optional[str]
        The ADR-0024 name the server addresses this actor by (RS_Name tag value, else FName),
        spelled by the server; what ``find_sensor`` sends as ``host_name``. None when the reply
        carried none.
    label : Optional[str]
        The editor-only ActorLabel; None in every non-editor build (the server sends it only
        under WITH_EDITOR: a packaged game, development or shipping, has none).
    location : Optional[tuple[float, float, float]]
        World ``(x, y, z)``, cm.
    rotation_pyr : Optional[tuple[float, float, float]]
        World ``(pitch, yaw, roll)``, degrees.
    tags : tuple[str, ...]
        ``AActor::Tags``, verbatim and in order.
    """

    actor_id: str
    name: str
    class_name: str
    # The ADR-0024 name the server addresses this actor by (RS_Name tag value, else FName) —
    # spelled by the server, never re-derived here from `tags`. What find_sensor sends as host_name.
    addressable_name: Optional[str] = None
    label: Optional[str] = None  # editor-only ActorLabel; absent in every non-editor build
    location: Optional[tuple[float, float, float]] = None       # world (x, y, z) cm
    rotation_pyr: Optional[tuple[float, float, float]] = None   # world (pitch, yaw, roll) deg
    tags: tuple[str, ...] = ()   # AActor::Tags, verbatim and in order


@dataclass(frozen=True)
class RefusedSensor:
    """A sensor the server REFUSED for a session because its output folder was taken.

    Two hosts carrying one RS_Name value (or one FName in two sublevels) would put two sensors
    on one folder, where they overwrite each other's files; the second is not recorded.
    Give one host a unique RS_Name.

    The same refusal is made across owners (the world recorder and every controller run their
    own session), for what would collide: the resolved folder, always; and, for each sink in the
    sensor's list that addresses records by export name rather than by path (``ros``: its topic
    prefix — not ``files``), the address that sink gives the sensor, so two same-named actors are
    refused the second even under different output roots — and within one session too: two
    sensors a listed sink gives one address (``Cam-1`` / ``Cam_1`` with ``ros``) are two folders
    and one topic, and the second is refused whole. Spawned copies of one Blueprint, each
    with its own controller and output root and ``files`` only, all record. Names are read when a
    session begins and when a sensor registers: after giving the actor its own RS_Name, start a
    new session or detach and attach the sensor.

    Attributes
    ----------
    sensor_id : str
        The refused sensor.
    folder : str
        The folder it would export to (server path, verbatim).
    taken_by : str
        The sensor that holds the folder, or across owners the folder or sink address.
    """

    sensor_id: str   # the refused sensor
    folder: str      # the folder it would export to (server path, verbatim)
    taken_by: str    # the sensor that holds the folder, or across owners the folder or sink address


def _refusal(obj: Any) -> Optional[RefusedSensor]:
    if not isinstance(obj, dict):
        return None
    return RefusedSensor(sensor_id=str(obj.get("sensor_id")), folder=str(obj.get("folder")),
                         taken_by=str(obj.get("taken_by")))


def _warn_refused(refusals: Iterable[RefusedSensor], where: str) -> None:
    for r in refusals:
        logger.warning("%s: sensor %s REFUSED (not recorded) — %s holds its folder %s, or the address a "
                       "name-addressed sink gives both; give each host its own RS_Name, then start a new "
                       "session or detach and attach the sensor", where, r.sensor_id, r.taken_by, r.folder)


def _not_initialized(result: Any) -> tuple[str, ...]:
    """Read a recording reply's ``not_initialized_sensors`` (schema 2026-11-15.2).

    A reply without it (an older server) reads as none: old data, not old code. An item that is
    not a string is skipped.
    """
    ids = result.get("not_initialized_sensors") if isinstance(result, dict) else None
    return tuple(i for i in ids if isinstance(i, str)) if isinstance(ids, list) else ()


def _warn_not_initialized(sensor_ids: Iterable[str], where: str) -> None:
    for sensor_id in sensor_ids:
        logger.warning("%s: sensor %s NOT STARTED (not recorded) — the session took it in but it did not "
                       "initialize; the engine log's Error says why (e.g. a sensor that asks for another data asset "
                       "or label tag prefix than its world's is refused, RS ADR-0051)", where, sensor_id)


@dataclass(frozen=True)
class ActorNamesReport:
    """The plugin's actor-name report (schema actor_names_report).

    What this world's outputs wrote since `since_seq` (a session's reply: since that session began).

    Every output that writes an actor's name — the writers of RS ADR-0024's table (``## The
    writers``) — records the write, whoever writes it: the world recorder, a Sensor Controller, a
    Manual sensor. ``unnamed``: objects written while ONE usable RS_Name
    tag did not name them (each with ``spawned`` and, for an actor no saved tag can name, the
    ``reason``). ``shared``: names two objects that existed at the same time were written under in one
    namespace (a session's output root, a Manual sensor's folder, a name-addressed sink such as
    ``ros``) — sessions one after the other included; their records cannot be told apart by name.
    ``warnings``: the four kinds that refuse nothing anywhere (``shared_with_unwritten``,
    ``tracker_and_actor``, ``thermal_key``, ``renamed``), each list's full count in
    ``warning_counts``. The server refuses NOTHING for any of it; render_api's ``actor_names:
    "refuse"`` fails a render on ``unnamed_count`` or ``shared_count`` above 0.

    Lists are capped at 64 (the plugin's dicts, kept as read); every count is the full count.

    Attributes
    ----------
    schema : str
        The report's own shape version.
    world : str
        The world's object path name; ``""`` when the report was built without a world.
    since_seq : int
        The ledger sequence number it was built from; 0: the world's whole ledger.
    objects : int
        How many objects have an entry written after ``since_seq``.
    unnamed_count : int
        The full count of ``unnamed``.
    unnamed : tuple
        The plugin's dicts, as read (above).
    shared_count : int
        The full count of ``shared``.
    shared : tuple
        The plugin's dicts, as read (above).
    warning_count : int
        The sum of ``warning_counts``.
    warning_counts : dict
        Each warning list's full count, by kind.
    warnings : dict
        The warning lists, by kind (above).
    thermal_keys_judged : bool
        True only when the report says true; false when it was built without the world's
        thermal subsystem, so ``thermal_key`` was not judged.
    """

    schema: str
    world: str
    since_seq: int
    objects: int
    unnamed_count: int
    unnamed: tuple          # the plugin's dicts, as read
    shared_count: int
    shared: tuple
    warning_count: int
    warning_counts: dict    # each warning list's full count, by kind
    warnings: dict
    thermal_keys_judged: bool

    @property
    def is_clean(self) -> bool:
        """True when no object was written unnamed and no name was shared (warnings aside)."""
        return self.unnamed_count == 0 and self.shared_count == 0


def _report_count(value: Any) -> int:
    """Read a report's count as the server writes it: a non-negative int (true is not 1); 0 for anything else."""
    return value if isinstance(value, int) and not isinstance(value, bool) and value >= 0 else 0


def actor_names_of(reply: dict):
    """Parse the :class:`ActorNamesReport` in a recording reply's `actor_names`.

    For the dict ``stop_recording`` returns; :class:`RecordingSession` and
    :class:`RecordingStatus` already carry it parsed. The start, status and stop replies of one
    session report from the same point (the session's start), so the stop reply's report is
    complete. The client carries the report as the server wrote it; judging it is the caller's
    (render_api's ``actor_names: "refuse"``), and ``unnamed`` / ``shared`` stay the schema's dicts,
    with no typed copy of their shape to drift. Never raises: a malformed field reads as nothing
    (a count that is not a non-negative integer as 0, a list that is not a list as empty, an object
    that is not one as ``{}``) — which is NOT "clean", only "not said".

    Parameters
    ----------
    reply : dict
        The reply; anything that is not a dict reads as a reply without the report.

    Returns
    -------
    ActorNamesReport or None
        The report; None when the reply has none (or ``actor_names`` is not an object).
    """
    r = reply.get("actor_names") if isinstance(reply, dict) else None
    if not isinstance(r, dict):
        return None

    def text(key):
        return r[key] if isinstance(r.get(key), str) else ""

    def listed(key):
        return tuple(r[key]) if isinstance(r.get(key), list) else ()

    def mapping(key):
        return dict(r[key]) if isinstance(r.get(key), dict) else {}

    return ActorNamesReport(text("schema"), text("world"),
                            _report_count(r.get("since_seq")), _report_count(r.get("objects")),
                            _report_count(r.get("unnamed_count")), listed("unnamed"),
                            _report_count(r.get("shared_count")), listed("shared"),
                            _report_count(r.get("warning_count")), mapping("warning_counts"),
                            mapping("warnings"),
                            r.get("thermal_keys_judged") is True)


def _describe_shared_names(report: ActorNamesReport) -> str:
    """Describe a report's shared names in one log sentence.

    How many, the first listed with their namespace and objects, and what to do. "" when there
    is none. Never raises: `actors` that is not a list names no object.
    """
    if report is None or not report.shared_count:
        return ""
    def one(e):
        actors = [a.get("actor") for a in (e["actors"] if isinstance(e.get("actors"), list) else [])
                  if isinstance(a, dict)]
        count = e.get("actor_count") if _report_count(e.get("actor_count")) else len(actors)
        return "'%s' (%s objects in %s: %s%s)" % (e.get("name"), count, e.get("namespace"),
                                                  ", ".join(str(a) for a in actors), ", ..." if count > len(actors) else "")
    listed = [one(e) for e in report.shared if isinstance(e, dict)]
    more = report.shared_count - len(listed)
    return ("%d name(s) were written for two objects that existed at the same time, in one namespace — their records "
            "cannot be told apart by name: %s%s. Nothing was refused; give each object its own RS_Name"
            % (report.shared_count, "; ".join(listed) or "none listed",
               ("; and %d more" % more) if more > 0 and listed else ""))


@dataclass(frozen=True)
class SensorHandle:
    """A sensor component on an actor, as ``attach_sensor``, ``list_sensors`` and ``find_sensor`` return it.

    Attributes
    ----------
    sensor_id : str
        The server's id for the sensor; what the client sends as ``sensor_id``.
    type_name : Optional[str]
        The sensor's class name without the ``U`` (``"ThermalSensor"``).
    is_initialized : Optional[bool]
        Whether the sensor was initialized, as the reply said; None when it did not say.
    refused : Optional[RefusedSensor]
        Set when the server refuses the sensor (below): it is attached but NOT recorded.
        Callers relying on its data MUST check this.
    """

    sensor_id: str
    type_name: Optional[str] = None
    is_initialized: Optional[bool] = None
    # Set when the server refuses the sensor (attach_sensor, list_sensors, find_sensor `refused` —
    # the running world session's refusal, or its controller's) because its output folder is taken
    # in that session, or another owner's running session holds its folder or the address a
    # name-addressed sink gives it (RefusedSensor): it is attached but NOT recorded. Callers
    # relying on its data MUST check this.
    refused: Optional[RefusedSensor] = None


@dataclass(frozen=True)
class RecordingSession:
    """A world recording session ``start_recording`` started.

    Attributes
    ----------
    session_id : str
        The server's id for the session.
    output_path : str
        The session folder, locally usable (WSL-translated).
    output_path_wire : str
        The session folder exactly as the server sent it (Windows form on a Windows host).
    previous : Optional[RecordingStatus]
        The session this one took over (``force=True``), stopped; None when there was none.
    refused_sensors : tuple[RefusedSensor, ...]
        The sensors this session refused (below): NOT recorded.
    not_initialized_sensors : tuple[str, ...]
        The sensor_ids of the sensors this session took in but could not start (below): NOT recorded.
    actor_names : Optional[ActorNamesReport]
        What every output wrote as this session started (below); None from an older server.
    cleared_existing : bool
        ``start_recording(fresh=True)`` removed a folder that already existed at ``output_path``.
    landscape_grass : Optional[str]
        Who owned landscape grass residency for this session (below); None from an older server.
    """

    session_id: str
    output_path: str
    output_path_wire: str = ""   # exactly as the server sent it (Windows form on a Windows host)
    previous: Optional["RecordingStatus"] = None
    # Sensors this session refused — their output folder was taken in it, or a controller's
    # running session holds their folder or a name-addressed sink's address for them: NOT recorded.
    refused_sensors: tuple[RefusedSensor, ...] = ()
    # Sensors this session took in but could not start (not initialized, whatever the reason: e.g. a sensor refused
    # for another data asset or label tag prefix than its world's, RS ADR-0051): NOT recorded. () from a server older
    # than schema 2026-11-15.2.
    not_initialized_sensors: tuple[str, ...] = ()
    # What every output wrote as this session started (ActorNamesReport, since this session's begin):
    # its tracked actors, trackers, sensor hosts, the instance maps it opened — and any other owner's
    # writes the server recorded in the same span (one recorded once before it, such as a controller
    # session's sensor host at its join, is not listed). Reported, never refused. None from a server older than schema
    # 2026-10-19.1.
    actor_names: Optional[ActorNamesReport] = None
    # start_recording(fresh=True) removed a folder that already existed at output_path.
    cleared_existing: bool = False
    # Who owned landscape grass residency for this session (RS ADR-0036): "engine",
    # "deterministic", or "none" (the world has no landscape grass). None: an older server.
    landscape_grass: Optional[str] = None


@dataclass(frozen=True)
class RecordingStatus:
    """Snapshot of (or info about) a USensorWorldSubsystem recording session.

    For round-tripping a restart, pass ``session_name`` and ``output_root_wire``
    back into ``start_recording`` — the *_wire fields are exactly what the
    server sent (Windows-style on a Windows host); the non-wire fields are
    WSL-translated for local filesystem access and must never go back on the
    wire (review finding 1.3). Do NOT use ``output_path`` for a restart:
    it's the resolved on-disk path and would cause the server to double-nest
    the new session inside the prior session's folder. Pass ``fresh=True`` too: the
    prior session's folder may hold its frames (it does once it captured one), and a
    restart without it is then refused (``session_folder_in_use``); ``fresh=True``
    deletes them first. Pass its ``backlog_policy``, and its ``landscape_grass``
    unless that is ``"none"`` (no landscape grass), which ``start_recording`` does not take.

    Every field but ``is_recording`` and ``refused_sensors`` is None when the reply lacked it
    (an older server, or a field only the other source carries; the comments at the fields say
    which).

    Attributes
    ----------
    is_recording : bool
        Whether a session is running (always False for a ``previous_session``).
    session_id : Optional[str]
        The session's id.
    session_name : Optional[str]
        The session's name.
    output_root : Optional[str]
        The output root, WSL-translated.
    output_path : Optional[str]
        The session folder, WSL-translated; never for a restart (above).
    mode : Optional[str]
        The recording mode.
    timestep_seconds : Optional[float]
        The FixedTimestep step, seconds.
    frames_captured : Optional[int]
        The frames captured.
    timesteps_skipped : Optional[int]
        FixedTimestep steps dropped (below).
    exports_skipped : Optional[int]
        Files the export queue REFUSED (below): captured, NOT on disk.
    export_waits : Optional[int]
        How often the game thread waited for an export slot (below).
    export_wait_ms : Optional[float]
        The total of those waits, ms.
    frames_dropped_by_policy : Optional[int]
        Whole frames the session's sensors dropped under its ``backlog_policy`` ``"drop"`` (below).
    backlog_policy : Optional[str]
        The session's backlog policy, ``"wait"`` or ``"drop"`` (below).
    output_root_wire : Optional[str]
        The output root as the server sent it; round-trip THIS to ``start_recording``.
    output_path_wire : Optional[str]
        The session folder as the server sent it.
    landscape_grass : Optional[str]
        A ``previous_session``'s landscape_grass record.
    refused_sensors : tuple[RefusedSensor, ...]
        ``get_recording_status`` only: the sensors the running session refused (below).
    not_initialized_sensors : tuple[str, ...]
        ``get_recording_status`` only: the sensor_ids the running session took in but could not start (below).
    actor_names : Optional[ActorNamesReport]
        ``get_recording_status`` only: what every output wrote (below).
    """

    is_recording: bool
    session_id: Optional[str] = None
    session_name: Optional[str] = None
    output_root: Optional[str] = None
    output_path: Optional[str] = None
    mode: Optional[str] = None
    timestep_seconds: Optional[float] = None
    frames_captured: Optional[int] = None
    # FixedTimestep captures at most once per engine tick and carries at most one
    # step owed; steps beyond that are dropped and counted here (0 in other modes and
    # when not recording). Read with .get(), so an older server yields None.
    timesteps_skipped: Optional[int] = None
    # Files the export queue REFUSED in the session because it was full (RS ADR-0041): captured,
    # NOT on disk. get_recording_status: so far in the running session (0 when not recording);
    # start_recording's previous_session: the taken-over session's final count.
    exports_skipped: Optional[int] = None
    # The game thread WAITING for a slot in the full export queue instead of losing a file (RS
    # ADR-0041): how often, and the total wall time in ms — what backpressure cost the session.
    export_waits: Optional[int] = None
    export_wait_ms: Optional[float] = None
    # Whole frames the session's sensors dropped under its backlog_policy "drop" (testbed perf 3d step 7): asked
    # for, NOT lost — stop_recording does not raise on them. get_recording_status: so far (0 when not recording);
    # previous_session: the taken-over session's final count. None from a server older than schema 2026-11-14.1.
    frames_dropped_by_policy: Optional[int] = None
    # The session's backlog policy, "wait" or "drop": get_recording_status while recording, and previous_session.
    backlog_policy: Optional[str] = None
    output_root_wire: Optional[str] = None   # raw server string — round-trip THIS to start_recording
    output_path_wire: Optional[str] = None   # raw server string
    # start_recording's previous_session only: the taken-over session's landscape_grass record.
    landscape_grass: Optional[str] = None
    # get_recording_status only: every sensor the RUNNING session has refused so far (its folder
    # taken in the session, or held with its sink address by a controller's running session) —
    # including ones refused on a mid-session registration. NOT recorded.
    refused_sensors: tuple["RefusedSensor", ...] = ()
    # get_recording_status only: the sensors the RUNNING session took in but could not start so far (not initialized;
    # e.g. a sensor refused for another data asset or tag prefix than its world's), a mid-session join included. NOT
    # recorded.
    # () when not recording, and from a server older than schema 2026-11-15.2.
    not_initialized_sensors: tuple[str, ...] = ()
    # get_recording_status only: what every output wrote since the running session began
    # (ActorNamesReport) — or, with none running, since the last session began — a late spawn and a
    # sensor registering mid-session included, and any other owner's writes the server recorded in
    # the same span (one recorded once before it, such as a controller session's host, is not listed).
    # Reported, never refused. None from a server older than schema 2026-10-19.1.
    actor_names: Optional["ActorNamesReport"] = None


@dataclass(frozen=True)
class ControllerHandle:
    """A USensorController on an actor, as ``attach_controller`` returns it.

    Attributes
    ----------
    controller_id : str
        ``"<actor_name>::<controller_name>"``, the server's id for it.
    actor_id : str
        The actor it is on.
    is_capturing : Optional[bool]
        Whether it is capturing, as the reply said.
    tick_policy : Optional[str]
        Its tick policy, as the reply said.
    capture_rate_hz : Optional[float]
        Its capture rate, as the reply said.
    """

    # "<actor_name>::<controller_name>", the server's id for it (attach_controller's reply).
    controller_id: str
    actor_id: str
    is_capturing: Optional[bool] = None
    tick_policy: Optional[str] = None
    capture_rate_hz: Optional[float] = None

# ----------------------------------------------------------------------------
# Synchronized capture: who owns the clock. A free-running recording (EveryFrame,
# FixedTimestep) is clocked by the engine, so its frame count follows machine speed and
# scene cost (measured 2026-08-24: thermal Material mode held 1.91 fps at 640x480, and a
# 0.1 s timestep dropped 94 of 100 frames). A Manual session is clocked by Python: the
# script decides when a frame is taken, so the count is the script's. The shutter
# (capture) and the clock (advancing simulated time) are separate primitives; only the
# shutter is built.
# ----------------------------------------------------------------------------


@dataclass(frozen=True)
class Pose:
    """A world transform, in UE's own convention — no frame conversion here.

    Attributes
    ----------
    location : tuple[float, float, float]
        World ``(x, y, z)``, cm.
    rotation_pyr_deg : tuple[float, float, float]
        World ``(pitch, yaw, roll)``, degrees.
    """

    location: tuple[float, float, float]          # world (x, y, z) cm
    rotation_pyr_deg: tuple[float, float, float]  # world (pitch, yaw, roll) deg


@dataclass(frozen=True)
class MovementState:
    """An IRSControllableActor's progress toward its current target (``get_movement_state``).

    ``target_seq`` is the target's IDENTITY: compare it with the value ``set_actor_target``
    returned, never compare poses. ``target`` is None while ``has_target`` is false — before the
    first target, and after the actor cancelled one (``target_seq`` then still names it).

    Attributes
    ----------
    has_target : bool
        Whether the actor holds a target.
    reached : bool
        The target numbered ``target_seq`` was reached.
    target_seq : int
        The latest target; 0 = none yet (names a cancelled one too).
    current : Pose
        Where the actor is.
    target : Optional[Pose]
        The target; None while ``has_target`` is false.
    velocity_cm_s : tuple[float, float, float]
        World frame, cm/s; zero once reached.
    """

    has_target: bool
    reached: bool                                # the target numbered target_seq was reached
    target_seq: int                              # latest target; 0 = none yet (names a cancelled one too)
    current: Pose
    target: Optional[Pose]
    velocity_cm_s: tuple[float, float, float]    # world frame; zero once reached


@dataclass(frozen=True)
class ContextEntry:
    """One held context key's value and owner (RS ADR-0047), as ``set_context`` / ``get_context`` return it.

    Attributes
    ----------
    value : str
        The value a ``TrackedActors`` frame built now writes. ``""`` only for a key an ``ARsContextKey``
        actor (the render route) holds with no value to write now: no frame writes it.
    owner : str
        ``"store"`` for a key ``set_context`` or a Blueprint set; else the ``actor_id`` of the
        ``ARsContextKey`` actor that holds it.
    """

    value: str
    owner: str


def _context_entries(reply: dict) -> dict[str, ContextEntry]:
    """Read the ``entries`` of a ``set_context`` / ``get_context`` reply as key -> entry, in the reply's order.

    Parameters
    ----------
    reply : dict
        The method's ``result``.

    Returns
    -------
    dict[str, ContextEntry]
        Every held key, sorted by key as the server sorts them (case-sensitive ordinal).
    """
    return {str(e["key"]): ContextEntry(value=str(e["value"]), owner=str(e["owner"])) for e in reply["entries"]}


class RsExportsSkippedError(RsError):
    """Raised by ``stop_recording`` when the stopped session lost files (RS ADR-0041).

    The recording IS stopped. ``exports_skipped`` files were captured — each sensor's
    ``frames_exported`` counts their frames — and are NOT on disk: the server's export queue was
    full and stayed full for as long as the game thread waits for it. The raw reply is on
    ``.result`` (``frames_captured``, ``output_path``, ``exports_skipped``, ``export_waits``, ...).

    Deliberately NOT an ``RsApiError`` (it is an :class:`RsError`): the call succeeded and the
    server said no such thing as "error"; an ``except RsApiError`` degradation handler must not
    swallow a session with holes in it. Pass ``allow_skipped_exports=True`` to ``stop_recording`` / ``recording`` to get the
    reply instead (the skips are then logged as a warning).

    Parameters
    ----------
    message : str
        What was lost, and what to do.
    result : dict
        The ``stop_recording`` reply, kept on ``.result``.
    """

    def __init__(self, message: str, result: dict) -> None:
        super().__init__(message)
        self.result = result


class RsTargetLostError(RsError):
    """``wait_until_reached``'s target can no longer be reached.

    Waiting on until the timeout would only hide why.

    ``reason`` is ``"superseded"`` (a NEWER target replaced it: another client is commanding the
    actor) or ``"cancelled"`` (the implementation dropped it: the thermal host project's mover
    cancels an in-flight target when the actor is teleported, e.g. by ``set_pose``; a
    reached target stays reached). ``state`` is the state
    that showed it. All three are kept as attributes, as passed.

    Parameters
    ----------
    target_seq : int
        The target that was waited for.
    state : MovementState
        The state that showed it lost.
    reason : str
        ``"superseded"`` or ``"cancelled"``.
    """

    def __init__(self, target_seq: int, state: "MovementState", reason: str) -> None:
        detail = (f"superseded by target {state.target_seq}" if reason == "superseded"
                  else "cancelled by the actor (teleported?)")
        super().__init__(f"target {target_seq} was {detail} before it was reached")
        self.target_seq = target_seq
        self.state = state
        self.reason = reason


@dataclass(frozen=True)
class PayloadRef:
    """Where one sensor's contribution to one frame lives.

    Resolves to files today; may carry bytes later. The payload is kept behind a
    reference precisely so a non-file delivery mode (in-memory
    frames, straight-to-ROS) is not a breaking change across every call site.

    NOTE: paths elsewhere in this package are ``str`` with ``_wire`` twins
    because they cross the WSL/Windows boundary. Here the design deliberately
    chose ``pathlib.Path`` for the local side — so the properties hand back
    Paths and the ``_wire`` strings are kept for provenance. Never translate a
    ``_wire`` string and send it back on the wire.

    Attributes
    ----------
    export_path_wire : str
        The server's Windows path for the sensor's export dir.
    metadata_path_wire : str
        The server's Windows path for this frame's metadata json.
    frame_number : int
        The frame.
    """

    export_path_wire: str        # server's Windows path for the sensor's export dir
    metadata_path_wire: str      # server's Windows path for this frame's metadata json
    frame_number: int

    @property
    def export_path(self) -> pathlib.Path:
        """The sensor's export directory, locally usable (WSL-translated)."""
        return pathlib.Path(wslpath_from_windows(self.export_path_wire))

    @property
    def path(self) -> pathlib.Path:
        """The frame's metadata json, locally usable (WSL-translated)."""
        return pathlib.Path(wslpath_from_windows(self.metadata_path_wire))

    def data(self) -> bytes:
        """Read the metadata json's bytes.

        Returns
        -------
        bytes
            The file's bytes.
        """
        return self.path.read_bytes()

    def files(self) -> list[pathlib.Path]:
        """List the frame's channel files, from the metadata's ``output_files`` list.

        Reads the metadata rather than globbing the export directory: the whole
        point of the capability is that Python knows exactly which files this
        capture produced, and a glob would happily pick up a neighbouring frame.

        Returns
        -------
        list[pathlib.Path]
            Each listed file under :attr:`export_path`; empty when the metadata lists none.
        """
        meta = json.loads(self.data().decode("utf-8"))
        export_dir = self.export_path
        return [export_dir / rel for rel in meta.get("output_files", [])]


@dataclass(frozen=True)
class CaptureRecord:
    """One sensor's contribution to one capture.

    Attributes
    ----------
    sensor_id : str
        The sensor.
    type_name : str
        Its class name, as the reply said (``""`` when it did not).
    frame_number : int
        Identity — pairs with every other channel of this frame.
    pose : Pose | None
        The host actor's world pose when the shutter fired; None when the reply lacked it.
    payload : PayloadRef
        Where the frame lives.
    capture_cost_ms : float | None
        Server-side PerformCapture wall-ms; None: the server predates cost reporting. The
        game-thread span of this sensor's ``PerformCapture``, timed by the server (a client
        stopwatch would time the RPC and the WSL seam, not the capture). In Manual mode the
        capture is synchronous, so it includes the GPU readback drain and the export enqueue; in
        EveryFrame and FixedTimestep modes a frame's readback and export land after
        ``PerformCapture`` returns, so the number under-reports there.
    on_disk : bool
        The server LOOKED, after the export flush, and this frame's metadata json was there.
        Always True from ``capture()`` unless it was called with ``require_on_disk=False``.
    """

    sensor_id: str
    type_name: str
    frame_number: int            # identity — pairs with every other channel of this frame
    pose: Pose | None            # the host actor's world pose when the shutter fired
    payload: PayloadRef
    capture_cost_ms: float | None = None   # server-side PerformCapture wall-ms
                                           # (None: server predates cost reporting)
    on_disk: bool = False        # the server LOOKED, after the export flush, and this frame's
                                 # metadata json was there. Always True from capture() unless it
                                 # was called with require_on_disk=False.

    @property
    def path(self) -> pathlib.Path:
        """Shorthand for ``record.payload.path`` — this frame's metadata json."""
        return self.payload.path


@dataclass(frozen=True)
class CaptureResult:
    """One global capture: the same frame number across every World-mode sensor.

    Attributes
    ----------
    frame_number : int
        The global capture's frame identity.
    session_id : str
        The session it was captured in.
    records : dict[str, CaptureRecord]
        Each sensor's record, keyed by sensor_id.
    solve_ms : float | None
        Thermal ODE+solve wall-ms since the previous capture.
    flush_ms : float | None
        The export-flush wait; None from a server that predates cost reporting.

    Notes
    -----
    ``solve_ms`` is the thermal wall time (tick ODE steps, ``SolveSteadyState`` and the diurnal
    spin-up) accumulated since the previous global capture, read and reset by this one. The
    recorder also writes ``<session>/FrameCosts/NNNNNN.json`` on every in-session global capture,
    in every recording mode, so recordings no RPC observed keep their costs: ``{frame, solve_ms,
    total_ms, sensors: [{name, type, cost_ms}]}``, plus ``landscape_grass_ms`` (the synchronous
    landscape-grass build, also counted in ``total_ms``) only on a capture whose world owns its
    landscape grass. It has no ``flush_ms``: the flush happens after
    that file is written, so the flush time exists only in this reply.
    """

    frame_number: int                   # the global capture's frame identity
    session_id: str
    records: dict[str, CaptureRecord]   # keyed by sensor_id
    solve_ms: float | None = None       # thermal ODE+solve wall-ms since previous capture
    flush_ms: float | None = None       # export-flush wait (None: pre-cost-reporting server)


def _shortest_arc_delta_deg(a: float, b: float) -> float:
    """Signed a->b angular difference wrapped into [-180, 180).

    Degrees are cyclic, so plain subtraction lies at the wrap: 179.95 and
    -179.95 are 0.1 deg apart, not 359.9. Used both for interpolation (so a
    yaw sweep takes the short way round) and for tolerance checks (so a pose
    that landed on the far side of the wrap is not reported as a 360 deg miss).
    """
    return (b - a + 180.0) % 360.0 - 180.0


def lerp_poses(keys: Sequence[Pose], n: int) -> list[Pose]:
    """Resample a polyline of key poses into ``n`` poses spaced evenly by DISTANCE.

    Both endpoints are included. Spacing is by cumulative *location* distance
    along the polyline, not by key index — three keys at x=0, 100, 400 with
    ``n=5`` give x = 0, 100, 200, 300, 400, so a long leg gets proportionally
    more samples than a short one. That is what makes a survey's sample density
    a property of the route rather than of how the route happened to be typed.

    Rotation components interpolate linearly per segment along the shortest arc,
    so yaw 170 -> -170 passes through 180 rather than sweeping back through 0.

    Degenerate inputs, all defined rather than guarded against at call sites:
    ``n == 1`` returns the first key; a single key returns it ``n`` times; a
    polyline whose total length is zero (every key at the same location, e.g. a
    pure rotation sweep) distributes by segment index instead, so the rotations
    still interpolate.

    Pure and engine-free: this is trajectory arithmetic, not an RPC.

    Parameters
    ----------
    keys : Sequence[Pose]
        The polyline's key poses, in order.
    n : int
        The number of poses wanted.

    Returns
    -------
    list[Pose]
        ``n`` poses.

    Raises
    ------
    ValueError
        ``n < 1``, or ``keys`` is empty.
    """
    if n < 1:
        raise ValueError(f"lerp_poses: n must be >= 1, got {n}")
    keys = list(keys)
    if not keys:
        raise ValueError("lerp_poses: keys must not be empty")
    if len(keys) == 1:
        return [keys[0]] * n
    if n == 1:
        return [keys[0]]

    seg_len = [
        sum((b - a) ** 2 for a, b in zip(keys[i].location, keys[i + 1].location)) ** 0.5
        for i in range(len(keys) - 1)
    ]
    if sum(seg_len) <= 0.0:
        # Zero-length polyline: fall back to one unit per segment so the walk
        # below never divides by zero and rotation still spreads across keys.
        seg_len = [1.0] * len(seg_len)

    cum = [0.0]
    for d in seg_len:
        cum.append(cum[-1] + d)
    total = cum[-1]

    out: list[Pose] = []
    seg = 0
    for i in range(n):
        target = total * i / (n - 1)
        while seg < len(seg_len) - 1 and target > cum[seg + 1]:
            seg += 1
        t = (target - cum[seg]) / seg_len[seg] if seg_len[seg] > 0.0 else 0.0
        t = min(max(t, 0.0), 1.0)
        a, b = keys[seg], keys[seg + 1]
        loc = cast("tuple[float, float, float]", tuple(la + (lb - la) * t for la, lb in zip(a.location, b.location)))
        rot = cast("tuple[float, float, float]", tuple(ra + _shortest_arc_delta_deg(ra, rb) * t
                   for ra, rb in zip(a.rotation_pyr_deg, b.rotation_pyr_deg)))
        out.append(Pose(location=loc, rotation_pyr_deg=rot))
    return out

class RsClient:
    """Sync JSON-RPC over HTTP client targeting RS's USensorApiSubsystem.

    The constructor checks nothing and sends nothing; :meth:`connect` also checks the server's
    schema version.

    Parameters
    ----------
    address : str
        ``host:port`` or a full ``http://`` / ``https://`` URL. Default ``"localhost:8991"``.
    timeout_s : float
        Per-call timeout, seconds, of a method the schema gives no worst case; one that has one
        waits the longer of its own and this (:func:`method_timeout_s`). Default 30.0.
    token : Optional[str]
        The server's ApiToken, sent as a bearer token; None (the default) reads
        ``$RS_API_TOKEN``, and an empty token sends no header.
    """

    def __init__(self, address: str = "localhost:8991", timeout_s: float = 30.0, token: Optional[str] = None) -> None:
        # Accept "host:port" or full URLs; default to plain http://.
        if address.startswith(("http://", "https://")):
            self._url = address.rstrip("/") + "/rpc"
        else:
            self._url = f"http://{address}/rpc"
        self._timeout_s = timeout_s
        # Bearer token for servers with ApiToken set. Explicit arg wins;
        # falls back to $RS_API_TOKEN; None/empty sends no header.
        self._token = token if token is not None else os.environ.get("RS_API_TOKEN") or None
        self._next_id = 1
        # No proxy, whatever the environment says (testbed 2.3; 1.5 review F18): the RPC target is never meant to be
        # proxied, and urllib's default opener sent every call -- the bearer token with it -- to $http_proxy unless
        # the host was in $no_proxy, which matches no CIDR range. Test: tests/test_client_transport.py
        # test_a_proxy_in_the_environment_is_never_used.
        self._opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        self._thermal = None

    @property
    def thermal(self):
        """Thermal/weather domain operations (rs.thermal.set_environment(...), etc.).

        Lazily constructed; the import is deferred so core.py carries no thermal
        dependency at module load (keeps the generic client domain-free).
        """
        if self._thermal is None:
            from .thermal import ThermalOps
            self._thermal = ThermalOps(self)
        return self._thermal

    # ------------------------------------------------------------------------
    # Connection lifecycle
    # ------------------------------------------------------------------------

    @classmethod
    def connect(cls, address: str = "localhost:8991", timeout_s: float = 30.0, token: Optional[str] = None) -> "RsClient":
        """Construct an RsClient for a running server and check that it serves this client's schema.

        The HTTP server is connectionless (each call opens a new connection), so this is the
        constructor plus one ``describe`` call: the server's ``schema_version`` must equal the
        ``version`` of the schema copy rs_client ships (RS ADR-0044). The ``describe`` call's
        own errors propagate: :class:`RsTransportError` when the server cannot be reached,
        :class:`RsApiError` when it refuses the call (a wrong token: -32600 ``unauthorized``).

        The schema file owns the contract, not this code or the server's: two RS commits with
        the same schema ``version`` connect, since the version moves with the schema, not with
        every commit. One version, equal or refused: no range, no "minor version" rule
        (pre-release). Constructing ``RsClient(...)`` does no check and stays offline (test fakes,
        a script probing a server that is not up yet); this is the checked path. Nothing here
        validates params or replies against the copy: the server does both.

        Parameters
        ----------
        address : str
            ``host:port`` or a full ``http://`` URL. Default ``"localhost:8991"``.
        timeout_s : float
            Per-call timeout, seconds, of a method the schema gives no worst case; one that has one
            waits the longer of its own and this (:func:`method_timeout_s`). Default 30.0.
        token : Optional[str]
            The server's ApiToken; None (the default) reads ``$RS_API_TOKEN``.

        Returns
        -------
        RsClient
            A client for that server.

        Raises
        ------
        RsSchemaMismatch
            The server's ``schema_version`` is not the shipped copy's ``version`` (or it sent none).
        """
        client = cls(address=address, timeout_s=timeout_s, token=token)
        server_version = client.describe().get("schema_version")
        if server_version != _shipped_schema_version():
            raise RsSchemaMismatch(server_version if isinstance(server_version, str) else None, _shipped_schema_version())
        return client

    def close(self) -> None:
        """No-op for HTTP, kept for symmetry / future-proofing."""
        # Nothing to close; HTTP requests are independent.
        pass

    def __enter__(self) -> "RsClient":
        """Enter a ``with`` block.

        Returns
        -------
        RsClient
            This client.
        """
        return self

    def __exit__(self, exc_type: Optional[type[BaseException]], exc: Optional[BaseException], tb: Any) -> None:
        """Leave a ``with`` block: :meth:`close`; an exception from the block propagates.

        Parameters
        ----------
        exc_type : Optional[type[BaseException]]
            The block's exception type, or None.
        exc : Optional[BaseException]
            The block's exception, or None.
        tb : Any
            Its traceback, or None.
        """
        self.close()

    # ------------------------------------------------------------------------
    # Low-level dispatch
    # ------------------------------------------------------------------------

    def _call(self, method: str, params: Optional[dict] = None) -> dict:
        """Send one JSON-RPC request and return the unwrapped 'result' object.

        Raises RsApiError if the server returned an error envelope, RsTransportError if no
        answer came back, or the body was not JSON, not a JSON object, carried a malformed
        ``error``, or had no ``result`` object (missing, null, or not an object).
        """
        request_id = self._next_id
        self._next_id += 1

        envelope: dict[str, Any] = {"jsonrpc": "2.0", "id": request_id, "method": method}
        if params is not None:
            envelope["params"] = params

        body = json.dumps(envelope).encode("utf-8")
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        if self._token:
            headers["Authorization"] = f"Bearer {self._token}"
        req = urllib.request.Request(self._url, data=body, headers=headers, method="POST")

        try:
            # Per method: a call the schema gives a worst case waits the longer of it times the margin and
            # timeout_s (RS ADR-0044 decision 10).
            with self._opener.open(req, timeout=method_timeout_s(method, self._timeout_s)) as resp:
                raw = resp.read()
        except urllib.error.HTTPError as e:
            # FIRST: an HTTPError is also a URLError (an OSError). The server's own HTTP refusals --
            # 401 unauthorized, 403 browser_origin, 415 content_type -- carry a full JSON-RPC error
            # envelope, its data included: that is the server's answer, an RsApiError. A status with
            # any other body (a proxy's page) is not, and stays a transport error.
            try:
                body = e.read()
            except (OSError, http.client.HTTPException):
                body = b""
            err = _error_of(body)
            if err is not None:
                raise err from e
            raise RsTransportError(f"transport error: {e!r}") from e
        except (OSError, http.client.HTTPException) as e:
            # URLError is an OSError subclass; socket.timeout /
            # ConnectionResetError are OSErrors; IncompleteRead (a mid-read
            # abort) is an HTTPException. All are the same failure class:
            # the transport, not the server's answer.
            raise RsTransportError(f"transport error: {e!r}") from e

        try:
            response = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as e:
            raise RsTransportError(f"server returned non-JSON: {e}") from e

        # A body that is JSON but not a JSON-RPC envelope (a top-level list or string, an `error` that is
        # not an object with an integer code) is not the server's answer: a transport error, as a body
        # that is not JSON is. It used to escape as an AttributeError, which no `except RsError` catches.
        if not isinstance(response, dict):
            raise RsTransportError(f"server returned JSON that is not a JSON-RPC envelope: {raw[:200]!r}")
        if "error" in response:
            err = _error_of(raw)
            if err is None:
                raise RsTransportError(f"server returned a malformed JSON-RPC error: {raw[:200]!r}")
            raise err

        # Every success the server sends carries an OBJECT result (USensorApiSubsystem::RespondJsonRpcResult), so
        # an envelope without one ({}, a null or a list result) is not its answer. It used to come back as {} or
        # None, a reply that looked like data.
        result = response.get("result")
        if not isinstance(result, dict):
            raise RsTransportError(f"server returned a JSON-RPC envelope with no result object: {raw[:200]!r}")
        return result

    # ------------------------------------------------------------------------
    # Schema methods
    # ------------------------------------------------------------------------

    @staticmethod
    def _build_actor_filter_params(
        name: Optional[str],
        name_pattern: Optional[str],
        class_name_contains: Optional[str],
        tag: Optional[str],
        label: Optional[str],
        label_contains: Optional[str],
        rs_name: Optional[str] = None,
    ) -> dict:
        """Build the AND-combined actor filter param dict ``find_actors`` (and so ``find_actor``) sends.

        Filters left None are omitted from the request body.
        """
        params: dict[str, Any] = {}
        if name is not None:                params["name"] = name
        if name_pattern is not None:        params["name_pattern"] = name_pattern
        if class_name_contains is not None: params["class_name_contains"] = class_name_contains
        if tag is not None:                 params["tag"] = tag
        if rs_name is not None:             params["rs_name"] = rs_name
        if label is not None:               params["label"] = label
        if label_contains is not None:      params["label_contains"] = label_contains
        return params

    @staticmethod
    def _actor_handle_from_dict(d: dict) -> ActorHandle:
        loc = d.get("location")
        rot = d.get("rotation_pyr")
        return ActorHandle(
            actor_id=d["actor_id"],
            name=d["name"],
            class_name=d["class_name"],
            addressable_name=d.get("addressable_name"),
            label=d.get("label"),
            location=tuple(loc) if loc else None,
            rotation_pyr=tuple(rot) if rot else None,
            tags=tuple(d.get("tags") or ()),
        )

    def find_actors(
        self,
        *,
        name: Optional[str] = None,
        name_pattern: Optional[str] = None,
        class_name_contains: Optional[str] = None,
        tag: Optional[str] = None,
        rs_name: Optional[str] = None,
        label: Optional[str] = None,
        label_contains: Optional[str] = None,
    ) -> list[ActorHandle]:
        """Enumerate every actor matching all supplied filters (AND-combined).

        ``name`` matches the actor's internal ``GetName()``. ``label`` matches
        the editor's ``GetActorLabel()`` (display name in the World Outliner) —
        use this when you're picking actors by what you see in the editor,
        since labels and internal names can drift after rename/duplicate.

        ``rs_name`` is the IDENTITY filter (ADR-0024): it matches the *value* of
        the actor's RS_Name tag, trimmed and case-insensitively, read with either
        separator. Prefer it over ``tag="RS_Name:<x>"``, which is an exact
        whole-tag match and therefore blind to a `RS_Name=<x>` written with the
        other separator.

        Calling with no filters returns ALL actors in the world. Returns an
        empty list when nothing matches (does NOT raise; use ``find_actor``
        if you want fail-fast-on-empty semantics).

        Every filter defaults to None, which leaves it out of the request.

        Parameters
        ----------
        name : Optional[str]
            The actor's internal ``GetName()``.
        name_pattern : Optional[str]
            A pattern over the internal name, sent as the server's ``name_pattern``.
        class_name_contains : Optional[str]
            A substring of the actor's class name.
        tag : Optional[str]
            An exact whole tag.
        rs_name : Optional[str]
            The value of the actor's RS_Name tag (above).
        label : Optional[str]
            The editor's ``GetActorLabel()``.
        label_contains : Optional[str]
            A substring of the editor label.

        Returns
        -------
        list[ActorHandle]
            Every match, in the server's order.
        """
        params = self._build_actor_filter_params(
            name, name_pattern, class_name_contains, tag, label, label_contains,
            rs_name=rs_name)
        result = self._call("find_actors", params)
        return [self._actor_handle_from_dict(a) for a in result.get("actors", [])]

    def find_actor(
        self,
        *,
        name: Optional[str] = None,
        name_pattern: Optional[str] = None,
        class_name_contains: Optional[str] = None,
        tag: Optional[str] = None,
        rs_name: Optional[str] = None,
        label: Optional[str] = None,
        label_contains: Optional[str] = None,
    ) -> ActorHandle:
        """Find a single actor; returns the FIRST match in actor-iterator order.

        Convenience wrapper around ``find_actors``. At least one filter is
        required (use ``find_actors()`` if you actually want any actor).

        Parameters
        ----------
        name : Optional[str]
            The actor's internal ``GetName()``.
        name_pattern : Optional[str]
            A pattern over the internal name, sent as the server's ``name_pattern``.
        class_name_contains : Optional[str]
            A substring of the actor's class name.
        tag : Optional[str]
            An exact whole tag.
        rs_name : Optional[str]
            The value of the actor's RS_Name tag (see ``find_actors``).
        label : Optional[str]
            The editor's ``GetActorLabel()``.
        label_contains : Optional[str]
            A substring of the editor label.

        Returns
        -------
        ActorHandle
            The first match.

        Raises
        ------
        ValueError
            No filter was given; nothing is sent.
        RsApiError
            ``RsApiError(-32001, ...)``, raised by the client, when zero actors match.
        """
        if all(v is None for v in (name, name_pattern, class_name_contains, tag,
                                   rs_name, label, label_contains)):
            raise ValueError(
                "find_actor: at least one filter required "
                "(name | name_pattern | class_name_contains | tag | rs_name | label | "
                "label_contains). Use find_actors() to enumerate all actors."
            )
        matches = self.find_actors(
            name=name,
            name_pattern=name_pattern,
            class_name_contains=class_name_contains,
            tag=tag,
            rs_name=rs_name,
            label=label,
            label_contains=label_contains,
        )
        if not matches:
            raise RsApiError(-32001, "No matching actor")
        return matches[0]

    def set_actor_tags(
        self,
        actor: ActorHandle | str,
        tags: list[str],
        *,
        mode: str = "set",
    ) -> list[str]:
        """Mutate AActor::Tags on the actor; returns the final tag list.

        ``mode`` is one of:
          "set"     (default) — for each input tag, strip every existing tag
                                sharing its KEY (everything before the first
                                '=' or ':'; the whole tag when it carries
                                neither), then add the input tag. Keys match
                                case-insensitively and ACROSS separators, so
                                `RS_Thermal=50` after `RS_Thermal=45` produces
                                only `RS_Thermal=50`, and `RS_Name=Y` REPLACES
                                an existing `RS_Name:X` instead of leaving both.
                                Passing the BARE key (``["RS_Name"]``) strips
                                the keyed tags — how you clear a key without
                                knowing its current value. Unrelated tags
                                (RS_Seg=, host tags) are left alone.
                                Since RS_Name is no longer immune, capture the
                                returned list first if you mean to restore it.
          "merge"             — AddUnique: append each tag if not already
                                present (exact-string match). Use when you
                                genuinely want additive behavior.
          "replace"           — overwrite the tag list with exactly ``tags``,
                                wiping all unrelated tags. Nuclear option.
          "remove"            — remove each tag in ``tags`` if present.

        Tag-aware sensors (thermal, segmentation) reconcile their per-actor
        state synchronously after this call returns (M3.9 lifecycle), so
        late-tagged actors take effect on the next captured frame.

        Refused (``RsApiError`` -32602, the tags unchanged), in any mode: a
        change of the actor's export name (its RS_Name, else its internal
        name) while a RUNNING World or Controller recording session has
        written it — the name is locked until that session stops. The
        message names the held name, the writer and who holds it. The name
        the call leaves is compared with the HELD name, so after a direct
        tag edit away from it a call that leaves RS_Name alone is refused
        too; restoring the held name is allowed. A Manual sensor's host is
        not locked.

        Also refused (``RsApiError`` -32602, reason ``param_invalid``, field
        ``tags``; nothing changed), in every mode but ``"remove"``: an
        ``RS_Name`` value that is not a safe folder name (a space, a path
        separator, ``: * ? " < > |``, a control character, a trailing dot, or
        a Windows device name such as ``CON``), since it names the actor's
        export folder.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        tags : list[str]
            The tags the mode applies.
        mode : str
            ``"set"`` (the default), ``"merge"``, ``"replace"`` or ``"remove"`` (above).

        Returns
        -------
        list[str]
            The actor's tag list after the call.

        Raises
        ------
        ValueError
            ``mode`` is not one of the four; nothing is sent.
        """
        if mode not in ("set", "merge", "replace", "remove"):
            raise ValueError(
                f"mode must be 'set'|'merge'|'replace'|'remove', got: {mode!r}")
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        params: dict[str, Any] = {
            "actor_id": actor_id,
            "tags": list(tags),
            "mode": mode,
        }
        result = self._call("set_actor_tags", params)
        return list(result.get("tags", []))

    def set_actor_transform(
        self,
        actor: ActorHandle | str,
        *,
        location: Optional[tuple[float, float, float]] = None,
        rotation_pyr_deg: Optional[tuple[float, float, float]] = None,
    ) -> dict:
        """Teleport an actor to a new world location and/or rotation.

        General-purpose (not sensor-scoped): the immediate use is relocating a
        sensor's host actor step-and-shoot through a waypoint list (S09 slice-4
        Cam_Mobile), but the same primitive serves moving sources/occluders and
        the drone-survey path.

        Partial update: pass only ``location`` to keep the current rotation, or
        only ``rotation_pyr_deg`` to keep the current location. At least one is
        required. Returns the server's post-move pose dict
        (``location``, ``rotation_pyr``, ``moved``).

        Uses TeleportPhysics server-side — a physics-enabled actor snaps cleanly
        with no swept collision or inherited velocity. A transform change is NOT
        a tag mutation, so tag-aware sensors are not re-notified; relocating a
        thermal *source* actor may need a follow-up ``rescan_world()``.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        location : Optional[tuple[float, float, float]]
            World ``(x, y, z)``, cm; None (the default) keeps the current location.
        rotation_pyr_deg : Optional[tuple[float, float, float]]
            World ``(pitch, yaw, roll)``, degrees; None (the default) keeps the current rotation.

        Returns
        -------
        dict
            The server's post-move pose dict (``location``, ``rotation_pyr``, ``moved``).

        Raises
        ------
        ValueError
            Neither ``location`` nor ``rotation_pyr_deg`` was given; nothing is sent.
        """
        if location is None and rotation_pyr_deg is None:
            raise ValueError("provide at least one of location / rotation_pyr_deg")
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        params: dict[str, Any] = {"actor_id": actor_id}
        if location is not None:          params["location"] = list(location)
        if rotation_pyr_deg is not None:  params["rotation_pyr"] = list(rotation_pyr_deg)
        return self._call("set_actor_transform", params)

    def set_pose(self, actor: ActorHandle | str, pose: Pose) -> Pose:
        """Teleport an actor to ``pose`` and return the pose it ACTUALLY reached.

        A typed wrapper over ``set_actor_transform``, and not a convenience: the
        raw call returns ``{"location", "rotation_pyr", "moved"}`` and is a
        *success* even when ``moved`` is false. Nothing about the return type
        makes a caller look. Measured cost of not looking: a 30 s waypoint
        flight was flown against a Static-mobility host, every ``set_actor_transform``
        returned success, the camera never moved, and the whole run was N
        identical frames of the same view — the failure surfaced only when a
        human looked at the images.

        So this method turns both ways of not arriving into an exception:
        ``moved=False`` here, and (in ``capture_along``) landing outside
        tolerance. The return value is the server's post-move pose, NOT the
        requested one — a physics-enabled actor can settle a little off, and the
        pose recorded alongside a frame must be where the sensor really was.

        ``set_actor_transform`` itself is left untouched: it stays the general
        primitive, including its partial-update (location-only / rotation-only)
        form, which a ``Pose`` cannot express.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        pose : Pose
            Where to send it.

        Returns
        -------
        Pose
            The pose the server reports after the move.

        Raises
        ------
        RsCaptureError
            The reply omitted ``location`` or ``rotation_pyr``, so the pose cannot be verified
            (the reply on ``.result``).
        RsPoseError
            The reply's ``moved`` is false or absent: the server did not move the actor.
        """
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        result = self._call("set_actor_transform", {
            "actor_id": actor_id,
            "location": list(pose.location),
            "rotation_pyr": list(pose.rotation_pyr_deg),
        })
        # Absence must raise, never default to the requested pose: a reply with
        # no location/rotation would otherwise make `actual == requested` and
        # every tolerance check downstream pass vacuously — the exact blind spot
        # this method exists to close.
        if "location" not in result or "rotation_pyr" not in result:
            raise RsCaptureError(
                "set_actor_transform reply omitted location/rotation_pyr; cannot "
                f"verify the actor's pose (got keys: {sorted(result)})", result)
        actual = Pose(
            location=tuple(result["location"]),
            rotation_pyr_deg=tuple(result["rotation_pyr"]),
        )
        if not result.get("moved", False):
            raise RsPoseError(requested=pose, actual=actual, moved=False)
        return actual

    def set_actor_target(
        self,
        actor: ActorHandle | str,
        pose: Pose,
        *,
        speed_cm_s: float,
        tolerance_cm: float = 5.0,
    ) -> int:
        """Command an actor toward ``pose`` at ``speed_cm_s``; returns the target's sequence number.

        Interpolated motion, not a teleport: the actor must implement ``IRSControllableActor``
        (otherwise ``RsApiError(-32009)``; ``set_pose`` teleports any actor). RS only forwards the
        target — how the actor gets there is the implementation's (the thermal host project's mover pawn: a
        straight line at the commanded speed, arrival snapped to the exact pose). The call returns
        at once; a new target supersedes the previous one. Wait for arrival with
        ``wait_until_reached(actor, seq)``.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        pose : Pose
            The target.
        speed_cm_s : float
            The commanded speed, cm/s.
        tolerance_cm : float
            The arrival tolerance the actor is sent, cm. Default 5.0.

        Returns
        -------
        int
            The target's sequence number (``target_seq``): its identity.
        """
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        result = self._call("set_actor_target", {
            "actor_id": actor_id,
            "location": list(pose.location),
            "rotation_pyr": list(pose.rotation_pyr_deg),
            "speed": float(speed_cm_s),
            "tolerance": float(tolerance_cm),
        })
        return int(result["target_seq"])

    def get_movement_state(self, actor: ActorHandle | str) -> MovementState:
        """Read the actor's progress toward its current target (see ``set_actor_target``).

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.

        Returns
        -------
        MovementState
            The state the server reported.
        """
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        r = self._call("get_movement_state", {"actor_id": actor_id})
        target = None
        if r["has_target"]:
            target = Pose(location=tuple(r["target_location"]),
                          rotation_pyr_deg=tuple(r["target_rotation_pyr"]))
        return MovementState(
            has_target=bool(r["has_target"]),
            reached=bool(r["reached"]),
            target_seq=int(r["target_seq"]),
            current=Pose(location=tuple(r["location"]), rotation_pyr_deg=tuple(r["rotation_pyr"])),
            target=target,
            velocity_cm_s=tuple(r["velocity"]),
        )

    def wait_until_reached(
        self,
        actor: ActorHandle | str,
        target_seq: int,
        timeout_s: float,
        *,
        poll_s: float = 0.05,
    ) -> MovementState:
        """Poll ``get_movement_state`` until target ``target_seq`` is reached; return that state.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        target_seq : int
            The target to wait for, as ``set_actor_target`` returned it.
        timeout_s : float
            How long to wait, wall-clock seconds.
        poll_s : float
            The pause between polls, seconds. Default 0.05.

        Returns
        -------
        MovementState
            The first state that shows the target reached.

        Raises
        ------
        TimeoutError
            ``timeout_s`` (wall clock) passed first — the motion runs in WORLD time, so a paused
            world never arrives.
        RsTargetLostError
            As soon as the target can never be reached: a newer target replaced it, or the actor
            cancelled it.
        """
        deadline = time.monotonic() + timeout_s
        while True:
            state = self.get_movement_state(actor)
            if state.target_seq == target_seq and state.reached:
                return state
            if state.target_seq > target_seq:
                raise RsTargetLostError(target_seq, state, "superseded")
            if state.target_seq == target_seq and not state.has_target:
                raise RsTargetLostError(target_seq, state, "cancelled")
            if time.monotonic() >= deadline:
                raise TimeoutError(
                    f"target {target_seq} not reached within {timeout_s} s "
                    f"(target_seq={state.target_seq}, reached={state.reached}, at {state.current.location})")
            time.sleep(poll_s)

    def attach_sensor(
        self,
        actor: ActorHandle | str,
        type_name: str,
        *,
        name: Optional[str] = None,
        socket: Optional[str] = None,
        relative_location: Optional[tuple[float, float, float]] = None,
        relative_rotation_pyr_deg: Optional[tuple[float, float, float]] = None,
        config: Optional[dict] = None,
        control_mode: Optional[str] = None,
        ensure_controller: Optional[bool] = None,
    ) -> SensorHandle:
        """Instantiate and attach an RS sensor to the given actor.

        ``type_name`` is the RS sensor C++ class name without the 'U' prefix
        (e.g. "ThermalSensor", "SceneCaptureSensor"). ``name`` is the component name, which is
        also the sensor's export folder under its host; omitted, it is ``type_name``. The server
        refuses a name already used on the actor (a second unnamed sensor of one type included)
        and a name that is not a safe folder name. ``config`` keys may use
        nested struct paths like ``"Config.NETD_C"`` or ``"Config.MaxDisplayTemp_C"``.
        A list value REPLACES a whole array property — ``"Outputs": [{"bEnabled": True,
        "Subfolder": "events", "OutputType": "EventsBinary"}, ...]`` (struct elements as dicts
        keyed by member name), ``"CommonSettings.Sinks": ["files"]`` — all or nothing: one
        element that cannot be applied (a member of the wrong JSON type included) and the path
        does not apply. Arrays are set HERE, before the sensor
        initializes: ``configure_sensor`` refuses an array path on an initialized sensor. There
        are no indexed paths (``"Outputs[1].bEnabled"``): send the whole list.
        (Thermal *environment* — air temp / solar / sky — is the world's, not the
        sensor's: set it via the UThermalWorldSubsystem / a UThermalClimateProfile /
        an AWeatherEnvironmentVolume.)

        STRICT (testbed 2.1d A2): one ``config`` path that does not apply — a typo, an unsupported
        type, an enum name or asset path that does not resolve, an array the rules refuse — refuses
        the whole call with ``RsApiError(-32004)`` (``data["reason"] == "config_path_invalid"``,
        ``data["fields"]`` every such path as ``"config.<key>"``) and nothing is attached. A sensor
        this returns has every path applied.

        PRESETS (testbed 2.1d T5): a field the call's ``"SensorPreset"`` owns (a DVS's resolution,
        FOV and thresholds, a LiDAR's ``ScanConfig``; the schema's config_object PRESETS lists them)
        refuses the call with ``RsApiError(-32012)`` (``data["reason"] == "preset_owned"``,
        ``data["fields"]`` every such key, ``data["preset"]`` the preset's path) and nothing is
        attached: the preset would overwrite it at init.

        Every keyword defaults to None, which leaves it out of the request (the server's default).

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        type_name : str
            The sensor class, without the ``U`` (above).
        name : Optional[str]
            The component name and export folder (above).
        socket : Optional[str]
            The socket on the host's root component to attach to; omitted, the root.
        relative_location : Optional[tuple[float, float, float]]
            Relative ``(x, y, z)``, cm.
        relative_rotation_pyr_deg : Optional[tuple[float, float, float]]
            Relative ``(pitch, yaw, roll)``, degrees.
        config : Optional[dict]
            Property path to value (above).
        control_mode : Optional[str]
            The sensor's control mode: ``"World"`` (the server's default), ``"Group"`` or ``"Manual"``.
        ensure_controller : Optional[bool]
            ``Group`` mode only: attach a default USensorController when the actor has none
            (the server's default, true).

        Returns
        -------
        SensorHandle
            The new sensor. Its ``refused`` is set (and a warning logged) when a running session
            refused it: attached, NOT recorded.
        """
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        params: dict[str, Any] = {"actor_id": actor_id, "type_name": type_name}
        if name is not None:                       params["name"] = name
        if socket is not None:                     params["socket"] = socket
        if relative_location is not None:          params["relative_location"] = list(relative_location)
        if relative_rotation_pyr_deg is not None:  params["relative_rotation_pyr_deg"] = list(relative_rotation_pyr_deg)
        if config is not None:                     params["config"] = config
        if control_mode is not None:               params["control_mode"] = control_mode
        if ensure_controller is not None:          params["ensure_controller"] = ensure_controller

        result = self._call("attach_sensor", params)
        refused = _refusal(result.get("refused"))
        if refused is not None:
            _warn_refused((refused,), "attach_sensor")
        return SensorHandle(
            sensor_id=result["sensor_id"],
            type_name=type_name,
            is_initialized=result.get("is_initialized"),
            refused=refused,
        )

    def attach_controller(
        self,
        actor: ActorHandle | str,
        name: str,
        *,
        tick_policy: Optional[str] = None,
        capture_rate_hz: Optional[float] = None,
        output_path: Optional[str] = None,
        auto_start: Optional[bool] = None,
    ) -> ControllerHandle:
        """Create a USensorController named ``name`` on the actor and configure it.

        ``tick_policy`` is one of "EveryFrame", "FixedInterval", "PostPhysics",
        or "Manual" (matches RS's ``ESensorTickPolicy``). ``capture_rate_hz``
        only takes effect for ``FixedInterval``. Returns a ControllerHandle
        describing the controller.

        ``name`` is required (testbed 2.1d D4). When the actor already has a controller of
        that name, the server returns IT (the same ``controller_id``) if every setting this
        call asks for is the one it holds — so a retry is safe — and refuses the call with
        ``RsApiError(-32006)`` (``data["reason"] == "controller_settings_differ"``,
        ``data["field"]`` the first setting that differs) when one is not. An omitted setting
        is compared at its schema default. The caller chooses the identity and the server
        compares; the client compares no settings and has no get-or-create flag.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        name : str
            The controller's name.
        tick_policy : Optional[str]
            One of the four above; None (the default) sends nothing.
        capture_rate_hz : Optional[float]
            ``FixedInterval``'s rate; None (the default) sends nothing.
        output_path : Optional[str]
            The controller's output root, inside the server's output roots (as start_recording's);
            None (the default) sends nothing.
        auto_start : Optional[bool]
            Start capturing at once (the server's default, true); None (the default) sends nothing.

        Returns
        -------
        ControllerHandle
            The controller, as the reply describes it.
        """
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        params: dict[str, Any] = {"actor_id": actor_id, "name": name}
        if tick_policy is not None:     params["tick_policy"] = tick_policy
        if capture_rate_hz is not None: params["capture_rate_hz"] = capture_rate_hz
        if output_path is not None:     params["output_path"] = output_path
        if auto_start is not None:      params["auto_start"] = auto_start
        result = self._call("attach_controller", params)
        return ControllerHandle(
            controller_id=result["controller_id"],
            actor_id=result.get("actor_id", actor_id),
            is_capturing=result.get("is_capturing"),
            tick_policy=result.get("tick_policy"),
            capture_rate_hz=result.get("capture_rate_hz"),
        )

    def configure_sensor(self, sensor: SensorHandle | str, config: dict) -> dict:
        """Apply UPROPERTY values to an existing sensor.

        STRICT, like :meth:`attach_sensor` (testbed 2.1d T3c): one ``config`` path that does not apply — a
        typo, an unsupported type, an enum name or asset path that does not resolve, an array on an
        initialized sensor — refuses the whole call with ``RsApiError(-32004)`` (``data["reason"] ==
        "config_path_invalid"``, ``data["fields"]`` every such path as ``"config.<key>"``) and nothing is
        applied: the sensor is as it was. A session-fixed key of a sensor a running session records is
        ``RsApiError(-32011)``. A field the sensor's preset owns is ``RsApiError(-32012)``
        (``data["reason"] == "preset_owned"``, ``data["preset"]`` the preset's path): the preset in the
        same ``config`` when it sets ``"SensorPreset"``, else the assigned one, so
        ``{"SensorPreset": "", "ScanConfig.Channels": 32}`` clears the preset and sets the field.

        Parameters
        ----------
        sensor : SensorHandle | str
            The sensor, or its ``sensor_id``.
        config : dict
            Property path to value, as ``attach_sensor``'s ``config``.

        Returns
        -------
        dict
            ``{"applied_count": int}``: every key of ``config``.
        """
        sensor_id = sensor.sensor_id if isinstance(sensor, SensorHandle) else sensor
        return self._call("configure_sensor", {"sensor_id": sensor_id, "config": config})

    def detach_sensor(self, sensor: SensorHandle | str) -> None:
        """Unregister and destroy a sensor. Idempotent.

        Parameters
        ----------
        sensor : SensorHandle | str
            The sensor, or its ``sensor_id``.
        """
        sensor_id = sensor.sensor_id if isinstance(sensor, SensorHandle) else sensor
        self._call("detach_sensor", {"sensor_id": sensor_id})

    def list_sensors(self, actor: ActorHandle | str | None = None) -> list[SensorHandle]:
        """Enumerate sensors. If actor is given, scope to that actor.

        An ``actor`` that names no actor raises ``RsApiError(-32001)`` (``data["reason"] ==
        "actor_not_found"``); an actor that exists with no sensor gives an empty list.

        Parameters
        ----------
        actor : ActorHandle | str | None
            The actor, or its ``actor_id``; None (the default) lists every sensor.

        Returns
        -------
        list[SensorHandle]
            The sensors, each with ``refused`` set when a session refused it.
        """
        params: dict[str, Any] = {}
        if actor is not None:
            params["actor_id"] = actor.actor_id if isinstance(actor, ActorHandle) else actor
        result = self._call("list_sensors", params)
        return [
            SensorHandle(
                sensor_id=s["sensor_id"],
                type_name=s.get("type_name"),
                is_initialized=s.get("is_initialized"),
                refused=_refusal(s.get("refused")),
            )
            for s in result.get("sensors", [])
        ]

    def start_recording(
        self,
        *,
        mode: str = "FixedTimestep",
        timestep_seconds: float = 0.033,
        session_name: Optional[str] = None,
        output_path: Optional[str] = None,
        force: bool = False,
        fresh: bool = False,
        landscape_grass: Optional[str] = None,
        backlog_policy: str = "wait",
    ) -> RecordingSession:
        """Start a recording session via USensorWorldSubsystem::StartRecordingSession, the server's one start.

        Pass ``force=True`` to take over an existing session.

        ``landscape_grass`` (RS ADR-0036): ``"engine"`` (the engine's view-driven grass, which
        depends on where the viewport was a few frames earlier) or ``"deterministic"`` (RS builds
        the landscape's grass around the session's sensors before every capture, so what a frame
        shows is a function of the sensor poses). ``None`` sends nothing: the server's default
        (cvar ``rs.Capture.LandscapeGrass``, engine unless set). Sent as given: the server matches it
        ignoring case and refuses another word (-32602, the params check), so the check is in one place.
        The reply's record
        (``RecordingSession.landscape_grass``) is ``"none"`` on a world without landscape grass.
        World recording sessions only — controller (Group) captures are not covered; use placed
        instanced foliage or static-mesh actors there.

        ``fresh=True`` makes the SERVER delete the folder this session will write to
        before it starts, so every file under ``output_path`` is this session's
        (``RecordingSession.cleared_existing`` says whether one was there). Use it for
        any session a reader will read frames from by NUMBER: numbering restarts per
        session, so an earlier run's folder of the same name already holds a file for
        every number this one will write. Needs a plain
        ``session_name`` (one folder name); the server refuses anything else. The old
        folder is deleted, not moved aside: a reader that needs an earlier run's frames
        while a same-named session records must use another name.

        One folder holds one recording: WITHOUT ``fresh``, a start into a session folder that
        already holds a frame file (a file whose name before its extension is six or more digits, at
        any depth: an earlier recording's, or the running session's own) is refused before any
        takeover (``RsApiError`` -32602, ``data["reason"] == "session_folder_in_use"``,
        ``data["field"] == "session_name"``): nothing is stopped or deleted. Its message names the
        folder and the ways out: with a ``session_name``, ``fresh=True``, another ``session_name``,
        or none (a new folder named by the time); with none, whose folder is named by the time to
        the second (a second start in the same second finds it used), a start a moment later or a
        ``session_name``. A folder holding only the session marker or a ``sensor_config.json`` is
        not in use. To put back a session this call took over (``RecordingSession.previous``) into
        its own folder, start it with ``fresh=True``, its ``landscape_grass`` (unless ``"none"``)
        and its ``backlog_policy``: ``fresh`` deletes the frames it may have written there.

        The server refuses (``RsApiError`` -32602) a ``session_name`` that is not one plain
        folder name on any start, an ``output_path`` outside its output roots (default: the
        project's ``Saved/`` folder; a relative path resolves under the first root; UNC and
        device paths are always refused; ``output_path_refused``), and a start into a folder
        that already exists and is not a recording-session folder, empty or not
        (``start_refused``; with ``fresh``, ``fresh_refused``).

        Every session numbers its frames from 0: a recording is one start to one stop.

        ``backlog_policy`` (testbed perf 3d, owner's decision 4) is what a sensor of the session does
        when its own pipeline falls behind the capture rate. ``"wait"`` (the default): the capture
        waits for room, so it slows and nothing is lost; each sensor's ``sensor_config.json``
        ``session_stats`` counts the waits (``frame_worker_waits`` / ``frame_worker_wait_ms``, and on a
        DVS ``generator_waits`` / ``source_rgb_waits`` with their ``_ms``). ``"drop"``: the capture keeps
        its rate; where a frame would wait, the WHOLE frame is dropped before it is computed (nothing
        of it is written, its number is not reused) and counted (``session_stats``
        ``frames_dropped_by_policy``; :meth:`stop_recording`'s ``frames_dropped_by_policy``, which does
        not raise: the session asked for it). A DVS's next frame covers a dropped frame's time window,
        so no event window is lost. It governs the frame worker stage (every sensor but the IMU) and the
        DVS's own queues only: GPU readback queues still drop a whole frame when full, the file export
        queue still waits. A synchronous capture (``mode="Manual"``) never drops. Fixed for the
        session: every ``sensor_config.json`` states it (``backlog_policy``); the next
        ``start_recording`` sets the next session's. Anything but ``"wait"`` or ``"drop"`` raises
        ``ValueError`` before anything is sent (the server refuses another word too, -32602).

        Refused sensors and shared names in the reply are logged as warnings, never raised.

        Parameters
        ----------
        mode : str
            The recording mode (``"FixedTimestep"``, the default, ``"EveryFrame"``, ``"Manual"``).
        timestep_seconds : float
            The FixedTimestep step, seconds. Default 0.033.
        session_name : Optional[str]
            The session folder's name; None (the default) lets the server name it.
        output_path : Optional[str]
            The output root, inside the server's output roots; None (the default) is the server's.
        force : bool
            Take over a running session. Default False.
        fresh : bool
            Have the server delete the session folder first (above). Default False.
        landscape_grass : Optional[str]
            ``"engine"`` or ``"deterministic"`` (above); None (the default) sends nothing.
        backlog_policy : str
            ``"wait"`` (the default) or ``"drop"`` (above).

        Returns
        -------
        RecordingSession
            The new session, its paths WSL-translated.

        Raises
        ------
        ValueError
            ``backlog_policy`` is not ``"wait"`` or ``"drop"``; nothing is sent.
        RsApiError
            ``-32603``, raised by the client, when ``landscape_grass`` or ``fresh=True`` was asked
            for and the reply does not confirm it (an older server ignores the parameter): the
            session is stopped first. The server's refusals too, among them ``-32602``
            ``session_folder_in_use`` (above).
        """
        if backlog_policy not in ("wait", "drop"):
            raise ValueError(f"backlog_policy must be 'wait'|'drop', got: {backlog_policy!r}")
        params: dict[str, Any] = {
            "mode": mode,
            "timestep_seconds": timestep_seconds,
            "force": force,
            "backlog_policy": backlog_policy,
        }
        if session_name is not None: params["session_name"] = session_name
        if output_path is not None:  params["output_path"] = output_path
        if fresh:                    params["fresh"] = True
        if landscape_grass is not None:
            params["landscape_grass"] = landscape_grass
        result = self._call("start_recording", params)
        if landscape_grass is not None and "landscape_grass" not in result:
            # An older server ignores the unknown param and records with the ENGINE's grass. Undo the
            # start and refuse rather than let a "deterministic" dataset be silently the other kind.
            try:
                self._call("stop_recording", {})
            except RsError:
                logger.exception("stop_recording after an unconfirmed landscape_grass start failed")
            raise RsApiError(-32603, "start_recording(landscape_grass=...): the server's reply has no "
                             "'landscape_grass', so it did not apply it (a build older than schema "
                             "2026-09-26.2). The session was stopped.")
        if fresh and "cleared_existing" not in result:
            # The server ignores parameters it does not know, so an older build would start the
            # session in the OLD folder and say nothing. Undo the start and refuse.
            try:
                self._call("stop_recording", {})
            except RsError:
                logger.exception("stop_recording after an unconfirmed fresh start failed")
            raise RsApiError(-32603, "start_recording(fresh=True): the server's reply has no "
                             "'cleared_existing', so it did not apply fresh (a build older than "
                             "schema 2026-09-26.1). The session was stopped; the folder may hold "
                             "an earlier run's frames.")
        previous = None
        prev_dict = result.get("previous_session")
        if isinstance(prev_dict, dict):
            previous = RecordingStatus(
                is_recording=False,  # the previous session was just stopped
                session_id=prev_dict.get("session_id"),
                session_name=prev_dict.get("session_name"),
                output_root=wslpath_from_windows(prev_dict.get("output_root")),
                output_path=wslpath_from_windows(prev_dict.get("output_path")),
                mode=prev_dict.get("mode"),
                timestep_seconds=prev_dict.get("timestep_seconds"),
                frames_captured=prev_dict.get("frames_captured"),
                timesteps_skipped=prev_dict.get("timesteps_skipped"),
                exports_skipped=prev_dict.get("exports_skipped"),
                export_waits=prev_dict.get("export_waits"),
                export_wait_ms=prev_dict.get("export_wait_ms"),
                frames_dropped_by_policy=prev_dict.get("frames_dropped_by_policy"),
                backlog_policy=prev_dict.get("backlog_policy"),
                output_root_wire=prev_dict.get("output_root"),
                output_path_wire=prev_dict.get("output_path"),
                landscape_grass=prev_dict.get("landscape_grass"),
            )
            # The session this call took over was not the caller's: its losses are reported, not
            # raised (stop_recording raises for a session the caller stops itself).
            if previous.exports_skipped:
                logger.warning("start_recording: the session it took over (%s) had LOST %s file(s) to a "
                               "full export queue — captured, not on disk (RS ADR-0041)",
                               previous.session_name or previous.session_id, previous.exports_skipped)
        refused = tuple(r for r in (_refusal(o) for o in (result.get("refused_sensors") or [])) if r is not None)
        _warn_refused(refused, "start_recording")
        not_initialized = _not_initialized(result)
        _warn_not_initialized(not_initialized, "start_recording")
        actor_names = actor_names_of(result)
        shared_line = _describe_shared_names(actor_names)
        if shared_line:
            logger.warning("start_recording: %s", shared_line)   # loud, and never an exception: nothing was refused
        return RecordingSession(
            session_id=result["session_id"],
            output_path=wslpath_from_windows(result["output_path"]),
            output_path_wire=result["output_path"],
            previous=previous,
            refused_sensors=refused,
            not_initialized_sensors=not_initialized,
            actor_names=actor_names,
            cleared_existing=bool(result.get("cleared_existing", False)),
            landscape_grass=result.get("landscape_grass"),
        )

    def get_recording_status(self) -> RecordingStatus:
        """Query whether a recording session is active and its details.

        Returns
        -------
        RecordingStatus
            The status, its paths WSL-translated.
        """
        result = self._call("get_recording_status", {})
        return RecordingStatus(
            is_recording=bool(result.get("is_recording", False)),
            session_id=result.get("session_id"),
            session_name=result.get("session_name"),
            output_root=wslpath_from_windows(result.get("output_root")),
            output_path=wslpath_from_windows(result.get("output_path")),
            mode=result.get("mode"),
            timestep_seconds=result.get("timestep_seconds"),
            frames_captured=result.get("frames_captured"),
            timesteps_skipped=result.get("timesteps_skipped"),
            exports_skipped=result.get("exports_skipped"),
            export_waits=result.get("export_waits"),
            export_wait_ms=result.get("export_wait_ms"),
            frames_dropped_by_policy=result.get("frames_dropped_by_policy"),
            backlog_policy=result.get("backlog_policy"),
            output_root_wire=result.get("output_root"),
            output_path_wire=result.get("output_path"),
            refused_sensors=tuple(r for r in (_refusal(o) for o in (result.get("refused_sensors") or []))
                                  if r is not None),
            not_initialized_sensors=_not_initialized(result),
            actor_names=actor_names_of(result),
        )

    def stop_recording(self, session: RecordingSession | str | None = None, *,
                       allow_skipped_exports: bool = False) -> dict:
        """Stop the active recording, and refuse a session that lost files.

        The reply is ``{"frames_captured": int, "timesteps_skipped": int, "output_path": str,
        "exports_flushed": bool, "exports_skipped": int, "export_waits": int,
        "export_wait_ms": float, "frames_dropped_by_policy": int, "actor_names": {...}}``. ``exports_flushed`` false means the
        session's files — its drained in-flight tail included (RS ADR-0034 "Coverage") — were
        not all on disk when the server's flush timed out; do not kill the engine on that reply.
        ``exports_skipped`` is the number of files the export queue REFUSED during the session
        because it was full (RS ADR-0041): each was captured and counted in its sensor's
        ``frames_exported`` and is NOT on disk, so a non-zero value means the session is not
        whole. A full queue makes the game thread WAIT for a slot before it gives a file up;
        ``export_waits`` / ``export_wait_ms`` say how often and for how long in total — a
        slower session, not a lossy one.
        ``frames_dropped_by_policy`` is the number of WHOLE frames the session's sensors dropped
        because it was started with ``backlog_policy="drop"`` (0 under ``"wait"``): asked for, so it
        is logged, never raised; each sensor's share is its ``session_stats.frames_dropped_by_policy``.
        ``actor_names`` is what every output wrote since the ending session began (schema
        actor_names_report) — complete for this session's writes (a controller host recorded at its join, before
        the session, is not in it; the end-of-render report lists every write); read it with :func:`actor_names_of`
        (:class:`ActorNamesReport`), which gives None for a reply that lacks it (a server older than
        schema 2026-10-19.1). Nothing is raised for it: nothing was refused.

        Raises :class:`RsExportsSkippedError` (the reply on ``.result``) when
        ``exports_skipped > 0``: the recording IS stopped, and its files are not all there.
        This is the ONE place the check lives, so every caller — a stage harness, a dataset
        driver, a ``with rs.recording():`` block — fails on a session with holes in it instead
        of each having to remember to look. ``allow_skipped_exports=True`` returns the reply
        instead and logs the loss as a warning (a caller that means to overflow the queue).
        A reply WITHOUT ``exports_skipped`` raises ``RsApiError(-32603)``: a server that does
        not say cannot vouch for the files, and absence must not read as "nothing skipped".
        Not checked here: which sensor lost the files (each camera's ``sensor_config.json``
        ``session_stats.files_skipped`` says), ``export_waits``, and ``exports_flushed`` false;
        and nothing is retried (stopping again repairs nothing). ``exports_skipped`` is the
        process's count over the session's span, so two sessions open at once (a world and a
        controller) each include the other's losses.

        Parameters
        ----------
        session : RecordingSession | str | None
            The session, or its ``session_id``, sent as ``session_id``; None (the default) sends
            none.
        allow_skipped_exports : bool
            Return the reply of a session that skipped files, logging a warning, instead of
            raising. Default False.

        Returns
        -------
        dict
            The server's reply (above).

        Raises
        ------
        RsApiError
            ``-32603``, raised by the client, when the reply has no integer ``exports_skipped``.
        RsExportsSkippedError
            ``exports_skipped > 0`` and ``allow_skipped_exports`` is False (the reply on ``.result``).
        """
        params: dict[str, Any] = {}
        if session is not None:
            params["session_id"] = session.session_id if isinstance(session, RecordingSession) else session
        result = self._call("stop_recording", params)
        skipped = result.get("exports_skipped") if isinstance(result, dict) else None
        if not isinstance(skipped, int) or isinstance(skipped, bool):
            raise RsApiError(-32603, "stop_recording: the server's reply has no 'exports_skipped' count, so it "
                                     "cannot vouch that the session's files are on disk; the recording IS "
                                     "stopped. Server and client are out of step (schema 2026-10-04.3+).")
        if skipped > 0:
            message = (f"stop_recording: the recording IS stopped, and {skipped} file(s) it captured are "
                       f"MISSING from {result.get('output_path') or 'its folder'}: the export queue was full "
                       f"and refused them (RS ADR-0041). The engine log names each in a 'SensorExportUtils: "
                       f"Export skipped' line; each camera sensor's sensor_config.json "
                       f"session_stats.files_skipped has its share.")
            if not allow_skipped_exports:
                raise RsExportsSkippedError(
                    message + " Lower the capture rate or the output set, raise rs.Export.Threads, or pass "
                              "allow_skipped_exports=True if losing files is intended.", result)
            logger.warning("%s (allowed by the caller)", message)
        dropped = result.get("frames_dropped_by_policy")
        if isinstance(dropped, int) and not isinstance(dropped, bool) and dropped > 0:
            logger.info("stop_recording: the session dropped %d whole frame(s) under backlog_policy 'drop' "
                        "(asked for, not lost; each sensor's session_stats.frames_dropped_by_policy has its share)",
                        dropped)
        return result

    # ------------------------------------------------------------------------
    # Synchronized capture — Python owns the shutter (the section comment above Pose)
    # ------------------------------------------------------------------------

    def capture(self, *, require_on_disk: bool = True) -> CaptureResult:
        """Take exactly one frame across every World-mode sensor, and return it.

        Valid only inside a recording session started in ``mode="Manual"``;
        otherwise the server answers ``RsApiError(-32005)``. The call is
        synchronous in the strong sense: it returns after every sensor's frame
        has been read back, processed and written to disk, so ``record.path``
        names a file that exists by the time you have the record.

        That promise is about FILES, and files are one sink among others: a
        world whose sink list has no ``"files"`` (it publishes, or lists
        nothing) writes none, and every sensor answers ``on_disk=false`` for a
        frame it captured and handed over. Such a caller passes
        ``require_on_disk=False``: the capture is still refused when a sensor
        skipped the frame, when none reported or when the queue did not drain,
        but a frame that is not on disk is returned — each record's ``on_disk``
        says what the server found, and its ``path`` then names a file that
        does not exist. Leave the default wherever the files are the product.

        Global, never per-sensor. A ``capture_now(sensor)`` would let sensors
        drift apart frame-by-frame and re-create exactly the multi-queue pairing
        defect ADR-0025 closed. Co-registration is the invariant, so the
        primitive preserves it by construction: one frame number is handed to
        every sensor in the capture, and it is the same identity the readback
        layer already rendezvous on. That number is the only supported way to know
        what was captured: never capture and then glob the output folder.

        Not built: ``advance(dt)``, the clock. Its shape is constrained so this call
        does not foreclose it: Python names a target time and the engine runs to it
        with a fixed delta, ticking through the interval (so thermal integration,
        physics and animation advance properly and a script gives the same frames on
        fast and slow machines), rather than jumping. Nor a survey object with
        progress and cancellation, async capture, or several hosts moved and
        captured in one tick.

        Each of the failures under Raises means the co-registered on-disk frame this method
        promises does not exist, and a returned ``path`` would lie. ``on_disk`` is read
        with a ``False`` default on purpose: a server too old to send the key
        cannot vouch for the file, so absence has to fail rather than pass.

        Parameters
        ----------
        require_on_disk : bool
            Refuse a frame a sensor reports not on disk (above). Default True.

        Returns
        -------
        CaptureResult
            The frame, one record per sensor.

        Raises
        ------
        RsCaptureError
            The frame is not whole (the reply on ``.result``):

            - no sensors reported at all,
            - any sensor reported ``captured=false`` (it skipped the frame),
            - the export queue did not drain (``exports_flushed=false``),
            - any sensor reported ``on_disk=false``, or omitted the key — it took
              the frame but its metadata json was not there when the server looked
              after the flush (not with ``require_on_disk=False``).
        """
        result = self._call("capture")
        sensors = result.get("sensors") or []
        if not sensors:
            raise RsCaptureError(
                "capture returned no sensors — nothing is registered in World mode, "
                "so there is no frame to co-register", result)
        skipped = [s.get("sensor_id", "<unknown>") for s in sensors if not s.get("captured")]
        if skipped:
            raise RsCaptureError(
                f"capture is not co-registered: sensor(s) skipped this frame: {skipped}",
                result)
        if not result.get("exports_flushed", False):
            raise RsCaptureError(
                "capture exports did not flush within the server's timeout — the "
                "frame's files are not (all) on disk yet", result)
        # Checked last, and separately from the flush flag: a drained queue is
        # the server's word that it finished writing, `on_disk` is the server's
        # word that it then LOOKED. A sensor that took the frame and never
        # exported it satisfies `captured` and fails only here.
        missing = [s.get("sensor_id", "<unknown>") for s in sensors
                   if not s.get("on_disk", False)]
        if missing and require_on_disk:
            raise RsCaptureError(
                f"capture frame {result.get('frame')} is not on disk for sensor(s): "
                f"{missing} — they captured but did not export", result)

        frame = int(result["frame"])
        records: dict[str, CaptureRecord] = {}
        for s in sensors:
            loc = s.get("location")
            rot = s.get("rotation_pyr")
            pose = (Pose(location=tuple(loc), rotation_pyr_deg=tuple(rot))
                    if loc is not None and rot is not None else None)
            records[s["sensor_id"]] = CaptureRecord(
                sensor_id=s["sensor_id"],
                type_name=s.get("type_name", ""),
                frame_number=frame,
                pose=pose,
                payload=PayloadRef(
                    export_path_wire=s.get("export_path", ""),
                    metadata_path_wire=s.get("metadata_path", ""),
                    frame_number=frame,
                ),
                capture_cost_ms=s.get("capture_cost_ms"),
                on_disk=bool(s.get("on_disk", False)),
            )
        return CaptureResult(
            frame_number=frame,
            session_id=result.get("session_id", ""),
            records=records,
            solve_ms=result.get("solve_ms"),
            flush_ms=result.get("flush_ms"),
        )

    def capture_along(
        self,
        actor: ActorHandle | str,
        poses: Iterable[Pose],
        *,
        tolerance_cm: float = 1.0,
        tolerance_deg: float = 0.1,
    ) -> list[CaptureResult]:
        """Step ``actor`` through ``poses``, taking exactly one capture at each.

        Returns one ``CaptureResult`` per pose, in order — so ``len(results)``
        equals the number of waypoints, by construction rather than by luck.
        (The design note sketched ``list[CaptureRecord]``; one result per pose is
        the shape consistent with ``capture()``, and each result already holds
        the per-sensor records keyed by sensor_id.)

        Every pose is verified before its shutter fires: ``set_pose`` raises when
        the server refuses the move, and this method raises when the actor landed
        farther than ``tolerance_cm`` / ``tolerance_deg`` from where it was sent.
        Rotation is compared on the shortest arc, so 179.95 vs -179.95 is 0.1 deg
        rather than 359.9. Verifying is the point: a survey whose poses are wrong
        produces a dataset that looks fine and is not the route you asked for.

        Holds no other logic. No interpolation (that is ``lerp_poses``, a pure
        function you can test without an engine), no waiting for frames (the
        server's ``capture`` already returns only when they are on disk), and no
        globbing of output directories (frame numbers are the identity). A
        ``Survey``/``Flight`` object with progress and cancellation is named in
        the design note's scope fence and deliberately not built yet.

        ``set_pose``'s and ``capture``'s own errors propagate.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        poses : Iterable[Pose]
            The waypoints, in order.
        tolerance_cm : float
            The largest per-axis location miss accepted, cm. Default 1.0.
        tolerance_deg : float
            The largest per-axis shortest-arc rotation miss accepted, degrees. Default 0.1.

        Returns
        -------
        list[CaptureResult]
            One capture per pose, in order.

        Raises
        ------
        RsPoseError
            The actor landed outside a tolerance (``moved=True``); the captures before it were taken.
        """
        results: list[CaptureResult] = []
        for pose in poses:
            actual = self.set_pose(actor, pose)
            loc_off = max(abs(a - b) for a, b in zip(actual.location, pose.location))
            rot_off = max(abs(_shortest_arc_delta_deg(b, a))
                          for a, b in zip(actual.rotation_pyr_deg, pose.rotation_pyr_deg))
            if loc_off > tolerance_cm or rot_off > tolerance_deg:
                raise RsPoseError(requested=pose, actual=actual, moved=True)
            results.append(self.capture())
        return results

    # ------------------------------------------------------------------------
    # Lifecycle / Rescan (M3.9)
    # ------------------------------------------------------------------------

    def describe(self) -> dict:
        """Discover the server's capabilities.

        Returns
        -------
        dict
            The reply: schema_version, methods[], build_config, world_name, net_mode. See
            Schema/rs_api.schema.json `describe`.
        """
        return self._call("describe", {})

    def get_world_status(self) -> dict:
        """Poll the world's readiness.

        Returns
        -------
        dict
            ``{world_ready, world_name}``. See Schema get_world_status.
        """
        return self._call("get_world_status", {})

    def rescan_world(self) -> int:
        """Rescan every sensor in the world against the current world state.

        Whichever control mode drives its captures (World, Group, Manual).

        Each sensor walks the world and reconciles its per-actor allocations
        (stencil IDs, instance IDs, LUT entries). Useful as a "force full
        re-sync" after batched mutations or when external code (Blueprint,
        direct C++) has changed actor tags without going through
        ``set_actor_tags``.

        Returns
        -------
        int
            The number of sensors rescanned (0 when the reply does not say).
        """
        result = self._call("rescan_world", {})
        return int(result.get("sensors_rescanned", 0))

    def rescan_controller(self, actor: ActorHandle | str) -> int:
        """Rescan every sensor managed by the USensorController on ``actor``.

        Runs the world's thermal-tag pass first (as ``rescan_world`` does), then
        iterates the controller's sensors in registration order (matching the
        attach order).

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.

        Returns
        -------
        int
            The number of sensors rescanned (0 when the reply does not say).
        """
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        result = self._call("rescan_controller", {"actor_id": actor_id})
        return int(result.get("sensors_rescanned", 0))

    def rescan_sensor(self, sensor: SensorHandle | str) -> None:
        """Rescan one sensor — whole-world walk, reconciles per-actor state.

        Primary use case: a sensor with ``RescanPolicy=Manual`` that opted
        out of auto-dispatch. Subsystem-policy sensors are auto-rescanned
        on ``set_actor_tags`` and actor spawn, so this is rarely needed for
        them — but it's safe to call regardless of policy.

        Parameters
        ----------
        sensor : SensorHandle | str
            The sensor, or its ``sensor_id``.
        """
        sensor_id = sensor.sensor_id if isinstance(sensor, SensorHandle) else sensor
        self._call("rescan_sensor", {"sensor_id": sensor_id})

    def rescan_actor(self, actor: ActorHandle | str) -> None:
        """Surgical: dispatch RescanActor for one actor to all subscribed sensors.

        Equivalent to what ``set_actor_tags`` does internally after a tag
        mutation, but without changing any tags. Useful for forcing a single-
        actor re-sync after external code mutates ``Actor->Tags`` directly
        (Blueprint, C++ Tick) — a path that ``set_actor_tags`` can't observe.

        Parameters
        ----------
        actor : ActorHandle | str
            The actor, or its ``actor_id``.
        """
        actor_id = actor.actor_id if isinstance(actor, ActorHandle) else actor
        self._call("rescan_actor", {"actor_id": actor_id})

    # ------------------------------------------------------------------------
    # Console / CVar passthrough
    # ------------------------------------------------------------------------

    def exec_console_command(self, command: str) -> dict:
        """Execute a UE console command and return its output.

        The escape hatch for a console command or CVar no typed method covers — in RS's own
        tooling, only one-off diagnostic dumps (``rs.Thermal.DumpEnv``,
        ``rs.Thermal.DumpSurfaceConditions``, ``rs.Thermal.ProbeBakeCost``). Prefer the typed
        methods: :meth:`open_map`, :meth:`get_cvar` / :meth:`set_cvar`,
        :meth:`clear_all_stage_authoring`, ``rs.thermal.set_time_of_day`` and the rest.

        OFF BY DEFAULT on the server: it runs only when the server's config sets
        ``bEnableConsoleExec=True`` AND an ``ApiToken`` (section
        ``[/Script/RealisticSensors.SensorApiSubsystem]``), on any bind, and this client is
        given that token. Turn it on for ONE run, with a command-line override beside the token
        (``-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:bEnableConsoleExec=True``),
        never in a config file: a config file that turns it on -- a local or Saved one included --
        reaches the class default every later run reads, and RS's own test
        ``RealisticSensors.Api.ExecGate.Policy`` (the fast lane) fails on it. The stage runner
        (``run_stage_headless.sh``) sets a token already, so ``UE_EXTRA_ARGS=-ini:Engine:[/Script/
        RealisticSensors.SensorApiSubsystem]:bEnableConsoleExec=True`` turns it on for one run.
        There is no per-command allow-list: whoever holds the token has the whole console
        (``quit``, file writes, ...).

        The server's refusals are :class:`RsApiError`: -32013 ``exec_disabled`` when the server
        has exec off (above); -32603 with ``reason`` ``"command_not_handled"`` (and the command's
        output in ``data["output"]``) when nothing handled it -- a typo, or a build without that
        console object.

        Parameters
        ----------
        command : str
            The console line: the command name and its space-separated arguments.

        Returns
        -------
        dict
            ``{"command": str, "output": str}``, ``output`` being whatever the command wrote
            to its output device. A reply means the command was handled.
        """
        return self._call("exec_console_command", {"command": command})

    def clear_all_stage_authoring(self, strip_tags: bool = True,
                                  skip: list[str] | None = None) -> int:
        """Wipe stage-authored state off every actor.

        That is per-actor thermal components, sensor components, occluder components, and (with
        ``strip_tags=True`` [default]) any ``RS_Thermal*`` tag.

        All three component layers go (the common "reset everything stage-related" case before
        re-authoring). For per-layer control, call
        ``UThermalWorldSubsystem::ClearAllStageAuthoring(bScene, bSensors, bOccluders, ...)``
        directly from BP/Python.

        ``skip`` is a list of actor names to leave untouched on every layer, matched
        case-insensitively against each actor's ADR-0024 name — its ``RS_Name`` tag value, else
        its FName — never its editor label, which a cooked build does not have (a tagged actor is
        kept by its RS_Name only). Use for persistent fixtures (``"BP_SensorWorldSubsystem"``,
        env volumes). A skip name that matches no actor is logged by the server as a Warning. A
        sun rig carrying a ``URsSunDriverComponent`` is kept by class.

        Used by the stage runner's reattach mode to scrub the edit-time authoring before
        re-applying it over the RPC.

        Calls the typed ``clear_stage_authoring`` RPC. A destroyed sensor that a running session
        records ends its part in the session first, as ``detach_sensor`` does, so the call can
        block past 5 s (the schema's ``x-worst-case-seconds``).

        Parameters
        ----------
        strip_tags : bool
            Also strip every ``RS_Thermal*`` tag. Default True.
        skip : list[str] | None
            Actor names to leave untouched (above); None or empty (the default) skips none.

        Returns
        -------
        int
            The components destroyed, over the three layers.
        """
        params: dict[str, Any] = {"strip_tags": bool(strip_tags)}
        if skip:
            params["skip"] = list(skip)
        return int(self._call("clear_stage_authoring", params)["components_destroyed"])

    def open_map(self, map_path: str) -> str:
        """Ask the engine to open another map in this process, as the console's ``open <map>`` does.

        The same check that the map exists and the same DEFERRED travel.

        The reply is sent BEFORE the engine travels (at its next tick), and then this server goes
        down with the old world: it is a ``UWorldSubsystem``, and the new world brings up its own.
        So the reply alone says only that the travel is set. A caller that needs the new world
        waits for it — :func:`rs_client.testing.open_map_and_wait` does, and proves the server it
        reaches is the new world's.

        Calls the typed ``open_map`` RPC. The server refuses with :class:`RsApiError` -32602
        ``param_invalid``, field ``map``, a map that does not exist or a URL that names a host;
        nothing changes.

        Parameters
        ----------
        map_path : str
            The map's package name, e.g. ``"/Game/Maps/Showcase"`` (the testbed's startup map)
            (optionally with ``?option`` URL options).

        Returns
        -------
        str
            The map the engine will open, as a long package name.
        """
        return str(self._call("open_map", {"map": map_path})["map"])

    def get_cvar(self, name: str) -> str:
        """Read an RS console variable (a name starting ``rs.``).

        Calls the typed ``get_cvar`` RPC. The server refuses with :class:`RsApiError` -32602
        ``param_invalid``, field ``name``, a name that is not ``rs.*``, names no console variable
        in this build, or names a console command.

        Parameters
        ----------
        name : str
            The variable.

        Returns
        -------
        str
            Its value as the console prints it (``"1"``, ``"0.5"``, ``"true"``).
        """
        return str(self._call("get_cvar", {"name": name})["value"])

    def set_cvar(self, name: str, value: object) -> str:
        """Set an RS console variable (a name starting ``rs.``) as ``<name> <value>`` at the console does.

        With the console's priority. Calls the typed ``set_cvar`` RPC. The server refuses with
        :class:`RsApiError` -32602 ``param_invalid``, field ``name``, a name that is not ``rs.*``,
        names no console variable, or names a read-only one; nothing changes.

        Parameters
        ----------
        name : str
            The variable.
        value : object
            Its new value; sent as ``str(value)`` (a bool as ``"1"`` / ``"0"``), which the variable
            parses by its own type.

        Returns
        -------
        str
            The value read back after the set: what the variable holds (an int given ``"1.5"``
            shows what it stored).
        """
        text = ("1" if value else "0") if isinstance(value, bool) else str(value)
        return str(self._call("set_cvar", {"name": name, "value": text})["value"])

    def set_context(self, values: Mapping[str, Optional[str]], clear: bool = False) -> dict[str, ContextEntry]:
        """Declare context values: strings held until changed or removed (RS ADR-0047).

        Every ``TrackedActors`` frame built while a value is held writes it under
        ``properties.rs.context``. ``values`` is merged into the server's store: a string sets its
        key, ``None`` or ``""`` removes it. All or nothing: the server refuses the whole call with
        :class:`RsApiError` -32602 ``context_refused`` (``data["refusals"]``: one line per refused
        key, ``"'<key>': <why>"``) and changes nothing, for a value that is not a string or None, a
        key that is not 1 to 64 characters of ``[A-Za-z0-9_-]``, a value that is not 1 to 1024
        characters or holds a NUL or a lone surrogate, a key that differs only in case from a held
        key, or a key an ``ARsContextKey`` actor holds.

        Parameters
        ----------
        values : Mapping[str, Optional[str]]
            Key -> value (a mapping, since a key may hold ``-``; a ``dict[str, str]`` is one). ``None`` or
            ``""`` removes the key.
        clear : bool
            Empty the store's keys before applying ``values``. The keys ``ARsContextKey`` actors hold
            stay.

        Returns
        -------
        dict[str, ContextEntry]
            Every held key afterwards, as :meth:`get_context` returns it.

        Raises
        ------
        TypeError
            A key of ``values`` is not a ``str`` (a JSON object's keys are strings); the call is not sent.
        ValueError
            ``values`` holds two keys that differ only in case. The server's JSON reader matches keys
            ignoring case, so it would see only one of them; the call is not sent.
        """
        seen: dict[str, str] = {}
        for key in values:
            if not isinstance(key, str):
                raise TypeError(f"set_context: every key is a str; {key!r} is a {type(key).__name__}, so nothing was sent")
            twin = seen.setdefault(key.lower(), key)
            if twin != key:
                raise ValueError(f"set_context: the keys {twin!r} and {key!r} differ only in case; the server would "
                                 "read them as one key (RS ADR-0047 decision B), so nothing was sent")
        return _context_entries(self._call("set_context", {"values": dict(values), "clear": bool(clear)}))

    def get_context(self) -> dict[str, ContextEntry]:
        """Every held context key with its value and owner (RS ADR-0047).

        The store's keys (:meth:`set_context`, Blueprint) and those ``ARsContextKey`` actors hold (the
        render route), an actor's key with no value to write now included, with value ``""``.

        Returns
        -------
        dict[str, ContextEntry]
            Key -> entry, sorted by key (case-sensitive ordinal: the order ``sorted()`` gives).
        """
        return _context_entries(self._call("get_context"))

    def find_sensor(self, host: ActorHandle | str, sensor_name: str | None = None,
                    type_name: str | None = None) -> SensorHandle:
        """Find a sensor component already attached to a host actor.

        Typically edit-time-authored by `setup_stage.py`.

        Returns a `SensorHandle` for that component without attaching a new one — the runtime
        counterpart of `attach_sensor` when the sensor was already authored at edit-time. Use
        from stage `test.py` scripts to interact with sensors that the stage harness baked
        into the umap.

        ``host`` may be an `ActorHandle` (from `find_actor`/`find_actors`) — its server-spelled
        ``addressable_name`` is sent — or the host's ADR-0024 name as a string: its ``RS_Name``
        tag value, else its FName, case-insensitive. Never the editor label (a cooked build has
        none); a tagged host answers to its RS_Name only.
        At least one of ``sensor_name`` / ``type_name`` must be given. ``type_name`` is the
        component class name (``"ThermalSensor"``), as `attach_sensor` and `list_sensors` spell it
        (schema 2026-10-26.5 renamed it from ``sensor_type``). If both, both must
        match. If only ``type_name``, the first sensor of that type on the host wins
        (typically the only one if the stage author didn't put two of the same type without
        explicit names).

        The server refuses with ``RsApiError``: -32001 (reason ``actor_not_found``, field
        ``host_name``) when no actor has that name; -32602 (reason ``host_ambiguous``, field
        ``host_name``) when two actors share it; -32002 when the host carries no matching sensor.

        Parameters
        ----------
        host : ActorHandle | str
            The host (above).
        sensor_name : str | None
            The sensor component's name; default None.
        type_name : str | None
            The sensor's class name (above); default None.

        Returns
        -------
        SensorHandle
            The sensor; its ``type_name`` is the reply's, else the one passed.

        Raises
        ------
        ValueError
            Neither ``sensor_name`` nor ``type_name`` was given, or ``host`` is an ``ActorHandle``
            with no ``addressable_name``; nothing is sent.
        """
        if sensor_name is None and type_name is None:
            raise ValueError("find_sensor requires sensor_name or type_name (or both)")
        if isinstance(host, ActorHandle):
            if not host.addressable_name:
                raise ValueError(
                    f"find_sensor: ActorHandle {host.name!r} carries no addressable_name — pass "
                    "a handle from find_actor/find_actors, or the host's ADR-0024 name")
            host_name = host.addressable_name
        else:
            host_name = host
        params: dict[str, str] = {"host_name": host_name}
        if sensor_name is not None:
            params["sensor_name"] = sensor_name
        if type_name is not None:
            params["type_name"] = type_name
        result = self._call("find_sensor", params)
        return SensorHandle(
            sensor_id=result["sensor_id"],
            type_name=result.get("type_name") or type_name,
            is_initialized=result.get("is_initialized"),
            refused=_refusal(result.get("refused")),
        )

    # ------------------------------------------------------------------------
    # Context-manager sugar for recording sessions (Pythonic shape α)
    # ------------------------------------------------------------------------

    @contextmanager
    def recording(
        self,
        *,
        mode: str = "FixedTimestep",
        timestep_seconds: float = 0.033,
        session_name: Optional[str] = None,
        output_path: Optional[str] = None,
        force: bool = False,
        fresh: bool = False,
        landscape_grass: Optional[str] = None,
        backlog_policy: str = "wait",
        allow_skipped_exports: bool = False,
    ) -> Iterator[RecordingSession]:
        """Record for the length of a ``with`` block: start_recording, then stop_recording.

        Usage::

            with rs.recording(output_path="./out") as session:
                # frames are being captured
                time.sleep(5)
            # session has been stopped on exit

        The exit stops the session through :meth:`stop_recording`, so it RAISES what that
        raises: :class:`RsExportsSkippedError` when the session lost files to a full export
        queue (unless ``allow_skipped_exports=True``), the stop's own ``RsApiError``, or an
        :class:`RsTransportError` when the stop gets no answer (it goes through the same
        JSON-RPC call as every method). When
        the ``with`` body is already raising, the stop still runs, its failure is logged, and
        the body's exception is the one that propagates.

        Parameters
        ----------
        mode : str
            The recording mode (``"FixedTimestep"``, the default, ``"EveryFrame"``, ``"Manual"``).
        timestep_seconds : float
            The FixedTimestep step, seconds. Default 0.033.
        session_name : Optional[str]
            The session folder's name; None (the default) lets the server name it.
        output_path : Optional[str]
            The output root, inside the server's output roots; None (the default) is the server's.
        force : bool
            Take over a running session. Default False.
        fresh : bool
            Have the server delete the session folder first, as in :meth:`start_recording`.
            Default False.
        landscape_grass : Optional[str]
            ``"engine"`` or ``"deterministic"``, as in :meth:`start_recording`; None (the default)
            sends nothing.
        backlog_policy : str
            ``"wait"`` (the default) or ``"drop"``, as in :meth:`start_recording`.
        allow_skipped_exports : bool
            As :meth:`stop_recording`'s. Default False.

        Yields
        ------
        RecordingSession
            The session :meth:`start_recording` returned.

        Raises
        ------
        BaseException
            Whatever the ``with`` body raised, re-raised once the stop has run.
        """
        session = self.start_recording(
            mode=mode,
            timestep_seconds=timestep_seconds,
            session_name=session_name,
            output_path=output_path,
            force=force,
            fresh=fresh,
            landscape_grass=landscape_grass,
            backlog_policy=backlog_policy,
        )
        try:
            yield session
        except BaseException:
            try:
                self.stop_recording(session, allow_skipped_exports=allow_skipped_exports)
            except Exception:   # noqa: BLE001 — never over the body's own exception
                logger.exception("stop_recording failed while the recording() body's exception was propagating")
            raise
        self.stop_recording(session, allow_skipped_exports=allow_skipped_exports)
