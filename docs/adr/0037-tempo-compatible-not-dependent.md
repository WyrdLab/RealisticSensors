# 0037 — Tempo-compatible, not Tempo-dependent

> **Status (2026-10-02): Accepted** (owner). Decided by the owner in a design session (the thermal host project, 2026-09-28).
> The work is phased in the thermal host project's `docs/plans/2026-09-28-rs-tempo-compat-plan.md`. Built and measured: phases 0, 1,
> 3 (the `RealisticSensorsTempo` adapter), 4 (RS thermal inside a consumer's Tempo renderer) and 6 (the deletions), i.e.
> decisions 1, 2 and 3, and decision 5 on Windows, as recorded under **Amendments**. NOT built: phase 5 — decision 4,
> the gRPC services — and decision 5 on Linux (the rendered Linux check is unrun).
> Accepted on this ADR's own criterion (phases 3–4 built and verified): the decisions that shape RS — core depends on
> neither ROS nor Tempo, adapters implement neutral hooks — are in the code and measured. Decision 4 stays a decision
> not yet carried out; it does not change the others.

## In plain terms

Tempo (tempo-sim) is an Unreal framework for driving a simulation from outside. It gives external programs:
- gRPC control of time: pause, fixed steps, advance N steps;
- world control: spawn, move and set properties;
- geography: date, time of day, sun, georeferencing;
- its own cameras;
- ROS 2 through TempoROS.

Projects that want sensors driven "the robotics way" increasingly adopt it. The thermal host project's consumer, the downstream
renderer, already has.

RS is a **sensor** plugin: thermal and the other sensors, recording, and outputs. It does not own the world.
The decision is that RS works well **inside** a Tempo project and still works **without** Tempo:
- a project that wants Tempo-style control gets "Tempo + RS";
- a project that does not want Tempo gets RS alone, unchanged.

## Decision

1. **RS core never references Tempo.** All Tempo-specific code lives in ONE optional plugin, `RealisticSensorsTempo`,
   which depends on RS and, of Tempo, on TempoGeographic only (plus the engine's GeoReferencing and SunPosition
   plugins; not TempoCore). It mirrors `RealisticSensorsROS`: one opt-in per
   ecosystem. RS core gains only neutral hooks, for example a pluggable time-of-day / sun source.
2. **One clock, one sun.** When `RealisticSensorsTempo` is active:
   - **Thermal physics** advances by the world's elapsed seconds, which Tempo steps and pauses.
   - **Time of day** (sun position, air temperature) is READ from Tempo's geographic service.
   - **RS's own time-of-day setter, rate and sun driver** refuse with an error that names Tempo. They do not no-op.
   - **Capture timing** follows world time. *Correction (2026-09-29):* when this was written it did NOT: FixedTimestep
     counted the engine tick's undilated delta, so a Tempo-paused world was re-captured ~10×/s and fast steps were
     lost (found in the thermal host project). RS `83b3f3a` made it true: the cadence reads world time, and no
     instant is captured twice.
3. **`/clock` is an explicit choice.** `RealisticSensorsROS` gets a setting: **Auto** (today's behaviour: publish unless
   TempoROS's clock server is on), **Always**, or **Never** (another simulator owns the clock, e.g. Gazebo). The
   choice is recorded in each session's sensor config.
4. **Control transports:**
   - **Under Tempo:** RS's control API is served as **gRPC services registered with Tempo's server**
     (`ITempoServiceProvider`). The `.proto` files are the single written contract.
   - **Scope:** the RS-only methods only, 14 sensor/recording and 8 thermal/weather, mirrored one-to-one with the
     JSON-RPC names and fields. World control (find actors, transforms, movement targets, console, world status) is
     NOT offered over gRPC; Tempo's own services do that.
   - **Standalone:** RS's JSON-RPC API remains the path without Tempo, **frozen**: no new methods, and its schema
     is kept in step with the `.proto` contract.
   - *Amended 2026-10-22 by ADR-0044:* the schema is the JSON-RPC contract; new methods, tighter checks and
     structured errors are allowed, each in the schema and its tests in the same commit, and the one break reaches
     consumers at the fresh-history re-pin.
5. **RS must build and run in a packaged (cooked) Development build, Windows and Linux.** This is a prerequisite
   of everything above; it was never done before (an idea of the thermal host project).

## Amendments

- **2026-09-29, as built (the thermal host project's plan, phase 3).** Decision 2's "thermal physics advances by the world's
  elapsed seconds" is realised through the neutral hook `IThermalTimeSource` (`Control/ThermalTimeSource.h`): physics
  advances by the seconds the OWNER's time-of-day clock advanced continuously. For Tempo that is
  `DayCycleRelativeRate × world seconds`: equal to world seconds at Tempo's default rate 1, zero at rate 0 (the downstream
  renderer's frozen day), and 60× at a 60× time-lapse, so the hour and the physics never drift apart (RS's own one-clock rule:
  hour change = thermal seconds / 3600). A literal "world seconds" reading would let a time-lapse move the sun without
  the surfaces keeping up. The owner's discontinuities (Tempo `SetTimeOfDay`) snap the hour and march nothing, as RS's
  own setter does. **Owner confirmed 2026-09-30**, with a change still to build: make it an OPTION (an enum on the
  owner hook / RealisticSensorsTempo) whose DEFAULT is this behaviour ("follow the owner": a frozen owner day freezes
  the thermal physics too). The other value(s) let the thermal simulation keep running on world seconds while the hour
  follows the owner (e.g. the downstream renderer's day-cycle rate 0 with surfaces still relaxing). **Built 2026-09-30
  (the thermal host project)** — on RS's side, not the hook: `EThermalOwnerPhysicsClock` on `UThermalWorldSubsystem`
  (`SetOwnerPhysicsClock`, console `rs.Thermal.OwnerPhysicsClock`), default `FollowOwner` (the behaviour above);
  `WorldSeconds` advances physics by the world's DeltaTime while the hour still snaps to the owner's. Plain world
  seconds, NOT scaled by RS's rate, chosen because `SetTimeOfDayRate` is refused under an owner and the thermal host
  project's DefaultGame.ini sets `TimeOfDayRate_hours_per_sec=0`, so a rate-scaled WorldSeconds would stay frozen with no way to
  unfreeze it. Confirmed by the owner 2026-10-01. The start value is `Config`
  (`OwnerPhysicsClock=WorldSeconds` in DefaultGame.ini); the per-frame `thermal_stats.owner_physics_clock` is the value
  each frame was captured under. Recorded as `owner_physics_clock` in `get_thermal_inputs` and
  every `sensor_config.json`. RealisticSensorsTempo does not set it yet.
- The Tempo sun is aimed by RealisticSensorsTempo with Epic's `USunPositionFunctionLibrary::GetSunPosition` (the model
  Tempo's `TempoSunSky` uses), so a spin-up's march and the deep-ground seed get a real sun at any hour; it is checked
  against Tempo's rendered light once per world.
- `/clock`: RealisticSensorsROS `Clock` = Auto / Always / Never; every `sensor_config.json` records it under
  `sinks.ros`, and records `time_owner`.

## Why

- **Tempo's reach:**
  - Tempo is a sound choice for teams that need external lockstep control. The downstream renderer uses its time,
    world, geographic, sensor and ROS-bridge services.
  - Rebuilding those in RS would duplicate a maintained project.
  - Tempo has no thermal or infrared sensing, so RS's value inside Tempo is clear.
- **Not dependent — measured 2026-09-28 against Tempo `e20f56f`:**
  - **TempoCore cannot build on an unmodified engine.** Every Tempo module inherits `TempoModuleRules`, which
    exists only in Tempo's patched UnrealBuildTool. Setup rebuilds UBT and AutomationTool and patches engine
    plugins, all-or-nothing per engine version.
  - **On Windows it needs** Administrator rights (engine in Program Files), Git Bash on every build, jq, and the
    .NET Framework SDK.
  - Requiring that of every RS user (e.g. a consumer project) is not acceptable.
  - TempoROS alone needs no engine modification, so `RealisticSensorsROS` stays as it is.
- **gRPC over hand-rolled JSON-RPC under Tempo:** a typed contract with generated clients (Python, C++, Rust),
  served by the server the project already runs. It avoids a second gRPC stack in-process. Unverified: two copies
  of the gRPC libraries in one process may clash at link time. It is avoided rather than tested.
- **ROS stays for sensor data.** gRPC and ROS carry different traffic: control vs. streamed frames. Tempo's own
  consumers (the downstream renderer) use gRPC for control and ROS for frames.

## Consequences

- **Standalone RS is unchanged**, apart from the packaged-build fixes and the neutral hooks.
- **Two control transports** exist, with one contract; JSON-RPC is frozen, so drift is bounded.
- **RS's movable-actor contract** (`IRSControllableActor`, `set_actor_target`, `get_movement_state`) is redundant under
  Tempo. Decided in the thermal host project's plan, phase 6: the contract STAYS, for the standalone path.
- **Tests and verification:**
  - Every RS claim about "packaged builds" (ADR-0024's cooked-build rationale, ADR-0036's coverage) stays UNRUN
    until phase 0 of the plan passes.
  - Tempo-mode behaviour needs its own tests: time following, refused setters, the `/clock` setting.
- **Engine safety:** RS work never writes to a shared engine install. Tempo's engine mods and TempoROS's packaging
  scripts go on a separate engine copy or into Tempo's pre-modded Linux container.
