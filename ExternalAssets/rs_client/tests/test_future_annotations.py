"""Uniformity guard for review finding 1.1: a module of the package (the stage loader, since moved to
the testbed's rs_stages) used `str | None` annotations without `from __future__ import annotations`,
so `import rs_client` raised TypeError on Python < 3.10. Rule: every module in the package carries
the future import (annotations then never evaluate at import time)."""
from __future__ import annotations

import ast
import pathlib

PKG = pathlib.Path(__file__).resolve().parents[1] / "rs_client"


def test_every_module_has_future_annotations():
    missing = []
    for py in sorted(PKG.glob("*.py")):
        if py.name == "__init__.py":   # no annotations there; exempt
            continue
        tree = ast.parse(py.read_text(encoding="utf-8"))
        has_import = any(
            isinstance(node, ast.ImportFrom)
            and node.module == "__future__"
            and any(alias.name == "annotations" for alias in node.names)
            for node in tree.body
        )
        if not has_import:
            missing.append(py.name)
    assert not missing, (
        f"modules missing 'from __future__ import annotations': {missing}"
    )
