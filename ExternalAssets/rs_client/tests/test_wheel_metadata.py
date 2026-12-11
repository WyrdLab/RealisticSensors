"""The licence files a wheel ships are the plugin's own (Phase 1 review 1.3-F04).

A build reads only this directory, so ``pyproject.toml``'s ``license-files`` names copies of the plugin
root's licence files. A copy that drifts from its original ships the wrong terms.
"""
from __future__ import annotations

import pathlib
import tomllib

RS_CLIENT_ROOT = pathlib.Path(__file__).resolve().parents[1]
PLUGIN_ROOT = RS_CLIENT_ROOT.parents[1]


def test_licence_files_are_the_plugin_roots_byte_for_byte():
    names = tomllib.loads((RS_CLIENT_ROOT / "pyproject.toml").read_text(encoding="utf-8"))["project"]["license-files"]
    assert sorted(names) == ["COPYRIGHT", "LICENSE-APACHE", "LICENSE-MIT", "NOTICE"]
    differ = [n for n in names if (RS_CLIENT_ROOT / n).read_bytes() != (PLUGIN_ROOT / n).read_bytes()]
    assert not differ, f"rs_client's copies differ from the plugin root's: {differ}"
