# 0027 — A level's solar share is the key's own mean incidence, not a face-up sheet's

> **Status (2026-09-08): Accepted by the owner (an idea of the thermal host project, decisions taken at session close);
> AMENDED the same day before any code: the membership feed site and the motivating objects' binding
> were wrong in the first draft (see Considered options); implementation followed (`2f44e49`…`bef3c4e`).
> AMENDED AGAIN 2026-09-14 (owner's decision after S14): a class/type MEMBER with measurable
> geometry owns its OWN level; the class mean over members is retired — see decision 2b.
> AMENDED AGAIN 2026-09-20 (M1 r2 results §F1): decision 5's deferral is withdrawn — the material
> PATTERN's gain is the ATMOSPHERIC half of this split, and the landscape's carries its α; see
> decision 6, which also adds the amplitude referee that deferral left missing; decision 6b, from
> the same day's review, then found that the gain must carry the key's own SunVis too.
> AMENDED AGAIN 2026-12-24: an actor that cannot be measured owns its level too, solved as a ball; decision 2's
> stated asymmetry is retired — see the last amendment under 2b.** Amends ADR-0026 decision 1 ("the level includes
> the mean solar share") by saying WHICH mean. The mathematics of the equilibrium is not restated:
> the thermal host project's `docs/references/RESEARCH_tier1_reference_model.md` §6 (`DeltaSolar_C`), golden
> scenarios in `ThermalEquilibriumGoldenTests.cpp`. Origin: a witness entry of the thermal host project (found while diagnosing plan 11.0).
> `<host-evidence>` stands for the thermal host project's evidence folder.

## In plain terms

Every thermal level — a component's, a class's, a material type's, the landscape's — takes its
sunlight as `gain · α · sin(elevation)`: the mean incidence of a **flat sheet lying face up**. A ball
in the same sun catches a quarter of that; a wall with a dark back about a fifth; a box-car about a
third. So today a boulder (α 0.8) is heated by ~30 °C of noon solar where a ball of the same rock
would take ~8, and a ball and a sheet of the same material in the same sun read the SAME level. The
material half already knows the true shape: since plan 11.0(b) every per-actor mesh pushes its
own measured area-weighted mean of `saturate(N·Sun)` so the pattern is zero-mean about the level
(ADR-0026 decision 2). This decision hands the SAME number to the solver, so the level itself is
shaped — with both halves in place, a pixel's sunlight reduces to its own incidence.

## Decision

1. **The solar share of a level is `DeltaSolar_C = SolarBulkGain_C · α · SunVis · m · sin(elev)^(k−1)`**,
   where `m` is the key's **mean incidence** `E[saturate(N·Sun)]` over the surface the key owns, and
   `sin(elev)^(k−1)` keeps the crude atmospheric-path exponent `k` (`SolarElevationExponent`, 1.1) as
   a separate factor. For a face-up plane `m = sin(elev)` and the expression reduces EXACTLY to the
   old `sin(elev)^k`, so the golden scenarios (all flat) are unchanged by construction.
2. **Where `m` comes from, per key kind** — always the number the PATTERN push uses for the same
   surface, so the pattern stays zero-mean about the level (ADR-0026 §2 is the invariant):
   - **component** (an actor with a `UThermalObjectComponent`): `ComputeActorSunPatternMean(Owner)` —
     the 11.0(b) table (LOD0 face normals, area-weighted, cached per actor); an unmeasurable mesh
     (CPU-inaccessible, skeletal) takes the same isotropic 0.25 the pattern takes.
   - **class / material type** (a level shared by many meshes): **the area-weighted mean of its
     members' `m`** — members are the actors whose meshes a sensor's capture swap loop resolved to
     that key's MID (`ResolveMIDForMesh` / `ResolvePerSlotMID`: the ONLY site that knows which actor
     renders through which pooled class/type MID; the per-actor bind path mints ActorOverride keys
     only — corrected 2026-09-08 after the implementer read the code), weighted by each actor's
     total face area (owner's decision 1, 2026-09-08, over "keep flat and say so"). With no live
     member, or no member with geometry: `m = sin(elev)` (the flat sheet) with `bShapeMeasured = false`
     in the provenance; the "members reported, none measurable" case is logged once per MEMBERSHIP
     CHANGE (the first draft said "once per key", which fired on the empty pre-capture state and
     never again — review of `2f44e49`). Membership is resolved at sensor init and rescan as well as
     per capture, so the FIRST solve already sees it (review of `2f44e49`: a solve before the first
     capture relaxed every class key to the flat level and the first frame rendered it).
     A class/type MID whose level has a measured member mean pushes that class mean as its
     `PatternMean` (zero-mean about the level on average over the class); an unmeasured class keeps
     the isotropic 0.25, which with a flat level makes pixel mean == level for a near-isotropic body.
     Stated asymmetry: a skeletal mesh takes the 0.25 level when component-bound but the flat-sheet
     level when type-bound — its class keeps the whole pre-ADR solar share (S13).
   - **2b (2026-09-14) — each class/type MEMBER with measurable geometry owns its own level.** The
     class-mean design above shipped and then failed on S14: its Stone type holds a sphere and a 30 × 24 m
     wall behind the camera, the wall's area dominates the mean, and a wall's incidence swings with
     azimuth where a sphere's does not — so the sphere rendered at the WALL's level (residual +0.05 → +0.74 °C
     when the azimuth started sweeping), the opposite of "a ball and a sheet of the same material must not
     read the same". Now: when the capture swap loop resolves a mesh to a class/type MID and its actor's
     geometry is measurable (`ComputeActorSunPatternMean` → `bMeasured`), that actor gets a **member key**
     — `FThermalLevelKey{Scope = Class|Type, Name/ClassId as the type, Actor = the actor's addressable name
     per ADR-0024 (RS_Name, else the cook-stable FName)}` — registered with the TYPE's `FMaterialThermal`
     and a probe at the actor's location (as ActorOverride levels probe), solved with the actor's own `m`,
     and rendered through a per-actor MID instance of the type's material (`BaseT_C` = the member level,
     `PatternMean` = the actor's own `m`). The TYPE/CLASS key stays as the level of every UNMEASURABLE
     member (skeletal, CPU-inaccessible) and of the pooled MID they render through: flat `m = sin(elev)`,
     `bShapeMeasured = false`, `PatternMean` 0.25 — the flat-fallback rule of decision 2 unchanged. The
     membership map (`SetLevelMembers`) and the class-mean reduction and the class-mean `PatternMean` push
     are RETIRED (delete-as-you-go; the stage is pre-release). Member keys follow ActorOverride's lifetime
     rules: pinnable by name (`pin_thermal_level` with scope + actor), removed unpinned when the actor no
     longer resolves to that type or is gone (the H9 sweep), never removed pinned. Wire: `get_levels` /
     `get_thermal_inputs` entries carry `actor`; schema bumped. Cost: one MID + one level per measurable
     class/type member — S07's six rocks, M1's two vehicles; the ambient key is untouched (below).
     **Three lifetime rules settled in review, 2026-09-20** (the first cut had the first two wrong and
     the third missing):
       1. A member that is still PRESENT but wholly HIDDEN keeps its level. The swap loop skips
          invisible meshes, so a hidden member is never marked seen and read as "stopped resolving" —
          and a hide says nothing about what an object is made of or how warm it is. The cost is
          stated and bounded: an actor hidden and retagged in the same interval keeps a stale member
          level until it is shown again.
       2. A member that GAINS a per-actor binding loses its unpinned member levels AT BIND TIME, not
          at the end of the next capture walk. Between the two the actor would appear in `get_levels`
          at two temperatures — the binding's and the member key's — which is the double temperature
          H8b removed, reached through the door 2b opened.
       3. `pin_thermal_level` REFUSES (−32008) a member key naming an actor the bind path binds at
          all — a component, a loaded data texture, *or* an `RS_Thermal=` tag. Wider than the
          actor_override guard's test (which asks who owns the TEMPERATURE), because no member MID
          is ever minted for a bound actor: such a level is not deleted, it is STRANDED — solved
          every tick, reported, rendered by nothing. The refusal family as a whole, this rule
          included, now lives in ADR-0026 decision 5, which the same review extended for the
          actor_override key of a FIXED-tag actor (stranded for the same reason, by a different
          route); a DYNAMIC tag-only actor_override pin stays legal, H8e unchanged.
     **Amendment (2026-12-21): a pooled MID's `PatternMean` is its level's `m`, not 0.25.** The text above
     keeps the pooled class/type MID (and with it the inline and ambient MIDs) at `PatternMean` 0.25 while its
     level is solved with the flat sheet's `m = sin(elev)`. The two halves then disagree. A settled level holds
     the sun rise of the share it was solved with, and the shader's pattern
     `alpha·SolarGain_C·SunVis·(sat(N·Sun)·ShadowVis − PatternMean)` takes `PatternMean` of it back, so level
     and pattern cancel only when the two numbers are the same. With 0.25 against `sin(elev)`, every surface on
     a shared MID read `alpha·SolarGain_C·SunVis·(sin(elev) − 0.25)` too warm once its level had settled, sunlit
     or shaded (too cool with the sun below 14.5°). Measured on a large city packed by FastGeo against the same
     city unpacked, with the sun 60° up: a road +19.0 °C, a wall +12.6 °C. Now a shared MID is pushed, each
     capture beside its level, `PatternMean = ComputeLevelSolarShapeFactor(its key)` at that capture's sun
     (`UThermalSensor::SharedSetPatternMean`): the four pool pushes, the inline mint and the replay of MIDs
     minted during a walk. The two class pushes that draw about air with no level push 0.25. Levels do not
     change; member and per-actor MIDs do not change. With no directional source the pushed value stays 0.25:
     the pattern is multiplied by a sun visibility of 0 there, and the unchanged number keeps a sunless world's
     output byte-identical.
     What this gives: at equilibrium a pixel of a shared MID reads what a measured MID's pixel reads, for every
     shape (the same city, sun 60° up: 99.5 % of the pixels within 0.5 °C, median 0.09 °C cooler packed; sun
     13° up: 99.9 % within 0.05 °C). The pattern is zero-mean about the level only for the shape the level
     assumes, a flat sheet facing up; a body of another shape draws its pixel mean BELOW its flat level by
     `alpha·SolarGain_C·SunVis·(sin(elev) − its own mean)`, which is decision 2's flat-fallback rule seen from
     the pixel side.
     What it costs: the subtracted share is the present sun's, not the one a held level was solved with. A
     level that is not in equilibrium with the present sun (the hour changed under a frozen clock with no
     solve; a pinned shared level) keeps its old share, and a body that is not flat then reads too cold by
     `alpha·SolarGain_C·SunVis·(sin(elev) − its own mean)` less whatever share the level does hold: a skeletal
     car's rubber read −13 °C at 14:00 on a level held from 05:00 (9 °C before this amendment, which was about
     right there and 22 °C too warm once settled). A flat sheet facing up is right in every state. Ways not
     taken: the pooled level solved with 0.25 (the mirror image: right for a compact body, a flat road then
     takes most of its sun with no lag); a second, round pooled level per key for skeletal and compact
     members; a pattern mean blended by the share of its sun rise the level holds, which needs the solver to
     track that share. Every measurable mesh owns a member level and has none of this. Tests:
     `RealisticSensors.Thermal.SolarShape.SharedSetPatternMean`, `.SharedSetNoSun`.
     **Amendment (2026-12-24): an actor's level is its own: measured if it can be, a ball if it cannot.** Decision 2
     states an asymmetry: a skeletal mesh takes a ball's share (0.25) when it carries a thermal component and a flat
     sheet's (`sin(elev)`) when it takes its values by class or type, because 2b gave a member key only to an actor
     that measures. That asymmetry is retired. An actor with no per-actor binding, one of whose slots resolves to a
     pooled class, type or inline set, gets its member key and its own value set whether or not its shape can be
     measured. When it cannot (a skeletal mesh, a static mesh with no sun table) `ComputeLevelSolarShapeFactor`
     answers the isotropic 0.25 with `bShapeMeasured = false`, what an ActorOverride key already got, and the set
     subtracts the same 0.25. The fall back to the flat share for such a key, and its once-per-key Warning, are gone.
     A member key whose actor is not found (destroyed, streamed out, pinned ahead of its spawn) stays flat: there is
     no body to be a ball.
     Why: at a settled state the choice of `m` moves no pixel by more than the level's small non-linearity, but on a
     level that is not in equilibrium with the present sun a body on the pooled key read too cold by
     `alpha·SolarGain_C·(sin(elev) − its own mean)`, the cost the amendment above states. A ball's 0.25 is far nearer
     a car's or a person's own mean than `sin(elev)` is by day.
     The probe goes with the key: such an actor's level now reads the air, the weather and the climate at the actor,
     not at the sensor.
     An actor whose measurability changes while its key lives (its mesh swapped, its first instances added) takes the
     share that fits it at the next capture: the push that asks for its mean tells the world
     (`NoteActorMeasurability`), and the kept share is dropped only when the answer changed kind, never for a changed
     mean.
     **What the pooled class, type or inline key is left for:** the objects of a world packed by FastGeo, which have
     no actor; an ordinary landscape's line of a shared set (its material's type or its class); and the slots of a
     BOUND actor that take a library type or an inline set.
     **Not covered:** those three, and the untagged surfaces on the ambient key, keep the flat share, so they keep the
     cost stated above on a held or pinned level. A ball is an assumption, not a measurement: a long or flat skeletal
     body is off by `alpha·SolarGain_C·(0.25 − its own mean)` on a held level, and a slot's own part of a body (tyres,
     a windscreen) is still shaped by the whole actor. And for a ball as for any shape, a level held from a sunless
     hour and drawn under a sun has its shaded side below the level by `alpha·SolarGain_C·0.25`.
     Tests: `RealisticSensors.Thermal.SolarShape.MemberUnmeasurable`, `.MemberLevels`, `.MemberPinUnmeasurable`.
   - **ambient (the untagged fallback class)**: **flat, `bShapeMeasured = false`, by design.** Its
     members would be every untagged mesh in the world (the swap loop falls through to the ambient
     MID for all of them), and on M1 that is instanced foliage nearly throughout — a normal table per
     component, up to the 4M-triangle bound each. The cost is not the ADR's "45 actors"; it is the
     whole scene. DEBT at the line: shape the ambient key behind a member cap if a checklist item ever
     needs it.
   - **landscape**: `ComputeLandscapeSunPatternMean` — the measured terrain mean, INCLUDING the
     shadowed fraction when the world's occlusion trace is on (`rs.Thermal.LandscapePatternMeanOcclusion`,
     a WORLD setting, default on — not a sensor's depth-map flag: the level is world state and may not
     depend on which sensor happens to render). The former NOTE "the shadowed fraction does NOT reach
     the landscape's own LEVEL" is retired: the level is the area mean, and a texel in shadow
     contributes no sun to it. A sensor that renders WITHOUT the sun depth map (S07 today) pushes the
     unshadowed pattern mean, so its terrain pixel mean sits above the level by
     `gain·α·(E[sat] − E[sat·vis])` — a limitation of that sensor's pattern, stated at the line and in
     the push log, not of the level.
   - **ambient / stencil class with no geometry**: flat, `bShapeMeasured = false`, said in provenance.
3. ~~**Membership lives in the world subsystem**~~ RETIRED by 2b (2026-09-14): a measurable member has its
   own key, so nothing needs a per-key member set. Kept for the record: it was fed per capture by each sensor's swap loop with
   REPLACE semantics per sensor (`SetLevelMembers(Sensor, Key → set of actors)`; a sensor's entry is
   dropped when it ends play); the level solve reads the union across sensors. No expiry clock (the
   thermal clock is frozen in every stage, so time-based expiry cannot work); no per-actor bind-path
   feed (that path knows only ActorOverride keys). The subsystem owns levels; it now also knows what
   surface each level is the mean of. Sensor state stays render-side (ADR-0026 decision 4 holds:
   membership is an observation the sensor reports, not thermal state it keeps).
4. **Provenance says what was used**: `FThermalInputsProvenance` gains `SolarShapeFactor` (`m`),
   `bShapeMeasured`, `ShapeMemberCount`; `get_thermal_inputs` reports them. A reader can see whether a
   level's sun is measured geometry or the flat fallback.
5. ~~**The material's amplitude factor is NOT changed here.**~~ `SolarGain_C = SolarSurfaceGain_C · ElevFac`
   (exact on flat ground, a contrast damping on tilted faces at low sun) is the third site of the
   same factor; it scales a zero-mean pattern and so cannot move a level. Left as is, named as a
   known approximation (I016 question 2). **AMENDED 2026-09-20** — see decision 6.
6. **(2026-09-20) The pattern's gain is the ATMOSPHERIC half, and the landscape's carries its α.**
   Decision 5 deferred the amplitude on the grounds that a zero-mean pattern cannot move a level.
   True, and it is exactly why the amplitude had no referee: `T = level + Gain·α·(c − m)` reads
   `level` at `c = m` for ANY gain, so S14's "pixel mean == level" and S07's relationships were
   green over a wrong `Gain`. M1's r2 flight measured what that costs — a shaded landscape pixel
   2.2 °C below the no-sun equilibrium its own level implies (results §F1, 14:00, arithmetic on
   logged values to the second decimal). The gain is now
   `SolarSurfaceGain_C · sin(elev)^(k−1)` — the atmospheric factor of decision 1, NOT
   `GetSolarElevationFactor`'s `sin^k`. The reason is decision 1's own split read on the render
   side: the shader's per-pixel `saturate(N·Sun)` **is** the shape half `m`, per pixel, so the
   scalar beside it can only be the atmospheric remainder; `sin^k` counted the geometry twice.
   The consequence is a testable identity — a **fully shaded pixel renders its key's own
   `T − DeltaSolar_C`** — where before the two halves agreed nowhere. The error was small at high
   sun (the missing `sin(elev)` nearly cancelling the landscape's missing α at 14:00) and large at
   low: `sin(elev) = 0.3` pushed 10.6 where 28.4 was owed, so morning and evening shadows rendered
   ~2.7× too faint.
   - **Sites**: the four material-mode pushes in `ThermalSensor.cpp` (pooled class/type/ambient/
     inline, bound per-actor, member, landscape MPC). **NOT** the STENCIL LUT
     (`PopulatePerPixelFromLUT`) — it has no per-pixel `N·Sun`, it models a face-up sheet, so
     `sin^k` is its whole correct factor and a NOTE says so. `ComputeEnvFieldTexel` was the other
     candidate and turned out to consume solar in a DEAD local (`T_surf`, which nothing read —
     `BakeMemoKey` had already found this and excludes solar from the memo key for it); that term
     and its `ElevFac` parameter were DELETED in the same commit rather than annotated, so the
     stencil LUT is now the only per-pixel caller. `GetSolarElevationFactor` keeps it plus
     provenance/reporting, and its doc comment says that is what it is for.
   - **The landscape also gains its α.** A mesh MID is pushed a `SolarAbsorptivity` scalar the
     shader multiplies in per pixel; the landscape material is pushed none, so nothing carried α
     into its render and it drew at an effective α of 1 against a level solved at 0.8. `Land_SolarGain_C`
     is now `SolarSurfaceGain_C · α · sin(elev)^(k−1)`, with α read off the **registered level**
     (one authority for what that key's physics used). DEBT at the line: S09's material divides the
     pushed gain by a graph constant `REF_ALPHA = 0.90` that ought to equal the stage's landscape α.
   - **Caveat, stated not fixed**: the identity holds only while the profile's `SolarBulkGain_C`
     (the level's) and `SolarSurfaceGain_C` (the pattern's) are equal. Every shipped ClimateProfile
     preset sets them equal (40/40, 20/20, 50/50, 50/50, 10/10) and `UThermalClimateProfile`
     defaults to 35/35, but the bare `FThermalEnvironment` fallback is 20 vs 15. Unifying them is
     that struct's standing `TODO(refactor)`, not this decision.
   - **The referee, which is the point** (mind #2: a check only ever seen green is an assertion).
     S14 gained two checks on the sphere — `b == solar_surface_gain_c · α · atmospheric_factor`
     and `a == t_now − delta_solar` — and one on the landscape in the shadow variant, the
     lit-to-shadowed step across a cast shadow, `== G · α_land · elevation_factor`. Every term is
     read from `get_thermal_inputs`, never hard-coded. All three were seen RED on the unfixed
     build (b 24.113 against 27.617; a +0.851 °C; the step 29.938 against 27.504), and the
     `PatternGain` case in `ThermalSolarShapeTests.cpp` fences the push at 35° elevation, where
     `sin^k` and `sin^(k−1)` stand in the RATIO 0.574 (0.5437 against 0.9466) — every other case in that file runs at 90°, where
     they are numerically identical and the defect is invisible.
   - **6b (2026-09-20, same review) — the gain must also carry the key's own `SunVis`.** Decision 6
     as first written claimed "a shaded pixel renders exactly `T − DeltaSolar_C`". That is FALSE for a
     key the sun-trace occludes, and the atmospheric fix made it visible by enlarging the error
     `1/sin(elev)`. The material multiplies the pattern by the MPC's `Sun_Visibility`, which is the sun
     component's own `SourceVisibility` — a scene-global "is the sun out" scalar — **not** the receiver's
     occlusion. A receiver's occlusion is traced per key and folded into its BULK temperature. So a
     cast-shaded body's base carried `SunVis = 0` (no solar rise) while its pattern still subtracted a
     full `α·Gain·m`, putting it BELOW the no-sun equilibrium its own solver had just computed.
     Measured on S09 at 8am, as a controlled pair differing only in the trace — same α 0.8, same
     `m` 0.223, same gain: `S09_Boulder_Sun` (`sun_visibility` 1, `delta_solar` 6.749, `t_now` 23.27)
     rendered 30.61, correct; `S09_Boulder_Shade` (`sun_visibility` 0, `delta_solar` 0, `t_now` 16.65)
     rendered **11.62, i.e. 5.03 °C below its own no-sun value**. The implied pixel geometry `(c̄ − m)`
     came out identical under the old gain and the new (−0.1664 / −0.1662), which is how we know the
     GAIN was wrong and not the geometry. Fix: the bound per-actor push multiplies in the SunVis its
     base was computed with, from the same resolver — `ComputeDirectionalVisibility`, promoted to
     public for that one caller. The other push sites are unchanged and say why at the line: a
     pooled / member / landscape key is a LEVEL, and levels resolve `SunVis = 1` by contract §3
     (occlusion is the material's per-pixel `ShadowVis` for them); a plain tag/texture binding's base
     is local air, which carries no solar term at all, so there is no level SunVis to match and the
     material is deliberately the whole solar model there. Fenced by a lit/cast-shaded bound PAIR in
     `SolarShape.PatternGain`, seen red (33.108 where 0 was owed). **This restores S09's `L2
     boulder_shade` band without touching it**: the shaded boulder now renders its solver's 16.65,
     inside the authored `[12,28]`.
   - **Dawn and dusk step, stated not fixed.** `sin^(k−1)` does not vanish at the horizon — it is
     ~0.4–0.7 just above it and exactly 1 at the `k = 1` clamp floor. Since a pattern's gain is now
     that factor alone, a sun-FACING surface steps by several °C in one tick at sunrise where `sin^k`
     used to fade it in. This is not a regression introduced by the split: the LEVEL model has had the
     same discontinuity since decision 1 (`m·sin^(k−1)`, and a curved body's `m` does not fall with
     the sun either) — the pattern has simply stopped disagreeing with it. The proper version is an
     AIR-MASS attenuation (Kasten-Young or similar) in `GetSolarAtmosphericFactor`, which does go to
     zero at the horizon and would remove the step from both halves at once; the exponent is a crude
     stand-in. `DEBT:` at that function.
   - **S09's committed pixel baselines are regenerated a SECOND time under this ADR's
     "regenerated ONCE with this ADR cited, never tuned" clause** (Consequences, below). The first
     was `ee95be4` for decisions 1/2. The clause is one regeneration PER DEFECT, not per ADR, and
     decisions 6/6b qualify as a second: they are a separately-evidenced defect in the same solar
     model — 1/2 fixed what the SOLVER computes for a level, 6/6b fixes what the MATERIAL renders
     about it, and each was found by its own measurement (logged equilibria; then M1 r2 §F1 and
     the S09 boulder pair). Seven of eight frames moved, `dawn_topdown` byte-identical. A
     regeneration that cannot name its own defect and its own evidence is tuning.
   - **Why S14 could not see it before.** Its whole statement was "the pixel field is zero-mean
     about the level", which is true of any gain: the level equals the area mean whatever the
     amplitude, so the stage was measuring the pattern's MEAN and never its SCALE. That is the
     general lesson — a zero-mean invariant refutes an offset and is blind to a gain, and needs a
     second referee with a lever arm (a fitted slope, or a step across a shadow) beside it.

## Considered options

- **Keep the flat factor for shared keys and say so.** Simplest. The first draft rejected it because
  "S09's boulder and sun-car are class-bound" — FALSE: their `RS_ThermalDynamic=` tags synthesise a
  `UThermalObjectComponent`, so both resolve through the COMPONENT path and are shaped by decision 2
  regardless (implementer's reading, 2026-09-08). The real class-bound cases are S07's rock cluster
  (`RS_Seg=Building`) and M1's checklist vehicles (`RS_Seg=Truck` / `RS_Seg=Car`, no component) — a
  box-car kept as a face-up sheet takes ~+20 °C of noon solar it cannot catch, on the two most
  scoreable objects in the dataset. That is why the option stays rejected for tagged classes and
  ACCEPTED for the ambient key (cost, above).
- **Per-class mean of member meshes** (chosen 2026-09-08, RETIRED 2026-09-14 by 2b after S14: one big
  wall made every Stone member read the wall's level). Costs a membership map and a per-tick reduction over
  members (S09: 45 measured actors × a 1024-bin table — trivial); buys the ball-vs-sheet relationship
  at the level for every path.
- **Defer past P5.** Rejected by the idea's own trigger: the M1 dataset would be captured under the
  flat model and re-captured after — two datasets, one A/B lost.
- **Feed membership from the per-actor bind path.** Rejected on reading: it mints ActorOverride keys
  only; class/type membership exists nowhere but the swap loop.

## Consequences

- **Absolutes move, and nothing in the engine can referee them** (the thermal host project's mind #9: no
  ground-truth thermal dataset exists). Expected from logged inputs before any run: S09 boulder
  (α 0.8, ~sphere, `m ≈ 0.25` vs `sin^1.1 ≈ 0.934` at noon) loses ~22 °C of its noon level; the
  sun-car is a SKELETAL mesh, so it takes the isotropic 0.25 FALLBACK (unmeasured) and loses ~22 °C
  (the first draft's "box-car, m ≈ 0.35, ~20 °C" was a guess the model corrected — a Python
  transcription of `ComputeEquilibrium_C` reproduces the logged S09 equilibria to 0.004 °C,
  `<host-evidence>\i016_model_a3a1094.txt`); the landscape's noon level drops by `(1 − m/sin)`
  of its solar share (S09 noon 0.8763/0.9397: −1.98 °C; S07 at 14:00 `0.7182 / 0.8714`, −17.6 %); the
  pond, plates and fixed sources do not move.
- **The testable form is a relationship**: a ball and a sheet of the same material in the same sun
  must not read the same level, and the ratio at noon must be the geometric `1/4 : sin(elev)`. That
  is the fence (analytic, like 11.0(b)'s), not a stage absolute.
- **Stage bands that encode an absolute go red and are re-cut to relationships with the reason at the
  line** (as S09 decision 3 did); committed pixel baselines (S09 L3 noon/dawn) are regenerated ONCE
  with this ADR cited, never tuned. S14 (pixel mean == level, self-consistent) and S07 (relationships)
  are expected to stay green; that expectation is a claim the run must confirm.
- **Every level is now geometry-aware, so a class level changes when its membership changes** (an
  actor spawned or released re-weights `m`). That is the intended semantics of "the mean of what this
  key owns"; the level's stored heat is untouched by a membership change (only the forcing moves).
- What this does NOT validate: the absolute solar gains (`SolarBulkGain_C`, `SolarSurfaceGain_C`), the
  exponent `k`, or the 0.25 fallback for unmeasurable meshes. Unknown stays unknown.
