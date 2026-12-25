# edit_thermal_library.py — set ONE field on ONE type of a UMaterialThermalLibrary asset, or on
# one class of a USemanticPaletteAsset, from a headless editor, and print the whole table before and after.
#
# This runs INSIDE the editor's embedded Python (it imports `unreal`), unlike the rest of
# this directory, which is WSL-side. Invoke it as:
#
#   UnrealEditor-Cmd.exe <Project.uproject> -run=pythonscript \
#     -script="<this file> --asset /Game/... --set <Type>.<Field>=<value> [...]" \
#     -unattended -nullrhi -nosplash
#
# WHY A SCRIPT AND NOT THE EDITOR UI. A `FMaterialThermal` lives inside a struct ARRAY
# (`UMaterialThermalLibrary::Types`), which the Python property API reaches only by reading
# the array out, mutating the struct COPY, and writing the array back — `get_editor_property`
# on an array element returns a copy, so an in-place `set_editor_property` on it is silently
# lost. That trap is also why the READ-BACK is a SECOND INVOCATION of this script with no
# `--set`: `load_asset` in the same process hands back the object already in memory, so an
# "AFTER" printed there cannot tell a save that took from one that did not — and a save that
# did not take looks exactly like one that did.
#
# It edits ONLY the types and fields named on the command line, and it REFUSES a type it
# cannot find rather than creating one.

import argparse
import sys

import unreal


# The fields this script is allowed to write, with their parsers. Deliberately a
# whitelist: a typo'd field name must fail loudly, not add a property to a struct.
WRITABLE = {
    "AirCouplingScale":         float,
    "GroundThermalInertia_tiu": float,
    "Emissivity":               float,
    "SolarAbsorptivity":        float,
    "SkyViewFactor":            float,
    "BulkTempOffset_C":         float,
    "AbsorptionDetail":         float,
}

# What every PRINTOUT shows, whether or not it is being written — the level-consumed set
# (MaterialThermal.h "THE LEVEL-CONSUMED FIELD SET"), which is what decides a type's physics.
REPORT_FIELDS = [
    "Emissivity",
    "SolarAbsorptivity",
    "SkyViewFactor",
    "BulkTempOffset_C",
    "ThermalInertia",
    "GroundThermalInertia_tiu",
    "AirCouplingScale",
    "bFixedTemperature",
    "FixedTemperature_C",
    "AbsorptionDetail",
]


def table_of(asset):
    """(the asset's array of entries, the entry's name property): a library's types or a palette's classes."""
    if isinstance(asset, unreal.SemanticPaletteAsset):
        return "classes", "class_name"
    return "types", "type_name"


def prop(obj, name):
    """`get_editor_property` wants the UHT name in snake_case for most fields but keeps
    the authored spelling for ones with underscores/prefixes already. Try both."""
    try:
        return obj.get_editor_property(name)
    except Exception:
        pass
    # UnrealEnginePython lowercases CamelCase into snake_case: AirCouplingScale →
    # air_coupling_scale, GroundThermalInertia_tiu → ground_thermal_inertia_tiu,
    # bFixedTemperature → b_fixed_temperature.
    snake = ""
    for i, ch in enumerate(name):
        if ch.isupper() and i > 0 and not name[i - 1].isupper() and name[i - 1] != "_":
            snake += "_"
        snake += ch.lower()
    snake = snake.replace("__", "_")
    return obj.get_editor_property(snake)


def set_prop(obj, name, value):
    try:
        obj.set_editor_property(name, value)
        return
    except Exception:
        pass
    snake = ""
    for i, ch in enumerate(name):
        if ch.isupper() and i > 0 and not name[i - 1].isupper() and name[i - 1] != "_":
            snake += "_"
        snake += ch.lower()
    snake = snake.replace("__", "_")
    obj.set_editor_property(snake, value)


def dump(asset, header):
    unreal.log("")
    unreal.log("=== %s : %s ===" % (header, asset.get_path_name()))
    array, name = table_of(asset)
    types = asset.get_editor_property(array)
    unreal.log("%-18s %s" % ("TypeName", "  ".join("%s" % f for f in REPORT_FIELDS)))
    for entry in types:
        thermal = entry.get_editor_property("thermal")
        vals = []
        for f in REPORT_FIELDS:
            v = prop(thermal, f)
            vals.append("%s=%s" % (f, ("%.4f" % v) if isinstance(v, float) else v))
        unreal.log("  %-16s %s" % (entry.get_editor_property(name), "  ".join(vals)))
    unreal.log("=== end %s (%d types) ===" % (header, len(types)))


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--asset", required=True, help="/Game/... path of the library or palette asset")
    # The engine splits the -script line at every space, quotes or not, so a name with spaces arrives in pieces.
    ap.add_argument("--set", action="append", nargs="+", default=[],
                    help="<TypeName>.<Field>=<value>, repeatable; the name may hold single spaces. With none, the script "
                         "only PRINTS — which is how the saved asset is read back, in a "
                         "second process (see the header).")
    args = ap.parse_args(argv)

    asset = unreal.EditorAssetLibrary.load_asset(args.asset)
    if asset is None:
        unreal.log_error("could not load %s" % args.asset)
        return 1

    dump(asset, "BEFORE")
    if not args.set:
        unreal.log("[read-only] no --set given; nothing written")
        return 0

    # Parse every edit first, so a bad one changes nothing.
    edits = []
    for spec in (" ".join(words) for words in args.set):
        lhs, _, raw = spec.partition("=")
        type_name, _, field = lhs.partition(".")
        if not type_name or not field or raw == "":
            unreal.log_error("malformed --set %r (want <Type>.<Field>=<value>)" % spec)
            return 1
        if field not in WRITABLE:
            unreal.log_error("field %r is not writable by this script (allowed: %s)"
                             % (field, ", ".join(sorted(WRITABLE))))
            return 1
        edits.append((type_name, field, WRITABLE[field](raw)))

    # THE ARRAY IS READ OUT, MUTATED, AND WRITTEN BACK AS A WHOLE. See the header: a
    # struct read out of a TArray is a COPY, so mutating it in place would be a no-op the
    # save would happily record as success.
    # EVERY level of this is a COPY, and each one has to be assigned back by INDEX:
    # `types[i]` yields a copy of the entry, `entry.get_editor_property("thermal")` a copy
    # of the struct inside it. Measured 2026-09-21: mutating the entry in place and writing
    # only the LIST back logged "[edit] Vegetation.AirCouplingScale : 1.0 -> 7.0", saved
    # successfully, and left the asset at 1.0 — a save that did not take, looking exactly
    # like one that did.
    array, name = table_of(asset)
    types = asset.get_editor_property(array)
    applied = 0
    for type_name, field, value in edits:
        found = False
        for i in range(len(types)):
            entry = types[i]
            if str(entry.get_editor_property(name)) != type_name:
                continue
            thermal = entry.get_editor_property("thermal")
            before = prop(thermal, field)
            set_prop(thermal, field, value)
            entry.set_editor_property("thermal", thermal)
            types[i] = entry
            unreal.log("[edit] %s.%s : %s -> %s" % (type_name, field, before, value))
            found = True
            applied += 1
            break
        if not found:
            unreal.log_error("no type named %r in %s — refusing to create one"
                             % (type_name, args.asset))
            return 1
    asset.set_editor_property(array, types)

    # VERIFY BEFORE SAVING. The write-back above is three assignments deep; if any of them
    # lands on a copy the save would record a no-op as success.
    check = asset.get_editor_property(array)
    for type_name, field, value in edits:
        got = None
        for entry in check:
            if str(entry.get_editor_property(name)) == type_name:
                got = prop(entry.get_editor_property("thermal"), field)
                break
        if got is None or abs(float(got) - float(value)) > 1e-4:
            unreal.log_error("write-back FAILED for %s.%s: asset still reads %s, wanted %s "
                             "— refusing to save" % (type_name, field, got, value))
            return 1

    if applied != len(edits):
        unreal.log_error("applied %d of %d edits" % (applied, len(edits)))
        return 1

    if not unreal.EditorAssetLibrary.save_loaded_asset(asset, only_if_is_dirty=False):
        unreal.log_error("save_loaded_asset returned false for %s" % args.asset)
        return 1
    unreal.log("[save] wrote %s" % args.asset)

    # The in-process AFTER. It proves the array write-back took, NOT that the bytes on
    # disk carry it — `load_asset` hands back the object already in memory, so nothing
    # short of a new process re-reads the package. The real read-back is this same script
    # run again with no `--set`, whose BEFORE table is a cold load of the saved file; that
    # second run is what the evidence log records.
    dump(asset, "AFTER (in-process)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
