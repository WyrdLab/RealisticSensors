"""Showcase-level smoke test for the RS Python client.

The Showcase level has two cylinders tagged 'rs_client_target' and a
BP_TestSensor that auto-starts a "SensorSystem" recording at BeginPlay.

This test exercises both control paths in one run:

  Cylinder1 → world-subsystem path
              We attach a SceneCaptureSensor in 'World' mode, take over the
              auto-started SensorSystem session via force=True, capture a few
              seconds under our own session, then restart the original session
              using the previous_session info that start_recording returned.

  Cylinder2 → group-controller path
              We call attach_controller to create a USensorController on the
              actor and attach a SceneCaptureSensor in 'Group' mode bound to
              that controller (via ensure_controller=True). This path is
              independent of the world subsystem — it captures whether or not
              a recording session is active.
"""

import os
import time
import sys
from pathlib import Path

# THIS checkout's rs_client, never a stale install from another project (AGENTS.md).
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from rs_client import RsClient  # noqa: E402

with RsClient.connect(os.environ.get("RS_RPC_HOST", "localhost:8991")) as rs:
    targets = rs.find_actors(tag="rs_client_target")
    if len(targets) < 2:
        # Fall back to label match so the script still runs on legacy levels.
        targets = rs.find_actors(label_contains="CylinderAPI")
    assert len(targets) >= 2, "Showcase needs at least two cylinder targets"

    cyl1, cyl2 = targets[0], targets[1]
    for c in (cyl1, cyl2):
        print(f"target: {c.name} ({c.class_name}) label={c.label}")

    # ------------------------------------------------------------------
    # Path A — Cylinder1 via the world subsystem
    # ------------------------------------------------------------------
    cam_world = rs.attach_sensor(
        cyl1,
        type_name="SceneCaptureSensor",
        name="WorldCam",
        relative_location=(0.0, 0.0, 200.0),
        relative_rotation_pyr_deg=(-90.0, 0.0, 0.0),
        control_mode="World",
    )
    print(f"world-mode attached: {cam_world.sensor_id}, initialized={cam_world.is_initialized}")

    # ------------------------------------------------------------------
    # Path B — Cylinder2 via a group controller (independent of WS state)
    # ------------------------------------------------------------------
    # output_path acts as a root for the controller (no session_name layer
    # exists for Group mode), so we fold the grouping name into the path
    # itself to keep group output under Saved/RealisticSensors/, parallel
    # to where the world subsystem writes.
    ctrl = rs.attach_controller(
        cyl2,
        "ShowcaseGroupCtl",
        tick_policy="FixedInterval",
        capture_rate_hz=10.0,
        output_path="RealisticSensors/RsShowcaseGroup",
        auto_start=True,
    )
    print(f"controller attached: actor={ctrl.actor_id}, "
          f"capturing={ctrl.is_capturing}, tick_policy={ctrl.tick_policy}, "
          f"rate={ctrl.capture_rate_hz}")

    cam_group = rs.attach_sensor(
        cyl2,
        type_name="SceneCaptureSensor",
        name="GroupCam",
        relative_location=(0.0, 0.0, 200.0),
        relative_rotation_pyr_deg=(-90.0, 0.0, 0.0),
        control_mode="Group",
        ensure_controller=True,
    )
    print(f"group-mode attached: {cam_group.sensor_id}, initialized={cam_group.is_initialized}")

    print("sensors in world:", [s.sensor_id for s in rs.list_sensors()])

    # ------------------------------------------------------------------
    # Recording: explicit-restart pattern
    # ------------------------------------------------------------------
    # The level's BP_TestSensor auto-starts its own "SensorSystem" session at
    # BeginPlay, and we race it. Measured 2026-08-13: on a run where
    # we won the race, our RsShowcase session started and the level's session
    # displaced it 1 ms later — "Stopped recording - 0 frames captured" — and
    # stop_recording then failed with -32005 before any assertion ran. Wait for
    # the auto-session, then take it over with force=True; that is the ordering
    # every healthy run has taken.
    for _ in range(100):
        status_before = rs.get_recording_status()
        if status_before.is_recording:
            break
        time.sleep(0.2)
    print(f"recording status before: is_recording={status_before.is_recording}, "
          f"session_id={status_before.session_id}")
    if not status_before.is_recording:
        print("  WARNING: the level's auto-session never started; ours may be "
              "displaced mid-capture (see the comment above)")

    # fresh=True: the server empties this session's folder before it starts, so
    # every file the gate below counts is THIS run's. Without it a broken run
    # inherited the previous good run's files under the same names and the gate
    # read them as its own output — measured 2026-08-13: a run with 25 "Face
    # readbacks disagree" warnings still counted 127 cube files and passed.
    # An mtime anchor stood here until the server could clear the
    # folder itself.
    session = rs.start_recording(
        session_name="RsShowcase",
        timestep_seconds=0.1,
        force=True,
        fresh=True,
    )
    print(f"recording → {session.output_path}"
          f"{' (cleared an earlier run first)' if session.cleared_existing else ''}")
    if session.previous is not None:
        p = session.previous
        print(f"  took over previous: id={p.session_id}, mode={p.mode}, "
              f"timestep={p.timestep_seconds}, frames={p.frames_captured}")

    time.sleep(3)
    # The cleanup below runs whatever the stop does: stop_recording RAISES on a session that
    # lost files (RsExportsSkippedError, RS ADR-0041 — the recording is stopped by then), and a
    # raise here used to skip the session restore and leave both sensors attached.
    try:
        rs.stop_recording(session)
        print("recording stopped")
    finally:
        try:
            # Restart the original SensorSystem session if there was one. We pass
            # session_name + output_root (NOT output_path) — output_path is the
            # resolved on-disk path and would cause the server to double-nest.
            # fresh=True: that folder may hold frames the original session wrote before this script took it
            # over, and a start without fresh into a folder that holds frames is refused (session_folder_in_use).
            # The restart replaces them, as the map's own recording does at every start. Its landscape_grass and
            # backlog_policy go back too, as the schema's previous_session says ("none", no landscape grass, is not
            # a value start_recording takes: left out then; an older server's missing record restores the defaults).
            if session.previous is not None and session.previous.session_name:
                p = session.previous
                restored = rs.start_recording(
                    session_name=p.session_name,
                    mode=p.mode or "FixedTimestep",
                    timestep_seconds=p.timestep_seconds or 0.033,
                    output_path=p.output_root_wire,
                    force=False,
                    fresh=True,
                    landscape_grass=p.landscape_grass if p.landscape_grass in ("engine", "deterministic") else None,
                    backlog_policy=p.backlog_policy or "wait",
                )
                print(f"restored prior session → {restored.output_path}")
                # Leave it running; the level's BP_TestSensor will keep using it.
        finally:
            rs.detach_sensor(cam_world)
            rs.detach_sensor(cam_group)
    print("done")

# ---------------------------------------------------------------------------
# Assertions — added after a run where this script exited 0 while the
# cube sensor wrote 1 file for the whole session. Exit 0 must mean "captured",
# not "the RPC calls didn't throw".
# ---------------------------------------------------------------------------
failures = []
root = session.output_path          # .../Saved/RealisticSensors/RsShowcase
bp_root = os.path.join(root, "BP_TestSensor")


def fresh_files(directory):
    """Files under `directory` — all of them THIS run's (the session started fresh)."""
    return [os.path.join(base, f) for base, _, names in os.walk(directory) for f in names]


# 1. Every sensor the level instantiates must have produced output files.
MIN_FILES_PER_SENSOR = 5
sensor_dirs = sorted(d for d in os.listdir(bp_root)
                     if os.path.isdir(os.path.join(bp_root, d)))
assert sensor_dirs, f"no sensor output at all under {bp_root}"
for d in sensor_dirs:
    n = len(fresh_files(os.path.join(bp_root, d)))
    print(f"  {d:<28} {n} files")
    if n < MIN_FILES_PER_SENSOR:
        failures.append(f"{d}: {n} files (< {MIN_FILES_PER_SENSOR}) — "
                        f"a sensor that runs but writes ~nothing is the frame-pairing (ADR-0025) defect signature")

# 2. Non-degenerate pixels, by size floor (D5): a healthy 640x480 frame here is
#    ~300 KB; an all-black/transparent PNG compresses to a few KB.
MIN_PNG_BYTES = 20_000
for sensor, sub in (("SceneCaptureSensor", "rgb"), ("SceneCaptureCubeSensor", None)):
    sdir = os.path.join(bp_root, sensor, sub) if sub else os.path.join(bp_root, sensor)
    pngs = sorted(p for p in fresh_files(sdir) if p.endswith(".png"))
    if pngs:
        biggest = max(os.path.getsize(p) for p in pngs)
        print(f"  {sensor}: {len(pngs)} png(s), largest {biggest} B")
        if biggest < MIN_PNG_BYTES:
            failures.append(f"{sensor}: largest PNG {biggest} B < {MIN_PNG_BYTES} — "
                            f"degenerate frames (black/transparent?)")
    elif sensor == "SceneCaptureCubeSensor":
        failures.append("SceneCaptureCubeSensor: no PNGs at all")

# 3. Frame coverage RELATIVE to a healthy sensor in the same run (assert
#    relationships, not absolutes). A frame-desynced cube exports exactly ONE
#    frame however long the run is: 6 face PNGs + metadata + sensor_config = 8
#    files, which clears any small absolute floor. Measured 2026-08-13 — a run
#    with 44 "Face readbacks disagree" warnings produced exactly that and passed
#    checks 1 and 2. Compare against the plain RGB sensor's frame count instead,
#    which is run-length independent.
rgb_frames = len([p for p in fresh_files(os.path.join(bp_root, "SceneCaptureSensor", "rgb"))
                  if p.endswith(".png")])
cube_frames = len([p for p in fresh_files(os.path.join(bp_root, "SceneCaptureCubeSensor"))
                   if p.endswith(".png")]) // 6
print(f"  frames this run: rgb={rgb_frames} cube={cube_frames}")
if rgb_frames >= 4 and cube_frames < 0.5 * rgb_frames:
    failures.append(f"SceneCaptureCubeSensor: {cube_frames} frame(s) against {rgb_frames} "
                    f"rgb frame(s) in the same run — the frame-pairing (ADR-0025) desync signature")

if failures:
    print("SHOWCASE GATE FAILED:", *["  - " + f for f in failures], sep="\n")
    sys.exit(1)
print("SHOWCASE GATE PASSED")
