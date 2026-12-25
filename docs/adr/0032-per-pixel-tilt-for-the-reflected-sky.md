# 0032 — The reflected sky depends on the surface's tilt, per pixel

> **Status (2026-09-22): Accepted and IMPLEMENTED, with decision 3 WITHDRAWN before
> implementation.** Under the owner's direction ("now is the time" to make RS's defaults correct)
> and the owner's 2026-09-22 go-ahead to update the material graph if needed — a go-ahead this ADR
> **did not use**, because the read-only survey that go-ahead licensed found the premise for the
> edit was false (decision 3 below). Pays ADR-0031's `DEBT(physics)` at the reflected term (one
> hemispherical in-band sky per frame). Evidence:
> `docs/research/2026-09-21-inband-lwir-sky-radiance.md` §2.2 (the Martin & Berdahl angular
> equation, VERIFIED in LBL-14913 Eqs. 9–11, Table 2), §4 (the tilt table), §6 (the per-pixel
> sketch); the read-only survey of 2026-09-22, whose corrections are folded into "What the code
> already provides" below.
> **Correction 2026-11-02:** the research note named above, `2026-09-21-inband-lwir-sky-radiance.md`, is archived;
> its §2.2, §4 and §6 are in ADR-0031's appendix, with the same section numbers.

## In plain terms

ADR-0031 gave the camera the right sky to reflect — the 8–14 µm one — but only ONE number for
the whole frame: the sky as seen by a flat surface facing straight up. A vertical panel does not
see that sky. Half of what it sees is the warm sky near the horizon and the other half is the
ground, so a vertical sheet of bare metal reflects something 28–39 K warmer than the roof beside
it does. Before this, RS rendered the roof about right and the sides far too cold.

Each pixel now reflects the sky that its own tilt actually sees. The tilt is already known: the
material writes each pixel's sky-view factor, which is a direct function of how far the surface
leans away from straight up.

## What the code already provides (read 2026-09-22; CORRECTED against the first draft)

- The reflected term is applied on the CPU per pixel: `ThermalSensor.cpp` `ComputeTemperatureField`
  evaluates `P_env = F_sky·B(T_sky_inband) + (1 − F_sky)·B(T_air)` with `F_sky` =
  `CachedSkyView[i]` (the B channel of the RGBA16f pass). No per-pixel NORMAL reaches the CPU; the
  four channels are full. **CONFIRMED.**
- `F_sky` in `M_ThermalPass` is `min(SkyOpenness, sat((1 + N·up)/2) · AO)` with the AO probe
  BYPASSED (`Custom_1`'s code begins `const bool BYPASS = true; if (BYPASS) return 1.0;`).
  **CONFIRMED**, node for node: `DotProduct_1`(PixelNormalWS · up) → `Add_3`(ConstA 1.0) →
  `Multiply_3`(ConstB 0.5) → `Saturate_1` "F_sky_pixel" → `Multiply_4` "FSkyMult" (× `Custom_1`) →
  `Min_0` "F_sky" (× `ScalarParameter_15` = `SkyOpenness`) → the encoder's `SkyView` input.
- **CORRECTED — `SkyOpenness` is a PER-ACTOR quantity, and its 0.3 is not the value in play.**
  The first draft said "`SkyOpenness` defaults to 0.3 on the material". The 0.3 is real
  (`ScalarParameter_15` DefaultValue, and `FThermalEnvironment::SkyOpenness`'s struct default) but
  it is overwritten at every capture: `ThermalSensor.cpp:1785-1789` pushes
  `EffectiveSkyOpenness = min(profile SkyOpenness, Comp->SkyViewFactorOverride)` into each
  binding's MID. `UThermalClimateProfile::SkyOpenness` defaults to **1.0** and every outdoor
  preset authors 1.0 (`ThermalClimatePresets.h`); Indoor authors 0.0. So on every outdoor stage
  and on all of M1 the `min` **never binds** and the tilt is already intact in the channel.
- Landscape and stencil-mode pixels carry a UNIFORM authored sky view: `Land_SkyView` is
  `Env.SkyOpenness` (`ThermalSensor.cpp:1276`) and stencil mode fills `CachedSkyView` with the
  same number. **CONFIRMED** — and under an outdoor profile that number is 1.0, which is why they
  need no special case (decision 1).
- The normal's AZIMUTH is absent everywhere, so a SPECULAR reflection direction cannot be formed.
  **CONFIRMED.**

## Decisions

1. **Diffuse tilt model, on the CPU, from the sky-view channel — for EVERY pixel, with no
   landscape or stencil gate.** `cos β = clamp(2·F_sky − 1, −1, 1)`, and the reflected environment
   is
   `P_env = F_sky · ε_w(β)·B(T_air) + (1 − F_sky) · B(T_ground)`,
   where `ε_w(β)` is the hemispherical-over-the-VISIBLE-sky in-band emissivity for a plane tilted
   by β — the Martin & Berdahl angular equation integrated over the part of the sky a plane of
   tilt β sees, cosine-weighted, normalised by that part's projected solid angle (research note
   §4). Built ONCE per capture as a 37-entry table over β (0…180° in 5° steps, linear
   interpolation — it runs past 90° because `F_sky < 0.5` inverts there, which is an UNDERSIDE;
   stopping at 90° under-read one by up to 1.31 K at ε 0.05), from the resolve's own `ε_s` (angular SHAPE) and clear-sky `ε_w` (LEVEL), with
   the in-band cloud term re-applied per entry. `Ref:` markers cite the note.

   **β = 0 reproduces ADR-0031 EXACTLY**, and that is arranged rather than hoped for: the table
   takes the angular shape as a RATIO against its own β = 0 value and scales the resolve's level
   onto it, so entry 0 is the same float the resolve produced. (The integral and Eq. 11 differ by
   ~0.002 — the `2E₃(b) ≈ e^(−1.7b)` approximation Eq. 11 carries — which unnormalised would shift
   every face-up pixel in the suite by ~0.3 K.) An automation test pins the identity at EXACT
   equality, for both sky models and the grey indoor case.

   **NO LANDSCAPE GATE, and that is a decision, not an omission.** The first draft said "for every
   material-mode pixel with a per-pixel `F_sky` (i.e. not landscape, not stencil)". There is no
   reliable per-pixel landscape discriminator on the CPU: `CachedMaterialType` comes from the
   GATED id pass and is emptied on any frame that pass did not pair, so a gate keyed on it would
   change physics depending on whether a debug channel happened to be on. None is needed:
   - LANDSCAPE pixels carry `Land_SkyView` = the profile's openness = 1.0 on every outdoor
     profile, so terrain lands on `cos β = 1`, β = 0, the hemispherical row — unchanged, for free.
     Terrain is face-up to first order, so that is also the right answer.
   - STENCIL mode fills `CachedSkyView` uniformly with the same number, so a stencil frame is one
     uniform β — again 0 under any outdoor profile.
   Where the openness is NOT 1, both inherit the bias in "The real rule" below, under the same
   `DEBT(physics)`.
2. **`T_ground` for the (1 − F_sky) partner is the LANDSCAPE level's temperature, not the air.**
   What a leaning surface reflects from below is the ground it faces, which by day is 15–25 K
   above air on M1 and below air at night. The sensor reads `Level->T_C` through the SAME key
   `PushLandscapePassScalarsToMPC` pushes as `Land_BaseT_C`, so the ground a surface reflects and
   the ground the landscape material renders are one number. A world with no landscape level falls
   back to air, said so in a log line once per sensor, and reported on the wire as
   `t_ground_is_landscape: false`. The BALANCE keeps `T_ground ≡ T_air` — ADR-0026's domain, with
   its own consequences on every level, deliberately NOT changed here; `DEBT(physics)` at
   `ComputeEquilibrium_C` names it.
3. **WITHDRAWN before implementation (2026-09-22). No graph edit was made.** The draft proposed
   removing `Min_0` from `M_ThermalPass` so `F_sky_pixel` reached the encoder unclamped, with the
   CPU re-applying `F_sky_eff = min(SkyOpenness, F_sky_pixel)`. Three findings from reading the
   code killed it:

   1. **The CPU cannot apply that clamp.** `SkyOpenness` is per-ACTOR
      (`min(profile openness, Comp->SkyViewFactorOverride)`, `ThermalSensor.cpp:1785-1789`) and no
      per-pixel channel carries an actor id — the four G-buffer channels are full and the gated id
      pass carries a material-TYPE id, not an actor. The clamp could be removed but not restored.
   2. **Removing it would re-open a defect a previous fix deliberately closed.** The comment at
      `ThermalSensor.cpp:1780-1784` records why the actor-side `min` exists: *"Without the
      actor-side min, the per-pixel SVF channel and the (1-ε)-reflected term in apparent T both
      ignore the `svf=` tag — visualisation/apparent T then disagree with the bulk T the solver
      actually evolves (R7 sky-view-side, S06 carport case)."* `svf=` is live authoring: S06's
      `stage.json` sets `svf=0.2` (Plate_Sheltered), `0.7` (Car_Body), `0.95` (Car_Windshield),
      `0.0` (Plate_Indoor).
   3. **The edit would buy nothing where it was supposed to.** Its justification was that "the
      default 0.3 clamps EVERYTHING above 53° tilt". That reads the struct default as the value in
      play; the pushed value is 1.0 on every outdoor profile, so `Min_0` never binds on S00, S12,
      S13, S14 or M1 and the tilt already survives there. The demanded proof-by-render — a
      vertical face reading `min(SkyOpenness, 0.5)` BEFORE and 0.5 AFTER — is not producible on
      those stages, because BEFORE already reads 0.5.

   Consequently `debug_sky_view_factor` keeps its meaning exactly (still the clamped value); its
   doc in `SensorOutputTypes.h` says so explicitly rather than being silently left alone.

   **THE REAL RULE, recorded where the pressure arrives** (`CosTiltFromSkyViewFactor`, with a
   `DEBT(physics)`): `cos β = 2·F_sky − 1` is an EXACT inversion of surface tilt **only where the
   effective openness is 1**.

   **It is a CONFLATION, not merely a bias — and round 1's table understated it by isolating one
   of the two halves.** An OCCLUDED face-up plate and a genuinely LEANING one produce the same
   `F`, and they are physically different: the leaning one's `(1 − F)` half really is the ground,
   while the occluded one's is the OCCLUDER — a carport roof at roughly air temperature. This
   model hands both the ground. So the error is the too-warm sky part PLUS a wrong `(1 − F)`
   partner. Round 1's table held `F` and the ground fixed across its "truth" column, which
   measured only the first half (it reported +2.30 K where the full move is +5.81 K).

   FULL MOVE against ADR-0031, recomputed for the note's 26.35 °C / 50 % case, ground at air + 20,
   a 30 °C plate — a FACE-UP plate (true β = 0) carrying an `svf=`:

   | authored `svf` | recovered β | ε 0.95 | ε 0.50 | ε 0.05 |
   |---|---|---|---|---|
   | 0.7 | 66.4° | +0.53 K | **+5.81 K** | +12.21 K |
   | 0.2 (S06 `Plate_Sheltered`) | 126.9° | **+1.02 K** | **+10.15 K** | +19.29 K |
   | 0.0 (Indoor plate on a landscape map) | — (F = 0) | +1.05 K | **+10.26 K** | +19.05 K |

   The `svf = 0.0` row is the clearest statement of the defect: the sky term has ZERO weight, so
   the entire move is the `(1 − F)` partner changing from air to the **sunlit terrain**. An indoor
   plate on a landscape map now reflects the ground outside. The error scales with `(1 − ε)`, so
   high-ε content is barely touched.

   Every outdoor stage and all of M1 have openness 1 and are exact. S06 is the exception: its
   `stage.json` authors `svf=1.0` and `svf=0.2` (`Plate_Sheltered`); `examples/rung_diurnal.py`
   authors 0.7 / 0.95 / 0.0 besides. (Round 1 attributed all five to `stage.json`.) The proper
   version separates tilt from occlusion by giving tilt its own channel — a freed G-buffer
   channel, or the second capture pass decision 4 already defers the specular model to. Extending
   the table past 90° (decision 1) makes this fiction slightly BIGGER, not smaller (svf 0.2 at
   ε 0.5 moves a further +0.72 K): the extension is right for the geometry it describes, and the
   conflation is an argument for the freed channel, not against the extension.
4. **Specular reflection is DEFERRED with the reason stated.** A mirror-like surface reflects the
   sky in the direction `r = v − 2(n·v)n`, which needs the normal's azimuth; no channel carries it
   and all four are full. `DEBT(physics)` at the reflected term: the proper version is a second
   capture pass or a channel repack carrying the world normal, then `ε_s(θ_r)` per pixel from the
   angular equation with `θ_r` clamped at 80°. Bare, polished metal is the case that wants it;
   weathered metal (ε ≈ 0.5) is well served by the diffuse model.
   *(2026-12-25: built, by ADR-0060, in a third way: the thermal pass works the reflection out itself and channel B
   carries its radiance on a mirroring pixel. Off by default.)*
5. **Wire:** `thermal_stats` gains `sky_inband_tilt_table` (the 19 `ε_w(β)` values),
   `sky_inband_tilt_c` (the same 19 rows as reflected sky TEMPERATURES, °C),
   `sky_inband_tilt_step_deg`, `t_ground_reflected_c` and `t_ground_is_landscape`, plus I018's
   `render_set_hash` / `render_set_count` / `render_set_component_count`. Schema `2026-09-21.3` →
   `2026-09-22.1` → `2026-09-22.2` (`SensorApiSubsystem.h`, `Schema/rs_api.schema.json`); the
   second bump is the table growing 19 → 37 entries and the component count arriving. No
   compatibility handling.

   **I018 — CORRECTED IN ROUND 2, and the round-1 claim was wrong.** The instrument shipped in
   round 1 could not see the race it was built for, for two independent reasons, both found by
   review rather than by the artefact:

   1. **Wrong site.** The fold ran inside `PushPerActorEnvironmentToMIDs`, which is called at the
      TOP of `CaptureThermalPass` — before this frame's walk mints members (`EnsureMemberMID`) and
      before `SweepMemberMIDs(true)` drops the ones that stopped resolving. So frame N was stamped
      with frame N−1's residency: not a missing answer but a subtly wrong one, which is worse,
      because it looks right. The fold now happens after the sweep (`FoldRenderSetAfterWalk`).
   2. **Wrong granularity.** A member key is per (actor, MATERIAL TYPE), so every grass HISM on one
      landscape actor collapses to ONE key, and the key survives while ANY of its components still
      resolves. Partial residency inside a key was therefore invisible — measured on M1:
      `render_set_count` was 153 and CONSTANT across f22–f30, day and night, which is exactly the
      span the race is suspected in. The resolved COMPONENT COUNT per member is now folded into the
      hash and reported as `render_set_component_count`.

   **Round 1's "this pair is MATCHED" verdict is WITHDRAWN, and the corrected instrument says the
   OPPOSITE.** It was read off a stale, key-only hash, so it was never evidence about residency.
   Re-flown on the fixed instrument (`score_out_r9`), M1's day/night pair reads:

   | frame | day comps | night comps | matched |
   |---|---|---|---|
   | f22–f24 | 1026 / 1028 / 1030 | 1026 / 1028 / 1030 | **yes** |
   | f25–f30 | 1032 … 1040 | 1036 … 1046 | **NO** (night carries 4–6 more) |

   The KEY count is 153 on every one of those frames, day and night — which is precisely why the
   round-1 instrument called them matched. The component count is what separates them, and the
   divergence begins at f25, exactly where I018 suspected it. The pair is matched for f22–f24 and
   NOT matched from f25 on; a scorer comparing day against night at f30 is comparing two different
   sets of drawn grass. Frame 0 also now reports its own set (153 keys / 1086 components) where
   round 1 reported 0/0, because the fold no longer runs before the mint.

   **Name stability, stated because it bounds cross-run comparison:** the identity is built from
   `AActor::GetName()`, stable for a PLACED actor (it is the umap's name) and NOT for a SPAWNED one
   (numbered in spawn order). M1's content is placed; a scene that spawns needs `RS_Name:` tagging
   before two runs can be compared.

   BOTH forms of the table are emitted deliberately. The emissivities are the model's own quantity
   and carry the entry-0 identity; the temperatures are what a consumer reproducing a PIXEL needs,
   and emitting only the emissivities would force every consumer to re-implement an 8–14 µm
   Planck inverse — whose small disagreements would read as physics rather than arithmetic.

## What this does NOT fix, and says so

- **Specular** (decision 4). **Azimuth-dependent** sky (the sun's side of the sky is warmer in
  the window; the angular equation is zenith-only). **Orthographic sensors:** the view ray is
  not needed by the diffuse model, so S12/S09's ortho projection is unaffected — but a future
  specular model must not use `FCameraIntrinsics::FromFOV` for them.
- **Tilt and authored occlusion share one channel** (decision 3's "real rule"). Not fixable
  without a new channel.
- **`T_ground` is the landscape LEVEL's single bulk temperature** — one bounds-centre probe for
  the whole terrain (project mind #14) — not the terrain under the pixel, and not the terrain the
  surface actually FACES, which would need the normal's azimuth again.
- **The AO probe is bypassed**, so `F_sky_pixel` is geometric, not occluded: a surface under a
  canopy sees the canopy, not the sky, and this model does not know it. Pre-existing; the
  `SkyOpenness` scalar is the authored stand-in for it and remains so, in the material.
- **The angular equation over-predicts near the horizon** — the authors say so for θ = 80° and
  down-weighted their own 80° data — which biases a steeply tilted surface warm by an unstated
  amount. **Cloud is not tilted** (a deck has no strong zenith structure in the window, unlike
  water vapour), which slightly under-tilts an overcast sky.
- Everything the research note lists: aerosol/haze, non-US atmospheres, the camera's exact band.

## Consequences

- Apparent temperatures of leaning low-ε surfaces WARM by day and move at night per the table;
  face-up surfaces do not move at all (β = 0 is the hemispherical row, bit-exact). Measured
  through the sensor's own radiance model at the note's 26.35 °C / 50 % case, ε 0.05, T_surf 30 °C,
  T_ground = air + 20: β = 0 **+0.000 K**, β = 45 **+7.46 K**, β = 90 **+16.23 K**.
- S12's three horizontal plates are unaffected (β = 0). S09's pixel baselines are surface images —
  unmoved. S13 (car framed on its side) is the stage that moves, and its `_closure` predictor moved
  with it, reading the tilt table and `t_ground_reflected_c` off the wire rather than hard-coding
  the new formula.
- S00's "apparent ≤ surface + 0.5" row was re-derived, not loosened. Apparent T is the band-Planck
  inverse of a CONVEX COMBINATION of two radiances, so physics guarantees only
  `min(T_surf, T_env) ≤ T_app ≤ max(T_surf, T_env)`; the old row encoded the cold-sky assumption
  `T_env ≤ T_surf`, which stops holding the moment a vertical face with ε < 1 can reflect warm
  ground. The row now bounds by `max(surface, warmest reflected)` read off that run's own wire.
- M1's vehicles: sides and roofs now differ in apparent temperature as a real camera shows.
- The `DEBT(physics)` this ADR cites at `ComputeEquilibrium_C` did not exist until round 2 — the
  citation was to a bare formula note. It is now written at `ThermalEquilibrium.cpp`, naming what
  the balance still assumes, what the proper version reads, and what it would move.
- **A defect was found by the identity test, not by reasoning:** the first implementation clamped
  the per-entry emissivity at 1.0, which silently moved the Indoor profile's authored ceiling
  (`ε_w = 1.007927`) down to the air temperature — the one number `Fixed` exists to hold. The
  ceiling is `max(1, ε_w,clear)`, the same rule `ApplyCloudCover` and `ApplyCloudCoverInband`
  already carried and which this had not copied.

## Considered options

- **Per-pixel normal in the material** — the complete answer (specular too); rejected for now:
  no free channel, a second pass or repack, and the landscape path would still have no normal.
- **Recover tilt from sky view but keep `T_ground ≡ T_air`** — half the effect; rejected because
  the ground the surface faces is the warmer of the two terms by day.
- **Remove the `SkyOpenness` clamp from the graph** — WITHDRAWN, see decision 3. The draft
  rejected *leaving* the clamp on the grounds that "the default 0.3 clamps EVERYTHING above 53°
  tilt"; that premise was false (the pushed value is 1.0 outdoors), and removing it would have
  deleted the `svf=` tag's effect on the render with no way to put it back on the CPU.
- **A landscape/stencil gate on the tilt path** — rejected: no reliable per-pixel discriminator
  exists, and none is needed at openness 1 (decision 1).
