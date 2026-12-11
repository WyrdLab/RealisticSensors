"""rs_client.exr.read_exr_channel reads a capture EXR exactly as cv2 4.x did (testbed 2.1g).

The reader replaced ``cv2.imread(path, cv2.IMREAD_UNCHANGED)[..., 2]`` at every EXR read site, so that
opencv 5.0 (built without OpenEXR) can be installed. Every channel of each fixture must come out
bit-identical to cv2's plane: channel order (cv2 is BGRA; OpenEXR names its channels), dtype, shape and
the no-hit values (testbed mind 19: depth saturates at 65504 cm, thermal no-hit is NaN).

The fixtures are frames of the recorded goldens, copied byte for byte from the golden sessions of
2026-10-26 (their sha256 is the entry for that path in the golden manifest under the testbed's
``stages/scripts/golden/``):
  * ``depth_raw_000000.exr``    six_sensors ``S09_Observation/GoldenDepth/raw/000000.exr``: 1,729 sky
    pixels at 65504;
  * ``flow_raw_000004.exr``     six_sensors ``S09_Observation/GoldenFlow/raw/000004.exr``: R, G and B all
    differ, so a swapped channel changes the array (the depth and thermal EXRs are grey, B == R);
  * ``thermal_debug_surface_temp_000000.exr``  s12_radiometry
    ``S12_Spectator/ThermalSensor/debug_surface_temp/000000.exr``: 223,156 NaN no-hit pixels.

Two comparisons: live against cv2 when the installed cv2 can read EXR, and always against the sha256 of
each plane's bytes as opencv-python-headless 4.14.0.94 decoded it (recorded 2026-10-26), which holds the
reader to cv2 4.x's arrays bit for bit, NaN payloads included, on a cv2 that cannot read EXR.
"""
from __future__ import annotations

import hashlib
import pathlib

import numpy as np
import pytest

from rs_client.exr import read_exr_channel

DATA = pathlib.Path(__file__).resolve().parent / "data" / "exr"
# cv2's BGRA plane index of each channel name.
PLANE = {"B": 0, "G": 1, "R": 2, "A": 3}

# fixture -> (shape, {channel: sha256 of cv2 4.14.0.94's float32 plane bytes})
CV2_4_RECORDED = {
    "depth_raw_000000.exr": ((124, 164), {
        "B": "d93f92ee404f60f4959e0c03627b7c7be438316c5c50ff74f482cc513910e058",
        "G": "d93f92ee404f60f4959e0c03627b7c7be438316c5c50ff74f482cc513910e058",
        "R": "d93f92ee404f60f4959e0c03627b7c7be438316c5c50ff74f482cc513910e058",
        "A": "5da9002affeace3fa55668729d8de0d86aefdd0cba58ed149ac27aa170d00418"}),
    "flow_raw_000004.exr": ((124, 164), {
        "B": "02ea8207229e934b9234a97d53cba6462b1d7e2a44d6a98115c54a8bb1cf9d21",
        "G": "f32642240bda61535e207c8f9d28782380cda9899b0a7bdab8f6fa7e8e992d01",
        "R": "9e7bd93eaf72f63168f4ccd0b09ec7b4956065680d5b5158b2077c1419eb5b80",
        "A": "5da9002affeace3fa55668729d8de0d86aefdd0cba58ed149ac27aa170d00418"}),
    "thermal_debug_surface_temp_000000.exr": ((512, 512), {
        "B": "fbb505fb909c5759f2e8a6255149f4c49fd5f72b3d0ecc3f9337444464ee7c81",
        "G": "fbb505fb909c5759f2e8a6255149f4c49fd5f72b3d0ecc3f9337444464ee7c81",
        "R": "fbb505fb909c5759f2e8a6255149f4c49fd5f72b3d0ecc3f9337444464ee7c81",
        "A": "5e2290c3b28be730f9ee062994f940650073dacff8de973325c2de6486c74107"}),
}
CASES = [(name, ch) for name in CV2_4_RECORDED for ch in PLANE]


def _cv2_reading_exr(monkeypatch):
    """cv2, when the installed one decodes EXR; else skip (opencv 5.0 is built without it)."""
    cv2 = pytest.importorskip("cv2")
    monkeypatch.setenv("OPENCV_IO_ENABLE_OPENEXR", "1")   # opencv 4.x reads it at its first EXR decode
    try:
        img = cv2.imread(str(DATA / "depth_raw_000000.exr"), cv2.IMREAD_UNCHANGED)
    except cv2.error:
        img = None
    if img is None:
        pytest.skip(f"opencv {cv2.__version__} cannot read EXR; the recorded cv2 4.x hashes still run")
    return cv2


@pytest.mark.parametrize("name, channel", CASES)
def test_each_channel_is_bit_identical_to_cv2_now(monkeypatch, name, channel):
    cv2 = _cv2_reading_exr(monkeypatch)
    want = cv2.imread(str(DATA / name), cv2.IMREAD_UNCHANGED)[..., PLANE[channel]]
    got = read_exr_channel(DATA / name, channel)
    assert got.dtype == want.dtype == np.float32
    assert got.shape == want.shape
    assert np.array_equal(got, want, equal_nan=True)
    assert got.tobytes() == want.tobytes()   # NaN payloads too


@pytest.mark.parametrize("name, channel", CASES)
def test_each_channel_matches_what_cv2_4_decoded(name, channel):
    shape, digests = CV2_4_RECORDED[name]
    got = read_exr_channel(DATA / name, channel)
    assert got.dtype == np.float32
    assert got.shape == shape
    assert hashlib.sha256(got.tobytes()).hexdigest() == digests[channel]


def test_the_fixtures_hold_the_cases_the_comparison_is_for():
    # Without these the comparison above could pass on fixtures that cannot tell the readers apart.
    depth = read_exr_channel(DATA / "depth_raw_000000.exr")
    thermal = read_exr_channel(DATA / "thermal_debug_surface_temp_000000.exr")
    flow = {c: read_exr_channel(DATA / "flow_raw_000004.exr", c) for c in "RGB"}
    assert int((depth == 65504.0).sum()) == 1729
    assert int(np.isnan(thermal).sum()) == 223156
    assert not np.array_equal(flow["R"], flow["G"])
    assert not np.array_equal(flow["R"], flow["B"])
    assert not np.array_equal(flow["G"], flow["B"])


def test_the_array_is_writable_as_cv2s_was():
    got = read_exr_channel(DATA / "depth_raw_000000.exr")
    got[0, 0] = 1.0   # a read-only frombuffer view would raise here


def test_a_missing_channel_names_the_ones_there():
    with pytest.raises(ValueError, match=r"no channel 'Z'.*\['A', 'B', 'G', 'R'\]"):
        read_exr_channel(DATA / "depth_raw_000000.exr", "Z")


@pytest.mark.parametrize("content", [b"", None], ids=["empty", "cut in its pixels"])
def test_an_unreadable_file_raises_oserror(tmp_path, content):
    # OSError is what the harness retries on (a file mid-write by the exporter).
    path = tmp_path / "frame.exr"
    path.write_bytes((DATA / "flow_raw_000004.exr").read_bytes()[:20000] if content is None else content)
    with pytest.raises(OSError):
        read_exr_channel(path)
