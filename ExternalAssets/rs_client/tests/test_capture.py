"""Pure, engine-free tests for synchronized capture (rs_client.core's section comment above Pose).

Everything here runs against the `stub_server` fixture or against nothing at
all: waypoint arithmetic, pose verification, CaptureResult construction and
PayloadRef resolution. The wire-crossing exercise — N calls produce exactly N
frames per sensor — lives in the testbed's stages/tests/live/test_capture_manual.py
and needs a live UE.
"""
from __future__ import annotations

import json
import pathlib

import pytest

from rs_client import (
    CaptureResult, PayloadRef, Pose, RsCaptureError, RsClient, RsPoseError,
    lerp_poses, wslpath_from_windows,
)

ZERO_ROT = (0.0, 0.0, 0.0)


def _pose(x=0.0, y=0.0, z=0.0, rot=ZERO_ROT) -> Pose:
    return Pose(location=(x, y, z), rotation_pyr_deg=rot)


# ---------------------------------------------------------------------------
# lerp_poses
# ---------------------------------------------------------------------------

def test_lerp_n1_returns_first_key():
    out = lerp_poses([_pose(0), _pose(100)], 1)
    assert len(out) == 1
    assert out[0].location == (0.0, 0.0, 0.0)


def test_lerp_two_keys_n3_hits_the_midpoint():
    out = lerp_poses([_pose(0), _pose(100)], 3)
    assert [p.location[0] for p in out] == [0.0, 50.0, 100.0]


def test_lerp_spaces_by_distance_not_by_key_index():
    # Unequal segments: 0->100 (100 cm) then 100->400 (300 cm). Even spacing by
    # DISTANCE puts one sample on the short leg and three on the long one.
    keys = [_pose(0), _pose(100), _pose(400)]
    out = lerp_poses(keys, 5)
    assert [p.location[0] for p in out] == [0.0, 100.0, 200.0, 300.0, 400.0]


def test_lerp_yaw_takes_the_short_way_round():
    keys = [_pose(rot=(0.0, 170.0, 0.0)), _pose(rot=(0.0, -170.0, 0.0))]
    mid_yaw = lerp_poses(keys, 3)[1].rotation_pyr_deg[1]
    assert abs(abs(mid_yaw) - 180.0) < 1e-9, mid_yaw   # +/-180, never 0


def test_lerp_single_key_repeats_it():
    out = lerp_poses([_pose(7, 8, 9)], 4)
    assert len(out) == 4
    assert all(p.location == (7.0, 8.0, 9.0) for p in out)


def test_lerp_zero_length_polyline_still_interpolates_rotation():
    # Every key at the same location — a pure rotation sweep. Distance-based
    # spacing would divide by zero; the fallback distributes by segment index.
    keys = [_pose(rot=(0.0, 0.0, 0.0)), _pose(rot=(0.0, 90.0, 0.0))]
    out = lerp_poses(keys, 3)
    assert [round(p.rotation_pyr_deg[1], 6) for p in out] == [0.0, 45.0, 90.0]


@pytest.mark.parametrize("keys,n", [([_pose(0), _pose(1)], 0), ([], 3), ([], 1)])
def test_lerp_rejects_bad_input(keys, n):
    with pytest.raises(ValueError):
        lerp_poses(keys, n)


# ---------------------------------------------------------------------------
# set_pose
# ---------------------------------------------------------------------------

def test_set_pose_raises_when_the_server_says_not_moved(stub_server):
    # The stationary-flight incident: set_actor_transform "succeeds" on a
    # Static-mobility actor and only `moved` says otherwise.
    stub_server.behavior = "ok"
    stub_server.result = {
        "actor_id": "Cam", "moved": False,
        "location": [0.0, 0.0, 0.0], "rotation_pyr": [0.0, 0.0, 0.0],
    }
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsPoseError) as ei:
        rs.set_pose("Cam", _pose(100, 0, 0))
    assert ei.value.moved is False
    assert ei.value.requested.location == (100.0, 0.0, 0.0)
    assert ei.value.actual.location == (0.0, 0.0, 0.0)


def test_set_pose_returns_the_actual_pose_not_the_requested_one(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = {
        "actor_id": "Cam", "moved": True,
        "location": [100.0, 0.0, 12.5], "rotation_pyr": [-5.0, 90.0, 0.0],
    }
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    actual = rs.set_pose("Cam", _pose(100, 0, 0))
    assert actual.location == (100.0, 0.0, 12.5)
    assert actual.rotation_pyr_deg == (-5.0, 90.0, 0.0)


# ---------------------------------------------------------------------------
# capture
# ---------------------------------------------------------------------------

def _sensor_reply(sensor_id="Pawn::CapRGB", frame=3, captured=True,
                  type_name="SceneCaptureSensor", on_disk=True, omit_on_disk=False):
    reply = {
        "sensor_id": sensor_id,
        "type_name": type_name,
        "captured": captured,
        "on_disk": on_disk,
        "host_actor_id": "Pawn",
        "location": [10.0, 20.0, 30.0],
        "rotation_pyr": [-5.0, 90.0, 0.0],
        "export_path": "D:\\x\\y",
        "metadata_path": "D:\\x\\y\\metadata\\%06d.json" % frame,
    }
    if omit_on_disk:
        del reply["on_disk"]
    return reply


def _capture_reply(sensors, frame=3, flushed=True, session="sess-1"):
    return {"frame": frame, "session_id": session,
            "exports_flushed": flushed, "sensors": sensors}


def test_capture_builds_a_result(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = _capture_reply(
        [_sensor_reply("Pawn::CapRGB"), _sensor_reply("Pawn::CapThermal",
                                                      type_name="ThermalSensor")])
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    res = rs.capture()

    assert isinstance(res, CaptureResult)
    assert res.frame_number == 3
    assert res.session_id == "sess-1"
    assert set(res.records) == {"Pawn::CapRGB", "Pawn::CapThermal"}

    rec = res.records["Pawn::CapThermal"]
    assert rec.type_name == "ThermalSensor"
    assert rec.frame_number == 3
    assert rec.pose == Pose(location=(10.0, 20.0, 30.0), rotation_pyr_deg=(-5.0, 90.0, 0.0))

    # Path translation is environment-dependent (pass-through off WSL), so assert
    # through the same function the client uses rather than a hard-coded /mnt/d.
    expected = pathlib.Path(wslpath_from_windows("D:\\x\\y\\metadata\\000003.json"))
    assert rec.path == expected
    assert rec.path == rec.payload.path
    assert rec.payload.export_path == pathlib.Path(wslpath_from_windows("D:\\x\\y"))


@pytest.mark.parametrize("reply,fragment", [
    (_capture_reply([]), "no sensors"),
    (_capture_reply([_sensor_reply("Pawn::CapRGB"),
                     _sensor_reply("Pawn::CapThermal", captured=False)]), "skipped"),
    (_capture_reply([_sensor_reply("Pawn::CapRGB")], flushed=False), "flush"),
    # Took the frame, never exported it: `captured` is true and only `on_disk`
    # says otherwise — the message must name which sensor.
    (_capture_reply([_sensor_reply("Pawn::CapRGB"),
                     _sensor_reply("Pawn::CapThermal", on_disk=False)]),
     "Pawn::CapThermal"),
    # Key absent (a server too old to vouch for the file). Absence must fail,
    # not pass — .get("on_disk", False), never .get("on_disk", True).
    (_capture_reply([_sensor_reply("Pawn::CapRGB", omit_on_disk=True)]),
     "not on disk"),
])
def test_capture_raises_when_the_frame_is_not_whole(stub_server, reply, fragment):
    stub_server.behavior = "ok"
    stub_server.result = reply
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsCaptureError) as ei:
        rs.capture()
    assert fragment in str(ei.value)
    assert ei.value.result == reply     # raw server result kept for inspection


def test_capture_without_a_file_sink_returns_a_frame_that_is_not_on_disk(stub_server):
    # A world whose sink list has no "files": every sensor took the frame, none of it is on disk.
    reply = _capture_reply([_sensor_reply("Pawn::CapRGB", on_disk=False),
                            _sensor_reply("Pawn::CapThermal", omit_on_disk=True)])
    stub_server.behavior = "ok"
    stub_server.result = reply
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsCaptureError):
        rs.capture()                                    # the default promise is files
    res = rs.capture(require_on_disk=False)
    assert res.frame_number == 3 and set(res.records) == {"Pawn::CapRGB", "Pawn::CapThermal"}
    # ...and the record says what the server found, an absent key included.
    assert [r.on_disk for r in res.records.values()] == [False, False]


def test_capture_records_say_on_disk_when_the_server_found_the_file(stub_server):
    stub_server.behavior = "ok"
    stub_server.result = _capture_reply([_sensor_reply("Pawn::CapRGB")])
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    assert rs.capture().records["Pawn::CapRGB"].on_disk is True
    assert rs.capture(require_on_disk=False).records["Pawn::CapRGB"].on_disk is True


@pytest.mark.parametrize("reply,fragment", [
    (_capture_reply([]), "no sensors"),
    (_capture_reply([_sensor_reply("Pawn::CapRGB", on_disk=False),
                     _sensor_reply("Pawn::CapThermal", captured=False, on_disk=False)]), "skipped"),
    (_capture_reply([_sensor_reply("Pawn::CapRGB", on_disk=False)], flushed=False), "flush"),
])
def test_capture_without_a_file_sink_still_refuses_a_frame_that_is_not_whole(stub_server, reply, fragment):
    stub_server.behavior = "ok"
    stub_server.result = reply
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsCaptureError) as ei:
        rs.capture(require_on_disk=False)
    assert fragment in str(ei.value)


# ---------------------------------------------------------------------------
# capture_along
# ---------------------------------------------------------------------------

def _move_reply(x, moved=True):
    return {"actor_id": "Pawn", "moved": moved,
            "location": [x, 0.0, 0.0], "rotation_pyr": [0.0, 0.0, 0.0]}


def test_capture_along_returns_one_result_per_pose(stub_server):
    poses = lerp_poses([_pose(0), _pose(400)], 5)
    stub_server.behavior = "ok"
    stub_server.results = []
    for i, p in enumerate(poses):
        stub_server.results.append(_move_reply(p.location[0]))
        stub_server.results.append(
            _capture_reply([_sensor_reply("Pawn::CapRGB", frame=i)], frame=i))

    rs = RsClient(stub_server.endpoint, timeout_s=5)
    results = rs.capture_along("Pawn", poses)

    assert len(results) == 5
    assert [r.frame_number for r in results] == [0, 1, 2, 3, 4]
    assert all(r.records["Pawn::CapRGB"].frame_number == r.frame_number for r in results)


def test_capture_along_raises_when_the_actor_lands_off_tolerance(stub_server):
    poses = lerp_poses([_pose(0), _pose(400)], 5)
    stub_server.behavior = "ok"
    stub_server.results = [
        _move_reply(0.0),
        _capture_reply([_sensor_reply("Pawn::CapRGB", frame=0)], frame=0),
        _move_reply(95.0),          # asked for 100, moved=True, 5 cm short
    ]
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    with pytest.raises(RsPoseError) as ei:
        rs.capture_along("Pawn", poses)
    assert ei.value.moved is True
    assert ei.value.requested.location[0] == 100.0
    assert ei.value.actual.location[0] == 95.0


def test_capture_along_tolerates_the_rotation_wrap(stub_server):
    # 179.99 vs -179.99 is 0.02 deg on the shortest arc, not 359.98 — inside the
    # default 0.1 deg tolerance, so this must NOT raise. (Naive subtraction here
    # reports a 359.98 deg miss and every wrapping survey dies at the seam.)
    poses = [_pose(rot=(0.0, 179.99, 0.0))]
    stub_server.behavior = "ok"
    stub_server.results = [
        {"actor_id": "Pawn", "moved": True,
         "location": [0.0, 0.0, 0.0], "rotation_pyr": [0.0, -179.99, 0.0]},
        _capture_reply([_sensor_reply("Pawn::CapRGB", frame=0)], frame=0),
    ]
    rs = RsClient(stub_server.endpoint, timeout_s=5)
    assert len(rs.capture_along("Pawn", poses)) == 1


# ---------------------------------------------------------------------------
# PayloadRef
# ---------------------------------------------------------------------------

def test_payloadref_files_resolve_from_output_files(tmp_path):
    export = tmp_path / "Pawn" / "CapThermal"
    (export / "metadata").mkdir(parents=True)
    (export / "raw").mkdir()
    (export / "raw" / "000002.exr").write_bytes(b"pixels")
    meta = export / "metadata" / "000002.json"
    meta.write_text(json.dumps({
        "frame": 2,
        "output_files": ["raw/000002.exr", "metadata/000002.json"],
    }), encoding="utf-8")

    # tmp_path is already a local POSIX path; wslpath_from_windows passes any
    # non-drive-letter path straight through, so it round-trips unchanged.
    ref = PayloadRef(export_path_wire=str(export),
                     metadata_path_wire=str(meta),
                     frame_number=2)

    assert ref.path == meta
    assert json.loads(ref.data().decode("utf-8"))["frame"] == 2
    files = ref.files()
    assert files == [export / "raw" / "000002.exr", meta]
    assert files[0].exists()


# ---------------------------------------------------------------------------
# capture-cost decode (2026-08-31 capture-cost-reporting design note)
# ---------------------------------------------------------------------------

def test_capture_decodes_cost_fields(stub_server):
    stub_server.behavior = "ok"
    reply = _capture_reply(
        [_sensor_reply("Pawn::CapThermal", type_name="ThermalSensor")])
    reply["solve_ms"] = 12.5
    reply["flush_ms"] = 3.25
    reply["sensors"][0]["capture_cost_ms"] = 41.0
    stub_server.result = reply

    res = RsClient(stub_server.endpoint, timeout_s=5).capture()
    assert res.solve_ms == 12.5
    assert res.flush_ms == 3.25
    assert res.records["Pawn::CapThermal"].capture_cost_ms == 41.0


def test_capture_cost_fields_none_on_old_server(stub_server):
    # A server predating schema 2026-08-31.2 sends no cost fields; absence must
    # decode as None, never 0 — zero is a real measurement, None is "not sent".
    stub_server.behavior = "ok"
    stub_server.result = _capture_reply([_sensor_reply("Pawn::CapRGB")])

    res = RsClient(stub_server.endpoint, timeout_s=5).capture()
    assert res.solve_ms is None
    assert res.flush_ms is None
    assert res.records["Pawn::CapRGB"].capture_cost_ms is None
