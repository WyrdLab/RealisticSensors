#!/usr/bin/env python3
"""verify_hadron640.py — offline calibration model for the Hadron-640 detector preset
(Plan 2, rung (a): calibrated-sensor). Sibling of verify_inband_planck.py.

Derive every calibrated knob value offline, anchored to the published
datasheet where one exists and to first-principles optics where it does not, BEFORE
swapping it into the UE detector stack and spending a round-trip. NO new seam — these
are values for the EXISTING FThermalConfig knobs (ThermalSensor.h / ThermalRadiancePipeline.h):
    SpectralMode, BandLow/HighMicrons, NETD_C, MTFBlurSigmaPixels,
    FPNGainSigma, FPNOffsetSigmaC, DeadPixelFraction, DeadPixelMode.

ANCHOR PROVENANCE (say where each number comes from and what would make it wrong):
  [DATASHEET]   Teledyne FLIR Hadron 640R Engineering Datasheet (102-2053-40 R100) and the
                Boson 640 core it carries. The numbers used:
                  detector   = VOx uncooled microbolometer
                  resolution = 640 × 512
                  pixel pitch= 12 µm
                  band       = 7.5 – 13.5 µm  (LWIR)
                  NETD       = 50 mK = 0.05 °C   @ f/1.0, 25 °C scene
                  f-number   = f/1.0   (the NETD spec condition)
                Wrong if: a different lens variant changes the f-number, or the core is the
                Boson+ (NETD 20 mK) rather than the base Boson (50 mK).
  [DERIVED]     MTFBlurSigmaPixels — from diffraction-limited f/1.0 optics × the 12 µm pixel
                aperture, fit to an equivalent Gaussian PSF in detector pixels (see §3).
                Wrong if: the engine's render already applies a blur ≠ the geometric pixel
                aperture, or the dominant real-world blur is aberration (not diffraction).
  [ASSUMPTION]  FPN residual NU and dead-pixel operability — the datasheet publishes neither
                (NETD is TEMPORAL noise only; operability/RNU not in the engineering sheet).
                Documented placeholders, flagged loudly; Scott to override from a Boson
                operability / RNU spec if he has one. See §4 / §5.

Run:  python3 scripts/verify_hadron640.py
Deps: numpy only.
"""

import numpy as np

# ============================================================================
# Datasheet anchors  [DATASHEET]
# ============================================================================
PIXEL_PITCH_UM = 12.0          # µm
BAND_LOW_UM    = 7.5           # µm
BAND_HIGH_UM   = 13.5          # µm
NETD_C         = 0.05          # °C  (50 mK @ f/1.0, 25 °C scene)
F_NUMBER       = 1.0           # f/#  (NETD spec condition)
RES_W, RES_H   = 640, 512

# representative wavelength for the diffraction calc: band centre.
# Diffraction scales ∝ λ, so this is the single most sensitive optics input.
LAMBDA_UM = 0.5 * (BAND_LOW_UM + BAND_HIGH_UM)   # 10.5 µm

# ============================================================================
# §3 — DERIVE MTFBlurSigmaPixels from system optics  [DERIVED]
# ============================================================================
# Three contributions to the spatial MTF, all in cycles per unit length at the
# focal plane (we work in cycles/pixel = cycles/length × pitch):
#   - diffraction-limited circular aperture (incoherent):
#       MTF_diff(f) = (2/π)[acos(ρ) − ρ√(1−ρ²)],  ρ = f/f_c,  f_c = 1/(λ·F)
#   - detector pixel aperture (boxcar of width = pitch, ~100% fill):
#       MTF_det(f) = |sinc(pitch·f)|
#   - the sampling Nyquist sits at f_N = 1/(2·pitch) = 0.5 cycles/pixel.
# We fit a Gaussian PSF (MTF_gauss = exp(−2π²σ²f̃²), f̃ in cycles/pixel) to the
# model MTF over [0, Nyquist] by least squares → σ in PIXELS, the knob's unit.

NYQUIST_CYC_PER_PX = 0.5

def mtf_diffraction(f_cyc_per_um):
    """Incoherent diffraction MTF of a circular aperture. f in cycles/µm."""
    f_c = 1.0 / (LAMBDA_UM * F_NUMBER)          # cutoff, cycles/µm
    rho = np.clip(f_cyc_per_um / f_c, 0.0, 1.0)
    return (2.0 / np.pi) * (np.arccos(rho) - rho * np.sqrt(np.clip(1.0 - rho**2, 0.0, 1.0)))

def mtf_detector(f_cyc_per_um):
    """Pixel-aperture (boxcar, width=pitch) MTF. f in cycles/µm."""
    x = PIXEL_PITCH_UM * f_cyc_per_um
    return np.abs(np.sinc(x))                   # np.sinc(x) = sin(πx)/(πx)

def fit_gaussian_sigma_px(include_detector):
    """Least-squares Gaussian σ (pixels) matching the model MTF to Nyquist."""
    f_tilde = np.linspace(1e-4, NYQUIST_CYC_PER_PX, 256)   # cycles/pixel
    f_um = f_tilde / PIXEL_PITCH_UM                        # cycles/µm
    model = mtf_diffraction(f_um)
    if include_detector:
        model = model * mtf_detector(f_um)
    # MTF_gauss = exp(−2π²σ²f̃²); ln(model) = −2π²σ² f̃²  → linear LS through origin in f̃².
    mask = model > 1e-3
    x = (2.0 * np.pi**2) * (f_tilde[mask] ** 2)
    y = -np.log(model[mask])
    sigma2 = float(np.dot(x, y) / np.dot(x, x))            # slope, no intercept
    return np.sqrt(max(sigma2, 0.0))

def aperture_only_sigma_px():
    """Gaussian σ (pixels) of the bare pixel-aperture boxcar = pitch/√12."""
    return 1.0 / np.sqrt(12.0)                             # uniform-width-1 std in pixels

# ============================================================================
# §1/§2 helpers — in-band radiance sanity (reuse Widger-Woodall, band check)
# ============================================================================
H, C, KB = 6.62607015e-34, 2.99792458e8, 1.380649e-23
C2 = H * C / KB
SIGMA = 2.0 * np.pi**5 * KB**4 / (15.0 * H**3 * C**2)

def G_tail(x, nterms=24):
    x = float(x); s = 0.0
    for n in range(1, nterms + 1):
        s += np.exp(-n * x) * (x**3 / n + 3 * x**2 / n**2 + 6 * x / n**3 + 6 / n**4)
    return s

def L_band(lo_um, hi_um, T_K):
    x1 = C2 / (lo_um * 1e-6 * T_K)
    x2 = C2 / (hi_um * 1e-6 * T_K)
    pref = 2.0 * KB**4 / (H**3 * C**2) * T_K**4
    return pref * (G_tail(x2) - G_tail(x1))


def main():
    ok = True
    print("Hadron-640 calibration model  —  anchors tagged [DATASHEET]/[DERIVED]/[ASSUMPTION]\n")

    # --- §1 band sanity -----------------------------------------------------
    print("[1] band radiance sanity (Widger-Woodall, the same LUT method S12 ships)")
    for T in (273.15, 313.15):    # 0 °C, 40 °C
        L = L_band(BAND_LOW_UM, BAND_HIGH_UM, T)
        frac = L / (SIGMA * T**4 / np.pi)
        print(f"    T={T-273.15:5.1f}°C  L_[7.5,13.5]={L:8.3f} W/m²/sr  "
              f"= {frac*100:5.1f}% of full graybody radiance")
    band_ok = 0.30 < L_band(BAND_LOW_UM, BAND_HIGH_UM, 313.15) / (SIGMA * 313.15**4 / np.pi) < 0.55
    ok &= band_ok
    print(f"    [{'ok' if band_ok else 'FAIL'}] LWIR captures a physically-sane radiance fraction\n")

    # --- §3 MTF derivation --------------------------------------------------
    print(f"[3] MTF → MTFBlurSigmaPixels  (f/{F_NUMBER:.1f}, λ={LAMBDA_UM:.1f}µm, pitch={PIXEL_PITCH_UM:.0f}µm)")
    f_c_um = 1.0 / (LAMBDA_UM * F_NUMBER)
    f_c_cyc_px = f_c_um * PIXEL_PITCH_UM
    # spot MTF values at Nyquist for the record
    fN_um = NYQUIST_CYC_PER_PX / PIXEL_PITCH_UM
    mtf_d_N  = float(mtf_diffraction(np.array([fN_um]))[0])
    mtf_det_N = float(mtf_detector(np.array([fN_um]))[0])
    sig_sys     = fit_gaussian_sigma_px(include_detector=True)    # optics × pixel aperture
    sig_optics  = fit_gaussian_sigma_px(include_detector=False)   # optics only
    sig_aperture = aperture_only_sigma_px()                       # bare pixel boxcar
    sig_quad = np.sqrt(max(sig_sys**2 - sig_aperture**2, 0.0))    # system ⊖ aperture (quadrature)
    print(f"    diffraction cutoff   = {f_c_cyc_px:.3f} cyc/px  ({'>' if f_c_cyc_px>NYQUIST_CYC_PER_PX else '<'} Nyquist 0.5 → sampling-limited)")
    print(f"    MTF @ Nyquist        : diffraction={mtf_d_N:.3f}  pixel-aperture={mtf_det_N:.3f}  system={mtf_d_N*mtf_det_N:.3f}")
    print(f"    σ (system: optics×aperture)  = {sig_sys:.3f} px")
    print(f"    σ (optics only)              = {sig_optics:.3f} px   ← RECOMMENDED knob value")
    print(f"    σ (bare pixel aperture)      = {sig_aperture:.3f} px  (= pitch/√12; already ~in the render's area sampling)")
    print(f"    σ (system ⊖ aperture, quad)  = {sig_quad:.3f} px   (use if render does NOT area-sample)")
    # Recommendation: UE SceneCapture area-samples the rasterised scene, so the geometric
    # pixel aperture is approximately already present → the ADDED blur the knob should model
    # is the optics PSF. RECOMMENDED = optics-only σ. (Scott's call — see the decision list.)
    MTF_SIGMA_PX = float(round(sig_optics, 3))
    # regression pin: f/1 LWIR diffraction is ~1-pixel-scale, so σ lands sub-pixel in [0.3,0.7].
    mtf_ok = 0.30 < MTF_SIGMA_PX < 0.70 and sig_optics < sig_sys
    ok &= mtf_ok
    print(f"    [{'ok' if mtf_ok else 'FAIL'}] derived σ is sub-pixel and optics-only < system (sane ordering)\n")

    # --- §4 FPN residual NU  [ASSUMPTION] -----------------------------------
    print("[4] FPN residual non-uniformity  [ASSUMPTION — NOT on the datasheet]")
    # Post-2-point-NUC residual spatial NU on a well-corrected microbolometer core is
    # commonly at the NETD level or a little above. We set the OFFSET residual ≈ NETD and
    # a small PRNU gain residual. These are placeholders to be replaced by a Boson RNU spec.
    FPN_OFFSET_SIGMA_C = round(NETD_C, 3)     # ≈ temporal NETD as a spatial residual
    FPN_GAIN_SIGMA     = 0.003                # 0.3% residual PRNU
    print(f"    FPNOffsetSigmaC = {FPN_OFFSET_SIGMA_C} °C   (≈ NETD; replace with a published RNU figure)")
    print(f"    FPNGainSigma    = {FPN_GAIN_SIGMA}        (0.3% residual PRNU, assumed)")
    print("    [flag] both are documented ASSUMPTIONS — the datasheet gives temporal NETD only\n")

    # --- §5 dead pixels  [ASSUMPTION] ---------------------------------------
    print("[5] dead-pixel operability  [ASSUMPTION — confirm from Boson operability spec]")
    DEAD_FRACTION = 0.001          # 99.9% operability — typical microbolometer order of magnitude
    print(f"    DeadPixelFraction = {DEAD_FRACTION}  (99.9% operability, ASSUMED; engineering sheet did not list it)")
    print("    DeadPixelMode     = StuckCold  (visual convention; real cores flag+replace)")
    print("    [flag] operability not in the engineering datasheet pulled — needs the Boson spec\n")

    # --- preset dict --------------------------------------------------------
    print("=" * 72)
    print("HADRON_640 preset  (paste target — exact FThermalConfig knob values):")
    print("=" * 72)
    preset = {
        "Config.SpectralMode":      "ThermalSpectralMode.RBand",   # [DATASHEET] LWIR band
        "Config.BandLowMicrons":    BAND_LOW_UM,                   # [DATASHEET] 7.5
        "Config.BandHighMicrons":   BAND_HIGH_UM,                  # [DATASHEET] 13.5
        "Config.NETD_C":            NETD_C,                        # [DATASHEET] 50 mK
        "Config.bEnableMTF":        True,
        "Config.MTFBlurSigmaPixels": MTF_SIGMA_PX,                 # [DERIVED] optics-only
        "Config.bEnableFPN":        True,
        "Config.FPNOffsetSigmaC":   FPN_OFFSET_SIGMA_C,            # [ASSUMPTION]
        "Config.FPNGainSigma":      FPN_GAIN_SIGMA,                # [ASSUMPTION]
        "Config.bEnableDeadPixels": True,
        "Config.DeadPixelFraction": DEAD_FRACTION,                # [ASSUMPTION]
        "Config.DeadPixelMode":     "StuckCold",
    }
    for k, v in preset.items():
        print(f"    {k:28s} = {v!r}")

    print("\nRESULT:", "PASS — Hadron-640 knob values derived + pinned" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
