"""Live smoke for the schema truth-up (run against a running UE world with the
RS API server enabled; see smoke_safety_floor.py's header for launch notes).
Covers what offline tests cannot: describe truthfulness, id echo, notification
204, batch -32600, stop_recording session_id guard, configure_sensor -32004.
Usage: python smoke_schema_contract.py [http://localhost:8991]"""
from __future__ import annotations

import json
import pathlib
import sys
import urllib.request

ENDPOINT = (sys.argv[1] if len(sys.argv) > 1 else "http://localhost:8991").rstrip("/") + "/rpc"
# parents[4]: manual -> tests -> rs_client -> ExternalAssets -> plugin root.
_SCHEMA = pathlib.Path(__file__).resolve().parents[4] / "Schema" / "rs_api.schema.json"

checks: dict[str, bool] = {}
# No proxy, as rs_client's own opener (core.py): a proxy variable must not route a call to RS through another host.
_OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def post_raw(payload: str) -> tuple[int, dict | None]:
    req = urllib.request.Request(ENDPOINT, payload.encode("utf-8"),
                                 {"Content-Type": "application/json"})
    try:
        with _OPENER.open(req, timeout=30) as resp:
            body = resp.read()
            return resp.status, (json.loads(body) if body else None)
    except urllib.error.HTTPError as e:  # 4xx still carries a JSON-RPC body sometimes
        body = e.read()
        return e.code, (json.loads(body) if body else None)


def rpc(method: str, params: dict | None = None, id_value=1):
    env: dict = {"jsonrpc": "2.0", "method": method, "params": params or {}}
    if id_value is not None:
        env["id"] = id_value
    return post_raw(json.dumps(env))


# 1. describe: version + methods match the schema file on disk
schema = json.loads(_SCHEMA.read_text(encoding="utf-8"))
_, desc = rpc("describe")
checks["describe_version"] = desc["result"]["schema_version"] == schema["version"]
checks["describe_methods_match_schema"] = (
    sorted(desc["result"]["methods"]) == sorted(schema["methods"].keys()))
checks["describe_fields"] = all(
    k in desc["result"] for k in ("build_config", "world_name", "net_mode"))

# 2. string id echoed verbatim
_, r = rpc("describe", id_value="abc-123")
checks["string_id_echo"] = r["id"] == "abc-123"

# 3. large numeric id survives (2^40 is exact in doubles)
_, r = rpc("describe", id_value=2**40)
checks["large_id_echo"] = r["id"] == 2**40

# 4. notification -> 204, empty body
status, body = rpc("rescan_world", id_value=None)
checks["notification_204"] = status == 204 and body is None

# 5. batch -> -32600
status, r = post_raw(json.dumps([{"jsonrpc": "2.0", "id": 1, "method": "describe"}]))
checks["batch_32600"] = r is not None and r.get("error", {}).get("code") == -32600

# 6. stop_recording session guard
# The Showcase world auto-starts a recording at BeginPlay, so take over with
# force=true. When a session WAS active, the takeover must report
# previous_session (schema: start_recording.returns.previous_session).
_, pre = rpc("get_recording_status")
was_recording = pre["result"].get("is_recording") is True
# fresh: the fixed name's folder holds the last run's frames, and a start without fresh into it is refused
# (session_folder_in_use).
_, r = rpc("start_recording",
           {"session_name": "SchemaSmoke", "mode": "Manual", "force": True, "fresh": True})
checks["start_ok"] = "result" in r
if was_recording:
    checks["takeover_reports_previous_session"] = (
        "previous_session" in r.get("result", {}))
_, r = rpc("stop_recording", {"session_id": "WRONG-SESSION"})
checks["stop_wrong_session_32005"] = r.get("error", {}).get("code") == -32005
_, r = rpc("get_recording_status")
checks["still_recording_after_wrong_stop"] = r["result"].get("is_recording") is True
_, r = rpc("stop_recording", {"session_id": "SchemaSmoke"})
checks["stop_right_session_ok"] = "result" in r

# 7. configure_sensor total rejection -> -32004 (bogus property on any sensor)
_, sensors = rpc("list_sensors")
sensor_list = sensors["result"]["sensors"]
if sensor_list:
    sid = sensor_list[0]["sensor_id"]
    _, r = rpc("configure_sensor", {"sensor_id": sid,
                                    "config": {"No.Such.Property.Path": 1.0}})
    checks["configure_total_reject_32004"] = r.get("error", {}).get("code") == -32004
else:
    checks["configure_total_reject_32004_SKIPPED_no_sensors"] = True

ok = all(checks.values())
print(json.dumps({"pass": ok, "checks": checks}, indent=1))
sys.exit(0 if ok else 1)
