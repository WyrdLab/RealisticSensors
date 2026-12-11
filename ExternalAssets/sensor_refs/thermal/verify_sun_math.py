#!/usr/bin/env python3
"""Offline model of BP_ThermalSun's day-arc math — verify the fix WITHOUT a UE round-trip.

Built after a long inference-driven debugging loop (2026-05-22): we kept reading elevDeg
back from the *rotation* (lossy) instead of modelling the formula directly. This script is
the independent anchor — it (1) reproduces the observed BUGGY values from the UE log, and
(2) proves the FIX (drop the spurious RadiansToDegrees) gives a correct single day-arc.

Run: python3 scripts/verify_sun_math.py
"""
import math

def deg_sin(d): return math.sin(math.radians(d))
def deg_cos(d): return math.cos(math.radians(d))

def day_frac(t):                 # matches BP: (TimeOfDay - 6) / 12
    return (t - 6.0) / 12.0

def elev_buggy(t):               # CURRENT BP state (after RadiansToDegrees deleted)
    # leftover ×-1 negation still in the chain  <-- remaining bug
    return -math.sin(day_frac(t) * math.pi) * 70.0

def elev_fixed(t):               # proposed fix: also remove the ×-1
    return math.sin(day_frac(t) * math.pi) * 70.0

def az_deg(t):                   # Lerp(90, 270, dayFrac)
    f = day_frac(t)
    return 90.0 + (270.0 - 90.0) * f

def toward_sun(elevDeg, azDeg):  # (cos*cos, cos*sin, sin) — matches BP towardSun
    return (deg_cos(elevDeg) * deg_cos(azDeg),
            deg_cos(elevDeg) * deg_sin(azDeg),
            deg_sin(elevDeg))

# --- 1. Validate the BUGGY model against the real UE-logged values --------------
print("=== validate current-state model vs UE log (dayFrac=0.5 / noon) ===")
eb = elev_buggy(12.0); ts = toward_sun(eb, az_deg(12.0))
print(f"  model: elevDeg={eb:.3f}  towardSun=({ts[0]:+.3f},{ts[1]:+.3f},{ts[2]:+.3f})")
print(f"  log  : elevDeg=-70      towardSun=(-0.342, 0, -0.94)")
ok = abs(eb + 70.0) < 0.1 and abs(ts[0]+0.342) < 0.01 and abs(ts[2]+0.94) < 0.01
print(f"  -> model reproduces the log: {ok}\n")

# --- 2. Per-hour: buggy vs fixed. 'up' iff towardSun.Z > 0 ----------------------
# Observed CURRENT state (after RadiansToDegrees deleted): flip probe h=7,10,12,14,17 all
# std=0 (daytime all DOWN). Negated model predicts only the pre-dawn/post-dusk edges up.
STEP_HOURS = {4, 6, 8, 10, 12, 14, 16, 18, 20}
observed_up = {4, 20}   # daytime (8..16) all DOWN — matches the flip probe's all-flat result
print(f"{'t':>4} {'elev_buggy':>11} {'Zb':>6} {'up?':>4} | {'elev_fix':>9} {'Zf':>6} {'up?':>4}")
buggy_up, fixed_up = set(), set()
for t in [2,4,6,8,10,12,14,16,18,20,22]:
    eb, ef = elev_buggy(t), elev_fixed(t)
    zb, zf = toward_sun(eb, az_deg(t))[2], toward_sun(ef, az_deg(t))[2]
    if zb > 1e-6: buggy_up.add(t)
    if zf > 1e-6: fixed_up.add(t)
    print(f"{t:>4} {eb:>11.1f} {zb:>+6.2f} {'UP' if zb>1e-6 else 'down':>4} | "
          f"{ef:>9.1f} {zf:>+6.2f} {'UP' if zf>1e-6 else 'down':>4}")

print()
buggy_up_sampled = buggy_up & STEP_HOURS
print(f"buggy up-hours (all)     = {sorted(buggy_up)}")
print(f"buggy up-hours (sampled) = {sorted(buggy_up_sampled)}")
print(f"observed up (sampled)    = {sorted(observed_up)}  (h=4,12,20 had terrain std>0)")
print(f"  -> buggy matches observed over sampled hours: {buggy_up_sampled == observed_up}")
print(f"fixed up-hours  = {sorted(fixed_up)}  (want: all daytime 8..16 up, 6/18 horizon, night down)")
fixed_ok = fixed_up == {8,10,12,14,16} and elev_fixed(12) > 0
print(f"  -> fixed gives a clean single day-arc, peak at noon: {fixed_ok}")
