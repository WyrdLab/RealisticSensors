# 0006 — Surface conditions: one abstraction for wet / snow / frost / dust / soot / scorch

> **Status (2026-05-26):** Designed alongside R14 (weather, M3.10.9) per the
> README guidance that this ADR be authored *when its first instance is built*.
> R14 introduces two surface-condition instances at once (wetness from rain;
> cold-layer snow), forcing the abstraction. Frost / dust / soot / scorch /
> per-pixel decals are future instances that must slot into the same shape.

## In plain terms

A *surface condition* is anything that sits on top of an actor's normal thermal
surface and changes how it heats, looks, and rules with the air around it —
**wet**, **snow-covered**, **frosted**, **dusty**, **sooted**, **scorched**.
Each of these is structurally the same kind of thing: there is some coverage
(how much is on it), it changes the surface's emissivity (and sometimes
absorptivity), it may pull or pin the temperature, and it may add an energy
term to the heat balance (evap cooling for water, none for snow's hard clamp,
etc.). We design *one* descriptor that all of them inhabit, so that adding the
next one is a data exercise and not a fresh C++ branch each time. The first
two instances — wetness and snow — implement themselves in v1 (M3.10.9). The
abstraction is what survives.

## Decision

Every surface condition is a tuple of **five fields**, evaluated per-actor per
frame against the local environment:

```
FSurfaceCondition {
    float    Coverage;                  // 0..1 — fraction of surface covered
    float    EmissivityTarget;          // ε the wholly-covered surface takes
    float    AbsorptivityTarget;        // α_solar the wholly-covered surface takes
    float    BulkTempClamp_C;           // optional cold-layer pin (TNumericLimits<float>::Max() = no clamp)
    float    EnergyBalanceFlux_W_per_m2;// optional Q-term added to the solver per m² (e.g. evap cooling)
}
```

The applied effect lerps each property by `Coverage`:

```
ε_eff       = lerp(material.ε, EmissivityTarget,    Coverage)
α_eff       = lerp(material.α, AbsorptivityTarget,  Coverage)
T_clamp     = (Coverage > threshold) ? BulkTempClamp_C : MAX  // hard or soft clamp; see below
Q_balance  += EnergyBalanceFlux_W_per_m2 × A_surf × Coverage
```

Each surface-condition *kind* (Wet / Snow / Frost / Dust / Soot / Scorch) is a
**rule that produces an `FSurfaceCondition` per actor**, sourcing `Coverage`
from one of three patterns:

| Coverage source | Driven by | Examples |
|---|---|---|
| **Environmental** (per-actor derived) | World state × actor exposure (`SkyViewFactor`, `RS_WeatherShelter`, `up_facing`) | Wet from rain, snow from snowfall, frost from cold-clear-night, dust from world dust load |
| **Authored** (per-actor tag or component property) | Tag literal (`RS_SurfaceCondition=wet,0.5`) or scripted set | Calibration test fixtures, scripted scenes |
| **Stateful** (v2 — Tier-1-pattern ODE on Coverage) | Coverage evolves toward setpoint with `τ` | Drying surfaces, soot/scorch decay, snow accumulation depth |

For v1 (R14):
- **Wet (rain-driven)** — environmental coverage; `ε_target = 0.96`; `α_target = material.α` (rain doesn't change solar absorptivity meaningfully); `T_clamp = MAX`; `Q_flux = -h_mass·Δρ_vapor·L_v` (cooling)
- **Snow (snowfall-driven)** — environmental coverage; `ε_target = 0.85`; `α_target = 0.15` (high snow albedo, low solar absorption); `T_clamp = 0.0` (cold-layer); `Q_flux = 0` (clamp handles it)

For v2:
- Coverage may be stateful (`UThermalObjectComponent::CurrentWetness` evolves with `τ_drying`)
- Per-pixel coverage via the axis-4 surface-state RT (scorch trails, hand-prints) — Coverage is sampled per-pixel from the RT instead of being uniform per actor

Future instances (post-v2, by example):
- **Frost** — coverage from `T_surface < 0°C × humidity × clear-sky-cooling`; ε ≈ 0.96; α ≈ 0.6; T_clamp = MAX; Q = 0
- **Dust** — coverage from world `Weather_DustLoad × deposition_rate × time`; ε ≈ 0.92; α ≈ 0.7 (dark dust); T_clamp = MAX; Q = 0
- **Soot** — authored or burn-residue coverage; ε ≈ 0.98; α ≈ 0.95 (very dark); T_clamp = MAX; Q = 0
- **Scorch** — stateful per-pixel coverage that decays slowly; ε ≈ 0.95; T_clamp = MAX; Q = 0 (it's a *cosmetic* layer, not an active heat source — that's a separate "ongoing fire" tag)

### Composition (multiple conditions on the same actor)

A surface can have **multiple conditions stacked** — e.g., a wet sooty surface
after rain on a barbecue grill. Composition rule:

- **Emissivity / absorptivity** lerp from material baseline through each
  condition's target in registration order, weighted by each's coverage.
  Practical effect: dust covering soot covering bare metal blends 3-way.
- **`T_clamp`** uses the *minimum* (most aggressive cold-layer wins). Snow + wet
  → snow's 0°C clamp dominates.
- **`Q_flux`** sums linearly. Evap cooling and (hypothetical) "ice melt
  endotherm" stack.
- **Coverage** values are independent (sum can exceed 1; doesn't matter,
  since each lerp is local).

v1 ships only Wet + Snow, which are mutually exclusive in practice (`Snow`
weather doesn't produce Wet coverage simultaneously). Composition is needed
when the third instance (frost or dust) lands and combinations become real.

### Authoring grammar (preview, builds out per-instance)

```
RS_SurfaceCondition=<kind>,<coverage_or_auto>[,<key=val>...]

Examples:
  RS_SurfaceCondition=wet,0.5          # fixed 50% wet, ignore world weather
  RS_SurfaceCondition=wet,auto         # derive from world × actor exposure (v1 default)
  RS_SurfaceCondition=soot,0.8         # 80% sooty regardless of weather
  RS_SurfaceCondition=snow,auto        # snow when world snows AND actor is up-facing exposed
```

`auto` is the default when no second arg given. Multiple tags stack (the
composition rules above apply).

The existing shelter tag `RS_WeatherShelter=true` is a *gate* on environmental
coverage — it forces `Coverage=0` for any environmentally-driven condition.
Authored conditions ignore it (an authored `wet,0.8` cube stays wet under shelter).

## Why this shape

- **One read path** (per-actor `EvaluateSurfaceConditions(actor, env)` → list of
  `FSurfaceCondition`) feeds both the solver (`Q_flux`, `T_clamp`) and the
  shader (`ε_eff`, `α_eff` pushed to per-actor MID scalars). Same pattern as
  `ComputeSkyViewFactor(actor, env)` today — small per-actor derivation, called
  from `ComputeEquilibriumTemp_C` and `StepODE` and the MID push.
- **Coverage decouples the source from the effect.** Same kind (Wet) can come
  from world rain (environmental), a per-actor tag (authored), or a per-pixel
  RT (stateful axis-4 sequel) — the consuming code doesn't care.
- **Cold-layer is data, not control flow.** Snow being a clamp + ε override is
  expressed in the same struct as wetness being an energy term, so the solver
  doesn't grow a switch per condition kind.
- **Stacking is free.** Composition rules are agreed in this ADR; future kinds
  inherit them without per-kind code in the composition path.
- **The "axis 4 sequel" plugs in cleanly.** Per-pixel coverage from a UV-space
  RT (queued in ADR-0002 § axis 4 / `RESEARCH_thermal_authoring_findings.md`
  §7) supplies Coverage at the pixel level instead of per-actor — the rest of
  the abstraction is unchanged.

## Alternatives considered

- **One C++ class per condition kind.** Rejected: each kind would re-derive
  coverage, re-push MID scalars, re-thread into the solver. N kinds → N copies.
  The pattern this ADR retires is the temptation to do `if (IsWet) {...} else
  if (IsSnowy) {...}` in the solver.
- **Modeling wetness as a per-actor `float Wetness` UPROPERTY only.** Works for
  v1 but doesn't generalize — snow's cold-layer clamp doesn't fit, frost
  doesn't fit, multi-condition stacking doesn't fit. The struct generalizes;
  the bare float doesn't.
- **A C++ enum-driven jump table** (`switch (Kind)`). Same problem as one
  class per kind, plus an enum we'd grow forever.

## Open questions (deferred to future instances)

- Per-pixel composition order when axis-4 RTs land — does scorch (per-pixel,
  stateful) get evaluated before or after wetness (per-actor, environmental)?
  Defer to the first stage that demands both.
- Coverage threshold for `T_clamp` — currently picked at 0.5; will need tuning
  once snow accumulation has fractional values. v1 picks `0.1` (any meaningful
  snow → clamp); revisit on first per-pixel snow stage.
- Whether `Q_flux` is sign-conventioned (negative = cooling) or magnitude +
  direction — design when the first non-evap energy-balance instance lands.

## References

- [ADR-0002](0002-three-axis-composition.md) — original 3-axis composition (axis
  4 = stateful surface state, this ADR's natural successor).
- [ADR-0004](0004-environment-as-volumes.md) — `AWeatherEnvironmentVolume`
  (renamed from `AThermalEnvironmentVolume` in v1) supplies the world state
  that environmentally-driven coverage reads from.
- [ADR-0011](0011-weather-state-is-spatial.md) — why weather goes through
  per-actor env (not MPC), so this abstraction's `Coverage` derivation lives
  in `GetEnvironmentAt(loc) + ComputeActorWetness(actor, env)` and not on a
  shader scalar.
- `PLAN.md` M3.10.9 (the original thermal repo — not part of RS) — R14 milestone where v1 wet/snow ship.
- `RESEARCH_thermal_authoring_findings.md` §7 — axis-4 sequel.
