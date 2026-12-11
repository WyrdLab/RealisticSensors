# 0009 — Standalone stage umaps (no persistent shell)

## In plain terms

A *showcase stage* is one scene in the thermal regression suite — S00 holds a single
30 °C cube; S01 holds three cubes covering Tier-0/1/2; S02 holds a textured plate and
a hot point; and so on through S06. Authoring these stages requires deciding **how
they live on disk** and **how the test harness switches between them**.

ADR-0008 went with the textbook UE pattern: a *persistent shell* umap holding the
actors every stage shares (the directional sun, the auto-recording BP world
subsystem, the unbound climate volume), and *sublevels* — one per stage — that
each carry the stage-specific actors. The harness loads the shell once, streams the
right sublevel in, and asserts.

The pattern *worked* but had two real frictions. **Editor:** every new sublevel
defaults to `Blueprint` streaming method in UE 5.7, meaning the persistent shell
doesn't auto-load it on open. Scott manually flipped each sublevel to
`Always Loaded` once, saved the shell, and never touched it again — except when
adding a stage, which meant the harness would silently fail to find the new
sublevel's actors until someone remembered. **Runner:** there was no clean way to
*switch* stages in one editor session. Always-Loaded meant every stage's actors
existed in the world at once (avoided label collision only because the `S##` prefix
made them globally unique); flipping at runtime needed code we hadn't written.

This ADR replaces that pattern. **Each stage becomes a standalone umap**: it
contains its own copy of the sun, the BP subsystem, the climate volume — grouped
into a `Persistent` folder — *and* its stage-specific actors. There is no persistent
shell. The harness swaps stages by issuing `open
/RealisticSensors/Maps/ThermalSublevels/<stage_name>` over the RPC, which works
because `USensorApiSubsystem` lives on the `GameInstance` and survives the world
swap (not so — corrected below, 2026-10-26). Editing a stage is "open the umap, edit, save"; running one is "launch with
the stage as the startup map, or `open` to it"; switching is `exec_console_command`.

The cost is duplication of the persistent fixtures across N umaps. The benefit is
zero streaming-method housekeeping, zero new C++ subsystem code, and a per-stage
artifact that ships standalone.

## Decision

### Each stage is a standalone umap

```
RealisticSensors/Content/Maps/ThermalSublevels/
├── S_Persistent.umap          # template / "source of truth" for copy-paste
├── S00_Static.umap            # contains a `Persistent` folder + stage actors
├── S01_StaticModes.umap
├── S02_TextureAndSource.umap
├── S03_TierSourceCoupling.umap   (future)
├── S04_Wind.umap                  (future)
├── S05_SourceWarmup.umap          (future)
└── S06_Diurnal.umap               (future)
```

`ThermalShowcase.umap` (the prior persistent shell) is **removed**.
`S_Persistent.umap` is the *template* — a tiny umap with the persistent fixtures
and nothing else. When a new stage is authored, the path is:

1. Save `S_Persistent.umap` as `S##_<NewStageName>.umap`.
2. Add stage-specific actors.
3. Save.

The `Persistent` folder inside each stage groups the copied fixtures in the
outliner for editor clarity. The folder name is editor metadata; the harness
doesn't read it.

### The persistent fixtures (copied per stage)

Three actors live in every stage's `Persistent` folder:

1. **`Sun_Directional`** — a `DirectionalLight` with the `Sun` tag, driving R6/R12/R13.
2. **`BP_SensorWorldSubsystem`** — a placed Blueprint instance that auto-starts a
   recording session on `BeginPlay`. Stage `test.py` takes over via `force=True`
   and restores on exit.
3. **`AThermalEnvironmentVolume`** with `bUnbound=true` and
   `DA_Climate_TemperateSummer` — the default climate. Stage-specific overrides
   (S04's wind override, S06's indoor garage) live as *additional* env volumes in
   the same stage umap, layered on by priority.

These are *copies*, not references. Per-stage variation (e.g., S04 binds a wind
override, S06 swaps in a different climate DataAsset) is a *feature* of the
standalone model.

### The runner uses `exec_console_command("open …")` to swap stages

For multi-stage regression in one UE process:

```python
rs.exec_console_command(
    "open /RealisticSensors/Maps/ThermalSublevels/S01_StaticModes")
time.sleep(8)   # let the world reload + sensor init + BP_SensorWorldSubsystem auto-record
```

The RPC server stays up across the swap (confirmed empirically — see NOTES G61).
A short settle wait covers world load + actor BeginPlay + sensor initialisation;
once `find_actor` returns the new stage's actors, the harness proceeds normally.

This replaces the proposed `URsShowcaseSubsystem` (a new C++ world subsystem with
`SetActiveStage(FName)` + `LoadStreamLevel`/`UnloadStreamLevel` plumbing). Zero
new C++ — we use UE's 20-year-old `open` primitive.

### Maintenance-drift cost is small

The "but I'll have to update fixtures in N umaps" objection is mostly answered by
Blueprint-class inheritance:

- `Sun_Directional` defaults are stable; if they change, that's a stage-by-stage
  consideration anyway (S06 might want a different sun intensity for night).
- `BP_SensorWorldSubsystem` is a *Blueprint class*. Placed instances inherit
  class-level defaults. Editing the BP class propagates to every stage's instance
  automatically.
- `AThermalEnvironmentVolume` references `DA_Climate_TemperateSummer` (a
  `DataAsset`). Edit the DataAsset → every instance refreshes. The only
  per-stage drift is *which* DataAsset is referenced, and that's per-stage by
  design.

The remaining drift surface — a one-time fixture-set change that needs to
propagate to every stage — is N copy-paste operations, ~5 minutes for the full
set. Acceptable.

### Alternatives considered

- **Persistent shell + Always-Loaded sublevels (status quo before this ADR).**
  Rejected: required manual streaming-method flipping per new sublevel; editor
  outliner accumulated all stages' actors; no clean swap mechanism.
- **Persistent shell + `Blueprint`-streamed sublevels + new
  `URsShowcaseSubsystem`** managing `LoadStreamLevel`/`UnloadStreamLevel`.
  Rejected: ~150 LOC of new C++ for a problem the existing `open` primitive
  solves. Would have added a delegate, a console exec, an RPC, and persistent-shell
  ownership for the active-stage flag.
- **Level Instances** (one tiny `LI_StageFixtures.umap` referenced by each
  stage). Rejected by Scott: LI's shared-edit semantics mean a tweak to one
  stage's sun would propagate to all stages. The model wants per-stage
  *independence* (S04's wind override, S06's indoor climate), which is the
  *opposite* of LI's intent.
- **A separate `ShowcaseTour.umap`** that includes the standalone stages as
  spatially-offset sublevels for a museum-style demo walkthrough. **Not
  rejected** — kept as a *separate future deliverable*. It composes with this
  ADR (the standalone stages are the regression artifacts; the tour is the demo
  artifact) and has no overlap with #81's coverage goal.

### What this changes vs ADR-0008

ADR-0008's §"Persistent shell composition" is **superseded** — there is no
persistent shell. The three actors named there (Sun_Directional,
BP_SensorWorldSubsystem, the unbound TemperateSummer volume) now live as copies
in each stage's `Persistent` folder.

ADR-0008's §"Test contract" item (1) — *"The sublevel loads cleanly via
`LoadStreamLevel(<S##>_<name>)` into `ThermalShowcase.umap`"* — is replaced by:
*"The standalone stage umap loads cleanly via
`open /RealisticSensors/Maps/ThermalSublevels/<S##_name>` (or as the UE startup
map). `BP_SensorWorldSubsystem` in the stage's `Persistent` folder auto-starts a
recording session; `test.py` takes it over."*

Everything else in ADR-0008 — the coverage matrix, the build order, the harness
shape (`StageRunner` + `ActorRegion`), the AABB-RPC vs seg-mask cross-validation
decision — is unchanged.

## What this commits us to

- **Stage actors are copied per umap, not shared via streaming.** This was already
  true under ADR-0008 (§"Stage actors are *copied per umap*, not shared"); the
  new model just extends the rule to the *persistent* actors too.
- **`USensorApiSubsystem` is and stays a `GameInstance` subsystem.** If it
  becomes a `World` subsystem, the `open` swap stops working (the RPC server
  would tear down with the world). Verified empirically here; encode as a
  comment at the subsystem's class declaration if it ever needs reinforcing.
  - *Corrected 2026-10-26 (testbed 2.1d T4b):* it is a `UWorldSubsystem`
    (`SensorApiSubsystem.h`), and the swap works anyway: the reply to the open is
    written before the engine travels, and the new world brings up its own server.
    The swap does not need the server to survive it; the client waits for the new one.
- **`exec_console_command("open …")` + a settle wait is the swap mechanism.** A
  productionised wrapper (`StageRunner.__enter__` calling `open` by convention)
  is the natural next step but not part of this ADR — the decision is the
  *model*, not the runner's specific control flow.
  - *Corrected 2026-10-26 (testbed 2.1d T4b):* the swap is the typed `open_map`
    method and `rs_client.testing.open_map_and_wait`, which proves the server it
    reaches is the new world's; console exec is off by default. The model above stands.
- **The `Persistent` folder name is part of the convention.** Tools that want to
  enumerate fixtures (e.g., a future "reset to template" Python helper) can
  filter by `FolderPath`.

## What's deliberately deferred

- **Museum-style `ShowcaseTour.umap`** — a future demo deliverable that
  references the standalone stages as spatially-offset sublevels with a
  "walk-to-activate" interaction. Doesn't conflict with this model; doesn't
  block #81.
- **Productionising the `open` swap into `StageRunner.__enter__`** — currently
  the swap is driven by an ad-hoc `open_stage.py` helper at the WSL command
  line. Moving it into the harness so `python test.py` is the only command
  needed is a small follow-up cycle. Design question to resolve at that time:
  always-open (slow but stateless) vs open-only-if-different (needs a
  `get_current_map` RPC).
- **A `wait_for_world_ready` RPC** replacing the current 8-second sleep after
  `open`. The sleep is empirically sufficient but blunt; a proper readiness
  signal (e.g., "first `find_actor` succeeds for an actor expected by the new
  stage") is cleaner. Defer until flakiness demonstrates the need.
- **A "reset to template" Python helper** that re-syncs a stage's `Persistent`
  folder against `S_Persistent.umap`. Useful if fixture drift becomes a real
  pain; not built until it does.
