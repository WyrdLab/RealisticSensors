# 0031 — What the camera sees reflected is the 8–14 µm sky, not the broadband one

> **Status (2026-09-21): Accepted on the session's recommendation, under the owner's direction of
> the same day ("now is the time" to make RS's defaults correct rather than opt-in). The owner may
> overturn any decision below; the ones most likely to be argued with are marked DELEGATED.**
> Pays the `DEBT(physics)` ADR-0030 left at the reflected term (ThermalSensor.cpp, the
> `SkyEndpoint`). Evidence and formulas: `docs/research/2026-09-21-inband-lwir-sky-radiance.md`
> (its §0 ledger: the Martin & Berdahl LBL preprints were OPENED in full — which also closes the
> 2026-09-21 sky note's "not accessed" gap for Berdahl & Martin 1984; Idso 1981 abstract only, its
> 8–14 µm equation is second-hand via Buckley et al. 1998 and marked so). Origin: ADR-0030's own
> "What this does NOT fix".
> **Correction 2026-11-02:** the research note named above, `2026-09-21-inband-lwir-sky-radiance.md`, is archived and is not in the
> public repository; its derivations and worked tables are this ADR's "Appendix — derivation and worked tables"
> (end of file).

## In plain terms

A thermal camera does not see a surface's temperature; it sees the surface's own glow plus a
reflection of whatever is above it, mixed by the surface's emissivity. For bare metal (ε ≈ 0.05)
the reflection is almost the whole picture. RS reflects ONE sky number — the broadband effective
sky ADR-0030 computes, which is the right quantity for how fast a surface loses heat. It is the
wrong quantity for what the camera sees: in the 8–14 µm window the atmosphere is nearly
transparent straight up, so a clear zenith sky is tens of degrees colder than the broadband value
and warms toward the horizon. Today's error on bare metal at 30 °C is **+17 to +30 K** across the
four climate profiles; on weathered metal (ε 0.5) +8 to +14 K; on ordinary matte surfaces
(ε 0.9) +1.5 to +2.5 K (note §5).

So the environment now carries a SECOND sky value — the in-band, hemispherical one — and the
reflected term and the sky background use it. The energy balance keeps the broadband sky.

## Decisions

1. **`FThermalEnvironment` gains `SkyTemperatureInband_C`, resolved beside the broadband sky at the
   end of composition, from the SAME vapour pressure:**
   `T_dp = 243.04·ln(P_w/6.1094) / (17.625 − ln(P_w/6.1094))` °C (Magnus inverse, T_dp clamped ≥ −20),
   `ε_s = 0.711 + 0.56·(T_dp/100) + 0.73·(T_dp/100)²` (Berdahl & Martin 1984 Eq. 2, VERIFIED),
   `ε_w = −0.034 − 0.773·ε_s + 1.807·ε_s²` (Martin & Berdahl 1984 Eq. 11: hemispherical 8.1–13.7 µm,
   VERIFIED), clouds as ADR-0030's term but in-band:
   `ε_w,all = ε_w + (1 − ε_w)·n_eff·B₈₋₁₄(T_air − 6.5 K/km · 2 km) / B₈₋₁₄(T_air)`,
   `T_sky_inband = B₈₋₁₄⁻¹(ε_w,all · B₈₋₁₄(T_air))`. `B₈₋₁₄` is the band-integrated Planck radiance
   (a small table or a 4-point Gauss quadrature over 8–14 µm; monotone, so the inverse is a
   bisection). Working accuracy **±5 K** (the two primary chains bracket 6–11 K and nothing
   validates the full chain — note §6); against +17–30 K today. `Ref:` markers cite the note.
   Pure, in `ThermalSky.h` beside the broadband model; unit-tested against the note's §5 table (this ADR's appendix).
   - ~~`Fixed` profiles: the in-band sky is derived from the FIXED clear-sky value by the same
     ε_s → ε_w mapping (ε_s from the fixed value and the live air)…~~ **SUPERSEDED 2026-09-22**
     (fresh-context review; owner's standing direction that RS's defaults be correct). Two
     defects, both measured:
     1. **It is not a scale error where it looks like one — it is a CROSS-MODEL INCONSISTENCY.**
        Martin & Berdahl define their TOTAL emissivity as `L↓/(σ·T_air⁴)` (note §1, LBL-14913
        Eq. 7) — the same definition this codebase uses — so `(T_fix/T_air)⁴` needs **no**
        conversion to be "on the LBL scale", and the note's 0.035–0.045 offset applies to the
        DEW-POINT FITS, not to this leg. The real defect: a `Humidity` sky reaches Eq. 11 through
        LBL's dew-point fit while a `Fixed` sky at the *same* broadband temperature reached it
        directly, so the two disagreed by **+7.7 to +9.2 K** in-band for the same sky. Nothing
        external settles which pyrgeometer scale is true, so CONSISTENCY is the testable
        criterion: an authored sky is routed through **Li's own form, inverted**, to the dew point
        it implies, then down the LBL chain. The two models now agree to **0.0000 K**.
     2. **A "fixed" sky's twin was not fixed.** Broadband, `Fixed` returns the authored value
        verbatim at n = 0 whatever the air does; the in-band twin moved **−0.6 K per +1 K of
        air**, the opposite sign to any real sky. The chain is now evaluated **once, against the
        profile's REFERENCE air** (`AmbientMeanTemperature_C`, or `AirTemperaturePin_C` where the
        profile pins air), yielding a pinned in-band clear TEMPERATURE; clouds act on top from the
        live air. The pair (authored sky, reference air) *is* the authoring — it names an
        atmosphere — so changing the reference legitimately changes the twin.

     Chain: `ε = (T_fix/T_ref)⁴` → `P_w = ((ε−0.618)/0.056)²` → `T_dp` → Eq. 2 → Eq. 11 →
     `B⁻¹(ε_w·B(T_ref))`.

     **Numbers.** S12 (authored −10 °C, reference air 3.0 °C, cloud 0.3): pinned in-band clear
     **−33.837 °C**; with its cloud, **−18.571 → −23.391 °C** at 3 °C air and **−20.030 →
     −22.532 °C** at the 5.475 °C the stage actually runs. The same −10 °C sky seen at live air
     3 / 15 / 20 / 25 °C read **−26.639 / −43.951 / −52.105 / −61.160** before and is now **one
     value, −33.837**, at every one of them. (Authoring that sky against a *different* reference
     air is a different atmosphere and gives a different single value: −56.578 at 15 °C,
     −57.750 at 20 °C, −54.929 at 25 °C.)

     An INDOOR ceiling still has ε ≥ 1 → GREY → in-band sky == the ceiling, verbatim and
     air-independent (Indoor reads exactly 21.0000 at every live air). DELEGATED.

   **AS BUILT (2026-09-21), four points this decision did not settle and implementing it forced:**
   - **The grey rule is NOT `Fixed`-only.** The Berdahl & Martin quadratic crosses ε_s = 1 at a dew
     point of ≈ 35.3 °C, so a humid-tropical `Humidity` profile reaches it too. Stated as written
     — ε_s ≥ 1 ⇒ grey — it applies under BOTH models, and without it the in-band sky comes out
     WARMER than the air (measured: +41.21 °C at 40 °C / 80 % RH), which is impossible for a
     downwelling clear sky. Shipped as one rule keyed on ε_s, both models.
   - **"ε_w ≥ 1 → in-band == the ceiling" is not what Eq. 11 gives.** Eq. 11 passes exactly through
     (1,1), so a ceiling at ε_s = 1.007 maps to ε_w = 1.008 and the band inverse of that lands
     ≈ 0.06 K off the authored ceiling — and with a ε_w ≤ 1 clamp in the way it lands on AIR
     instead, 0.5–1.0 K off across the Indoor preset's own diurnal drift (both measured). The grey
     branch therefore short-circuits to the emissivity that reproduces the clear BROADBAND
     temperature exactly in the band, `B(T_clear)/B(T_air)`, which returns the authored number
     verbatim. That is what "in-band == the ceiling" has to mean to be true.
   - **Eq. 11 goes NEGATIVE below ε_s = 0.468**, which a `Fixed` sky authored far below its air
     reaches (−40 °C over 20 °C air is ε_s = 0.40). `ε_w` is clamped to (0, 1]. The `Humidity`
     chain cannot reach it: the dew-point floor puts ε_s at 0.628 and ε_w at 0.194.
   - **Quadrature:** 8-node Gauss–Legendre, not 4. Measured error against a 0.01 µm trapezoid
     reference is ~2e-5 % over −60…+80 °C; the inverse is bisection to 1e-4 K.

2. **The reflected term and the sky background use the in-band sky; the balance does not.**
   `ThermalSensor.cpp` `SkyEndpoint` and the material-mode BACKGROUND pixel (a blackbody sky) read
   `SkyTemperatureInband_C`; `ComputeEquilibrium_C` keeps `SkyTemperature_C`. The stencil path's
   uniform reflected environment likewise. One number per frame for the reflection, as today —
   the hemispherical value (decision 3 says what that costs).
   - **WHAT THE TESTS ACTUALLY PROVE, said plainly.** The automation test
     `Sky.Inband.ApparentTemperatureError` proves the **pure model**: it calls
     `FThermalRadianceModel` directly on both skies and shows the apparent-temperature drop is
     1.8–30.8 K. It does **not** prove the sensor is wired to the in-band sky — reverting
     `SkyEndpoint` to `SkyTemperature_C` leaves the entire automation suite GREEN (measured).
     The guard for the WIRING is the **staircase**: S13's "background reads the in-band T_sky"
     separates the two skies by 22.8 K at a 0.1 °C tolerance, and S12's radiometric ladder moves
     with it. A cheap unit-level fence would be a NullRHI capture reading `CachedTemperature` at a
     background pixel; it needs a world, a sensor and a render target, so it is a `TODO(test):`
     at the `SkyEndpoint` rather than part of this change.

3. **It is HEMISPHERICAL, and that is a stated limit, not a hidden one.** The value is right for a
   horizontal diffuse reflector. A horizontal SPECULAR one sees the zenith and is ~10–15 K colder;
   a VERTICAL surface sees half warm horizon sky and half ground and is ~28–39 K WARMER (note §4).
   Vehicles and walls are vertical, so for M1's metal the hemispherical value errs COLD. The
   per-pixel version is the follow-up, not this ADR: the material has the surface normal and the
   sensor the view direction, so a specular reflection direction `r = v − 2(n·v)n`, its zenith
   angle, and a sky-part/ground-part blend by tilt are all computable per pixel; it needs the
   angular sky equation's two extra pushed scalars and a pass through the material, which is
   off-limits to agents without the owner. `DEBT(physics):` at the SkyEndpoint, naming exactly
   that. DELEGATED (whether per-pixel is the minimum for M1 — note: "if the deliverable's metals
   are mostly vertical, the tilt table is the minimum, not the option").

4. **Wire:** provenance and `environment_at_init` / `thermal_stats` gain `sky_inband_c` and
   `sky_inband_emissivity` beside `sky_c`. Schema version bumps. No compatibility handling.
   - **AS BUILT:** the existing broadband names KEEP their meaning — `provenance.sky_c`,
     `environment_at_init.sky_temperature_c` and `thermal_stats.sky_temp_c` all stay BROADBAND.
     Repointing an existing name at the in-band value would change a reader's quantity by 24–37 K
     while every consumer kept parsing successfully, which is the precise failure mode this
     project calls plausible output. The new names are additive and the schema version
     (`2026-09-21.2` → `2026-09-21.3`) is what says a reader should look. The rule for a consumer:
     reproduce an APPARENT temperature from `sky_inband_c`, a SURFACE temperature from `sky_c`.

## What this does NOT fix, and says so

- **Directional dependence** (decision 3). The single hemispherical number is the smallest
  defensible step; it is the wrong SIGN for vertical metal.
- **A soft-edge blend between two regions that disagree about the MODEL is not continuous
  in-band** (a residual, not a regression). `LerpEnvironment` collapses such a blend to `Fixed` at
  the lerped clear-sky temperature (ADR-0030 decision 2). The **scale half of this is now fixed**
  by decision 1's amendment — the two models agree to 0.0000 K for the same sky at the same air —
  and what remains is pinned-vs-live air: measured on a 22 °C-mean profile at RH 60, the residual
  is **0.000 K at the profile's mean, +6.87 K at a 26.35 °C afternoon, −8.36 K at a 17.5 °C
  pre-dawn**. Fixing it means carrying the in-band CLEAR temperature as its own two-stage
  composition driver so the mixed-model branch can lerp it — a widening of this ADR, not an
  implementation of it. `DEBT(physics):` at the resolve site in `ThermalSky.cpp`.
- **`in-band ≤ broadband` holds under `Humidity` everywhere, and under `Fixed` only on its stated
  domain.** A `Fixed` profile may author any (clear sky, reference air) pair, including pairs no
  atmosphere produces. Where the authored sky is one Li's form can reach (`ε_clear > 0.618`) the
  law holds — asserted over 1950 points, worst margin −1.079 K. Below that floor the chain lands
  on the dew-point clamp, so the in-band sky **saturates** at "the driest window this model can
  defend" while the broadband sky keeps following the authored number down: a −60 °C sky authored
  against 30 °C air (ε_clear 0.244) reads in-band −52.13 against broadband −60.00, i.e. +7.87 K
  the other way. That is a statement about authoring an impossible sky, not a model defect, and it
  is asserted-by-exclusion in the test rather than left for someone to trip over.
- **The band is 8.0–14.0 µm, the measurement is 8.1–13.7 µm.** The wider band adds edges where the
  atmosphere is already closing, so `B_band` is biased slightly high and the in-band sky slightly
  warm. Inside ±5 K, and named at the constant.
- **Aerosol / haze:** none of the sources parameterise it; a dusty window sky is warmer at every
  angle. **Non-US, non-1979 atmospheres:** every angular coefficient is six southern-US cities;
  humid-tropical (P_w > 30 hPa) is extrapolation for both chains.
- **The camera's own band:** 8.1–13.7 µm is the measured band; a 7.5–13 µm bolometer differs a
  little. The Hadron-640 preset's band is what a later `B_band` table should integrate over.
  Integrating 8.0–14.0 instead of the measured 8.1–13.7 makes the in-band sky **COLDER by
  0.17–0.29 K** on the note's four rows (−0.165 / −0.226 / −0.209 / −0.286 K) — the 13.7–14.0 µm
  tail sits further down the Planck curve than the band's middle. (An earlier draft of this ADR
  and of the code comment asserted the opposite sign; corrected 2026-09-22 by measurement.)
- **Every absolute is model-derived.** A MODTRAN/libRadtran run for the four profiles, or a measured
  zenith/hemispherical window radiance, would replace ±5 K with a number.

## Consequences

- Apparent temperatures of low-emissivity surfaces DROP by day: bare metal by ~17–30 K, weathered
  metal ~8–14 K, matte surfaces 1.5–2.5 K (note §5 — re-measure). SURFACE temperatures do not
  move at all (the balance is untouched), so every level, every S14 referee and every
  "surface == …" row is unaffected; rows that read APPARENT temperature move. S12's radiometric
  ladder (ε steps against a fixed sky) is the stage most exposed: its expected values must be
  re-derived from the in-band twin of its fixed sky, not loosened.
- The material-mode sky BACKGROUND pixel gets colder (it is the same number).
- M1's B2 row is scored on SURFACE temperature and does not move; the vehicles' APPARENT
  temperatures (what the dataset ships) do, in the direction a real camera would show.
- ~~S09's pixel baselines regenerate ONCE under this ADR (apparent temperatures move on every
  ε < 1 surface).~~ **REFUTED BY READING THE CODE (2026-09-21): S09's L3 baselines are NOT
  apparent-temperature images.** `S09_Outdoor/test.py::_l3_latest_exr` builds its path from the
  `debug_surface_temp` channel, so every one of the eight committed PNGs is a colorized SURFACE
  field — exactly the quantity this ADR does not touch. They were NOT regenerated, and the
  measured diffs against the committed baselines are bit-for-bit what the pre-ADR run produced:
  0.00000 / 0.00000 / 0.00000 / 0.00002 / 0.00003 / 0.00004 / 0.00034 / 0.00066 against
  eps 0.01569, identical row by row to `staircase_0cb9345`. Regenerating them would have
  destroyed that evidence and committed churn. The generalisation stands and is worth keeping:
  a pixel baseline moves under this ADR only if it renders an APPARENT channel (`raw`,
  `debug_measured_temp`, `debug_apparent_minus_surface`); one that renders `debug_surface_temp`
  or `debug_emissivity` cannot.

## Considered options

- **Idso 1981's 8–14 µm zenith equation + a cosine angular law** — simpler; rejected because it is
  second-hand here (abstract only) and both independent checks say it errs WARM.
- **A per-pixel zenith/tilt dependence now** — the physically complete answer; deferred because it
  needs a material pass (owner's domain) and two more pushed scalars; the hemispherical number
  is a strict improvement on today's for every horizontal surface and is what the primary
  measurement actually is.
- **Keep one sky and pick the in-band one for both** — would break the energy balance ADR-0030 just
  fixed; rejected.

## Appendix — derivation and worked tables (folded from the research note, 2026-11-02)

Copied verbatim from the research note "In-band (8–14 µm) sky radiance for the REFLECTED term — research note"
(2026-09-21), which is kept in the archive and is not in the public repository. It holds the note's §0 (the access
ledger), §1 (definitions), §2 (clear-sky window-band emissivity, §2.1–2.4), §3 (clouds in the window), §4 (how
simulators source the reflected term), §5 (the worked table), §6 (the note's recommendation) and its References,
under their own section numbers, so "in-band note §N" or "note §N" above or in the code is §N here; its headings
are one level deeper. Left out: "What would change these conclusions". "Mine" and "MY" in the text are the note's
author's.

### 0. Access ledger — what was actually opened

| Source | Access | Used for |
|---|---|---|
| Martin & Berdahl 1982, *Summary of results of spectral and angular sky radiation measurement program*, LBL-14913 (preprint of Solar Energy 33, 241–252, 1984) | **Opened in full** (eScholarship PDF, text-extracted) | The sky radiance equation (Eqs. 8–11), Table 2 coefficients for 7 filter bands, angular findings, cloud Eq. 17, instrument (2° FOV, θ = 0/20/40/60/80°, 8.1–13.7 µm filter) |
| Martin & Berdahl 1983, *Characteristics of infrared sky radiation in the United States*, LBL-16344 (preprint of Solar Energy 33, 321–336, 1984) | **Opened**, §5 only | Eq. 11 (hemispherical 8–14 µm emissivity as a quadratic in total ε), the "×2.4" selective-depression result |
| Berdahl & Martin 1982, *Emissivity of clear skies*, LBL-15367 (preprint of Solar Energy 32, 663–664, 1984) | **Opened in full** | Eq. 2 quadratic (24-h average), Eq. 3 diurnal term with **t = solar time**, Eq. 7 Brunt-type equivalent, data set description. **Closes the "not accessed" item in the 09-21 clear-sky note** |
| Berdahl 1979, *Spectral measurements of infrared sky radiance*, LBL-8778 (3rd Nat. Passive Solar Conf.) | **Opened in full** | Tables 1–2: MEASURED 8.1–13.7 µm zenith radiance and blackbody-equivalent temperature, Tucson and San Antonio 1978 |
| Berdahl, Martin & Sakkal 1982, *Thermal performance of radiative cooling panels*, LBL-14409 | **Opened**, §2 only | Horizon ≈ air temperature; outside 8–13 µm the sky ≈ blackbody at T_air |
| Buckley et al. 1998, arXiv astro-ph/9810496 (submitted to *Experimental Astronomy*) | **Opened in full** | Idso's 8–14 µm equation as quoted (Eq. 3), its validation in NE England, Figs. 2–5 (zenith-angle curve, diurnal, overcast), Kimball 1982 cloud model as restated |
| Idso 1981, *Water Resour. Res.* 17(2), 295–304 | **Abstract only** (OpenAlex; Wiley 403) | Confirms the paper gives 8–14 and 10.5–12.5 µm equations from Phoenix data; **the coefficients are second-hand via Buckley et al.: UNVERIFIED-AGAINST-PRIMARY** |
| Berdahl & Fromberg 1982, *Solar Energy* 29(4), 299–314 | **Abstract only** (OSTI) | Instrument: 7 bands × 5 zenith angles, 3 cities, summer 1979 |
| Bell, Eisner, Young & Oetjen 1960, *JOSA* 50(12), 1313–1320 | **Abstract only** (Optica) | Existence of the 1–20 µm sky spectra vs elevation/azimuth/cloud; **no number below comes from it** |
| Mandal, Huang & Raman 2021, arXiv 2108.07952 | **Opened in full** | Granqvist cosine law (Eqs. 2–4) and its failure mode; MODTRAN-referenced error sizes |
| Sci. Rep. 10, 2020, "Ideal spectral emissivity for radiative cooling…" (PMC7400651) | **Opened** (HTML) | Confirms the cosine/air-mass form and MODTRAN 6 as the zenith source; no tables |
| FLIR *Reference documentation — Thermography*, T810442 | **Opened in full** (PDF, text-extracted) | §2.3 definition of reflected apparent temperature, §2.2.1 the foil method, §8 the measurement formula and its stated assumptions |
| DIRSIG *Atmospheric Database File Format* (adb.html) | **Opened** (HTML) | DOWNWELLED_PATHS sampling: 15° zenith steps 7.5→82.5°, 30° azimuth, MODTRAN, hemispherical TOTAL |
| Adler-Golden et al. 2016, SPIE 9840, 98400P (MuSES / FLAASH-IR) | **Opened in full** (Spectral Sciences PDF) | MuSES environmental radiance = sky (MODTRAN5) + terrain + other surfaces, BRDF; low-ε retrieval difficulty |
| Kimball, Idso & Aase 1982, *WRR* 18(4), 931–936 | **Abstract only** (AGRIS) | Cloud contribution transmitted through the window |
| Granqvist & Hjortsberg 1981, *J. Appl. Phys.* 52, 4205; Raman et al. 2014 *Nature* 515, 540; Zhao et al. 2019 *APR* 6, 021306; Kondratyev 1969; Schott *Remote Sensing*; Vollmer & Möllmann *Infrared Thermal Imaging* | **Not opened** (paywalled or not found) | Named only; nothing below rests on them |

PDF extraction of the 1982 LBL scans is noisy; every coefficient quoted below was read from the table
region and cross-checked by recomputing Martin & Berdahl 1984 Eq. 11 from the 1982 Table 2 (they agree
to the third decimal — §2.2).

### 1. Definitions

FLIR's radiometric model (T810442 §8, VERIFIED): received power
`W_tot = ε·τ·W_obj + (1−ε)·τ·W_refl + (1−τ)·W_atm`, with T_refl "the same for all emitting surfaces
within the halfsphere seen from a point on the object surface … a necessary simplification", surroundings
assumed ε = 1 (Kirchhoff, closed sphere). Glossary: reflected apparent temperature = "apparent temperature
of the environment that is reflected by the target into the IR camera". It is measured, not modelled:
foil reflector method (crumpled aluminium foil, ε set to 1, read its apparent temperature) or direct method
(look at the reflection source, "incident angle = reflection angle"). So the camera-side parameter is
**in-band, and effectively directional** — the foil is held where the target is and read from the
camera's position, so it samples the same part of the sky the target reflects.

Martin & Berdahl (LBL-14913 §2) define the spectral-angular sky emissivity
`ε_s(λ,θ) = R_sky(λ,θ) / B_a(λ)` with `B_a` the Planck function at screen-level air temperature, and
the total (pyrgeometer) emissivity as its Planck- and cosine-weighted average (Eq. 7). Everything below
is in that convention: **an in-band emissivity is the band radiance divided by the band blackbody
radiance at T_air**, and its apparent temperature is the band-Planck inverse of that product.

Physics they state (LBL-14409 §2; LBL-14913 §7): near the horizon the sky "has an effective radiative
temperature equal to the air temperature near the ground"; outside 8–13 µm the atmosphere "emits much like
a blackbody at air temperature"; the cooling resource "is caused by the relative absence of thermal
radiation from the zenith region of the sky in the 8 to 13 micron portion of the spectrum". The
angular-weighted global value "closely approximates the emissivity at a zenith angle of 50°"; emissivity
"varies only slightly" for θ < 60° and rises "rapidly" within 30° of the horizon.

### 2. Clear-sky window-band emissivity — the two primary-derived chains

#### 2.1 Idso 1981 zenith equation — UNVERIFIED-AGAINST-PRIMARY (via Buckley et al. 1998 Eq. 3)

```
ε_8–14,zenith = 0.24 + 2.98e-8 · e₀² · exp(3000/T₀)      e₀ vapour pressure [mb = hPa], T₀ air [K]
```

Units: Buckley say only "screen level vapour pressure"; mb is Idso's convention (his full-spectrum
companion `0.70 + 5.95e-5·e·exp(1500/T)` is tabulated in mb/hPa by Li et al.), and only mb gives a sane
magnitude (mine: at 300 K / 17 hPa the second term is 0.19; in kPa it would be 0.002). Fitted at Phoenix
AZ. Buckley et al. (8–14 µm Heimann KT17/19 radiometers, 2° aperture, Narrabri NSW and Durham UK) find it
reads **2 °C warm at low air temperature and 10 °C warm at high**, and refit it for NE England as
`0.22 + 2.98e-8·e₀²·exp(3150/T₀)` (−10 % in ε). Their own linear fit, zenith, clear sky:
`T_sky[°C] = 1.4·T_air[°C] − 66.2` (Fig. 7; −59 °C at 5 °C, −29 °C at 26 °C air). Their Fig. 2: clear
sky at Narrabri, air 11–17 °C, rises from ≈ −40 °C at θ = 10° to ≈ −25 °C at θ = 67°.

#### 2.2 Martin & Berdahl sky radiance equation — VERIFIED (LBL-14913 Eqs. 9–11, Table 2)

Assumption: wavelength and angle separate, angle enters as air mass `1/cos θ`:

```
ε_s(λ,θ) = 1 − (1 − ε_s) · [t(λ)/t̄] · exp( b · (1.7 − 1/cos θ) )
b       = A·ε_s + B          t(λ)/t̄ = C·ε_s + D          ε_s = TOTAL (pyrgeometer) sky emissivity
8–14 µm (8.1–13.7 filter):  A = 1.7915   B = −1.1127   C = 1.8068   D = 1.0340
"no filter" (Ge lens):      A = 1.4929   B = −0.8668   C = 1.1243   D = 0.5997
```

(Other rows: 8.8 µm 1.2809/−0.7710/5.1191/−1.1922; 9.6 µm 1.3046/−0.7153/5.3211/−1.6090; 11.0 µm
1.7784/−1.1592/3.1744/0.4515; 15 µm and 17–22 µm are opaque/anomalous, see the paper.) The 1.7 comes
from `2E₃(b) ≈ e^(−1.7b)` over 0 < b < 0.6 (mine, checked: 0.600 vs 0.601 at b = 0.3; 4 % off at
b = 0.5). Fitted on clear-sky monthly means from the zenith and 60° points; **the authors state the
equation over-predicts emissivity at θ = 80°** (their 80° data were down-weighted). 57 station-months,
6 southern-US cities, 1979–80, 30 835 half-hourly clear observations.

Hemispherical (cosine-weighted) 8–14 µm emissivity (Martin & Berdahl 1984 Eq. 11, VERIFIED, and
recomputed by me from Table 2 — `1 − (1−ε_s)(C·ε_s + D)` = −0.0340 − 0.7728·ε_s + 1.8068·ε_s²):

```
ε_w = −0.034 − 0.773·ε_s + 1.807·ε_s²
```

**Scale caveat (mine, important).** ε_s in these equations is on the LBL pyrgeometer scale. The same
program's dew-point fits are `ε_s = 0.709 + 0.00696·T_dp` (LBL-14913 Eq. 14) and the 24-h quadratic
`0.711 + 0.56(T_dp/100) + 0.73(T_dp/100)²` (LBL-15367 Eq. 2); Li et al.'s SURFRAD recalibration sits
0.035–0.045 ABOVE these at the same dew point (0.850 vs 0.812 at T_dp = 15 °C). Feeding Li's ε into
Eq. 11 raises ε_w by 0.07–0.08, i.e. warms the in-band sky ≈ 7–9 K. The band radiometer was
blackbody-calibrated every half hour, so the *mapping* dew point → band emissivity is the trustworthy
part; use it as a chain from T_dp with the LBL-scale ε_s, not with Li's ε.

#### 2.3 Measured anchors

- Berdahl 1979 Tables 1–2, 8.1–13.7 µm zenith, period averages (some cloud hours included):
  Tucson Aug–Oct 1978, air 26.6–29.9 °C, T_dp 8.0–12.7 °C → **−18 to −26 °C** (3.5–4 h/day opaque
  cloud); San Antonio Sep–Oct 1978, air 23.3–23.8 °C, T_dp 17 °C → **−6 to −8 °C** (10 h/day cloud).
  Mine: both chains predict −25 to −34 °C for the Tucson rows (clear-sky only), consistent in direction
  with a ~15 % cloudy-hour admixture; the two chains agree with each other within 1 K there, but split to
  8 K at T_dp = 17 °C (Idso −14, M&B −22 vs measured −6…−8 with 40 % cloudy hours).
- Buckley et al.: Durham zenith clear sky ≈ −25 to −31 °C over a day with air 5–20 °C (Fig. 3); monthly
  1400 UTC means fall from ≈ −25 °C (July) to ≈ −55 °C (November) (Fig. 4).

#### 2.4 Angular law used by the radiative-cooling literature — VERIFIED in Mandal et al. 2021

`ε_atm(θ,λ) = 1 − [1 − ε_atm(0,λ)]^(1/cos θ)` (Granqvist & Hjortsberg 1981, primary not opened; "almost
universal use"). Hemispherical closed form (mine): `ε_h = 1 − 2E₃(−ln(1 − ε₀))`. Mandal et al.: it
assumes a homogeneous atmosphere at T_amb, so slant paths come out too WARM; against MODTRAN 6 it
overstates hemispherical irradiance by 6–24 W m⁻² (their corrected form: 1–8 W m⁻²) across the six
standard atmospheres; ozone at ~9.5 µm sits 40–70 °C below T_amb, water vapour + CO₂ in the window
within ~2 km / ~12 °C of T_amb. Public MODTRAN "contain[s] no angle resolved information" — which is
why angular data still come from LBL 1979–80.

### 3. Clouds in the window

- Under opaque cloud "the sky radiance is that of a blackbody at air temperature" (LBL-14409) — more
  precisely at cloud-base temperature: Berdahl 1979 Fig. 3 models a cloud as a blackbody at 4 km;
  Buckley Fig. 5: 600 m overcast reads "very similar to the ground level air temperature", clear sky
  "about 40 °C cooler"; Fig. 6 (LIDAR ceilometer): base 1000 → 7000 ft gives +10 → 0 °C; Kimball et al.
  1982 (via Buckley) `R_c = τ_window·A·ε_c·f·σT_c⁴`, `T_c = T₀ − 0.0065·Z`, ε_c 0.5–1.0, best fit 0.8.
- Martin & Berdahl 1982 Eq. 17, total: `ε = ε_clear·(1 − r·n) + r·n`, r = 0.16 cirrus (12.2 km),
  0.66 altocumulus (3.7 km), 0.88 stratocumulus (1.2 km); Atlanta/San Antonio average r ≈ 0.5–0.6.
- In-band form (mine, the Kimball structure): `ε_w,all = ε_w,clear + (1 − ε_w,clear)·n·ε_c·Γ_w`, with
  `Γ_w = B_8–14(T_air − 6.5·h[km]) / B_8–14(T_air)` — 0.94 at h = 0.6 km, 0.81 at 2 km, 0.65 at 4 km
  (both 18 and 26 °C cases). Cloud fills the window transmittance, it does not scale vapour emission —
  same shape argument as the broadband note §3.2.

### 4. How simulators source the reflected term

- **DIRSIG** (adb.html): MODTRAN downwelled paths on a fixed grid, zenith 7.5°→82.5° in 15° steps ×
  azimuth 0→330° in 30° steps (72 directions), plus a hemispherically integrated TOTAL; reflection through
  the material BRDF over the sampled dome. **MuSES** (Adler-Golden et al.): environmental radiance =
  sky (MODTRAN5) + terrain + other surfaces + self, Sandford–Robertson BRDF, infinite-bounce; they note
  that for a specular low-ε surface at grazing view the environment term dominates and temperature is
  "poorly determined" — the same term this note is about. **FLIR cameras**: one measured number, in-band,
  taken from the target's position (§1). OSSIM not accessed.
- **What ONE number costs (mine, Martin & Berdahl chain, 8–14 µm, ground 30 °C at ε = 1 for the
  non-sky half).** Sky-part emissivity and effective reflected temperature of a Lambertian plane tilted β
  from horizontal:

| β | F_sky | 26.35 °C / 50 %: sky-part ε, T_sky-part, T_refl(sky+ground) | 18.10 °C / 50 %: same |
|---|---|---|---|
| 0° (roof) | 1.00 | 0.527, −10.7 °C, **−10.7 °C** | 0.421, −27.8 °C, **−27.8 °C** |
| 30° | 0.93 | 0.554, −8.2, −5.0 | 0.449, −24.8, −19.8 |
| 60° | 0.75 | 0.608, −3.2, +6.3 | 0.506, −19.2, −4.2 |
| 90° (wall) | 0.50 | 0.679, +2.9, **+17.3 °C** | 0.578, −12.6, **+11.1 °C** |

  A wall's reflected background is ~28–39 K warmer than a roof's: its sky half is the warm low-elevation
  sky (ε 0.58–0.68, not 0.42–0.53) and its other half is ground. A specular surface is worse: a
  horizontal mirror seen from above reflects the ZENITH (−23/−40 °C here), a vertical one seen head-on
  reflects the horizon/ground. Broadband T_sky (14.4 / 2.1 °C) happens to fall between roof and wall,
  which is why the defect is invisible on a scene average and glaring on any one metal surface.

### 5. Worked table — MY calculation (throwaway script, not committed)

Magnus P_w and T_dp as the broadband note §5. Band radiances are 8–14 µm Planck integrals; every "T" is
the band-Planck inverse of `ε·B_8–14(T_air)`. "Broadband" = the simulator today (Li all-day Brunt).
"Idso chain" = §2.1 zenith + Granqvist cosine law for hemisphere and 80°. "M&B chain" = §2.2 with
ε_s from LBL-14913 Eq. 14 (`0.709 + 0.00696·T_dp`).

**CORRECTION (2026-09-21, from implementing ADR-0031 — the note originally said the Eq. 2
quadratic "differs by ≤ 0.005 in ε_s, < 1 K").** The ε_s half is right (worst row 0.0043, the
35 °C/20 % one). The temperature half is NOT: Eq. 11 is QUADRATIC in ε_s, so it amplifies 0.0043
to 0.0086 in ε_w, and the band-Planck inverse turns that into **up to 1.28 K** of in-band sky.
Recomputed with Eq. 2 (what ADR-0031 decision 1 specifies and what RS now ships), the
hemispherical M&B column below reads −10.42 / −28.23 / −14.18 / −47.26 against the −10.3 /
−27.0 / −12.9 / −46.6 printed here, and the ε=0.05 apparent-temperature errors read 23.16 /
27.96 / 30.78 / 30.17 K against the 23.0 / 26.7 / 29.6 / 29.2 K printed below. The two chains
are within the ±5 K working accuracy of each other, so nothing above changes; the "< 1 K" claim
was simply the wrong bound to state. °C throughout.

| Case (P_w hPa, T_dp °C) | Broadband T_sky (ε) | Zenith: Idso / M&B | Hemispherical: Idso / **M&B** (ε_w) | Wall-sky half: Idso / M&B | θ = 80°: Idso / M&B |
|---|---|---|---|---|---|
| 26.35 °C, 50 % (17.13, 15.1) | 14.4 (0.850) | −20.1 / −23.4 | −3.8 / **−10.3** (0.53) | 9.2 / 3.3 | 23.9 / 18.6 |
| 18.10 °C, 50 % (10.36, 7.5) | 2.1 (0.798) | −37.7 / −40.4 | −20.5 / **−27.0** (0.43) | −5.1 / −11.5 | 12.0 / 4.3 |
| 35 °C, 20 % (11.24, 8.7) | 18.8 (0.806) | −30.8 / −27.5 | −11.7 / **−12.9** (0.44) | 6.4 / 3.7 | 26.1 / 21.1 |
| 5 °C, 70 % (6.10, 0.0) | −13.8 (0.756) | −51.7 / −57.9 | −35.3 / **−46.6** (0.33) | −19.7 / −31.2 | −3.1 / −18.2 |

Apparent temperature at the camera for a HORIZONTAL surface at 30 °C, atmosphere ignored, if the
reflected term uses the broadband sky instead of the in-band hemispherical sky (error = broadband −
in-band; "Idso" and "M&B" bracket the model uncertainty):

| Case | ε = 0.05: T_app(bb) → T_app(in-band Idso / M&B), error | ε = 0.5 | ε = 0.9 |
|---|---|---|---|
| 26.35 °C / 50 % | 15.2 → −1.8 / −7.8: **+17.0 / +23.0 K** | 22.5 → 14.5 / 12.0: +8.0 / +10.5 | 28.5 → 27.1 / 26.6: +1.5 / +1.9 |
| 18.10 °C / 50 % | 3.7 → −17.2 / −23.0: **+20.9 / +26.7 K** | 17.0 → 8.1 / 5.9: +8.9 / +11.1 | 27.5 → 26.0 / 25.6: +1.6 / +1.9 |
| 35 °C / 20 % | 19.4 → −9.1 / −10.2: **+28.5 / +29.6 K** | 24.5 → 11.4 / 10.9: +13.1 / +13.6 | 28.9 → 26.5 / 26.4: +2.4 / +2.5 |
| 5 °C / 70 % | −11.0 → −30.3 / −40.2: **+19.4 / +29.2 K** | 10.6 → 3.3 / 0.1: +7.3 / +10.5 | 26.4 → 25.2 / 24.7: +1.2 / +1.7 |

Against the zenith (what a horizontal mirror viewed from above actually reflects) the ε = 0.05 error is
+32 to +46 K. Reading (mine): the sign is always the same — the simulator's metal is too warm — and the
size is set by (1−ε), so ε = 0.9 content is fine at the ~2 K level and anything below ε ≈ 0.6 is not.
The Idso-vs-M&B spread (6–11 K in hemispherical T) is the honest model uncertainty; the broadband error is
2–4× larger than that spread.

### 6. Recommendation (MINE)

**Smallest defensible addition — one more sky number, from inputs the profile already has:**

```
T_dp    = 243.04·ln(P_w/6.1094) / (17.625 − ln(P_w/6.1094))          [°C]   (same P_w as today)
ε_s     = 0.711 + 0.56·(T_dp/100) + 0.73·(T_dp/100)²                  Berdahl & Martin 1984 Eq. 2 (LBL scale; clamp T_dp ≥ −20)
ε_w     = −0.034 − 0.773·ε_s + 1.807·ε_s²                             Martin & Berdahl 1984 Eq. 11, 8.1–13.7 µm hemispherical
ε_w,all = ε_w + (1 − ε_w)·n·ε_c·B₈₋₁₄(T_air − 6.5·h) / B₈₋₁₄(T_air)   n, ε_c = 1, h = 2 km as the broadband cloud term
T_sky_inband_C = B₈₋₁₄⁻¹( ε_w,all · B₈₋₁₄(T_air) ) − 273.15
```

Use `T_sky_inband_C` in the reflected term for every pixel; keep the broadband `T_sky` for the energy
balance untouched. Why this chain and not Idso + cosine law: it is the directly MEASURED hemisphere (five
angles, seven bands, 57 station-months, blackbody-calibrated radiometer) and it errs colder than Idso,
which two independent checks (Buckley's refit, Mandal's MODTRAN comparison of the cosine law) both say is
the right direction. **Accuracy (mine, no source validates the full chain):** the two chains bracket
6–11 K in hemispherical T; monthly scatter of the LBL ε_s fit is 0.018 (≈ 2 K in-band); the 80°
over-prediction biases ε_w warm by an unstated amount; take **±5 K** as the working figure, against
+17–30 K today on bare metal. **Stated limit:** it is a hemispherical Lambertian value — correct for a
horizontal diffuse reflector, ~10–15 K too warm for a horizontal specular one (which sees the zenith),
and ~28–39 K too COLD for a vertical surface (which sees half warm sky, half ground — §4 table).

**Per-pixel zenith dependence (next step, if wanted).** The material has the surface normal `n`; the
sensor has the view direction `v`. For a specular reflector the reflected direction is
`r = v − 2(n·v)n` and its zenith angle `θ_r = acos(r·ẑ)`; use `ε_s(8–14, θ_r)` from §2.2 with
`θ_r` clamped to 80° (the equation is unvalidated beyond, and over-predicts there), and ground
(`r·ẑ < 0`) → the terrain's own apparent temperature. For a diffuse reflector precompute a 1-D table of
sky-part ε_w(β) and F_sky(β) = (1+cos β)/2 over tilt β (§4 table is four rows of it) and blend
`F_sky·ε_w(β)·B(T_air) + (1−F_sky)·B(T_ground)`. A pushed pair of parameters (`SkyInbandZenith`,
`SkyInbandHemi`) and a material-side interpolation in `cos θ_r` is enough for the first cut; the full
angular equation needs `b` and `t/t̄` as two more pushed scalars.

### References

Opened (see ledger for extent):
- Martin, M., Berdahl, P. (1984). Summary of results from the spectral and angular sky radiation measurement program. *Solar Energy* 33(3/4), 241–252. doi:10.1016/0038-092X(84)90155-5. Preprint LBL-14913: https://escholarship.org/uc/item/1ns679t1
- Martin, M., Berdahl, P. (1984). Characteristics of infrared sky radiation in the United States. *Solar Energy* 33(3/4), 321–336. doi:10.1016/0038-092X(84)90162-2. Preprint LBL-16344: https://escholarship.org/uc/item/71v36429
- Berdahl, P., Martin, M. (1984). Emissivity of clear skies. *Solar Energy* 32(5), 663–664. doi:10.1016/0038-092X(84)90144-0. Preprint LBL-15367: https://escholarship.org/uc/item/3d17x714
- Berdahl, P. (1979). Spectral measurements of infrared sky radiance. 3rd National Passive Solar Conf., San Jose. LBL-8778: https://escholarship.org/uc/item/58v0p7qn
- Berdahl, P., Martin, M., Sakkal, F. (1982). Thermal performance of radiative cooling panels. LBL-14409: https://escholarship.org/uc/item/6jw6x8dm
- Buckley, D. J., et al. (1998). Measurement of sky clarity using FIR radiometers as an adjunct to atmospheric Čerenkov radiation measurements. arXiv:astro-ph/9810496. https://arxiv.org/abs/astro-ph/9810496
- Mandal, J., Huang, X., Raman, A. P. (2021). Accurately quantifying radiative cooling potentials: a temperature-correction to the transmittance-based approximation. arXiv:2108.07952. doi:10.48550/arXiv.2108.07952
- FLIR Systems. *Reference documentation — Thermography*, publ. T810442. https://support.flir.com/DSDownload/Assets/T810442-en-US_A4.pdf
- RIT DIRS. *DIRSIG Atmospheric Database File Format*. https://dirsig.cis.rit.edu/docs/new/adb.html
- Adler-Golden, S., Less, D., Jin, X., Rynes, P. (2016). Modeling and analysis of LWIR signature variability associated with 3-D and BRDF effects. *Proc. SPIE* 9840, 98400P. doi:10.1117/12.2224115
- Sci. Rep. 10, 2020, "Ideal spectral emissivity for radiative cooling of earthbound objects". https://pmc.ncbi.nlm.nih.gov/articles/PMC7400651/ (authors not recorded here)

Abstract only:
- Idso, S. B. (1981). A set of equations for full spectrum and 8- to 14-µm and 10.5- to 12.5-µm thermal radiation from cloudless skies. *Water Resour. Res.* 17(2), 295–304. doi:10.1029/WR017i002p00295 (resolved via Crossref)
- Berdahl, P., Fromberg, R. (1982). The thermal radiance of clear skies. *Solar Energy* 29(4), 299–314. doi:10.1016/0038-092X(82)90245-6
- Bell, E. E., Eisner, L., Young, J., Oetjen, R. A. (1960). Spectral radiance of sky and terrain at wavelengths between 1 and 20 microns. II. Sky measurements. *JOSA* 50(12), 1313–1320. doi:10.1364/JOSA.50.001313
- Kimball, B. A., Idso, S. B., Aase, J. K. (1982). A model of thermal radiation from partly cloudy and overcast skies. *Water Resour. Res.* 18(4), 931–936. doi:10.1029/WR018i004p00931

Not opened (DOIs resolved via Crossref unless marked):
- Granqvist, C. G., Hjortsberg, A. (1981). Radiative cooling to low temperatures: general considerations and application to selectively emitting SiO films. *J. Appl. Phys.* 52, 4205–4220. doi:10.1063/1.329270
- Raman, A. P., et al. (2014). Passive radiative cooling below ambient air temperature under direct sunlight. *Nature* 515, 540–544. doi:10.1038/nature13883
- Zhao, D., et al. (2019). Radiative sky cooling: fundamental principles, materials, and applications. *Appl. Phys. Rev.* 6, 021306. doi:10.1063/1.5087281
- Kondratyev, K. Ya. (1969). *Radiation in the Atmosphere*. Academic Press (cited by Martin & Berdahl at p. 576).
- Schott, J. R. *Remote Sensing: The Image Chain Approach*; Vollmer, M., Möllmann, K.-P. *Infrared Thermal Imaging* (2nd ed., Wiley, doi:10.1002/9783527693306) — not consulted.
