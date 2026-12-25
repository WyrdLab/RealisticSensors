// ThermalSky.h — THE effective sky temperature, as pure functions.
//
// Surface-state contract §4's rule for the equilibrium applies here too: there is exactly
// ONE sky implementation and it takes numbers, not a world. `UThermalWorldSubsystem::
// GetEnvironmentAtHour` is a RESOLVER that gathers air / humidity / cloud / model out of the
// composed environment and calls in here, once, at the end of composition (ADR-0030 decision 5).
//
// TWO SKIES, ONE RESOLVE (ADR-0031). `ResolveSky` returns BOTH:
//   - `SkyTemperature_C`         — BROADBAND hemispherical, the quantity the energy balance
//                                  wants (Li et al.'s pyrgeometer-scale fit + a cloud term).
//   - `SkyTemperatureInband_C`   — 8-14 µm hemispherical, the quantity a long-wave CAMERA sees
//                                  reflected in a low-emissivity surface. In the atmospheric
//                                  window the clear sky is 24-37 K colder than the broadband
//                                  value, and that difference IS the picture on bare metal.
// They share every input (the same P_w, the same n_eff, the same composition site) and differ
// only in which measured emissivity chain they walk. Mixing them is a signed error in both
// directions, so the two scales are kept apart deliberately — see `ClearSkyTotalEmissivityLBL`
// (the LBL-scale dew-point fit) and `SkyInbandClearEmissivity` (which decides, per model, what
// dew point to walk it with).
//
// Ref: docs/adr/0030-clear-sky-temperature-follows-air-and-humidity.md and its appendix (the
// research note it cites; its §0-§7 are folded there with their numbers, and only its "What would
// change these conclusions" stays in the archived note). Section references below
// are to that note UNLESS they are marked "in-band note", which means the note folded into the
// appendix of docs/adr/0031-inband-sky-for-the-reflected-term.md (§0-§6 likewise).
#pragma once

#include "CoreMinimal.h"

#include "ThermalSky.generated.h"

/**
 * EClearSkyModel — how a climate profile answers "how cold is the CLEAR sky here?".
 *
 * `Humidity` is the default and the physical one: the sky is computed from the LIVE air
 * temperature and the profile's relative humidity, so it breathes through the day instead of
 * sitting at one authored number (ADR-0030 decision 1).
 *
 * `Fixed` means the author is stating the clear-sky temperature outright, and it exists for the
 * two cases where a formula is the wrong instrument, NOT for compatibility (ADR-0030 decision 3):
 *   - an INDOOR profile, where the "sky" is a ceiling at room temperature and there is no
 *     atmosphere to model (the `Indoor` preset's constructor sets this);
 *   - a scene whose sky temperature is KNOWN — a measured pyrgeometer value, or a deliberate
 *     radiometric test sky such as S12's, where the whole point of the stage is a specified sky.
 * Either way the CLOUD term of decision 2 still applies on top: one cloud rule for both models.
 */
UENUM(BlueprintType)
enum class EClearSkyModel : uint8
{
    /** Li, Jiang & Coimbra (2017) recalibrated all-day Brunt form on the live air + humidity. */
    Humidity UMETA(DisplayName = "Humidity (live air + RH)"),
    /** `ClearSkyTemperature_C` verbatim as the clear-sky value. */
    Fixed    UMETA(DisplayName = "Fixed clear-sky temperature"),
};

namespace RS::Thermal
{
    // ========================================================================
    // Coefficients — every one of them cited, none of them tuned here
    // ========================================================================

    /** Magnus / Alduchov & Eskridge (1996) saturation vapour pressure over WATER, as Li et al.
     *  write it: `P_w = 6.1094 · (RH/100) · exp(17.625·T / (T + 243.04))` hPa. Below 0 °C this is
     *  the frost-point-free convention the emissivity regressions were themselves fitted with, so
     *  the two agree by construction. Ref: research note §5 (Li et al. Eqs. 5-6;
     *  UNVERIFIED-AGAINST-PRIMARY — the constants reached us through Li, not through Alduchov &
     *  Eskridge). */
    constexpr float MagnusA_hPa   = 6.1094f;
    constexpr float MagnusB       = 17.625f;
    constexpr float MagnusC_C     = 243.04f;

    /** Li, Jiang & Coimbra (2017) Eq. 22c — the ALL-DAY recalibrated Brunt form,
     *  `eps_clear = 0.618 + 0.056·sqrt(P_w[hPa])`. Clear-sky RMSE 13.25 W/m², rRMSE 4.37 % over
     *  seven SURFRAD stations, bias under 1 W/m²; about 2.4 K in sky temperature at 35 °C, 2.8 K
     *  at 18 °C, 3.8 K at −10 °C.
     *
     *  ONE coefficient set for the whole 24 hours ON PURPOSE. The paper's separate day (22a,
     *  0.598) and night (22b, 0.633) sets each fit their own half better, and switching between
     *  them steps eps by 0.035 — 3.0 K of sky, 14 W/m² — at the instant the sun crosses the
     *  horizon, which is a visible artefact in a thermal time-lapse. Ref: note §4 and §7 reason 3. */
    constexpr float BruntIntercept = 0.618f;
    constexpr float BruntSlope     = 0.056f;

    /** Martin & Berdahl (1984) cloud factor as restated by Zhang et al. and TRNSYS:
     *  `C = n · eps_c · exp(−h/h0)` with cloud emissivity `eps_c = 1` (an opaque deck), base
     *  height `h = 2 km` and scale height `h0 = 8.2 km`, so `exp(−2/8.2) = 0.7836`.
     *
     *  DEBT(physics): ONE cloud-base height for every climate on Earth. The knob is physically
     *  meaningful and the profile simply does not carry it — thin cirrus at 8 km with eps_c 0.4
     *  is `0.15·n`, a fifth of this. The proper version authors cloud base (and optionally a thin
     *  /opaque split, which the same formula superposes) on the climate profile. Ref: note §3.1.
     *
     *  DEBT(validation): no source validates THIS pairing — Li's clear-sky fit under Martin &
     *  Berdahl's cloud term. The nearest anchors are ~20-25 W/m² (4-6 K) all-sky, and cloud-base
     *  height, which we are guessing, dominates that. Ref: note §7 "Clouds". */
    constexpr float CloudBaseFactor = 0.7836f;

    /** The precipitation rate (mm/h) at which the sky counts as FULLY overcast for the cloud term
     *  — ADR-0030 decision 2b. It cannot precipitate out of a clear sky, so a scene that is
     *  raining or snowing has a deck over it whatever its authored `CloudCover` says, and
     *  evaluating the CLEAR-sky form there evaluates a sky that is not present.
     *
     *  Why a ramp and not a step: a hard 0→1 at any intensity above zero makes the sky jump
     *  several K the instant drizzle starts, and a weather volume with a soft edge (ADR-0018
     *  slice 2b) ramps its intensity across the skirt — a step there would put a hard line in the
     *  sky temperature across a blend that exists precisely to avoid one.
     *
     *  DEBT(physics): 0.5 mm/h IS A GUESS. The codebase's existing precipitation constants are
     *  the surface-wetting SATURATION points — `kWetIntensitySaturate_mm_per_h` 5.0 and
     *  `kSnowIntensitySaturate_mm_per_h` 2.0 in `EvaluateSurfaceConditions` — and those are
     *  "steady rain" and "steady snow", far too long a ramp for this: 1 mm/h of rain already
     *  falls from a solid deck, and ramping to 5 would report it as 20 % cloud. The only "light"
     *  figure the codebase carries is prose — "Light drizzle ~0.5" on `FThermalEnvironment::PrecipitationIntensity`
     *  and S08's phase table — so this constant takes that number and is a judgement, not a
     *  citation. The proper version reads a cloud fraction from the weather authoring directly
     *  (a precipitating volume would state its deck), which removes the ramp entirely. */
    constexpr float FullOvercastIntensity_mm_per_h = 0.5f;

    /** 0 °C in kelvin. */
    constexpr float CelsiusToKelvin = 273.15f;

    // ------------------------------------------------------------------------
    // ADR-0031 — the SECOND sky: 8-14 µm, hemispherical, for the REFLECTED term
    // ------------------------------------------------------------------------

    /** Berdahl & Martin (1984) Eq. 2 — the 24-hour-average TOTAL (pyrgeometer) clear-sky
     *  emissivity as a quadratic in dew point: `eps_s = 0.711 + 0.56·(T_dp/100) + 0.73·(T_dp/100)²`.
     *  Read from LBL-15367 (the preprint was opened in full — in-band note §0).
     *
     *  THIS IS A DIFFERENT EMISSIVITY SCALE FROM `BruntIntercept`/`BruntSlope` ABOVE, and the two
     *  must never be swapped into each other's formula. Li et al.'s SURFRAD recalibration sits
     *  0.035-0.045 ABOVE this LBL fit at the same dew point (0.850 vs 0.812 at T_dp = 15 °C).
     *  Feeding Li's eps into the window map below raises `eps_w` by 0.07-0.08 and WARMS the
     *  in-band sky by 7-9 K — a silent signed error, because both numbers look like emissivities.
     *  The band radiometer that produced the window map was blackbody-calibrated every half hour,
     *  so the trustworthy object is the CHAIN "dew point → LBL eps_s → eps_w", not either eps on
     *  its own. Ref: in-band note §2.2 "Scale caveat". */
    constexpr float BerdahlTotalEps0 = 0.711f;
    constexpr float BerdahlTotalEps1 = 0.56f;
    constexpr float BerdahlTotalEps2 = 0.73f;

    /** Martin & Berdahl (1984) Eq. 11 — the HEMISPHERICAL 8.1-13.7 µm window emissivity as a
     *  quadratic in the total emissivity above: `eps_w = −0.034 − 0.773·eps_s + 1.807·eps_s²`.
     *  Read from LBL-16344 §5 and independently recomputed by the note's author from the 1982
     *  Table 2 angular coefficients (`1 − (1−eps_s)(C·eps_s + D)`, C = 1.8068, D = 1.0340), which
     *  agree to the third decimal. 57 station-months, six southern-US cities, 1979-80, five
     *  zenith angles, seven filter bands. Ref: in-band note §2.2.
     *
     *  Two properties this code leans on, both checked by hand: the quadratic passes exactly
     *  through (1, 1) — a grey sky has a grey window — and it is increasing above
     *  `eps_s = 0.773/(2·1.807) = 0.2139`, which every reachable `eps_s` is well above.
     *
     *  DEBT(physics): it is HEMISPHERICAL, i.e. right for a horizontal DIFFUSE reflector and
     *  wrong for everything else — see the `DEBT(physics)` at `ComputeTemperatureField`
     *  (ThermalFrameCompute.cpp), which is where the consequence lands. */
    constexpr float WindowEps0 = -0.034f;
    constexpr float WindowEps1 = -0.773f;
    constexpr float WindowEps2 =  1.807f;

    /** The 8-14 µm band the in-band Planck integral runs over, µm.
     *
     *  NOTE: the MEASURED band behind the coefficients above is 8.1-13.7 µm (the LBL filter), not
     *  8.0-14.0. The wider band is what ADR-0031 decision 1 specifies and what "8-14 µm" means
     *  everywhere in the note. MEASURED DIRECTION (2026-09-22, an earlier note here asserted the
     *  opposite sign and was wrong): integrating 8.0-14.0 instead of 8.1-13.7 makes the in-band
     *  sky **COLDER**, by 0.17-0.29 K across the note's four §5 rows (−0.165 / −0.226 / −0.209 /
     *  −0.286 K). The long tail 13.7-14.0 µm sits further down the Planck curve than the band's
     *  middle, so widening there lowers the mean radiance the inverse has to match. It is inside
     *  the ±5 K working accuracy and is named in ADR-0031's "What this does NOT fix" along with
     *  the real camera's own band (a 7.5-13 µm bolometer differs again). */
    constexpr float InbandLowMicrons  =  8.0f;
    constexpr float InbandHighMicrons = 14.0f;

    /** Cloud-base depression for the IN-BAND cloud term: 6.5 K/km (the standard environmental
     *  lapse rate) × the same 2 km base height the broadband `CloudBaseFactor` assumes = 13 K.
     *
     *  The broadband term and this one are the SAME cloud described in the two bands' own terms.
     *  Broadband, a deck adds `(1−eps)·n·exp(−h/h0)` — an emissivity fill with an exponential
     *  atmospheric-transmission weight. In-band, the window is nearly transparent, so what fills
     *  it is the cloud's OWN Planck radiance at its base temperature: `Gamma = B(T_air − 13)/B(T_air)`,
     *  which evaluates to 0.79-0.82 over this simulator's air range — close to the broadband
     *  0.7836 by coincidence of the two very different derivations, not by construction.
     *  Ref: in-band note §3 (Kimball et al. 1982's structure, `T_c = T_0 − 0.0065·Z`).
     *
     *  DEBT(physics): inherits the broadband term's ONE cloud base for every climate on Earth,
     *  and additionally assumes an OPAQUE deck (eps_c = 1) where Kimball's best fit is 0.8. Both
     *  are named in the `CloudBaseFactor` DEBT above; the proper version authors cloud base and
     *  cloud emissivity on the climate profile and both terms read them. */
    constexpr float InbandCloudBaseDepression_K = 13.0f;

    // ------------------------------------------------------------------------
    // ADR-0032 — the sky a TILTED surface sees (the reflected term, per pixel)
    // ------------------------------------------------------------------------

    /** Martin & Berdahl (1982) LBL-14913 Eqs. 9-10, Table 2, the 8.1-13.7 µm filter row — the
     *  ANGULAR sky emissivity, wavelength and angle assumed separable with angle entering as air
     *  mass `1/cos θ`:
     *
     *      `eps_s(θ) = 1 − (1 − eps_s)·[t/t̄]·exp( b·(1.7 − 1/cos θ) )`
     *      `b = A·eps_s + B`,   `t/t̄ = C·eps_s + D`
     *
     *  with `eps_s` the TOTAL (pyrgeometer) sky emissivity on the LBL scale — the same scale
     *  `ClearSkyTotalEmissivityLBL` produces, and NOT Li's (see the scale caveat at
     *  `BerdahlTotalEps0`). The 1.7 is `2E₃(b) ≈ e^(−1.7b)` over 0 < b < 0.6.
     *
     *  Ref: in-band note §2.2 (VERIFIED — the note's author opened LBL-14913 in full and
     *  recomputed Eq. 11 from this same Table 2 row, agreeing to the third decimal).
     *
     *  DEBT(physics): the authors state the equation OVER-PREDICTS emissivity at θ = 80° (their
     *  80° data were down-weighted in the fit), so the near-horizon sky this reports is warm by
     *  an unstated amount — which biases a steeply tilted surface WARM. It is also zenith-only:
     *  the real window sky is azimuthally asymmetric (the sun's side is warmer), and nothing
     *  here carries azimuth. Both are named in ADR-0032's "What this does NOT fix". */
    constexpr float AngularCoeffA = 1.7915f;
    constexpr float AngularCoeffB = -1.1127f;
    constexpr float AngularCoeffC = 1.8068f;
    constexpr float AngularCoeffD = 1.0340f;

    /** The tilt table's resolution: 37 entries at 5° steps spanning β = 0…180° inclusive.
     *
     *  WHY 5° STEPS AND NOT COARSER (19 entries over 0…90° in round 1; 37 since round 2 ran the
     *  range on to 180°, below). `eps_w(β)` is smooth and monotone but its curvature is concentrated
     *  near β = 90° (the visible sky swings from "the whole dome" to "half a dome dominated by
     *  the warm horizon"). Over the note's §4 case the whole range spans 0.53 → 0.68, so a 5°
     *  cell carries at most ~0.012 of emissivity and linear interpolation's worst-case error is
     *  under 0.0004 — roughly 0.05 K of in-band sky, three orders inside the chain's own ±5 K.
     *  ADR-0032 decision 1 DELEGATED the resolution; this is the session's choice.
     *
     *  WHY IT RUNS PAST 90° (round 2). A surface with `F_sky < 0.5` inverts to β > 90° — an
     *  UNDERSIDE, which sees no sky above it and only the near-horizon band. The integrand is
     *  defined there (the visible-sky cap simply shrinks toward nothing) and the values keep
     *  climbing: ε_w is 0.684 at 90°, 0.777 at 120°, 0.904 at 150°. Stopping the table at 90°
     *  clamped every underside to the 90° row and under-read it by up to 1.31 K at ε 0.05
     *  (measured, β = 120°: +36.70 °C clamped against +38.01 °C true).
     *
     *  It does NOT fix, and slightly enlarges, the openness conflation at
     *  `CosTiltFromSkyViewFactor`: an OCCLUDED face-up plate also inverts to β > 90°, and the
     *  extra range makes that fiction bigger, not smaller (svf 0.2 at ε 0.5 moves a further
     *  +0.72 K). Both are true at once, and the resolution is the same one: give tilt its own
     *  channel. The extension is right for the GEOMETRY it describes; the conflation is an
     *  argument for the freed channel, not against the extension. */
    constexpr int32 TiltTableEntries = 37;
    constexpr float TiltTableStepDeg = 5.0f;

    /** Dew-point floor for the Berdahl & Martin quadratic, °C — ADR-0031 decision 1.
     *
     *  WHY −20 AND NOT LOWER. The quadratic is fitted on MONTHLY MEAN dew points spanning
     *  −13 °C to +24 °C over six southern-US cities (clear-sky note §2; the companion Clark &
     *  Allen set spans −20…+25 °C). Below the fitted floor it is extrapolation, and it does not
     *  merely lose accuracy: it TURNS OVER at its vertex — in T_dp directly the fit is
     *  `0.711 + 0.0056·T_dp + 0.000073·T_dp²`, whose vertex is at
     *  `−0.0056/(2·0.000073) = −38.4 °C` — so that below there DRIER AIR READS AS A WARMER SKY,
     *  the same pathology the broadband note flagged for this exact quadratic and the reason
     *  `MinRelativeHumidity_pct` exists on the other model. −20 keeps the chain on the monotone
     *  branch with margin, at the edge of the widest fitted range anyone in the source set
     *  reports.
     *
     *  It is a slip-guard, not a correction: a polar profile IS outside this model, and the
     *  floored answer says "the driest window sky this fit can defend", not "the polar sky".
     *  At −20 °C dew point `eps_s` is 0.628 and `eps_w` 0.194, a ~63 K in-band depression at
     *  20 °C air, so the floor is not a soft one. */
    constexpr float MinDewPoint_C = -20.0f;

    // ------------------------------------------------------------------------
    // Input sanitising — what a slip in authoring is allowed to do
    // ------------------------------------------------------------------------

    /** Relative humidity floor, %. A SLIP-GUARD, not a requirement of the model: the Brunt form
     *  is benign as `P_w → 0`, flooring at eps 0.618 (a 24 K depression at 20 °C air, 31 K at
     *  −10 °C) rather than running away (note §6 flags the forms that DO misbehave down there —
     *  Brutsaert → 0, and the Berdahl-Martin quadratic, which TURNS OVER below a dew point of
     *  −38 °C so that drier air reads as a WARMER sky). The floor exists so a profile left at
     *  RH 0 — which is not a climate, it is an unfilled field — cannot silently claim the driest
     *  sky this model can produce. At 20 °C air the floor moves eps by 0.027, about 2 K.
     *
     *  NOTE: `P_w < 2 hPa` (a polar or very cold-dry profile) is outside Li et al.'s validation
     *  set entirely — the −10 °C / 60 % row of the note's worked table is already at its edge. */
    constexpr float MinRelativeHumidity_pct = 1.0f;

    /** Neutral stand-ins for a non-finite input, so the resolve is TOTAL: a NaN reaching the sky
     *  must not propagate into every level's equilibrium (a NaN level is unrecoverable state —
     *  it survives every subsequent blend). These are the `FThermalEnvironment` /
     *  `UThermalClimateProfile` field defaults, i.e. "what an unauthored profile says". */
    constexpr float NeutralAirTemperature_C = 20.0f;
    constexpr float NeutralHumidity_pct     = 50.0f;

    // ========================================================================
    // The pure functions
    // ========================================================================

    /** Water-vapour partial pressure, hPa, from air temperature (°C) and relative humidity (%).
     *  RH is clamped to `[MinRelativeHumidity_pct, 100]`; a non-finite input falls back to the
     *  neutral above. Ref: note §5.
     *  @param AirTemperature_C  Air temperature, °C; non-finite reads NeutralAirTemperature_C.
     *  @param Humidity_pct      Relative humidity, %; non-finite reads NeutralHumidity_pct, then
     *                           clamped to [1, 100].
     *  @return P_w, hPa. */
    REALISTICSENSORS_API float VapourPressure_hPa(float AirTemperature_C, float Humidity_pct);

    /** Clear-sky broadband hemispherical emissivity from the vapour pressure, Li et al. Eq. 22c.
     *  Clamped to `(0, 1]`: the form exceeds 1 only above `P_w = 46.5 hPa` (35 °C air above
     *  83 % RH), which is an extrapolation past the fitted range, not a real sky. Ref: note §6.
     *  @param VapourPressure_hPa  P_w, hPa; negative or non-finite reads 0.
     *  @return eps_clear, at least 0.618 (BruntIntercept) and at most 1. */
    REALISTICSENSORS_API float ClearSkyEmissivity(float VapourPressure_hPa);

    /** The clear-sky emissivity a FIXED clear-sky temperature implies against the live air:
     *  invert `T_sky = eps^(1/4)·T_air` to `eps = (T_sky_K / T_air_K)^4`.
     *
     *  Deliberately NOT clamped at 1 (only above 0). `eps > 1` is exactly the Indoor case — a
     *  ceiling at the HVAC setpoint over air that dips half a degree below it — and clamping it
     *  would silently move Indoor's authored sky by that half degree, which is the one thing
     *  `Fixed` exists to prevent. With `eps_clear > 1` the cloud term of `ApplyCloudCover` pulls
     *  DOWN toward air instead of up, which is the same statement in both directions: an overcast
     *  sky tends to the air temperature from whichever side it started.
     *  @param ClearSkyTemperature_C  The authored clear-sky temperature, °C; non-finite reads
     *                                NeutralAirTemperature_C.
     *  @param AirTemperature_C       The live air, °C; non-finite reads NeutralAirTemperature_C.
     *  @return (T_sky_K / T_air_K)^4, floored at KINDA_SMALL_NUMBER, no ceiling; 1 when either
     *          temperature is at or below 0 K. */
    REALISTICSENSORS_API float FixedClearSkyEmissivity(float ClearSkyTemperature_C, float AirTemperature_C);

    /** The cloud fraction the sky resolve ACTUALLY uses (ADR-0030 decision 2b):
     *      `n_eff = max(clamp(CloudCover), n_precip)`,
     *      `n_precip = rate > 0 ? clamp(rate / FullOvercastIntensity_mm_per_h) : 0`,
     *  where `rate` is PrecipitationIntensity_mm_per_h (negative or non-finite reads 0).
     *
     *  `max`, not a sum or a blend: cloud cover and "it is raining" are two statements about the
     *  SAME deck, and a scene authored at cloud 1.0 that starts to rain must not change its sky.
     *
     *  @param CloudCover                       The authored cloud fraction; non-finite reads 0,
     *                                          then clamped to [0, 1].
     *  @param PrecipitationIntensity_mm_per_h  The rate the sky sees, mm/h; negative or
     *                                          non-finite reads 0.
     *  @return n_eff in [0, 1]: the larger of the clamped CloudCover and
     *          clamp(rate / FullOvercastIntensity_mm_per_h, 0, 1). */
    REALISTICSENSORS_API float EffectiveCloudFraction(float CloudCover,
                                                      float PrecipitationIntensity_mm_per_h);

    /** Martin & Berdahl's additive cloud term: `eps = eps_clear + (1 − eps_clear)·n·0.7836`.
     *  Cloud FILLS the atmospheric window the vapour left open; it does not scale the vapour
     *  emission, which is why this is additive and why EnergyPlus's multiplicative polynomial is
     *  not used (it drives eps above 1 for any humid clear sky — note §3.2). Bounded, monotone in
     *  `n`, exactly clear at `n = 0`.
     *
     *  The `eps <= 1` clamp is applied HERE for a clear sky that already sits below 1 (the
     *  `Humidity` path); an `eps_clear` above 1 that came from `FixedClearSkyEmissivity` is
     *  carried through, for the reason given there. `n` is clamped to [0,1]. Ref: note §3.1.
     *  @param ClearEmissivity  eps_clear; non-finite reads 1.
     *  @param CloudCover       n; non-finite reads 0, then clamped to [0, 1].
     *  @return The all-sky emissivity, clamped to [KINDA_SMALL_NUMBER, max(1, eps_clear)]. */
    REALISTICSENSORS_API float ApplyCloudCover(float ClearEmissivity, float CloudCover);

    /** `T_sky = eps^(1/4) · T_air`, both in kelvin, returned in °C. This is the DEFINITION of an
     *  effective sky temperature (`L↓ = eps·sigma·T_air^4 = sigma·T_sky^4`), verified identically
     *  in EnergyPlus, TRNSYS and Li et al. — note §1.
     *  @param Emissivity        eps; non-finite reads 1, floored at KINDA_SMALL_NUMBER, no ceiling.
     *  @param AirTemperature_C  Air, °C; non-finite reads NeutralAirTemperature_C.
     *  @return T_sky, °C; AirTemperature_C as given when the air is at or below 0 K. */
    REALISTICSENSORS_API float SkyTemperatureFromEmissivity(float Emissivity, float AirTemperature_C);

    // ------------------------------------------------------------------------
    // The in-band chain (ADR-0031 decision 1), one pure function per link
    // ------------------------------------------------------------------------

    /** Dew point, °C, from the vapour pressure — the Magnus form above solved for T:
     *  `T_dp = 243.04·ln(P_w/6.1094) / (17.625 − ln(P_w/6.1094))`. Exact inverse of
     *  `VapourPressure_hPa` by construction (same three constants), so the chain
     *  RH → P_w → T_dp loses nothing. Clamped at `MinDewPoint_C` — see there for why.
     *  A non-positive or non-finite P_w returns the floor. Ref: in-band note §6.
     *  @param VapourPressure_hPa  P_w, hPa; at or below KINDA_SMALL_NUMBER, or non-finite, gives
     *                             the floor.
     *  @return T_dp, °C, at least MinDewPoint_C (−20); no ceiling. */
    REALISTICSENSORS_API float DewPointFromVapourPressure_C(float VapourPressure_hPa);

    /** Berdahl & Martin 1984 Eq. 2: the LBL-scale TOTAL clear-sky emissivity from the dew point.
     *  Clamped only below (`> 0`); deliberately NOT clamped at 1, because `eps_s >= 1` is the
     *  GREY-SKY signal `SkyInbandClearEmissivity` keys off. Ref: in-band note §2.2.
     *  @param DewPoint_C  T_dp, °C; non-finite reads MinDewPoint_C. Not floored here (the floor
     *                     is DewPointFromVapourPressure_C's).
     *  @return eps_s on the LBL scale, floored at KINDA_SMALL_NUMBER, no ceiling. */
    REALISTICSENSORS_API float ClearSkyTotalEmissivityLBL(float DewPoint_C);

    /** Martin & Berdahl 1984 Eq. 11: hemispherical 8-14 µm window emissivity from the total.
     *  Clamped to `(0, 1]` — the quadratic goes NEGATIVE below `eps_s = 0.468`, which the
     *  `Humidity` chain cannot reach (its floor is `eps_s = 0.628` at the dew-point clamp) but a
     *  `Fixed` sky authored far below its air CAN, and a negative radiance is not a sky.
     *  Ref: in-band note §2.2.
     *  @param TotalEmissivity  eps_s, LBL scale; non-finite reads 1.
     *  @return eps_w, clamped to [KINDA_SMALL_NUMBER, 1]. */
    REALISTICSENSORS_API float WindowEmissivityFromTotal(float TotalEmissivity);

    /** Band-integrated Planck radiance over 8-14 µm, W·m⁻²·sr⁻¹, at a temperature in KELVIN.
     *  8-node Gauss-Legendre over the wavelength interval — measured against a 0.01 µm trapezoid
     *  reference it is exact to better than 1e-5 % over −60…+80 °C (the note's own table was
     *  computed the same way; the automation test asserts the bound rather than asserting it here).
     *  Monotone increasing in T, which is what makes the bisection inverse below well posed.
     *  Non-finite or non-positive T returns 0.
     *  @param TemperatureK  Temperature, K.
     *  @return The 8-14 µm band radiance, W·m⁻²·sr⁻¹; 0 for a non-finite or non-positive T. */
    REALISTICSENSORS_API float BandRadiance(float TemperatureK);

    /** `BandRadiance⁻¹` by bisection over [150 K, 700 K], to 1e-4 K. Bisection and not Newton
     *  because monotonicity is the ONLY property this needs and bisection cannot diverge on the
     *  flat cold tail; 1e-4 K is two orders inside the 0.01 K the round-trip test demands and
     *  four inside the model's own ±5 K. A radiance outside the bracket returns the bracket end.
     *  @param Radiance  Band radiance, W·m⁻²·sr⁻¹; non-finite reads 0.
     *  @return The temperature, K, in [150, 700]: 150 at or below BandRadiance(150 K), 700 at or
     *          above BandRadiance(700 K). */
    REALISTICSENSORS_API float BandTemperatureK(float Radiance);

    /** Li et al. Eq. 22c INVERTED: the vapour pressure a broadband clear-sky emissivity implies,
     *  `P_w = ((eps − 0.618)/0.056)²` hPa. Exact inverse of `ClearSkyEmissivity` on its monotone
     *  range. Returns 0 below `eps = 0.618`, which is the form's floor — a sky colder than that
     *  is not one Li's form can produce, and the caller lands on the dew-point clamp.
     *
     *  This exists for ONE purpose: to ask of an AUTHORED sky "what atmosphere would produce
     *  you?", so a `Fixed` profile can be walked down the same LBL chain a `Humidity` one is.
     *  See `FixedClearSkyInbandTemperature_C`.
     *  @param Emissivity  The broadband clear-sky emissivity (Li scale); non-finite reads 0.618.
     *  @return P_w, hPa; 0 at or below 0.618. Not capped: an emissivity above 1 gives more than
     *          46.5 hPa. */
    REALISTICSENSORS_API float VapourPressureFromClearSkyEmissivity(float Emissivity);

    /** THE `Fixed` PATH'S IN-BAND CLEAR SKY, °C — pinned at authoring time (ADR-0031 decision 1,
     *  as amended 2026-09-22).
     *
     *  WHY THIS IS NOT `WindowEmissivityFromTotal((T_fix/T_air)⁴)`. Two defects, both measured:
     *
     *  1. SCALE — and NOT the one it looks like. Martin & Berdahl define their TOTAL emissivity as
     *     the Planck- and cosine-weighted average of `R_sky/B_a`, i.e. `L↓/(sigma·T_air⁴)`
     *     (in-band note §1, LBL-14913 Eq. 7) — the SAME definition this codebase uses, so
     *     `eps = (T_sky/T_air)⁴` needs no conversion to be "on their scale". The 0.035-0.045
     *     offset the note warns about lives in the DEW-POINT FITS, not in this leg: at the same
     *     dew point Li's recalibration reads that much higher than LBL's. The real defect is
     *     therefore a CROSS-MODEL INCONSISTENCY: a `Humidity` sky reaches Eq. 11 through LBL's
     *     dew-point fit, while a `Fixed` sky at the SAME broadband temperature reached it
     *     directly, so the two disagreed by 7.7-9.2 K in-band for the same sky (measured at four
     *     air/RH points). Since nothing external settles which pyrgeometer scale is "true",
     *     CONSISTENCY is the criterion that can be tested: an authored sky is routed through Li's
     *     own form back to the dew point it implies, and then down the LBL chain. Fixed and
     *     Humidity then agree to 0.0000 K by construction.
     *
     *  2. AIR-DEPENDENCE. "Fixed" means KNOWN: at `n = 0` the broadband resolve returns the
     *     authored temperature exactly, whatever the air is doing. The in-band twin must behave
     *     the same way, and it did not — it moved −0.6 K per +1 K of air, the OPPOSITE sign to
     *     any real sky. So the whole chain is evaluated ONCE against the profile's REFERENCE air
     *     (`FSkyResolveInputs::FixedClearSkyReferenceAir_C` — the profile's own mean, or its air
     *     pin), producing a pinned in-band clear TEMPERATURE. Clouds then act on top from the
     *     LIVE air, exactly as they do broadband.
     *
     *  The pair (authored clear sky, reference air) IS the authoring: it names an atmosphere.
     *  Changing the reference air legitimately changes the twin, because it names a different one.
     *
     *  GREY: `eps >= 1` — an INDOOR ceiling over air at or below it — returns the authored value
     *  verbatim. A ceiling is grey, not a window, and it is the one number `Fixed` exists to hold.
     *
     *  Chain: `eps = (T_fix/T_ref)⁴` → `P_w` (Li inverse) → `T_dp` (Magnus inverse, clamped) →
     *  `eps_s` (Berdahl & Martin Eq. 2) → `eps_w` (Eq. 11) → `B⁻¹(eps_w·B(T_ref))`.
     *
     *  AT OR BELOW 0 K. An authored sky that cold also takes the GREY branch
     *  (FixedClearSkyEmissivity falls back to 1, "the sky is the air") and comes back as given,
     *  below absolute zero; SkyInbandClearEmissivity reads such a pinned value as 1 against the
     *  live air, the same fallback, so both skies are the live air. The editor's ClampMin of
     *  −90 °C on FThermalEnvironment::ClearSkyTemperature_C guards only what the Details panel
     *  writes, not code, Blueprint or RPC writes.
     *
     *  @param ClearSkyTemperature_C      The authored clear-sky temperature, °C; non-finite reads
     *                                    NeutralAirTemperature_C.
     *  @param ReferenceAirTemperature_C  The air it was authored against, °C; non-finite reads
     *                                    NeutralAirTemperature_C.
     *  @return The pinned in-band clear-sky temperature, °C. The (sanitised) authored value
     *          when FixedClearSkyEmissivity reads >= 1 (grey, which includes an authored sky at
     *          or below 0 K); otherwise in [−123.15, 426.85] (BandTemperatureK's bracket). */
    REALISTICSENSORS_API float FixedClearSkyInbandTemperature_C(float ClearSkyTemperature_C,
                                                                float ReferenceAirTemperature_C);

    /** The CLEAR-sky in-band (window) emissivity AGAINST THE LIVE AIR — the form the cloud term
     *  needs, whichever model produced the clear sky.
     *
     *  `Humidity` hands in its LBL `eps_s` from the live dew point and this applies Eq. 11.
     *  `Fixed` hands in a PINNED in-band clear TEMPERATURE (from
     *  `FixedClearSkyInbandTemperature_C`) and this expresses it as the emissivity that
     *  reproduces it against the live air, `B(T_pinned)/B(T_air)` — so at `n = 0` the pinned
     *  temperature comes back exactly, air-independent. The GREY case is the same expression with
     *  the authored value as the pinned temperature, which is why it needs no separate branch.
     *
     *  `bPinnedTemperature` selects which of the two `Handle` is.
     *  @param Handle              Unpinned: eps_s (LBL scale; non-finite reads 1). Pinned: the
     *                             pinned in-band temperature, °C (non-finite reads
     *                             NeutralAirTemperature_C).
     *  @param bPinnedTemperature  Whether Handle is a pinned temperature.
     *  @param AirTemperature_C    The live air, °C; non-finite reads NeutralAirTemperature_C.
     *                             Read only when pinned.
     *  @return Unpinned: WindowEmissivityFromTotal(eps_s) when eps_s < 1, else 1. Pinned:
     *          B(T_pinned) / B(T_air), not clamped (above 1 for a pinned sky warmer than air);
     *          1 when T_pinned is at or below 0 K (FixedClearSkyEmissivity's "the sky is the
     *          air") or B(T_air) <= KINDA_SMALL_NUMBER (air below about 70 K). */
    REALISTICSENSORS_API float SkyInbandClearEmissivity(float Handle,
                                                        bool bPinnedTemperature,
                                                        float AirTemperature_C);

    /** The in-band cloud term — the same shape as `ApplyCloudCover`, in the window's own units:
     *  `eps_w,all = eps_w + (1 − eps_w)·n·B(T_air − 13 K)/B(T_air)`.
     *
     *  Cloud FILLS the window the vapour left open (that is why it is additive in `(1 − eps_w)`,
     *  exactly as broadband), but what fills it radiates at the CLOUD BASE, ~13 K below screen
     *  air — so unlike the broadband term this one cannot reach `eps = 1` and the in-band sky
     *  under a solid deck lands BETWEEN `T_air − 13` and `T_air`, never at air. That is the
     *  physically right answer and the broadband term's `0.7836` is the same statement made with
     *  a transmission weight instead of a Planck ratio. Ref: in-band note §3.
     *
     *  `eps_w > 1` (the indoor ceiling) is carried through for the same reason `ApplyCloudCover`
     *  carries it: the term then moves the value DOWN toward air, which is the same sentence in
     *  both directions. `n` is clamped to [0,1].
     *  @param ClearWindowEmissivity  The clear-sky eps_w; non-finite reads 1.
     *  @param CloudCover             n; non-finite reads 0, then clamped to [0, 1].
     *  @param AirTemperature_C       The live air, °C; non-finite reads NeutralAirTemperature_C.
     *  @return eps_w,all, clamped to [KINDA_SMALL_NUMBER, max(1, eps_w)]. At n = 0, or when
     *          B(T_air) <= KINDA_SMALL_NUMBER, the clear value is returned as given, unclamped. */
    REALISTICSENSORS_API float ApplyCloudCoverInband(float ClearWindowEmissivity,
                                                     float CloudCover,
                                                     float AirTemperature_C);

    /** `T_sky,inband = B⁻¹(eps_w,all · B(T_air))`, °C — the in-band analogue of
     *  `SkyTemperatureFromEmissivity`, and the DEFINITION of an in-band effective sky temperature
     *  in Martin & Berdahl's own convention (an in-band emissivity is the band radiance divided
     *  by the band blackbody radiance at screen-level air temperature — in-band note §1).
     *  @param WindowEmissivity  eps_w,all; non-finite reads 1, floored at KINDA_SMALL_NUMBER, no
     *                           ceiling.
     *  @param AirTemperature_C  Air, °C; non-finite reads NeutralAirTemperature_C.
     *  @return T_sky,inband, °C, in [−123.15, 426.85] (BandTemperatureK's bracket);
     *          AirTemperature_C as given when the air is at or below 0 K. */
    REALISTICSENSORS_API float SkyTemperatureInbandFromEmissivity(float WindowEmissivity,
                                                                  float AirTemperature_C);

    // ------------------------------------------------------------------------
    // The TILT chain (ADR-0032 decision 1), one pure function per link
    // ------------------------------------------------------------------------

    /** Martin & Berdahl's angular in-band sky emissivity at zenith angle θ, from the TOTAL
     *  (LBL-scale) emissivity — the equation quoted at `AngularCoeffA` above.
     *
     *  `CosZenith` is floored at a small positive value: the air mass `1/cos θ` diverges AT the
     *  horizon and the equation is already unvalidated past 80°, so the floor is a slip-guard on
     *  a quadrature node landing exactly on θ = 90°, not a model statement. `eps_s >= 1` (a grey
     *  sky — a saturated atmosphere, or an indoor ceiling) returns 1 at every angle, which is the
     *  correct statement that a grey emitter has no angular structure.
     *  @param TotalEmissivity  eps_s, LBL scale; non-finite reads 1.
     *  @param CosZenith        cos θ; non-finite reads 1, floored at 1e-4 (so below the horizon
     *                          reads as the horizon).
     *  @return eps_s(θ), clamped to [0, 1]; 1 when eps_s >= 1. */
    REALISTICSENSORS_API float SkyAngularEmissivity(float TotalEmissivity, float CosZenith);

    /** The SHAPE of the tilt dependence: the cosine-weighted mean of `SkyAngularEmissivity` over
     *  exactly the part of the sky dome a plane tilted `TiltBeta_rad` from horizontal can see,
     *  normalised by that part's own projected solid angle.
     *
     *      `shape(β) = ∫_{ω·ẑ>0, ω·n>0} eps_s(θ(ω))·(ω·n) dω  /  ∫_{same} (ω·n) dω`
     *
     *  This is the note §4 table's own definition, and at β = 0 it is Martin & Berdahl's
     *  hemispherical average — the quantity Eq. 11 (`WindowEmissivityFromTotal`) states in closed
     *  form. The two agree to ~0.002, which is the `2E₃(b) ≈ e^(−1.7b)` approximation Eq. 11
     *  carries and this integral does not; `BuildSkyTiltTable` therefore uses this function for
     *  SHAPE ONLY (as a ratio against its own β = 0 value) and takes the LEVEL from the resolve,
     *  so β = 0 reproduces ADR-0031 EXACTLY rather than to three decimals. A 0.002 drift at β = 0
     *  would move every face-up pixel in the suite by ~0.3 K, which S12's plates would report as
     *  a regression — see the identity test.
     *
     *  IMPLEMENTATION: the azimuth integral has a closed form, so this is a 1-D quadrature over
     *  θ, not a 2-D one. With `a = sinθ·sinβ`, `b = cosθ·cosβ`, the inner integral of `(ω·n)`
     *  over the visible azimuths is `2πb` when `b ≥ |a|` (the whole ring is visible), `0` when
     *  `b ≤ −|a|` (none of it is), and `2b·φ₀ + 2a·sin φ₀` with `φ₀ = acos(−b/a)` otherwise.
     *  Checked against a 2-D quadrature: identical to 6 decimals, and the denominator reproduces
     *  `(1 + cos β)/2` to 6 decimals, which is the analytic view factor.
     *
     *  Ref: in-band note §4 (the four-row table this reproduces) and §6 (the per-pixel sketch).
     *
     *  @param TotalEmissivity  eps_s, LBL scale; non-finite reads 1.
     *  @param TiltBeta_rad     β, radians; non-finite reads 0, then clamped to [0, π].
     *  @return The cosine-weighted mean emissivity of the visible sky part (256 θ nodes); 1 when
     *          eps_s >= 1; SkyAngularEmissivity at the horizon when no sky is visible. */
    REALISTICSENSORS_API float TiltSkyPartShape(float TotalEmissivity, float TiltBeta_rad);

    /** The isotropic sky-view factor of a plane tilted β from horizontal, `F_sky = (1 + cos β)/2`
     *  — the analytic value `TiltSkyPartShape`'s denominator reproduces numerically. This is the
     *  quantity `M_ThermalPass` writes into the G-buffer's B channel as `sat((1 + N·up)/2)`.
     *  @param CosTiltBeta  cos β; non-finite reads 1, then clamped to [−1, 1].
     *  @return F_sky in [0, 1]. */
    REALISTICSENSORS_API float SkyViewFactorFromTilt(float CosTiltBeta);

    /** THE INVERSION `F_sky → cos β`, ADR-0032 decision 1: `cos β = clamp(2·F_sky − 1, −1, 1)`.
     *
     *  EXACT ONLY WHERE THE EFFECTIVE OPENNESS IS 1. The B channel does not carry tilt alone — it
     *  carries `min(sat((1 + N·up)/2)·AO, SkyOpenness)`, where `SkyOpenness` is the per-actor
     *  `min(profile openness, component SkyViewFactorOverride)` the sensor pushes, and AO is
     *  bypassed (returns 1). Where that `min` binds, `F` is pulled DOWN and the recovered β is
     *  biased toward "leaning".
     *
     *  IT IS A CONFLATION, NOT JUST A BIAS, and round 2 corrected the size. An OCCLUDED face-up
     *  plate and a genuinely LEANING one produce the same `F`, and they are physically different:
     *  the leaning one's `(1 − F)` half really is the ground, while the occluded one's is the
     *  OCCLUDER — a carport roof at roughly air temperature. This model gives both the ground, so
     *  the error is the sum of a too-warm sky part AND a wrong `(1 − F)` partner. Round 1's note
     *  here quoted only the first half (0.35 / 3.5 K) and understated it.
     *
     *  FULL MOVE against ADR-0031, recomputed for the research note's 26.35 °C / 50 % case with a
     *  ground at air + 20 and a 30 °C plate — a FACE-UP plate (true β = 0) carrying an `svf=`:
     *
     *      svf 0.7 (recovers β = 66.4°):  eps 0.95 +0.53 K · eps 0.50 +5.81 K · eps 0.05 +12.21 K
     *      svf 0.2 (recovers β = 126.9°): eps 0.95 +1.02 K · eps 0.50 +10.15 K · eps 0.05 +19.29 K
     *      svf 0.0 (F = 0, no sky at all): eps 0.95 +1.05 K · eps 0.50 +10.26 K · eps 0.05 +19.05 K
     *
     *  The `svf 0.0` row is the clearest statement of the defect: the sky term has zero weight, so
     *  the entire move is the `(1 − F)` partner changing from air to the SUNLIT TERRAIN. An indoor
     *  plate on a landscape map now reflects the ground outside.
     *
     *  WHERE THAT BITES, MEASURED: every outdoor climate preset authors `SkyOpenness = 1.0`
     *  (`ThermalClimatePresets.h`) and no M1 or staircase content outside S06 authors an `svf=`,
     *  so on every outdoor stage and on M1 the openness is 1, the `min` never binds, and this
     *  inversion is EXACT. S06 is the exception: its `stage.json` authors `svf=1.0` and `svf=0.2`
     *  (`Plate_Sheltered`), and `examples/rung_diurnal.py` authors 0.7 / 0.95 / 0.0 besides. The
     *  Indoor preset (`SkyOpenness = 0`) is the degenerate one.
     *
     *  DEBT(physics): tilt and authored occlusion are two quantities sharing one channel and this
     *  cannot separate them — the CPU has no per-pixel actor id to look the openness up with (the
     *  gated id pass carries a material-TYPE id, not an actor). The proper version gives tilt its
     *  own channel: a freed G-buffer channel or a second capture pass. (A mirroring pixel has the
     *  openness taken in the shader: ADR-0060.) Until then an `svf=`-tagged surface renders a
     *  reflected sky that is too warm by the bias above — in the same direction as, and smaller
     *  than, the ADR-0031 error this replaces. Ref: ADR-0032 decision 3 (WITHDRAWN) and its
     *  "the real rule".
     *
     *  @param SkyViewFactor  F_sky; non-finite reads 1, then clamped to [0, 1].
     *  @return cos β in [−1, 1]. */
    REALISTICSENSORS_API float CosTiltFromSkyViewFactor(float SkyViewFactor);

    /** The 37-entry `eps_w(β)` table (β = 0…180° in 5° steps) one capture reflects against —
     *  ADR-0032 decision 1.
     *
     *  Entry `j` is the ALL-SKY (post-cloud) in-band window emissivity of the sky part a plane at
     *  `β = j·5°` sees. Entry 0 IS the frame's hemispherical `eps_w` from ADR-0031, bit-exact by
     *  construction (see `BuildSkyTiltTable`), so a face-up pixel is unmoved by this ADR. */
    struct FSkyTiltTable
    {
        float WindowEmissivity[TiltTableEntries] = {};
        /** Whether the INPUTS this was built from described a resolved sky — see `IsValid`. */
        bool bBuiltFromResolvedSky = false;

        /** `eps_w` at a tilt given by its cosine, linearly interpolated between the 5° entries.
         *  `CosTiltBeta` outside [−1, 1] is clamped. β > 90° IS reachable and IS tabulated since
         *  round 2 — `F_sky < 0.5` inverts there, which is an underside (or, where the openness
         *  is below 1, an occluded face-up surface: see `CosTiltFromSkyViewFactor`). At exactly
         *  β = 180° the visible sky is empty and `F_sky` is 0, so the row the lookup lands on is
         *  multiplied by zero and cannot affect the result.
         *  @param CosTiltBeta  cos β; non-finite reads 1 (β = 0), then clamped to [−1, 1].
         *  @return eps_w at β = acos(CosTiltBeta), interpolated between the two neighbouring
         *          entries. */
        REALISTICSENSORS_API float EvaluateAtCosTilt(float CosTiltBeta) const;

        /** Whether this table describes a real resolved sky.
         *
         *  THIS IS A CHECK ON THE INPUTS, and round 1's version (`WindowEmissivity[0] > 0`) was
         *  not — it could never be false, because `BuildSkyTiltTable` floors its clear-sky
         *  emissivity at `KINDA_SMALL_NUMBER` before writing entry 0. So the "no resolve behind
         *  this environment → fall back to ADR-0031" branch at `ComputeTemperatureField` was
         *  UNREACHABLE, and a hand-built all-zero environment would have reflected a sky at the
         *  band inverse's 150 K bracket floor (−123 °C) instead of falling back. Set by
         *  `BuildSkyTiltTable` from its inputs before any flooring: finite air, a finite clear-sky
         *  `eps_w` in `(KINDA_SMALL_NUMBER, 2]` (above 1 is the indoor ceiling) and a finite `eps_s`
         *  above `KINDA_SMALL_NUMBER`.
         *  @return bBuiltFromResolvedSky: true when BuildSkyTiltTable was given finite air, a
         *          finite ClearWindowEmissivity in (KINDA_SMALL_NUMBER, 2] and a finite
         *          TotalEmissivityLBL above KINDA_SMALL_NUMBER; false for a default-built table. */
        bool IsValid() const { return bBuiltFromResolvedSky; }
    };

    /** Build the capture's tilt table — ADR-0032 decision 1.
     *
     *  `TotalEmissivityLBL` supplies the angular SHAPE (it is the only input the Martin & Berdahl
     *  angular equation takes); `ClearWindowEmissivity` supplies the LEVEL — it is the resolve's
     *  own clear-sky `eps_w`, whichever model produced it, so the two models stay consistent and
     *  the `Fixed` path's pinned twin is honoured. The cloud term is then applied PER ENTRY with
     *  the same `ApplyCloudCoverInband` the hemispherical value uses.
     *
     *  Consequently `table[0] == ApplyCloudCoverInband(ClearWindowEmissivity, n, air)` — the
     *  frame's `SkyInbandEmissivity` — exactly, for every model including the grey indoor case.
     *  That identity is what makes β = 0 a no-op against ADR-0031, and a test pins it.
     *
     *  CLOUD IS NOT TILTED. The shape ratio multiplies the CLEAR part only: cloud fills the
     *  window with radiance from a deck at `T_air − 13 K`, and a deck has no strong zenith
     *  structure in the window the way water vapour does (the vapour path length is what `1/cos θ`
     *  is about). Tilting the all-sky value instead would give the cloud fill the vapour's
     *  angular law, which is the wrong physics for the one term that is nearly grey.
     *  DEBT(physics): a real deck IS warmer near the horizon too (a longer slant through a
     *  finite-thickness cloud), so this under-tilts an overcast sky slightly. Unmeasured; the
     *  in-band overcast sky spans only `T_air − 13 … T_air`, so the whole term it could get
     *  wrong is 13 K of sky against the ±5 K the chain already carries.
     *
     *  @param TotalEmissivityLBL     eps_s, the shape's input; non-finite reads 1 (grey: every
     *                                entry is the level).
     *  @param ClearWindowEmissivity  The clear-sky eps_w, the level; non-finite reads 1, floored
     *                                at KINDA_SMALL_NUMBER.
     *  @param CloudCover             n, applied per entry through ApplyCloudCoverInband.
     *  @param AirTemperature_C       The live air, °C, for the cloud term.
     *  @return The table: entry j = ApplyCloudCoverInband(min(eps_w · shape(β_j) / shape(0),
     *          max(1, eps_w)), n, air) at β_j = 5j°; bBuiltFromResolvedSky as IsValid states. */
    REALISTICSENSORS_API FSkyTiltTable BuildSkyTiltTable(float TotalEmissivityLBL,
                                                          float ClearWindowEmissivity,
                                                          float CloudCover,
                                                          float AirTemperature_C);

    /** The directions the sky is tabulated over for a mirroring surface (RS ADR-0060): elevation 0 to 90 deg above the
     *  horizon in half-degree steps. The step is set by the fall just above the horizon, steeper the drier the
     *  air: for a perfect mirror, before the horizon blend, at most 0.3 C off at a dew point of -12 deg C or above, and
     *  up to 3.6 C off, 0.2 deg above the horizon, at the driest sky the model takes (dew point -20 deg C). */
    constexpr int32 SkyDirectionEntries = 181;
    constexpr float SkyDirectionStepDeg = 0.5f;

    /** The sky's in-band window emissivity by direction: entry j is that of the direction j * SkyDirectionStepDeg above
     *  the horizon, cloud included (RS ADR-0060). */
    struct FSkyDirectionTable
    {
        float WindowEmissivity[SkyDirectionEntries] = {};
    };

    /** Build the sky by direction, what a mirror sees: BuildSkyTiltTable's own level, angular law, ceiling and cloud, for
     *  one direction in place of the half sky a tilted surface faces. Its mean over the hemisphere, weighted by the cosine
     *  from the zenith, is that table's entry 0 where the ceiling does not cut.
     *  Ref: Martin & Berdahl 1984 (SkyAngularEmissivity). NOTE: the law is warm near the horizon by its authors' own word.
     *  Test: RealisticSensors.Thermal.Shine.SkyByDirection.
     *  @param TotalEmissivityLBL     eps_s, the angular law's input, as BuildSkyTiltTable takes it.
     *  @param ClearWindowEmissivity  The clear-sky eps_w, the level.
     *  @param CloudCover             n, applied per entry through ApplyCloudCoverInband.
     *  @param AirTemperature_C       The live air, deg C, for the cloud term.
     *  @return The table. */
    REALISTICSENSORS_API FSkyDirectionTable BuildSkyDirectionTable(float TotalEmissivityLBL, float ClearWindowEmissivity,
                                                                   float CloudCover, float AirTemperature_C);

    /** The LBL-scale TOTAL emissivity behind a `Fixed` profile's pinned in-band sky — the `eps_s`
     *  the angular equation needs, produced by the same chain `FixedClearSkyInbandTemperature_C`
     *  walks (authored sky → Li inverse → dew point → Eq. 2). Returns 1 (GREY) for the indoor
     *  ceiling case, where that function returns the authored value verbatim and there is no
     *  atmosphere to have an angular law. Exists so `ResolveSky` can report one `eps_s` whichever
     *  model ran.
     *  @param ClearSkyTemperature_C      The authored clear-sky temperature, °C; non-finite reads
     *                                    NeutralAirTemperature_C.
     *  @param ReferenceAirTemperature_C  The air it was authored against, °C; non-finite reads
     *                                    NeutralAirTemperature_C.
     *  @return eps_s on the LBL scale; 1 when FixedClearSkyEmissivity reads >= 1 (grey). */
    REALISTICSENSORS_API float FixedClearSkyTotalEmissivityLBL(float ClearSkyTemperature_C,
                                                                float ReferenceAirTemperature_C);

    /** Everything the resolve consumed and produced, so the caller can put it on the wire without
     *  re-deriving any of it (ADR-0030 decision 6). */
    struct FSkyResolveResult
    {
        /** The effective sky temperature, °C — the ONE number the energy balance and the render
         *  both read. */
        float SkyTemperature_C = 0.0f;
        /** All-sky broadband emissivity, after the cloud term. */
        float Emissivity = 0.0f;
        /** ADR-0031: the 8-14 µm hemispherical sky temperature, °C — what a long-wave CAMERA
         *  sees reflected, and NOT an energy-balance quantity. Clear-sky it runs 24-37 K below
         *  `SkyTemperature_C`; under a solid deck the two close to within a few K. */
        float SkyTemperatureInband_C = 0.0f;
        /** All-sky 8-14 µm window emissivity (`eps_w,all`) behind it, after the in-band cloud
         *  term. Reported so a reader can reproduce `SkyTemperatureInband_C` from `air` rather
         *  than trust it, exactly as `Emissivity` does for the broadband sky. Typically
         *  0.33-0.53 clear — far below `Emissivity`, which is the whole point. */
        float InbandEmissivity = 0.0f;
        /** ADR-0032: the CLEAR-sky in-band window emissivity, BEFORE the cloud term — the LEVEL
         *  `BuildSkyTiltTable` scales its angular shape by, so that the table's β = 0 entry comes
         *  back as `InbandEmissivity` exactly after the same cloud term is re-applied per entry.
         *  Under `Fixed` this is the pinned twin expressed against the live air, which is why the
         *  tilt table inherits the pinning for free. */
        float InbandClearEmissivity = 0.0f;
        /** ADR-0032: the LBL-scale TOTAL (pyrgeometer) emissivity that fed Eq. 11 — the ONE input
         *  Martin & Berdahl's ANGULAR equation takes, so it is what a tilt table is built from.
         *  1.0 means GREY (a saturated atmosphere, or an indoor ceiling): no angular structure.
         *
         *  This is on the LBL scale and `Emissivity` is on Li's; they are not interchangeable and
         *  the 7-9 K that swapping them costs is the caveat at `BerdahlTotalEps0`. */
        float InbandTotalEmissivityLBL = 1.0f;
        /** Clear-sky emissivity, before the cloud term — under `Fixed` this is what the authored
         *  temperature implied against the live air, which is the number that says whether a
         *  fixed sky is physically plausible for its air. */
        float ClearEmissivity = 0.0f;
        /** Water-vapour partial pressure, hPa. 0 under `Fixed`: nothing sampled the humidity, and
         *  reporting the humidity's P_w beside a sky that ignored it would invite the reader to
         *  connect them. */
        float VapourPressure_hPa = 0.0f;
        /** The cloud fraction the cloud term actually used, AFTER decision 2b's
         *  precipitation-implies-overcast rule. It differs from the environment's authored
         *  `CloudCover` exactly when it is precipitating, which is the one case a reader would
         *  otherwise have to infer. */
        float CloudFractionEffective = 0.0f;
    };

    /** What the resolver hands in: the FINAL composed environment's drivers. */
    struct FSkyResolveInputs
    {
        float AirTemperature_C = NeutralAirTemperature_C;
        float Humidity_pct     = NeutralHumidity_pct;
        /** AUTHORED cloud fraction [0..1]. The resolve may raise it — see
         *  `EffectiveCloudFraction` and the two precipitation fields below. */
        float CloudCover       = 0.0f;
        /** The rate the SKY sees, mm/h — the composition chain's value for the deck, NOT the
         *  rate falling on the receiver (ADR-0030 decision 2b). Zero means no deck from
         *  precipitation; `CloudCover` can still supply one. */
        float PrecipitationIntensity_mm_per_h = 0.0f;
        EClearSkyModel Model   = EClearSkyModel::Humidity;
        /** Only read under `Fixed`. */
        float FixedClearSkyTemperature_C = 0.0f;
        /** The air temperature the FIXED clear sky was AUTHORED against — the profile's own mean
         *  (or its air pin), not the live air. Only read under `Fixed`, and only by the in-band
         *  chain: the broadband resolve returns the authored temperature regardless of air, and
         *  this is what lets the in-band twin do the same (ADR-0031 decision 1, amended
         *  2026-09-22 — see `FixedClearSkyInbandTemperature_C`).
         *
         *  Defaulting to the neutral air rather than 0 °C matters: a caller that forgets to fill
         *  it gets the twin of an authored sky over 20 °C air, not over freezing. */
        float FixedClearSkyReferenceAir_C = NeutralAirTemperature_C;
    };

    /** THE resolve. `GetEnvironmentAtHour`'s end-of-composition site is the one that decides a
     *  world's sky; `UThermalSensor::ResolveThermalEnvironmentAt` calls it too, for the
     *  no-subsystem fallback, so that path hands out a resolved environment rather than the
     *  struct's unresolved defaults. Both go through here; nothing else resolves a sky.
     *  @param In  The composed drivers. A non-finite air reads NeutralAirTemperature_C; a Model
     *             other than Fixed is treated as Humidity.
     *  @return Every field of FSkyResolveResult, filled. */
    REALISTICSENSORS_API FSkyResolveResult ResolveSky(const FSkyResolveInputs& In);

    /** The CLEAR-sky temperature alone (`n_eff = 0`, precipitation included — a clear sky is a
     *  clear sky) under either model — what a region contributes
     *  when two regions with DIFFERENT models are blended at a soft volume edge. Blending the
     *  clear-sky temperatures and letting the single end-of-composition cloud term act on the
     *  blend keeps one resolve site and reproduces each endpoint exactly at weight 0 and 1.
     *  ADR-0030 decision 2.
     *  @param In  The drivers; its CloudCover and PrecipitationIntensity_mm_per_h are ignored
     *             (taken as 0).
     *  @return ResolveSky's broadband SkyTemperature_C at n_eff = 0, °C. */
    REALISTICSENSORS_API float ClearSkyTemperature_C(const FSkyResolveInputs& In);
}
