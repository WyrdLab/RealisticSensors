"""Every script imports THIS checkout's rs_client, and no Python file puts another checkout on sys.path.

The machine's shared Python can hold an editable rs_client installed by another project, so a script
started by hand (``python3 scripts/x.py``) silently imports and tests that copy. Three verify scripts
went further and ran ``sys.path.insert(0, "<another checkout>/rs_client")``, which beats even the
runner's PYTHONPATH pin (Phase 1 review, report row #2). AGENTS.md: "a script run outside the runner
must pin its import path to this checkout's rs_client".

The rules, over every ``.py`` in the RS repo:
  * a ``sys.path`` insert/append/extend, a ``sys.path += [...]`` and a ``site.addsitedir(...)`` must
    add a path derived from ``__file__`` that lands inside this checkout. An absolute literal, a path
    relative to the working directory, or anything this checker cannot evaluate fails. ``sys`` and
    ``site`` are followed through their aliases (``import sys as s``, ``from sys import path``).
  * ``sys.path = ...`` and ``sys.path[...] = ...`` fail outright: they rewrite the import path in a
    way this checker does not evaluate, and the idiom below does the same job.
  * a file that imports rs_client and can be started on its own (anything outside the rs_client
    package except a pytest module with no ``__main__`` block) runs, before its first rs_client
    import and at module level, ``sys.path.insert(0, <the dir that holds the rs_client package>)``.
    The idiom::

        # THIS checkout's rs_client, never a stale install from another project (AGENTS.md).
        sys.path.insert(0, str(Path(__file__).resolve().parents[N]))

The checker evaluates the path expression statically (``__file__``, ``Path``/``pathlib.Path``,
``.resolve()``, ``.parent``, ``.parents[N]``, ``/``, ``os.path.dirname/abspath/realpath/join/normpath``,
``str()``, and names assigned once from those), so it judges where the entry points, not how it
is spelled.
"""
from __future__ import annotations

import ast
import functools
import os
import pathlib

import pytest

RS_CLIENT_ROOT = pathlib.Path(__file__).resolve().parents[1]   # holds the rs_client package
REPO = pathlib.Path(__file__).resolve().parents[3]             # the RealisticSensors checkout
PACKAGE = RS_CLIENT_ROOT / "rs_client"
_PRUNE = {".git", "__pycache__", ".venv", "venv", "node_modules", "Binaries", "Intermediate",
          "Saved", "DerivedDataCache", ".pytest_cache", ".mypy_cache", ".ruff_cache"}
# NOTE: the walk is seconds on the /mnt/d (9p) mount; these RS top-level trees hold no Python
# (C++, shaders, icons; Content's only Python is Content/Python), so they are not walked.
_NO_PYTHON = {"Source", "Shaders", "Resources"}
_OS_PATH = {"dirname": os.path.dirname, "abspath": os.path.abspath, "realpath": os.path.realpath,
            "join": os.path.join, "normpath": os.path.normpath}


class _Unresolved(Exception):
    pass


@functools.lru_cache(maxsize=None)
def _python_files():
    found = []
    for dirpath, dirnames, filenames in os.walk(REPO):
        here = pathlib.Path(dirpath)
        dirnames[:] = [d for d in dirnames if d not in _PRUNE
                       and not (here == REPO and d in _NO_PYTHON)
                       and not (here == REPO / "Content" and d != "Python")]
        found += [here / name for name in filenames if name.endswith(".py")]
    return tuple(sorted(found))


def _assignments(tree):
    """{name: [value nodes]} for every single-name assignment anywhere in the file."""
    found: dict[str, list[ast.expr]] = {}
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            found.setdefault(node.targets[0].id, []).append(node.value)
        elif isinstance(node, ast.AnnAssign) and node.value is not None and isinstance(node.target, ast.Name):
            found.setdefault(node.target.id, []).append(node.value)
    return found


def _is_path_ctor(func):
    return ((isinstance(func, ast.Name) and func.id == "Path")
            or (isinstance(func, ast.Attribute) and func.attr == "Path"
                and isinstance(func.value, ast.Name) and func.value.id == "pathlib"))


def _eval(node, file, names, seen=frozenset()):
    """The value of a path expression in ``file``, or _Unresolved."""
    if isinstance(node, ast.Constant) and isinstance(node.value, (str, int)):
        return node.value
    if isinstance(node, ast.Name):
        if node.id == "__file__":
            return str(file)
        values = names.get(node.id, [])
        if not values or node.id in seen:
            raise _Unresolved(node.id)
        results = {str(_eval(v, file, names, seen | {node.id})) for v in values}
        if len(results) != 1:
            raise _Unresolved(f"{node.id} is assigned different values")
        return _eval(values[0], file, names, seen | {node.id})
    if isinstance(node, ast.Call):
        args = [_eval(a, file, names, seen) for a in node.args]
        func = node.func
        if _is_path_ctor(func) and len(args) == 1:
            return pathlib.Path(args[0])
        if isinstance(func, ast.Name) and func.id == "str" and len(args) == 1:
            return str(args[0])
        if (isinstance(func, ast.Attribute) and func.attr in _OS_PATH
                and isinstance(func.value, ast.Attribute) and func.value.attr == "path"
                and isinstance(func.value.value, ast.Name) and func.value.value.id == "os"):
            return _OS_PATH[func.attr](*[str(a) for a in args])
        if isinstance(func, ast.Attribute) and func.attr in ("resolve", "absolute") and not args:
            return pathlib.Path(_eval(func.value, file, names, seen)).resolve()
        if isinstance(func, ast.Attribute) and func.attr == "joinpath":
            return pathlib.Path(_eval(func.value, file, names, seen)).joinpath(*map(str, args))
    if isinstance(node, ast.Attribute) and node.attr == "parent":
        return pathlib.Path(_eval(node.value, file, names, seen)).parent
    if (isinstance(node, ast.Subscript) and isinstance(node.value, ast.Attribute)
            and node.value.attr == "parents"):
        index = _eval(node.slice, file, names, seen)
        parents = pathlib.Path(_eval(node.value.value, file, names, seen)).parents
        if not isinstance(index, int) or index >= len(parents):
            raise _Unresolved(ast.unparse(node))
        return parents[index]
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Div):
        return pathlib.Path(_eval(node.left, file, names, seen)) / str(_eval(node.right, file, names, seen))
    raise _Unresolved(ast.unparse(node))


def _bindings(tree, module, attr):
    """(names bound to ``module``, names bound to ``module.<attr>``) in this file: ``import sys``,
    ``import sys as s``; ``from sys import path``, ``from sys import path as p``. The module's own name
    always counts, imported or not."""
    mods, attrs = {module}, set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            mods |= {a.asname or a.name for a in node.names if a.name == module}
        elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module == module:
            attrs |= {a.asname or a.name for a in node.names if a.name == attr}
    return mods, attrs


def _refers_to(node, bindings, attr):
    """True when ``node`` spells ``<module>.<attr>`` through any of ``bindings`` (from :func:`_bindings`)."""
    mods, attrs = bindings
    return ((isinstance(node, ast.Attribute) and node.attr == attr
             and isinstance(node.value, ast.Name) and node.value.id in mods)
            or (isinstance(node, ast.Name) and node.id in attrs))


def _sys_path_changes(tree):
    """(node, label, exprs, method) for every change to the import path, ``label`` spelled as the source does.

    ``exprs`` are the path expressions added (None: they cannot be read); ``method`` is "insert", "append",
    "extend", "+=" or "addsitedir", or None for a rewrite (``sys.path = ...``, ``sys.path[...] = ...``),
    which is refused whatever it holds."""
    sys_path, addsitedir = _bindings(tree, "sys", "path"), _bindings(tree, "site", "addsitedir")
    for node in ast.walk(tree):
        if isinstance(node, ast.Call):
            func = node.func
            if (isinstance(func, ast.Attribute) and func.attr in ("insert", "append")
                    and _refers_to(func.value, sys_path, "path")):
                yield node, ast.unparse(func), node.args[-1:] or None, func.attr
            elif (isinstance(func, ast.Attribute) and func.attr == "extend"
                  and _refers_to(func.value, sys_path, "path")):
                arg = node.args[0] if node.args else None
                yield node, ast.unparse(func), arg.elts if isinstance(arg, (ast.List, ast.Tuple)) else None, "extend"
            elif _refers_to(func, addsitedir, "addsitedir"):
                yield node, ast.unparse(func), node.args[:1] or None, "addsitedir"
        elif isinstance(node, ast.AugAssign) and _refers_to(node.target, sys_path, "path"):
            value = node.value
            yield (node, f"{ast.unparse(node.target)} +=",
                   value.elts if isinstance(node.op, ast.Add) and isinstance(value, (ast.List, ast.Tuple)) else None,
                   "+=")
        elif isinstance(node, (ast.Assign, ast.AnnAssign)):
            targets = node.targets if isinstance(node, ast.Assign) else [node.target]
            stack = list(targets)
            while stack:
                t = stack.pop()
                if isinstance(t, (ast.Tuple, ast.List)):
                    stack.extend(t.elts)
                elif isinstance(t, ast.Starred):
                    stack.append(t.value)
                elif _refers_to(t, sys_path, "path") or (isinstance(t, ast.Subscript)
                                                         and _refers_to(t.value, sys_path, "path")):
                    yield node, f"{ast.unparse(t)} =", None, None


def _module_level_calls(tree):
    """Calls in statements that run at import: top level, and inside top-level if/try blocks."""
    stack = list(tree.body)
    while stack:
        stmt = stack.pop()
        if isinstance(stmt, (ast.If, ast.Try)):
            for field in ("body", "orelse", "finalbody"):
                stack.extend(getattr(stmt, field, []))
            for handler in getattr(stmt, "handlers", []):
                stack.extend(handler.body)
        elif isinstance(stmt, ast.Expr) and isinstance(stmt.value, ast.Call):
            yield stmt.value


def _rs_client_import_lines(tree):
    lines = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import) and any(a.name.split(".")[0] == "rs_client" for a in node.names):
            lines.append(node.lineno)
        elif (isinstance(node, ast.ImportFrom) and node.level == 0 and node.module
              and node.module.split(".")[0] == "rs_client"):
            lines.append(node.lineno)
    return sorted(lines)


def _has_main_block(tree):
    return any(isinstance(n, ast.If) and "__main__" in ast.unparse(n.test) for n in tree.body)


def _is_pytest_module(path, tree):
    named = path.name == "conftest.py" or path.name.startswith("test_")
    return named and "tests" in path.relative_to(REPO).parts and not _has_main_block(tree)


def _inside(path, root):
    try:
        pathlib.Path(path).resolve().relative_to(root)
        return True
    except ValueError:
        return False


def _problems(path, text):
    """What is wrong with one file's import path, as readable strings (empty: nothing)."""
    try:
        tree = ast.parse(text)
    except SyntaxError as e:
        return [f"does not parse, so its imports cannot be checked: {e}"]
    names = _assignments(tree)
    problems = []
    pins = []
    for node, label, exprs, method in _sys_path_changes(tree):
        if method is None:
            problems.append(f"line {node.lineno}: `{ast.unparse(node)}` rewrites the import path, which this "
                            f"checker does not evaluate (use sys.path.insert(0, <a path derived from __file__>))")
            continue
        if not exprs:
            problems.append(f"line {node.lineno}: `{ast.unparse(node)}` cannot be checked")
            continue
        for expr in exprs:
            try:
                value = str(_eval(expr, path, names))
            except _Unresolved:
                problems.append(f"line {node.lineno}: {label} of `{ast.unparse(expr)}`, which "
                                f"is not derived from __file__ (derive it from the file's own location)")
                continue
            if not os.path.isabs(value):
                problems.append(f"line {node.lineno}: {label} of {value!r}, relative to the "
                                f"working directory")
            elif not _inside(value, REPO):
                problems.append(f"line {node.lineno}: {label} of {value!r}, outside this "
                                f"checkout ({REPO})")
            elif (method == "insert" and pathlib.Path(value).resolve() == RS_CLIENT_ROOT
                  and isinstance(node.args[0], ast.Constant) and node.args[0].value == 0):
                pins.append(node)
    imports = _rs_client_import_lines(tree)
    standalone = imports and not _inside(path, PACKAGE) and not _is_pytest_module(path, tree)
    if standalone:
        module_level = {id(c) for c in _module_level_calls(tree)}
        good = [c for c in pins if id(c) in module_level and c.lineno < imports[0]]
        if not good:
            problems.append(f"imports rs_client (line {imports[0]}) and can run on its own, but does not "
                            f"first pin THIS checkout: sys.path.insert(0, str(Path(__file__).resolve()"
                            f".parents[N])) at module level, before that import")
    return problems


def test_no_foreign_sys_path_and_every_script_pins_this_rs_client():
    bad = {}
    for path in _python_files():
        found = _problems(path, path.read_text(encoding="utf-8", errors="replace"))
        if found:
            bad[str(path.relative_to(REPO))] = found
    assert not bad, "import-path problems:\n" + "\n".join(
        f"  {f}: {p}" for f, ps in sorted(bad.items()) for p in ps)


# The checker itself, shown failing on what it must refuse (and passing on the idiom).
_SCRIPT = RS_CLIENT_ROOT / "scripts" / "example_check.py"
_ABOVE = list(_SCRIPT.parents).index(REPO.parent)              # parents[_ABOVE]: the folder holding the checkout
_PIN = "import sys\nfrom pathlib import Path\nsys.path.insert(0, str(Path(__file__).resolve().parents[1]))\n"


@pytest.mark.parametrize("source, needle", [
    ('import sys\nsys.path.insert(0, "/opt/other/rs_client")\nimport rs_client\n',
     "outside this checkout"),
    ('import sys\nsys.path.append("lib")\n', "relative to the working directory"),
    ('import os, sys\nsys.path.insert(0, os.environ["X"])\n', "not derived from __file__"),
    # _ABOVE: the folder that holds the checkout, at any depth. A fixed parents[9] does not exist on a short path
    # such as a hosted runner's, and the checker then says "not derived from __file__" instead.
    (f"import sys\nfrom pathlib import Path\nsys.path.insert(0, str(Path(__file__).resolve().parents[{_ABOVE}]))\n",
     "outside this checkout"),
    ("import rs_client\n", "does not first pin"),
    ("from rs_client import RsClient\n" + _PIN, "does not first pin"),                   # pin after
    ("import sys\nfrom pathlib import Path\nsys.path.insert(0, str(Path(__file__).resolve().parents[0]))\n"
     "import rs_client\n", "does not first pin"),                                       # wrong dir
    (_PIN.replace("insert(0, ", "append(") + "import rs_client\n",
     "does not first pin"),                                                             # append loses
    ("import sys\nfrom pathlib import Path\ndef f():\n"
     "    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))\nimport rs_client\n",
     "does not first pin"),                                                             # not at import
    # The other ways to change the import path: each must be seen at all.
    ('import sys\nsys.path[0] = "/opt/other/rs_client"\n', "rewrites the import path"),
    ('import sys\nsys.path[:0] = ["/opt/other/rs_client"]\n', "rewrites the import path"),
    ('import sys\nsys.path = ["/opt/other/rs_client"] + sys.path\n', "rewrites the import path"),
    ('import sys\nsys.path += ["/opt/other/rs_client"]\n', "outside this checkout"),
    ('import os, sys\nsys.path += os.environ["X"].split(":")\n', "cannot be checked"),
    ('import site\nsite.addsitedir("/opt/other")\n', "outside this checkout"),
    ('from site import addsitedir\naddsitedir("lib")\n', "relative to the working directory"),
    ('import sys as s\ns.path.insert(0, "/opt/other/rs_client")\n', "outside this checkout"),
    ('from sys import path\npath.append("lib")\n', "relative to the working directory"),
    ('from sys import path as p\np += ["/opt/other/rs_client"]\n', "outside this checkout"),
    ('from sys import path\npath[0] = "/opt/other/rs_client"\n', "rewrites the import path"),
])
def test_checker_refuses(source, needle):
    problems = _problems(_SCRIPT, source)
    assert any(needle in p for p in problems), problems


@pytest.mark.parametrize("path, source", [
    (_SCRIPT, _PIN + "from rs_client import RsClient  # noqa: E402\n"),
    (RS_CLIENT_ROOT / "examples" / "sub" / "x.py",
     _PIN.replace("parents[1]", "parents[2]") + "import rs_client\n"),                # two folders down
    (REPO / "Content" / "Python" / "x.py",
     "import os, sys\n_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))\n"
     "_RS = os.path.join(_ROOT, 'ExternalAssets', 'rs_client')\nif _RS not in sys.path:\n"
     "    sys.path.insert(0, _RS)\nimport rs_client\n"),
    (RS_CLIENT_ROOT / "tests" / "test_x.py", "import rs_client\n"),                    # pytest module
    (PACKAGE / "core.py", "from rs_client import thermal\n"),                         # the package
    (_SCRIPT, _PIN.replace("import sys\n", "import sys as s\n").replace("sys.path", "s.path")
     + "import rs_client\n"),                                                         # pinned through an alias
    (_SCRIPT, "import sys\nfrom pathlib import Path\nsys.path += [str(Path(__file__).resolve().parents[1])]\n"),
    (_SCRIPT, "from os import path\npath.join('a', 'b')\n"),                          # another module's `path`
])
def test_checker_accepts(path, source):
    assert _problems(path, source) == []


def test_the_scan_sees_the_scripts():
    """A guard that scans nothing passes; it must see the files the rule is about."""
    seen = {p.relative_to(RS_CLIENT_ROOT).as_posix() for p in _python_files() if _inside(p, RS_CLIENT_ROOT)}
    assert {"scripts/edit_thermal_library.py", "examples/hello_rs.py", "tests/manual/smoke_safety_floor.py"} <= seen
    assert (REPO / "Content" / "Python" / "rs_property_paths.py") in _python_files()
    assert (REPO / "RealisticSensors.uplugin").is_file(), REPO
