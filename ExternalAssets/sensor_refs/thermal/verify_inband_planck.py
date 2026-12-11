#!/usr/bin/env python3
"""verify_inband_planck.py — offline reference for the R-band rung (Plan 2 Slice 1).

Model the math offline and prove the fast method against a direct
integral BEFORE porting to C++ and spending an expensive UE round-trip.

What it validates:
  * In-band spectral RADIANCE  L_band(T) = ∫_{λ1}^{λ2} B_λ(T) dλ    [W/(m²·sr)]
    computed two ways and required to agree:
      (a) DIRECT — fine trapezoidal quadrature of the Planck radiance B_λ.
      (b) WIDGER-WOODALL 1976 — the method we will port: the band integral as the
          DIFFERENCE of two one-sided tail integrals G(x) of x³/(eˣ−1), evaluated
          at the two band edges, with ONE function G serving both edges.
  * The two traps the deep-research flagged:
      - L = M/π   (radiance vs exitance: we integrate B_λ, which already carries no π;
                   a code path that starts from exitance M_λ = π·B_λ must divide by π).
      - SIGN      (tail G is DECREASING in x; the shorter-wavelength edge λ1 has the
                   LARGER x, so L ∝ G(x₂) − G(x₁) with x₂ < x₁ → positive. Mixing the
                   order, or mixing tail-vs-cumulative, flips the sign.)
  * The degenerate full-band limit reduces to graybody radiance σT⁴/π — i.e. the
    R-grey rung is exactly the K=1 case of this integral (CONTEXT.md ladder).

Run:  python3 scripts/verify_inband_planck.py
Deps: numpy only.
"""

import numpy as np

# --- physical constants (CODATA / SI exact post-2019) -----------------------
H  = 6.62607015e-34     # Planck   [J·s]
C  = 2.99792458e8       # light    [m/s]
KB = 1.380649e-23       # Boltzmann[J/K]
SIGMA = 2.0 * np.pi**5 * KB**4 / (15.0 * H**3 * C**2)   # Stefan-Boltzmann [W/m²/K⁴]
C2 = H * C / KB         # second radiation constant [m·K]  (= 1.438776877e-2 m·K)

# Bands (edges in metres). Conventions per the deep-research UNANSWERED list are
# pinned here explicitly so the C++ port inherits the exact same edges.
BANDS = {
    "LWIR_8_14": (8.0e-6, 14.0e-6),
    "MWIR_3_5":  (3.0e-6, 5.0e-6),
}

# --- (a) DIRECT: Planck radiance + trapezoidal in-band integral -------------
def planck_radiance(wl_m, T):
    """Spectral radiance B_λ [W/(m²·sr·m)] — NOTE: radiance form, no π."""
    return (2.0 * H * C**2) / (wl_m**5 * (np.expm1(C2 / (wl_m * T))))

def L_band_direct(lam1, lam2, T, n=200000):
    wl = np.linspace(lam1, lam2, n)
    return np.trapezoid(planck_radiance(wl, T), wl)    # [W/(m²·sr)]

# --- (b) WIDGER-WOODALL: one-sided tail integral of x³/(eˣ−1) ----------------
# NOTE: the series is weakest as x→0 (truncation err ≈ 2/N³, from the Σ6/n⁴ tail);
# real band edges sit at x = c₂/(λT) ≳ 3.4 (LWIR 14µm@300K) where e^{−nx} kills
# high n and ~6 terms suffice. N=24 keeps the degenerate full-band (x→0) check
# inside 1e-4 too; the C++ port can use fewer terms for fixed IR bands.
def G_tail(x, nterms=24):
    """G(x) = ∫_x^∞ t³/(eᵗ−1) dt  via Widger & Woodall (1976), Σ over n≥1:
         Σ e^{−n x} ( x³/n + 3x²/n² + 6x/n³ + 6/n⁴ ).
    DECREASING in x; G(0) = π⁴/15 (the full-band normalization)."""
    x = float(x)
    s = 0.0
    for n in range(1, nterms + 1):
        s += np.exp(-n * x) * (x**3 / n + 3 * x**2 / n**2 + 6 * x / n**3 + 6 / n**4)
    return s

def L_band_ww(lam1, lam2, T):
    """In-band radiance via the tail difference. SIGN: λ1<λ2 ⇒ x1>x2 ⇒ G(x2)>G(x1)."""
    x1 = C2 / (lam1 * T)        # larger  x (shorter wavelength edge)
    x2 = C2 / (lam2 * T)        # smaller x (longer  wavelength edge)
    pref = 2.0 * KB**4 / (H**3 * C**2) * T**4          # = (σ/π)·T⁴ / (π⁴/15)
    return pref * (G_tail(x2) - G_tail(x1))            # [W/(m²·sr)]

# --- checks -----------------------------------------------------------------
def main():
    print(f"σ = {SIGMA:.6e} W/m²/K⁴   c₂ = {C2:.9e} m·K\n")
    ok = True

    # 1. Full-band limit (0→∞) must equal graybody radiance σT⁴/π.
    print("[1] full-band tail limit  G(0) vs π⁴/15, and L_full vs σT⁴/π")
    g0 = G_tail(1e-9)                          # x→0
    rel_g0 = abs(g0 - np.pi**4 / 15) / (np.pi**4 / 15)
    print(f"    G(0)={g0:.6f}  π⁴/15={np.pi**4/15:.6f}  rel={rel_g0:.2e}")
    for T in (250.0, 300.0, 350.0):
        pref = 2.0 * KB**4 / (H**3 * C**2) * T**4
        L_full = pref * (G_tail(1e-9) - G_tail(60.0))     # ~0→∞
        L_gray = SIGMA * T**4 / np.pi
        rel = abs(L_full - L_gray) / L_gray
        flag = "ok" if rel < 1e-4 else "FAIL"
        ok &= rel < 1e-4
        print(f"    T={T:.0f}K  L_full={L_full:.4f}  σT⁴/π={L_gray:.4f}  rel={rel:.2e} [{flag}]")

    # 2. Direct vs Widger-Woodall across a temperature grid, per band.
    print("\n[2] DIRECT vs WIDGER-WOODALL in-band radiance  [W/(m²·sr)]")
    pins = {}
    for name, (lam1, lam2) in BANDS.items():
        max_rel = 0.0
        for T in np.arange(250.0, 351.0, 10.0):
            Ld = L_band_direct(lam1, lam2, T)
            Lw = L_band_ww(lam1, lam2, T)
            max_rel = max(max_rel, abs(Ld - Lw) / Ld)
            if abs(T - 300.0) < 1e-6:
                pins[name] = (Ld, Lw)
        flag = "ok" if max_rel < 1e-3 else "FAIL"
        ok &= max_rel < 1e-3
        print(f"    {name:10s} λ∈[{lam1*1e6:.0f},{lam2*1e6:.0f}]µm  max rel err over 250–350K = {max_rel:.2e} [{flag}]")

    # 3. Sign trap: in-band radiance must be strictly positive and rise with T.
    print("\n[3] sign + monotonicity (L_band > 0, increasing in T)")
    for name, (lam1, lam2) in BANDS.items():
        Ls = [L_band_ww(lam1, lam2, T) for T in (250.0, 300.0, 350.0)]
        mono = all(Ls[i] < Ls[i + 1] for i in range(len(Ls) - 1)) and Ls[0] > 0
        flag = "ok" if mono else "FAIL"
        ok &= mono
        print(f"    {name:10s} L(250,300,350) = {Ls[0]:.3f}, {Ls[1]:.3f}, {Ls[2]:.3f} [{flag}]")

    # 4. Regression pins for the C++ LUT port (must reproduce these at T=300K).
    print("\n[4] PINS for the C++ port (T=300K, in-band radiance W/(m²·sr)):")
    for name, (Ld, Lw) in pins.items():
        print(f"    {name:10s} direct={Ld:.6f}  ww={Lw:.6f}")

    # 5. Apparent-T signature predictions — the ANCHOR for the eventual in-UE R-band
    #    smoke (predict offline before the round-trip). A low-ε surface
    #    warmer than its surroundings reads BELOW its kinetic T (the (1−ε) reflected
    #    cold-sky term pulls apparent-T down). The depression differs per band.
    def apparentC(lam, T_surfC, eps, Fsky, T_airC, T_skyC):
        """Inverse of the in-band radiance mix → apparent T (°C). lam=None ⇒ R-grey σT⁴."""
        def P(T_C):
            T_K = T_C + 273.15
            if lam is None:            # R-grey: work in K⁴ (σ cancels in the inverse)
                return T_K**4
            return L_band_ww(lam[0], lam[1], T_K)
        L = eps * P(T_surfC) + (1 - eps) * (Fsky * P(T_skyC) + (1 - Fsky) * P(T_airC))
        if lam is None:
            return L**0.25 - 273.15
        # numeric inverse of the monotone band radiance over a fine T grid
        Tg = np.arange(200.0, 450.01, 0.05)
        Lg = np.array([L_band_ww(lam[0], lam[1], T) for T in Tg])
        return float(np.interp(L, Lg, Tg)) - 273.15

    print("\n[5] apparent-T signature (steel ε=0.30, T_surf=40°C, open sky F_sky=1, "
          "T_air=20°C, T_sky=−20°C):")
    Tsurf, eps, Fsky, Tair, Tsky = 40.0, 0.30, 1.0, 20.0, -20.0
    a_grey = apparentC(None,        Tsurf, eps, Fsky, Tair, Tsky)
    a_lwir = apparentC((8e-6,14e-6),Tsurf, eps, Fsky, Tair, Tsky)
    a_mwir = apparentC((3e-6,5e-6), Tsurf, eps, Fsky, Tair, Tsky)
    print(f"    R-grey σT⁴       T_app = {a_grey:6.2f} °C   (Δ from surf {a_grey-Tsurf:+.2f})")
    print(f"    R-band LWIR 8-14 T_app = {a_lwir:6.2f} °C   (Δ from surf {a_lwir-Tsurf:+.2f})")
    print(f"    R-band MWIR 3-5  T_app = {a_mwir:6.2f} °C   (Δ from surf {a_mwir-Tsurf:+.2f})")
    # Robust relational anchors for the UE smoke (NOT absolute-value asserts):
    sig_ok = (a_grey < Tsurf and a_lwir < Tsurf and a_mwir < Tsurf       # all depressed (low ε, cold sky)
              and abs(a_lwir - a_grey) < 2.0                              # LWIR R-band ≈ R-grey (both ~all-LWIR)
              and abs(a_mwir - a_grey) > abs(a_lwir - a_grey))            # MWIR departs more than LWIR
    ok &= sig_ok
    print(f"    [{'ok' if sig_ok else 'FAIL'}] all<T_surf · LWIR≈grey (<2°C) · MWIR departs more than LWIR")

    # 6. S12_Radiometry stage pins — per-plate apparent-T for the 3 ε plates, both
    #    bands + R-grey. These are the EXPECTED values test.py asserts the engine
    #    against (pin offline, port the numbers, no numpy in UE python).
    #    Scene: T_surf=40°C, top-down F_sky=1, T_sky=−20°C, T_air=20°C (cold open sky).
    print("\n[6] S12_Radiometry plate pins (T_surf=40°C, F_sky=1, T_sky=−20°C, T_air=20°C):")
    Tsurf6, Fsky6, Tair6, Tsky6 = 40.0, 1.0, 20.0, -20.0
    eps_plates = [("LowE", 0.10), ("MidE", 0.50), ("HighE", 0.95)]
    print(f"    {'plate':6s} {'ε':>5s}  {'R-grey':>8s} {'LWIR':>8s} {'MWIR':>8s}   "
          f"{'Δgrey LWIR':>11s} {'Δgrey MWIR':>11s}")
    grey_by_eps = {}
    fan = {"grey": [], "lwir": [], "mwir": []}
    for nm, e in eps_plates:
        g = apparentC(None,         Tsurf6, e, Fsky6, Tair6, Tsky6)
        l = apparentC((8e-6,14e-6), Tsurf6, e, Fsky6, Tair6, Tsky6)
        m = apparentC((3e-6,5e-6),  Tsurf6, e, Fsky6, Tair6, Tsky6)
        grey_by_eps[nm] = g
        fan["grey"].append(g); fan["lwir"].append(l); fan["mwir"].append(m)
        print(f"    {nm:6s} {e:5.2f}  {g:8.3f} {l:8.3f} {m:8.3f}   "
              f"{l-g:11.3f} {m-g:11.3f}")
    # S12 slice-A assertion = the per-plate MODE-DIFFERENCE Δ = T_app(band) − T_app(R-grey)
    # on the SAME plate. This cancels the parked ~13°C flat-plate stencil offset
    # (never trust plate absolutes) since it sits in both modes equally → the engine must
    # reproduce the offline Δ pin. NOTE: the MWIR departure is NOT monotonic in ε — it PEAKS
    # at mid-ε (surface/sky contributions balanced), so HighE (ε≈1, near-pure-surface) is the
    # negative control, NOT the low-ε end. LWIR Δ is tiny but real (~0.03–0.09°C, < the
    # in-engine assertion floor → A-LWIR asserts |Δ|<0.2, "R-band leaves LWIR alone").
    lwir_dep = [l - g for l, g in zip(fan["lwir"], fan["grey"])]   # LowE, MidE, HighE
    mwir_dep = [m - g for m, g in zip(fan["mwir"], fan["grey"])]
    lwir_flat   = all(abs(d) < 0.2 for d in lwir_dep)             # R-band ≈ R-grey at LWIR
    mwir_peak   = mwir_dep[1] > mwir_dep[0] > mwir_dep[2]         # MidE > LowE > HighE (peak at mid)
    mwir_margin = min(mwir_dep[0], mwir_dep[1]) > 5.0 and mwir_dep[2] < 1.5   # control vs signal
    s12_ok = lwir_flat and mwir_peak and mwir_margin
    ok &= s12_ok
    print(f"    A-LWIR |Δ|<0.2°C all plates {[round(d,3) for d in lwir_dep]}: {lwir_flat}")
    print(f"    A-MWIR Δ peaks at mid-ε {[round(d,2) for d in mwir_dep]} "
          f"(MidE>LowE>HighE; HighE<1.5 control): {mwir_peak and mwir_margin}")
    print(f"    [{'ok' if s12_ok else 'FAIL'}] S12 slice-A design holds (mode-difference anchors)")

    print("\nRESULT:", "PASS — Widger-Woodall LUT method validated" if ok else "FAIL")
    return 0 if ok else 1

if __name__ == "__main__":
    raise SystemExit(main())
