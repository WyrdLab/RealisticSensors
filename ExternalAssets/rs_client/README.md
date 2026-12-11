# rs_client

Small synchronous Python client for the **RealisticSensors HTTP+JSON-RPC API**. Drives RS sensors on actors hosted by any UE project (ProjectAirSim, standalone, future Gazebo bridges) — all that's needed is the RS plugin running with `bEnableHttpServer=true` (the default).

Stdlib-only: `import rs_client` needs no third-party package. Python ≥ 3.11 (UE 5.8's embedded Python).

## Install

Into a venv of your own (never a shared Python: another checkout may own its `rs_client`):

```bash
pip install "rs_client @ git+<RealisticSensors repository URL>@<commit>#subdirectory=ExternalAssets/rs_client"
```

Pin a commit: `rs_client` versions with the RS plugin. An installed wheel holds the client, the harness
and the schema copy, not the stages: `find_stage` needs a checkout, `$RS_STAGES_DIR`, or `base=`.
From a checkout, put `ExternalAssets/rs_client` on `PYTHONPATH` instead, so edits to `rs_client/core.py`
apply at once. Version: `rs_client.__version__`.

## Hello world

The shortest end-to-end script that records sensor data:

```python
from rs_client import RsClient
import time

with RsClient.connect("localhost:8991") as rs:
    drone = rs.find_actor(class_name_contains="UnrealRobot")
    cam = rs.attach_sensor(
        drone, "SceneCaptureSensor",
        relative_location=(0, 0, -10),
        relative_rotation_pyr_deg=(-90, 0, 0),
    )
    with rs.recording(output_path="RsClientHello", timestep_seconds=0.1):
        time.sleep(3)
```

After this runs, look in `<your-project>/Saved/RealisticSensors/RsClientHello/<actor>/<sensor>/` for the captured frames + per-frame metadata.

## Method reference

The seven RPCs map 1:1 to schema entries in
`RealisticSensors/Schema/rs_api.schema.json`:

| Python | JSON-RPC method | Purpose |
|---|---|---|
| `find_actor(name=..., class_name_contains=..., tag=...)` | `find_actor` | First actor matching one of the criteria |
| `attach_sensor(actor, type_name, ...)` | `attach_sensor` | Instantiate sensor, attach to actor, register |
| `configure_sensor(sensor, config)` | `configure_sensor` | Apply UPROPERTY values via reflection |
| `detach_sensor(sensor)` | `detach_sensor` | Destroy + unregister; idempotent |
| `list_sensors(actor=None)` | `list_sensors` | Enumerate sensors (globally or per-actor) |
| `start_recording(...)` | `start_recording` | Begin a `USensorWorldSubsystem` session; `landscape_grass="deterministic"` makes landscape grass a function of the sensor poses (RS ADR-0036; the reply's `landscape_grass` is the session record — `"none"` without landscape grass); `backlog_policy="drop"` keeps the capture rate when a sensor falls behind, dropping whole frames and counting them (`"wait"`, the default, slows the capture instead; the plugin README, "Falling behind: wait or drop"); a start into a session folder that already holds frames is refused (`RsApiError` -32602, `session_folder_in_use`) unless `fresh=True` (needs a `session_name`), which deletes that recording first: one folder holds one recording, and the plugin never picks another folder (RS ADR-0054); every session numbers its frames from 0 (there is no `start_frame_number`: the server refuses it as an unknown parameter) |
| `stop_recording(session=None)` | `stop_recording` | End the active session |
| `capture()` | `capture` | Take one co-registered frame across every World-mode sensor (Manual session) |
| `set_pose(actor, pose)` | `set_actor_transform` | Teleport an actor; raises on `moved=false` (the reach-within-tolerance check lives in `capture_along`) |
| `capture_along(actor, poses, ...)` | `set_actor_transform` + `capture` | Step through waypoints, one verified capture each |
| `set_actor_target(actor, pose, speed_cm_s=, tolerance_cm=)` | `set_actor_target` | Command an `IRSControllableActor` toward a pose (interpolated, not a teleport); returns the target's `target_seq` |
| `get_movement_state(actor)` | `get_movement_state` | `MovementState`: has_target, reached, target_seq, current/target pose, velocity |
| `wait_until_reached(actor, seq, timeout_s)` | `get_movement_state` (polled) | Block until that target is reached; `TimeoutError`, or `RsTargetLostError` once a newer target replaced it or the actor cancelled it (a teleport) |
| `lerp_poses(keys, n)` | — (pure) | Resample key poses into `n` waypoints spaced evenly by distance |
| `recording(...)` (context manager) | start + stop | Pythonic wrapper around the start/stop pair |
| `set_context(values, clear=False)` | `set_context` | Declare context values (RS ADR-0047): strings held until changed or removed, written into every `TrackedActors` frame as `properties.rs.context`; `None` or `""` removes a key, all or nothing; returns every held key as `{key: ContextEntry(value, owner)}` |
| `get_context()` | `get_context` | Every held context key with its value and owner (`"store"`, or the `ARsContextKey` actor's id), sorted by key |

The `config` dict supports flat UPROPERTY paths and nested struct paths
(e.g. `"Config.AmbientTemperature_C"`), asset references by path, and whole
arrays: a list value replaces a `TArray` property, struct elements given as
dicts keyed by member name — e.g. `"Outputs": [{"bEnabled": True,
"Subfolder": "events", "OutputType": "EventsBinary"}]` to choose a DVS's
outputs, or `"CommonSettings.Sinks": ["files"]`. It is all or nothing per
path: one element that cannot be applied (a member of the wrong JSON type
included) puts the path in `skipped` and leaves the array as it was. Set
arrays in `attach_sensor`'s config: on an initialized sensor
`configure_sensor` skips an array path. Indexed paths
(`"Outputs[1].bEnabled"`) are not supported: send the whole list.

## Declared context

Context values are strings you declare and the recording writes into every `TrackedActors` frame, as
`properties.rs.context` (RS ADR-0047): which trial a frame belongs to, a warm-up stretch. A value holds until
you change or remove it, survives a stop and a start of recording, and is cleared by `open_map`.

```python
from rs_client import RsClient

with RsClient.connect() as rs:
    rs.set_context({"trial": "t07", "phase": "warmup"})
    with rs.recording(output_path="Trials", timestep_seconds=0.1):
        ...
        rs.set_context({"phase": None})            # None or "" removes a key
        ...
    held = rs.get_context()
    print(held["trial"])                           # ContextEntry(value='t07', owner='store')
```

Both methods return every held key, sorted, as `{key: ContextEntry(value, owner)}`. `owner` is `"store"` for a
key set here or from a Blueprint, else the id of the render_api key actor (`ARsContextKey`) that holds it; such
a key's `value` is `""` when its actor has nothing to write at the moment. `set_context(values, clear=True)`
empties the store's keys first; keys the render_api actors hold stay.

A value set before a frame's `TrackedActors` record is built is in that frame. A key is 1–64 characters of
`A-Z a-z 0-9 _ -`; a value is a string of 1–1024 characters with no NUL character or lone surrogate.

- Two keys in one call that differ only in case (`"trial"` and `"Trial"`) raise `ValueError` before anything
  is sent: the server's JSON reader matches keys ignoring case and would see only one of them.
- A call the server refuses changes nothing and raises `RsApiError` with code -32602 and
  `data["reason"] == "context_refused"`; `data["refusals"]` holds one line per refused key, `"'<key>': <why>"`
  (a value that is not a string or `None`, a bad key or value, a key that differs only in case from a held one,
  a key a render_api actor holds).

## Stage harness

The showcase-staircase harness (`StageRunner`, its sampling and report helpers, the stage
loader) is not part of `rs_client`: it lives with the stages in the RealisticSensors testbed,
as the `rs_stages` package in its `stages/` folder (`stages/README.md` there has the example).
What stays here is general: `rs_client.testing` holds the session helpers any caller can use
(`wait_for_world_ready`, `open_map_and_wait`, `session_viewport`).

## Errors

Every error rs_client raises is an `RsError`. The server's refusals raise `RsApiError`, which
carries the JSON-RPC `code`, `message` and `data`; `data` is the server's `error.data`:
`reason` (a word to branch on), `field` (the params path of the value at fault, when one is),
and any keys that reason carries (the schema's `definitions.error_data` lists them all). An
unreachable server raises `RsTransportError`, which is an `RsError` but not an `RsApiError`.

```python
from rs_client import RsClient, RsApiError

with RsClient.connect() as rs:
    try:
        rs.configure_sensor(seg, {"ImageWidth": 32})
    except RsApiError as e:
        print(e.code, e.data)   # -32011 {'reason': 'session_fixed', 'field': 'config.ImageWidth', ...}
```

The error codes map to the schema's reserved range:

| Code | Meaning |
|---|---|
| -32001 | Actor not found |
| -32002 | Sensor not found |
| -32003 | Sensor type not registered |
| -32004 | Property path invalid |
| -32005 | Recording session conflict |
| -32006 | Sensor attach failed |
| -32007 | Thermal registry empty |
| -32008 | Thermal level owned elsewhere |
| -32009 | Actor not controllable |
| -32010 | Thermal clock owned elsewhere (an outside owner holds the time of day) |
| -32011 | Session fixed (a session-fixed field of a sensor a running session records) |
| -32600 / -32601 / -32602 / -32603 / -32700 | Standard JSON-RPC errors |

## Server-side requirements

The RS plugin must be loaded in the running UE project, with
`bEnableHttpServer=true` (the default) and a working network port at the
configured `HttpPort` (default `8991`). The server starts at world begin
play and stops at world end play.

## From WSL to an engine on Windows

To Windows, WSL is another machine, so a WSL client cannot reach the engine's default loopback bind. The relay
gets there with no firewall rule and no admin step: it starts a small Windows PowerShell program through WSL
interop, which talks to the engine over Windows' `127.0.0.1`, and gives you an address in WSL to use instead.

```bash
python -m rs_client.relay serve --port 8991     # prints 127.0.0.1:<port>; runs until Ctrl+C
```

```python
from rs_client import RsClient
from rs_client.relay import start_relay

with start_relay(8991) as relay, RsClient.connect(relay.endpoint) as rs:
    print(rs.get_recording_status())
```

It starts in about a second. Measured against a real engine (300 calls each, 2026-11-06), a call took a median
41.6 ms through it and 44.7 ms over the network path: the time is the engine's own. Only `POST /rpc` goes through, with the headers
the engine checks passed on as sent, so its token and refusals still apply. The stage runner
(`scripts/run_stage_headless.sh`) uses the relay by default in WSL; `RS_RPC_TRANSPORT=tcp` uses the network path
instead (the engine listens on every interface, and WSL needs a firewall rule: `scripts/enable_wsl_rpc.ps1`).
WSL's mirrored networking (`networkingMode=mirrored` in `.wslconfig`) is another way round; it changes networking
for the whole machine.
