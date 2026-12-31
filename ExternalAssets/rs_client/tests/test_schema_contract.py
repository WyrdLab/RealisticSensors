"""Schema drift gate: Schema/rs_api.schema.json must match the C++ handler
registry (its methods), error-code constants, the codes each handler can return,
the error reasons, and the version constant, and must cover every method -- and
every params key -- the Python client sends. Which params a method accepts is the
schema's alone: the server loads it and checks every call against it, and its
replies too (testbed 2.1d D1, D2; RS ADR-0044: the schema is the contract, and a
change goes into the schema and these tests in the same commit). Parses source
text -- no engine required. It reads every .h/.cpp under Source/RealisticSensors and
finds each fact by what the code says (a `RegisterMethod(TEXT("...")` call, an
`RsErr_` constant, `namespace RsReason`, `SchemaVersion`, `struct FThermalEqInputs`),
never by which file holds it: a file split or move leaves it green (testbed 2.1e #39).
If this fails, fix the schema or the source, never the parser (unless the
registration syntax itself changed)."""
from __future__ import annotations

import ast
import functools
import json
import pathlib
import re

_HERE = pathlib.Path(__file__).resolve()
_PLUGIN_ROOT = _HERE.parents[3]          # .../Plugins/RealisticSensors
_SCHEMA = _PLUGIN_ROOT / "Schema" / "rs_api.schema.json"
_MODULE_SRC = _PLUGIN_ROOT / "Source" / "RealisticSensors"
_CLIENT_PKG = _HERE.parents[1] / "rs_client"   # every module may hold _call sites


def _schema() -> dict:
    return json.loads(_SCHEMA.read_text(encoding="utf-8"))


@functools.lru_cache(maxsize=None)
def _module_sources() -> "tuple[tuple[pathlib.Path, str, str], ...]":
    """Every .h/.cpp of the RS module as (path, raw text, text with comments blanked)."""
    paths = sorted(p for p in _MODULE_SRC.rglob("*") if p.suffix in (".h", ".cpp"))
    assert len(paths) > 50, f"the module's source was not found under {_MODULE_SRC}"
    out = []
    for p in paths:
        raw = p.read_text(encoding="utf-8-sig")
        out.append((p, raw, _strip_comments(raw)))
    return tuple(out)


def _only_match(pattern: str, what: str) -> "re.Match":
    """The ONE match of `pattern` across the module's code (comments blanked); fails on none or several."""
    hits = [(p, m) for p, _, src in _module_sources() for m in re.finditer(pattern, src, re.M)]
    assert len(hits) == 1, f"{what}: expected exactly one in Source/RealisticSensors, found {[str(p) for p, _ in hits]}"
    return hits[0][1]


def _server_methods() -> set[str]:
    return {name for _, _, src in _module_sources() for name in re.findall(r'RegisterMethod\(TEXT\("(\w+)"\)', src)}


def _schema_params(method: str) -> set[str]:
    return set(((_schema()["methods"][method].get("params") or {}).get("properties") or {}).keys())


def _str_const(n) -> "str | None":
    return n.value if isinstance(n, ast.Constant) and isinstance(n.value, str) else None


def _keys_sent(expr, fn, funcs, seen) -> "tuple[set[str], list[str]]":
    """(params keys, unresolvable expressions) when `expr` is the params argument of a `_call`
    inside function `fn`. Follows a local variable's dict literal / `v["k"] = ...` / `v.update`,
    `a or b`, `dict(k=...)`, and a same-module helper's returned dict. Anything else is
    UNRESOLVED -- reported, never silently skipped, so a new idiom fails loudly."""
    if expr is None or (isinstance(expr, ast.Constant) and expr.value is None):
        return set(), []
    if isinstance(expr, ast.Dict):
        keys, unres = set(), []
        for k, v in zip(expr.keys, expr.values):
            if k is None:
                kk, uu = _keys_sent(v, fn, funcs, seen)
                keys |= kk
                unres += uu
            elif _str_const(k) is not None:
                keys.add(_str_const(k))
            else:
                unres.append(ast.unparse(k))
        return keys, unres
    if isinstance(expr, ast.BoolOp):
        keys, unres = set(), []
        for v in expr.values:
            kk, uu = _keys_sent(v, fn, funcs, seen)
            keys |= kk
            unres += uu
        return keys, unres
    if isinstance(expr, ast.Call):
        f = expr.func
        name = f.attr if isinstance(f, ast.Attribute) else getattr(f, "id", None)
        if name == "dict" and all(kw.arg for kw in expr.keywords) and not expr.args:
            return {kw.arg for kw in expr.keywords}, []
        if name in funcs and name not in seen:
            keys, unres = set(), []
            for helper in funcs[name]:
                for r in ast.walk(helper):
                    if isinstance(r, ast.Return) and r.value is not None:
                        kk, uu = _keys_sent(r.value, helper, funcs, seen | {name})
                        keys |= kk
                        unres += uu
            return keys, unres
        return set(), [ast.unparse(expr)]
    if isinstance(expr, ast.Name):
        keys, unres, bound = set(), [], False
        for n in ast.walk(fn):
            targets = (n.targets if isinstance(n, ast.Assign)
                       else [n.target] if isinstance(n, (ast.AnnAssign, ast.AugAssign)) else [])
            for t in targets:
                if isinstance(t, ast.Name) and t.id == expr.id and getattr(n, "value", None) is not None:
                    bound = True
                    kk, uu = _keys_sent(n.value, fn, funcs, seen)
                    keys |= kk
                    unres += uu
                elif isinstance(t, ast.Subscript) and getattr(t.value, "id", None) == expr.id:
                    k = _str_const(t.slice)
                    if k is None:
                        unres.append(ast.unparse(t))
                    else:
                        keys.add(k)
            if (isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute)
                    and getattr(n.func.value, "id", None) == expr.id and n.func.attr == "update"):
                for a in n.args:
                    kk, uu = _keys_sent(a, fn, funcs, seen)
                    keys |= kk
                    unres += uu
                keys |= {kw.arg for kw in n.keywords if kw.arg}
        if not bound:
            unres.append(expr.id)
        return keys, unres
    return set(), [ast.unparse(expr)]


def _client_sent_params() -> "tuple[dict[str, set[str]], dict[str, list[str]]]":
    sent: dict[str, set[str]] = {}
    unresolved: dict[str, list[str]] = {}
    for mod in sorted(_CLIENT_PKG.glob("*.py")):
        tree = ast.parse(mod.read_text(encoding="utf-8"))
        funcs: dict[str, list] = {}
        for n in ast.walk(tree):
            if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef)):
                funcs.setdefault(n.name, []).append(n)
        for fns in funcs.values():
            for fn in fns:
                for n in ast.walk(fn):
                    if (isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute)
                            and n.func.attr == "_call" and n.args and _str_const(n.args[0])):
                        method = _str_const(n.args[0])
                        keys, unres = _keys_sent(n.args[1] if len(n.args) > 1 else None,
                                                 fn, funcs, frozenset())
                        sent.setdefault(method, set()).update(keys)
                        if unres:
                            unresolved.setdefault(f"{mod.name}:{fn.name}:{method}", []).extend(unres)
    return sent, unresolved


def _server_error_codes() -> dict[str, int]:
    found = [(name, int(code)) for _, _, src in _module_sources()
             for name, code in re.findall(r'constexpr int32 RsErr_(\w+)\s*=\s*(-\d+);', src)]
    codes = dict(found)
    assert len(codes) == len(found), f"an RsErr_ constant is defined more than once: {sorted(found)}"
    return codes


def _client_wire_methods() -> set[str]:
    # Scan the whole package: thermal.py (2026-08-31) was the first module
    # outside core.py to send wire calls (via self._c._call), and a core-only
    # scan silently stopped covering the client's real surface.
    out: set[str] = set()
    for mod in sorted(_CLIENT_PKG.glob("*.py")):
        src = mod.read_text(encoding="utf-8")
        out |= set(re.findall(r'_call\(\s*"(\w+)"', src))
    return out


def test_parser_sees_the_registry():
    # Guard the parser itself: if someone reshapes RegisterAll, this fails
    # first with a clear message instead of the equality tests passing vacuously.
    assert len(_server_methods()) >= 18, _server_methods()


def test_schema_methods_match_server_registry_exactly():
    schema_methods = set(_schema()["methods"].keys())
    server_methods = _server_methods()
    assert schema_methods == server_methods, (
        f"schema-only: {sorted(schema_methods - server_methods)}; "
        f"server-only (undocumented!): {sorted(server_methods - schema_methods)}")


def test_schema_declares_every_method_closed():
    # The server refuses an unknown params key BECAUSE the method's params schema says
    # additionalProperties:false (it checks every call against the schema; there is no other list).
    # A method whose params schema omitted it would accept any key, silently.
    open_methods = [m for m, d in _schema()["methods"].items()
                    if (d.get("params") or {}).get("additionalProperties") is not False]
    assert not open_methods, open_methods


def test_client_sends_only_declared_params():
    # The client side of strict params: a key the client sends that the method does not declare is now a
    # -32602 at runtime. Fix the CALLER, never widen the server's set to absorb it.
    sent, unresolved = _client_sent_params()
    assert not unresolved, f"cannot tell which params keys these calls send: {unresolved}"
    assert len(sent) >= 18, sorted(sent)   # the scan itself found the client's calls
    extra = {m: sorted(keys - _schema_params(m)) for m, keys in sent.items() if keys - _schema_params(m)}
    assert not extra, f"client sends undeclared params keys (a -32602 at runtime): {extra}"


def test_find_sensor_addresses_the_host_by_adr0024_name():
    # The host is matched by its ADR-0024 name (RS_Name, else FName), never the editor
    # label, and the param says so. find_actors reports that name so a handle-based call sends it.
    assert _schema_params("find_sensor") == {"host_name", "sensor_name", "type_name"}
    item = _schema()["methods"]["find_actors"]["returns"]["properties"]["actors"]["items"]
    assert "addressable_name" in item["required"], item["required"]


def test_client_calls_only_registered_methods():
    unknown = _client_wire_methods() - _server_methods()
    assert not unknown, f"client calls methods the server never registers: {sorted(unknown)}"


def test_schema_error_codes_match_constants():
    # A code is found as a whole token, and the reserved-range text "-32000..-32099" is not
    # searched: a substring test passed -32099 (the range's end), -3200 (a prefix of -32000) and
    # every other substring of the description's numbers (testbed 2.1e review).
    desc = _schema()["description"]
    assert "-32000..-32099" in desc, "the reserved-range text moved: update this test"
    haystack = desc.replace("-32000..-32099", "")
    for name, code in _server_error_codes().items():
        if code in (-32600, -32602, -32603):
            continue  # standard JSON-RPC codes, asserted by the spec not the desc
        assert re.search(rf"(?<![\d.]){re.escape(str(code))}(?!\d)", haystack), (
            f"RsErr_{name} = {code} missing from schema ERROR CONVENTIONS")


def _server_reasons() -> list[str]:
    # The constants of `namespace RsReason` (every block of it, wherever it is written).
    out: list[str] = []
    for _, _, src in _module_sources():
        for m in re.finditer(r'\bnamespace\s+RsReason\s*\{', src):
            out += re.findall(r'inline constexpr const TCHAR\* \w+\s*=\s*TEXT\("(\w+)"\);', _brace_body(src, m.end() - 1))
    return out


def test_every_method_declares_its_errors():
    # testbed 2.1d A1: every method lists the codes its handler can return -- an empty list
    # included (describe, get_world_status never fail) -- so a reader never has to guess.
    missing = sorted(m for m, d in _schema()["methods"].items()
                     if not isinstance(d.get("errors"), list)
                     or not all(isinstance(c, int) for c in d["errors"]))
    assert not missing, f"methods without an 'errors' list of codes: {missing}"


def test_error_reasons_match_the_server():
    # Every error.data.reason the server sends is a constant in SensorApiReasons.h; the schema
    # describes each in definitions.error_data's x-reasons. Neither may hold one the other lacks.
    reasons = _server_reasons()
    assert len(reasons) >= 40, reasons          # the parser sees the list
    assert len(reasons) == len(set(reasons)), sorted(r for r in reasons if reasons.count(r) > 1)
    described = set(_schema()["definitions"]["error_data"]["x-reasons"])
    assert set(reasons) == described, (
        f"server-only (undescribed!): {sorted(set(reasons) - described)}; "
        f"schema-only: {sorted(described - set(reasons))}")


def _strip_comments(src: str) -> str:
    """C++ source with every comment blanked to spaces (newlines kept, so offsets still match the
    source), string and character literals left as they are -- so a code named in a comment is not
    read as one the code returns."""
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith("//", i):
            j = src.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("".join(ch if ch == "\n" else " " for ch in src[i:j]))
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == "\\" else 1
            out.append(src[i:j + 1])
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def _brace_body(src: str, open_at: int) -> str:
    """The text from the '{' at `open_at` to its matching '}' (comments already stripped)."""
    depth, i = 0, open_at
    while i < len(src):
        if src[i] in "\"'":
            q, i = src[i], i + 1
            while src[i] != q:
                i += 2 if src[i] == "\\" else 1
        elif src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[open_at:i + 1]
        i += 1
    raise AssertionError(f"unbalanced braces from offset {open_at}")


# A function definition in a handler file, at any indent: its name, then its parameter list, then the
# opening brace on the next line at the indent of the line the definition starts on.
_FUNC_DEF = re.compile(r"^([ \t]*)(?!return\b|if\b|else\b|for\b|while\b|switch\b)[\w:<>,*& ]+?\b(\w+)\(([^;{}]*)\)\s*(?:const\s*)?\n\1\{",
                       re.M)


def _handler_error_codes() -> "tuple[dict[str, set[int]], dict[str, list[str]]]":
    """For each registered method, the error codes its handler can return: every RsErr_ constant
    its factory's body names, and those of every function in the file it calls, transitively --
    minus a code the factory marks `errors-unreachable RsErr_<name>` (a helper's code that cannot
    happen at that call; the marker says why). Also, per method, the codes its markers removed, so a
    stale marker (one that removes nothing) fails. The handler files are the module's files whose code
    names an RsErr_ code or registers a method; a function name defined in two of them is read as one."""
    codes = _server_error_codes()
    bodies: dict[str, str] = {}
    raw_bodies: dict[str, str] = {}
    handler_files = [(raw, src) for _, raw, src in _module_sources()
                     if "RsErr_" in src or 'RegisterMethod(TEXT("' in src]
    for raw, src in handler_files:
        for m in _FUNC_DEF.finditer(src):
            body = _brace_body(src, m.end() - 1)
            bodies[m.group(2)] = bodies.get(m.group(2), "") + body
            raw_bodies[m.group(2)] = raw_bodies.get(m.group(2), "") + raw[m.end() - 1:m.end() - 1 + len(body)]
    direct = {f: {codes[c] for c in re.findall(r"\bRsErr_(\w+)", b)} for f, b in bodies.items()}
    calls = {f: {c for c in re.findall(r"\b(\w+)\s*\(", b) if c in bodies and c != f} for f, b in bodies.items()}

    def reach(f: str, seen: frozenset) -> set:
        out = set(direct[f])
        for g in calls[f] - seen:
            out |= reach(g, seen | {f})
        return out

    registry = {method: factory for _, src in handler_files
                for method, factory in re.findall(r'RegisterMethod\(TEXT\("(\w+)"\),.*?(Make\w+)\(&Sub\)\)', src, re.S)}
    derived, removed = {}, {}
    for method, factory in registry.items():
        marked = {codes[c] for c in re.findall(r"errors-unreachable RsErr_(\w+)", raw_bodies[factory])}
        reachable = reach(factory, frozenset())
        removed[method] = {c: c in reachable for c in marked}
        derived[method] = reachable - marked
    return derived, removed


def test_errors_lists_name_only_codes_that_exist():
    # testbed 2.1d D2: a code in a method's errors list is one the server defines (an RsErr_ constant).
    defined = set(_server_error_codes().values())
    bad = {m: sorted(set(d["errors"]) - defined) for m, d in _schema()["methods"].items()
           if set(d["errors"]) - defined}
    assert not bad, f"errors lists naming codes the server does not define: {bad}"


def test_errors_lists_equal_the_codes_each_handler_returns():
    # testbed 2.1d D, RS ADR-0044 decision 8: a method's errors list is EXACTLY what its handler can send -- a code it lists
    # and cannot send misleads a client's handling (attach_sensor's -32011), one it sends and does not
    # list surprises it. The dispatch refusals stay out (ERROR CONVENTIONS); they are not the handler's.
    derived, removed = _handler_error_codes()
    assert set(derived) == _server_methods(), sorted(_server_methods() - set(derived))
    # The parser follows helpers: configure_sensor's -32011 is ApplyJsonConfig's, not its own body's.
    assert -32011 in derived["configure_sensor"] and -32004 in derived["configure_sensor"], derived["configure_sensor"]
    assert removed["attach_sensor"] == {-32011: True}, removed["attach_sensor"]   # the parser sees the marker
    stale = {m: sorted(c for c, hit in r.items() if not hit) for m, r in removed.items() if not all(r.values())}
    assert not stale, f"errors-unreachable markers that remove a code the handler cannot return anyway: {stale}"
    bad = {}
    for method, got in derived.items():
        listed = set(_schema()["methods"][method]["errors"])
        if listed != got:
            bad[method] = {"listed_not_returned": sorted(listed - got), "returned_not_listed": sorted(got - listed)}
    assert not bad, bad


def test_pin_thermal_level_declares_the_ownership_refusal():
    # H8e: an actor_override pin whose actor's temperature is owned by a component or
    # by a data texture that LOADS is refused with the RS code -32008, not the generic
    # -32602 -- the params were well formed, the world said no. The declaration and the
    # handler must not drift: -32008 has to be BOTH in the method's errors list and in
    # the ERROR CONVENTIONS block (the latter is covered by the constants test above).
    errors = _schema()["methods"]["pin_thermal_level"]["errors"]
    assert -32008 in errors, errors
    codes = _server_error_codes()
    assert codes.get("ThermalLevelOwnedElsewhere") == -32008, codes


def test_configure_sensor_declares_the_session_fixed_refusal():
    # testbed 2.1c C1: configure_sensor naming a session-fixed field (ImageWidth, ImageHeight,
    # the cube's FaceResolution) of a sensor a running session records is refused with the RS
    # code -32011 before anything is written. The declaration and the handler must not drift:
    # -32011 has to be BOTH in the method's errors list and in the ERROR CONVENTIONS block (the
    # latter is covered by the constants test above), and the config_object says which fields.
    errors = _schema()["methods"]["configure_sensor"]["errors"]
    assert -32011 in errors, errors
    codes = _server_error_codes()
    assert codes.get("SessionFixed") == -32011, codes
    config_desc = _schema()["definitions"]["config_object"]["description"]
    assert "SESSION-FIXED." in config_desc, "config_object lost its SESSION-FIXED paragraph"
    session_fixed = config_desc.split("SESSION-FIXED.", 1)[1]
    for field in ("ImageWidth", "ImageHeight", "FaceResolution"):
        assert f"'{field}'" in session_fixed, field


def test_pin_level_docstring_does_not_send_the_client_to_rescan_actor():
    # set_actor_tags calls NotifyActorMutated synchronously (component synthesis +
    # RescanActor), so "then rescan_actor" told the client to make a call the previous
    # one already made. Dropped from the refusal message, the schema and the docstring.
    from rs_client import thermal as _thermal
    assert "rescan_actor" not in (_thermal.ThermalOps.pin_level.__doc__ or "")
    assert "then rescan_actor" not in _schema()["methods"]["pin_thermal_level"]["description"]


def test_schema_version_matches_cpp_constant():
    m = _only_match(r'SchemaVersion\s*=\s*TEXT\("([^"]+)"\)', "the C++ SchemaVersion constant")
    assert _schema().get("version") == m.group(1), (
        f"schema version {_schema().get('version')!r} != C++ SchemaVersion {m.group(1)!r}")


def test_start_recording_declares_no_start_frame_number():
    # Deleted (a recording is one start to one stop, its frames numbered from 0): undeclared, the server's params check
    # refuses it as unknown_param (RealisticSensors.Api.Schema.FallbacksRefused); the client may not send it
    # (test_client_sends_only_declared_params).
    props = _schema()["methods"]["start_recording"]["params"]["properties"]
    assert "start_frame_number" not in props, "start_frame_number is deleted, not deprecated"


def test_find_actors_declares_exact_label_filter():
    # client._filter_params sends "label" (exact match); the server parses it
    # (Api/Handlers/ActorHandlers.cpp TryGetStringField("label")) -- the schema must too.
    props = _schema()["methods"]["find_actors"]["params"]["properties"]
    assert "label" in props, "find_actors 'label' (exact) filter missing from schema"


def test_get_thermal_inputs_declares_both_selectors():
    # rs.thermal.get_inputs sends 'actor' OR the level-key trio; the schema has
    # additionalProperties:false and the dispatcher enforces it, so an undeclared one is
    # a -32602 at runtime.
    props = _schema()["methods"]["get_thermal_inputs"]["params"]["properties"]
    for key in ("actor", "scope", "name", "class_id"):
        assert key in props, f"get_thermal_inputs '{key}' missing from schema"


def test_get_thermal_inputs_declares_the_tier1_labels():
    # The method resolves TIER-1 inputs for every registered component, but the
    # solver only uses that resolution for a Tier-1, non-skip, non-directional one.
    # These three labels are how a reader tells the difference; without them the
    # entry reads as "what the solver used" when it is not.
    props = _schema()["definitions"]["thermal_inputs_provenance"]["properties"]
    for key in ("dynamics_mode", "directional", "skip_dynamics"):
        assert key in props, f"thermal_inputs_provenance '{key}' missing from schema"


def test_get_thermal_inputs_returns_the_whole_eq_input_struct():
    # The point of the method is that it returns what the SOLVER used. If a field
    # is added to FThermalEqInputs and not to the wire, this is what notices.
    req = set(_schema()["definitions"]["thermal_eq_inputs"]["required"])
    m = _only_match(r'^struct\s+(?:\w+_API\s+)?FThermalEqInputs\s*\{', "the definition of struct FThermalEqInputs")
    body = _brace_body(m.string, m.end() - 1)
    fields = re.findall(r'^\s*(?:float|int32|bool)\s+(\w+)', body, re.M)
    # RS ADR-0066: the evaporation and the falling rain of a level's wet surface. The entry's inputs are the dry surface's
    # and a component's, where the resolvers set all four to 0; the wet one has its own entry, `wet`.
    of_the_wet_surface = {"EvapHWPerM2K", "EvapTC", "RainHWPerM2K", "RainTC"}
    assert of_the_wet_surface <= set(fields), "a wet surface's input was renamed: say here what it is called now"
    fields = [f for f in fields if f not in of_the_wet_surface]
    assert len(fields) == len(req), (
        f"FThermalEqInputs has {len(fields)} fields {sorted(fields)}; "
        f"schema declares {len(req)}: {sorted(req)}")


def test_wetness_frac_is_settable_from_minus_one_to_one():
    # RS ADR-0066: -1 = from the rain, 0 to 1 = by hand. The server's own range is the same (ThermalEnvFormat.cpp).
    change = _schema()["definitions"]["env_weather_change"]["properties"]["wetness_frac"]["oneOf"][0]
    assert (change["minimum"], change["maximum"]) == (-1, 1)
    m = _only_match(r'\{\s*E::Wetness_frac,\s*EKind::Number,\s*&O::Wetness_frac,\s*([-\d.]+),\s*([-\d.]+)\s*\}', "the format's row of Wetness_frac")
    assert (float(m.group(1)), float(m.group(2))) == (-1.0, 1.0)


def test_a_wet_level_entry_names_what_the_server_writes():
    # An optional object of the level entry: the builder writes it only while the level has a wet surface.
    level = _schema()["methods"]["get_thermal_inputs"]["returns"]["properties"]["levels"]["items"]
    assert "wet" not in level["required"]
    m = _only_match(r'^void\s+RS::ThermalInputs::FillLevelEntry\(', "the definition of FillLevelEntry")
    body = _brace_body(m.string, m.string.index("{", m.end()))
    written = re.findall(r'Wet->SetNumberField\(TEXT\("(\w+)"\)', body)
    assert sorted(written) == sorted(level["properties"]["wet"]["required"]) == ["t_c", "water_mm", "wet_share"]
