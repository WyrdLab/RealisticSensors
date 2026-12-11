"""Every public rs_client callable's annotations resolve with ``typing.get_type_hints``.

``from __future__ import annotations`` keeps an annotation as a string, so a name it uses but the module
never imports (``Optional`` in thermal.py, Phase 1 review 1.3-F07) passes import and fails only when
something resolves it: Sphinx autodoc, a tool schema built from signatures, dataclass-style introspection.
"""
from __future__ import annotations

import importlib
import inspect
import pkgutil
import typing

import rs_client


def _public_callables():
    """(qualified name, object) for each public function, class and class member defined in rs_client."""
    for info in pkgutil.iter_modules(rs_client.__path__):
        module = importlib.import_module(f"rs_client.{info.name}")
        for name, obj in vars(module).items():
            if name.startswith("_") or getattr(obj, "__module__", None) != module.__name__:
                continue
            if inspect.isfunction(obj):
                yield f"{module.__name__}.{name}", obj
            elif inspect.isclass(obj):
                yield f"{module.__name__}.{name}", obj
                for member_name, member in vars(obj).items():
                    if member_name.startswith("_") and member_name != "__init__":
                        continue
                    if isinstance(member, (staticmethod, classmethod)):
                        member = member.__func__
                    elif isinstance(member, property):
                        member = member.fget
                    if inspect.isfunction(member):
                        yield f"{module.__name__}.{name}.{member_name}", member


def test_public_annotations_resolve():
    checked, failed = 0, []
    for qualname, obj in _public_callables():
        checked += 1
        try:
            typing.get_type_hints(obj)
        except Exception as e:   # NameError for a missing import; anything else is as broken
            failed.append(f"{qualname}: {type(e).__name__}: {e}")
    assert checked > 100, f"only {checked} public callables found: the walk is broken"
    assert not failed, "annotations that do not resolve:\n" + "\n".join(failed)
