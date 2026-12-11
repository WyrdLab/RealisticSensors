# 0033 — The solid mesh presets store heat too: a default ground term for soil, asphalt, concrete and brick

> **Status (2026-09-22): Accepted on the session's recommendation, under the owner's standing
> direction of 2026-09-21 — "now is the time" for RS's DEFAULTS to be correct rather than
> conservative, with a default's blast radius MEASURED and recorded rather than a reason to
> withhold it.** Every decision below is the session's and the owner may overturn any of them.
> Completes ADR-0028 decision 5 ("mesh levels get no ground term in this ADR … that is the
> follow-up") and consumes ADR-0029 decision 4 (the mechanism is already per-material at any
> scope — confirmed by reading there, and nothing had to be fixed for this). Property values:
> `docs/research/2026-09-20-ground-heat-storage-force-restore.md` §5 (Oke 1987 Tables 2.1 and
> 7.4, read from page images; what was and was not opened is in that note's §0).
> **Correction 2026-11-02:** the research note named above (`2026-09-20-ground-heat-storage-force-restore.md`) is archived;
> its §0 and §5 are in ADR-0028's appendix.
> `<host-evidence>` stands for the thermal host project's evidence folder.

## In plain terms

ADR-0028 gave the landscape a memory: it banks heat all afternoon and gives it back all night.
Everything standing on the landscape got nothing, so a concrete apron, a brick wall and a rock
outcrop all behaved like weightless skins that forget the day the moment the sun moves. That is
the same defect ADR-0028 fixed for the ground, one level up.

Nothing in the solver needed changing — ADR-0029 already confirmed that any level whose material
authors a `GroundThermalInertia_tiu` gets the whole treatment. What was missing was the numbers.
This ADR types four of them into the preset table, and says for every other preset why it is zero.

## Decisions

1. **Four presets ship a ground term; every other preset ships none.** Set in
   `GetThermalPresetProperties` (`SemanticPaletteAsset.cpp`), each with its `Ref:` at the case:

   | preset | `GroundThermalInertia_tiu` | h_g [W m⁻²K⁻¹] | Ref / reason |
   |---|---|---|---|
   | `Soil` | **1000** | 6.03 | Oke Table 2.1 via note §5 — dry sandy 620 / dry clay 600, saturated 2550 / 2210; 1000 is dry-to-moist mineral soil, and is the same number the landscape ships (ADR-0028 d5), so a soil MESH and the soil under it now agree by default |
   | `Asphalt` | **1205** | 7.27 | Oke Table 7.4 via note §5 (ρ 2110, k 0.75, C 1.94). `DEBT(physics)` at the case: a road is layered ground, the ADR's own named error case |
   | `Concrete` | **1785** | 10.76 | Oke Table 7.4, DENSE concrete (the same table's AERATED row is 150, a factor of twelve down; this preset's own Tier-2 ρ = 2400 says which it denotes) |
   | `Brick` | **1065** | 6.42 | Oke Table 7.4, brick (av.) |
   | every other preset | **0** | 0 | thin section, or a case one number cannot answer — reason at each case |

   `0` is a PHYSICAL statement ("no diurnal store beneath this skin"), not a compatibility
   switch, and it reproduces the pre-ADR-0033 model bit-for-bit.

2. **The discriminator is a damping depth of the material under the rendered surface, not soil
   under the object.** "Ground" reads narrower than the term is. `h_g = P·sqrt(ω/2)` is
   conduction into a semi-infinite medium of inertia `P`; for open ground that medium is the
   soil, for a pavement or a masonry wall it is THE MATERIAL'S OWN MASS. That is what Oke Table
   7.4 tabulates it for — it is the urban-fabric table of an urban surface-energy-balance text
   and its rows ARE walls and roads. Dense concrete's diurnal damping depth `D` is 0.141 m and
   brick's 0.130 m (note §5). **The threshold, stated (added 2026-09-24 in review):** the
   half-space form holds when the material behind each radiating face is at least about
   **2 D** deep — the diurnal wave is then attenuated to `e^-2` ≈ 14 % before it reaches the far
   face, and to `e^-4` ≈ 2 % by the time a reflection from it could come back, so whatever the
   far face is held at barely reaches the surface. A slab on grade, a road or a boulder passes
   (the soil or the rock continues the medium). **A free-standing 20 cm dense wall is
   0.20/0.141 ≈ 1.4 D — borderline:** about a quarter of the diurnal wave reaches the far face,
   so the far-face condition (a sunlit other side, a conditioned interior at 21 °C) visibly
   matters and force-restore does not see it. That is the case the "thin slab" and
   "conditioned interior" limits below are about. A 2 mm steel panel, a pane of glass, a
   tarpaulin or a leaf is a small fraction of one `D` and is not a half-space at any `P`.
   DELEGATED — this is the reading that lets `Concrete` and `Brick` into the table at all, and
   someone may reasonably hold that only ground-contact surfaces qualify.

3. **The zeros that could plausibly have been otherwise are decisions, each with a reason at the
   case** (and the three most likely to be "tidied in" are asserted by name in the fence):
   - `Water` — NOT because it is thin. The note's own §5 note (b) forbids its still-water row
     (P = 1545) for open water: real water stores heat by MIXING and by solar penetration to
     depth, neither of which is conduction into a motionless half-space, and both of which make
     its effective inertia far larger. A wrong big number here would look like physics.
   - `Ice` — one preset named "Ice / Snow" cannot carry one `P`. The note's rows span a factor
     of SIXTEEN across what it denotes (fresh snow 130, old snow 595, ice 2080), and a snow
     cover is besides the worst case of decision 2's own limit — a thin layer over a soil of
     quite different inertia.
   - `Wood` — the genuinely split case. A trunk is massive (`sqrt(k·ρ·c)` from this preset's own
     Tier-2 row ≈ 390 tiu) and a plank is a 20 mm sheet. The preset is one word for both and the
     shipped palettes use it for `Fence`, so the sheet wins the default. This mirrors ADR-0029's
     call to leave `Wood` at `AirCouplingScale` 1: a trunk's defect really is inertia, and this
     is where that defect would have been paid. Content authors ~390 on a trunk type.
   - `Plaster` — a 15–25 mm render, a tenth of a damping depth; the mass behind it belongs to
     the masonry. A rendered wall is tagged as its substrate. Oke has no plaster row either.
   - Everything else (the metals, `Glass`, `Plastic`, `Rubber`, `Fabric`, the paints, `Skin`,
     `Vegetation`, `Blackbody`, `SkyLWIR`, `Custom`) is a thin section, a coating, or not a
     passive solid at all.

4. **Rock was CONTENT, not a preset, because this enum had no `Stone`** — and since 2026-09-24
   it has one (below). The note's stone row (P = 2220, the value a cliff or a boulder wants)
   had nowhere to live in `EThermalMaterialPreset`, and no shipped palette has a rock class.
   What was taken here: **M1's own library (`DA_MedCoasts_ThermalLibrary`) sets its `Stone`
   type to 2220**, which is what reaches M1's cliffs.
   - **(2026-09-24, on the review's recommendation) a `Stone` preset now exists**: P = 2220
     with Oke's own stone row for the Tier-2 ρ / c / k (2680 / 840 / 2.19), and ε / α / the
     inertia preset / the micro-variation COPIED from `Concrete` — the nearest rock-like preset —
     with a `NOTE:` at the case saying they are copied, not cited. Two libraries had already
     hand-typed a `Stone` type (M1's at 2220; `DA_S14_ThermalLibrary`'s at `Custom`, P = 0),
     which is the signal the table was missing a row. **Its blast radius is zero at the time of
     adding:** a preset reaches a scene only through a native-class palette's
     `ApplyThermalPreset` at load, no shipped palette maps a class to `Stone`, and a library
     serialises its own values (decision 5), so neither `DA_S14` nor M1 moves. It is a name a
     library or a tag (`RS_Thermal=stone`) can now pick. The every-preset fence
     (`Ground.PresetTable`) gained its row, and was run red once without it. Done with `ExternalAssets/rs_client/scripts/edit_thermal_library.py` (one field, one
   type, write-back verified in-process, then read back COLD in a second process).

5. **A `UMaterialThermalLibrary` asset is NOT reached by this change, and that is the point of
   saying which surfaces are.** `ApplyThermalPreset` runs on a library only from
   `PostEditChangeChainProperty` (editor-only, on a preset edit), so `DA_S14_ThermalLibrary`,
   `DA_MaterialThermalLibraryExample` and `DA_MedCoasts_ThermalLibrary` carry their own
   serialised values and are unmoved by anything typed in the preset table. The native-class
   PALETTES are the opposite case and are the whole blast radius — see Consequences.

## What this does NOT fix, and says so

- **A thin slab is not a half-space.** Force-restore assumes a semi-infinite medium. A precast
  panel, a brick veneer on a stud cavity, a plaster render: all get a `P` sized for solid
  masonry, because the preset names a material and not a section. One `P` per type is the whole
  model here.
- **A conditioned interior is not modelled.** For a building wall this `T_d` is the wall's own
  running daily mean. A heated building holds its far face near 21 °C, so `T_d` comes out too
  cold in winter and too warm in summer. Nothing on the wire says which walls are enclosures.
- **Layered ground stays wrong, and asphalt is the case.** Real asphalt is a 5–10 cm wearing
  course over a granular base over subgrade; Dickinson (1988) warns of major errors for exactly
  that, and the shipped 1205 is the wearing course's. Right for the first hours after sunrise
  and sunset, progressively wrong across the rest of the swing. `DEBT(physics)` at the case; the
  proper version is the 2–3 node column ADR-0028 already names as the replacement.
- **`P > 0` costs a preset its inertia setting on a LEVEL.** ADR-0028 decision 2: the time
  constant becomes the derived `τ = C_g/H` and the `Slow`/`Medium`/`Fast` preset no longer
  applies — measured, on a `Concrete` type level, **7455.8 s against the `Slow` preset's 14400**,
  and on M1's 2220-tiu `Stone` **6141 s**. For these four that is an improvement (a derived diurnal time constant outranks a
  tuned one) and it is measured below, but it is a real behaviour change and not a side effect.
  A per-object COMPONENT is unaffected — only a level runs the force-restore pair.
- **Every limit ADR-0028 listed still applies**, unchanged, to these levels: one `T_d` per level
  is the AREA-mean history (permanently shaded concrete shares the sunlit concrete's warm
  ground); the seed sees TODAY's weather at all 24 sampled hours; force-restore is exact only
  for the diurnal harmonic; every absolute is model-derived and a measured series outranks it.
- **No preset for rock, and none for a trunk** (decision 4 / decision 3). Both are content's.
- **`Vegetation` and `Terrain` still disagree about grass.** The note is explicit that a full
  grass canopy is a low-capacity skin with the soil store largely DECOUPLED (Dickinson p. 1086).
  `Terrain` is `Soil` in both shipped palettes and now carries the full 1000; a grassed terrain
  class wants less. Stated, not fixed — it needs a cover fraction, which nothing supplies.

## Consequences

Every number below is from a recorded run. Full staircase both modes:
`<host-evidence>\staircase_8246bc4-mass\` against the baseline `staircase_8246bc4\`.
Automation: `AutomationMass_8246bc4.log` (95/95) with its red at `AutomationMass_RED1_8246bc4.log`.
M1: `flight_c_M1_direct_8246bc4-mass.log`, scorer `score_out_r10.txt` in the thermal host project's sun-scoring folder.

**The staircase is 15/15 in BOTH modes, unchanged, and every moved number is identical
between the modes.** No tolerance was widened and no check was re-pointed.

**Which stages move, and which do not — the measured blast radius.**

- **BYTE-IDENTICAL: S00–S05, S08, S11.** No preset level in them. S00's cube is a
  `RS_ThermalSource=30` COMPONENT, S12's plates are held (`RS_Thermal=temp=40`), and a
  fixed-temperature level short-circuits the balance before any ground term is read.
- **S13 and S14 are unchanged, and that is decision 5 made visible.** Both drive their
  surfaces through a `UMaterialThermalLibrary` asset, which serialises its own values, so
  the preset table cannot reach them. **S14's sphere member level reads `t_c` 31.485 °C
  before and after** — bit-identical, as are all 40 of its checks. The S14 referees
  (level == area mean, the slope `b`, the shaded end) therefore did NOT have to be
  re-derived: nothing about that scene moved. (`DA_S14_ThermalLibrary`'s `Stone` type
  carries `P` = 0 and `Custom` as its preset.)
- **S12 and S13's only differences are run-to-run noise**, and they are worth naming so a
  later reader does not attribute them here: S12's Hadron-640 residual std 0.2299 →
  0.2297 °C and its NETD row 0.500 → 0.499 (a detector NOISE draw), S13 a different
  settle iteration count and frame numbers. S06 and S10 likewise differ only in which
  animation/warm-up frame the run landed on.
- **S07's rock cluster is the one moved STAGE result, and it is the ADR working.** The
  rocks carry `RS_Seg=Building` → CARLA class 3 → `Concrete`, so they gain `P` = 1785 and
  `h_g` = 10.76 W m⁻²K⁻¹ (identical in both modes):

  | hour | before | after | Δ |
  |---|---|---|---|
  | 02:00 | 15.58 | **20.45** | +4.87 |
  | 06:00 | 16.81 | **21.18** | +4.37 |
  | 10:00 | 33.84 | **31.43** | −2.41 |
  | 14:00 | 31.79 | **30.21** | −1.58 |
  | 18:00 | 23.62 | **25.27** | +1.65 |
  | 22:00 | 18.95 | **22.46** | +3.51 |

  Cooler by day, warmer by night, and check D's diurnal swing **16.20 → 9.76 °C** — the
  damped amplitude force-restore exists to produce. Two more S07 numbers moved and each is
  re-derived rather than accepted:
  - **Cluster std 7.230 → 4.382 °C** (check C, still green at a > 0.05 floor). The ratio
    0.606 IS the level's published solar dilution: ADR-0028 decision 6's pattern gain now
    fires on a MESH key for the first time, so the zero-mean pattern shrinks by exactly the
    factor the level's own solar rise did. A pattern that had NOT shrunk would have been the
    bug.
  - **P2's `offset=15` lifted the cluster by 20.69 °C, not ~15 — and that was a DEFECT, not
    physics.** This paragraph first called it "the right physics"; the review of `a41b1ca`
    showed it was a double count, and it is fixed — see "The offset double-count" below, which
    also restates S07's numbers after the fix. Two things this paragraph got wrong, kept so
    the correction is visible: (1) the reading was right about the MECHANISM (the seed sampled
    `ComputeEquilibrium_C(In) + BulkTempOffset_C`, so the ground carried the offset, and the
    blend returned `15·h_g/H` of it) but wrong to accept it: the offset was then added to the
    answer AGAIN, so it counted twice. (2) The "15·(1 + 0.379) = 20.7 against the measured
    20.69" was not a derivation: **0.379 was backed out of the measurement** (20.69/15 − 1)
    and then used to "predict" it. The independent number is the level's own `h_g/H` off the
    wire, and the check P2 was open-ended above ("Δ > 6.0"), so it could not have caught the
    difference either.
- **S09's eight CARLA class levels move, by the force-restore blend and nothing else**
  (noon, both modes identical): Road/RoadLine (Asphalt) **54.927 → 47.744**, Sidewalk /
  Building / Bridge (Concrete) **45.672 → 38.611**, Wall (Brick) **49.358 → 43.752**,
  Terrain / Ground (Soil) **49.358 → 44.007**. `Brick` and `Soil` were ONE number before —
  identical in every level-consumed field — and now differ by 0.255 °C, which is a
  measurement of the model rather than of the scene. **What that pair does and does NOT
  show (corrected 2026-09-24 in review).** `T' = (W·T + h_g·T_d)/(W + h_g)` is ONE equation
  per arm in the two unknowns `W` and `T_d`, so the BRICK arm alone cannot give both. The
  numbers first quoted here — `W_env` = **17.644 W m⁻²K⁻¹**, `T_d` = **28.350 °C** — came from
  solving the Brick AND Soil arms TOGETHER, which makes "predicting the Soil arm at 44.007
  against a measured 44.007" exact by construction: it reproduced one of its own two inputs.
  The one INDEPENDENT check in it is the linearisation point: subtracting the run's own `h_c`
  = 10.92 from the solved `W_env` leaves `F·h_r` = 6.72, i.e. `T_m` ≈ 43.9 °C, which falls
  inside the 43.8–49.4 °C these surfaces actually read. That says the solved `W_env` is a
  physically plausible exchange coefficient, not that the blend was confirmed arm-to-arm.
- **S09's committed L3 baselines barely moved, and are regenerated once.** Pre-regeneration
  diffs, direct / reattach, against a 0.01569 tolerance: `dawn` 0.00259/0.00259, `morning8`
  0.00150/0.00150, `rain_over` 0.00079/0.00038, `rain_cleared` 0.00002/0.00002,
  `snow_over` 0.00000/0.00004, `tour_home` 0.00000/0.00034, `tour_final` 0.00000/0.00066,
  `noon` 0.00000/0.00000 — all GREEN, the largest a sixth of tolerance. Four PNGs came back
  byte-identical (`noon`, `snow_over`, `tour_home`, `tour_final`) and mean luminance moved
  at most 0.4 on the other four. **The right reading is not "harmless" but "these views are
  landscape-dominated"**: S09's top-downs are mostly the landscape material, which this ADR
  does not touch, so an eight-class change of 5–7 °C reaches a handful of placed objects and
  a road stripe. Regeneration ceremony and old → new numbers: the stage README.
- **M1 moves in exactly one class, and only because its LIBRARY was edited** (decision 4).
  Every M1 surface is library-bound, so the preset table reaches none of them; `Stone` = 2220
  reaches the cliffs. r9 → r10, 30 frames each, ENV identical (day tod 14 h air 26.35 sky
  16.25; night tod 5 h air 18.10 sky 3.62):

  | | day raw | day surf | night raw | night surf |
  |---|---|---|---|---|
  | Stone r9 | 24.96 | 25.00 | 14.25 | 15.85 |
  | Stone **r10** | **25.33** | **25.37** | **18.27** | **20.16** |

  `landscape`, `Vegetation`, `Wood` and `Water` are unchanged to the digit. On the wire
  (`score_out_r10/flight_c_levels_*.json`): `h_g` **13.3866** (= 2220 × 6.030e-3),
  `t_deep` **26.164 °C** by day / 26.087 at night, `delta_solar` 11.590 arriving as a
  realised `solar_rise` **6.414** (dilution **0.5534**), τ **6141 s** by day against the
  `Slow` preset's 14400. **146 Stone-keyed levels** (145 cliff members + the pooled type);
  member `t_c` spans 25.44–33.66 °C by day and 19.93–20.86 at night, with `t_deep`
  24.77–26.79.
  - **C2's night ordering re-sorts, and it should**: the rock is now the warmest natural
    surface before dawn (`landscape < Stone`, `Vegetation < Stone`, both 100 % of 30 frames,
    against `landscape > Stone` at r9). A 2220-tiu outcrop giving back its afternoon at
    05:00 above a 1000-tiu soil is the point of the number.
  - **B2 is untouched** (Paint 15.66 < ground 16.88 < air 18.10) because the landscape did
    not move. A2/A5/A6/C1 unchanged.
- **The `T_d` seed costs nothing new.** It is maintained for EVERY level whatever its `P`
  (ADR-0028 decision 4), so the 24 × ≤8 equilibria per level were already being paid: M1's
  spin-up is **10.0 s / 10.0 s** for 288 steps over 194 components+levels, against r9's
  9.9 s / 10.0 s. Unmoved.
- **A consumer project consumes this same RS branch**, so its `Road`, `Sidewalk`, `Building`,
  `Wall`, `Terrain`, `Ground`, `Bridge` and `RoadLine` content gains a ground term at its
  next pin bump — several °C cooler by day and warmer by night, with a damped swing. That is
  a CROSS-PROJECT change and it is the one consequence no run in this repo can referee. It
  is recorded, not tested.
- **Still open and NOT this ADR's**: M1's landscape-grass residency race (I018) is unfixed —
  r10's render sets match day/night on f22–f25 (1026/1028/1030/1032) and diverge from **f26**
  (day 1034 vs night 1084). r9 diverged from f25 by 4–6 components; r10 diverges from f26 by
  50. The race's magnitude is not stable between flights, which is worth knowing before
  anyone treats a single flight's divergence point as a measurement. Pairs remain matched
  only through f25.

## The offset double-count (found in review of `a41b1ca`, fixed 2026-09-24)

**The defect.** An authored `BulkTempOffset_C` means "this surface runs N K above its balance" —
a constant internal source. Until this fix it was added to the ANSWER outside the blend
(`AdvanceLevels`, the seed, `get_thermal_inputs`) AND folded into the `T_d` seed. With `P = 0`
that is harmless; on a ground-coupled level it counts the offset twice: the seed puts N into
`T_d`, the ground weight returns `h_g/H` of it through the blend, and N is added again on top.
Seed state `N·(1 + h_g/H)`; once `T_d` catches up, `N·H/W_env`. S07's `offset=15` on its
Concrete-typed rocks read **+20.69 °C** — this ADR's first draft called that "the right
physics" (see the corrected S07 paragraph under Consequences).

**The choice: (a), the offset is a SOURCE inside the blend.** `FThermalEqInputs` gains
`BulkTempOffsetC`, filled from the material by the level resolver (so the seed's 24 samples carry
it once) and explicitly 0 for a component; `ComputeEquilibrium_C` adds it to the same
`W_env`-weighted bracket as the solar rise, and no caller adds it to an answer any more. This is
ADR-0029 decision 1's rule applied to the one zeroth-order input that had escaped it: a rise
calibrated at `W_env` is diluted by `W_env/H` by every weight outside `W_env`. The rejected
alternative (b) — keep the offset outside and seed/advance `T_d` on `T − N` — gives the same
surface on a ground-coupled level, but a `T_d` that is not the surface's daily mean, which is the
invariant force-restore stands on (ADR-0028 decision 3), and it would leave an air-coupled leaf
keeping an undiluted proxy. `NOTE:` at the seed (`SeedDeepTemperature`) and at the blend.

**Consequences, measured.**
- **P = 0 with no air coupling is bit-for-bit unchanged** — the new offset is added LAST in the
  float bracket and `W·x/W` is exact in double, so `fl(x + N)` equals the old `fl(x) + N`.
  Fenced on 24 input sets by `RealisticSensors.Thermal.Ground.OffsetCountedOnce`.
- **The fence**, red first (`AutomationMass_a41b1ca-RED1.log`, pre-fix code): on a flat, sunless
  day with ε = 0 (so the balance IS the 20 °C air), a P = 1785 level with offset 15 read
  **42.453** at the seed (model 20 + 15·1.497), **45.097** after a 24 h march and **49.751** at
  the 10-day point (model fixed point 49.812), with its P = 0 twin at 35.000 throughout. After
  the fix: **35.000 / 35.000 / 35.000**, `T_d` = `T` = 35.000, twin 35.000; the ε = 0.91 arm
  equals its P = 0 twin (29.953) at all three instants, where the old code read 35.808 / 37.396
  / 39.487.
- **S07 P2: +20.69 → +14.92 °C** (pixels, both modes identical), and the rocks' LEVELS lift
  **14.928** member → actor_override (6/6 rocks, h_g 10.764 on the wire). The −0.07 is the
  `h_r` linearisation point moving with a 15 K warmer surface; the pre-ADR-0033 P = 0 cluster
  read 14.90 for the same reason. The check is re-derived from the wire: `|Δ − inputs.bulk_temp_offset_c| < 1.0`,
  for the pixels (P2) and the levels (P2b) — strictly tighter than the old open-ended "Δ > 6.0",
  and five times below the 5.7 K double count it now catches. Every other S07 number is
  unchanged to the digit (sweep 20.45 … 30.21, swing 9.76).
- **The `Vegetation` preset's −2 K is now diluted by its ×4 air coupling** — the one widening, and
  it is the rule working: S09's `class_id=9` noon level **32.087 → 33.414 °C** (+1.33; a ×4 leaf
  keeps about a third of −2; identical in both modes). No S09 check samples it; S09 stays 83/83
  in both modes, and the committed L3 frames read 0.00000 on all eight in direct and at most
  0.00066 in reattach — that mode's standing residual (`tour_final` read 0.00066 before this fix
  too). Evidence: `<host-evidence>\mass2_a41b1ca\S{07,09,14}_*_a41b1ca-mass2.log`. Reaches every CARLA/Cityscapes vegetation class, and
  a consumer project at its next pin bump. No other RS stage level moved: S14 40/40 with only frame
  numbers different; S13's and S14's libraries author offsets only at P = 0, scale 1.
- **Wire:** `bulk_temp_offset_c` moves from `outputs` to `inputs` (it is an input now, and
  `t_eq_c` contains it); schema `2026-09-22.2` → `2026-09-24.1`. No compatibility handling
  (pre-release).
- **Not run:** M1. Its library (`DA_MedCoasts_ThermalLibrary`) serialises a `BulkTempOffset_C`
  on at least one type and carries both ground terms and ×7 air coupling; any type with an
  offset AND (P > 0 or scale > 1) moves. Which type it is was not read.

## Considered options

- **Ship nothing and let every scene author its own `P`.** This is the status quo ADR-0028 left,
  and it is what makes an untagged concrete apron behave like foil. Rejected under the owner's
  standing direction: a default with a measured blast radius beats an opt-in nobody sets.
- **Give every massive-looking preset a `P`, including `Water`, `Ice` and `Wood`.** Rejected —
  each of those three fails for its own reason (decision 3) and the wrong big number is worse
  than the honest zero, because it renders as physics.
- **Add a `Stone` preset so the note's 2220 has a home.** Deferred at first (no shipped palette
  has a rock class), then DONE on 2026-09-24 on the review's recommendation — decision 4's
  sub-bullet. Still true: no palette maps a class to it, so it moved nothing.
- **Keep the authored `ThermalInertia` preset and add `h_g` on top.** This is the amplitude-only
  shortcut the research note rejects and ADR-0028 decision 2 already ruled out: right amplitude,
  wrong phase. Not reopened.
- **Per-object `P` from the Tier-2 fields (`sqrt(k·ρ·c)` computed, not typed).** Attractive —
  the struct already carries ρ, c and k — and rejected for now because those Tier-2 values are
  self-described placeholders ("mostly placeholder for now; task #76 will refine") and computing
  a load-bearing `P` from them would promote a placeholder to physics without anyone deciding to.
  Recorded because it is the obvious next shape once task #76 lands.
