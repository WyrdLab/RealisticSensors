"""
hello_rs.py — minimal end-to-end demo of rs_client.

Connects to a running RS HTTP server, finds a PAS-spawned drone (or any
actor matching "UnrealRobot"), attaches a SceneCaptureSensor, runs a
short recording, then disconnects.

Run this against a UE process that has:
  - RealisticSensors plugin loaded (HTTP server on port 8991)
  - Any host (PAS, etc.) that has spawned an actor with class containing
    "UnrealRobot" in the world

Usage::

    python hello_rs.py
"""

import logging
import time

import sys
from pathlib import Path

# THIS checkout's rs_client, never a stale install from another project (AGENTS.md).
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from rs_client import RsClient, RsError  # noqa: E402


def main() -> int:
    logging.basicConfig(level=logging.INFO, format="%(asctime)s [%(levelname)s] %(message)s")
    log = logging.getLogger("hello_rs")

    with RsClient.connect("localhost:8991") as rs:
        try:
            drone = rs.find_actor(class_name_contains="UnrealRobot")
        except RsError as e:
            log.error("Couldn't find a drone: %s. Is the host (PAS) running and has it spawned a drone yet?", e)
            return 1

        log.info("found actor %s (class %s)", drone.actor_id, drone.class_name)

        sensor = rs.attach_sensor(
            drone,
            type_name="SceneCaptureSensor",
            name="HelloRsRgb",
            relative_location=(0.0, 0.0, -10.0),
            relative_rotation_pyr_deg=(-90.0, 0.0, 0.0),
        )
        log.info("attached sensor %s (initialized=%s)", sensor.sensor_id, sensor.is_initialized)

        log.info("listing all sensors: %s", rs.list_sensors())

        with rs.recording(
            session_name="HelloRs",
            timestep_seconds=0.1,
            force=True,    # take over any auto-started session
            fresh=True,    # replace the last run's HelloRs folder: a start without it into a used folder is refused
        ) as session:
            log.info("recording session %s → %s", session.session_id, session.output_path)
            time.sleep(3)
        log.info("session stopped")

        rs.detach_sensor(sensor)
        log.info("detached sensor")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
