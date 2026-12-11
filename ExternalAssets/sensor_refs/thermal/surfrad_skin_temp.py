#!/usr/bin/env python3
"""Process SURFRAD daily files: pick clearest July day, output hourly skin T + air T.

Skin temperature from radiometric closure:
  uw_ir = eps*sigma*Ts^4 + (1-eps)*dw_ir  =>  Ts = ((uw_ir-(1-eps)*dw_ir)/(eps*sigma))**0.25
Broadband emissivity eps = 0.98 assumed (sensitivity to eps reported).
Air temp = 'temp' column, 10 m AGL. Times converted UTC -> local solar time (lon/15).
Only qc==0 samples used.
"""
import math, glob, sys

SIGMA = 5.670374419e-8

def parse(fn):
    rows = []
    with open(fn) as f:
        lines = f.read().splitlines()
    for ln in lines[2:]:
        p = ln.split()
        if len(p) < 48:
            continue
        rows.append(p)
    return rows

def fnum(p, i):
    v = float(p[i]); q = int(p[i+1])
    return (v, q)

def day_stats(fn):
    rows = parse(fn)
    n_day = 0; n_clear = 0; ndif = 0; dif_frac_sum = 0.0
    for p in rows:
        zen = float(p[7])
        dw, qdw = fnum(p, 8)
        dn, qdn = fnum(p, 12)
        df, qdf = fnum(p, 14)
        if zen < 70 and qdn == 0:
            n_day += 1
            if dn > 500: n_clear += 1
        if zen < 60 and qdw == 0 and qdf == 0 and dw > 100:
            ndif += 1; dif_frac_sum += df/dw
    cf = n_clear/n_day if n_day else 0
    dfm = dif_frac_sum/ndif if ndif else 9
    return cf, dfm

def hourly(fn, lon, eps=0.98):
    rows = parse(fn)
    # bucket by local solar hour
    buck = {}
    for p in rows:
        hh = int(p[4]); mm = int(p[5])
        ut = hh + mm/60.0
        lst = (ut + lon/15.0) % 24.0
        b = int(lst)
        uwir, q1 = fnum(p, 22)
        dwir, q2 = fnum(p, 16)
        ta, q3 = fnum(p, 38)
        if q1 != 0 or q2 != 0 or q3 != 0 or uwir < 0 or dwir < 0:
            continue
        ts = ((uwir - (1-eps)*dwir)/(eps*SIGMA))**0.25 - 273.15
        buck.setdefault(b, []).append((ts, ta))
    out = []
    for b in sorted(buck):
        v = buck[b]
        ts = sum(x[0] for x in v)/len(v)
        ta = sum(x[1] for x in v)/len(v)
        out.append((b, ts, ta, len(v)))
    return out

def main():
    for st, lon, name in [("fpk", -105.10, "Fort Peck MT (grass prairie)"),
                          ("dra", -116.02, "Desert Rock NV (bare desert soil)")]:
        print("="*70)
        print(name)
        best = None
        for fn in sorted(glob.glob(f"surfrad/{st}/*.dat")):
            cf, dfm = day_stats(fn)
            score = cf - dfm
            if best is None or score > best[0]:
                best = (score, fn, cf, dfm)
        _, fn, cf, dfm = best
        print(f"clearest day file: {fn}  clear-fraction(direct_n>500,zen<70)={cf:.2f}  mean diffuse fraction(zen<60)={dfm:.2f}")
        # also print all-day ranking briefly
        for f2 in sorted(glob.glob(f"surfrad/{st}/*.dat")):
            c, d = day_stats(f2)
            print(f"  {f2.split('/')[-1]}: clear={c:.2f} dif={d:.2f}")
        h = hourly(fn, lon)
        print("LSThr  Tsurf_C(eps0.98)  Tair10m_C  n")
        for b, ts, ta, n in h:
            print(f"{b:5d}  {ts:8.1f}  {ta:8.1f}  {n}")
        # emissivity sensitivity at hottest hour
        hs = hourly(fn, lon, eps=1.00); h95 = hourly(fn, lon, eps=0.95)
        pk = max(h, key=lambda x: x[1])[0]
        t98 = [x for x in h if x[0]==pk][0][1]
        t100 = [x for x in hs if x[0]==pk][0][1]
        t95 = [x for x in h95 if x[0]==pk][0][1]
        print(f"eps sensitivity at peak hour {pk}: eps=1.00 -> {t100:.1f}C, eps=0.98 -> {t98:.1f}C, eps=0.95 -> {t95:.1f}C")

if __name__ == "__main__":
    main()
