"""General session helpers: wait for a world, open a map, read a session's game viewport.

The map helper also proves that the new world's server is the one answering. Stdlib only (plus :class:`rs_client.core.RsError`). The stage harness that used to live here
(``StageRunner`` and its sampling and report helpers) moved to the testbed's ``stages/rs_stages``
package with the stages themselves (testbed plan 2.2a); these are the helpers a caller outside the
stages uses (M1's tools import :func:`wait_for_world_ready` from here).
"""

from __future__ import annotations

import dataclasses
import json
import os
import time
import uuid
from typing import Any

from .core import RsError


def wait_for_world_ready(rs: Any, timeout_s: float = 30.0, poll_s: float = 0.25) -> bool:
    """Poll ``get_world_status`` until ``world_ready`` is true, or ``timeout_s`` elapses.

    The world is live as soon as BeginPlay has run (gameplay subsystems + actors).
    Errors (``RsError`` — the connection can briefly drop while a world loads, an
    RsTransportError) are swallowed and retried until the deadline.

    NOT a wait for a map OPEN: right after ``open_map`` the OLD world is still ready
    and its server may answer first. :func:`open_map_and_wait` waits for the new one.

    Parameters
    ----------
    rs : Any
        The client to poll: an :class:`~rs_client.RsClient`, or anything with its ``get_world_status``.
    timeout_s : float
        How long to keep polling, in seconds. Default 30.
    poll_s : float
        The pause between polls, in seconds. Default 0.25.

    Returns
    -------
    bool
        The readiness observed: True if the world went ready, False on timeout.
    """
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            if rs.get_world_status().get("world_ready"):
                return True
        except RsError:
            pass
        time.sleep(poll_s)
    return False


@dataclasses.dataclass(frozen=True)
class OpenMapProof:
    """What :func:`open_map_and_wait` saw on the way from the old world's server to the new one's.

    Attributes
    ----------
    map : str
        The map ``open_map`` said the engine will open (a long package name).
    old_world_name : str
        ``get_world_status``'s ``world_name`` before the call. The same as ``world_name`` when a
        map is re-opened; the marker, not the name, tells the servers apart.
    world_name : str
        ``get_world_status``'s ``world_name`` from the new world's server.
    marker : str
        The tag put on the old world's ``WorldSettings`` actor before the call.
    old_answers : int
        Polls after the reply that the OLD world's server answered (the marker was there).
    unreachable : int
        Polls whose calls raised any :class:`~rs_client.RsError`: no answer at all (no server on
        /rpc while the worlds swapped), and also an :class:`~rs_client.RsApiError` the server sent.
    seconds : float
        From the ``open_map`` reply to the new world's ready answer.
    """

    map: str
    old_world_name: str
    world_name: str
    marker: str
    old_answers: int
    unreachable: int
    seconds: float


def open_map_and_wait(rs: Any, map_path: str, timeout_s: float = 60.0, poll_s: float = 0.1) -> OpenMapProof:
    """Open a map with ``open_map`` and return once THE NEW WORLD'S server answers, proving it is.

    ``open_map`` replies before the engine travels, and the RPC server is a ``UWorldSubsystem``:
    it goes down with the old world and the new world brings up its own. A reply, or a later
    call that succeeds, cannot tell the two servers apart — the old world is ready too, and a
    re-opened map has the same name. So the old world is MARKED first: a tag no saved map
    carries goes on its ``WorldSettings`` actor (``set_actor_tags`` mode ``merge``), and a world
    loaded from disk does not have it. Each poll asks ``find_actors(tag=marker)`` and then
    ``get_world_status``; the wait ends at the first answer from a world WITHOUT the marker that
    is ready, and whose ``world_name`` is the opened map's. Since worlds do not swap back, that
    answer and every later one come from the new world's server, and the old one's is gone (one
    port and one route: the new server could not have bound /rpc beside the old one).

    Errors from the client's calls before the travel propagate: ``open_map`` refusing the map is
    an ``RsApiError`` (-32602, field ``map``).

    Two cases this proof does not cover: a server that survives travel (a game-instance
    subsystem) would pass the marker check without ever going away, and a play-in-editor world's
    name carries a prefix the name check does not expect.

    Parameters
    ----------
    rs : Any
        An :class:`~rs_client.RsClient` connected to the CURRENT world's server.
    map_path : str
        The map, as ``open_map`` takes it.
    timeout_s : float
        How long to wait for the new world's server after the reply, in seconds. Default 60.
    poll_s : float
        The pause between polls, in seconds. Default 0.1.

    Returns
    -------
    OpenMapProof
        What was seen.

    Raises
    ------
    RuntimeError
        The old world could not be marked, or the new world answers under another name than the
        opened map's.
    TimeoutError
        No ready answer from a world without the marker within ``timeout_s``: the travel did not
        happen (the old world kept answering), the new world's server never came up, or an
        unmarked world answered but never reported ``world_ready``.
    """
    marker = f"rs_open_map_probe_{uuid.uuid4().hex[:12]}"
    settings = rs.find_actors(class_name_contains="WorldSettings")
    if not settings:
        raise RuntimeError("open_map_and_wait: the current world has no WorldSettings actor to mark")
    rs.set_actor_tags(settings[0], [marker], mode="merge")
    if not rs.find_actors(tag=marker):
        raise RuntimeError(f"open_map_and_wait: the marker tag {marker!r} did not stick on the old world")
    old_world_name = str(rs.get_world_status().get("world_name", ""))

    target = rs.open_map(map_path)                      # the reply: the travel is set, nothing more
    expected_name = target.rsplit("/", 1)[-1].split(".", 1)[0]
    t0 = time.monotonic()
    old_answers = unreachable = 0
    while time.monotonic() - t0 < timeout_s:
        try:
            marked = bool(rs.find_actors(tag=marker))
            status: Any = rs.get_world_status() if not marked else None   # a dict whenever not marked
        except RsError:
            unreachable += 1
            time.sleep(poll_s)
            continue
        if marked:
            old_answers += 1
        elif status.get("world_ready"):
            world_name = str(status.get("world_name", ""))
            if world_name != expected_name:
                raise RuntimeError(
                    f"open_map_and_wait: opened {target!r}, but the new world's server answers for "
                    f"world {world_name!r} (expected {expected_name!r})")
            return OpenMapProof(map=target, old_world_name=old_world_name, world_name=world_name,
                                marker=marker, old_answers=old_answers, unreachable=unreachable,
                                seconds=time.monotonic() - t0)
        time.sleep(poll_s)
    raise TimeoutError(
        f"open_map_and_wait: no answer from a new world within {timeout_s:.0f} s of opening {target!r} "
        f"({old_answers} poll(s) answered by the OLD world, still marked; {unreachable} unanswered)")


def decode_by_bom(raw: bytes) -> str:
    """Decode the text of a file RS wrote, choosing the encoding by its byte-order mark.

    UE's ``FFileHelper::SaveStringToFile`` (AutoDetect) writes UTF-16 LE with a BOM when the
    text has a non-ANSI character (an actor name, say) and plain bytes otherwise, so the
    encoding is read off the BOM; no BOM means UTF-8. Bytes that are not valid in the encoding
    the BOM (or its absence) selects raise the codec's ``UnicodeDecodeError``.

    Parameters
    ----------
    raw : bytes
        The file's bytes.

    Returns
    -------
    str
        The text, without the BOM.
    """
    if raw.startswith(b"\xef\xbb\xbf"):
        return raw[3:].decode("utf-8")
    if raw.startswith(b"\xff\xfe") or raw.startswith(b"\xfe\xff"):
        return raw.decode("utf-16")                     # the BOM selects the byte order
    return raw.decode("utf-8")


class SessionViewportError(ValueError, RsError):
    """A session's readable ``sensor_config.json`` files disagree on ``game_viewport``.

    A ``ValueError`` (what it always was) and an :class:`~rs_client.RsError`.
    """


def viewport_text(viewport: "dict | None") -> str:
    """``"1280x720"`` for a recorded game viewport; what None means, for none.

    Parameters
    ----------
    viewport : dict | None
        ``{"width": int, "height": int}`` as :func:`session_viewport` returns it, or None.

    Returns
    -------
    str
        ``"<width>x<height>"``, or a sentence saying no viewport was recorded.
    """
    if viewport is None:
        return "none (no game viewport, or recorded before configs carried one)"
    return f"{viewport['width']}x{viewport['height']}"


def session_viewport(session_dir: str) -> "dict | None":
    """Return the game viewport a session was rendered at, from its ``sensor_config.json`` files.

    Every sensor's config records ``game_viewport``: the size of its own world's game viewport,
    or null in a world with none (test worlds, commandlets, editor worlds). The game window's size
    changes what a sensor renders, cause unknown, so two captures compare pixel for
    pixel only at one size.

    Parameters
    ----------
    session_dir : str
        The session root; every ``sensor_config.json`` under it is read.

    Returns
    -------
    dict or None
        ``{"width": int, "height": int}`` when every config read records that size. None when
        every config read records null, or none was read. A config written before the key
        existed has none, and reads as null (old data is read; RS writes the key always).
        A config that cannot be read, is not a JSON object, or holds a ``game_viewport`` that is
        neither null nor ``{width, height}`` whole numbers is SKIPPED: a damaged file is the
        caller's to report (golden_output.py: a difference), not a reason to refuse the session.

    Raises
    ------
    SessionViewportError
        Two configs read disagree; the message names each value and one file holding it.
    """
    seen: "dict[str, tuple]" = {}   # the value as JSON -> (value, first file holding it)
    for dirpath, dirnames, names in os.walk(session_dir):
        dirnames.sort()             # the first file named for a value is the same every run
        if "sensor_config.json" not in names:
            continue
        path = os.path.join(dirpath, "sensor_config.json")
        rel = os.path.relpath(path, session_dir).replace(os.sep, "/")
        try:
            with open(path, "rb") as f:
                config = json.loads(decode_by_bom(f.read()))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError):
            continue                # damaged: skipped (see Returns)
        if not isinstance(config, dict):
            continue
        value = config.get("game_viewport")
        if value is not None:
            sides: list[Any] = [value.get(k) for k in ("width", "height")] if isinstance(value, dict) else []
            if (not isinstance(value, dict) or set(value) != {"width", "height"}
                    or not all(isinstance(v, (int, float)) and not isinstance(v, bool)
                               and float(v).is_integer() for v in sides)):
                continue            # not a value RS writes: skipped (see Returns)
            value = {"width": int(sides[0]), "height": int(sides[1])}
        seen.setdefault(json.dumps(value), (value, rel))
    if len(seen) > 1:
        raise SessionViewportError(
            "the session's sensor_config.json files disagree on game_viewport: "
            + "; ".join(f"{viewport_text(v)} in {rel}" for v, rel in seen.values()))
    return next(iter(seen.values()))[0] if seen else None
