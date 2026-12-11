"""Tests for check_adr_references.py's retired numbers, over small git repos written to tmp_path.

Run by the testbed's fast lane (suite ``rs_tests``: pytest in this folder, in the RS-only venv).
"""
from __future__ import annotations

import importlib.util
import subprocess
from pathlib import Path

_MOD = Path(__file__).resolve().parent / "check_adr_references.py"
_spec = importlib.util.spec_from_file_location("check_adr_references", _MOD)
adr = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(adr)

RETIRED = ("- retired ADR-0013 — Sun occlusion by distance field — folded into ADR-0014 (2026-11-02)"
           " — `0013-sun-occlusion-by-distance-field.md`\n")


def _run(tmp_path: Path, capsys, index: str = RETIRED, files: dict[str, str] | None = None):
    """Write a plugin with ADR-0014 and the index, plus ``files``, track them all; return (exit code, output)."""
    tree = {
        "docs/adr/README.md": "# ADRs\n\n" + index,
        "docs/adr/0014-sun-occlusion-via-shadow-map.md":
            "Replaces [ADR-0013](0013-sun-occlusion-by-distance-field.md).\n",
        "Source/Sun.cpp": "// Ref: ADR-0013, folded into ADR-0014.\n",
    }
    tree.update(files or {})
    for rel, text in tree.items():
        (tmp_path / rel).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / rel).write_text(text, encoding="utf-8")
    subprocess.run(["git", "-C", str(tmp_path), "init", "-q"], check=True)
    subprocess.run(["git", "-C", str(tmp_path), "add", "--", *tree], check=True)
    rc = adr.main(tmp_path)
    return rc, capsys.readouterr().out


def test_a_listed_retired_number_resolves_its_citations_and_its_link(tmp_path, capsys):
    rc, out = _run(tmp_path, capsys)
    assert rc == 0, out
    assert "1 retired numbers" in out


def test_an_unlisted_missing_number_fails(tmp_path, capsys):
    rc, out = _run(tmp_path, capsys, files={"Source/Old.cpp": "// see ADR-0021\n"})
    assert rc == 1
    assert "ADR-0021 is cited" in out


def test_a_malformed_retired_line_fails(tmp_path, capsys):
    rc, out = _run(tmp_path, capsys, index="- retired ADR-0013 — folded into ADR-0014\n")
    assert rc == 1
    assert "README.md:3: not a retired-number line" in out


def test_a_misspelt_file_name_for_a_retired_number_fails(tmp_path, capsys):
    rc, out = _run(tmp_path, capsys, files={
        "docs/adr/0014-sun-occlusion-via-shadow-map.md": "Replaces [ADR-0013](0013-sun-occlusion-via-gdf.md).\n"})
    assert rc == 1
    assert "dangling link -> 0013-sun-occlusion-via-gdf.md" in out


def test_a_retired_line_naming_another_file_than_the_one_still_here_fails(tmp_path, capsys):
    rc, out = _run(tmp_path, capsys, files={"docs/adr/0013-sun-occlusion-via-gdf.md": "the old ADR\n"})
    assert rc == 1
    assert "names `0013-sun-occlusion-by-distance-field.md`, but the file here is 0013-sun-occlusion-via-gdf.md" in out
