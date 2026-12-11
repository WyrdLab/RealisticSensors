"""rs_client.presets — calibrated real-sensor configuration presets.

Each preset is a plain dict of FThermalConfig knob overrides, using the SAME keys
``configure_sensor`` / a stage.json ``properties`` block accept. Apply one with::

    from rs_client import HADRON_640
    runner.rs.configure_sensor(sensor, HADRON_640)

Every value is DERIVED + PINNED offline in the original thermal repo's ``scripts/verify_hadron640.py``;
that model is the provenance record — it tags each number [DATASHEET] / [DERIVED] /
[ASSUMPTION] and shows the optics math behind the MTF figure. Do not edit a value
here without re-running (and updating) that model — the preset is the frozen output
of the derivation, not an independent source of truth.
"""
from __future__ import annotations

# ============================================================================
# Teledyne FLIR Hadron 640R  (Boson 640 LWIR core)
# ----------------------------------------------------------------------------
# Anchor: Teledyne FLIR Hadron 640R Engineering Datasheet (102-2053-40 R100) and
# the Boson 640 core it carries. Full provenance + derivation: verify_hadron640.py.
#   [DATASHEET]   band 7.5–13.5 µm · NETD 50 mK @ f/1.0,25 °C · 12 µm pitch · 640×512
#   [DERIVED]     MTFBlurSigmaPixels — f/1.0 diffraction × 12 µm aperture, Gaussian-fit
#   [ASSUMPTION]  FPN residual NU + dead-pixel operability — NOT on the datasheet
#                 (it publishes temporal NETD only); documented placeholders, replace
#                 if a Boson RNU / operability spec surfaces.
# ============================================================================
HADRON_640 = {
    # radiance band — [DATASHEET] LWIR 7.5–13.5 µm
    "Config.SpectralMode":       "ThermalSpectralMode.RBand",
    "Config.BandLowMicrons":     7.5,
    "Config.BandHighMicrons":    13.5,
    # temporal noise — [DATASHEET] NETD 50 mK
    "Config.NETD_C":             0.05,
    # optics blur — [DERIVED] σ≈0.43 px (sub-pixel: f/1.0 LWIR diffraction is ~1-pixel-scale)
    "Config.bEnableMTF":         True,
    "Config.MTFBlurSigmaPixels": 0.427,
    # residual non-uniformity — [ASSUMPTION] ≈NETD offset + 0.3% PRNU gain
    "Config.bEnableFPN":         True,
    "Config.FPNOffsetSigmaC":    0.05,
    "Config.FPNGainSigma":       0.003,
    # operability — [ASSUMPTION] 99.9% (StuckCold is a visual convention)
    "Config.bEnableDeadPixels":  True,
    "Config.DeadPixelFraction":  0.001,
    "Config.DeadPixelMode":      "StuckCold",
}

# Registry so callers can look a preset up by name (e.g. from a stage.json field later).
PRESETS = {
    "Hadron640": HADRON_640,
}
