#!/usr/bin/env python3
"""Verify local-OBB bounding-box fields in RealisticSensors metadata.

Engine-convention-safe: never reconstructs Unreal's PYR rotation (that ordering is a
known footfall: `unreal.Rotator(a, b, c)` is (roll, pitch, yaw)). Checks only:
  1. Structural: every record has bounding_box_local.{center,extent}, each a 3-number array.
  2. Non-degenerate: if the world AABB extent is nonzero, the local extent is nonzero too.
  3. Tightness: local-OBB volume (local.extent * |scale|, doubled per axis) <= world AABB
     volume (+tol). An AABB is always >= the OBB it bounds.
  4. Axis-aligned equivalence: when rotation ~= 0, local.extent * |scale| ~= world AABB extent.

Usage:
    python verify_local_obb.py <tracked.json | instance_map.json> [more.json ...]
Exit 0 = all pass, 1 = any failure.
"""
import json, sys
from pathlib import Path

REL_TOL = 0.02   # 2% for the axis-aligned equivalence check
VOL_TOL = 0.02   # 2% slack on the tightness inequality


def _num3(v):
    return isinstance(v, list) and len(v) == 3 and all(isinstance(x, (int, float)) for x in v)


def _records(doc):
    """Yield (label, transform, world_extent, local) tuples for either file shape."""
    if "actors" in doc:                       # TrackedActors
        for a in doc["actors"]:
            t = a.get("transform", {})
            bb = a.get("bounding_box", {})
            yield (a.get("name", "?"), t.get("rotation_pyr"), t.get("scale"),
                   bb.get("extent"), a.get("bounding_box_local"))
    elif "instances" in doc:                  # instance_map
        for i in doc["instances"]:
            t = i.get("initial_transform", {})
            yield (i.get("actor_name", "?"), t.get("rotation"), t.get("scale"),
                   i.get("bounding_box_extent"), i.get("bounding_box_local"))
    else:
        raise ValueError("unrecognized file: no 'actors' or 'instances' key")


def check_file(path):
    doc = json.loads(Path(path).read_text())
    fails = []
    n = 0
    for label, rot, scale, world_ext, local in _records(doc):
        n += 1
        # (1) structural
        if not isinstance(local, dict) or not _num3(local.get("center")) or not _num3(local.get("extent")):
            fails.append(f"{label}: missing/malformed bounding_box_local"); continue
        lext = local["extent"]
        scale = scale if _num3(scale) else [1, 1, 1]
        world_half = [abs(lext[i] * scale[i]) for i in range(3)]
        # (2) non-degenerate
        if _num3(world_ext) and any(e > 1e-3 for e in world_ext) and all(h <= 1e-6 for h in world_half):
            fails.append(f"{label}: local extent is zero but world extent is not")
        # (3) tightness: OBB volume <= AABB volume
        if _num3(world_ext):
            obb_vol = 8 * world_half[0] * world_half[1] * world_half[2]
            aabb_vol = 8 * abs(world_ext[0]) * abs(world_ext[1]) * abs(world_ext[2])
            if obb_vol > aabb_vol * (1 + VOL_TOL) + 1e-6:
                fails.append(f"{label}: OBB volume {obb_vol:.1f} exceeds AABB volume {aabb_vol:.1f}")
            # (4) axis-aligned equivalence
            if _num3(rot) and all(abs(r) < 0.5 for r in rot):
                for i in range(3):
                    denom = max(abs(world_ext[i]), 1e-3)
                    if abs(world_half[i] - abs(world_ext[i])) / denom > REL_TOL:
                        fails.append(f"{label}: axis-aligned but local*scale {world_half[i]:.2f} "
                                     f"!= world extent {abs(world_ext[i]):.2f} on axis {i}")
                        break
    return n, fails


def main(argv):
    total, all_fails = 0, []
    for p in argv:
        try:
            n, fails = check_file(p)
        except Exception as e:
            all_fails.append(f"{p}: {e}"); continue
        total += n
        all_fails += fails
        print(f"{p}: {n} records, {len(fails)} failures")
    if all_fails:
        print("\nFAILURES:")
        for f in all_fails:
            print(f"  - {f}")
        return 1
    print(f"\nOK — {total} records across {len(argv)} file(s), all local-OBB checks pass.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
