"""The type gate: mypy finds nothing in the rs_client package (Phase 1 review 1.3-F13), nor in a caller's use of it.

pyproject.toml's ``[tool.mypy]`` holds the configuration (the package only, default strictness). The gate
runs here so the fast lane, which runs this suite, runs it with no step of its own. mypy is pinned (2.4.0, in pyproject.toml's
dev group); a venv without it FAILS this test rather than skipping it, so the gate cannot go quiet.
"""
from __future__ import annotations

import importlib.util
import pathlib
import subprocess
import sys
import tempfile

RS_CLIENT_ROOT = pathlib.Path(__file__).resolve().parents[1]


def test_rs_client_type_checks_clean():
    assert importlib.util.find_spec("mypy") is not None, (
        f"mypy is not installed in {sys.executable}'s environment, so the type gate cannot run: "
        "install the dev group (pyproject.toml), e.g. `pip install mypy==2.4.0`")
    # The cache lives outside the checkout (the RS tree stays clean) and is reused between runs.
    cache = pathlib.Path(tempfile.gettempdir()) / "rs_client-mypy-cache"
    done = subprocess.run([sys.executable, "-m", "mypy", "--config-file", "pyproject.toml", "--cache-dir", str(cache)],
                          cwd=RS_CLIENT_ROOT, capture_output=True, text=True, timeout=280)
    assert done.returncode == 0, f"mypy found errors in rs_client:\n{done.stdout}{done.stderr}"


# What a caller writes, type-checked against the package: an annotation that is right inside rs_client can
# still refuse a caller's ordinary types (set_context took dict[str, Optional[str]], and dict is invariant,
# so a caller's dict[str, str] failed mypy; RS ADR-0047 step 4 review).
_CALLER = """\
from typing import Optional
from rs_client import RsClient

def declare(rs: RsClient, plain: dict[str, str], removing: dict[str, Optional[str]]) -> None:
    rs.set_context(plain)
    rs.set_context(removing, clear=True)
"""


def test_a_callers_ordinary_types_check(tmp_path):
    assert importlib.util.find_spec("mypy") is not None, f"mypy is not installed in {sys.executable}'s environment"
    caller = tmp_path / "caller.py"
    caller.write_text(_CALLER, encoding="utf-8")
    cache = pathlib.Path(tempfile.gettempdir()) / "rs_client-mypy-cache"
    done = subprocess.run([sys.executable, "-m", "mypy", "--config-file", "pyproject.toml", "--cache-dir", str(cache), str(caller)],
                          cwd=RS_CLIENT_ROOT, capture_output=True, text=True, timeout=280)
    assert done.returncode == 0, f"mypy refused a caller's ordinary use of rs_client:\n{done.stdout}{done.stderr}"
