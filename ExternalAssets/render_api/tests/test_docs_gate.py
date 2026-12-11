"""The docs gate: ruff and pydoclint find nothing in render_api (testbed 2.1i).

pyproject.toml's ``[tool.ruff]`` and ``[tool.pydoclint]`` hold the configuration: NumPy docstrings on every
public module, class, function and method, with Parameters types matching the signature's hints and Raises
matching what the body raises, plus ruff's E4/E7/E9/F rules. Both run from the render_api root on ``.``:
ruff checks tests/ too (without the D rules and three layout rules), pydoclint skips tests/. The gate runs
here so the fast lane, which runs this suite, runs it with no step of its own. Both tools are pinned here and
in pyproject.toml's dev group (ruff 0.17.0, pydoclint 0.11.1): `uv run pytest` installs them, or
`pip install ruff==0.17.0 pydoclint==0.11.1`. A venv without them, or with another version, FAILS this test
rather than skipping it, so the gate cannot go quiet or move with a tool's new rules.
"""
from __future__ import annotations

import importlib.metadata
import os
import pathlib
import shutil
import subprocess
import sys

RENDER_API_ROOT = pathlib.Path(__file__).resolve().parents[1]
PINS = {"ruff": "0.17.0", "pydoclint": "0.11.1"}
INSTALL = "pip install ruff==0.17.0 pydoclint==0.11.1"


def _require_pinned(tool: str) -> None:
    try:
        found = importlib.metadata.version(tool)
    except importlib.metadata.PackageNotFoundError:
        found = None
    assert found == PINS[tool], (
        f"{tool} {PINS[tool]} is not installed in {sys.executable}'s environment (found: {found}), so the docs "
        f"gate cannot run: sync pyproject.toml's dev group, or `{INSTALL}`")


def _run(argv: list[str]) -> subprocess.CompletedProcess:
    # No ruff cache in the checkout: the RS tree stays clean.
    env = dict(os.environ, RUFF_NO_CACHE="true")
    return subprocess.run(argv, cwd=RENDER_API_ROOT, capture_output=True, text=True, timeout=120, env=env)


def test_render_api_ruff_clean():
    _require_pinned("ruff")
    done = _run([sys.executable, "-m", "ruff", "check", "."])
    assert done.returncode == 0, f"ruff found problems in render_api:\n{done.stdout}{done.stderr}"


def test_render_api_pydoclint_clean():
    _require_pinned("pydoclint")
    # pydoclint has no __main__ (`python -m pydoclint` fails): run the console script installed beside this
    # interpreter, so it is this environment's pydoclint and never another one on PATH.
    script = shutil.which("pydoclint", path=os.path.dirname(sys.executable))
    assert script is not None, (
        f"pydoclint is installed but has no console script beside {sys.executable}: reinstall it, e.g. `{INSTALL}`")
    done = _run([script, "."])
    assert done.returncode == 0, f"pydoclint found problems in render_api:\n{done.stdout}{done.stderr}"
