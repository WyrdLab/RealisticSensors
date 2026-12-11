"""Post-build assertions for keyframe_pass.json — run AFTER sequence.py built
/Game/Temp/Auto_KeyframePass. Asserts in-asset: (H3) the t=1.5 transform key
holds yaw=180; (M1) the spawned camera's focal-length track exists. Writes
{"pass": bool, "checks": {...}} to the --out path (arg 1)."""
import json
import sys

import unreal

OUT = (sys.argv[1] if len(sys.argv) > 1
       else unreal.Paths.project_saved_dir() + "RealisticSensors/KeyframePass/verify_result.json")
checks = {}

seq = unreal.load_asset("/Game/Temp/Auto_KeyframePass")
checks["sequence_loaded"] = bool(seq)

yaw_held = None
focal_track_found = False
if seq:
    tick = seq.get_tick_resolution().numerator
    target_frame = int(round(1.5 * tick))          # t=1.5s in tick resolution

    def scan_tracks(tracks):
        global yaw_held, focal_track_found
        for track in tracks:
            tname = track.get_class().get_name()
            if tname == "MovieScene3DTransformTrack":
                for section in track.get_sections():
                    channels = section.get_all_channels()
                    if len(channels) < 6:
                        continue
                    yaw_channel = channels[5]       # loc XYZ, rot Roll/Pitch/Yaw
                    for key in yaw_channel.get_keys():
                        kt = key.get_time(time_unit=unreal.MovieSceneTimeUnit.TICK_RESOLUTION)
                        if abs(kt.frame_number.value - target_frame) <= 2:
                            yaw_held = key.get_value()
            else:
                try:
                    prop = track.get_property_path()
                except Exception:
                    try:
                        prop = track.get_editor_property("property_path")
                    except Exception:
                        prop = ""
                if "CurrentFocalLength" in str(prop):
                    focal_track_found = True

    bindings = list(seq.get_bindings())
    checks["binding_count"] = len(bindings)
    for binding in bindings:
        scan_tracks(binding.get_tracks())
        try:
            for child in binding.get_child_possessables():
                scan_tracks(child.get_tracks())
        except Exception as e:
            unreal.log(f"VERIFY note: child scan failed for a binding: {e}")

checks["h3_yaw_at_t1_5"] = yaw_held
checks["h3_yaw_holds_180"] = (yaw_held is not None and abs(yaw_held - 180.0) < 0.01)
checks["m1_focal_track_on_spawnable"] = focal_track_found
verdict = {"pass": bool(checks["h3_yaw_holds_180"] and focal_track_found and checks["sequence_loaded"]),
           "checks": checks}
unreal.log(f"VERIFY keyframe_pass: {json.dumps(verdict)}")
with open(OUT, "w", encoding="utf-8") as f:
    json.dump(verdict, f, indent=1)
