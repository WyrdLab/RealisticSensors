#!/usr/bin/env python3
"""verify_tier1_diurnal.py — offline diurnal anchor fixture.

Drives the Tier-1 reference model (RESEARCH_tier1_reference_model.md §9 skeleton,
verbatim core) through published clear-sky summer days and asserts the RELATIONS
the literature supports — ordering, sign, lag, amplitude bands — never absolutes
(no ground-truth thermal dataset exists). Data + citations + the
assertion bands live in diurnal_reference_curves.py; bands were fixed BEFORE the
model first ran.

MODEL CONFIGURATION PROVENANCE — calibrated vs validated, stated per number.
CALIBRATED against the sources (so the matching magnitudes are consistency
checks, never validation): K_SUN_C = 85 (one global full-sun solar-gain scalar,
fitted to Li's ~+30 C asphalt peak surface-air gap); soil alpha_eff = 0.45 and
grass alpha_eff = 0.25 (each fitted to its own site's afternoon surface-air
gap; grass's low value proxies evapotranspiration — Tier-1 has NO latent-heat
term, a declared structural miss; soil's absorbs unmodeled soil-heat-flux).
VALIDATED (not directly set by any calibration): the lag magnitudes and
ordering, both pre-dawn SIGNS, the amplitude ratios (one alpha_eff cannot
freely set gap AND amplitude AND night behavior), every-afternoon-hour
asphalt > grass under shared air, and surface-amp > air-amp.
  [LI2013]     asphalt alpha = 0.91 (albedo 0.09, explicit in source).
  [ASSUMPTION] tau_preset: asphalt 10800 s, soil 5400 s, grass 900 s — physical
               reasoning (slab / soil skin / blade mass), NOT fitted to the lag.
  [DERIVED]    deep-ground bath via the model's existing source-coupling seam:
               T_B = the site's daily-mean air (classic force-restore
               assumption). Coupling = A_surf * (k/d) / h_r_typ — the
               conduction-equivalent area: asphalt k~1.5 W/mK over ~13 cm
               effective storage depth -> ~11.5 W/m2K -> 2.4*11.5/5.5 ~= 5.0;
               soil (drier, k~0.4, ~5 cm) -> 3.5; grass canopy insulates -> 0.1.
               The first cut used view-factor-scale couplings (0.5/0.3/0.02)
               and could not hold asphalt above air pre-dawn (-4.3 C) — the
               structural prediction made before running; the conduction
               derivation, not a fit, closed it.
  [MODEL]      F_sky = 1 (open terrain), h_c_natural = 4, v = 1 m/s,
               T_sky = Swinbank(T_air) (Ref: Swinbank 1963, as in the C++),
               ElevFac = max(0, sin(pi*(h-rise)/L))^1.1 (SolarElevationExponent
               default), plate A_surf = 2.4 m^2, eps = 0.95.

Run:  python3 verify_tier1_diurnal.py     (deps: none beyond stdlib)
Exit: 0 = all asserted relations hold; 1 = at least one failed.
"""
import math
import sys

import diurnal_reference_curves as ref

SIGMA = 5.670374419e-8
T_C_to_K = 273.15

# ---------------------------------------------------------------------------
# Reference-model core (RESEARCH_tier1_reference_model.md §9, verbatim math)
# ---------------------------------------------------------------------------

def h_r(eps, T_self_C, T_air_C):
    T_m_K = 0.5 * ((T_self_C + T_C_to_K) + (T_air_C + T_C_to_K))
    return 4.0 * eps * SIGMA * T_m_K ** 3


def h_c_eff(h_c_natural, v_rel):
    return h_c_natural + 5.0 * v_rel ** 0.8


def tier1_step(state, env, dt):
    T = state["T_C"]
    A = state["A_surf"]
    eps = state["eps"]
    hr = h_r(eps, T, env["T_air"])
    hc = h_c_eff(env["h_c_natural"], env["v_rel"])
    Fsky = state.get("F_sky", 1.0)
    W_env = hc + hr
    W_baseline = env["h_c_natural"] + hr

    T_env = (hc * env["T_air"] + hr * Fsky * env["T_sky"]
             + hr * (1 - Fsky) * env["T_air"]) / W_env

    W_total = W_env
    W_sum = W_env * (T_env + env.get("DeltaSolar_C", 0.0))

    for src in env.get("sources", []):
        w_pa = hr * src["Coupling"] * src.get("vis", 1.0) / A
        if w_pa <= 0:
            continue
        W_sum += w_pa * src["T_B"]
        W_total += w_pa

    T_eq = W_sum / W_total
    tau_scale = max(0.01, min(1.0, W_baseline / W_total))
    tau_eff = max(0.1, state["tau_preset"] * tau_scale)
    return T_eq + (T - T_eq) * math.exp(-dt / tau_eff)


def swinbank_sky_C(T_air_C):
    """Clear-sky effective sky temperature (Swinbank 1963), K in, K out."""
    T_air_K = T_air_C + T_C_to_K
    return 0.0552 * T_air_K ** 1.5 - T_C_to_K


# ---------------------------------------------------------------------------
# Materials ([CALIBRATED]/[ASSUMPTION] — see module docstring)
# ---------------------------------------------------------------------------
K_SUN_C = 85.0     # [CALIBRATED] on the asphalt peak gap only (declared above)

MATERIALS = {
    "asphalt": dict(alpha=0.91, tau=10800.0, ground_coupling=5.0),
    "soil":    dict(alpha=0.45, tau=5400.0,  ground_coupling=3.5),
    "grass":   dict(alpha=0.25, tau=900.0,   ground_coupling=0.1),
}

SITES = {
    "asphalt": (ref.ASPHALT_DAVIS, ref.ASPHALT_SOLAR_NOON_H, ref.ASPHALT_DAYLIGHT_H),
    "grass":   (ref.GRASS_FORTPECK, ref.GRASS_SOLAR_NOON_H, ref.GRASS_DAYLIGHT_H),
    "soil":    (ref.SOIL_DESERTROCK, ref.SOIL_SOLAR_NOON_H, ref.SOIL_DAYLIGHT_H),
}


def interp_cyclic(table, h):
    """Piecewise-linear cyclic interpolation of {hour: (surf, air)} -> (surf, air)."""
    hours = sorted(table)
    h = h % 24.0
    for i, h0 in enumerate(hours):
        h1 = hours[(i + 1) % len(hours)]
        span = (h1 - h0) % 24.0 or 24.0
        d = (h - h0) % 24.0
        if d < span:
            f = d / span
            s0, a0 = table[h0]
            s1, a1 = table[h1]
            return s0 + f * (s1 - s0), a0 + f * (a1 - a0)
    return table[hours[0]]


def elev_fac(h, noon, daylight):
    rise = noon - daylight / 2.0
    x = (h - rise) % 24.0
    if x >= daylight:
        return 0.0
    return math.sin(math.pi * x / daylight) ** 1.1


def run_day(material, air_table, noon, daylight, dt=60.0, days=2):
    """Integrate `days` diurnal cycles; return ({hour: T_C} for the last day,
    peak_hour at dt resolution). The half-hour table is for display/means; the
    peak hour must NOT be read from it — half-hour bins quantized two different
    lags into the same bin in this fixture's first run (a check mis-measuring,
    the same defect class as reading stale frames)."""
    m = MATERIALS[material]
    t_mean_air = sum(v[1] for v in air_table.values()) / len(air_table)
    state = dict(T_C=t_mean_air, A_surf=2.4, eps=0.95, F_sky=1.0, tau_preset=m["tau"])
    out = {}
    peak = (-1e9, 0.0)
    n = int(days * 24 * 3600 / dt)
    for i in range(n):
        h = (i * dt / 3600.0) % 24.0
        _, air = interp_cyclic(air_table, h)
        env = dict(
            T_air=air,
            T_sky=swinbank_sky_C(air),
            h_c_natural=4.0,
            v_rel=1.0,
            DeltaSolar_C=m["alpha"] * K_SUN_C * elev_fac(h, noon, daylight),
            sources=[dict(T_B=t_mean_air, Coupling=m["ground_coupling"], vis=1.0)],
        )
        state["T_C"] = tier1_step(state, env, dt)
        if i >= n - int(24 * 3600 / dt):
            out.setdefault(round(h * 2) / 2.0, state["T_C"])
            if state["T_C"] > peak[0]:
                peak = (state["T_C"], h)
    return out, peak[1]


def main():
    checks = []

    def check(name, ok, detail):
        checks.append((name, bool(ok), detail))
        print("  %-62s %s  (%s)" % (name, "PASS" if ok else "FAIL", detail))

    # Per-site runs: each material driven by ITS source's measured air curve.
    model, model_peak = {}, {}
    for mat, (table, noon, daylight) in SITES.items():
        air_only = {h: v for h, v in table.items()}
        model[mat], model_peak[mat] = run_day(mat, air_only, noon, daylight)

    # Comparison tables.
    for mat, (table, noon, _) in SITES.items():
        print("\n== %s (solar noon %.1f h) — measured vs model ==" % (mat, noon))
        print("  hour  meas_surf  meas_air  model_surf")
        for h in sorted(table):
            ms, ma = table[h]
            mo = model[mat].get(float(h), model[mat].get(h))
            print("  %4.1f  %8.1f  %8.1f  %9.1f" % (h, ms, ma, mo if mo is not None else float("nan")))

    print("\n== relations ==")

    # A1: asphalt model peak lags solar noon within the band. [validation]
    table, noon, _ = SITES["asphalt"]
    lag = (model_peak["asphalt"] - noon) % 24.0
    lag = lag if lag < 12 else lag - 24.0
    meas_lag = (max(table, key=lambda h: table[h][0]) - noon) % 24.0
    lo, hi = ref.BAND_ASPHALT_LAG_H
    check("A1 asphalt peak lags solar noon within (%.2f, %.1f) h" % (lo, hi),
          lo < lag < hi, "model lag=%.2f h, measured lag=%.2f h" % (lag, meas_lag))

    # Shared-air run for cross-material relations: all three under Davis air.
    d_table, d_noon, d_daylight = SITES["asphalt"]
    shared, shared_peak = {}, {}
    for m in MATERIALS:
        shared[m], shared_peak[m] = run_day(m, d_table, d_noon, d_daylight)
    # A2: asphalt lags grass (shared air). [validation: taus assumed, not fitted]
    lag_a = (shared_peak["asphalt"] - d_noon) % 24.0
    lag_g = (shared_peak["grass"] - d_noon) % 24.0
    check("A2 asphalt lags grass at peak (shared air)", lag_a > lag_g,
          "asphalt=%.2f h, grass=%.2f h" % (lag_a, lag_g))

    # A3: pre-dawn sign flip (shared air). [validation: emergent from ground
    # coupling + radiative sky loss]
    p0, p1 = ref.PREDAWN_WINDOW_H
    hours_pre = [h for h in shared["asphalt"] if p0 <= h <= p1]
    a_pre = sum(shared["asphalt"][h] - interp_cyclic(d_table, h)[1] for h in hours_pre) / len(hours_pre)
    g_pre = sum(shared["grass"][h] - interp_cyclic(d_table, h)[1] for h in hours_pre) / len(hours_pre)
    check("A3a pre-dawn asphalt >= +%.1f C above air (shared air)" %
          ref.BAND_PREDAWN_ASPHALT_ABOVE_AIR_MIN_C,
          a_pre >= ref.BAND_PREDAWN_ASPHALT_ABOVE_AIR_MIN_C, "asphalt-air=%+.2f C" % a_pre)
    check("A3b pre-dawn grass BELOW air (shared air)", g_pre < 0.0,
          "grass-air=%+.2f C" % g_pre)

    # A4: afternoon asphalt > grass, every hour in the window (shared air).
    f0, f1 = ref.AFTERNOON_WINDOW_H
    aft_hours = [h for h in shared["asphalt"] if f0 <= h <= f1]
    worst = min(shared["asphalt"][h] - shared["grass"][h] for h in aft_hours)
    check("A4 afternoon asphalt > grass at every hour %d-%d (shared air)" % (f0, f1),
          worst > 0.0, "min gap=%+.2f C" % worst)

    # A5: per-site amplitude ratio in band. [validation]
    lo, hi = ref.BAND_AMPLITUDE_RATIO
    for mat, (table, _, _) in SITES.items():
        good_hours = ([h for h in table if h not in ref.GRASS_CLOUDY_HOURS]
                      if mat == "grass" else list(table))
        meas_amp = (max(table[h][0] for h in good_hours)
                    - min(table[h][0] for h in good_hours))
        mod_hours = [h for h in model[mat]
                     if not (mat == "grass" and int(h) in ref.GRASS_CLOUDY_HOURS)]
        mod_amp = (max(model[mat][h] for h in mod_hours)
                   - min(model[mat][h] for h in mod_hours))
        ratio = mod_amp / meas_amp
        check("A5 %s amplitude ratio model/measured in (%.1f, %.1f)" % (mat, lo, hi),
              lo < ratio < hi, "model=%.1f C, measured=%.1f C, ratio=%.2f" %
              (mod_amp, meas_amp, ratio))

    # A6: model surface amplitude exceeds its driving air amplitude. [validation]
    for mat, (table, _, _) in SITES.items():
        air_amp = (max(v[1] for v in table.values()) - min(v[1] for v in table.values()))
        mod_amp = max(model[mat].values()) - min(model[mat].values())
        check("A6 %s surface amplitude > air amplitude" % mat, mod_amp > air_amp,
              "surf=%.1f C, air=%.1f C" % (mod_amp, air_amp))

    # A7: afternoon surface-minus-own-air ordering asphalt > soil > grass —
    # the portable anchor. Asphalt's gap is calibrated (K_SUN); the ORDERING of
    # soil and grass against it is prediction.
    gaps = {}
    for mat, (table, _, _) in SITES.items():
        hs = [h for h in model[mat] if f0 <= h <= f1]
        gaps[mat] = sum(model[mat][h] - interp_cyclic(table, h)[1] for h in hs) / len(hs)
    o1, o2, o3 = ref.BAND_AFTERNOON_GAP_ORDER
    check("A7 afternoon surface-air gap ordering %s > %s > %s" % (o1, o2, o3),
          gaps[o1] > gaps[o2] > gaps[o3],
          "asphalt=%+.1f soil=%+.1f grass=%+.1f C" %
          (gaps["asphalt"], gaps["soil"], gaps["grass"]))

    # Printed, never asserted: the cross-source synthesized gaps.
    print("\n[printed only — synthesized cross-source, different climates] "
          "shared-air afternoon asphalt-grass mean gap: %+.1f C (lit ~+15, synthesized)"
          % (sum(shared["asphalt"][h] - shared["grass"][h] for h in aft_hours) / len(aft_hours)))
    print("[printed only] asphalt peak gap vs own air (CALIBRATION target ~+30):"
          " %+.1f C" % max(model["asphalt"][h] - interp_cyclic(SITES["asphalt"][0], h)[1]
                           for h in model["asphalt"]))

    fails = [c for c in checks if not c[1]]
    print("\n%s: %d/%d relations hold" %
          ("PASS" if not fails else "FAIL", len(checks) - len(fails), len(checks)))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
