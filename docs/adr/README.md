# Architecture Decision Records — RealisticSensors thermal

These record *why the thermal system is shaped the way it is* — the decisions we're
converging on.

> **Provenance.** These ADRs were authored in the original thermal repo while the thermal sensor was
> being developed against ProjectAirSim, and moved here on 2026-07-09 once the runtime had
> landed in this plugin (ADR-0019 decided the decouple). RS source cites 20 of them by number —
> 368 occurrences across 51 files — and before the move every one of those citations pointed at a
> repo this plugin does not contain. `tests/check_adr_references.py` now fails if a cited ADR
> number has no file here.
>
> The index below links 17 of the 23 ADRs; the 0013–0018 gap is inherited from the original thermal repo and noted
> at the foot of the list. The checker does not require index completeness, only that every link
> and citation resolves.
>
> Companion documents named in the footers — `CONTEXT.md` (terms), `PLAN.md` (roadmap),
> `NOTES.md` (design log), `RESEARCH_sun_occlusion.md` — live in the original thermal repo and were
> **not** moved. Those references are left in place as historical citations, unlinked. That repo is
> slated for retirement; treat them as provenance, not as live documents.

Each ADR opens with an **"In plain terms"** paragraph (the scope/vision in plain
language) before the technical decision — that part is the alignment artifact.

**These are living during the development push.** The structure they describe is what
we're converging on, not a frozen contract — restructure freely as we learn (the
no-backward-compat-during-dev policy applies), and a later ADR supersedes an earlier
one. The scope litmus test in ADR-0001 — "a feature that would force a major rewrite
is out of scope" — bites against scope creep distorting a *settled* design; it does
not freeze the structure mid-build.

---

## In plain terms — what we're building and why

We're building a **thermal (infrared) camera for a 3-D simulator**. Point it at any
scene — a street, a warehouse, a person, a vehicle — and it produces a heat image:
which surfaces are warm, which are cool, how that changes through the day, how a hot
engine warms the air around it, how shade and walls block heat. The point is to
generate **training data for machine-learning models** (and ground-truth-rich
multi-sensor datasets), in a simulator where nobody else ships a usable thermal
sensor (the alternatives are hand-paint-every-mesh, class-stencil, or nothing).

Our north star is **"looks right and varies realistically," not "matches a real
thermal camera to the decimal."** An ML model learns from *structure* — heat that
correlates with the scene (sun-facing surfaces are warmer, shadows are cooler, the
engine bay glows, a thick wall blocks it, things with more mass lag behind, a clear
night sky pulls roofs cold) — far more than from absolute accuracy. So we invest in
getting the *structure* right and the *variety* wide (day/night, seasons, weather,
indoor/outdoor, moving subjects), and we keep the knobs **minimal and intuitive** (a
scene says "it's 2 pm, partly cloudy, summer"; an object says "thin sheet" or
"concrete block" — not "volumetric heat capacity 3.7 MJ/m³K"). A *calibrated* mode
that matches real instruments is possible but **secondary** — we build it only when
someone actually needs it.

We also drew a hard line: **anything that would force us to rebuild the system from
scratch is, by definition, not this plugin's job.** Spectral multi-band thermal,
mirror-like infrared reflections, full path-traced infrared — those are different
products. Everything we *do* plan (more weather, indoor zones, moving things, more
kinds of heat sources, surface conditions like wet/snow/soot/scorch) has to slot
onto the existing structure without a rewrite. If it can't, that's the signal we've
wandered out of scope.

How the structure delivers that: an object's heat is built from a few independent
**layers** — an overall temperature that evolves over time, optional painted detail,
the warm/cool patterns the world casts on it right now (sun, nearby fire, cold sky),
and (later) marks stuck to its surface (scorch, handprints, wet patches). The world
around objects — air temperature, sky, wind, time of day, indoor vs. outdoor — is
described by **volumes you place like fog volumes**, not by settings on the camera.
And temperature can be specified at three levels of effort: just-a-number,
how-sluggish-is-it (the default), or full material physics (opt-in). New features
land as new layers, new volumes, or new object properties — additively.

---

## The records

- [0001 — Purpose, "plausible-not-calibrated", and the scope litmus test](0001-thermal-purpose-and-scope.md)
- [0002 — Composition: the thermal image is layered axes (bulk · texture · world-space · surface-state)](0002-three-axis-composition.md)
- [0003 — The fidelity ladder: Tier 0 static / Tier 1 relaxation (default) / Tier 2 physics (opt-in)](0003-fidelity-ladder-tiers.md)
- [0004 — The environment is a stack of volumes (not sensor settings); parameter homes; no per-sensor overrides](0004-environment-as-volumes.md)
- [0005 — Sensor scan refreshes on thermal-scene change (pull via scene-generation counter)](0005-sensor-rescan-on-thermal-scene-change.md)
- [0008 — Showcase staircase: regression-via-coverage with grouping](0008-showcase-staircase-regression-strategy.md)
- [0009 — Standalone stage umaps (no persistent shell)](0009-standalone-stage-umaps.md) — *supersedes 0008 §"Persistent shell composition" and §"Test contract" item (1)*
- [0006 — Surface conditions: one abstraction for wet / snow / frost / dust / soot / scorch](0006-surface-conditions-abstraction.md) — *designed alongside R14 (M3.10.12) as the first-consumer trigger*
- [0010 — Default surface micro-variation: per-class MIDs with geometry-driven structure for untagged content](0010-default-surface-micro-variation.md)
- [0011 — Weather state lives spatially (in environment volumes), not as world-global MPC scalars](0011-weather-state-is-spatial.md) — *successor to ADR-0004*
- [0012 — Visual-stage verification model (ordering + bands + PNG baseline, not pixel equality)](0012-visual-stage-verification-model.md) — *extends ADR-0008 for S09+ non-bench stages*
- [0020 — Per-slot material thermal via the Material Thermal Library (material type ≠ semantic class)](0020-per-slot-material-thermal-via-material-library.md) — *builds task #76; first consumer S13_MultiMaterial*
- [0022 — Thermal binding by natural key (type as pure value; material / mesh / instance layers)](0022-thermal-binding-by-natural-key.md) — *supersedes the binding model of 0021*
- [0023 — Material-type id GT mask via a gated second capture pass](0023-material-type-id-gt-mask.md) — *builds `debug_material_type` (task #18); supersedes 0021's encoding note*
- [0024 — Actor identity by RS_Name tag (readable label, cook-safe via bake-time snapshot)](0024-actor-identity-by-rs-name-tag.md) — *formalises the `label=` choice from NOTES G28; unblocks packaged-build blocker #1*
- [0025 — Frame pairing belongs in the readback layer, not in each sensor](0025-frame-pairing-belongs-in-the-readback-layer.md) — *accepted 2026-08-13 (as built).*
- [0026 — The thermal surface-state contract](0026-thermal-surface-state-contract.md) — *C++ owns per-key levels (mean solar included); materials own zero-mean patterns with a pushed mean; the sensor is a stateless camera; one equilibrium, one clock, pin/release, sky in empty pixels. Accepted 2026-09-01 — C++ half as built, material half = the thermal host project's plan, Task 9.*

- [0034 — One capture-time convention: `capture_start_ns` / `capture_end_ns` on every frame record, joined on `capture_end_ns`](0034-capture-start-end-time-fields.md) — *accepted 2026-09-25 (as built); resolves a witness entry of the thermal host project*
- [0035 — One per-frame rendezvous across a sensor's readback queues, with a catch-up budget](0035-per-frame-readback-rendezvous.md) — *accepted 2026-09-25 (as built); resolves an idea of the thermal host project*
- [0036 — Capture-deterministic engine-spawned landscape grass](0036-capture-deterministic-landscape-grass.md) — *accepted 2026-09-26 (as built); `start_recording(landscape_grass="deterministic")`; resolves an idea of the thermal host project for world sessions; RULE: otherwise use placed instanced foliage or static-mesh actors*
- [0037 — Tempo-compatible, not Tempo-dependent](0037-tempo-compatible-not-dependent.md) — *proposed 2026-09-28; optional `RealisticSensorsTempo` plugin (time/sun following, later gRPC services); RS core never references Tempo; JSON-RPC stays the frozen standalone path; `/clock` Auto/Always/Never; packaged builds are a prerequisite*
- [0038 — Baked per-mesh sun-exposure tables (one path in editor and packaged builds)](0038-baked-mesh-sun-exposure-tables.md) — *accepted 2026-09-29 (built; accepted when a packaged M1 capture reproduces r11); per-mesh LOCAL direction tables in one `URsMeshSunTableLibrary` (`MeshSunTableLibrary` config), folded under each world transform in every build; the editor bakes missing/stale tables in memory; `-run=RsBakeMeshSunTables` before every cook; packaged without a table → Error + `thermal_stats.pattern_mean_unmeasured_meshes`; staleness by derived-data key (editor, every lookup) + LOD0/bounds fingerprint (every build); generated meshes (landscape Nanite, HLOD instancing) excluded by design in every build — which removed the one mesh over 1e-3 (S07 `LandscapeNaniteMesh_0`); parity (fold vs direct) ≤ 5.1e-4 rotation/uniform, ≤ 8.8e-4 non-uniform on engine shapes and the 45 baked meshes; 2026-10-04: the bake also takes extra assets (`-Assets=` mesh / Blueprint / folder) for meshes only spawned actors use*
- [0039 — One capture driver for the world recorder and the controller](0039-one-capture-driver.md) — *accepted 2026-10-02 (owner); all five steps built (the shared cadence, the driver under the world recorder, the controller on the driver, a sensor asks the driver that drives it, `WorldPriority` deleted)*. The world recorder and the per-actor controller share one implementation of "open a session, pace captures, close it"; `WorldPriority` is deleted.
- [0040 — Every sensor's data goes through the output-sink seam](0040-every-sensor-through-the-sink-seam.md) — *accepted 2026-10-04 (owner); carried out 2026-10-05, all six steps (`16ec8fc`, `2b9ad40`, `f339119`, `c05712c`, `e8ae9cc`)*. Every byte a sensor produces is a record handed to its sink list — images, per-frame data files (tagged, `ESensorDataEncoding`; a deferred payload for the DVS's event files), rows of the two CSV tables (a `Rows` record the file sink turns into the file) — no sensor writes a file, and only the `files` sink calls a file-writing function; a list without `files` leaves a session folder with nothing but its marker. Still open, by decision 6: what the `ros` sink publishes for the records it now refuses (raw depth and flow, point clouds, events, IMU samples). The staircase was not run in that work.
- [0041 — File exports wait instead of dropping, on a pool RS owns, and a skipped file is counted](0041-exports-wait-and-skips-are-counted.md) — *accepted 2026-10-04 (owner delegated the session's recommended list); built*. A full export queue used to drop the file with only a log Warning while `session_stats` read complete (270 of 935 files in one packaged run). Now the game thread waits for a slot (bounded), the writers run on RS's own thread pool (`rs.Export.Threads`), and a file that is still refused is counted in the `stop_recording` reply (on which the client's `stop_recording` raises) and in the `session_stats` of each camera sensor and the cube (LiDAR, IMU and `TrackedActors` are in the session total only). Revised by a review round 2026-10-05: the wait gives up at exit and while the queue is not moving, a destroyed pool releases its unstarted lanes, the DVS event files are queued exports, the default thread count is half the logical cores (4 to 32).
- [0044 — The schema is the control API's contract, checked by the server on every call and every reply](0044-the-schema-is-the-control-api-contract.md) — *accepted 2026-10-22 (owner's D1/D2, testbed 2.1d); built (testbed 2.1d T2a, T2b)*. The server loads `Schema/rs_api.schema.json` (version checked; an unknown keyword fails the load), checks every call's params and, in non-shipping builds, every reply (editor builds: -32603 `reply_schema`; packaged: an Error only); rs_client ships a byte-exact copy and refuses another `schema_version` at connect. Amends ADR-0037 decision 4 and ADR-0039 decision 7.
- [0045 — Segmentation sees through glass: both renders leave out a surface that writes no stencil](0045-segmentation-sees-through-glass.md) — *accepted 2026-10-30 (owner, testbed 2.2d-2, for now); built (`b9025072`)*. The instance render keeps a translucent slot that writes no custom stencil on its own material and draws no translucency, so it sees through glass as the class render does; an object's mask has holes at its glass. Whether glass should count as the object is open (a testbed idea); masked, world-position-offset and partly-opaque custom-depth glass still disagree.
- [0046 — Cube face names follow the sensor's axes](0046-cube-face-names-follow-the-sensor-axes.md) — *accepted 2026-11-02 (owner's choice A; testbed phase-2 plan note "Cube face labels")*. Each cube face looks along its named axis in the sensor's frame (PosX +X forward, PosY +Y right); RS `264a0685` had turned the four horizontal faces round. Roll and each face's up vector are unchanged. `sensor_config.json` `faces[].rotation_offset` is the truth for any capture, old ones included.
- [0047 — Declared scene values ("context") in every TrackedActors frame](0047-declared-context-in-tracked-actors.md) — *accepted 2026-11-09 (owner, testbed context plan); built 2026-11-10*. A held store on the world subsystem, filled from a render_api timeline, the `set_context` RPC or Blueprint, written on every `TrackedActors` frame as `properties.rs.context` (`{}` when empty, keys sorted, strings only). Read each frame as written; nothing carries forward. One owner per key, case-only twins refused, `""` means not set; a tracker named `rs` is refused.
- [0048 — One runtime environment state per world, in one format](0048-runtime-environment-state.md) — *accepted 2026-11-11 (owner, testbed environment-state plan); built 2026-11-11 to 2026-11-12*. Each world holds the world's and each named volume's climate and weather overrides on top of the authored assets, never written back to them. One format (`{"world", "volumes"}`, `climate`/`weather` groups, the unit in each number field's name, `null` clears) serves `-RSEnvironment=`, `get_environment`/`set_environment` and `properties.rs.environment` on every `TrackedActors` frame. `set_weather` is deleted; fog density, visibility and droplet size are deleted.
- [0049 — One sensor pipeline: collect on the game thread, compute on a worker, deliver a capture later](0049-one-sensor-pipeline.md) — *accepted 2026-11-13 (owner, testbed perf 3d plan); built in its steps 1-8 (2026-11-13 to 2026-11-14); step 9's repeated, untraced measurements taken (2026-11-14), its full lane not run; amended 2026-11-15 and 2026-11-16 (testbed perf 4 steps 1 and 2) and 2026-12-24 (the remaining sensors)*. A sensor's per-pixel work runs on a pool RS owns (`TSensorFrameWorker`, `rs.FrameWorker.Threads`), its per-pixel loops on a second pool RS owns (`rs.PixelLoop.Threads`), both sized from the logical core count by default; whole-picture arrays are reused between frames (`RS::RecycledArrays`). Its records reach the sinks on the game thread one capture later in frame order, with the settings of its capture; every sensor but the IMU is on it, through one class it owns (`FSensorFramePipeline`); the LiDAR's rays stay inside its capture. A session's backlog policy, `wait` (default) or `drop`, says what happens when the pipeline falls behind. Amends ADR-0035 and ADR-0041.
- [0050 — One kind of segmentation sensor per world: a start that would mix them is refused](0050-one-segmentation-label-kind-per-world.md) — *accepted 2026-11-15 (owner, testbed: "option 1"); built*. Each labelled mesh has one custom stencil, shared by every sensor in the world; a segmentation sensor needs either the class there (instances off, or two draws) or a per-object number (one draw). The world holds one kind at a time: a start that would add the other kind is refused with one Error and changes nothing, and a live change of kind beside another sensor is put back. A class the palette does not list gets one Warning per start (its colourised pixels are black); no picture changes.
  - 2026-11-19: *superseded by ADR-0052* (the one-draw kind and its refusal deleted at stage 2); its decision 6, the Warning for a class the palette does not list, stays.
- [0051 — The world owns the labels: one writer, one table, one data asset and tag prefix per world](0051-the-world-owns-the-labels.md) — *accepted 2026-11-17 (owner, testbed label plan stage 1); being built on `work/labels`*. The world's recorder is the only writer of label state on meshes: while a sensor that reads labels is alive it labels every mesh from its `RS_Seg` tags with the world's one data asset and tag prefix, and when the last one leaves it restores each mesh's own stencil and custom depth switch. A hand-typed stencil with no tag is not a label. ADR-0050's kind rule stays.
  - 2026-11-19: ADR-0050's kind rule went at stage 2 (ADR-0052); stage 1 and stage 2 are built on `work/labels`.
- [0052 — Instances by stencil draws: the world lends the stencil, records name the part and its owner](0052-instances-by-stencil-draws.md) — *accepted 2026-11-18 (owner, testbed label plan stage 2); being built on `work/labels`*. Inside one segmentation sensor's capture the world writes each labelled mesh's instance number into its stencil (low byte; high byte in a second draw once a number above 255 is handed out), the sensor draws, and the world puts back what rests there; the class is looked up from the number. A world hands out 65,279 numbers; the top 256 mean "a class and no instance".
  - 2026-11-19: built on `work/labels` (stage 2, commits 1 to 10); "What ran, and where" at its foot says what was run on it and what was not.
- [0053 — Shaders complete before a recording's first frame (segmentation, thermal; editor builds)](0053-shaders-complete-before-a-recordings-first-frame.md) — *accepted 2026-11-24 (owner, testbed item 5); piece 1 built on `work/labels`*. In the editor a material's shaders are built on first use and the mesh is drawn with the default material until they arrive, so a segmentation or thermal sensor's first frame was drawn wrong. Such a sensor asks the engine for every missing shader of the world at its start (no wait), and at the first capture of every recording repeats "ask, wait" until an ask finds nothing (at most 4 rounds, a Warning if it runs out). The wait is a switch (`bWaitForShadersAtRecordingStart`, default on, an ini value); with it off, a Log line that says so, one ask, and a Warning when jobs remain to be built.
  - 2026-11-24, later: the ask also asks for each used material's own shader map, an instance's parent's (decision 9); thermal's own shader step replaced by the rounds after its material swap (decision 10).
- [0054 — One folder, one recording; and every TrackedActors frame says who left](0054-one-folder-one-recording-and-who-left.md) — *accepted 2026-11-30 (owner, testbed item 6); built on `work/labels`*. A recording start refuses a session folder that already holds frame files unless it asks for a fresh start, which deletes the old recording first; the plugin never picks another folder, and the placed `BP_SensorWorldSubsystem` asks for one, so a map's own recording replaces its folder at every launch. "Continuing" a recording (`start_frame_number`) is removed: every recording numbers its frames from 0. Every TrackedActors frame carries `removed` (the actors and parts that left in that frame, and why; empty when nobody did). The numbering's sweep of its tracked parts is made at once, inside a recording too: it supersedes ADR-0052 decision 14's "never in the middle of a world recording".
- [0056 — Colour pictures are screen-encoded, exactly once](0056-colour-pictures-are-screen-encoded-once.md) — *accepted
  2026-12-12*
- [0055 — Thermal material mode: each pixel is checked against a distance picture taken with the scene's own materials](0055-thermal-pixels-checked-against-the-scenes-own-depth.md) — *replaced by 0057 on 2026-12-21; accepted 2026-12-08 (owner, the thermal camera's drawing, part 1); built on `work/thermal-true-depth`*. Before the material swap each thermal sensor renders distances from its own view with the scene's own materials; the thermal pass is two-sided and drops a pixel whose distance does not match, so leaf cards keep their holes and a back face is drawn only where the scene's own material draws it. See-through slots skip the check. Moving Nanite and skeletal meshes are held still for the distance picture; a sensor setting, `Config.bDisableWorldPositionOffset`, holds the world's vertex movement off in every sensor for the whole recording. Switch: `rs.Thermal.TrueDepth`. A material that shifts its own depth loses its pixels unless an allowance, `rs.Thermal.TrueDepth.DepthShiftAllowanceCm` (default 0), lets it through, at a price the record states.
- [0057 — Thermal material mode draws through the scene's own materials](0057-thermal-material-mode-draws-through-the-scenes-own-materials.md) — *accepted 2026-12-21 (owner, the thermal camera's drawing); replaces 0055*. Each scene material carries a switch and a thermal side, put there once by the scene tool; the thermal camera turns the switch on in its own view. The per-picture material swap, the distance picture and its check are deleted; an unprepared material is left out of the thermal picture and named.
- [0058 — A pixel's own colour shifts the sun it takes up](0058-a-pixels-own-colour-shifts-the-sun-it-takes-up.md) — *accepted 2026-12-25 (owner): on by default*. In material mode a pixel darker than its material's mean colour absorbs more sun and a paler one less; what that is worth in degrees comes from a second run of the level's own solver with slightly more absorptivity, so it lags the sun and fades at night. A sensor turns it off with `AbsorptionDetailStrength` 0, and off is the picture of before, byte for byte. Since 2026-12-28 the mean colour is measured on the surfaces that draw the material.
- [0059 — A surface remembers the shadows that lay on it](0059-a-surface-remembers-the-shadows-that-lay-on-it.md) — *proposed 2026-12-25*. With a sensor's `bShadowMemory` on, a pixel's sun pattern is the sum over the live sun shadow map and up to 11 kept ones of the past 7.7 hours, each weighted by how much of the surface's answer to that time is still there: a parked car leaves a cool patch that fades, a fresh shadow comes in slowly. A past nobody saw is assumed from the present geometry. Off by default, and off is the picture of before, byte for byte.
- [0060 — A smooth surface mirrors the sky](0060-a-smooth-surface-mirrors-the-sky.md) — *accepted 2026-12-25 (owner): on by default*. In material mode a smooth surface (by its own material's roughness) reflects more at a flat angle, and reflects the sky and the ground over the lobe its roughness gives it (since 2027-01-01; before, of the one direction it mirrors): windscreens and wet roads look colder than they are. The pixel carries the reflected radiance in channel B; `debug_reflected_env_temp` shows it. The objects around are mirrored since ADR-0065. A sensor turns it off with `ShineStrength` 0, and off is the picture of before, byte for byte.
- [0061 — An object in use is warm where it is used](0061-an-object-in-use-is-warm.md) — *accepted 2026-12-25 (owner)*. One tag, `RS_ThermalUse=Car`, makes a car one in use in material mode: its bonnet, grille, tyres, wheel centres and exhaust are warmer than an unused car's, follow its engine and speed, and warm and cool at their own pace (a bonnet gets warmer for some minutes after the stop). Measured values where there are any, placeholders marked. Spots of the largest rise, not a sum; the table's last column names an object's heat line, so a library holds 62 types. An object without the tag is drawn as before, byte for byte.
- [0062 — Which parts are warm in use is data, and a model says where they are](0062-which-parts-are-warm-is-data-and-a-model-says-where.md) — *accepted 2026-12-26; amends ADR-0061 (decision 6, limits)*. A recipe (which parts are warm, how warm at which speed, how fast) is data in an asset, and a project adds its own beside the plugin's `Car` and `ElectricCar`. A part is found by the name of a mesh, an empty component, a bone or a socket, and only what a model does not name is guessed from its box; since 2026-12-28 a bone's part is the box of what the bone moves. A picture as a spot's shape can be wrapped round a pipe or laid on by the mesh's texture layout, and a recording's first frame waits for it, 10 seconds at most. An object with more than 24 spots has their number in a frame's metadata, not the list.
- [0063 — A print pulls a surface toward what touched it, and fades as the touch and the material make it](0063-a-print-fades-as-the-touch-and-the-material-make-it.md) — *accepted 2026-12-26; builds on ADR-0061 and 0062*. "A hand of 33 °C touched this wall here for five seconds" leaves a print in material mode. It moves the surface part of the way toward the toucher's temperature, prints are taken oldest first, after a recipe's spots, and how strong it is, how it blurs and fades is worked out from the touch and from what the material conducts and holds. It removes itself below a thousandth. At most 240 spots and prints an object, and 32 prints on one place.
- [0064 — A labelled car that drives is warm by itself](0064-a-labelled-car-that-drives-is-warm.md) — *accepted 2026-12-26; on by default (owner); adds to ADR-0061 and ADR-0062*. A recipe names the labels it stands for (the plugin's `Car`: `Car`). An actor with such a label is watched; once it is seen to drive (five even moves in a row, or ten uneven ones, that go on as a car's do, over 3 km/h; one that is only placed is not) it is in use as if tagged, settled at the speed it was seen at, its front by the wheels its model names or by the way it drives. Its engine idles for two minutes after it stops, then goes off. One that never moves stays as it is. A tag, a component or `set_thermal_use` goes before the label; `RS_ThermalUse=off` keeps one car out, `bWarmLabelledVehicles=False` all of them.
- [0065 — A smooth surface mirrors what stands around it](0065-a-smooth-surface-mirrors-its-neighbours.md) — *accepted 2026-12-29 (owner): on by default; adds to ADR-0060*. In material mode a wet road, a bonnet or a windscreen mirrors the walls, cars and people around it, as at most 64 boxes a sensor, each side with a temperature of its own and with the windows and warm parts that differ from it. Pieces that look alike are joined, by squares of 20 m. A rough surface mirrors them softly. `Config.bMirrorNeighbours` False gives sky and ground alone; `mirror_neighbours` in `sensor_config.json` says which.
- [0066 — Rain wets a surface, and it dries](0066-rain-wets-a-surface-and-it-dries.md) — *accepted 2026-12-30 (owner) in substance: on by default; adds to ADR-0057, ADR-0059 and ADR-0060*. Beside its dry temperature a thermal level gets that of the same surface with a film of water: evaporation and rain in the one balance, darker in the sun, at most `WaterHold_mm` of water. In material mode what faces the sky and has nothing over it (one depth map from straight above) is drawn wet: its temperature, water's emissivity, smooth enough to mirror; walls and what lies under a bridge or a parked car stay dry. `Config.bWetSurfaces` False draws none of it; `wetness_frac` sets it by hand. Without rain every number is as before.
- [0067 — Rays show the true shape in a mirror](0067-rays-show-the-true-shape-in-a-mirror.md) — *proposed; off by default; adds to ADR-0060 and ADR-0065*. With `Config.bMirrorRays` a mirroring pixel sends `Config.MirrorRaysPerPixel` rays through the engine's ray tracing scene and mirrors what they meet in place of the 64 boxes: a car with its wheels and windows, a person in the pose of the same picture. What a ray meets is worked out by the code that draws it. A filter takes out most of the grain of few rays, from the pixels around and not over time. Direct3D 12 alone: Linux, and a computer that cannot trace, show the boxes; `mirrors_from` in `sensor_config.json` says which.

*(index gap 0013–0018 predates this entry; not backfilled here; 0027–0033 are not indexed here either)*

## Retired numbers

A retired number has no ADR here any more, and a citation of it still resolves: `tests/check_adr_references.py`
accepts a cited number with no file here only through a line below (or a testbed pointer), and a link to a
retired ADR's file only by the exact file name its line gives. One line per number, at the start of the line, in
exactly one of these forms (the checker fails a line that starts `- retired ADR-` in any other form, a number
listed twice or also pointed at, a successor with no file here, and a file name that is not the number's file):

    - retired ADR-NNNN — <title> — folded into ADR-NNNN (<date>) — `NNNN-<slug>.md`
    - retired ADR-NNNN — <title> — retired, no successor (<date>) — `NNNN-<slug>.md`

A folded ADR's still-true content is a dated "Folded from ADR-NNNN" section of its successor. The retired file
itself is kept in the archive repository, not in the public one.

- retired ADR-0013 — Per-pixel sun occlusion via Global Distance Field cone-trace — folded into ADR-0014 (2026-11-02) — `0013-sun-occlusion-via-global-distance-field.md`
- retired ADR-0019 — Thermal-sensor-v2 decouples from ProjectAirSim into a standalone UE 5.7 project; UE 5.8 deferred — retired, no successor (2026-11-02) — `0019-thermal-sensor-v2-decoupled-from-pas-on-ue58.md`
- retired ADR-0021 — Thermal material assignment model (granularity ladder + shared preset value-source) — folded into ADR-0022 (2026-11-02) — `0021-thermal-material-assignment-model.md`

## Testbed ADRs cited from RS

A decision about how RS and its companions fit together is an ADR in RealisticSensorsTestbed's
`docs/adr/`, not here, and RS cites some of them by number. `tests/check_adr_references.py` resolves a
cited number if `docs/adr/00NN-*.md` exists here **or** a pointer line below names it. One line per
ADR, at the start of the line, in exactly this form (the checker fails a line that starts
`- testbed ADR-` in any other form, a number pointed at twice, and a number that also has a file here):

    - testbed ADR-NNNN — <title> — <status> — RealisticSensorsTestbed `<path in the testbed>`

The path is code, not a link: RS is checked alone, without the testbed, and no link in `docs/adr/`
leaves it.

- testbed ADR-0042 — Unit tests stay in the plugin; stage maps, test assets and end-to-end checks live in the testbed — accepted — RealisticSensorsTestbed `docs/adr/0042-tests-split-between-plugin-and-testbed.md`
- testbed ADR-0043 — The public repositories start with fresh history; the earlier repositories are the archive — accepted — RealisticSensorsTestbed `docs/adr/0043-public-repos-start-with-fresh-history.md`

## Open (will become ADRs once grilled)

Deliberately deferred — better designed **from concrete instances than cold** (rule of
three). Guardrail: when the *first* instance lands, stop and design the abstraction
*then* — don't bolt on a second bespoke implementation.

- **0007 (pending)** — the source/emitter model: factor "directional" out of the
  `EThermalSourceShape` enum (it has no shape) into a parametric *position-or-direction +
  extent + cone-half-angle*, with "directional" as the degenerate infinitely-far case,
  before multiple-suns / spot-cones / oriented-panels / area-sources (task #79) forces
  it. → design when #79 is scheduled, or fold into M3.10.8 if restructuring source
  *behavior* there makes touching source *geometry* natural.
