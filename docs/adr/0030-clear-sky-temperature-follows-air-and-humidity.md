# 0030 — The clear-sky temperature follows the live air and humidity; clouds raise the sky's emissivity

> **Status (2026-09-21): Accepted on the session's recommendation, under the owner's direction of the
> same day — thermal has no other consumers yet, so "now is the time" to make RS's defaults correct
> rather than opt-in. The owner may overturn any decision below; the ones most likely to be argued
> with are marked DELEGATED.** Supersedes the constant `ClearSkyTemperature_C` as the DEFAULT sky
> (it stays as the `Fixed` model's value) and the cloud "lerp toward air". Evidence and formulas:
> `docs/research/2026-09-21-clear-sky-temperature.md` (its §0 lists what was opened: Li, Jiang &
> Coimbra 2017 in full, the TRNSYS Type 69 and EnergyPlus references; Berdahl & Martin 1984 and the
> other originals were NOT — their coefficients agree across three secondaries and are marked so).
> Origin: the thermal host project's M1 r4 (`docs/plans/2026-09-20-m1-signature-checklist-results-r2.md` §r4):
> with the ground (ADR-0028) and the canopy (ADR-0029) fixed, everything out of direct sun still sits
> 2–4 °C below air by day, because the sky is a constant.
> **Correction 2026-11-02:** the research note named above, `2026-09-21-clear-sky-temperature.md`, is archived and is not in the
> public repository; its derivations and worked tables are this ADR's "Appendix — derivation and worked tables"
> (end of file).
> `<host-evidence>` stands for the thermal host project's evidence folder.

## In plain terms

Every climate profile carries one number for the clear sky — 8 °C for a temperate summer. That
number came from a formula evaluated ONCE, at the day's mean air temperature. The real sky is not
constant: it runs roughly 12–17 °C below the air all day, so at 14:00 it is nearer 13 °C and at
05:00 nearer 3 °C, and how far below depends on how much water vapour is overhead. A fixed 8 °C
makes afternoon shade too cold and pre-dawn surfaces too warm.

So the sky is now computed from what the profile already knows — the live air temperature and the
humidity — and clouds act the way they physically do, by making the sky a better emitter.

## Decisions

1. **The default clear-sky model is the humidity form, evaluated on the LIVE environment:**
   `P_w = 6.1094 · (RH/100) · exp(17.625·T / (T + 243.04))` hPa (Magnus, T in °C),
   `ε_clear = 0.618 + 0.056 · sqrt(P_w)` (Li, Jiang & Coimbra 2017, Eq. 22c — the ALL-DAY
   recalibrated Brunt form), `T_sky = ε^(1/4) · T_air` in kelvin. Stated accuracy: clear-sky RMSE
   13.25 W/m², rRMSE 4.4 % (≈ 2.4–3.8 K in sky temperature). ONE coefficient set on purpose: the
   paper's separate day/night sets put a ~3 K step in the sky at sunrise. Swinbank (temperature
   only — where the old constant came from) is NOT defensible as a default: 9.7 % rRMSE, and a
   desert sky ~8 K too warm. `Ref:` markers cite the research note sections.

2. **Clouds raise emissivity; they no longer lerp the sky to the air.**
   `ε = min(1, ε_clear + (1 − ε_clear) · n · ε_c · exp(−h/8.2 km))` with cloud fraction `n`, cloud
   emissivity `ε_c = 1`, base height `h = 2 km` → `0.784 · n` (Martin & Berdahl 1984 as used by
   TRNSYS Type 69). A fully overcast sky is then a few K below air, not AT air — the depression
   WIDENS as the air cools, because the clear sky it starts from is colder: 2.5 K at 26.35 °C /
   50 %, 3.2 at 18.1 / 50, 3.3 at 35 / 20, 4.5 at −10 / 60 (computed; "~3 K" is the temperate
   case, not a constant). The EnergyPlus cloud polynomial is rejected: it drives ε above 1 for a
   humid clear sky (ε_clear > 0.867).
   **CORRECTED IN IMPLEMENTATION:** the `min(1, …)` is applied only where `ε_clear ≤ 1`. See
   decision 3 — a `Fixed` sky WARMER than the air has `ε_clear > 1` by construction, and clamping
   it there would move the one number `Fixed` exists to hold exactly. With `ε_clear > 1` the same
   additive term pulls ε DOWN toward 1 as `n` rises, which is the same statement read from the
   other side: an overcast sky tends to the air temperature from whichever side it started.
   `DEBT:` one cloud-base height for every climate; under cloud the pairing of this clear-sky form
   with this cloud term is unvalidated (note: ≈ 20–25 W/m²).

2b. **It cannot precipitate out of a clear sky, and a ROOF is not a hole in the clouds.** The
   cloud term runs on an EFFECTIVE fraction, `n_eff = max(CloudCover, n_precip)`, with `n_precip`
   ramping 0 → 1 over 0 → 0.5 mm/h. `max`, never a sum: authored cloud and "it is raining" are two
   statements about the SAME deck, so a scene already authored overcast does not change its sky
   when the rain starts. Resolved at the same end-of-composition site as the sky itself, so a
   soft-edged weather cell gets one answer and not one per side.

   **The rate that feeds it is the CHAIN MAXIMUM, not the receiver's** (`FThermalEnvironment::
   SkyPrecipitationIntensity_mm_per_h`, accumulated as `max(outer, contribution)` at every step of
   composition and blended by weight at soft edges like any other driver). The receiver's own
   `PrecipitationIntensity` keeps driving wetting and evaporation, and ONLY that.

   **BOUNDEDNESS decides which of the two a volume speaks for.** An UNBOUND volume IS the
   atmosphere — it has no edges, so there is no "outside" for a deck to persist in, and its
   precipitation REPLACES the sky's. A BOUNDED volume is a local feature under that atmosphere and
   takes the MAX. This matters because `set_weather` with no label targets the unbound volume: under
   a plain chain max, `set_weather(type="clear")` over raining bedrock dried every surface and left
   `n_eff` pinned at 1 for the rest of the session, and a clear region inside raining bedrock could
   not be authored at all.

   `DEBT:` **a cloud deck has a horizontal scale and this model gives it none**, so two cases are
   wrong and are stated rather than fixed. (1) A hard-edged BOUNDED rain cell steps the sky by
   several K across its brush; real decks are not that local, and a soft `BlendRadius_cm` ramps the
   step rather than removing it. (2) A bounded DRY volume outdoors — a deliberate clearing in a
   rainy scene — still reads the outer deck, because `max` cannot tell "a roof over me" from "a
   hole in the cloud above me". Both want a deck authored in its own right, with its own extent,
   instead of inferred from precipitation.

   The first cut of this decision read the receiver's rate, and that was wrong in a way the stages
   showed immediately: a volume that overrides precipitation to 0 — a shelter, an interior, a
   canopy — punched a HOLE in the cloud deck and its contents looked through it at a clear sky.
   S08's indoor plate, at sky-view 1.0 and a few metres from its neighbours, read **−27.26 °C
   under the snow cell while the plate beside it read −9.35**, and 14.41 against 22.95 in rain: an
   8–18 K discontinuity in the sky across an edge that is a CEILING, not a weather front. The
   physical statement is the separation: **the deck belongs to the atmosphere, the wetness belongs
   to the receiver.** A roof stops the rain reaching a surface; it does not clear the sky above
   the building. Session's decision. DELEGATED.

   **Why this is a MODEL correction and not a tolerance.** S09's snow cell authors `CloudCover`
   0 while snowing at 2 mm/h, so decision 1's CLEAR-sky form was being evaluated where there is
   demonstrably no clear sky: at air −5 °C / RH 60 it returned **−27.26 °C**, a 32 K depression
   under a sky that is visibly precipitating. With the rule, ε goes 0.7071 → 0.9366 and the sky
   reads **−9.35 °C** — 17.9 K warmer, and the right side of the scene's air. The same correction
   moves S08's Rain phase from 14.41 to 22.95 °C. It was found by the S09 `snow_over` baseline
   losing its contrast (the unclamped landscape fell to meet the 0 °C snow clamp); the picture
   was the symptom, the missing physics was the cause, and the fix is the physics.

   The ramp exists because a hard step at any intensity above zero would put a several-K line in
   the sky across a soft volume edge, whose intensity ramps over its skirt (ADR-0018 slice 2b) —
   the exact artefact that blend exists to avoid. `DEBT:` 0.5 mm/h is a JUDGEMENT, not a citation:
   the codebase's only precipitation constants are the surface-wetting saturation points (5.0 rain
   / 2.0 snow), which are far too long a ramp for this, and the only "light drizzle ~0.5" figure
   is prose in `set_weather`'s docstring. `DEBT:` **FOG is not counted** — a ground-level fog is an
   optically thick long-wave emitter at air temperature, closer to a perfect overcast than any
   deck because its base height is zero (Martin & Berdahl's `exp(−h/8.2)` is then 1, not 0.784) —
   so a foggy scene still reports a clear sky, wrong in the direction of too cold. Deliberately
   out of scope; the input (`FogDensity`) is already on the environment. Session's decision under
   the owner's direction. DELEGATED.

3. **`UThermalClimateProfile::ClearSkyModel`: `Humidity` (default) or `Fixed`.** `Fixed` uses
   `ClearSkyTemperature_C` as the clear-sky temperature (its ε_clear is derived from it and the live
   air, then decision 2's cloud term applies — one cloud rule for both models). It exists for two
   physical cases, not for compatibility: an INDOOR profile (the "sky" is a ceiling at room
   temperature — the Indoor preset's constructor sets `Fixed`), and a scene where the sky
   temperature is KNOWN (a measured value, or a deliberate radiometric test sky such as S12's).
   Because the field is new, every existing climate asset loads with the constructor default —
   `Humidity` — which is the point: the default changes for everyone, now. DELEGATED.
   **CONFIRMED BY READING BACK THE ASSETS** (2026-09-21, headless editor Python,
   `ExternalAssets/rs_client/scripts/edit_climate_profile.py`, evidence
   `<host-evidence>/ClimateAssetEdit_512ff83-sky.log`): UE's tagged-property delta
   serialisation means a `.uasset` saved before this UPROPERTY existed carries no entry for it
   and takes the class default at load. `DA_Climate_TemperateWinter`'s BEFORE table read
   `HUMIDITY` with nobody having touched the asset, and `DA_Climate_Indoor` reads `FIXED` purely
   because its class is the Indoor preset. No migration, no asset edit, for either case.
   **AND ONE THING THE ARITHMETIC FORCED:** `Fixed`'s derived `ε_clear = (T_sky_K / T_air_K)^4`
   is clamped only ABOVE zero, never at 1. The Indoor preset is a 21 °C ceiling over air that
   dips to 20.5 °C overnight, i.e. `ε_clear = 1.0068`; a `(0,1]` clamp would have quietly moved
   its authored sky by half a degree.

4. **An explicit override still wins.** Anything that today sets the environment's sky temperature
   directly is "the user knows better" and is used as the CLEAR-sky value (then the cloud term).
   **WHAT READING FOUND (2026-09-21): NEITHER of the two routes this decision guessed at exists.**
   `AWeatherEnvironmentVolume` has seven `bOverride_*` flags — Wind, AirTemperature,
   PrecipitationIntensity, FogDensity, Humidity, Visibility, DropletSize — and NO sky override;
   what it has for the sky is `bInherit_Sky`, which is the opposite thing (fall back to the outer
   value). `FSetWeatherParams` carries air temperature, precipitation, fog, humidity, visibility
   and droplet size, and no sky field, so `set_weather` cannot pin a sky and never could.
   So there is exactly ONE route by which a user states a sky outright, and it is
   `UThermalClimateProfile` itself: `ClearSkyModel = Fixed` plus `ClearSkyTemperature_C`, on the
   bedrock profile or on any volume's `ClimateProfile`. That route wins by construction — a
   volume's profile overwrites the composed sky driver pair exactly as it overwrites the air.
   `bInherit_Sky` now carries the MODEL along with the value it qualifies, or a volume would
   inherit a number that is inert in its source profile and take it literally.
   Nothing new was invented to satisfy this decision; the guessed routes are recorded as absent.

5. **It is resolved where the cloud lerp was:** at the END of the environment composition, from the
   FINAL air temperature and humidity (after altitude bands, volumes and weather have had their
   say), through the pure `GetEnvironmentAtHour` path — so ADR-0028's 24-sample deep-temperature
   seed sees each hour's own sky with no extra work, and nothing reads a stale sky.
   **The model must therefore survive composition**, so it travels on `FThermalEnvironment` as a
   driver beside the clear-sky value. A soft volume edge that blends a `Humidity` region with a
   `Fixed` one (an indoor volume's skirt reaching outdoors) resolves EACH SIDE to its own
   CLEAR-sky temperature at its own air and humidity, lerps those two temperatures by the spatial
   weight, and reports the blend as `Fixed` at the result; the single end-of-composition cloud
   term then acts once, on the blended air and blended cloud. That keeps one resolve site and one
   cloud rule, and reproduces each endpoint EXACTLY at weight 0 and 1. It is deliberately NOT
   "resolve both sides fully and lerp the answers": that differs only where the two sides also
   disagree about cloud cover, and it would need the cloud term at two sites. Session's decision
   under decision 2; DELEGATED.

6. **Wire:** level/component provenance gains `sky_model`, `sky_emissivity`,
   `vapour_pressure_hpa` and `cloud_fraction_effective` beside the existing `sky_c` — the last so
   a reader on a rainy frame can reproduce `sky_emissivity`, which `cloud_cover` alone no longer
   explains. Schema version bumps. No compatibility handling.

## What this does NOT fix, and says so

- **It is a BROADBAND hemispherical sky temperature.** That is the right quantity for the energy
  balance. It is NOT the 8–14 µm in-band, directional sky radiance a long-wave camera sees
  reflected in a low-emissivity surface — a clear zenith sky in the atmospheric window is tens of
  degrees colder than this number, and warmer toward the horizon. RS uses ONE sky temperature for
  both the balance and the reflected term; this ADR makes the balance right and leaves the
  reflection `DEBT:` (the proper version is a second, in-band sky value — and ideally a zenith-angle
  dependence — for the render's reflected component only). Mirror-like surfaces (bare metal,
  ε ≈ 0.05) will therefore read a few degrees WARMER than before by day and that is not more
  correct for the camera; M1's checklist judges them by surface temperature, not apparent.
- **Humidity is one constant per profile.** Real RH swings inversely with air temperature through
  the day (dew point is the conserved quantity); with a constant RH the model puts slightly too
  much vapour overhead at 14:00 and too little at 05:00. `DEBT:` author a dew point instead of an
  RH. Since 2026-09-21 each preset at least authors a REPRESENTATIVE constant rather than a shared
  50 % — and that only sharpens this limit, because the representative value had to be derived
  from observed DEW POINTS (24-h mean of `100·e_s(T_d)/e_s(T)` over NOAA hourly normals) and then
  flattened back into an RH the model can hold constant. `TODO(model):` at
  `ThermalClimatePresets.h` names the field that would remove the flattening.
- **No precipitable-water / altitude / aerosol terms;** the pressure correction (+0.00012 per mbar
  off 1000) is not applied. Fine near sea level; a high-altitude profile wants it.
- **Every absolute is still model-derived.** A measured sky (a pyrgeometer series) outranks the
  formula — that is what `Fixed` and the override are for.
- **`Fixed` fixes the CLEAR sky, not the sky.** Decision 2's cloud term applies under both models,
  so a `Fixed` profile that also carries cloud (or precipitation) does not render its authored
  number. S12 is the live case: `DA_Climate_TemperateWinter` is `Fixed` at −10 °C *and* carries
  `CloudCover` 0.3, so its effective sky moved −6.10 → −6.77 °C under this ADR (the old model
  lerped −10 toward the air; the new one converts −10 to ε_clear 0.8246 against the live air, adds
  the cloud term to ε 0.8658 and inverts). A stage that needs an exact number must set
  `CloudCover` 0 as well as `ClearSkyModel = Fixed`. Not changed here: 0.3 is authored winter
  weather and S12's checks hold with it.
- **A world with NO `DefaultClimateProfile` now gets a RESOLVED sky, not −40 °C.** The struct
  default was `SkyTemperature_C = -40`, and it was never a modelled number — it is a placeholder
  from before any sky model existed, roughly "very cold clear sky", and nothing derived it. Such a
  world now resolves the struct's own defaults (20 °C air, RH 50, no cloud) to **+4.9 °C**
  (ε 0.8093; computed, not the ~5.8 estimated in review). That is a 45 K change for any world that reaches the solver with no climate profile at all, which in
  practice means a bare test world or an editor preview; every shipped map and every stage carries
  a profile. It is stated rather than preserved because −40 was not a model and +4.9 is.

## Consequences

- Every outdoor stage's absolutes move: by day shaded and sky-facing surfaces warm by up to a few
  °C (sky 8 → 14.4 °C at 26.35 °C air / RH 50), by night they cool (8 → 2.1 °C at 18.1 °C air —
  computed, and the same two rows as the research note's worked table, §6 of this ADR's appendix). RELATIONSHIP checks must hold
  unchanged. An absolute band gets re-derived from the physics with the derivation in a comment, or
  handed to the owner — never loosened to fit. A stage that needs a SPECIFIC sky (S12's radiometric
  ladder) sets `Fixed` deliberately, in its own profile, and says why.
- S09's committed pixel baselines are regenerated ONCE under this ADR, with old → new diffs recorded
  in its README as a separate entry. Decision 2b landed BEFORE that regeneration was committed, so
  the README describes the final state only and there is still exactly one regeneration.
  **Regenerated a SECOND time, later the same day, for the humidity content change that closes the
  Desert `DEBT` above** — a separate change with its own README entry, not a re-run of this one.
  S09 uses `DA_Climate_TemperateSummer`, so RH 50 → 60 moves its sky +7.83 → +9.48 °C at the mean
  and every frame with it. Measured against the first set BEFORE regenerating: all eight moved and
  all eight stayed GREEN (0.00019–0.00868 against the 0.01569 tolerance), so the humidity change
  alone would not have forced a regeneration; what forced it is that the same commit re-centres
  `snow_over_topdown`'s display range, and a baseline set is regenerated whole.
- A PRECIPITATING scene's sky warms rather than cools (decision 2b): S09's snow cell 8.00 → −9.35
  (not −27.26), S08's Rain phase 12.62 → 22.95. A DRY scene is unaffected by 2b, which is why M1 —
  whose composed environment carries no precipitation, confirmed by its frames reading the exact
  clear-sky value 14.40 at air 26.35 — was not re-flown.
- ADR-0028's ground storage is what makes the colder nights affordable: M1 row B2 (vehicle metal
  below the ground at 05:00) must be re-checked, and is expected to hold with a wider margin
  because sky-facing metal cools more than storage-backed ground.

## Implementation record (2026-09-21)

**Which climate assets ended up `Fixed`, and why — the whole list.** Every stage umap's climate
volume was read (`__ExternalActors__`, one `DA_Climate_*` reference each) to find out who depends
on whom before touching anything:

| Asset | Model | Why |
|---|---|---|
| `DA_Climate_Indoor` | `Fixed` | Not edited. It is an instance of `UThermalClimateProfile_Indoor`, whose constructor sets `Fixed` (decision 3), and it inherits that through delta serialisation. The "sky" is a ceiling at the HVAC setpoint — there is no atmosphere in there to compute. |
| `DA_Climate_TemperateWinter` | `Fixed` | **Edited deliberately.** It is referenced by exactly ONE stage umap, `S12_Radiometry`, whose entire purpose is a specified cold test sky driving an ε-ladder of (1−ε) reflections. Under `Humidity` that sky would be a function of the hour, which is not a radiometric reference. This is decision 3's "a scene whose sky temperature is KNOWN", not a stage kept green by opting out. |
| `DA_Climate_TemperateSummer` | `Humidity` | The default, and the one every other thermal stage (S00-S10, S13, S14, `S_Persistent`) uses. Its absolutes move; that is the point. |
| `DA_Climate_Desert` | `Humidity` | Unused by any stage. NOTE: it authors no `Humidity_pct`, so it runs at the 50 % field default, which is not a desert — under this ADR that now costs it ~8 K of sky. Flagged at the preset, not fixed here. |
| `DA_Climate_Banded_S11`, `DA_Climate_Valley_Warm`, `DA_Climate_Peak_Cold` | `Humidity` | S11's subject is the emergent snow line from banded AIR temperature; its sky is not specified and has no business being pinned. |

No other RS content asset was touched. S13 was considered and left on `Humidity`: it shares
`DA_Climate_TemperateSummer` with a dozen stages, and its subject is per-slot material binding,
not a sky.

**What each profile's sky was, and what it is now.** All seven assets read back with
`edit_climate_profile.py` in read-only mode (2026-09-21, logs `ClimateRead_*_782e54b-sky3.log`);
"formula" is the sky this ADR gives at that profile's own 24-hour MEAN air, so it is the
centreline, not the range — the point of decision 1 is that the real value now swings about it.

Three columns, not two, because the AUTHORED number and the EFFECTIVE sky were never the same
thing: the old model lerped the authored clear-sky value toward the air by `CloudCover`, so a
profile with cloud already rendered something other than what it authored. "before" is that lerp;
"after" is this ADR. The change column is after − before, which is the only one that describes
what actually moved.

| Asset | Model | mean air °C | authored clear-sky °C | cloud | effective BEFORE °C | effective AFTER °C | change | **at the AUTHORED RH (2026-09-21)** |
|---|---|---|---|---|---|---|---|---|
| `DA_Climate_TemperateSummer` | Humidity | 22 | +8.0 | 0.00 | +8.00 | **+7.83** | −0.17 | RH 60 → **+9.48** |
| `DA_Climate_TemperateWinter` | Fixed | 3 | −10.0 | 0.30 | −6.10 | **−6.77** | −0.67 | RH 80 → **−6.77** (inert: `Fixed`) |
| `DA_Climate_Desert` | Humidity | 28 | −8.0 | 0.00 | −8.00 | **+16.96** | +24.96 | RH 20 → **+9.12** |
| `DA_Climate_Indoor` | Fixed | 21 | +21.0 | 0.00 | +21.00 | **+21.00** | 0.00 | RH 45 → **+21.00** (inert: `Fixed`) |
| `DA_Climate_Banded_S11` | Humidity | 20 | −10.0 | 0.00 | −10.00 | **+4.89** | +14.89 | RH 50 → **+4.89** (unmoved — see below) |
| `DA_Climate_Valley_Warm` | Humidity | 22 | +8.0 | 0.00 | +8.00 | **+7.83** | −0.17 | RH 60 → **+9.48** |
| `DA_Climate_Peak_Cold` | Humidity | 22 | +8.0 | 0.00 | +8.00 | **+7.83** | −0.17 | RH 60 → **+9.48** |

(Columns 1–8 are this ADR as shipped, all at RH 50. The ninth is the humidity the presets now
author. **The OWNER's call was the WHAT** — that presets should author a humidity at all, and
that `Desert` was the one to fix first, both decided 2026-09-21, closing the `DEBT` below.
**The VALUES and their derivations are the SESSION's**, and they are not one kind of number:
three are station climatology, `TemperateSummer`'s 60 % is a judgement placed between two
station families, and `Indoor`'s 45 % is a design guideline rather than a climate at all. Each
is argued at its own `Ref:` in `ThermalClimatePresets.h`, and the set is fenced by
`RealisticSensors.Thermal.Sky.PresetHumidity`.)

**NO ASSET WAS EDITED, and that was established by reading, not assumed.** All seven `.uasset`
packages were read directly before anything was changed: **not one serialises `Humidity_pct`** —
the property name does not appear in any of their name tables — so every one of them takes its
class default at load and a CONSTRUCTOR change reaches all seven. (The same delta-serialisation
fact decision 3 relied on for `ClearSkyModel`, now measured for a second property. The one
counter-example in the directory is `DA_Climate_TemperateWinter`, which DOES serialise
`ClearSkyModel` — because it was deliberately edited.) The reading also settled which class each
asset is, which is the whole of the last three rows: `Valley_Warm` and `Peak_Cold` are instances
of the **TemperateSummer preset class** (they serialise only `bPinAirTemperature` +
`AirTemperaturePin_C`), so they inherit its 60 % with no edit; `Banded_S11` is a
**`UBandedClimateProfile`** — the plain base — so it keeps the neutral 50 % on purpose. Moving the
BASE default would move every from-scratch profile in every consuming project at once, which is
the opposite of what authoring humidity per preset is for; and S11 evaluates its BANDS, which are
the two TemperateSummer instances above.

Three readings this table forces, none of which were visible before it was written out:

- **`TemperateSummer` barely moved AT ITS MEAN — and that is not the same as "barely moved".**
  −0.17 °C at 22 °C air, because 8.0 was itself computed at that mean. What changed is that it
  now SWINGS: 14.6 at the 26.5 °C afternoon peak, 1.3 at the 17.5 °C trough. A table of means
  hides the entire effect of decision 1; this row is here so nobody reads the small number as a
  small change.
- **`Desert` is the one to look at: +24.96 °C.** It authored −8 (a very dry sky) while leaving
  `Humidity_pct` at the field default of 50, and the formula takes the humidity at its word. The
  authored −8 and the authored 50 % contradict each other, and before this ADR the contradiction
  was invisible because nothing read the humidity for the sky. At RH 20 — an actual desert — the
  formula gives +9.12 — an **18.9 K** depression instead of 11.0, and much nearer what −8 was
  reaching for. ~~`DEBT:`~~ **DONE (2026-09-21, the owner's content call, the round after):**
  `UThermalClimateProfile_Desert::Humidity_pct` **20**, and every other preset authors its own
  too — TemperateSummer 60, TemperateWinter 80, Overcast 80, Indoor 45. Desert's mean clear sky
  goes **+16.96 → +9.12 °C** (−7.84), which is the number this bullet predicted, reached by the
  route it named. It was deliberately held back one round so that making humidity load-bearing
  and changing the humidity would not be confounded, and it is worth recording that the wait cost
  nothing: `DA_Climate_Desert` is used by no stage, so nothing measures it either way — which is
  also why the contradiction went unnoticed for so long. Each value is a 24-hour mean RH computed
  from NOAA/NCEI *U.S. Hourly Climate Normals 1981–2010* dew points at a named station (Indoor
  from EPA's indoor guidance instead — a conditioned room is a designed humidity, not a climate);
  the derivations are the `Ref:` comments in `ThermalClimatePresets.h` and the fence is
  `RealisticSensors.Thermal.Sky.PresetHumidity`. The REMAINING debt is one level up and is not
  this one: an RH is not the conserved quantity, a dew point is — `TODO(model):` at the same site.
- **`Banded_S11`'s own base fields move 14.89 °C**, but S11 pins air per band at runtime (+15
  valley / −10 peak), so the mean-air column is not what that stage evaluates — its bands are
  `Valley_Warm` and `Peak_Cold`, and the pinned air is what reaches the formula. S11 is green in
  both modes throughout.

`Indoor` is unchanged by construction: `Fixed`, cloud 0, so the cloud term is the identity and its
authored 21.0 comes back exactly. `TemperateWinter` is `Fixed` and still moved −0.67, because it
carries cloud 0.3 and the two models shape the cloud term differently — see "`Fixed` fixes the
CLEAR sky, not the sky" above. Read against its AUTHORED −10 the gap looks like +3.23; that is the
cloud lerp it always had, not anything this ADR did, which is why the table carries both columns.

**Where the limits are marked in code** (`DEBT:` at the site, per the project's marker rule):
the broadband-vs-in-band reflected sky at `UThermalSensor::ComputeTemperatureField`'s
`SkyEndpoint`; the single cloud-base height and the missing validation of this clear-sky/cloud
pairing at `RS::Thermal::CloudBaseFactor`; the constant-RH-instead-of-dew-point at
`ResolveSky`'s humidity branch and at `UThermalClimateProfile::Humidity_pct`; the missing
pressure term at `ClearSkyEmissivity`.

**Blast radius, measured rather than argued** — see the staircase and M1 numbers recorded with
this change. The one unit-level figure worth stating here: RS's own ground-seed regression
(`RealisticSensors.Thermal.Ground.SeedIsPathFree`) moved its independently-computed 24-hour mean
from 27.269 to 27.360 °C. The 24-hour MEAN sky barely moved (8.00 → 7.95 °C on that fixture);
what moved the seed is that the sky now CORRELATES with the air, warm in the warm hours and cold
in the cold ones. That band was re-derived from the new physics, not widened.

## Considered options

- **Berdahl & Martin's dew-point form** — the building-simulation standard (TRNSYS), with a diurnal
  and a pressure term; within the error band of decision 1's form and needs the same inputs. Not
  chosen because its coefficients could only be checked second-hand; decision 1's were read in the
  paper. Recorded as the drop-in alternative.
- **Swinbank on live air** — the smallest change from today (same formula, live input); rejected on
  accuracy (above).
- **Per-profile opt-in, default `Fixed`** — the conservative route; rejected under the owner's
  direction: no other consumer of thermal exists yet, so the default is changed while it is cheap.
- **Day and night coefficient sets** — marginally better fits, a step at sunrise; rejected.

## Appendix — derivation and worked tables (folded from the research note, 2026-11-02)

Copied verbatim from the research note "Clear-sky effective sky temperature and its cloud correction — research
note" (2026-09-21), which is kept in the archive and is not in the public repository. It holds the note's §0 (the
access ledger), §1 (definitions), §2 (Berdahl & Martin clear sky), §3 (cloud corrections, §3.1–3.3), §4 (the
classical clear-sky models and their ranking), §5 (dew point and vapour pressure), §6 (the worked table), §7 (the
note's recommendation, which this ADR's decisions replace where they differ) and its References, under their own
section numbers, so "note §N" above or in the code is §N here; its headings are one level deeper. Left out: "What
would change these conclusions". "Mine" and "MY" in the text are the note's author's.

### 0. Access ledger — what was actually opened

| Source | Access | Used for |
|---|---|---|
| Li, Jiang & Coimbra 2017, Solar Energy 144, 40–48 | **Opened in full** (author-hosted PDF, text-extracted) | Eqs. 5–6 (Magnus), Table 5 (original coefficients of every older model), Table 6 (errors, recalibrated coefficients), Eqs. 22a–c, 23, 26, Tables 7–8 |
| Zhang, McDowell & Kummert 2017, Proc. Building Simulation 2017 (IBPSA), paper 569, pp. 2093–2102 | **Opened in full** (IBPSA PDF, text-extracted) | Martin–Berdahl Eqs. 7–18 as restated, Clark–Allen Eqs. 19–21, TRNSYS / ESP-r variants, SURFRAD all-sky error Table 1 |
| TRNSYS 17 Mathematical Reference (vol. 4), MIT-hosted PDF | **Opened** §4.10.11 Type 69 (pp. 4-326–327) and §5.14.1 Type 15 sky temperature (p. 4-473) only | Eqs. 4.10.11-3, -4 and 5.14.1-1…-4 |
| EnergyPlus 24.1 Engineering Reference, "Climate Calculations → Sky Radiation Modeling" (Big Ladder mirror) | **Opened** (HTML, equations read from the TeX source) | The four clear-sky options, cloud polynomial, `T_sky` definition |
| Martin & Berdahl 1984, Solar Energy 33(3/4), 321–336 | **Abstract only** (OSTI ETDEWEB record). ScienceDirect paywalled | Bibliographic details, abstract. Every equation attributed to it is via Zhang et al. and TRNSYS: **UNVERIFIED-AGAINST-PRIMARY** |
| Berdahl & Martin 1984, Solar Energy 32(5), 663–664 | **Not accessed** | Coefficients via three independent secondaries (Li Table 5, Zhang Eq. 7, TRNSYS Eq. 5.14.1-1), all agreeing: **UNVERIFIED-AGAINST-PRIMARY** |
| Berdahl 2021, J. Photonics for Energy 11(4) 042106 (retrospective by the primary author) | **Attempted, not obtained** (SPIE returned an empty page) | Nothing. Named because it is the best next source |
| Berdahl & Fromberg 1982; Clark & Allen 1978; Walton 1983; Brunt 1932; Swinbank 1963; Idso & Jackson 1969; Brutsaert 1975; Idso 1981; Prata 1996; Crawford & Duchon 1999 | **Not accessed** | Formulas and original coefficients only as tabulated by Li et al. Table 5 / Eq. 23, or Zhang et al., or EnergyPlus |
| Alduchov & Eskridge 1996, J. Appl. Meteor. 35, 601–609 | **Not accessed** (OSTI record page only; no coefficients on it) | Constants via Li et al. Eqs. 5–6: **UNVERIFIED-AGAINST-PRIMARY** |
| Lawrence 2005, BAMS 86, 225–233 | **Not accessed** (AMS returned 403) | Pointer only; no number below comes from it |
| An arXiv version of Li et al. 2017 | **Not found** (the id I tried was an unrelated paper) | — |

PDF text extraction dropped every minus sign in Li et al.'s tables and in Prata's / Idso–Jackson's
exponents. Signs of MBE values below are therefore marked "sign lost"; the exponent signs were restored
by me from the requirement that ε < 1 and are flagged where used.

Correction to the 09-20 note §6: the formula table in Li et al. is **Table 5**, not Table 1 (Table 1 is
the station list), and the journal is Solar Energy, not Renewable Energy.

### 1. Definitions (VERIFIED in EnergyPlus, TRNSYS, Li et al.)

`L↓ = ε_sky·σ·T_a⁴` and `L↓ = σ·T_sky⁴`, so **`T_sky = ε_sky^(1/4)·T_a`, both in kelvin**
(TRNSYS Eq. 4.10.11-4; EnergyPlus `T_sky = (IR_H/σ)^0.25 − 273.15`; Li Eq. 3). `T_a` is screen-level
dry-bulb. ε_sky is a fitted "fictitious quantity" (EnergyPlus's words), broadband 4–100 µm,
hemispherical, for a horizontal upward-facing surface. It is not a band (8–14 µm) or a directional
quantity — see the caveat in §7.

### 2. Berdahl & Martin clear sky, with diurnal and pressure terms — UNVERIFIED-AGAINST-PRIMARY

As restated by Zhang et al. Eqs. 7–10 and TRNSYS Eqs. 5.14.1-1…-3 (the two agree on every coefficient):

```
ε_m     = 0.711 + 0.56·(T_dp/100) + 0.73·(T_dp/100)²      T_dp dew point [°C]
ε_h     = 0.013·cos(2π·t/24)                              t hour of day [h]
ε_e     = 0.00012·(P − 1000)                              P station pressure [mbar = hPa]
ε_clear = ε_m + ε_h + ε_e
```

- **Units of T_dp: °C** — stated by Zhang et al. ("dew point temperature (°C)"), Li Table 5, and
  EnergyPlus ("in °C for Martin & Berdahl"). VERIFIED across three secondaries.
- **ε_m is a MONTHLY-AVERAGE correlation.** Zhang et al.: fitted on monthly mean emissivity against
  monthly mean dew point, range **−13 °C to +24 °C**, six US cities (Martin & Berdahl abstract: Tucson,
  San Antonio, Gaithersburg, St. Louis, West Palm Beach, Boulder City; ~50 000 half-hourly observations,
  1979–80). The ε_h term is what turns it into an hourly estimate.
- **Definition of t.** Zhang: "t is the hour of the day". TRNSYS Type 15: `MOD(time, 24)` with time the
  hour of the year; Type 69: "the hour of the day". So **t = 0 at midnight** and the cosine makes the sky
  most emissive at midnight, least at noon, peak-to-peak 0.026. Whether the primary says solar or clock
  time was NOT verified. Direction agrees with Li et al. §4.2.3 (night sky more emissive than day by
  ≈ 0.035 at equal P_w, attributed to the nocturnal surface inversion).
- **Pressure term.** P in millibars (Zhang; TRNSYS: "millibars, the pressure units for which the equation
  was developed"). At 1500 m (≈ 845 hPa) it is −0.019, about −1.7 K in T_sky — not negligible for an
  elevated site. A profile without pressure should take P from the barometric formula (as Type 69 does).
- Attribution is muddled in the secondaries: Zhang et al. and TRNSYS cite all three terms to Martin &
  Berdahl 1984; the quadratic is Berdahl & Martin 1984 (Li Table 5). Which paper first printed ε_h and
  ε_e (Berdahl & Fromberg 1982 is the other candidate) is **unknown to me**.
- TRNSYS Type 69 prints the linear coefficient as `0.005·T_sat` where Type 15 and everyone else has
  `0.56/100 = 0.0056`. Looks like a truncation in that manual page. Do not copy Type 69's line.

### 3. Cloud corrections

#### 3.1 Martin & Berdahl 1984 — UNVERIFIED-AGAINST-PRIMARY (Zhang et al. Eqs. 11–18)

```
ε_sky = ε_clear + (1 − ε_clear)·C          C = n·ε_c·Γ          Γ = exp(−h/h0),  h0 = 8.2 km
```

`n` fractional sky cover [0..1]; `ε_c` cloud emissivity; `h` cloud-base height [km]; Γ is the cloud-base
temperature factor, derived by assuming a fixed 5.6 °C/km lapse rate (Zhang quotes the primary: lapse
rates in the first kilometre run 3.5 °C/km mid-latitude winter to 6.5 °C/km US standard). Layers
superpose: `C = n_thin·ε_thin·Γ(h_thin) + n_opaque·ε_opaque·Γ(h_opaque)`, suggested constants
ε_thin = 0.4, ε_opaque = 1.0, h_thin = 8 km, h_opaque = 2 km, `n_thin = n_total − n_opaque`. All-opaque
reduces to **`C = 0.784·n`** (mine, checked: exp(−2/8.2) = 0.7836).

Properties (mine): bounded by 1 for any input, monotone in n, exactly clear at n = 0, and an overcast low
deck tends to air temperature — the right limit.

#### 3.2 Variants in building simulation (VERIFIED in the named manuals)

| Tool | Clear sky | Cloud | Source |
|---|---|---|---|
| TRNSYS Type 15 | B&M + ε_h + ε_e | `ε = ε0 + (1 − ε0)·f_cloud·ε_cloud`; Zhang et al. report the implemented constant as `C = 0.9·n_opaque`, "origin unclear" | TRNSYS 17 Eqs. 5.14.1-1…-4; Zhang Eq. 22 |
| TRNSYS Type 69 | same (with the 0.005 slip) | `T_sky = T_amb·(ε0 + 0.8·(1 − ε0)·C_cover)^0.25` | TRNSYS 17 Eq. 4.10.11-4 |
| ESP-r default | B&M + ε_h + ε_e | `C = n·exp(−3/8.2) = 0.694·n` | Zhang Eqs. 25–27 (ESP-r itself not opened) |
| EnergyPlus default | Clark & Allen 1978: `0.787 + 0.764·ln(T_dp/273)`, **T_dp in K** | `ε = ε_clear·(1 + 0.0224N − 0.0035N² + 0.00028N³)`, **N opaque sky cover in tenths (0–10)** | EnergyPlus 24.1 Eng. Ref. |

EnergyPlus attributes the polynomial to Walton (1983); Zhang et al. attribute it to Clark & Allen. Neither
primary opened. Clark & Allen: one year at San Antonio TX, dew point −20…+25 °C, reported standard error
10 W m⁻² (Zhang). EnergyPlus's three optional clear-sky models are Li et al.'s RECALIBRATED coefficients
(`0.758 + 0.521(T_dp/100) + 0.625(T_dp/100)²`; Brunt `0.618 + 0.056·sqrt(P_wv)`; Idso
`0.685 + 3.2e-5·P_wv·exp(1699/T_db)`), not the originals — check which one a colleague means.

**Defect in the multiplicative polynomial (mine).** At N = 10 the factor is 1.154, so ε > 1 whenever
`ε_clear > 0.8666` — reached by Clark–Allen at T_dp ≳ 30 °C, and by the Li-calibrated options at ordinary
humid-summer values (26.35 °C / RH 50 % gives 0.850; RH 60 % passes it). It also gives an overcast sky
12.2 °C at air 18.1 °C where the additive forms give 15–17 °C. Multiplicative-in-ε is the wrong shape:
cloud fills the window (1 − ε_clear), it does not scale the vapour emission.

#### 3.3 Li et al. 2017 all-sky model (VERIFIED, Eq. 26b and Table 8)

`L↓ = L_c·(1 − c1·CF^c2) + c3·σT_a⁴·CF^c4·φ^c5`, all-day calibration c = (0.78, 1, 0.38, 0.95, 0.17),
RMSE 20.91 W m⁻², rRMSE 6.47 % (Crawford & Duchon 1999 original `L_c(1 − CF) + CF·σT_a⁴`: 22.38 W m⁻²,
6.93 %). φ is RH; the paper defines φ in % at Eq. 4, and only % gives a sensible overcast limit (mine:
with φ as a fraction an overcast sky would come out COLDER than clear). CF there is ASOS cloud fraction,
which does not see cloud above ~3.7 km.

### 4. The classical clear-sky models and their ranking

Formulas with ORIGINAL coefficients as tabulated by Li et al. Table 5 (originals not opened). `P_w` [hPa],
`T_a` [K], `T_dp` [°C]. Errors are Li et al. Table 6, validation year 2013, seven SURFRAD stations,
clear-sky periods only (N = 14 052 all-day).

| Model | ε_clear | Original RMSE W m⁻² / rRMSE | Recalibrated coefficients → RMSE / rRMSE |
|---|---|---|---|
| Brunt 1932 | `0.52 + 0.065·sqrt(P_w)` | 32.24 / 10.64 % | 0.618, 0.056 → 13.24 / 4.37 % |
| Swinbank 1963 | `9.365e-6·T_a²` | 30.30 / 10.0 % | 9.169e-6 → 29.45 / **9.72 %** |
| Idso & Jackson 1969 | `1 − 0.261·exp(−7.77e-4·(273 − T_a)²)` (signs restored by me) | 30.51 / 10.07 % | 0.242, 1.8e-4 → 25.81 / **8.52 %** |
| Brutsaert 1975 | `1.24·(P_w/T_a)^(1/7)` | 23.69 / 7.82 % | 1.168, 1/9 → 13.54 / 4.47 % |
| Idso 1981 | `0.70 + 5.95e-5·P_w·exp(1500/T_a)` | 14.03 / 4.63 % | 0.685, 3.2e-5, 1699 → 13.18 / 4.35 % |
| Berdahl & Fromberg 1982 (day) | `0.727 + 0.0060·T_dp` | 20.06 / 6.62 % | 0.764, 5.54e-3 → 13.57 / 4.48 % |
| Berdahl & Martin 1984 | `0.711 + 0.56(T_dp/100) + 0.73(T_dp/100)²` | 22.42 / 7.40 % | 0.758, 0.521, 0.625 → 13.24 / 4.37 % |
| Prata 1996 | `1 − (1 + w)·exp(−sqrt(1.2 + 3w))`, `w = 46.5·P_w/T_a` [g cm⁻²] (signs restored by me) | 15.00 / 4.95 % | 1.02, 3.25, 52.7 → 13.15 / 4.34 % |

Li et al. Brunt-type sets (Eqs. 22a–c): **day `0.598 + 0.057·sqrt(P_w)`; night
`0.633 + 0.057·sqrt(P_w)`; all-day `0.618 + 0.056·sqrt(P_w)`.** Table 7 (RMSE W m⁻² / rRMSE): day set on
day data 8.54 / 2.77 %; night set on night data 14.57 / 4.89 %; all-day set 9.86 / 3.2 % by day,
15.85 / 5.33 % by night, 13.25 / 4.37 % overall. All-day-set bias magnitudes: 4.98 by day, 6.68 by night
(sign lost; by construction it should read high by day and low by night).

Reading (cited, Li §4.2 and conclusions):
- **Temperature-only models are clearly worse and recalibration does not rescue them.** Swinbank stays at
  9.7 %, Idso–Jackson 8.5 %, against ≈ 4.4 % for everything that sees humidity. Zhang et al. say the same
  of the Swinbank approach, citing Wang & Liang 2009 and Flerchinger et al. 2009 (not opened).
- After recalibration every humidity-aware form collapses to the same accuracy (4.12–4.56 %); Li et al.
  show several are algebraically near-equivalent over the data range and recommend Brunt for having two
  coefficients and one variable.
- With ORIGINAL coefficients the ranking is Idso 1981 (4.63 %) ≈ Prata (4.95 %) < Berdahl & Fromberg
  (6.62 %) < Berdahl & Martin (7.40 %) < Brutsaert (7.82 %) < Swinbank ≈ Idso–Jackson ≈ Brunt (10–10.6 %).
  Original B&M and original Brunt both read LOW against SURFRAD (bias 18 and 30 W m⁻², sign lost but
  fixed by §5: both are the cold end of the table). Zhang et al. independently find the Martin–Berdahl
  tools under-predict L↓ (TRNSYS MBE −3.1, ESP-r −9.5 W m⁻² all sets; −13 and −17 at Boulder).

Is Swinbank defensible? **Only as a fallback when humidity is genuinely unknown** (mine). This simulator
has RH per profile, so no. Its failure is specific and large: see the desert row below.

### 5. Dew point and vapour pressure — UNVERIFIED-AGAINST-PRIMARY (Li et al. Eqs. 5–6, citing Alduchov & Eskridge 1996)

```
P_w  = 6.1094·(RH/100)·exp(17.625·T/(T + 243.04))          [hPa],  T air temperature [°C], RH [%]
T_dp = 243.04·ln(P_w/6.1094) / (17.625 − ln(P_w/6.1094))    [°C]
```

Li writes it in Pa (610.94) and kelvin (`T_a − 30.11` = `T + 243.04`); the two are identical. This is
saturation over WATER; below 0 °C the "dew point" is a frost-point-free convention, which is also what
the regressions above were fitted with. Accuracy figure and validity range of the Magnus fit were not
read from the primary; Lawrence 2005 (BAMS) is the usual citation for the same constants — not opened.

### 6. Worked table — MY calculation (throwaway script, not committed)

Magnus as §5. Each cell: ε / T_sky °C / depression `T_air − T_sky` K. Original coefficients unless the
column says Li. B&M here is ε_m alone (no diurnal, P = 1000). "Li day/night" are Eqs. 22a/22b.

| Case (P_w hPa, T_dp °C) | Brunt 32 | Swinbank 63 | Brutsaert 75 | Idso 81 | B&M 84 | Prata 96 | Clark–Allen 78 | **Li all-day** | Li day / night |
|---|---|---|---|---|---|---|---|---|---|
| 26.35 °C, 50 % (17.13, 15.1) | .789 / 9.1 / 17.2 | .840 / 13.6 / 12.8 | .824 / 12.2 / 14.2 | .853 / 14.6 / 11.7 | .812 / 11.2 / 15.2 | .823 / 12.1 / 14.2 | .829 / 12.6 / 13.8 | **.850 / 14.4 / 11.9** | 13.1 / 16.0 |
| 18.10 °C, 50 % (10.36, 7.5) | .729 / −4.0 / 22.1 | .794 / 1.8 / 16.3 | .770 / −0.3 / 18.4 | .806 / 2.8 / 15.3 | .757 / −1.5 / 19.6 | .778 / 0.4 / 17.7 | .808 / 3.0 / 15.1 | **.798 / 2.1 / 16.0** | 0.7 / 3.7 |
| 18.10 °C, 80 % (16.58, 14.6) | .785 / 1.0 / 17.1 | .794 / 1.8 / 16.3 | .823 / 4.3 / 13.8 | .870 / 8.1 / 10.0 | .808 / 3.0 / 15.1 | .823 / 4.2 / 13.9 | .827 / 4.6 / 13.5 | **.846 / 6.2 / 11.9** | 4.9 / 7.7 |
| 35 °C, 20 % (11.24, 8.7) | .738 / 12.4 / 22.6 | **.889 / 26.1 / 8.9** | .773 / 15.8 / 19.2 | .787 / 17.1 / 17.9 | .765 / 15.1 / 19.9 | .780 / 16.5 / 18.5 | .811 / 19.3 / 15.7 | **.806 / 18.8 / 16.2** | 17.3 / 20.4 |
| 5 °C, 70 % (6.10, 0.0) | .681 / −20.5 / 25.5 | .725 / −16.5 / 21.5 | .719 / −17.1 / 22.1 | .780 / −11.8 / 16.8 | .711 / −17.7 / 22.7 | .744 / −14.9 / 19.9 | .787 / −11.1 / 16.1 | **.756 / −13.8 / 18.8** | −15.3 / −12.3 |
| −10 °C, 60 % (1.72, −16.3) | .605 / −41.0 / 31.0 | .649 / −37.0 / 27.0 | .604 / −41.1 / 31.1 | .731 / −29.9 / 19.9 | .639 / −37.9 / 27.9 | .695 / −32.9 / 22.9 | .740 / −29.0 / 19.0 | **.691 / −33.2 / 23.2** | −34.8 / −31.8 |

Flags (mine):
- **Swinbank / Idso–Jackson are humidity-blind.** Desert day: depression 8–9 K where every humidity-aware
  model says 16–23 K — the sky comes out ~8 K too warm exactly where clear-sky cooling matters most. At
  18.1 °C they cannot tell RH 50 % from 80 % (a 4–5 K difference in the others).
- **B&M quadratic leaves its range at the −10 °C case** (T_dp −16.3 °C < −13 °C) and has a MINIMUM at
  `T_dp = −38.4 °C` (−41.7 °C for Li's coefficients); below that, drier air reads as a warmer sky. Clamp
  T_dp or do not use it for arctic profiles.
- **Clark–Allen is fitted to −20…+25 °C dew point** and, being logarithmic, is the warmest model in cold
  dry air (with Idso 1981). Idso's `exp(1500/T_a)` grows as it gets colder; it is the warm outlier at
  −10 °C and at 80 % RH.
- **Brutsaert → 0 as P_w → 0** and original Brunt is the cold outlier everywhere (SURFRAD bias ≈ 30 W m⁻²).
- The Brunt form itself is benign out of range: floor 0.618 at P_w = 0; exceeds 1 only at
  P_w > 46.5 hPa (35 °C at RH > 83 %) — clamp ε ≤ 1 anyway.
- Spread across the humidity-aware ORIGINAL models is 5–12 K in T_sky; the two recalibrated forms I
  computed (Li Brunt, Li B&M) agree to 0.2 K in all six cases. Coefficients matter more than form.
- The 09-20 note's fixed `T_sky = 8 °C` is ε = 0.777 at 26.35 °C: 6.4 K colder than the recommended
  model at the 26.35 °C point and 5.9 K WARMER at 18.10 °C / RH 50 %. That note's reading stands.

Cloud blend at 18.10 °C / RH 50 %, Li all-day clear sky (ε = 0.798, 2.1 °C) — ε / T_sky °C, mine:

| n | M&B `0.784n` | TRNSYS-15 `0.9n` | Type 69 `0.8n` | EnergyPlus polynomial | Crawford–Duchon | Li Eq. 26b |
|---|---|---|---|---|---|---|
| 0.25 | .838 / 5.5 | .844 / 6.0 | .839 / 5.6 | .829 / 4.8 | .849 / 6.4 | .841 / 5.7 |
| 0.50 | .877 / 8.7 | .889 / 9.7 | .879 / 8.9 | .846 / 6.2 | .899 / 10.5 | .869 / 8.1 |
| 0.75 | .917 / 11.8 | .934 / 13.2 | .919 / 12.0 | .870 / 8.1 | .950 / 14.4 | .894 / 10.0 |
| 1.00 | .956 / 14.9 | .980 / 16.6 | .960 / 15.1 | .921 / 12.2 | 1.000 / 18.1 | .915 / 11.7 |

Li Eq. 26b depends on RH through `φ^0.17`: at 35 °C / RH 20 % a full overcast gives ε = 0.810 against a
clear 0.806 — essentially no cloud effect. That may be true of high desert cloud decks seen by ASOS, but
it is a surprising response to a user-facing "cloud cover = 1" slider.

### 7. Recommendation (MINE)

**Default.**

```
P_w     = 6.1094·(RH/100)·exp(17.625·T_c/(T_c + 243.04))        [hPa]   T_c air temp [°C], RH [%]
ε_clear = 0.618 + 0.056·sqrt(P_w)                                        Li et al. 2017 Eq. 22c
ε_sky   = ε_clear + (1 − ε_clear)·n·ε_c·exp(−h/8.2)     n∈[0,1], ε_c = 1, h = 2 km  →  0.784·n
ε_sky   = min(ε_sky, 1)
T_sky   = ε_sky^(1/4)·T_air                                              [K]
```

Why this one:
1. It uses exactly the inputs a profile has; P_w follows the diurnal air-temperature curve at constant RH,
   so ε breathes through the day without a separate term. (Constant RH with a swinging T_air overstates
   the daytime P_w swing — real RH falls in the afternoon. That is a property of the profile, not of the
   sky model; a profile that carried a dew point instead would be better.)
2. **Known error (cited):** clear sky RMSE 13.25 W m⁻², rRMSE 4.37 %, bias < 1 W m⁻² over seven US
   climates (98–1689 m, annual means 7–19 °C, RH 27–72 %). In T_sky terms (mine, `ΔT = ΔL/(4σT_sky³)`):
   ≈ 2.4 K at 35 °C, 2.8 K at 18 °C, 3.8 K at −10 °C. By day it is better (3.2 %), by night worse (5.33 %).
3. **Continuity.** One coefficient set for 24 h, so nothing steps at sunrise. The day/night sets 22a/22b
   are more accurate within their own half but switching between them is a 0.035 jump in ε =
   **3.0 K in T_sky / 14 W m⁻²** at 18 °C (mine) at the instant the sun crosses the horizon — a visible
   artefact in a thermal time-lapse. Do not switch.
4. It is already an option in EnergyPlus ("Brunt"), which gives an independent implementation to
   cross-check numbers against.
5. It fixes the cold bias of the original B&M / Brunt coefficients without the B&M quadratic's
   low-dew-point turn-over.

**Clouds.** The Martin–Berdahl additive form, because it is bounded, monotone, tends to air temperature
under low overcast, and exposes the one physically meaningful knob (cloud-base height: `h = 2 km` low
deck → 0.784, `h = 8 km` thin cirrus with ε_c = 0.4 → 0.15). **Known error:** no source validates THIS
pairing (Li clear sky + M&B clouds). Nearest anchors: the M&B-based tools score 24–25 W m⁻² RMSE / ≈ 8 %
all-sky hourly against SURFRAD with hourly max errors over 100 W m⁻² (Zhang Table 1); Li's own all-sky
fit reaches 20.9 W m⁻² / 6.47 %. Expect ≈ 20–25 W m⁻² (4–6 K) under cloud; cloud-base height, which the
profile does not know, dominates that.

**Optional, off by default (mine, unvalidated in combination):** add B&M's `+0.013·cos(2π·t/24)`, t hours
from local midnight, and `+0.00012·(P − 1000)` when station pressure is known. The cosine is smooth, its
sign matches Li's day/night finding, and its amplitude is about half of what Li's 0.035 gap implies, so it
under- rather than over-corrects. Li's coefficients were fitted across 98–1689 m with no pressure term,
so part of the elevation effect is already inside them; adding ε_e on top may double-count.

**What to override it with.** A measured downwelling long-wave `L↓` (pyrgeometer) →
`T_sky = (L↓/σ)^(1/4)`; or reanalysis/forecast surface downward thermal radiation (ERA5 `strd`, not
consulted here). A measured dew point beats RH × Magnus. A radiosonde + MODTRAN/libRadtran run beats all
of it and is the only route to a BAND or ANGULAR sky radiance.

**Biggest caveat (mine).** ε_sky here is broadband and hemispherical. A thermal camera sees 8–14 µm — the
atmospheric window, where the clear sky is far more transparent than broadband ε suggests and where
radiance rises steeply toward the horizon. Using this T_sky for the surface ENERGY BALANCE is what it was
fitted for. Using the same number as the in-band radiance REFLECTED by a low-emissivity surface, or
rendered as the sky background, overstates zenith sky radiance (in-band zenith sky is much colder than
broadband T_sky) and ignores the zenith-angle gradient. Idso 1981 gives an 8–14 µm companion equation
(title only seen); Berdahl's spectral/angular measurements are the other lead. Neither was opened.

### References

Opened:
- Li, M., Jiang, Y., Coimbra, C. F. M. (2017). On the determination of atmospheric longwave irradiance under all-sky conditions. *Solar Energy* 144, 40–48. doi:10.1016/j.solener.2017.01.006. PDF: https://www.li-realab.info/publication/radiative-model/li-2017/li-2017.pdf
- Zhang, K., McDowell, T. P., Kummert, M. (2017). Sky temperature estimation and measurement for longwave radiation calculation. *Proc. Building Simulation 2017* (15th IBPSA Conf.), 2093–2102. doi:10.26868/25222708.2017.569. https://publications.ibpsa.org/proceedings/bs/2017/papers/BS2017_569.pdf
- Klein, S. A., et al. *TRNSYS 17 — Mathematical Reference* (vol. 4), §4.10.11 Type 69, §5.14.1 Type 15. https://web.mit.edu/parmstr/Public/TRNSYS/04-MathematicalReference.pdf
- US DOE. *EnergyPlus 24.1 Engineering Reference*, Climate Calculations → Sky Radiation Modeling. https://bigladdersoftware.com/epx/docs/24-1/engineering-reference/climate-calculations.html
- Martin, M., Berdahl, P. (1984). Characteristics of infrared sky radiation in the United States. *Solar Energy* 33(3/4), 321–336. **Abstract only**: https://www.osti.gov/etdeweb/biblio/5876149 ; publisher page https://www.sciencedirect.com/science/article/abs/pii/0038092X84901622

Not opened — bibliographic details as given in Li et al.'s or Zhang et al.'s reference lists; DOIs where
given are from my memory and were NOT resolved — check before relying on them:
- Berdahl, P., Martin, M. (1984). Emissivity of clear skies. *Solar Energy* 32(5), 663–664.
- Berdahl, P., Fromberg, R. (1982). The thermal radiance of clear skies. *Solar Energy* 29(4), 299–314.
- Berdahl, P. (2021). Retrospective on the resource for radiative cooling. *J. Photonics for Energy* 11(4), 042106. doi:10.1117/1.JPE.11.042106 (DOI read from the publisher URL).
- Clark, G., Allen, C. (1978). The estimation of atmospheric radiation for clear and cloudy skies. *Proc. 2nd National Passive Solar Conf.* (AS/ISES), 675–678.
- Walton, G. N. (1983). *Thermal Analysis Research Program Reference Manual*. NBSIR 83-2655.
- Brunt, D. (1932). Notes on radiation in the atmosphere. I. *Q. J. R. Meteorol. Soc.* 58(247), 389–420. doi:10.1002/qj.49705824704 (unresolved).
- Swinbank, W. C. (1963). Long-wave radiation from clear skies. *Q. J. R. Meteorol. Soc.* 89(381), 339–348. doi:10.1002/qj.49708938105 (unresolved).
- Idso, S. B., Jackson, R. D. (1969). Thermal radiation from the atmosphere. *J. Geophys. Res.* 74.
- Brutsaert, W. (1975). On a derivable formula for long-wave radiation from clear skies. *Water Resour. Res.* 11(5), 742–744. doi:10.1029/WR011i005p00742 (unresolved).
- Idso, S. B. (1981). A set of equations for full spectrum and 8- to 14-µm and 10.5- to 12.5-µm thermal radiation from cloudless skies. *Water Resour. Res.* 17(2), 295–304. doi:10.1029/WR017i002p00295 (unresolved).
- Prata, A. J. (1996). A new long-wave formula for estimating downward clear-sky radiation at the surface. *Q. J. R. Meteorol. Soc.* 122(533), 1127–1151. doi:10.1002/qj.49712253306 (unresolved).
- Crawford, T. M., Duchon, C. E. (1999). An improved parameterization for estimating effective atmospheric emissivity for use in calculating daytime downwelling longwave radiation. *J. Appl. Meteorol.* 38(4), 474–480.
- Alduchov, O. A., Eskridge, R. E. (1996). Improved Magnus form approximation of saturation vapor pressure. *J. Appl. Meteorol.* 35(4), 601–609. doi:10.1175/1520-0450(1996)035<0601:IMFAOS>2.0.CO;2 (DOI as returned by a search result).
- Lawrence, M. G. (2005). The relationship between relative humidity and the dewpoint temperature in moist air. *Bull. Amer. Meteor. Soc.* 86(2), 225–233. doi:10.1175/BAMS-86-2-225 (unresolved).
- Wang & Liang 2009; Flerchinger et al. 2009 — cited by Zhang et al. only; not opened.
