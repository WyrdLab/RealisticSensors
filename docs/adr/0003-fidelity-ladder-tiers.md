# 0003 — The fidelity ladder: Tier 0 static / Tier 1 relaxation (default) / Tier 2 physics (opt-in)

## In plain terms

An object's temperature can be specified at three levels of effort:

- **Tier 0** — just say what temperature it is (a number, or a painted texture).
  Nothing evolves.
- **Tier 1** (the default) — say roughly how *sluggish* it is: fast like a thin metal
  sheet, slow like a concrete block. It then drifts toward whatever its surroundings
  imply, with one knob, always stable.
- **Tier 2** (opt-in) — give it real material physics: heat capacity, conductivity. It
  runs a proper heat-transfer simulation.

Most things should be Tier 1. You reach for Tier 2 only when heat-capacity
differences need to be *quantitatively right* — and you pair it with a material
library so you're picking "steel" or "concrete", not typing in numbers.

## Decision

- **Tier 0 — static**: temperature authored directly — a single value (`RS_Thermal=`)
  or a baked texture (`RS_ThermalTex=` / `RS_ThermalTexPattern=`). No coupling, no
  dynamics; no `UThermalObjectComponent`.
- **Tier 1 — relaxation (the default dynamic mode)**: the bulk temperature relaxes
  exponentially toward an equilibrium with one knob, the thermal time constant τ
  (preset Fast/Medium/Slow or an explicit seconds value). No Watts, no heat capacity,
  no conductivity. The update is the *exact* exponential solution, unconditionally
  stable for any time step. Tag: `RS_ThermalDynamic=`.
- **Tier 2 — physics (opt-in)**: the resistance-network ODE — explicit heat capacity
  (ρ·c_p), conductive links, radiative/convective lumps, integrated each step. Gated
  behind a mode flag / the `RS_ThermalPhysics=` tag; meaningful mainly when
  heat-capacity-driven transient divergence must be accurate. To be paired with a
  material-property library so the numbers come from a named material, not hand entry.

## Why

The pre-pivot system shipped *only* the Tier-2 ODE — the un-authorable parameters the
whole effort was meant to eliminate (an external review flagged exactly this). The
ladder makes the **default** the parameter-light option, keeps the physics path for
when it's genuinely needed, and gives a smooth "more effort → more fidelity" gradient
instead of an all-or-nothing choice. It is the concrete mechanism behind ADR-0001's
"minimize human-required parameters".

## Consequences

- Tier 1 is what almost every scene uses; Tier 2 + the material library is part of the
  contingent "calibrated pipeline" of ADR-0001.
- Sources/sinks are Tier-2-flavoured today (a fixed temperature, optional Watts); a
  planned refinement makes a *source* itself a Tier-1 relaxation object with a target
  temperature — that's how engine warm-up curves land without a new mechanism.
