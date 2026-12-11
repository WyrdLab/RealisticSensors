# 0029 — A material can be coupled to the air more tightly than a flat slab (foliage), and a mesh level can stand on the ground

> **Status (2026-09-21): Accepted on the session's recommendation — the owner delegated the call
> ("continue with your recommendations and proceed autonomously until my input is required", after
> the recommendation "give foliage a tighter coupling to the air … then the sky model as its own
> ADR"), and may overturn any decision below; the ones most likely to be argued with are marked
> DELEGATED.**
>
> **Amended the same day (2026-09-21): decision 5's revert is SUPERSEDED — the `Vegetation`
> preset ships `AirCouplingScale` = 4.** The first pass shipped 4, the second review reverted it
> to 1 and left raising it pending as an owner decision, on the grounds that it moves two
> native-class palettes and a downstream project. The owner's direction closes that: thermal has
> no other consumers yet, so "now is the time" to make RS's defaults CORRECT rather than
> conservative or opt-in, and a default's blast radius is to be MEASURED and RECORDED, not used
> as a reason to withhold it. The value chosen is 4 and not the note's 7, and choosing it is the
> session's call under that direction: `Vegetation` is one preset for both canopy kinds, so a
> shipped default takes the conservative broadleaf end of the researched band and a scene that
> knows its species authors its own number. Decisions 3 and 5, the Consequences, and the
> corresponding code comments are rewritten below; the blast radius is re-measured in the
> Consequences, not merely restated.
>
> Extends ADR-0028 (one more weight in the equilibrium blend; the solver's stored
> dilution) from the landscape to every level key. Evidence and numbers:
> `docs/research/2026-09-21-foliage-air-coupling.md` (its §0 lists what was and was not opened —
> the plant-biophysics textbooks were NOT, and the coefficient is re-derived there three ways).
> Origin: the thermal host project's M1 r3 (`docs/plans/2026-09-20-m1-signature-checklist-results-r2.md`
> §r3): with the ground fixed, the canopy is the coldest daytime class (air − 5.4 °C) and row
> A5 fails 27 frames in 30.
> **Correction 2026-11-02:** the research note named above, `2026-09-21-foliage-air-coupling.md`, is archived and is not in the
> public repository; its derivations and worked tables are this ADR's "Appendix — derivation and worked tables"
> (end of file).
> **Note 2026-12-08:** the `RS_Thermal=` grammar now reaches the sky-view field. Its key `skyview=` sets
> `FMaterialThermal::SkyViewFactor`, clamped to 0..1 (`UThermalSensor::ParseMaterialThermalOverride`, test
> `RealisticSensors.Thermal.TagGrammar.SkyView`), and no `TODO(scope)` for it is left at the parser. The
> line under "What this does NOT fix, and says so" that says the grammar "still cannot reach the field" stands as
> written.

## In plain terms

Every surface trades heat with the air at the same rate — a building-physics number for a flat
slab (`h_c = 4 + 5·v^0.8`, about 11 W/m²K in a light breeze). A leaf is not a slab: it is a few
centimetres across, so its boundary layer is thin and it exchanges heat with the air four to seven
times faster, from both faces. That is why real canopies read within a degree or two of the air,
while ours balances against the cold sky and sits five degrees under it, colder than the shaded
soil beneath it — backwards.

The fix is one number per material: how many times the generic air exchange this material gets.

## Decisions

1. **`FMaterialThermal::AirCouplingScale`, dimensionless, default 1, clamped to [1, 20].** In
   `ComputeEquilibrium_C` it is ONE MORE WEIGHT toward the AIR temperature, exactly the shape
   ADR-0028 gave the ground: `h_x = (scale − 1) · h_c` with `h_c` the wind-augmented coefficient
   the blend already computed; `WeightedSum += h_x · T_air; WeightTotal += h_x`. Written as an
   extra weight rather than a bigger `h_c` inside `W_env` for one reason: the solar rise is added
   as a temperature calibrated at the reference exchange (`S / W_env`), and only a weight OUTSIDE
   `W_env` dilutes it (`W_env / WeightTotal`) — a tightly-coupled leaf in full sun must run cooler
   than a slab in the same sun, not just a shaded one warmer. `scale = 1` adds a zero weight and
   must be bit-identical to today. Values below 1 (a sheltered surface) would be a NEGATIVE
   weight and are clamped out; say so at the clamp. It is level physics, so it joins
   `GetLevelTuple` / `LevelEquals` / `LevelHash`.
   - **The SCALE rides in `FThermalEqInputs`, not the resolved `h_x`** (settled by reading,
     2026-09-21). `h_c` is the WIND-AUGMENTED coefficient the pure equilibrium forms, so a
     resolver that built `h_x` would have to re-type `4 + 5·v^0.8` — the second physics
     contract §4 forbids. The pure function forms `h_x` and REPORTS it on
     `FThermalEqDetail`, beside the dilution it causes.
   - **The clamp is in the pure function, not only the UPROPERTY.** A tag, a Blueprint, a
     preset table or a test sets the field directly. Measured while fencing it: with the
     clamp removed every TEMPERATURE stayed identical (the `h_x > 0` skip swallows a
     negative weight) and only `air_extra_h_w_per_m2k` went to −43.6 — so the clamp is what
     makes `h_x ≥ 0`, and the skip is only the scale-1 fast path.
   - **A COMPONENT has no material source for it and stays at 1** (`ResolveComponentInputs`,
     explicit neutral + `NOTE:`). A component's bulk properties are scattered UPROPERTYs;
     the one `FMaterialThermal` it carries (`FThermalSlotOverride::InlineThermal`) is a
     per-SLOT bundle that mints an inline LEVEL, not the component's own balance. Nothing
     staged needs it — foliage is instanced geometry and resolves to a TYPE key.

2. **The time constant follows automatically.** `TauScale = W_baseline / W_actual` already shortens
   τ when the blend's total weight grows (it exists for wind and coupled sources). A ×7 leaf
   responds several times faster than its preset, which is the physics. Nothing new to build;
   a test pins it. Measured (`RealisticSensors.Thermal.AirCoupling.ShadedCanopy`): with no
   wind `W_baseline == W_env`, so the τ scale IS the dilution — 0.33897 at ×4, 0.20423 at ×7,
   and on a Fast 120 s preset that is ~24.5 s. WITH WIND the two differ, because `W_baseline`
   is the still-air `h_c_natural + h_r` while `h_x` rides the wind-augmented `h_c`: at M1's
   1.5 m/s reference the scale is **0.120 → 14.4 s**, just under the note §7 estimate of
   15–35 s for a leaf's areal heat capacity. Both figures are stated because quoting only the
   no-wind one would make the model look better centred on the estimate than it is.

3. **Every level push carries the solver's stored dilution, not just the landscape's.** ADR-0028
   left the pooled / member / class pushes at "dilution is exactly 1 for every mesh key this ADR
   ships" with a `NOTE:` saying it is one multiply when that stops being true. It stops being true
   here. `SolarGain_C` for a level-backed MID is multiplied by that level's
   `LastSolvedSolarDilution` (one source — the solver's), read from the SAME
   `ResolveLevelT_C` lookup that gave that MID its base, so a gain and the base it is a
   pattern about cannot come from two different levels.
   - **Which sites** (settled by reading, 2026-09-21): the pooled class / type / inline /
     ambient pushes, their two lazily-minted replays (`FlushMIDsMintedDuringWalk`,
     `GetOrCreateInlineMID`), the member push — and the `bUsesTier1` branch of the BOUND
     per-actor push, which is level-backed too: an undiluted gain there would render a
     coupled body's shaded face `α·Gain·m` below its own no-sun equilibrium — the ADR-0027 6b
     defect by a third route. That last multiply is **LIVE from an AUTHORED route**, as of the
     amendment above. `ParseMaterialThermalOverride` still parses no `AirCouplingScale` key,
     but its first positional token may be a PRESET NAME, and that stamps the whole struct
     (`InOut = GetThermalPresetProperties(P)`) — so `RS_Thermal=vegetation` on an actor with no
     thermal component and no data texture is `bUsesTier1`, owns an ActorOverride level
     carrying the preset's scale 4, and renders a diluted gain. **Measured on the tag route,
     not argued:** level scale 4.00, `LastSolvedSolarDilution` 0.44537, and with the multiply
     deleted the push reads the undiluted 33.1076 against the 14.7450 owed
     (`RealisticSensors.Thermal.SolarShape.PatternGain` block (g),
     `AutomationPreset_RED2_fb79d5a.log`). Block (f) keeps the C++/Blueprint route beside it.
     (An earlier draft of this bullet called the multiply defensive, correctly for the build
     that had reverted decision 5; it is no longer.) `CachedPushSolar_C` stays the UNDILUTED
     environment gain, because the pools are several different levels and the replays reach
     their keys at a different time.
   - The COMPONENT branch of that push keeps its ADR-0028 `DEBT` (a component is not a
     level; its dilution comes from source coupling, and the proper version pushes the
     realised rise).

4. **A mesh LEVEL may carry `GroundThermalInertia_tiu` too.** ADR-0028 decision 5 shipped it for
   the landscape only and named meshes resting on the ground as the follow-up. M1 r3 shows why it
   is not cosmetic: the dirt ROAD is a mesh, has no ground term, and reads as a dark (cold) stripe
   across warm soil at 05:00. The mechanism is already per-`FMaterialThermal` and the seed already
   runs for every level; what was missing is decision 3 (its pattern gain must be diluted). With
   that in, a type whose material sets `P > 0` gets force-restore ground storage exactly as the
   landscape does, including the derived τ. Which types set it is CONTENT, below.
   - **CONFIRMED BY READING, and nothing had to be fixed** (2026-09-21). `ResolveLevelInputs`
     reads `L.Mat.GroundThermalInertia_tiu` for any key; `SeedDeepTemperature` and
     `AdvanceDeep` run over every level; all three τ publishers call `LevelTau_s` with the
     level's own P. The only landscape-only thing was the PUSH. Fenced against a
     landscape-only counterfactual by `RealisticSensors.Thermal.AirCoupling.TypeLevelGround`
     — measured on a TYPE key: `h_g` 6.0300, `T_deep` 26.092 °C, τ 3600.1 s against the Slow
     preset's 14400, dilution 0.73819, and 39.870 °C against its P = 0 twin's 44.650.

5. **Shipped values (DELEGATED — these are defaults with a cited basis, not measurements):**
   from the research note §7, at the 1.5 m/s reference wind —
   needle / scrub canopy `AirCouplingScale` = **7** (≈ 75 W/m²K; range 50–150),
   broadleaf canopy **4** (≈ 45 W/m²K; range 30–60), twigs ≤ 3 cm **3**, trunks **1** (a trunk is
   a thick cylinder with bark mass — its defect is inertia, not coupling).
   - **RS ships `EThermalMaterialPreset::Vegetation` at 4; every other preset is 1; a scene
     that knows its species authors its own number.** The table above stays as the RECOMMENDED
     figures for an author. 4 and not 7 because one preset named "Vegetation" answers for both
     canopy kinds and for every scene that never thought about it: the conservative broadleaf
     end of the band is what a default may assume, and M1's Mediterranean pine and scrub
     author 7 in their own library. `Wood` stays at 1 — a trunk is a thick bark cylinder whose
     defect is inertia, not coupling — and no other preset in the enum denotes thin leaves or
     grass, so no other preset moves.
     - **THE BLAST RADIUS, measured rather than assumed.** The first cut put 4 here and this
       ADR claimed "it changes no existing ASSET". That was FALSE, and the correction is why
       this bullet exists:
       `Content/SensorPresets/CameraSensors/Segmentation/DA_SEG_CARLA.uasset` and
       `DA_SEG_Cityscapes.uasset` are ~1.2 KB NATIVE-CLASS assets that serialise no `Classes`
       array at all: `USemanticPaletteAsset_CARLA::USemanticPaletteAsset_CARLA` rebuilds the
       table through `ApplyThermalPreset(Vegetation)` at LOAD, so the number reaches every
       consumer of those palettes with no asset edit. Re-measured on this change: S09's
       `class_id=9` level at noon moves **47.980 → 31.694 °C**, identical in both modes
       (`S09_Outdoor_{direct,reattach}_fb79d5a-preset.log` against
       `S09_Outdoor_direct_e4d17ce-air3.log`), and **no stage check samples it** — S09 is
       82/82 in both modes and every one of its eight committed pixel baselines is `diff =
       0.00000`, so nothing in that scene RENDERS the class whose level moved 16 °C. The
       right reading of that is not "harmless": it is that the checks were never watching.
     - A consumer project consumes this same RS branch, so a ~16 °C drop in its sunlit
       vegetation-class content at its next pin bump is a CROSS-PROJECT change, and it is the
       one consequence here that no run in this repo can referee. It is recorded, not tested.
     - Fenced by `RealisticSensors.Thermal.AirCoupling.LevelTuple`, which now walks the whole
       enum against an EXPLICIT TABLE (Vegetation → 4, everything else → 1) rather than a
       blanket 1: a preset added without a table entry fails by name, and a value edited on
       either side of the table fails with both numbers printed (red measured both ways in
       `AutomationPreset_RED1_fb79d5a.log`).
     - What content can still do is unaffected: a library or palette asset with a serialised
       `Classes` / `Types` array carries its own values — `UMaterialThermalLibrary`'s
       `ApplyThermalPreset` runs only from `PostEditChangeChainProperty` (editor-only, on a
       preset edit), never at load.
   - M1's library (`DA_MedCoasts_ThermalLibrary`, Mediterranean pine and scrub): `Vegetation` =
     **7**; `Road` gets `GroundThermalInertia_tiu` = **1000** (the landscape's default — a dirt
     road is the same soil) and, since the amendment, `SkyViewFactor` = **1.0** (see the road
     bullet in "What this does NOT fix"). `Wood`, `Stone`, `Water` unchanged. The cliffs
     (`Stone`, rock in the ground) are a fair candidate for a ground term and are deliberately
     NOT touched here: one class at a time, so the checklist rows can be read.

6. **Wire:** `get_thermal_inputs` gains per level/component `air_coupling_scale` and
   `air_extra_h_w_per_m2k`. Schema version `2026-09-20.2` → **`2026-09-21.1`** in both
   `Schema/rs_api.schema.json` and `USensorApiSubsystem::SchemaVersion`. No compatibility
   handling.
   - `air_coupling_scale` is an `FThermalEqInputs` FIELD, so it rides the existing "every
     field, by its C++ name in snake_case" rule and appears on component entries at their
     explicit neutral 1. `air_extra_h_w_per_m2k` joins **`outputs`**, beside `solar_rise_c`,
     for the reason in decision 1: `h_x` is formed from the wind-augmented `h_c` INSIDE the
     blend, so it is a property of the blend and not of the resolution. With
     `provenance.h_c_w_per_m2k` it gives the material's effective air exchange — the quantity
     the research note tabulates — and it lets a reader apportion a dilution between the
     ground term and the coupling instead of inferring it.

## What this does NOT fix, and says so

- **No PHYSICAL transpiration.** A well-watered broadleaf in full sun sheds 100–300 W/m² as
  latent heat, varying with stomatal state, and this ADR models none of it (note §4). What it
  models is the SENSIBLE exchange, and for a dry-season canopy that is most of the story:
  Mediterranean pine and scrub transpire little at 14:00, which is M1.
  - **M1 retired its constant proxy on the owner's call (2026-09-21), so the limit above is
    now literally true of M1.** `DA_MedCoasts_ThermalLibrary`'s `Vegetation` type authored
    `BulkTempOffset_C = −2 °C` as a stand-in for latent cooling, from before the coupling was
    real. **The split is measured, on two M1 flights** (`score_out_r5.txt` / `score_out_r6.txt`,
    the `CLASS TABLE` day rows, 30 frames each): with the constant in, the canopy read
    **23.81 °C against air 26.35 — air − 2.54**; with it retired it reads **25.85 — air − 0.50**.
    The constant was 2.00 K of that 2.54, so the coupled physics was carrying about half a
    degree, not the two-and-a-half the frame appeared to show. (Honest caveat: r5 → r6 also
    carries the climate-humidity change, so it is not a clean A/B — but that change moved the
    sky +1.85 K and the canopy only +2.04 K total, i.e. essentially all of the move is the 2.00 K
    constant, which is what a ×7-coupled leaf should do: it is tied to the air, so a warmer sky
    barely reaches it.) The offset is added OUTSIDE the blend
    (`AdvanceLevels` / `SeedLevelAtEquilibrium`) so — unlike this ADR's weight — it is NOT
    divided by the total weight: a ×7 leaf kept the whole −2 K while its physical sky deficit
    shrank. *(Changed 2026-09-24 by RS ADR-0033's offset fix: the offset is now a SOURCE inside the
    blend, beside the solar rise, so a ×N leaf keeps `offset·W_env/H` of it — about a third for
    the `Vegetation` preset's −2 K at ×4. The measurement above predates that and stands as
    recorded; the preset's −2 now reaches a coupled leaf diluted, which is the direction this
    paragraph argued for.)* Now **−2 → 0** (`M1_library_{edit,readback}_af341f3-content.log`; cold read-back in
    a second process, no other type or field moved). The owner decided the WHAT; the number and
    the measurement are this session's.
  - **The `Vegetation` PRESET keeps its −2 °C, and that is not an inconsistency.** The preset
    answers for every scene including ones that never thought about water — irrigated lawn,
    temperate broadleaf in leaf — where a crude latent term is closer than none. A scene that
    knows its species is dry authors its own number, exactly as M1 authors ×7 over the preset's
    ×4. `NOTE:` at both code sites says which is which.
- **The rest of the shade deficit is the sky.** The coupling removes 70–81 % of the shaded-canopy
  deficit (note §7: −4.8 K → −0.9…−1.5 K); what remains is the constant 8 °C sky and diffuse
  solar the model does not have. The live-sky ADR is next and separate.
- **One scale per material type, at one reference wind.** The real coefficient goes as
  `sqrt(u/d)`; ours rides the generic `v^0.8` law times a constant. In-canopy wind attenuation is
  folded into the constant, not modelled.
- **A canopy's sky view** (both leaf faces radiate; the lower one sees ground and leaves near air
  temperature) stays whatever the material's `SkyViewFactor` says. Untouched here.
- **M1's `Road` now reads WARMER than the soil beside it, and the cause is its SKY VIEW, not
  this ADR.** Measured on the r4 flight (`flight_c_M1_direct_77aa987-air.log` lines 54 and
  406; the same numbers in `score_out_r4/flight_c_levels_{Day14,PreDawn05}.json`): 14:00 Road
  **46.960** against the landscape's **40.471**, 05:00 Road **19.966** against **17.84**. The ground term (decision 4) compresses its swing as designed; what puts
  it ABOVE the soil is that M1's library authored `SkyViewFactor = 0.5` for `Road` where the
  landscape uses 1.0 — a flat road sees the whole sky, so 0.5 was understating its radiative loss
  in both directions. **FIXED in the amendment, as CONTENT: `Road.SkyViewFactor` 0.5 -> 1.0 in
  `DA_MedCoasts_ThermalLibrary`** (`M1_library_{edit,readback}_fb79d5a_roadsky.log`; the
  read-back is a cold load in a second process, and no other type or field moved). No RS code is
  involved — the struct default stays 0.5, and the `RS_Thermal=` grammar still cannot reach the
  field (`TODO(scope)` at `ParseMaterialThermalOverride`). **The 05:00 and 14:00 road numbers
  above are PRE-fix and are not re-measured here**: they come off an M1 flight, which is scored
  separately, and this change is left for that scoring to read.
- **No stage referees a DILUTED mesh pattern in a render.** S14's sphere is `Stone` at scale 1, so
  its slope check passes with or without decision 3. A unit test fences the pushed value; the
  render-level referee needs an authored stage object with scale > 1 (`TODO(stage):`), and M1's
  own canopy numbers are the first measurement.

## Consequences

- **No stage CHECK moves, and exactly ONE stage NUMBER does: S09's `class_id=9` noon level,
  47.980 → 31.694 °C.** Re-measured after the amendment, on `fb79d5a` + this change, five
  stages in both modes: **S09 82/82, S07 14/14, S13 43/43, S14 40/40, S10 6/6** — ten runs,
  ten green (`*_fb79d5a-preset.log`). S07 and S13 are digit-for-digit identical to
  `staircase_e4d17ce` on every printed result line, which is the statement worth having: the
  `Vegetation` preset reaches a level only where a scene's content carries that class, and
  those two carry none. What else differs in the diff is not this change:
  - **S09**: besides the class-9 level, only capture FRAME NUMBERS (`000111` → `000112` and
    the like). All eight pixel baselines read the same diff as before to five decimals
    (0.00000 direct; 0.00009 / 0.00020 / 0.00053 reattach), off different source frames —
    nothing rendered moved, so **no baseline was regenerated**.
  - **S14**: the landscape level reads 41.201 (residual −0.045) instead of 41.193 (−0.037).
    That is the 8 mK SETTLE spread this ADR already documents below, not a physics move, and
    the A/B is clean: both of these runs report `iters=30 max_delta=0.0100` where
    `staircase_e4d17ce` reported `iters=1 max_delta=0.0000`, and every S14 number here —
    41.201, lit 41.995, gap 20.212, GREEN residual −0.058, cvar step +0.842 — is
    digit-for-digit `staircase_b4819ef`, a DIFFERENT build that took the same settle path.
    S14 holds no vegetation-class content.
  - **S10**: the two animated-body masks count 2711 / 3008 px against 2892 / 3033, with
    spreads 10.89 / 6.11 against 10.80 / 5.95. That is the stage's known skeletal-frame
    identity wobble — 6/6 in both modes, and S10 likewise has no vegetation content.
  - **The S14 spread in full, measured before the amendment and unchanged by it.**
    S14's wedge-phase `plane :` line reports the landscape level as **41.201 °C (residual
    −0.045)** in some runs and **41.193 (−0.037)** in others — an 8 mK spread that is NOT this
    ADR: the same committed build produces both. Measured across six runs, the value is
    perfectly correlated with the SETTLE and not with the build: every run whose solve reports
    `iters=30 max_delta=0.0100` reads 41.201 (`staircase_b4819ef` both modes,
    `*_77aa987-air`, `*_77aa987-air2`, `*_e4d17ce-air3` REATTACH, and a fresh run on the
    committed `7a2b53f`), and every run reporting `iters=1 max_delta=0.0000` reads 41.193
    (`staircase_e4d17ce` both modes, `*_e4d17ce-air3` DIRECT) — the two modes of ONE build
    landing on opposite values is what rules a code change out.
    The mechanism is the stop condition, and S14's own comment states its size: the solve ends
    when a STEP moves a level by less than `tolerance_c`, which bounds `|T_eq − T|` at
    `tol·τ/dt` = 0.01 × 3578 / 600 ≈ **0.06 °C** for the landscape. A solve that enters already
    at equilibrium stops at 0 (41.193 IS `T_eq`); one that has to march stops up to 60 mK short
    (41.201). Whether it enters equilibrated depends on the run's prior history, not on this
    ADR. Not a defect and not fixed here: the residual CHECK's tolerance is far wider and S14 is
    40/40 in both modes either way.
  - **The pushed base and the reported level are the same number** — the question that would
    have made this a contract violation. Both are `Level->T_C` read through one accessor in the
    same frame, and the rendered mean is `41.156` in EVERY run above, unmoved, because the
    thermal EXR is fp16: at 41 °C its step is 32/1024 ≈ **0.031 °C**, so an 8 mK base change
    cannot alter a single encoded pixel. The residual moves only because it is `mean − level`
    with the mean pinned by the encode grid.
  - **`scale = 1` is still bit-identical in the BLEND**, which is the claim decision 1 actually
    makes: `h_x` is exactly 0, both accumulators are untouched, and the fence is a
    zero-tolerance assertion that the total weight is still `W_env`
    (`AirCoupling.IdentityAtScaleOne`) — an off-by-one probe reds it and
    `Equilibrium.GoldenScenarios` with it. It stays true after the amendment, and S07 and S13
    reading digit-for-digit identical on every result line is what demonstrates it on a whole
    scene: `Vegetation` is the only preset that moved, so every key in those two stages is
    still at scale 1 and still bit-identical (S07 rock-cluster 16.36 / 17.33 / 33.30 / 30.39 /
    22.57 / 19.00, P2 Δ 14.84, std 7.231, min ε 0.910, terrain 37.34, unmoved).
  - The full staircase on the committed `e4d17ce` — the last build before the amendment — adds
    **S06 3/3 and S10 6/6 in both modes** (`staircase_e4d17ce/staircase_{direct,reattach}.txt`),
    S10 direct included, which had been the flaky one. S00–S06, S08, S11 and S12 are NOT re-run
    against the amendment: unrun, and named as such. The argument that they are unaffected is
    the one above (only a vegetation-class key moves), not a measurement.
  - **No pixel baseline is regenerated under this ADR**, amendment included.
- A stage that LATER authors a coupled type will move: shaded foliage warmer toward air, sunlit
  foliage cooler. RELATIONSHIP checks must hold unchanged; an absolute band gets re-derived or
  handed to the owner, never loosened.
- M1 checklist row A5 (canopy > shaded understory) becomes passable for the right reason, and
  the road stops reading as a cold stripe at night.

## Considered options

- **Scale `h_c` inside `W_env`** — simpler, but the solar rise would NOT shrink (it is calibrated
  per `W_env`), so sunlit leaves would stay slab-hot while shaded ones warmed; rejected.
- **A per-material absolute `h_c`** — ignores wind; the multiplier keeps the wind law. Rejected.
- **Live sky temperature first** — more general, but it moves every class and the night rows at
  once; this change touches only the class that fails, so its effect can be read. Next ADR.
- **A latent (transpiration) term** — the physically complete answer for irrigated vegetation;
  needs stomatal state the scene does not have. Recorded as the limit above.

## Appendix — derivation and worked tables (folded from the research note, 2026-11-02)

Copied verbatim from the research note "Foliage-to-air coupling (leaf and twig convective coefficients) — research
note" (2026-09-21), which is kept in the archive and is not in the public repository. It holds the note's §0 (the
access ledger), §1 (leaf boundary-layer conductance, §1.1–1.3), §2 (wind inside a canopy), §3 (measured
leaf-minus-air temperatures), §4 (what omitting transpiration gets wrong), §5 (two-sided exchange and the effective
sky view), §6 (thin woody parts), §7 (the mapping to the consumer's model) and its References, under their own
section numbers, so "note §N" above or in the code is §N here; its headings are one level deeper. Left out: "What
would change these conclusions". "Mine" and "MY" in the text are the note's author's.

### 0. Access ledger — what was actually opened

| Source | Access | Used for |
|---|---|---|
| Leuzinger & Körner 2007, Agric. For. Meteorol. 146, 29–37 | **Opened in full** (PDF hosted by the camera vendor, text-extracted) | Table 1, abstract, §3.2, §3.4, §4 — canopy ΔT by species, boundary-layer resistances |
| Muller et al. 2021, New Phytol. 232, 2254–2266 | **Opened as the bioRxiv v2 full text, through a summarising fetch tool** (not the typeset journal version; numbers not read by eye) | Pinus halepensis ΔT, H and LE under drought vs irrigation |
| Still et al. 2022, PNAS 119, e2205682119 | **Opened in full** (Europe PMC XML) | Day/night sign of canopy − air; slopes > 1; leaf-size dependence |
| Woods, Saudreau & Pincebourde 2018, Ecol. Evol. 8, 5206–5218 | **Opened in full** (Europe PMC XML) | Shaded foliage near air; structure > physiology (a MODEL study, RATP) |
| Dupont et al. 2025, J. Exp. Bot. 76, 5791–5813 | **Opened in full** (Europe PMC XML) | In-canopy wind profile (quotes Campbell & Norman Eq. 5.4, Goudriaan 1977); ×1.5 turbulence factor attributed to Jones 2013 |
| Leigh et al. 2017, Plant Cell Environ. 40, 237–248 | **Opened** (OSTI accepted manuscript; abstract + methods read) | Nobel's `δ = 4.0·sqrt(l/v)` as quoted; larger leaves → larger ΔT |
| Albrecht et al. 2019, Front. Plant Sci. 10, 1684 | **Opened through a summarising fetch tool** (numbers not read by eye) | Measured whole-leaf heat-transfer coefficients |
| Martin et al. 1999, Tree Physiol. 19, 435–443 | **Opened through a summarising fetch tool** | Abies shoot conductance vs wind; needle ΔT |
| medfate reference book ch. 11 (De Cáceres et al., online) | **Opened through a summarising fetch tool** | `g_Ha = 0.189·sqrt(u/d)`, `d = 0.72·width`, cited to Campbell & Norman 1998 |
| CLM5 / CTSM Technical Note §2.5 (online) | **Opened through a summarising fetch tool** | `r_b = (1/C_v)·(U_av/d_leaf)^(−1/2)`, `C_v = 0.01 m s⁻¹ᐟ²`, `d_leaf = 0.04 m` |
| Churchill–Bernstein equation | **Wikipedia article opened**; the 1977 paper NOT accessed | Cylinder correlation: **UNVERIFIED-AGAINST-PRIMARY** |
| Campbell & Norman 1998 | **Not accessed** (Springer paywall) | `0.135`, the ×1.4 factor, `0.72·w`: **UNVERIFIED-AGAINST-PRIMARY**; cross-checked by my own derivation (§1.2) and by medfate's 0.189 = 1.4 × 0.135 |
| Monteith & Unsworth 2013; Gates 1980; Nobel 1999/2009; Jones 2013 | **Not accessed** | Anything attributed to them is second-hand or recalled: **UNVERIFIED-AGAINST-PRIMARY** |
| Schuepp 1993, New Phytol. 125, 477–507 | **Abstract only, via search-result text** (Wiley) | Pointer; one sentence of characterisation |
| Jordan & Smith 1994, Agric. For. Meteorol. (night leaf temperatures) | **Abstract only, via search-result text** (ScienceDirect returned 403) | Night depression, flagged |
| Cionco 1972, Boundary-Layer Meteorol. 3, 255 | **Search-result text only** (ADS returned 405) | Attenuation-index values, flagged |
| Linacre 1964/1967; Gates 1968; Jackson et al. 1981; Idso et al. 1981; Ansari & Loomis 1959; Hilpert 1933 | **Not accessed** | Pointers; any number comes through a named secondary |

"Summarising fetch tool" means the page was read by a small model that reported numbers back; a
mis-report is possible, so treat those rows as one notch below "read by eye". Air properties used in
every worked number of mine (20 °C, sea level): `k = 0.0257 W m⁻¹ K⁻¹`, `ν = 1.51e-5 m² s⁻¹`,
`Pr = 0.71`, molar density `ρ̂ = 41.6 mol m⁻³`, thermal diffusivity `D_H = 2.14e-5 m² s⁻¹`,
molar heat capacity `c_p = 29.3 J mol⁻¹ K⁻¹` (the last as printed in the medfate book).

### 1. Leaf boundary-layer conductance

#### 1.1 The forms in the literature

| Source | Form | Symbols, units | Status |
|---|---|---|---|
| Campbell & Norman 1998, ch. 7 | `g_Ha = 0.135·sqrt(u/d)` | `g_Ha` mol m⁻² s⁻¹ for ONE face; `u` m s⁻¹; `d` m characteristic dimension, `d = 0.72·w` (leaf width) | UNVERIFIED-AGAINST-PRIMARY |
| Campbell & Norman, outdoor use | multiply by 1.4 for ambient turbulence → `0.189·sqrt(u/d)` | same | 0.189 and `d = 0.72·w` VERIFIED as printed in the medfate book, which cites C&N; the split into 0.135 × 1.4 is recalled |
| Monteith & Unsworth | `Nu = 0.60·Re^0.5`, laminar flat plate; field leaves exchange ~1.5–2× faster | `Nu = h·d/k`, `Re = u·d/ν` | UNVERIFIED-AGAINST-PRIMARY (recalled). Dupont et al. 2025 (opened) say M&U "retain the laminar assumption" while "some models apply correction factors (e.g. ×1.5; Jones, 2013)" |
| Nobel 1975 / 1999 | `δ = 4.0·sqrt(l/v)` | `δ` mean boundary-layer thickness mm; `l` m leaf length downwind; `v` m s⁻¹; "4.0" has units mm s⁻⁰·⁵ | VERIFIED as quoted by Leigh et al. 2017 Eq. 1; Nobel not opened |
| CLM5 Tech Note Eq. 2.5.135 | `r_b = (1/C_v)·(U_av/d_leaf)^(−1/2)`, `C_v = 0.01 m s⁻¹ᐟ²`, `d_leaf = 0.04 m` for every plant type | `r_b` s m⁻¹; `U_av` wind incident on leaves, set equal to friction velocity `u*` | VERIFIED via fetch tool |
| Schuepp 1993 | review: leaf exchange is described by "largely empirical adaptations of engineering models derived for flat plates" | — | abstract text only |
| Gates 1980 | — | — | not accessed; no number taken from it |

Transition to a turbulent boundary layer on an isolated plate in laminar flow needs ~30 m s⁻¹ for a
5 cm plate, but in turbulent outdoor air and on real leaves it begins as low as 0.7–1.35 m s⁻¹
(Dupont et al. 2025, citing Grace & Wilson 1976, Grace 1978, Brenner & Jarvis 1995). That is the
physical reason for the 1.4–2× field factors: the laminar formula is a floor outdoors.

#### 1.2 Unit conversion and a consistency check (mine)

A molar conductance carries heat as `H = c_p·g·ΔT`, so

    h [W m⁻² K⁻¹] = c_p [J mol⁻¹ K⁻¹] · g [mol m⁻² s⁻¹] = 29.3·g
    C&N laminar, one face:   h = 29.3 × 0.135·sqrt(u/d) = 3.96·sqrt(u/d)
    C&N outdoor,  one face:  h = 29.3 × 0.189·sqrt(u/d) = 5.54·sqrt(u/d)
    per unit ONE-SIDED leaf area, BOTH faces exchanging:  h_leaf = 2 × 5.54 = 11.1·sqrt(u/d)   (7.9 laminar)

Check 1 — the 0.135 is just the textbook laminar plate. From `Nu = 0.664·Re^0.5·Pr^(1/3)`:
`g = Nu·ρ̂·D_H/d = 0.664·ρ̂·D_H·Pr^(1/3)/sqrt(ν) · sqrt(u/d) = 0.1357·sqrt(u/d)`. Matches to three figures.
Check 2 — Monteith & Unsworth's form: `h = 0.60·k/sqrt(ν)·sqrt(u/d) = 3.97·sqrt(u/d)`. Same number
(0.664·Pr^(1/3) = 0.592 ≈ 0.60). The two texts are one correlation in two unit systems.
Check 3 — Nobel: `h = k/δ = 0.0257/(4.0e-3·sqrt(l/v)) = 6.4·sqrt(v/l)` per face, i.e. 1.6× the laminar
plate — Nobel's 4.0 already sits inside the 1.4–2× field band.
Check 4 — CLM: `h = ρc_p/r_b = 1186 × 0.01·sqrt(U/d) = 11.9·sqrt(U/d)` per face, 3× laminar, but applied
with `U = u*` (typically 0.1–0.3 of the reference wind), which pulls it back into the same range.
CLM multiplies by two-sided area elsewhere in the same section — recalled, not re-read.

#### 1.3 Worked values (mine, from the formulas above)

`h` in W m⁻² K⁻¹. "two faces" = per unit one-sided leaf area, which is the basis the consumer's
per-surface balance needs (the absorbing and emitting area is one-sided; both faces convect).

| d [cm] | u [m s⁻¹] | Re | one face, laminar (C&N / M&U) | one face ×1.4 (C&N outdoor) | **two faces ×1.4** | two faces, Nobel |
|---|---|---|---|---|---|---|
| 1 | 0.5 / 1.5 / 3 | 330 / 990 / 2 000 | 28 / 48 / 69 | 39 / 68 / 96 | **78 / 136 / 192** | 91 / 157 / 223 |
| 3 | 0.5 / 1.5 / 3 | 990 / 3 000 / 6 000 | 16 / 28 / 40 | 23 / 39 / 55 | **45 / 78 / 111** | 53 / 91 / 129 |
| 5 | 0.5 / 1.5 / 3 | 1 700 / 5 000 / 9 900 | 13 / 22 / 31 | 18 / 30 / 43 | **35 / 61 / 86** | 41 / 70 / 100 |
| 10 | 0.5 / 1.5 / 3 | 3 300 / 9 900 / 20 000 | 9 / 15 / 22 | 12 / 21 / 30 | **25 / 43 / 61** | 29 / 50 / 70 |
| generic flat surface `4 + 5·v^0.8` | 0.5 / 1.5 / 3 | — | 6.9 / 10.9 / 16.0 | | | |

Conifer needle, treated as a cylinder in cross-flow (Churchill–Bernstein, §6), per unit needle SURFACE:
1 mm: 80 / 133 / 185; 2 mm: 55 / 93 / 130 at 0.5 / 1.5 / 3 m s⁻¹ (Re 33–400). For a convex needle both
convection and long-wave scale with the whole surface, so this `h` pairs directly with `h_r`. Needles
on a shoot shelter each other, so an isolated-needle value is a ceiling for a shoot (direction certain,
size not sourced here).

**Measured, for scale.** Martin et al. 1999 (fetch-tool report): Abies amabilis branch conductance to
heat rose "from approximately 10 mm s⁻¹ at low wind speeds (< 0.1 m s⁻¹) to over 150 mm s⁻¹ at wind
speeds of 2.0 m s⁻¹" — ×ρc_p ≈ 1 190 J m⁻³ K⁻¹ gives ~12 to ~180 W m⁻² K⁻¹ (my conversion; their area
basis not checked). Albrecht et al. 2019 (fetch-tool report): TOTAL leaf heat-transfer coefficient
(convective + long-wave + evaporative, both faces) of dark-adapted barley and bean leaves ~30–36 at
0 m s⁻¹ and ~50–60 W m⁻² K⁻¹ at 1.2 m s⁻¹; they note their fitted constants were "considerably higher
than reported previously for artificial leaves in a laminar air flow". Leuzinger & Körner 2007 (read):
boundary-layer resistance to water vapour back-calculated from crown temperatures, "3–24 s m⁻¹" for
conifers and "33–64 s m⁻¹" for broadleaves — as conductances ~50–400 and ~18–36 W m⁻² K⁻¹ (my
conversion); the authors warn the values "are to be interpreted in relative rather than in absolute
terms". Every one of these is above the generic 10.9; the broadleaf crown values sit BELOW the
single-leaf theory at the reference wind, which is the in-canopy wind reduction of §2 showing up.

### 2. Wind inside a canopy

Exponential profile, as quoted by Dupont et al. 2025 (opened) from Campbell & Norman Eq. 5.4:

    u(z) = u_top · exp[ a·(z/h − 1) ]        a = (0.2·LAI·h/m)^0.5 ,  m = (4·w·h/(π·LAI))^0.5   (Goudriaan 1977, as quoted)

`u_top` wind at canopy height `h`; `a` attenuation coefficient; `m` mean distance between leaves;
`w` leaf width. Typical `a` (Cionco 1972 — search-result text only, UNVERIFIED-AGAINST-PRIMARY):
2.5–2.8 oats/wheat, 2.0–2.7 mature corn, 1.3 sunflower, 1.0–1.1 larch and small evergreens, 0.4 citrus
orchard; overall range ~0.3–3.

| a | u/u_top at z/h = 0.75 | at z/h = 0.5 |
|---|---|---|
| 0.4 (open orchard / sparse scrub) | 0.90 | 0.82 |
| 1 (open conifer) | 0.78 | 0.61 |
| 2 (dense crop / closed broadleaf) | 0.61 | 0.37 |
| 3 | 0.47 | 0.22 |

(table mine). The reference wind is also not `u_top`: a 1.5 m s⁻¹ wind at 2 m over open ground is LESS
than the wind at the top of an 8 m tree and MORE than the wind at the top of 1 m scrub. For the leaves a
downward- or oblique-looking thermal sensor sees — the outer shell of the crown — a working value of
**u_leaf ≈ 0.5–1.0 × the reference, i.e. 0.75–1.5 m s⁻¹**, is defensible; deep-crown leaves see 0.3–0.6 m s⁻¹.
CLM's choice of `U_av = u*` is the same idea in a different costume. Because `h ∝ sqrt(u)`, halving the
wind costs only 29 % of `h`: the result is not sensitive to this choice.

### 3. Measured leaf-minus-air temperatures

| Condition | ΔT = T_leaf − T_air | Source, access |
|---|---|---|
| Sunlit thin leaves, still air / moderate wind (5 m s⁻¹) | "ca. 6–10 K" / "ca. 3–5 K" — "a rule of thumb that is still widely valid" | Ansari & Loomis 1959 as quoted by Leuzinger & Körner 2007 (read); primary not accessed |
| Sunlit crowns, well watered, 25.0 °C air, clear midsummer 11:30, little wind, net radiation 642 W m⁻² | Larix 0.3, Prunus 1.7, Pinus 2.0, Quercus 2.4, Picea 2.8, Carpinus 4.5, Fagus 4.6, Tilia 4.8 K; within-crown range 6–9 K (conifers, open crowns) and 10–12 K (dense broadleaves) | Leuzinger & Körner 2007 Table 1 (read) |
| Same study, "shaded understorey" | excluded from the means as the cold end ("black colour") of the images; crown minima 23.3–25.1 °C at 25.0 °C air, i.e. **−1.7 to +0.1 K** | same, Table 1 T_min column (read; reading minima as shaded leaves is MY interpretation) |
| Pinus halepensis, semi-arid Mediterranean forest (Yatir), summer, air ~31 °C, wind ~3.2 m s⁻¹ above canopy | ~2 K mid-summer days for BOTH drought-exposed and irrigated trees although transpiration differed 10-fold; max > 4.5 K (drought) vs ≈ 4 K (irrigated) at 1 000 W m⁻²; **shaded needles < 2 K all day**; high turbulence → ~1 K inside canopy, ~0.5 K at the top | Muller et al. 2021 (bioRxiv full text via fetch tool); search-result text of the journal abstract gives 2.4 ± 0.6 (drought) and 3.0 ± 0.8 K (irrigated) at > 600 W m⁻² |
| Forest canopies, six North/Central American sites, thermal cameras, a full growing season each | "canopy leaves are warmer than air during most of the day and only cool below air in mid to late afternoon"; slopes of T_can vs T_air > 1 at all sites; leaves "generally colder (nighttime) and warmer (daytime) than air"; semi-arid sites show "strong nighttime radiative cooling" driving T_can "well below T_air" into the morning; less scatter for needleleaf than broadleaf | Still et al. 2022 (read). No single ΔT figure was extracted — the paper reports slopes and hysteresis |
| Model study (RATP voxel canopy, 10–40 °C, 200–1 200 W m⁻², 0–5 m s⁻¹) | "Shaded portions were always close to ambient air temperature"; top-of-canopy median ~5 °C above whole-canopy median at low wind | Woods et al. 2018 (read) — a MODEL result with transpiration included, not a measurement |
| Clear calm night, subalpine herb, leaf ~2 cm, sky long-wave as low as 230 W m⁻² (sky < −20 °C) | simulated depressions "of over 6 °C below air temperature"; sensitivity to wind rises sharply below 0.4 m s⁻¹ | Jordan & Smith 1994 — abstract via search-result text only, UNVERIFIED |
| Water-stressed vs well-watered crops (CWSI framework: Idso et al. 1981; Jackson et al. 1981) | lower baseline falls with vapour-pressure deficit (well-watered canopies BELOW air in dry air); upper, non-transpiring limit "a near-horizontal line" a few K above air | framework from search-result text only; NO numbers taken — primaries not accessed |
| Linacre 1964/1967 "limited homeothermy" (leaves cooler than air above ~30 °C) | as described by Still et al. 2022, who test and REJECT it at canopy scale for forests | Linacre not accessed |

Reading for a Mediterranean pine/scrub scene at 26 °C air: sunlit canopy +1 to +4 K, shaded canopy
−1 to +2 K, clear night 0 to −3 K (more only in calm, dry, open-sky conditions). Broadleaf crowns run
hotter and more variable than needle crowns; canopy DENSITY matters as much as leaf size (Leuzinger's
main finding: Prunus with 41 mm leaves ran cooler than Picea with 1.2 mm needles).

### 4. What omitting transpiration gets wrong

- **Size of the term.** Muller et al. 2021 (fetch-tool report), highest radiation bin, net radiation
  ~330 W m⁻²: LE ≈ 85 W m⁻² irrigated vs ≈ 8 W m⁻² drought-exposed; H ≈ 245 vs ≈ 326 W m⁻². Leuzinger's
  broadleaves had stomatal conductances 207–343 mmol m⁻² s⁻¹ at "close to maximum transpiration";
  Albrecht et al. 2019 report the evaporative share of total leaf heat transfer as ~45 % in still air
  and 21–26 % at 1.2 m s⁻¹. A well-watered sunlit broadleaf typically sheds 100–300 W m⁻² as latent heat
  (the range is the usual textbook one — not taken from an opened source; treat as order of magnitude).
- **What it is worth in °C (mine).** `ΔT_LE = LE/(h_c,eff + F·h_r)`. At the §7 broadleaf coupling
  (49 W m⁻² K⁻¹ total) 100–300 W m⁻² is **2–6 K**; for irrigated pine, 85 W m⁻² at 79 W m⁻² K⁻¹ is ~1 K;
  for drought-stressed Mediterranean pine or scrub in summer, 8 W m⁻² is 0.1 K — nothing.
- **Direction of the bias after raising h_c.** Sunlit, well-watered broadleaf: modelled too HOT by
  roughly 2–4 K (it behaves like a fully stressed, stomata-closed leaf — the CWSI "upper baseline").
  Sunlit needle canopy and summer-dry scrub: about right, because real ones dissipate almost entirely
  by sensible heat (Muller's central result). Shaded leaves: about right to slightly warm (< 1 K) —
  low radiation means low transpiration. Night: no bias (stomata closed). Irrigated turf/crops in dry
  air are the one class that really runs below air by day, and this change cannot produce that.
- **Related observation.** Muller's drought-exposed trees matched the irrigated trees' ΔT with a
  ">30 % decrease" in resistance to heat transfer — real canopies adjust coupling, not only transpiration.

### 5. Two-sided exchange and the effective sky view (mine, simple geometry)

No opened source gives a leaf "effective sky view factor"; leaf energy-balance models instead write the
two hemispheres separately (the tealeaves model summary, opened via fetch tool, uses T_sky above and
T_air below). Per unit ONE-SIDED leaf area, for a roughly horizontal leaf:

    convection:  2·h_side·(T_air − T)
    long-wave:   h_r·[ F_up·(T_sky − T) + (1 − F_up)·(T_canopy − T) ]   upper face
               + h_r·( T_below − T )                                     lower face

With `T_canopy ≈ T_below ≈ T_air` (shaded understorey, by day, within 1–2 K of air — §3), the lower
face and the non-sky part of the upper face are extra COUPLING TO AIR, not to sky:

    h_c,eff = 2·h_side + (2 − F_up)·h_r         sky term unchanged:  F_up·h_r·(T_sky − T)

The consumer's balance already carries `F·h_r` toward sky and, as described, nothing for the `(1 − F)`
part. The minimal consistent statement is therefore: fold `h_r` for the lower face (5.9) into the
foliage `h_c` override; adding the further `(1 − F)·h_r` (2.0) is within the noise. Equivalent
"effective sky view per unit TOTAL leaf surface" = F_up/2: **0.33 for a top-of-canopy leaf with
F_up = 0.66, and ≤ 0.1–0.2 inside the crown**, where the upper face mostly sees other leaves. By day the
ground below can be 10–25 K ABOVE air, so treating `T_below = T_air` is conservative (real lower faces
gain heat). Ratio that controls the shaded offset: `F_up·h_r/(h_c,eff + F_up·h_r)` = 0.26 with the
generic 10.9 but **0.07** for a 5 cm leaf — the whole effect in one number.

### 6. Thin woody parts

Cylinder in cross-flow, `Nu_D = h·D/k`, `Re_D = u·D/ν`:

- Churchill & Bernstein 1977 (as printed on Wikipedia — UNVERIFIED-AGAINST-PRIMARY), valid `Re·Pr ≥ 0.2`,
  properties at film temperature:
  `Nu_D = 0.3 + 0.62·Re^(1/2)·Pr^(1/3)/[1 + (0.4/Pr)^(2/3)]^(1/4) · [1 + (Re/282 000)^(5/8)]^(4/5)`
- Hilpert 1933 piecewise `Nu = C·Re^m·Pr^(1/3)` with (C, m) = (0.911, 0.385) for Re 4–40;
  (0.683, 0.466) for 40–4 000; (0.193, 0.618) for 4 000–40 000; (0.027, 0.805) for 40 000–400 000 —
  RECALLED from the standard heat-transfer text (Incropera & DeWitt), not opened: UNVERIFIED.
- Monteith & Unsworth's cylinder table, RECALLED, UNVERIFIED: `Nu = 0.62·Re^0.47` (Re 40–4 000),
  `0.17·Re^0.62` (4 000–40 000), `0.024·Re^0.81` (4e4–4e5). My check: these are Hilpert's constants with
  `Pr^(1/3) = 0.892` folded in (0.683 → 0.61, 0.193 → 0.17, 0.027 → 0.024), so the two are one data set.

Worked `h_c` [W m⁻² K⁻¹ per unit cylinder surface], Churchill–Bernstein, smooth cylinder, no turbulence
enhancement (mine):

| D | Re at 0.5 / 1.5 / 3 m s⁻¹ | h_c at 0.5 / 1.5 / 3 m s⁻¹ | vs generic 6.9 / 10.9 / 16.0 |
|---|---|---|---|
| 1 cm (twig) | 330 / 990 / 2 000 | 24 / 41 / 58 | ×3.5–3.8 |
| 5 cm (branch) | 1 700 / 5 000 / 9 900 | 11 / 19 / 28 | ×1.5–1.7 |
| 20 cm (trunk) | 6 600 / 20 000 / 40 000 | 5.5 / 10 / 15 | ×0.8–1.0 |
| 40 cm (trunk) | 13 000 / 40 000 / 79 000 | 4.0 / 7.7 / 12 | ×0.6–0.75 |

Rough bark and ambient turbulence raise these (same physics as the leaf ×1.4–2), so for trunks the
generic flat-surface value is, by luck, about right. But a trunk is not an equilibrium surface: bark
over wet sapwood is a thermally massive cylinder, its sunlit and shaded sides differ by many K, and it
lags the air by hours — it needs a storage term like the ground note's (2026-09-20), not a coupling
change. Twigs and small branches (≤ 2–3 cm) are the opposite: strongly coupled AND low mass, so they
belong with foliage. No bark thermal property was sourced for this note.

### 7. Mapping to the consumer's model — MY derivation, not from any paper

Balance (consumer's, linearised): `0 = h_c(T_air − T) + F·h_r(T_sky − T) + S_abs`, so

    T − T_air = [ F·h_r·(T_sky − T_air) + S_abs ] / ( h_c + F·h_r )

With `h_r = 5.9`, `F = 0.66` the generic `h_c = 10.9` gives −4.83 K at air 26.35 / sky 8 °C. The consumer
reports −5.4; their ε or `h_r` differs slightly from these round numbers — the ratios below are what carry over.

**Recommended effective coefficients** (per-material-type override, or a multiplier on `4 + 5·v^0.8`
so the wind dependence is kept — its `v^0.8` is steeper than the leaf `v^0.5`, harmless over 0.5–3 m s⁻¹):

| Type | Basis | h_c,eff [W m⁻² K⁻¹] at v = 1.5 | multiplier | plausible range |
|---|---|---|---|---|
| (a) Broadleaf canopy | d = 5 cm, u_leaf = 0.75 m s⁻¹ (half the reference), C&N ×1.4, two faces = 43; + lower-face long-wave 5.9 | **45** | **×4** | 30–60 (Leuzinger's crown-scale 18–36 sets the low end; d = 3 cm at full wind the high end) |
| (b) Needle / sclerophyll scrub canopy | 1.5 mm needle at 0.75 m s⁻¹ ≈ 78 isolated; shoot sheltering down, turbulence up; small (1–2 cm) scrub leaves give 80–135 | **75** | **×7** | 50–150 (Martin's measured branch value ~180 at 2 m s⁻¹ is the high end) |
| (c) Twigs, branches ≤ 3 cm | 1 cm cylinder, 0.75 m s⁻¹, ×1.2–1.4 for roughness/turbulence | **35** | **×3** | 25–45 |
| (c) Trunks, limbs ≥ 20 cm | cylinder 5–10, rough bark raises it | **keep 10.9** | **×1** | 7–12; give them thermal mass instead |

**Resulting equilibrium offsets from air** [K], `S_abs = 0` (fully shaded); canopy F = 0.66, woody F = 0.5:

| h_c | day 26.35 °C, sky 8 | day, sky 13 | night 18.10 °C, sky 8 | night, sky 1 | solar gain [K per 100 W m⁻² absorbed] |
|---|---|---|---|---|---|
| 10.9 generic, canopy | −4.83 | −3.51 | −2.66 | −4.50 | 6.8 |
| 30 (broadleaf low) | −2.11 | −1.53 | −1.16 | −1.96 | 3.0 |
| **45 broadleaf** | **−1.46** | **−1.06** | **−0.80** | **−1.36** | **2.05** |
| 60 (broadleaf high) | −1.12 | −0.81 | −0.62 | −1.04 | 1.6 |
| **75 needle/scrub** | **−0.91** | **−0.66** | **−0.50** | **−0.84** | **1.27** |
| 150 (needle high) | −0.46 | −0.34 | −0.26 | −0.43 | 0.65 |
| 10.9 generic, trunk F = 0.5 | −3.91 | −2.84 | −2.15 | −3.64 | 7.2 |
| **35 twig, F = 0.5** | **−1.43** | **−1.04** | **−0.79** | **−1.33** | **2.6** |

**Sunlit, parametrically.** `ΔT_sun = S_abs/(h_c + F·h_r)` with `S_abs` absorbed short-wave per unit
one-sided area (leaf solar absorptance is about 0.5 across the whole solar band because near-infrared is
mostly scattered — recalled from Campbell & Norman, UNVERIFIED). Examples: `S_abs` = 300 W m⁻² → +6.1 K
(broadleaf 45), +3.8 K (needle 75), +20 K (generic 10.9). Net of the shaded term: broadleaf about
+4.7 K, needle about +2.9 K above air at sky 8 °C. Against §3: measured well-watered broadleaf crowns
+2.4 to +4.8 K, conifers +0.3 to +2.8 K, Mediterranean pine ~+2 to +3 K. So the recommended coefficients
land sunlit canopy inside the measured band WITHOUT transpiration for needle/scrub, and at its hot edge
for broadleaf — consistent with §4's bias statement. The generic 10.9 would put sunlit leaves +15 K or
more above air, which nothing in §3 supports either: the present coupling is wrong in BOTH directions,
and that symmetric failure is the strongest argument that `h_c`, not the sky, is the first thing to fix.

**How much of the shaded deficit this removes.** Of the −4.83 K (consumer's −5.4 K): broadleaf 45
removes 3.4 K (**70 %**), leaving −1.5 K (≈ −1.6 on the consumer's scale); needle/scrub 75 removes 3.9 K
(**81 %**), leaving −0.9 K (≈ −1.0). What remains is owned by: (i) the sky model — moving 8 → 13 °C
(the ground note's §6 humidity-based day value) takes a further 0.25–0.4 K, leaving −1.1 / −0.7 K;
(ii) the diffuse and scattered solar a "shaded" leaf still absorbs — 30–60 W m⁻² is +0.6 to +1.2 K at
2.05 K per 100 W m⁻², enough to close the rest and put shaded canopy at air ±0.5 K, matching §3. If the
consumer's shaded `S_abs` is exactly zero, that is the third fix, after coupling and sky. Relative to
shaded GROUND (ground note §7.5 table: −6.1 to −4.7 K by day with a storage term, F = 1), shaded canopy at −1
to −1.5 K is now WARMER than shaded ground by day, the right way round. At night the canopy sits
0.5–1.4 K below air while open ground with storage runs from 2.2 K below to 0.4 K above — canopy slightly colder than
massive ground under open sky, slightly warmer than low-inertia ground, which is also the observed order.

**Time constant.** A leaf's areal heat capacity is that of ~0.2–0.4 mm of water, ~800–1 700 J m⁻² K⁻¹
(my estimate), so `τ = C/(h_c + F·h_r)` ≈ 15–35 s — far below a 300 s step. Foliage and twigs should
track `T_eq` effectively instantly; a long tuned τ on the foliage level would be a second error.

**What this does not capture.** Transpiration (§4: sunlit irrigated broadleaf and turf 2–6 K too hot;
dry-season Mediterranean canopy unaffected). In-crown wind and sky-view gradients — one number per type
stands for the visible outer shell. Free/mixed convection in calm air: the consumer's constant `4`
keeps `h_c` from collapsing, but the multiplier then scales a term that is not leaf physics; below
~0.3 m s⁻¹ real leaves run hotter in sun and colder at night than this predicts (Jordan & Smith's > 6 K
night depressions live there). Canopy-air temperature differing from the reference air temperature
(by day the air inside a sunlit crown is itself warmed). Leaf angle, flutter, wet or dew-covered
leaves. And the pixel problem: a canopy pixel mixes sunlit leaves, shaded leaves, twigs and gaps to
hot or cold ground, so the rendered canopy spread depends on those fractions as much as on any `h_c`.

### References

- Albrecht, H., F. Fiorani, R. Pieruschka, M. Müller-Linow, C. Jedmowski, L. Schreiber, U. Schurr, and U. Rascher, 2019: Quantitative estimation of leaf heat transfer coefficients by active thermography at varying boundary layer conditions. Front. Plant Sci., 10, 1684. doi:10.3389/fpls.2019.01684
- Campbell, G. S., and J. M. Norman, 1998: An Introduction to Environmental Biophysics, 2nd ed. Springer. doi:10.1007/978-1-4612-1626-1 (not accessed)
- Churchill, S. W., and M. Bernstein, 1977: A correlating equation for forced convection from gases and liquids to a circular cylinder in crossflow. J. Heat Transfer, 99(2), 300–306. doi:10.1115/1.3450685 (not accessed; equation as printed at https://en.wikipedia.org/wiki/Churchill%E2%80%93Bernstein_equation)
- Cionco, R. M., 1972: A wind-profile index for canopy flow. Boundary-Layer Meteorol., 3, 255. https://ui.adsabs.harvard.edu/abs/1972BoLMe...3..255C/abstract (search-result text only; end page not verified)
- CTSM / CLM5 Technical Note, §2.5 "Momentum, Sensible Heat, and Latent Heat Fluxes". https://escomp.github.io/CTSM/tech_note/Fluxes/CLM50_Tech_Note_Fluxes.html
- De Cáceres, M., et al.: The medfate reference book, ch. 11 "Leaf/canopy photosynthesis" (Eqs. 11.1–11.2). https://emf-creaf.github.io/medfatebook/plantphotosynthesis.html
- Dupont, K., T. E. van den Berg, J. Zhang, A. F. Moene, and S. R. M. Vialet-Chabrand, 2025: Beyond the boundary: a new road to improve photosynthesis via wind. J. Exp. Bot., 76(20), 5791–5813. doi:10.1093/jxb/eraf325
- Jordan, D. N., and W. K. Smith, 1994: Energy balance analysis of nighttime leaf temperatures and frost formation in a subalpine environment. Agric. For. Meteorol. https://www.sciencedirect.com/science/article/abs/pii/0168192394900205 (abstract via search-result text only; volume/pages not verified)
- Leigh, A., S. Sevanto, J. D. Close, and A. B. Nicotra, 2017: The influence of leaf size and shape on leaf thermal dynamics: does theory hold up under natural conditions? Plant Cell Environ., 40(2), 237–248. doi:10.1111/pce.12857. Copy read: https://www.osti.gov/servlets/purl/1412871
- Leuzinger, S., and C. Körner, 2007: Tree species diversity affects canopy leaf temperatures in a mature temperate forest. Agric. For. Meteorol., 146, 29–37. doi:10.1016/j.agrformet.2007.05.007
- Martin, T. A., T. M. Hinckley, F. C. Meinzer, and D. G. Sprugel, 1999: Boundary layer conductance, leaf temperature and transpiration of Abies amabilis branches. Tree Physiol., 19(7), 435–443. doi:10.1093/treephys/19.7.435
- Muller, J. D., E. Rotenberg, F. Tatarinov, I. Oz, and D. Yakir, 2021: Evidence for efficient nonevaporative leaf-to-air heat dissipation in a pine forest under drought conditions. New Phytol., 232, 2254–2266. doi:10.1111/nph.17742. Copy read: https://www.biorxiv.org/content/10.1101/2021.02.01.429145v2.full (author list as I recall it — verify against the DOI)
- Schuepp, P. H., 1993: Tansley Review No. 59. Leaf boundary layers. New Phytol., 125, 477–507. doi:10.1111/j.1469-8137.1993.tb03898.x (abstract text only)
- Still, C. J., et al., 2022: No evidence of canopy-scale leaf thermoregulation to cool leaves below air temperature across a range of forest ecosystems. Proc. Natl. Acad. Sci. USA, 119(38), e2205682119. doi:10.1073/pnas.2205682119
- Woods, H. A., M. Saudreau, and S. Pincebourde, 2018: Structure is more important than physiology for estimating intracanopy distributions of leaf temperatures. Ecol. Evol., 8(10), 5206–5218. doi:10.1002/ece3.4046
- Not accessed, pointers only: Monteith & Unsworth 2013, Principles of Environmental Physics, 4th ed. (Academic Press); Gates 1980, Biophysical Ecology (Springer); Gates 1968 (Annu. Rev. Plant Physiol.); Nobel 1975 and Nobel 1999/2009, Physicochemical and Environmental Plant Physiology; Jones 2013, Plants and Microclimate, 3rd ed. (CUP); Linacre 1964, 1967; Ansari & Loomis 1959 (as cited by Leuzinger & Körner 2007); Jackson et al. 1981 and Idso et al. 1981 (CWSI); Goudriaan 1977 (as cited by Dupont et al. 2025); Grace & Wilson 1976, Grace 1978, Brenner & Jarvis 1995 (as cited by Dupont et al. 2025); Hilpert 1933; Incropera & DeWitt, Fundamentals of Heat and Mass Transfer. Volume/page details deliberately omitted — not verified.
