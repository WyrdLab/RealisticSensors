"""In-editor probe for the M5 overwrite-safety fix (run via -ExecutePythonScript).

Exercises create_sequence directly, in one editor session:
  S1  fresh path            -> created AND stamped with RenderAPI.Generated
  S2  re-create same path   -> replaced without force (tag honored)
  S3  untagged asset        -> REFUSED; asset survives byte-for-byte (marker tag kept)
  S4  untagged + force      -> replaced; marker gone, generated tag present
  S5  leave a second untagged asset behind for the config-level runs (B/C/D)

Writes {"pass": bool, "checks": {...}} to
Saved/RealisticSensors/M5Probe/probe_result.json. Tag persistence across editor
restarts and the config-key threading are covered by the separate config runs.
"""
import json
import sys
from pathlib import Path

import unreal

_RENDER_API = Path(__file__).resolve().parents[2]
if str(_RENDER_API) not in sys.path:
    sys.path.insert(0, str(_RENDER_API))
import sequence as seq

GEN = "/Game/Temp/M5_Gen"
HAND = "/Game/Temp/M5_Hand"
HAND2 = "/Game/Temp/M5_Hand2"
MARKER = "M5.HandMarker"
EAL = unreal.EditorAssetLibrary

checks = {}


def make_hand_authored(path):
    """A LevelSequence made the way a user would - no render_api tag."""
    if EAL.does_asset_exist(path):
        EAL.delete_asset(path)
    tools = unreal.AssetToolsHelpers.get_asset_tools()
    pkg, name = path.rsplit("/", 1)
    asset = tools.create_asset(asset_name=name, package_path=pkg,
                               asset_class=unreal.LevelSequence,
                               factory=unreal.LevelSequenceFactoryNew())
    EAL.set_metadata_tag(asset, MARKER, "1")
    EAL.save_asset(path)
    return asset


def tag_of(path, tag):
    a = EAL.load_asset(path)
    return str(EAL.get_metadata_tag(a, tag)) if a else None


# clean slate
for p in (GEN, HAND, HAND2):
    if EAL.does_asset_exist(p):
        EAL.delete_asset(p)

# S1: fresh create -> tagged
s1 = seq.create_sequence(GEN, 1.0, 12, openSequence=False)
checks["s1_created"] = s1 is not None
checks["s1_tagged"] = tag_of(GEN, seq.SEQUENCE_GENERATED_TAG) == "true"

# S2: re-create over our own asset, no force -> replaced
s2 = seq.create_sequence(GEN, 1.0, 12, openSequence=False)
checks["s2_replaced"] = s2 is not None and EAL.does_asset_exist(GEN)

# S3: untagged asset, no force -> refused, asset + marker survive
make_hand_authored(HAND)
s3 = seq.create_sequence(HAND, 1.0, 12, openSequence=False)
checks["s3_refused"] = s3 is None
checks["s3_survives"] = EAL.does_asset_exist(HAND)
checks["s3_marker_kept"] = tag_of(HAND, MARKER) == "1"
checks["s3_still_untagged"] = tag_of(HAND, seq.SEQUENCE_GENERATED_TAG) != "true"

# S4: untagged asset + force -> replaced and now ours
s4 = seq.create_sequence(HAND, 1.0, 12, openSequence=False, force_overwrite=True)
checks["s4_replaced"] = s4 is not None
checks["s4_marker_gone"] = tag_of(HAND, MARKER) != "1"
checks["s4_tagged"] = tag_of(HAND, seq.SEQUENCE_GENERATED_TAG) == "true"

# S5: fresh untagged asset for the cross-restart config runs
make_hand_authored(HAND2)
checks["s5_hand2_ready"] = (EAL.does_asset_exist(HAND2)
                            and tag_of(HAND2, MARKER) == "1")

result = {"pass": all(checks.values()), "checks": checks}
out = Path(unreal.Paths.project_saved_dir()) / "RealisticSensors" / "M5Probe"
out.mkdir(parents=True, exist_ok=True)
(out / "probe_result.json").write_text(json.dumps(result, indent=1))
unreal.log(f"M5 probe result: {json.dumps(result)}")
