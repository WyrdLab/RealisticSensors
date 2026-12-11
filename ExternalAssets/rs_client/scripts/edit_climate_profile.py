# edit_climate_profile.py — set the sky model (and, with it, the clear-sky temperature) on a
# UThermalClimateProfile asset from a headless editor, printing the sky fields before and after.
#
# This runs INSIDE the editor's embedded Python (it imports `unreal`), unlike the rest of this
# directory, which is WSL-side. Invoke it as:
#
#   UnrealEditor-Cmd.exe <Project.uproject> -run=pythonscript \
#     -script="<this file> --asset /RealisticSensors/... [--model humidity|fixed] [--clear-sky-c N]" \
#     -unattended -nullrhi -nosplash
#
# WHY A SCRIPT AND NOT THE EDITOR UI. Same reason as `edit_thermal_library.py`: the edit has to
# be reproducible, reviewable, and readable back from a FRESH PROCESS. With no `--model` /
# `--clear-sky-c` it writes nothing and only prints — which is how the read-back is done, because
# `load_asset` inside the writing process hands back the object already in memory, so an "AFTER"
# printed there cannot tell a save that took from one that did not (a plausible
# result is the dangerous one).
#
# WHEN IT IS THE RIGHT TOOL. Under ADR-0030 a climate asset's `ClearSkyModel` defaults to
# `Humidity` and the sky is computed; `Fixed` is for a profile whose sky is KNOWN — an indoor
# ceiling, a measured value, or a stage whose whole purpose is a specified radiometric sky.
# Flipping an asset to `Fixed` merely to keep its old numbers is exactly what the ADR forbids.

import argparse
import sys

import unreal


REPORT_FIELDS = [
    ("clear_sky_model", "ClearSkyModel"),
    ("clear_sky_temperature_c", "ClearSkyTemperature_C"),
    ("cloud_cover_frac", "CloudCover_frac"),
    ("sky_openness", "SkyOpenness"),
    ("humidity_pct", "Humidity_pct"),
    ("air_temperature_mean_c", "AirTemperatureMean_C"),
    ("air_temperature_range_c", "AirTemperatureRange_C"),
]

MODELS = {
    "humidity": unreal.ClearSkyModel.HUMIDITY,
    "fixed": unreal.ClearSkyModel.FIXED,
}


def prop(obj, snake, authored):
    """`get_editor_property` wants the UHT snake_case name; fall back to the authored
    spelling for fields whose UHT name keeps it."""
    try:
        return obj.get_editor_property(snake)
    except Exception:
        return obj.get_editor_property(authored)


def dump(asset, label):
    unreal.log("[%s] %s (class %s)" % (label, asset.get_path_name(), asset.get_class().get_name()))
    for snake, authored in REPORT_FIELDS:
        unreal.log("[%s]   %-26s = %s" % (label, authored, prop(asset, snake, authored)))


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--asset", required=True, help="e.g. /RealisticSensors/SensorPresets/Thermal/Climate/DA_Climate_TemperateWinter")
    ap.add_argument("--model", choices=sorted(MODELS), default=None)
    ap.add_argument("--clear-sky-c", type=float, default=None)
    args = ap.parse_args(argv)

    # `ClearSkyTemperature_C` carries meta (ClampMin "-90", ClampMax "30") in
    # `ThermalEnvironment.h`. UE enforces that in the DETAILS PANEL, not in
    # `set_editor_property` — a scripted write of 500 lands silently and produces a sky no
    # formula could. Refuse it here rather than save it.
    CLEAR_SKY_MIN_C, CLEAR_SKY_MAX_C = -90.0, 30.0
    if args.clear_sky_c is not None and not (CLEAR_SKY_MIN_C <= args.clear_sky_c <= CLEAR_SKY_MAX_C):
        unreal.log_error("--clear-sky-c %g is outside the property's clamp [%g, %g] "
                         "(ThermalEnvironment.h) — refusing"
                         % (args.clear_sky_c, CLEAR_SKY_MIN_C, CLEAR_SKY_MAX_C))
        return 1

    # A `-run=pythonscript` commandlet starts with an Asset Registry that has NOT scanned the
    # plugin's content root, so `load_asset` fails with "could not be found in the Asset
    # Registry" on a path that is perfectly valid. Scan the asset's own directory first.
    package_dir = args.asset.rsplit("/", 1)[0]
    unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous([package_dir], True)

    asset = unreal.EditorAssetLibrary.load_asset(args.asset)
    if asset is None:
        unreal.log_error("could not load %s" % args.asset)
        return 1
    if not isinstance(asset, unreal.ThermalClimateProfile):
        unreal.log_error("%s is not a UThermalClimateProfile (got %s)"
                         % (args.asset, asset.get_class().get_name()))
        return 1

    dump(asset, "BEFORE")
    if args.model is None and args.clear_sky_c is None:
        unreal.log("[read-only] no --model / --clear-sky-c given; nothing written")
        return 0

    want_model = MODELS[args.model] if args.model else None
    if want_model is not None:
        asset.set_editor_property("clear_sky_model", want_model)
    if args.clear_sky_c is not None:
        asset.set_editor_property("clear_sky_temperature_c", args.clear_sky_c)

    # VERIFY BEFORE SAVING — a set that landed nowhere must not be recorded as a success.
    if want_model is not None and asset.get_editor_property("clear_sky_model") != want_model:
        unreal.log_error("write-back FAILED for ClearSkyModel — refusing to save")
        return 1
    if args.clear_sky_c is not None:
        got = float(asset.get_editor_property("clear_sky_temperature_c"))
        if abs(got - args.clear_sky_c) > 1e-4:
            unreal.log_error("write-back FAILED for ClearSkyTemperature_C: %s — refusing to save" % got)
            return 1

    if not unreal.EditorAssetLibrary.save_loaded_asset(asset, only_if_is_dirty=False):
        unreal.log_error("save_loaded_asset returned false for %s" % args.asset)
        return 1
    unreal.log("[save] wrote %s" % args.asset)

    # In-process AFTER. It proves the property write took, NOT that the bytes on disk carry it;
    # the real read-back is this script run again with no flags, in a new process.
    dump(asset, "AFTER (in-process)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
