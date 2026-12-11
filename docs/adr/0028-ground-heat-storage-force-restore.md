# 0028 — The landscape level stores heat in the ground beneath it (force-restore)

> **Status (2026-09-20): Accepted on the session's recommendation — the owner delegated the call
> ("start it. then, if you are confident, continue with the implementation"), and may overturn any
> decision below; the ones most likely to be argued with are marked DELEGATED.** Amends ADR-0026
> (the level model: a landscape level gains one slow state and its time constant stops being a
> preset) and leans on ADR-0027 decision 6 (the pattern's gain is the level's own solar rise).
> Evidence and equations: `docs/research/2026-09-20-ground-heat-storage-force-restore.md` (cited;
> what was and was not opened is listed in its §0). Origin: the thermal host project's M1 r2 results
> (`docs/plans/2026-09-20-m1-signature-checklist-results-r2.md`, "The one question left").
> **Correction 2026-11-02:** the research note named above, `2026-09-20-ground-heat-storage-force-restore.md`, is archived and is not in the
> public repository; its derivations and worked tables are this ADR's "Appendix — derivation and worked tables"
> (end of file).
> `<host-evidence>` stands for the thermal host project's evidence folder.

## In plain terms

A thermal level balances against the air, the sky and the sun — and nothing else. Real ground also
trades heat with the soil under it: it banks heat all afternoon and gives it back all night. Without
that, M1's open ground is the coldest thing in the scene at 05:00 (air − 3.2 °C, colder than a parked
car, which is backwards — checklist row B2), and noon ground runs several °C too hot.

The standard cheap model is **force-restore** (Bhumralkar 1975; Deardorff 1978; Dickinson 1988): the
surface gets one extra pull toward a slowly-moving "deep" temperature, and that deep temperature
drifts toward the surface's own daily mean. One new number per landscape (the soil's thermal
inertia), one new state per landscape level.

## Decisions

1. **The landscape level gets a ground conductance toward a deep temperature `T_d`.** In
   `ComputeEquilibrium_C`'s weighted blend the ground is one more weight, exactly as a coupled source
   already is: `WeightedSum += h_g · T_d; WeightTotal += h_g`, with
   `h_g = P · sqrt(ω/2)` [W m⁻² K⁻¹], `ω = 2π / 86400 s`, `P = sqrt(k·ρ·c)` the thermal inertia in
   tiu (J m⁻² K⁻¹ s⁻½). Ref: research note §7.1–7.2 (Dickinson 1988 Eq. 6 rewritten; the
   identification with our balance is the note's own derivation and is marked so there).
   `h_g = 0` is the no-ground model and must reproduce today's numbers bit-for-bit — that is what
   keeps `ThermalEquilibriumGoldenTests.cpp` untouched.

2. **For a level with `P > 0` the time constant is derived, not chosen:** `τ = C_g / H`,
   `C_g = P / sqrt(2ω)` [J m⁻² K⁻¹], `H` = the blend's total weight (so wind and coupled sources
   shorten it, as `TauScale` does today). The `Slow`/`Medium`/`Fast` preset no longer applies to such
   a level, and neither does `TauScale` — `H` already carries the wind, so applying the scale on top
   would count it twice. Keeping a tuned τ while adding `h_g` is the amplitude-only shortcut the note
   rejects (wrong phase: the ground's peak would stay at solar noon). P = 1000 → τ ≈ 61 min at
   H ≈ 22.8. **Measured in-engine on S14 at 14:00, all three from ONE log line**
   (`<host-evidence>\S14_LevelPattern_direct_04bd2d6-ground2.log`, "ADR-0028 ground:"):
   `h_g` 6.0300, dilution 0.73981 and τ **3577.8 s**, which imply `H = h_g/(1 − dilution)` =
   **23.18** and `C_g/H` = 3578. (An earlier draft quoted "H = 22.53, τ = 3565 s" — a pair that
   cannot both be right, since `C_g/22.53` is 3680. They came from two different runs.)

3. **`T_d` is a per-level state, `dT_d/dt = (T − T_d) / τ_d`, `τ_d` = 86 400 s** (the ISBA form).
   Both updates are exponential (`T ← T_eq + (T − T_eq)·exp(−Δt/τ)`, then `T_d` likewise toward the
   new `T`), so the pair is unconditionally stable at the spin-up's 300 s step and at any clock rate.
   A PINNED level holds `T` and lets `T_d` keep relaxing toward the pin.
   - **(2026-09-20, decided by the session in review, under the owner's delegation) ONLY REAL ELAPSED TIME ADVANCES `T_d`.** The
     advance takes an `EThermalDeepAdvance` parameter — not a mode flag, because the intent is
     per call:
     - `Advance` — `Tick` under a running clock, `advance_thermal_seconds`, `DiurnalSpinup`'s
       march. These are hours of the day, so the daily mean moves with them.
     - `Hold` — `SolveSteadyState`, which is a **fictitious-time iteration** toward "the
       equilibrium at this frozen hour". Its `InternalStep_s` is a numerical device. The solve
       RE-SEEDS `T_d` at entry (the seed is hour-free, decision 4) and then holds it while the
       surface converges against it.
       - **A PINNED level is NOT re-seeded** (the session's decision in the 2026-09-20 review, under the owner's delegation). Its `T_d` is
         its own history *under the pin* — it has been relaxing toward the declared value, which
         is what the pin rule above promises and what lets a released 90 °C engine hand back a
         ground that remembers it. The seed would replace that with the UNPINNED no-ground daily
         mean, which is not what that level has been doing. `DiurnalSpinup` skips pinned levels
         already; the two now agree.
       - **A steady-state solve after a spin-up DISCARDS the marched `T_d` of every unpinned
         level, deliberately** — exactly as it discards the marched `T`. Both are "where the
         march happened to leave this level", and a steady-state solve is the request "give me
         this frozen hour's equilibrium", not "continue". A caller who wants the marched ground
         wants the march's own state, and should capture after the spin-up rather than solving
         again.
     **Why it is not optional.** Left advancing through a solve, `T_d` relaxes toward the frozen
     hour's surface; its fixed point is then `T_d == T`, exactly where the ground conductance
     contributes nothing and the whole model cancels itself — and since the convergence gate
     watches only the SURFACE, the answer came out depending on how many iterations the tolerance
     happened to take. Measured on S14 before the fix, 185 iterations × 600 s = 1.28 simulated
     days: `t_deep` 38.63 °C against a 24-hour-mean seed of 27.30, and the landscape level 2.8 °C
     off with it. It is not a corner case: S01, S03–S06, S08, S09, S11 and S14 all run a
     steady-state solve, and `set_time_of_day` re-seeds nothing, so a stage stepping 06:00 →
     08:00 → 12:00 carried each hour's drifted ground into the next.
     Fenced by `RealisticSensors.Thermal.Ground.SteadyStateHoldsDeep`: two solve configurations
     a factor of ~24 apart in iteration count (tol 0.01 / 600 s → 43 iterations; tol 1e-4 / 30 s
     → 1020) must give the same `T` and the same `T_d`, and that `T_d` must BE the seed — which
     is also re-armed to an absurd value before each solve, so deleting the re-seed is red.
     (An earlier draft called these "three orders of fictitious time apart". They are not: the
     two span 7.17 h and 8.50 h of fictitious time, because a smaller step needs proportionally
     more iterations to cover the same ground. The lever is the ITERATION COUNT, which is what
     an accumulating drift would ride.)

4. **`T_d` is SEEDED at the 24-hour mean of the level's own NO-GROUND equilibrium** — 24 hourly
   samples of `ComputeEquilibrium_C` with `h_g = 0`, the air curve evaluated at each hour and the sun
   taken from the RS sun driver's pure `ElevationDegAtHour`, at the **FLAT shape factor
   `sin(elev_h)`** (built by the same shared helper the level's own solar term uses). It is
   path-free (no clock history needed), deterministic, and mutates nothing — so a level created
   under a frozen clock is still fully defined by its creator's cold start (the one-clock rule).
   With no sun driver in the world the solar samples are zero and the seed is the mean no-sun
   equilibrium; that is said in a log line once. Ref: note §7.5 "Initial `T_d` without spin-up"
   (exact for constant coefficients; ours are not quite constant — `DEBT`). `DiurnalSpinup` and
   `ColdStartLevels` re-seed it the same way. DELEGATED.
   - **Each hourly sample is itself iterated to the I017 fixed point** (corrected 2026-09-20 during
     implementation). `ComputeEquilibrium_C` linearises `h_r` about `T_self`, so ONE evaluation per
     hour would make the seed depend on where it was asked from — the exact path dependence I017
     removed for the surface, re-entering through the new state. Each sample starts from that hour's
     AIR temperature (a path-free start) and iterates to 1e-3 °C or 8 passes, the same budget
     `SeedLevelAtEquilibrium` uses. Cost: 24 × up to 8 evaluations per level per cold start.
   - **(2026-09-20, decided by the session in review, under the owner's delegation) THE SEED IS HOUR-FREE: each hourly sample uses the
     FLAT shape factor `sin(elev_h)`**, times that hour's atmospheric factor and the key's α,
     assembled exactly as the level's own solar term is. It does NOT scale the key's CURRENT
     measured `m`. The first cut did — `m · sin(elev_h)/sin(elev_now)` — which divides by the sun's
     elevation AT THE MOMENT OF THE COLD START: at 06:02 `sin(elev_now)` is 0.011, so a sphere's
     seed came out at **252.5 °C against a correct 27.3** (measured, the automation's own sphere
     key), and a relief landscape at ~3×. `T_d` is a daily-mean history; one that depends on the
     hour it was asked for is not one, and every hour-stepping stage would have carried a different
     ground. **`DEBT(physics)` at the line:** the flat sheet is not the measured terrain — S09's
     landscape reads `m = 0.876` against `sin(elev) = 0.940` at noon, so its daily-mean solar share
     is a few per cent high. The proper version is the key's measured `m` at each SAMPLED hour: 24
     pattern-mean traces per seed, or one cached daily table per key rebuilt when the terrain or the
     sun arc changes. Only the landscape consumes `T_d` today, and relief moves its daily mean by a
     few per cent, so the cheap seed stays.
   - **All 24 samples see TODAY'S WEATHER.** `GetEnvironmentAtHour` varies the hour and nothing
     else, so the cloud cover, wind and precipitation active at the probe right now are applied
     to every sampled hour: park a snow cell over the landscape and the next cold start seeds
     `T_d` at the mean of a whole SNOW DAY. Right for a scene that has been under that weather,
     wrong for one the cell reached a minute ago — the model carries no weather history to tell
     them apart. Stated, not changed; a 24-hour weather trace is a bigger thing than this ADR.
     `NOTE:` at the code.
   - **Seeded BEFORE anything reads it.** `ResolveLevelInputs` takes `T_deep_C` as an equilibrium
     input, so the seed is hoisted above the step, not performed inside it: pin → release with no
     advance between would otherwise blend the level toward a 0 °C ground for one step (measured:
     40.41 °C against 39.32). `RegisterLevel` clears `bDeepSeeded` whenever the level-consumed
     material changes — including for a PINNED level, since a pin declares `T_C` and says nothing
     about the ground, and a level CREATED by a pin carries a default material whose 24-hour mean
     is not the real one.
   - The seed is maintained for **every** level, not only those with `P > 0`: the state is
     well-defined for any level (it is that level's own running daily mean), it is on the wire, and
     authoring a ground inertia then costs no spin-up. Only `P > 0` consumes it.

5. **Which keys: the LANDSCAPE level only, `P` from `Config.LandscapeThermal.GroundThermalInertia_tiu`,
   default 1000.** Oke (1987) Table 2.1 puts dry sandy/clay soil at 600–620 and saturated at
   2200–2550; asphalt 1205, dense concrete 1785, stone ~2220 (note §5). 1000 is a dry-to-moist
   mineral soil; it is a DEFAULT, not a measurement of any scene. `0` means "no ground beneath this
   level" and is a physical value, not a compatibility switch. Mesh levels (component, class, type,
   member, actor_override) get no ground term in this ADR: a boulder or a road MESH resting on the
   ground plausibly should, and that is the follow-up, not a reason to guess now. DELEGATED (the
   default-on choice moves every stage's landscape numbers; "most correct over conservative" is the
   project's stated preference).

6. **The pattern's gain is diluted by the same factor the level's solar rise is.** Adding `h_g`
   shrinks the solar rise from `S/(h_c + F·h_r)` to `S/H`. The material pattern must shrink with it
   or the shaded end leaves the no-sun equilibrium again (ADR-0027 decision 6; S14 referees it). ONE
   source: the solver publishes the dilution it used on the level (`W_env / WeightTotal`, which also
   finally accounts for coupled sources), the sensor multiplies `Land_SolarGain_C` by it, and
   `get_thermal_inputs` reports the REALISED solar rise so the referees read what `T_eq` actually
   gained. The seed publishes it too, not only the advance — every stage freezes the clock and
   captures off a cold start, so the seed is the ONLY writer there. So do the PINNED and
   FIXED-TEMPERATURE branches (one report-only equilibrium per held level per advance): the sensor
   scales `Land_SolarGain_C` by the level's dilution whatever branch it took, and a landscape
   pinned from birth would otherwise render its pattern about the 1.0 initialiser.
   - **Which push sites carry it** (settled by reading, 2026-09-20). The LANDSCAPE push, and only
     it. For every other key a `ResolveLevelInputs` builds, the dilution is exactly 1: coupled
     sources resolve to an explicit zero for a level (contract §4) and `P` is 0 on every mesh
     material this ADR ships, so a multiply there would be a no-op with a maintenance cost. A
     `NOTE:` at the pooled/member push says what to do when a mesh key gains a ground term (the
     stated follow-up) — the level already publishes the number, so it is one multiply.
   - A **COMPONENT** whose blend carries coupled sources has the same defect, pre-existing and
     untouched here: its realised rise is diluted and its bound-MID gain is not, so a coupled
     body's shaded face renders below its own no-sun equilibrium. It is left as a precise `DEBT:`
     at the bound push rather than fixed, because the proper version subsumes both it and the
     `LastSolvedSunVisibility` DEBT beside it — push the realised rise (`solar_rise_c`) as the
     gain, which carries the dilution and lags with τ by construction. Unexercised today: S03/S05
     are the only staged coupled sources and neither renders a pattern.

7. **Wire:** `get_thermal_levels` gains `t_deep_c`; `get_thermal_inputs` gains, per level,
   `ground_h_w_per_m2k`, `t_deep_c`, `tau_s` (the τ actually used) and `solar_rise_c` (realised).
   Schema version bumps. No compatibility handling (pre-release).
   - `ground_h_w_per_m2k` / `t_deep_c` are `FThermalEqInputs` FIELDS, so they ride the existing
     "every field, by its C++ name in snake_case" rule and appear on component entries too, at
     their explicit neutral 0 — a component has no ground, and the neutral says so rather than
     being absent. `solar_rise_c` joins `outputs`, beside `t_eq_c`, because it is a property of the
     blend and not of the resolution. `tau_s` was ALREADY a provenance field carrying the inertia
     preset; it now carries what the level actually stepped with (the level publishes it from the
     one place that forms `H`), and `inertia` still reports the authored preset so a reader can see
     that a ground-coupled level does not use it. Schema version `2026-09-20.1` → `2026-09-20.2`
     in `Schema/rs_api.schema.json` and `USensorApiSubsystem::SchemaVersion`.

## What this does NOT fix, and says so

- **The daytime shade deficit is mostly the SKY, not the ground.** The note's worked numbers: with
  `T_d` ≈ 22–24 °C below a 26 °C afternoon air, the ground term moves shaded `T_eq` only 0.7–1.7 °C.
  The fixed 8 °C clear-sky temperature (Swinbank at the 22 °C MEAN air) is 3–6 K too cold at 14:00.
  A sky temperature that follows the live air is a separate decision (it makes nights colder; this
  ADR is what makes that affordable) — next ADR, not folded in here, so each change's effect on the
  M1 checklist can be read on its own.
- **Force-restore is exact only for the diurnal harmonic.** After a 1-hour shadow it reads 2–4 K too
  warm against a finite-difference column (note §7.6); Deardorff's own comparison puts it at 4–9 %
  of the diurnal range against 13–16 % with no ground term. If minute-scale moving shadows come to
  matter more than the diurnal envelope, a 2–3 node slab replaces this at the same cost order.
- **One `T_d` per level is the AREA-mean history.** Permanently shaded ground shares the sunlit
  ground's warm `T_d`; per-pixel `T_d` is not on offer in a per-level model.
- **One `P` per landscape.** S09's four ground regions (asphalt 1205, soil ~600–1000, grass —
  largely decoupled from the soil per Dickinson p. 1086) share one level and so one `P`.
- **Layered ground** (asphalt over base, turf over soil): Dickinson warns of major errors.
- **Every absolute here is model-derived.** A measured ground-vs-air series for the scene's climate
  outranks all of it.
- **The sun arc the seed samples is only valid for a daylight span of 8 h or more.**
  `URsSunDriverComponent::ElevationDegAtHour` is a half-sine stretched over
  `[SunriseHour, SunsetHour]` and continued sinusoidally outside it, so with a SHORT span (a 6 h
  winter day) the continuation turns positive again in the small hours and the seed would credit
  pre-dawn samples with solar gain. Pre-existing and harmless while the arc only aimed a light;
  ADR-0028 made it load-bearing by sampling all 24 hours. Every shipped map uses a 12 h span.
  `FIXME:` at the function. **Closed 2026-10-04:** outside the daylight span the arc is now a
  night half-sine over the night span (below the horizon all night for any day length, identical
  to the old continuation for a 12 h day); tests
  `RealisticSensors.Thermal.SunDriver.ShortDayNightBelowHorizon` / `.TwelveHourDayUnchanged`.

## Consequences

- Landscape levels move in every stage that has one (S07, S09, S14, and M1): **cooler by day,
  warmer by night — on a COLD START, which is what every stage and every M1 frame captures.**
  Measured on S14 at 14:00 (`S14_LevelPattern_direct_04bd2d6-ground2.log`): the landscape level
  **46.112 → 41.201 °C**, `t_deep` **27.297 °C** (its hour-free 24-hour mean), τ **3577.8 s**
  against the `Slow` preset's 14400, dilution **0.73981** — `delta_solar_c` 26.400 arriving as a
  realised `solar_rise_c` of 19.531. On S09 at noon: `t_deep` **27.3 °C**, `delta_solar_c` 27.87 →
  `solar_rise_c` **20.61**. On S09's committed frames the morning and dawn views warmed while noon
  and the weather cells cooled slightly.
  *(An earlier draft of this ADR reported 44.041 °C and `t_deep` 38.63 here. Both were ARTEFACTS of
  the steady-state drift decision 3 now forbids, measured on a build that has been rejected; they
  are kept nowhere as current values.)*
  - **Qualified 2026-09-20 during implementation, because the blanket claim is false under a
    RUNNING clock.** This ADR changes two things at once and they pull opposite ways on the
    daytime peak: decision 1's `h_g` shrinks `T_eq`, while decision 2 replaces the landscape's
    `Slow` preset (14400 s) with a derived τ ≈ 3600 s, so the surface TRACKS that smaller
    equilibrium about four times more closely. Modelled over a 3-day march at Δt = 300 s on a
    synthetic clear day (`RealisticSensors.Thermal.Ground.DiurnalMarch`, which logs all of it):
    against the preset twin the ground arm reads **+2.1 °C at 14:00** and +1.7 °C at 05:00 — the
    night direction holds, the day direction REVERSES. Against a twin held at the SAME τ, which
    isolates the term from the τ replacement and is the comparison the research note's §7.6 makes,
    the ground arm behaves exactly as advertised: amplitude 42.3 → 31.6 °C, 05:00 15.0 → 18.7 °C,
    daily mean 29.96 → 30.04 (unmoved, as §7.3 requires). Nothing today runs its CLOCK — every
    stage freezes it (contract §6) — so the cold-start direction is what is observed. It is
    stated here rather than discovered by whoever first runs a live transient.
    **Correction (2026-09-20 review): "captures off the cold start" was too strong.** S01,
    S03–S06, S08, S09, S11 and S14 run a `SolveSteadyState` between setting the hour and
    capturing. That solve is a fictitious-time iteration, not elapsed time, so decision 3 holds
    `T_d` through it and the captured state is still the frozen hour's equilibrium at the seeded
    ground — but it is a SOLVE, not a bare cold start, and that distinction is exactly what
    decision 3 had to be written for.
- Stage checks that are RELATIONSHIPS (S14's level == area mean, slope, shaded end; S09's
  shade == no-sun equilibrium) hold unchanged — verified **82/82 on S09 and 40/40 on S14, in both
  modes**. (An earlier draft said "75/75 on S09": that was the count of GREEN rows in a run whose
  seven L3 pixel baselines were red, not the stage's 82 checks.) **One referee changed its FORMULA, not its meaning:** S14's "VARIANT LANDSCAPE AMPLITUDE"
  predicted the lit-to-shadowed step as `G_surface·α·elevation_factor`, which is the solar rise the
  resolver hands the blend; the right term is now the REALISED one, so it multiplies by the
  dilution, read off the wire as `solar_rise_c / delta_solar_c`. Measured
  (`S14_LevelPattern_direct_04bd2d6-ground2.log`): gap_core **20.359 °C** against a prediction of
  **20.348** (Δ **+0.012** against an unchanged 0.10 tolerance); the undiluted form would have
  predicted 27.504. A check that encoded an absolute gets re-derived from the physics or
  handed to the owner — never loosened to fit. No tolerance anywhere was widened.
- S09's committed pixel baselines are regenerated ONCE under THIS ADR (a model change, separately
  decided), with the old → new diffs recorded. **It really is once**: the regeneration was redone
  after the decision-3 fix rather than added to, because nothing had been committed — the working
  tree carries one regeneration, against the corrected model.
- **A direct↔reattach disagreement that looked like a render bug was this ADR's own drift.** After
  the first implementation, S09's `tour_final` read 0.01961 against a 0.01569 tolerance in REATTACH
  while direct read 0.00000 — reproducible, with every level byte-identical across the two modes,
  which is why it was first handed back as an S09 harness question. It was not: the two modes reach
  the solve with different level histories, the drifting `T_d` converged to different values, and
  the display's per-frame AGC mapped the difference into pixels. Holding `T_d` (decision 3) took
  that gap to **0.00053** — a factor of 37 — and S09 is now 82/82 in both modes. The lesson is the
  general one: a mode-dependent ABSOLUTE with mode-identical relationships is evidence of hidden
  state, not of a render-configuration difference.
- M1 checklist row B2 (vehicle sheet metal < ground at 05:00) becomes passable for the right reason.

## Considered options

- **Sky temperature follows live air, no ground term** — treats the wrong cause for the night rows
  (nights get colder, B2 gets worse); rejected as the first step, kept as the next one.
- **Amplitude-only conductance `|Y| = P·sqrt(ω)` with the old τ** — no new state, wrong phase; rejected.
- **Prescribed `T_d`** (Blackadar/Deardorff short-range: previous-day mean AIR) — a real heat source
  for permanently shaded ground, but it ignores that sunlit ground's mean is well above mean air;
  rejected for the self-consistent mean, recorded because it is the cheap fallback.
- **Multi-node soil column** — the accurate answer and not needed for a diurnal envelope; revisit
  with the moving-shadow caveat above.

## Appendix — derivation and worked tables (folded from the research note, 2026-11-02)

Copied verbatim from the research note "Ground heat storage by the force-restore method — research note"
(2026-09-20), which is kept in the archive and is not in the public repository. It holds the note's §0 (the access
ledger), §1 (the force-restore equations as each paper writes them), §2 (thermal inertia and the surface
admittance), §4 (known accuracy limits), §5 (the property table), §6 (clear-sky emissivity, superseded by ADR-0030),
§7 (the mapping to a linearised relaxation model, §7.1–7.6) and its References, under their own section numbers, so
"note §N" above or in the code, for one of these, is §N here; its headings are one level deeper. Left out: §3 (the
deep temperature in the literature, which no kept file cites) and "What would change these conclusions". "Mine" and
"MY" in the text are the note's author's.

### 0. Access ledger — what was actually opened

| Source | Access | Used for |
|---|---|---|
| Dickinson 1988, J. Climate 1, 1086–1097 | **Opened pp. 1086–1087 only** (AMS scanned preview; abstract, §1, §2 through Eq. 9). Rest NOT accessed | Eqs. 1–9, error mechanism |
| Deardorff 1978, JGR 83(C4), 1889–1903 | **Opened in full** (scan hosted by a university course page) | Eqs. 7–11, Tables 2–3, time-step tests, conclusions |
| Bhumralkar 1975, J. Appl. Meteor. 14, 1246–1258 | **Opened pp. 1246–1247 only** (abstract, intro, figures — NO equations reached) | Abstract only. His equation is quoted from Ren & Xue 2004 Eq. 7 and Deardorff's description: **UNVERIFIED-AGAINST-PRIMARY** |
| Blackadar 1976 (conference preprint) | **Not accessed** | Coefficients 3.72 / 7.4 via Deardorff 1978 p. 1891: **UNVERIFIED-AGAINST-PRIMARY** |
| Noilhan & Planton 1989, MWR 117, 536–549 | **Opened pp. 536–537 only** (abstract, §1–2 — temperature equations NOT reached) | Equations quoted from SURFEX v8.1 scientific documentation §4.1.2 (Météo-France, the scheme's maintainers) and Ren & Xue 2004 Eqs. 8–9: **UNVERIFIED-AGAINST-PRIMARY** |
| Ren & Xue 2004, J. Appl. Meteor. 43, 1768–1782 | **Opened in full** (author-hosted PDF) | T2 definition, drift, B75/NP89 equations as quoted |
| SURFEX v8.1 Scientific Documentation (Le Moigne ed., 2018) | **Opened** | ISBA force-restore Eqs. 4.6–4.10, C_V values |
| Oke 1987, Boundary Layer Climates 2nd ed. | **Opened** Table 2.1 (p. 44) and Table 7.4 (page images read) | Property table |
| Li, Jiang & Coimbra 2017, Solar Energy 144, 40–48 | **Opened** | Sky-emissivity formula table (secondary for every original) |
| Hirota et al. 2002; Gao et al. 2008 | **Abstract only, via search-result text** (Wiley returned 403) | §4, flagged |
| Carslaw & Jaeger 1959; Garratt 1992; Stull 1988; Arya; Farouki 1981; Price 1977; Kahle 1977; Brunt 1932; Swinbank 1963; Brutsaert 1975; Idso 1981; Berdahl & Martin 1984 | **Not accessed** | Cited only as pointers; any number attributed to them comes through a named secondary |
| Putzig & Mellon 2007 (tiu unit) | Search-result text only | Unit name |

Page images of scanned PDFs were read by eye (no OCR available); equations below were transcribed from
those images. A transcription slip is possible — check the cited equation number before coding a constant.

### 1. The force-restore equations

Common notation used in this note: `T_s` surface (skin) temperature [K]; `T_d` (papers: `T_2`, `T̄`)
restore temperature [K]; `G` net heat flux INTO the ground surface [W m⁻²]; `k` (papers: λ) thermal
conductivity [W m⁻¹ K⁻¹]; `C = ρc` volumetric heat capacity [J m⁻³ K⁻¹]; `κ = k/C` diffusivity [m² s⁻¹];
`τ_1 = 86400 s`; `ω = 2π/τ_1 = 7.2722e-5 s⁻¹`.

#### 1.1 Bhumralkar (1975) — UNVERIFIED-AGAINST-PRIMARY (as quoted by Ren & Xue 2004, Eq. 7)

    c · ∂T_s/∂t = G_0 − sqrt(ω·C·k/2) · (T_s − T̄)          c = d_1·C + sqrt(k·C/(2ω))

`d_1` is a thin surface slab, taken as 1 cm; `T̄` is "the daily mean temperature at the surface assumed to
be the same at all depths" (Ren & Xue's quotation of B75). Deardorff (1978, p. 1891) confirms
independently: Bhumralkar's method "is exactly the same as that of (8a) and (8b) except that he treated the
temperature within a thin 1-cm slab of soil just below the surface"; his equation reduces to Deardorff's
as the slab thickness → 0. Sign convention in Ren & Xue's printed Eq. 7 follows their `G_0 = LE + H − R_n`;
here `G` is always flux INTO the ground. B75 gave no prognostic equation for `T̄` (Ren & Xue p. 1770).

The abstract (opened) states the finding that motivates everything here: of (1) balance without soil
flux, (2) balance with parameterised soil flux, (3) prognostic equation with soil heat capacity and
explicit flux, "the most realistic distribution of the ground surface temperature with respect to the
amplitude, diurnal range, and the phase relationship ... is given by the solution of the prognostic equation."

#### 1.2 Blackadar (1976) — UNVERIFIED-AGAINST-PRIMARY (via Deardorff 1978 p. 1891)

Same form as Deardorff's Eq. 8a with `c_1 = 3.72`, `c_2 = 7.4` instead of 3.545 / 6.283, "to account for
higher harmonics of the diurnal cycle". `T_2` is a constant "estimated ... from the mean air temperature
over the previous 24 hours" (Deardorff's paraphrase; Ren & Xue quote B76: "the mean temperature of the
surface air during the most recent 24 hours"). Deardorff tested both pairs: results "do not appear to be
overly sensitive to the choice of c_1 and c_2".

#### 1.3 Deardorff (1978) — VERIFIED, Eqs. 8a, 8b, 9, 10 (p. 1891)

    ∂T_g/∂t = −c_1·H_A/(ρ_s c_s d_1) − c_2·(T_g − T_2)/τ_1         (8a)
    c_1 = 2·π^(1/2) = 3.545        c_2 = 2π = 6.283                 (8b)
    d_1 = (κ_s τ_1)^(1/2)                                           (defined p. 1890)
    ∂T_2/∂t = −H_A/(ρ_s c_s d_2)                                    (9)
    d_2 = (365·κ_s τ_1)^(1/2)                                       (10)

`H_A` = sum of fluxes at the ground, positive UPWARD (so `−H_A = G`); `ρ_s c_s` volumetric heat capacity;
`κ_s` soil diffusivity; `τ_1` = 1 day. Note `d_1` is NOT the e-folding depth: the e-folding (damping)
depth is `D = sqrt(2κ/ω) = sqrt(κτ_1/π) = d_1/sqrt(π)`. Deardorff says the same of `d_2`: it "is π^(1/2)
times the e folding depth of the annual temperature wave". The constants "are chosen to yield the exact
solution for a sinusoidally varying soil surface heat flux G after any transients have died away"; for
`G = A·sin(2πt/τ_1 + π/4)` the exact solution (his Eq. 11, citing Sellers 1965) is

    T_g = T_2 + { A·τ_1 / [ (2π)^(1/2) ρ_s c_s d_1 ] } · sin(2πt/τ_1)                 (11)

Also his Eq. 7, the no-restore "H_A forcing" method: `∂T_g/∂t = −π^(1/2) H_A/(ρ_s c_s d_1)`.
Numerics he used: terms in `H_A` containing `T_g` are linearised and "treated by the Crank-Nicolson method".

#### 1.4 ISBA, Noilhan & Planton (1989) — UNVERIFIED-AGAINST-PRIMARY (SURFEX v8.1 Eqs. 4.6, 4.7, 4.10; Ren & Xue Eqs. 8, 9)

    ∂T_s/∂t = C_T·(R_n − H − LE) − (2π/τ)·(T_s − T_2)              (4.6)
    ∂T_2/∂t = (1/τ)·(T_s − T_2)                                     (4.7)
    C_T = 1 / [ (1−veg)(1−p_sng)/C_g + veg(1−p_snv)/C_v + p_sn/C_s ]   (4.8)
    C_s = 2·( π / (λ_s c_s τ) )^(1/2)                               (4.10, snow; same form as bare soil)

`τ` = one day; `C_T, C_g, C_v, C_s` are INVERSE areal heat capacities [K m² J⁻¹]; `veg` vegetation
fraction; `p_sn*` snow fractions. Ren & Xue Eq. 8 gives the bare-soil coefficient as
`C_G ≡ sqrt(2ω/(kC))`, which is identical to `2·sqrt(π/(kCτ))`. `T_2` is "its mean value ... over one day".
ISBA tabulates `C_g` by soil texture and wetness (`C_g = C_gsat·(w_sat/w_2)^(b/2 ln10)`, capped at
1.5e-5 K m² J⁻¹) rather than from k and C directly; the texture table itself was not reached.

#### 1.5 Dickinson (1988) — VERIFIED, Eqs. 1–9 (p. 1087); this is the form the consumer needs

With the surface flux written as prescribed forcing plus LINEAR atmospheric damping,
`Q(t) = Σ Q_n exp(inνt) − a·(T − T_ref)` (Eq. 3; `a` [W m⁻² K⁻¹], ν the fundamental frequency):

    D_n = ( 2λ / (nνc) )^(1/2)                          (5a)  penetration depth of harmonic n
    F_n = a + (λ/D_n)(1 + i)                            (5b)  exact complex response factor
    (1/ν)·∂T_s/∂t + (1 + a·D_1/λ)(T_s − T̄) = (D_1/λ)·Q(t)        (6)  force-restore
    F̂_n = a + (λ/D_1)(1 + n·i) = a + (λ/D_n)(n^(−1/2) + n^(1/2)·i)   (8a)  what force-restore gives

`T̄` = T at a depth beyond the oscillation, assumed `= T_ref`. For n = 1, `F̂_1 = F_1`: exact.
For n > 1 "higher harmonics are in error in both amplitude and phase" (p. 1087).

#### 1.6 Differences between the formulations

| | Surface heat capacity | Restore coefficient | Restore target | Target's own equation |
|---|---|---|---|---|
| Bhumralkar 1975 | `d_1·C + sqrt(kC/2ω)`, d_1 = 1 cm slab | `sqrt(ωCk/2)` [W m⁻² K⁻¹] | daily mean, same at all depths | none |
| Blackadar 1976 | c_1 = 3.72 (5 % above exact) | c_2 = 7.4 (18 % above 2π) | constant | none — previous-24-h mean AIR temperature |
| Deardorff 1978 | `ρc·d_1/(2√π)` = `sqrt(kC/2ω)` | 2π/τ_1 | "mean (or deep) soil temperature" | flux-driven, annual depth d_2 (Eq. 9) |
| ISBA / N&P 1989 | `1/C_T`, area-weighted soil/veg/snow | 2π/τ | one-day mean of T_s | relaxation to T_s, e-fold = τ = 1 day |
| Dickinson 1988 | `λ/(D_1 ν)` (identical to Deardorff) | ν | T at depth = T_ref | generalised later in the paper (not accessed) |

All five are the same ODE once the 1-cm slab is dropped. In flux form (MY rearrangement, checked
against 1.1, 1.3, 1.4, 1.5 — each reduces to it):

    C_g · dT_s/dt = G − h_g·(T_s − T_d)       C_g = sqrt(kC/(2ω)) = P/sqrt(2ω)     h_g = sqrt(ωkC/2) = P·sqrt(ω/2)

and `C_g/h_g = 1/ω = 13 751 s (3.82 h)` for every material.

### 2. Thermal inertia and the surface admittance

Dickinson Eq. 5b (verified) is the admittance statement: for harmonic n the ground's complex
conductance is `Y_n = (λ/D_n)(1 + i)`. With `λ/D_1 = sqrt(λcν/2) = P·sqrt(ω/2)`:

    |Y| = sqrt(2)·P·sqrt(ω/2) = P·sqrt(ω)          arg Y = +45°  (flux LEADS temperature by 1/8 period = 3 h)

Deardorff Eq. 11 (verified) says the same: a flux `A·sin(ωt + π/4)` produces `T − T_2 = [A/(P·sqrt(ω))]·sin(ωt)`
(substitute `d_1 = sqrt(κτ_1)`; the bracket in Eq. 11 reduces to `A/(P√ω)` — my algebra).
The force-restore ODE reproduces this by splitting Y into an in-phase part `h_g = P·sqrt(ω/2)` (the
restore term) and a quadrature part `iωC_g = i·P·sqrt(ω/2)` (the heat-capacity term).

Oke (1987, p. 46, opened) calls `μ = (k·C)^(1/2)` the "thermal admittance" — numerically identical to
thermal inertia P, units J m⁻² s⁻¹ᐟ² K⁻¹ — and notes ground/air flux sharing goes as `μ_s/μ_a = Q_G/Q_H`.
Textbook pointers NOT accessed: Carslaw & Jaeger (1959) "Conduction of Heat in Solids" (the periodic
surface-temperature problem for the semi-infinite solid; Dickinson cites it for his Eqs. 4–5);
Garratt (1992) ch. 5; Stull (1988) ch. 7; Arya ch. 4. Unit name "tiu" ≡ J m⁻² K⁻¹ s⁻¹ᐟ² was proposed by
Putzig (2006) and used in Putzig & Mellon (2007, Icarus) — search-result text only.
Remote-sensing thermal-inertia origin: Price (1977) and Kahle (1977), both
cited by Dickinson p. 1086; neither accessed. Older literature uses cal cm⁻² K⁻¹ s⁻¹ᐟ²; 1 of those = 41 840 tiu.

### 4. Known accuracy limits

1. **Against multi-layer diffusion (Deardorff 1978, Table 3, verified).** Error = 24-h averaged error
   relative to the diurnal range of the 12-layer model (Δt = 15 s reference), averaged over five soils
   (κ 0.0015–0.012 cm² s⁻¹; ranges 5.9–24.4 K). Force-restore: **0.040 / 0.043 / 0.060 / 0.094** at
   Δt = 5 / 10 / 30 / 60 min. Insulated surface (no ground term — the consumer's present model):
   **0.137 / 0.132 / 0.131 / 0.156**. So the ground term removes about two-thirds of the error, and
   "for time steps of ½ hour or greater, only the force restore method retains significant skill
   relative to the assumption G = 0."
2. **Random + diurnal forcing (Deardorff §3b–c, verified).** First-order Markov wind (σ 1.2 m s⁻¹), air
   temperature (σ 1.0 K), humidity, and cloud attenuation: force-restore errors "degraded only very
   slightly" (parenthesised values in Table 3, e.g. 0.045 at 10 min). With ALL solar forcing removed
   (random only), ranges were 1–5 K and relative errors were 0.28 (insulated), 0.12, 0.14, 0.17 and
   0.18 for the five methods; force-restore was NOT the best ("the force restore method makes direct use
   of the assumption that a predominant forcing of period τ_1 exists") but absolute errors were ~0.5 K.
3. **Non-sinusoidal forcing (Dickinson 1988, abstract + Eq. 8a, verified).** "Errors result from the
   neglect of higher harmonics in time in the forcing and from inhomogeneous thermal properties of the
   underlying soil. Neglect of higher harmonics is tolerable, in part because the response decreases
   with an increased forcing frequency." Eq. 8a quantifies it: for harmonic n the model's in-phase
   conductance is too SMALL by `n^(−1/2)` and its quadrature (storage) part too LARGE by `n^(+1/2)`.
   Consequence for a shadow edge (n ~ 10–25): force-restore ground is too sluggish — it stays too warm
   after the shadow arrives and too cool after it leaves. §7.6 puts a number on it (my check: +2 to +4 K
   after a 1-h shadow).
4. **Layered ground (Dickinson abstract, verified).** "Neglect of vertical variation of thermal
   conductivity and specific heat can introduce major errors", illustrated by snow over soil; the rest
   of the paper generalises the method for this and couples diurnal + seasonal forms ("a reasonably
   accurate formulation for coupling the diurnal and seasonal force–restore formalisms is presented") —
   equations NOT accessed. Relevant to asphalt over base course and turf over soil.
5. **Later evaluations — ABSTRACT ONLY, UNVERIFIED.** Gao, Horton, Wang, Liu & Wen (2008, Eur. J. Soil
   Sci. 59, 972–981): the standard method "overestimated either the diurnal amplitude or the phase shift
   for the shallow soil layer"; they extend it for depth-varying soil and convective heat transfer.
   Hirota, Pomeroy, Granger & Maule (2002, JGR 107(D24), 4767): extends the method to seasonal
   deep-soil temperature, frozen soil and sub-snow surfaces, used as a lower boundary for a conduction model.
6. **Large time steps.** No paper opened recommends an exponential integrator by name. Deardorff used
   Crank-Nicolson on the linearised `T_g` terms and found skill retained to Δt = 60 min. SURFEX solves
   its surface budgets implicitly. The ODE is linear in `T_s` once the balance is linearised, so the
   consumer's exact exponential step (§7.4) is at least as stable as either. Recommendation is MINE.

### 5. Property table

Oke (1987) Table 2.1 (natural; sources van Wijk & de Vries 1963, List 1966) and Table 7.4 (construction;
sources van Straaten 1967, Goward 1981) — both read from page images. `P ≡ μ`. Damping depth
`D = sqrt(κ·86400/π)` is MY calculation from the printed κ. `h_g = 6.030e-3·P` likewise.

| Material (state) | ρ [kg m⁻³] | k [W m⁻¹K⁻¹] | C [MJ m⁻³K⁻¹] | κ [1e-6 m²s⁻¹] | P [tiu] | D diurnal [m] | h_g [W m⁻²K⁻¹] |
|---|---|---|---|---|---|---|---|
| Sandy soil, 40 % pores, dry | 1600 | 0.30 | 1.28 | 0.24 | 620 | 0.081 | 3.7 |
| Sandy soil, saturated | 2000 | 2.20 | 2.96 | 0.74 | 2550 | 0.143 | 15.4 |
| Clay soil, 40 % pores, dry | 1600 | 0.25 | 1.42 | 0.18 | 600 | 0.070 | 3.6 |
| Clay soil, saturated | 2000 | 1.58 | 3.10 | 0.51 | 2210 | 0.118 | 13.3 |
| Peat, 80 % pores, dry | 300 | 0.06 | 0.58 | 0.10 | 190 | 0.052 | 1.1 |
| Peat, saturated | 1100 | 0.50 | 4.02 | 0.12 | 1420 | 0.057 | 8.6 |
| Snow, fresh | 100 | 0.08 | 0.21 | 0.10 as printed (k/C = 0.38) | 130 | 0.05–0.10 | 0.8 |
| Snow, old | 480 | 0.42 | 0.84 | 0.40 | 595 | 0.105 | 3.6 |
| Ice, 0 °C | 920 | 2.24 | 1.93 | 1.16 | 2080 | 0.179 | 12.5 |
| Water, 4 °C, STILL | 1000 | 0.57 | 4.18 | 0.14 | 1545 | 0.062 | 9.3 |
| Asphalt | 2110 | 0.75 | 1.94 | 0.38 | 1205 | 0.102 | 7.3 |
| Concrete, dense | 2400 | 1.51 | 2.11 | 0.72 | 1785 | 0.141 | 10.8 |
| Concrete, aerated | 320 | 0.08 | 0.28 | 0.29 | 150 | 0.089 | 0.9 |
| Stone (av.) | 2680 | 2.19 | 2.25 | 0.97 (= k/C; printed digit unclear) | 2220 | 0.163 | 13.4 |
| Brick (av.) | 1830 | 0.83 | 1.37 | 0.61 | 1065 | 0.130 | 6.4 |

Notes. (a) "Dry sand" is not a separate Oke row; the dry sandy-soil row is the nearest. Deardorff's
Table 2 "dry quartz sand": κ = 0.0020 cm² s⁻¹, ρc = 0.30 cal cm⁻³ K⁻¹ → k = 0.25, P ≈ 560 tiu (my
conversion). His "clay pasture": κ = 0.012, ρc = 0.56 → P ≈ 2570. (b) Real water is not still: mixing and
solar penetration make its effective inertia far larger; do not use the 1545 row for open water.
(c) Soil P is dominated by moisture: dry → saturated spans 600 → 2500, a factor of four (Oke Fig. 2.5d).
(d) Farouki (1981, CRREL Monograph 81-1), the standard soil-conductivity reference, was NOT accessed.

**Vegetated ground.** ISBA does not give grass a P; it replaces the soil coefficient with an
area-weighted composite (Eq. 4.8) where the vegetation term is a small FIXED heat capacity: SURFEX
default `C_V = 2e-5 K m² J⁻¹` for low vegetation / crops / grass and `1e-5` for forests (parameter
table), equivalently a reference areal capacity of 1e4 J m⁻² K⁻¹ (low) to 2e4 (forest). N&P's intent
(p. 537, opened): "reproduce the low thermal inertia of vegetation". For scale (MY conversion, via
`P_eq = 2·sqrt(π/τ)/C`): C_V = 2e-5 ↔ P_eq ≈ 600 tiu; 1e-5 ↔ 1200 tiu; note these are composite
soil+canopy calibrations, not leaf properties. Dickinson (p. 1086): in vegetated areas "the shading and
heat-transfer processes of the vegetation largely control the exchanges of energy with the atmosphere
and so can greatly reduce diurnal variations of temperature at the soil surface." Practical reading: a
full grass canopy is a low-capacity skin tracking air temperature, with the soil store mostly decoupled;
partial cover → weight `1/C` by cover fraction as in Eq. 4.8.

### 6. Clear-sky emissivity / sky temperature (secondary, brief)

All formulas as tabulated by Li, Jiang & Coimbra (2017, Table 1, opened) with ORIGINAL coefficients;
none of the originals was accessed. `P_w` screen-level vapour pressure [hPa], `T_a` air temperature [K],
`T_dp` dew point [°C]. `L↓ = ε_sky σ T_a⁴`, `T_sky = ε_sky^(1/4)·T_a`.

| Model | ε_sky | 26.35 °C, RH 50 % (P_w 17.1, T_dp 15.1) | 18.10 °C, RH 80 % (P_w 16.6, T_dp 14.6) |
|---|---|---|---|
| Brunt 1932 | 0.52 + 0.065·sqrt(P_w) | 0.789 → 9.1 °C | 0.785 → 1.0 °C |
| Swinbank 1963 | 9.365e-6·T_a² | 0.840 → 13.6 °C | 0.794 → 1.8 °C |
| Brutsaert 1975 | 1.24·(P_w/T_a)^(1/7) | 0.824 → 12.2 °C | 0.823 → 4.3 °C |
| Idso 1981 | 0.70 + 5.95e-5·P_w·exp(1500/T_a) | 0.852 → 14.6 °C | 0.870 → 8.1 °C |
| Berdahl & Martin 1984 | 0.711 + 0.56(T_dp/100) + 0.73(T_dp/100)² | 0.812 → 11.2 °C | 0.808 → 3.0 °C |
| Li et al. 2017 recalibrated Brunt | day 0.598 + 0.057·sqrt(P_w); night 0.633 + 0.057·sqrt(P_w) | 0.834 → 13.0 °C | 0.865 → 7.7 °C |

Worked values are MINE (Magnus vapour pressure; the RH values are assumptions). Li et al. find that on
SURFRAD data the recalibrated models collapse into a few equivalent families with rRMSE ≈ 4.4 %, the
Brunt form being simplest; Swinbank and Idso–Jackson (temperature-only) are distinctly worse. Reading for
the consumer: a fixed `T_sky = 8 °C` is ε ≈ 0.777 at 26.35 °C — at or below the coldest model by day
(3–6 K too cold against the rest) and 0–7 K too WARM at night. Sky depression is closer to constant
(≈ 12–17 K) than sky temperature is; a fixed T_sky exaggerates daytime long-wave loss and therefore
part of the "shaded ground 7.4 °C below air" symptom is a sky-temperature artefact, not missing storage.

### 7. Mapping to a linearised relaxation model

**Provenance.** 7.1 is Dickinson (1988) Eq. 6 rewritten; he carries a linear damping term `a`, so the
structure is a CITED result. Identifying `a = h_c + F·h_r`, everything from 7.2 onward, all numbers, and
the numerical check in 7.6 are MY derivation/calculation, not taken from any paper.

#### 7.1 Start (cited) — assumption: uniform half-space, single diurnal harmonic

Multiply Dickinson Eq. 6 by `λ/D_1` and use `λ/(D_1 ν) = C_g`, `λ/D_1 = h_g`:

    C_g·dT/dt = Q_prescribed − a·(T − T_ref) − h_g·(T − T_d)

Exact in AMPLITUDE AND PHASE for the diurnal harmonic; both wrong for every other harmonic (§4.3).

#### 7.2 Insert the consumer's balance (mine)

`Q − a(T − T_ref)` ≡ `h_c(T_air − T) + F·h_r(T_sky − T) + S_abs`. Then

    C_g·dT/dt = h_c(T_air − T) + F·h_r(T_sky − T) + S_abs + h_g(T_d − T)

    H    = h_c + F·h_r + h_g
    T_eq = ( h_c·T_air + F·h_r·T_sky + S_abs + h_g·T_d ) / H        (a) + (b): ground is one more conductance, toward T_d
    τ    = C_g / H                                                   (b): τ is no longer a free parameter
    dT/dt = (T_eq − T)/τ                                             unchanged form

with `h_g = P·sqrt(ω/2) = 6.030e-3·P` and `C_g = P/sqrt(2ω) = 82.92·P` [J m⁻² K⁻¹]. Solar gain
expressed as a temperature shrinks from `S_abs/(h_c + F·h_r)` to `S_abs/H`.

Assumption made here: linearised `h_r`, and `h_c`, `h_r` treated as constant over the day. Dickinson's
exactness proof needs constant `a`; a wind-dependent `h_c` makes `a` time-varying and the result approximate.

If the existing level τ is a tuned constant, it must be REPLACED by `C_g/H` for the landscape level —
keeping the old τ while adding `h_g` to `T_eq` is the amplitude-only shortcut below, not force-restore.

**Amplitude-only shortcut (not recommended).** Drop the state and use `h_g' = |Y| = P·sqrt(ω)` in `T_eq`
alone: it matches the diurnal amplitude only if the atmosphere term is small, and gets the phase wrong
(no 3-h flux lead, so peak surface temperature stays at solar noon instead of lagging it).

#### 7.3 Deep state (ISBA form; mine in application)

    dT_d/dt = (T − T_d)/τ_d ,   τ_d = 86 400 s

`T_d` converges to the running daily mean of T, so the daily-mean ground flux is zero and **the ground
term cannot change the daily-MEAN surface temperature — it only compresses the swing about it.**
Consequence worth stating plainly: a transient shadow on sun-soaked ground stays warm (its `T_d` is
high), but PERMANENTLY shaded ground develops a low `T_d` and stays cold in the mean; only a prescribed
`T_d` (Blackadar/Deardorff short-range: previous-24-h mean air temperature) acts as a real heat source.
Which one the scene wants is a design decision, and with one landscape level but mixed sun/shade
pixels, a single `T_d` represents the AREA-mean history.

#### 7.4 Time stepping (mine)

Per step, freeze `T_d`, then `T ← T_eq + (T − T_eq)·exp(−Δt/τ)`; then
`T_d ← T + (T_d − T)·exp(−Δt/τ_d)`. Each sub-update is a contraction for any Δt > 0, so the split scheme
is unconditionally stable; the splitting error is O(Δt/τ_d) = 0.35 % per step at 300 s. Explicit Euler
would need Δt < 2τ ≈ 4 900 s (P = 600) — also satisfied at 300 s, but without margin at "rate" jumps.

#### 7.5 Worked numbers

ω = 7.2722e-5 s⁻¹; h_c = 10.9, h_r = 5.9, F = 1, T_sky = 8 °C, S_abs = 0. Without a ground term:
T_eq = 19.91 °C (day, air 26.35; 6.4 below air) and 14.55 °C (night, air 18.10; 3.6 below air). (The
consumer reports 7.4 and 3.2 — their ε/F/h differ slightly from the round numbers given; the structure
is what matters.)

| P [tiu] | h_g [W m⁻²K⁻¹] | \|Y\| = P√ω | C_g [kJ m⁻²K⁻¹] | τ = C_g/H | solar gain [K per kW m⁻²] | T_eq day, T_d 22 | day, T_d 24 | night, T_d 22 | night, T_d 24 |
|---|---|---|---|---|---|---|---|---|---|
| none | 0 | — | — | (tuned) | 59.5 | 19.91 | 19.91 | 14.55 | 14.55 |
| 600 | 3.62 | 5.12 | 49.8 | 2437 s (41 min) | 49.0 | 20.28 | 20.63 | 15.87 | 16.23 |
| 1000 | 6.03 | 8.53 | 82.9 | 3632 s (61 min) | 43.8 | 20.46 | 20.99 | 16.52 | 17.05 |
| 1500 | 9.05 | 12.79 | 124.4 | 4812 s (80 min) | 38.7 | 20.64 | 21.34 | 17.16 | 17.86 |
| 2000 | 12.06 | 17.06 | 165.8 | 5746 s (96 min) | 34.7 | 20.78 | 21.62 | 17.66 | 18.50 |

Reading: at night, P = 1500 with T_d = 24 brings open ground to 0.2 °C below air instead of 3.6 below —
the pre-dawn symptom is fixed by the mechanism. By day in shade the static `T_eq` moves only 0.7–1.7 °C,
because `T_d` (22–24) is BELOW air (26.35): the afternoon shade deficit is mostly long-wave loss to an
8 °C sky (§6), not missing storage. What storage does add in a transient shadow is the lag: T relaxes
toward that `T_eq` with τ ≈ 0.7–1.6 h instead of instantly.

**Initial `T_d` without spin-up (mine).** Since mean ground flux → 0, `T_d(0)` = the 24-h mean of the
NO-GROUND `T_eq` (mean air, mean sky, mean S_abs through `h_c + F·h_r`). Exact for constant coefficients.

#### 7.6 Numerical sanity check (mine; throwaway script, not committed)

Implicit finite-difference half-space (4 mm cells, 1.6 m, 12-day spin-up) vs the §7.4 scheme at
Δt = 300 s, synthetic clear day (air 22.2 ± 4.1 °C, S_abs peak 600 W m⁻²), same linear balance:

| Case | rms(FR − FD) | rms(no-ground − FD) | 14:00 FD / FR / none | 05:00 FD / FR / none |
|---|---|---|---|---|
| P = 600, no shadow | 0.57 K | 3.90 K | 47.9 / 48.4 / 50.7 | 16.5 / 16.9 / 14.9 |
| P = 1500, no shadow | 0.84 K | 7.26 K | 43.3 / 44.0 / 50.7 | 18.3 / 19.3 / 14.9 |
| P = 600, shadow 13–14 h | 1.68 K | 4.55 K | 25.8 / 27.9 / 19.8 | — |
| P = 1500, shadow 13–14 h | 1.37 K | 7.62 K | 28.7 / 32.8 / 19.8 | — |

Force-restore removes 85–90 % of the no-ground error on a smooth day and keeps the right sign everywhere,
but after a 1-h shadow it reads **2–4 K too warm** — the §4.3 higher-harmonic error, in the expected
direction. (The FD mean sat 0.0–0.4 K below the FR mean: residual spin-up of the 1.6 m column, not a
force-restore error.)

### References

- Bhumralkar, C. M., 1975: Numerical experiments on the computation of ground surface temperature in an atmospheric general circulation model. J. Appl. Meteor., 14, 1246–1258. doi:10.1175/1520-0450(1975)014<1246:NEOTCO>2.0.CO;2
- Blackadar, A. K., 1976: Modeling the nocturnal boundary layer. Preprints, Third Symp. on Atmospheric Turbulence, Diffusion and Air Quality, Boston, MA, Amer. Meteor. Soc., 46–49. (not accessed; citation as listed by Ren & Xue 2004)
- Deardorff, J. W., 1978: Efficient prediction of ground surface temperature and moisture, with inclusion of a layer of vegetation. J. Geophys. Res., 83(C4), 1889–1903. doi:10.1029/JC083iC04p01889. Copy read: https://www.patarnott.com/atms411/pdf/Deardorff1978GroundTemperature.pdf
- Dickinson, R. E., 1988: The force–restore model for surface temperatures and its generalizations. J. Climate, 1, 1086–1097. doi:10.1175/1520-0442(1988)001<1086:TFMFST>2.0.CO;2
- Noilhan, J., and S. Planton, 1989: A simple parameterization of land surface processes for meteorological models. Mon. Wea. Rev., 117, 536–549. doi:10.1175/1520-0493(1989)117<0536:ASPOLS>2.0.CO;2
- Ren, D., and M. Xue, 2004: A revised force–restore model for land surface modeling. J. Appl. Meteor., 43, 1768–1782. https://twister.caps.ou.edu/papers/Ren_XueJAM2004.pdf
- Le Moigne, P. (ed.), 2018: SURFEX Scientific Documentation, v8.1, issue 3. CNRM/Météo-France. https://www.umr-cnrm.fr/surfex/IMG/pdf/surfex_scidoc_v8.1.pdf (§4.1.2)
- Oke, T. R., 1987: Boundary Layer Climates, 2nd ed. Methuen/Routledge. Table 2.1 (p. 44), Table 7.4.
- Li, M., Y. Jiang, and C. F. M. Coimbra, 2017: On the determination of atmospheric longwave irradiance under all-sky conditions. Solar Energy, 144, 40–48. doi:10.1016/j.solener.2017.01.006
- Gao, Z., R. Horton, L. Wang, H. Liu, and J. Wen, 2008: An improved force-restore method for soil temperature prediction. Eur. J. Soil Sci., 59, 972–981. doi:10.1111/j.1365-2389.2008.01060.x (abstract only)
- Hirota, T., J. W. Pomeroy, R. J. Granger, and C. P. Maule, 2002: An extension of the force-restore method to estimating soil temperature at depth and evaluation for frozen soils under snow. J. Geophys. Res., 107(D24), 4767. doi:10.1029/2001JD001280 (abstract only)
- Berdahl, P., and M. Martin, 1984: Emissivity of clear skies. Solar Energy, 32(5), 663–664. (not accessed; citation from a search listing)
- Putzig, N. E., and M. T. Mellon, 2007: Apparent thermal inertia and the surface heterogeneity of Mars. Icarus. https://www.sciencedirect.com/science/article/abs/pii/S001910350700231X (not accessed; volume/pages not verified)
- Not accessed, pointers only: Carslaw & Jaeger 1959, Conduction of Heat in Solids (OUP); Garratt 1992, The Atmospheric Boundary Layer (CUP); Stull 1988; Arya, Introduction to Micrometeorology; Farouki 1981, CRREL Monograph 81-1; Price 1977 and Kahle 1977 (both J. Geophys. Res., as cited by Dickinson 1988); Brunt 1932; Swinbank 1963; Brutsaert 1975; Idso 1981 (as cited by Li et al. 2017); Mahfouf et al. 1995 (as cited by Ren & Xue 2004). Volume/page details deliberately omitted — not verified.
