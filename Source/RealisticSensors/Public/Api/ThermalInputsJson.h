// ThermalInputsJson.h — the `get_thermal_inputs` entry builders.
//
// What the SOLVER used, not what was authored: a tag says `alpha=0.15,wet,1.0`,
// and the number that reaches the equilibrium is α clamped, wetness composed with
// the weather at the probe, evaporation at the wind-augmented h_c. These two
// functions serialize one resolved key — inputs / outputs / provenance — and they
// go through `UThermalWorldSubsystem::Resolve{Component,Level}Inputs`, the SAME
// resolvers the solve calls (the design is in rs_client's ThermalOps.get_inputs docstring).
//
// Public, and REALISTICSENSORS_API, for ONE reason: the anti-drift fence. The RPC
// handlers live in Api/Handlers/ThermalHandlers.cpp, private to the module and not
// exported: no test can link them, so a test could only re-implement the serialization —
// which is exactly the second parallel resolution this design exists to prevent. The
// automation test `RealisticSensors.Thermal.InputsRpc.*` calls these directly and
// compares every `inputs` field to a direct resolver call.
//
// The KEY block (`actor`/`rs_name`/`component`, or `scope`/`name`/`class_id`) is
// the caller's to set: level scopes spell themselves through the handler's own
// wire table, and there is no reason to duplicate it here.
#pragma once

#include "CoreMinimal.h"

// Forward-declared, not included: these signatures only take FJsonObject BY
// REFERENCE, so no public consumer inherits a Json include from this header (and
// Json stays a PRIVATE dependency of RealisticSensors — the tests module carries
// its own edge). Implementations include Dom/JsonObject.h themselves.
class FJsonObject;

class UThermalObjectComponent;
class UThermalWorldSubsystem;
struct FThermalLevel;
struct FThermalLevelKey;

namespace RS::ThermalInputs
{
    /** Set `inputs` / `outputs` / `provenance` on `OutEntry` for one registered
     *  thermal component, resolved at the CURRENT clock and environment (the
     *  environment at the component's own location, exactly as StepODE resolves it).
     *  Changes nothing: pure inspection.
     *
     *  The resolution is the TIER-1 one, for EVERY component: `provenance` carries
     *  `dynamics_mode`, `directional` and `skip_dynamics` so a reader can tell when
     *  that is not what the solver used (Tier-2 runs the Q_net ODE, skip-dynamics
     *  holds at its target, a directional source is a source).
     *
     *  `TWS` is non-const because the resolver routes through the occlusion traces.
     *  @param TWS       The world's thermal subsystem whose clock, environment and
     *                   resolvers are read.
     *  @param Comp      The component to resolve.
     *  @param OutEntry  Receives the `inputs`, `outputs` and `provenance` objects,
     *                   replacing any it already holds; its other fields are left
     *                   alone. */
    REALISTICSENSORS_API void FillComponentEntry(UThermalWorldSubsystem& TWS,
                                                 const UThermalObjectComponent& Comp,
                                                 FJsonObject& OutEntry);

    /** The level twin: `inputs` / `outputs` / `provenance` for one registry level,
     *  resolved at its own environment probe.
     *
     *  A PINNED or fixed-temperature level is still resolved — AdvanceLevels would
     *  skip it, but "what would this key equilibrate to if released" is precisely
     *  what an inspector is asked for. `outputs.pinned` / `outputs.fixed` say which
     *  branch the advance actually takes.
     *  They describe the dry surface. A level that rain has wetted gets a `wet` object
     *  beside them (RS ADR-0066): its film in mm, the share that is wet and its temperature.
     *  @param TWS       The world's thermal subsystem whose resolvers are read.
     *  @param Key       The level's registry key.
     *  @param Level     The level's stored state (temperature, material, pin).
     *  @param OutEntry  Receives the `inputs`, `outputs` and `provenance` objects,
     *                   replacing any it already holds; its other fields are left
     *                   alone. */
    REALISTICSENSORS_API void FillLevelEntry(const UThermalWorldSubsystem& TWS,
                                             const FThermalLevelKey& Key,
                                             const FThermalLevel& Level,
                                             FJsonObject& OutEntry);
}
