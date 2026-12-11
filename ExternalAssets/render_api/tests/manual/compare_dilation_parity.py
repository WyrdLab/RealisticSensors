"""MRQ-vs-legacy time-dilation parity compare (MRQ-consolidation plan, Task 6.3).

Decides whether MRQ samples the same WORLD time per output frame as the legacy
AutomatedLevelSequenceCapture path (the only renderer verified 2026-06-12 to
honor the slomo track) for a dilated moving-cube scene.

Criteria:
  A  Frame count: legacy and MRQ emit the SAME count, within ±1 of
     round(DilationMap.video_duration() * fps) (slomo-native model; the ±1 is
     the inclusive-final-frame fencepost). An MRQ that ignores the slomo track
     renders ~length_seconds * fps instead — a decisive count mismatch.
  B  Per-frame world sampling (whole-image temporal alignment): for every k,
     the MRQ frame that best matches legacy frame k (min mean-abs-diff over
     shifts -2..+2) must be index k itself. Any timing drift >= one frame
     anywhere on the dilation curve moves the best shift off 0. This is
     stronger than blob-centroid matching and immune to segmentation noise
     (verified 2026-07-06: centroid tracking false-alarmed on largest-blob
     identity flips at 3/35 frames while best-shift was 0 on all 35).

Also printed as a DIAGNOSTIC (non-gating): the moving cube's per-frame
largest-blob centroid in both renders, segmented against a background plate
built from legacy frames sampled at uniform WORLD times (via DilationMap on
the trusted path — a plain all-frames median is cube-contaminated where the
slomo dwell parks the cube; diffing against frame 0 leaves a start-position
ghost in every mask).

Usage:
  python3 compare_dilation_parity.py <legacy_dir> <mrq_dir> <config.json> [--tol-px 5]

Exit 0 iff criteria A and B both PASS.
"""
import argparse
import importlib.util
import json
import os
import pathlib
import re
import sys

import cv2
import numpy as np
from PIL import Image

_API_DIR = pathlib.Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("dilation_map", _API_DIR / "dilation_map.py")
_dm = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_dm)

DIFF_THRESHOLD = 25.0    # 0-255 gray levels; cube-vs-floor contrast is far larger
MIN_BLOB_PX = 30         # below this the "cube" mask is noise -> frame unusable


def load_frames(directory):
    """All .png frames in a dir (incl. dotfiles like '.0000.png'),
    sorted by the numeric frame field, as float32 grayscale arrays."""
    names = [n for n in os.listdir(directory) if n.lower().endswith(".png")]

    def frame_no(name):
        nums = re.findall(r"\d+", name)
        if not nums:
            raise ValueError(f"No frame number in filename: {name!r}")
        return int(nums[-1])

    names.sort(key=frame_no)
    frames = [np.asarray(Image.open(os.path.join(directory, n)).convert("L"),
                         dtype=np.float32) for n in names]
    return names, frames


def world_uniform_frame_indices(dilation, fps, n_frames, samples=16):
    """Frame indices of `samples` uniform WORLD-time points, under the
    slomo-native model (video time = integral of 1/v over world time)."""
    length = dilation.length_seconds
    idxs = []
    for i in range(samples):
        t_world = (i + 0.5) / samples * length
        video_t = _video_time_of_world(dilation, t_world)
        idxs.append(min(int(round(video_t * fps)), n_frames - 1))
    return sorted(set(idxs))


def _video_time_of_world(dilation, t_world):
    """Integral of 1/v from 0 to t_world over the dilation segments."""
    total = 0.0
    for s in dilation._segments:
        w0, dw, v0, v1 = s["w0"], s["dw"], s["v0"], s["v1"]
        if t_world <= w0:
            break
        x = min(t_world - w0, dw)
        if abs(v1 - v0) < 1e-9:
            total += x / v0
        else:
            v_at_x = v0 + (v1 - v0) * (x / dw)
            total += dw * np.log(v_at_x / v0) / (v1 - v0)
    return total


def cube_centroid(frame, background):
    """Centroid (cx, cy) of the LARGEST moving blob vs the clean plate, or None.
    Largest-connected-component keeps the cube dominant over smaller animated
    level elements (the Showcase map has an orange mover at the right edge)."""
    mask = (np.abs(frame - background) > DIFF_THRESHOLD).astype(np.uint8)
    n_labels, labels, stats, centroids = cv2.connectedComponentsWithStats(mask, 8)
    if n_labels < 2:
        return None
    areas = stats[1:, cv2.CC_STAT_AREA]
    biggest = int(np.argmax(areas)) + 1
    if areas[biggest - 1] < MIN_BLOB_PX:
        return None
    cx, cy = centroids[biggest]
    return float(cx), float(cy)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("legacy_dir")
    ap.add_argument("mrq_dir")
    ap.add_argument("config")
    ap.add_argument("--tol-px", type=float, default=5.0)
    args = ap.parse_args()

    cfg = json.loads(pathlib.Path(args.config).read_text())
    ss = cfg["sequence_settings"]
    fps = ss.get("fps", 30)
    dilation = _dm.DilationMap.from_config(cfg.get("time_dilation"),
                                           ss.get("length_seconds", 10.0))
    expected = int(round(dilation.video_duration() * fps))
    undilated = int(round(ss.get("length_seconds", 10.0) * fps))

    legacy_names, legacy = load_frames(args.legacy_dir)
    mrq_names, mrq = load_frames(args.mrq_dir)

    # --- Criterion A: frame count -------------------------------------------
    # Primary: legacy == mrq (the parity question). Sanity: both within ±1 of
    # the model (fencepost: the capture emits an inclusive final frame, so
    # ceil(video_duration*fps)+0/1 vs round() may differ by one).
    print(f"Expected frames (slomo-native model): {expected}±1   "
          f"(a slomo-IGNORING renderer would emit ~{undilated})")
    print(f"legacy: {len(legacy)} frames   mrq: {len(mrq)} frames")
    a_pass = (len(legacy) == len(mrq)) and abs(len(legacy) - expected) <= 1
    print(f"Criterion A (frame count): {'PASS' if a_pass else 'FAIL'}\n")

    if not legacy or not mrq:
        print("No frames in one of the dirs — cannot run criterion B.")
        sys.exit(1)
    if legacy[0].shape != mrq[0].shape:
        print(f"Resolution mismatch {legacy[0].shape} vs {mrq[0].shape} — "
              "cannot run criterion B.")
        sys.exit(1)

    # --- Background plate from world-uniform legacy samples ------------------
    bg_idxs = world_uniform_frame_indices(dilation, fps, len(legacy))
    background = np.median(np.stack([legacy[i] for i in bg_idxs]), axis=0)
    print(f"Background plate: median of legacy frames {bg_idxs}\n")

    # --- Criterion B: whole-image temporal alignment --------------------------
    n_common = min(len(legacy), len(mrq))
    misaligned = []
    print(f"{'k':>3} {'MAD @ shift -2..+2 (best marked)':<50}")
    for k in range(n_common):
        shifts = {}
        for s in (-2, -1, 0, 1, 2):
            j = k + s
            if 0 <= j < n_common:
                shifts[s] = float(np.abs(legacy[k] - mrq[j]).mean())
        best = min(shifts, key=shifts.get)
        if best != 0:
            misaligned.append((k, best))
        row = " ".join(f"{s:+d}:{v:{'>7.2f'}}{'*' if s == best else ' '}"
                       for s, v in sorted(shifts.items()))
        print(f"{k:>3} {row}")
    b_pass = not misaligned
    print(f"\nCriterion B (temporal alignment, best shift == 0 for all frames): "
          f"{'PASS' if b_pass else 'FAIL'}"
          + (f"  — misaligned: {misaligned}" if misaligned else ""))

    # --- Diagnostic: cube centroid track (non-gating) -------------------------
    print("\nDiagnostic centroid track (largest blob; identity flips possible):")
    print(f"{'k':>3} {'legacy cx,cy':>16} {'mrq cx,cy':>16} {'d(px)':>7}")
    for k in range(n_common):
        cl = cube_centroid(legacy[k], background)
        cm = cube_centroid(mrq[k], background)
        if cl is None or cm is None:
            print(f"{k:>3} {'(no blob)':>16} {'(no blob)':>16}")
            continue
        d = max(abs(cl[0] - cm[0]), abs(cl[1] - cm[1]))
        note = "" if d <= args.tol_px else "  <- blob flip or divergence"
        print(f"{k:>3} {cl[0]:>8.1f},{cl[1]:>6.1f} {cm[0]:>8.1f},{cm[1]:>6.1f} {d:>7.2f}{note}")

    print(f"\nOVERALL: {'PASS' if (a_pass and b_pass) else 'FAIL'}")
    sys.exit(0 if (a_pass and b_pass) else 1)


if __name__ == "__main__":
    main()
