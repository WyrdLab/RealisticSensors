"""Live smoke for the safety-floor changes. Needs a running UE game world
(PIE or `-game`) with the RS plugin. Run from WSL:

    python3 tests/manual/smoke_safety_floor.py [endpoint]

Covers: reachability, the attach name-collision guard (-32006), and the
console-exec gate. The exec gate's expected verdict depends on how the
server was launched:

  * bEnableConsoleExec=True AND a token set and supplied  -> exec allowed
  * anything else (the default: exec off)                 -> exec refused (-32013 exec_disabled)

Both are PASSes — the script reports which policy branch it observed rather
than assuming one. Set $RS_API_TOKEN to exercise the tokened path (the client
sends it automatically; see RsClient(token=...)).
"""
from __future__ import annotations

import sys

from pathlib import Path

# THIS checkout's rs_client, never a stale install from another project (AGENTS.md).
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from rs_client import RsApiError, RsClient, default_endpoint  # noqa: E402


def _pick_host(rs: RsClient):
    """First actor that can take a scene component. WorldSettings and other
    rootless actors reject attach with -32006 for reasons unrelated to the
    collision guard, so filter to a StaticMeshActor (always present in a level)."""
    for cls in ("StaticMeshActor", "Pawn", "Character"):
        cands = rs.find_actors(class_name_contains=cls)
        if cands:
            return cands[0]
    raise SystemExit("no attachable host actor found (StaticMeshActor/Pawn/Character)")


def main() -> int:
    endpoint = sys.argv[1] if len(sys.argv) > 1 else default_endpoint()
    print(f"endpoint: {endpoint}")
    rs = RsClient.connect(endpoint, timeout_s=15)

    actors = rs.find_actors()
    print(f"PASS reachability: {len(actors)} actors")
    host = _pick_host(rs)
    print(f"       host: {host.name} ({host.class_name})")

    cam = rs.attach_sensor(host, "SceneCaptureSensor", name="SmokeCam")
    print(f"PASS first attach: {cam.sensor_id}")
    try:
        rs.attach_sensor(host, "SceneCaptureSensor", name="SmokeCam")
        print("FAIL collision guard: second attach with same name did not raise")
        return 1
    except RsApiError as e:
        if e.code != -32006:
            print(f"FAIL collision guard: expected -32006, got {e.code}: {e.message}")
            return 1
        print(f"PASS collision guard: {e}")
    finally:
        rs.detach_sensor(cam)

    # Exec gate: either branch is a correct outcome; report which one. The command is a console
    # variable's name, which every engine handles (it prints the value); `stat unit` is not handled
    # without a viewport client or STATS, and an unhandled command is -32603 command_not_handled.
    try:
        result = rs.exec_console_command("rs.Export.Threads")
        print(f"PASS exec gate (allowed on this config): {result['command']!r} handled")
    except RsApiError as e:
        if e.code == -32013 and (e.data or {}).get("reason") == "exec_disabled":
            print(f"PASS exec gate (refused — exec off, or no token): {e.message}")
        else:
            print(f"FAIL exec gate: unexpected error {e.code}: {e.message}")
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
