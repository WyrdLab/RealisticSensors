"""``import rs_client`` is cheap and changes nothing in the caller's process (Phase 1 review 1.3-F03).

The client is stdlib-only, but the package used to import the stage harness (then ``rs_client.testing``) at
import, and with it cv2 and numpy (about 0.5 s), and the harness set ``OPENCV_IO_ENABLE_OPENEXR`` in
``os.environ``, which changes how the host application's own OpenCV behaves. The harness then loaded on first
use; since testbed plan 2.2a it is not in rs_client at all (the testbed's ``stages/rs_stages``), so every layer
imports at once and none imports cv2 or numpy.

Each check runs in a fresh interpreter: this pytest process has long since imported all of it.
"""
from __future__ import annotations

import json
import os
import pathlib
import subprocess
import sys

RS_CLIENT_ROOT = pathlib.Path(__file__).resolve().parents[1]   # holds the rs_client package
_HEAVY = ("cv2", "numpy")
# The stage harness's names, exported by rs_client until testbed plan 2.2a moved them to rs_stages.
_MOVED = ("StageRunner", "ActorRegion", "PixelCrop", "RegionSample", "FrameRef", "FrameDroppedError",
          "report_checks", "expected_red", "ThermalStageRunner",
          "load_json5", "find_stage", "default_stages_dir", "stage_summary", "find_hosts_with_sensors")


def _run(body: str) -> dict:
    """Run ``body`` after pinning THIS checkout's rs_client, in ``python -I``; return the JSON it prints."""
    code = f"import sys; sys.path.insert(0, {str(RS_CLIENT_ROOT)!r})\n{body}"
    env = {k: v for k, v in os.environ.items() if k != "OPENCV_IO_ENABLE_OPENEXR"}
    done = subprocess.run([sys.executable, "-I", "-c", code], capture_output=True, text=True, env=env, timeout=120)
    assert done.returncode == 0, done.stderr
    return json.loads(done.stdout)


def test_import_loads_no_third_party_modules_and_changes_no_environment():
    got = _run(f"""
import json, os
before = dict(os.environ)
import rs_client
assert rs_client.__file__.startswith({str(RS_CLIENT_ROOT)!r}), rs_client.__file__
print(json.dumps({{"loaded": [m for m in {_HEAVY!r} if m in sys.modules],
                  "env_added_or_changed": sorted(k for k, v in os.environ.items() if before.get(k) != v),
                  "env_removed": sorted(set(before) - set(os.environ))}}))
""")
    assert got == {"loaded": [], "env_added_or_changed": [], "env_removed": []}


def test_the_session_helpers_and_thermal_load_no_third_party_modules():
    # rs_client.testing (the general session helpers M1 imports) and rs_client.thermal are stdlib-only too.
    got = _run(f"""
import json
import rs_client.testing, rs_client.thermal
print(json.dumps({{"loaded": [m for m in {_HEAVY!r} if m in sys.modules]}}))
""")
    assert got == {"loaded": []}


def test_every_export_resolves_and_no_stage_harness_name_is_exported():
    got = _run(f"""
import json
import rs_client
print(json.dumps({{"in_dir": sorted(set(rs_client.__all__) - set(dir(rs_client))),
                  "unresolved": [n for n in rs_client.__all__ if getattr(rs_client, n, None) is None],
                  "moved_still_here": [n for n in {_MOVED!r} if hasattr(rs_client, n) or n in rs_client.__all__],
                  "lazy_hook": hasattr(rs_client, "__getattr__")}}))
""")
    assert got == {"in_dir": [], "unresolved": [], "moved_still_here": [], "lazy_hook": False}
