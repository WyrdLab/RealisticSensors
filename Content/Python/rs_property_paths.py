"""rs_property_paths.py — UE-Python property-setting toolkit.

A dotted-path / nested-dict mechanism for applying property values to UObjects (actors,
components, sub-objects). Names match the UE C++ name exactly — PascalCase, no translation —
so what you type matches what you see in the Details panel and the source.

Two callers consume this:
  - render_api.keyframes.apply_initial_variables (the sequencer authoring tool)
  - setup_stage.py (the M3.10.x stage harness; the testbed's Content/Python since testbed plan 2.2a)
The bulk of this module is lifted from render_api.keyframes; once render_api migrates to
import from here, the in-place copy in `keyframes.py` is deleted.

Usage:

    from rs_property_paths import apply_properties

    apply_properties(actor_or_component, {
        "FloatValue":               2.5,
        "BoolValue":                True,
        "CameraComponent.CurrentFocalLength": 35.0,    # dotted: component → property
        "Config.SourceMode":        "Material",         # dotted: struct → field
        "Config":  {"MinDisplayTemp_C": 0.0,            # nested: struct via dict
                    "MaxDisplayTemp_C": 60.0},
        "ExplicitType": {"type": "float", "value": 100} # explicit-type escape hatch
    })

Path semantics (matches render_api's existing convention):
  - First segment may be a *component* on the target (tried by editor label, then by class
    name). If found, traversal continues on that component.
  - Otherwise, the segment is a UPROPERTY on the target.
  - A single segment → direct `set_editor_property(name, value)`.
  - Two segments (with the first being a struct UPROPERTY) → `Struct.Field`, applied via
    get-mutate-set to preserve other fields on the struct.
  - A dict value on a struct UPROPERTY → `import_text` bulk-set, preserving unspecified fields.

Cap: the parser handles at most two dot levels (Component.Property or Struct.Field). Deeper
paths (Component.SubComponent.Property, Struct.SubStruct.Field) are not yet supported.

TODO(refactor): generalise to recursive descent so paths of arbitrary depth work.
TODO(refactor): once render_api migrates to use this module, delete the in-place copies in
                `ExternalAssets/render_api/keyframes.py` (lines ~290-475).
"""

import unreal


# ---------------------------------------------------------------------------
# Value parsing
# ---------------------------------------------------------------------------
def is_explicit_type(value):
    """Check if value is the explicit type format: {"type": "float", "value": 100}."""
    return isinstance(value, dict) and set(value.keys()) == {"type", "value"}


def is_struct_dict(value):
    """A dict that should be treated as a struct payload (not the explicit-type form)."""
    return isinstance(value, dict) and not is_explicit_type(value)


def _camel_to_shouty_snake(name: str) -> str:
    """`Material` → `MATERIAL`. `SkipDynamics` → `SKIP_DYNAMICS`. Used to match UE Python's
    SHOUTY_SNAKE_CASE convention for enum member names against C++ PascalCase enumerators."""
    out: list[str] = []
    for i, ch in enumerate(name):
        if i > 0 and ch.isupper() and name[i - 1].islower():
            out.append("_")
        out.append(ch.upper())
    return "".join(out)


def _try_resolve_enum_string(value: str):
    """If `value` looks like `EnumName.Member` and `unreal.EnumName.<MEMBER>` exists, return
    that enum value. Otherwise return None.

    UE Python exposes UENUMs as `unreal.<EnumName>` (without the C++ 'E' prefix) and the
    enumerators as SHOUTY_SNAKE_CASE attributes. `set_editor_property` on an EnumProperty
    rejects plain strings — it needs the actual enum value — so this resolver lets stage
    authors write `"ThermalSourceMode.Material"` in JSON instead of looking up the int.

    Also tolerates `unreal.EnumName.Member` (no-op stripping the `unreal.` prefix).
    """
    if not isinstance(value, str) or "." not in value:
        return None
    head, _, rest = value.partition(".")
    if head == "unreal":
        head, _, rest = rest.partition(".")
    if not head.isidentifier() or not rest:
        return None
    enum_class = getattr(unreal, head, None)
    if enum_class is None:
        return None
    # Try the user's casing as-is, then UPPER, then SHOUTY_SNAKE (the UE Python convention).
    for attempt in (rest, rest.upper(), _camel_to_shouty_snake(rest)):
        if hasattr(enum_class, attempt):
            return getattr(enum_class, attempt)
    return None


def parse_variable_value(value):
    """Coerce a raw JSON value to (parsed_value, type_string).

    Handles inferred typing, the explicit-type escape hatch, and `EnumName.Member` dotted
    strings (so JSON authors don't have to know enum int values):
        100                         → (100.0, "float")
        "Material"                  → ("Material", "str")
        "ThermalSourceMode.Material" → (unreal.ThermalSourceMode.MATERIAL, "enum")
        {"type": "float", "value": 100} → (100.0, "float")

    Type inference returns one of 'float' | 'bool' | 'str' | 'enum'. bool is checked before
    int/float because `bool` is a subclass of `int` in Python.

    DEBT: doesn't recognise 3-element numeric lists as FVector / FRotator / FColor. Callers
    that pass Vector/Rotator-typed properties have to use the struct-dict form
    ({"X": 0, "Y": 0, "Z": 0}) or build a `unreal.Vector(...)` outside this module first.
    """
    if isinstance(value, dict) and set(value.keys()) == {"type", "value"}:
        type_str = value["type"].lower()
        raw_value = value["value"]
        if type_str == "float":
            return float(raw_value), "float"
        elif type_str == "bool":
            return bool(raw_value), "bool"
        elif type_str in ("str", "string"):
            return str(raw_value), "str"
        elif type_str == "enum":
            resolved = _try_resolve_enum_string(str(raw_value))
            if resolved is not None:
                return resolved, "enum"
            unreal.log_warning(f"[rs_property_paths] explicit enum {raw_value!r} did not resolve "
                               f"via unreal.<EnumName>.<MEMBER>; falling back to str")
            return str(raw_value), "str"
        elif type_str == "asset":
            # Object-reference property (e.g. Config.MaterialLibrary, a UDataAsset): load the
            # asset by path so set_editor_property gets a UObject, not a path string. Editor
            # Python only (the headless harness runs in-editor). NAME_None / empty → None.
            path = str(raw_value).strip()
            if not path:
                return None, "asset"
            obj = unreal.load_asset(path)
            if obj is None:
                unreal.log_warning(f"[rs_property_paths] asset {path!r} failed to load; setting None")
            return obj, "asset"
        else:
            unreal.log_warning(f"[rs_property_paths] unknown explicit type {type_str!r}, treating as str")
            return str(raw_value), "str"

    # Type inference. bool before int because bool is subclass of int.
    if isinstance(value, bool):
        return value, "bool"
    if isinstance(value, (int, float)):
        return float(value), "float"
    if isinstance(value, str):
        # Try enum-reference detection first ("ThermalSourceMode.Material" → enum value).
        # If it doesn't look like an enum reference, fall through to plain string.
        resolved = _try_resolve_enum_string(value)
        if resolved is not None:
            return resolved, "enum"
        return value, "str"
    unreal.log_warning(f"[rs_property_paths] cannot infer type for {value!r}, treating as str")
    return str(value), "str"


# ---------------------------------------------------------------------------
# Struct setters (preserve unspecified fields on the struct)
# ---------------------------------------------------------------------------
def dict_to_struct_text(d):
    """Render a dict as a UE struct-text literal: (Key=Value,Key2=Value2).

    Used by `try_set_struct_from_dict`'s `import_text` path. Skips the legacy `_struct`
    marker key for backwards compatibility with old render_api configs.

    DEBT: doesn't escape special characters (quotes, parens) inside string values. Fine for
    typical config values (enum names, paths, simple numerics) but watch out for free-text.
    """
    parts = []
    for k, v in d.items():
        if k == "_struct":
            continue
        if isinstance(v, bool):
            parts.append(f"{k}={v}")
        elif isinstance(v, str):
            parts.append(f'{k}="{v}"')
        elif isinstance(v, dict):
            parts.append(f"{k}={dict_to_struct_text(v)}")
        else:
            parts.append(f"{k}={v}")
    return "(" + ",".join(parts) + ")"


def try_set_struct_from_dict(target, prop_name, value_dict):
    """Set a struct UPROPERTY's fields from a dict. Preserves fields not in the dict.

    Uses UE's `import_text` on the struct (faster than N get-modify-sets, atomic). Returns
    True on success. On failure (struct doesn't support import_text, or the literal is
    malformed), logs a warning and returns False — caller may want to fall back.
    """
    try:
        current = target.get_editor_property(prop_name)
        if not hasattr(current, "import_text"):
            return False
        current.import_text(dict_to_struct_text(value_dict))
        target.set_editor_property(prop_name, current)
        return True
    except Exception as e:
        unreal.log_warning(f"[rs_property_paths] struct-from-dict failed for {prop_name!r}: {e}")
        return False


def try_set_struct_field(target, struct_name, field_name, value):
    """Set a single field on a struct UPROPERTY via get-modify-set. Preserves other fields.

    UE Python passes structs by value, so we have to read the struct, mutate the local copy,
    then write the whole struct back. Returns True on success.
    """
    try:
        struct_val = target.get_editor_property(struct_name)
        if isinstance(value, bool):
            struct_val.set_editor_property(field_name, value)
        elif isinstance(value, (int, float)):
            try:
                struct_val.set_editor_property(field_name, float(value))
            except Exception:
                struct_val.set_editor_property(field_name, int(value))
        else:
            struct_val.set_editor_property(field_name, value)
        target.set_editor_property(struct_name, struct_val)
        return True
    except Exception as e:
        unreal.log_warning(f"[rs_property_paths] struct-field set failed for "
                           f"{struct_name!r}.{field_name!r}: {e}")
        return False


# ---------------------------------------------------------------------------
# Component resolution (for actor-rooted paths)
# ---------------------------------------------------------------------------
def find_component_by_label(actor, label):
    """Walk the actor's components, return the first whose `get_name()` matches `label`."""
    if not actor:
        return None
    for comp in actor.get_components_by_class(unreal.ActorComponent):
        if comp and comp.get_name() == label:
            return comp
    return None


def find_component_by_class_name(actor, class_name):
    """Walk the actor's components, return the first of the given class name (no U/A prefix)."""
    if not actor:
        return None
    # CineCameraActor: special-case getter exists and is more reliable than scan-by-class
    # (render_api's historical workaround).
    if class_name == "CineCameraComponent":
        try:
            return actor.get_cine_camera_component()
        except Exception:
            pass
    for comp in actor.get_components_by_class(unreal.ActorComponent):
        if comp and comp.get_class().get_name() == class_name:
            return comp
    return None


def resolve_property_target(target_obj, path):
    """Parse the leading segment of `path` against `target_obj`'s components.

    If `target_obj` is an Actor, the leading segment may name a component (by editor label
    OR by class name). If matched, returns `(component, remaining_path)`. Otherwise (and for
    non-Actor targets) returns `(target_obj, path)` unchanged.

    For non-Actor targets (e.g., when applying properties to a sensor component directly),
    component-traversal is skipped — every path is interpreted on the component itself.
    """
    if "." not in path or not isinstance(target_obj, unreal.Actor):
        return target_obj, path
    head, rest = path.split(".", 1)
    component = find_component_by_label(target_obj, head)
    if component is None:
        component = find_component_by_class_name(target_obj, head)
    if component is None:
        return target_obj, path   # not a component reference — let the property setter try
    return component, rest


# ---------------------------------------------------------------------------
# Top-level: apply a properties dict
# ---------------------------------------------------------------------------
def _norm_segment(segment: str) -> str:
    """One path segment as `set_editor_property` would match it: case and underscores ignored, so
    `ImageWidth` and `image_width` are one name."""
    return segment.replace("_", "").lower()


def _norm_path(path: str) -> str:
    return ".".join(_norm_segment(seg) for seg in path.split(".") if seg)


def _preset_owned_paths(host) -> set:
    """The paths `host`'s ASSIGNED hardware preset owns (its C++ `GetPresetOwnedPaths()`, the list the
    preset's stamp writes), normalized (`_norm_path`), with each `bName` segment also without its `b`
    (UE Python's name for a bool UPROPERTY drops it). Empty for a host without presets or without one
    assigned."""
    getter = getattr(host, "get_preset_owned_paths", None)
    if getter is None:
        return set()
    owned = set()
    for path in getter():
        segments = str(path).split(".")
        variants = [[seg] + ([seg[1:]] if len(seg) > 1 and seg[0] == "b" and seg[1].isupper() else [])
                    for seg in segments]
        combos = [[]]
        for options in variants:
            combos = [c + [o] for c in combos for o in options]
        owned.update(_norm_path(".".join(c)) for c in combos)
    return owned


def _is_preset_key(prop_path: str) -> bool:
    return _norm_path(prop_path) == "sensorpreset"


def apply_properties(target, properties):
    """Apply a `{path: value}` dict to `target` (any UObject — Actor or Component).

    Keys are PascalCase property paths (matching UE's C++ names) with optional dotted
    component or struct traversal. Values are raw JSON values (auto-typed) or dicts (for
    struct payloads or explicit-type values).

    Returns a `(n_ok, n_fail)` tuple — count of properties applied successfully vs failed.
    Failures are logged as warnings but don't raise; partial application is allowed.

    A HARDWARE PRESET LOCKS THE FIELDS IT OWNS (testbed 2.1d T5, as attach_sensor / configure_sensor
    refuse them with -32012): on a sensor whose `SensorPreset` is set, a key naming a field that preset
    owns (`GetPresetOwnedPaths()`; a struct dict's members count) is NOT applied — an Error each, counted
    in `n_fail`: the preset stamps it when the sensor initializes, so the stage would bake a value that
    is never in force. A `SensorPreset` key in the same dict is applied FIRST, so it is the preset that
    counts: `{"SensorPreset": {"type": "asset", "value": ""}, "ScanConfig.Channels": 32}` clears the
    preset and sets the field.

    Examples:
        # On an Actor: dotted path resolves first segment as component.
        apply_properties(actor, {
            "CineCameraComponent.CurrentFocalLength": 35.0,
            "Config.SourceMode": "Material",
        })

        # On a Component: dotted path is always Struct.Field.
        apply_properties(sensor_component, {
            "Config.SourceMode": "Material",
            "Config.MaxDisplayTemp_C": 60.0,
            "bExportAllDebugChannels": False,
        })
    """
    if not properties:
        return 0, 0
    n_ok, n_fail = 0, 0
    label_for_log = target.get_actor_label() if isinstance(target, unreal.Actor) else target.get_name()

    # The preset first (above): the lock is judged against the preset the call leaves assigned.
    items = list(properties.items())
    resolved = [(path, raw_value, *resolve_property_target(target, path)) for path, raw_value in items]
    resolved.sort(key=lambda r: 0 if r[2] is not None and _is_preset_key(r[3]) else 1)
    owned_by_host: dict = {}

    for path, raw_value, host, prop_path in resolved:
        if host is None:
            unreal.log_warning(f"[rs_property_paths] {path!r} on {label_for_log}: component not resolved")
            n_fail += 1
            continue

        if not _is_preset_key(prop_path):
            key = host.get_path_name()
            if key not in owned_by_host:
                owned_by_host[key] = _preset_owned_paths(host)
            owned = owned_by_host[key]
            named = ([f"{prop_path}.{k}" for k in raw_value] if "." not in prop_path and is_struct_dict(raw_value)
                     else [prop_path])
            locked = [p for p in named if _norm_path(p) in owned]
            if locked:
                preset = host.get_editor_property("sensor_preset")
                unreal.log_error(f"[rs_property_paths] {path!r} on {label_for_log}: {', '.join(locked)} is owned by the "
                                 f"preset {preset.get_path_name() if preset else '?'} (it sets it when the sensor "
                                 "initializes); clear SensorPreset to set it by hand -- not applied")
                n_fail += 1
                continue

        # Struct.Field form on the (post-component-resolution) host
        if "." in prop_path:
            struct_name, field_name = prop_path.split(".", 1)
            if is_struct_dict(raw_value):
                unreal.log_warning(f"[rs_property_paths] {path!r} on {label_for_log}: "
                                   "dict value on a Struct.Field path is ambiguous; skipping")
                n_fail += 1
                continue
            value, _ = parse_variable_value(raw_value)
            if try_set_struct_field(host, struct_name, field_name, value):
                n_ok += 1
            else:
                n_fail += 1
            continue

        # Bulk struct-from-dict on a struct UPROPERTY
        if is_struct_dict(raw_value):
            if try_set_struct_from_dict(host, prop_path, raw_value):
                n_ok += 1
                continue
            unreal.log_warning(f"[rs_property_paths] {path!r} on {label_for_log}: "
                               "struct-from-dict failed; check that the property is a USTRUCT")
            n_fail += 1
            continue

        # Direct UPROPERTY (with type inference / explicit-type). UE Python's
        # set_editor_property accepts either the C++ name (e.g., "bExportAllDebugChannels") or
        # the snake_case Python name ("b_export_all_debug_channels") depending on UE version /
        # property type. Try the original first; if that fails with a "Failed to find property"
        # error, retry with snake_case before giving up.
        value, _ = parse_variable_value(raw_value)
        if _try_set_editor_property(host, prop_path, value, label_for_log, path):
            n_ok += 1
        else:
            n_fail += 1

    return n_ok, n_fail


def _camel_to_snake(name: str) -> str:
    """`bExportAllDebugChannels` → `b_export_all_debug_channels`. `MaxDisplayTemp_C` →
    `max_display_temp_c`. Used as a fallback when set_editor_property rejects the C++ name."""
    out: list[str] = []
    for i, ch in enumerate(name):
        if i > 0 and ch.isupper() and name[i - 1].islower():
            out.append("_")
        out.append(ch.lower())
    return "".join(out)


def _try_set_editor_property(host, prop_path: str, value, label_for_log: str, original_path: str) -> bool:
    """set_editor_property with PascalCase + snake_case fallbacks. Returns True on success.

    Some UPROPERTYs (`bExportAllDebugChannels` is the empirical case) won't resolve under their
    C++ name in UE 5.7's Python bindings and need the snake_case form. We try the original
    first because most names work as-is, then retry with snake_case (and bool-prefix stripped:
    `bFlag` → `b_flag`, then `flag`) before logging failure.
    """
    attempts = [prop_path]
    snake = _camel_to_snake(prop_path)
    if snake != prop_path:
        attempts.append(snake)
    # For bool UPROPERTYs starting with `b`, UE Python sometimes strips the prefix:
    # `bExportAllDebugChannels` → `b_export_all_debug_channels` → `export_all_debug_channels`.
    if snake.startswith("b_") and len(snake) > 2:
        attempts.append(snake[2:])

    # Value candidates: numeric values are coerced to float upstream (infer_value_and_type),
    # but Byte/Int/enum properties (e.g. ProjectionType, a TEnumAsByte) REJECT a float and
    # need an int. Try the value as-is first (float-properties succeed here), then an int
    # fallback for whole numbers (Byte/Int/enum succeed here). float→int only when exact.
    value_candidates = [value]
    if isinstance(value, float) and value.is_integer():
        value_candidates.append(int(value))

    last_err = None
    for attempt in attempts:
        for vcand in value_candidates:
            try:
                host.set_editor_property(attempt, vcand)
                return True
            except Exception as e:
                last_err = e
    unreal.log_warning(f"[rs_property_paths] {original_path!r} on {label_for_log}: "
                       f"set_editor_property tried {attempts!r} with values {value_candidates!r}; "
                       f"last error: {last_err!r}")
    return False
