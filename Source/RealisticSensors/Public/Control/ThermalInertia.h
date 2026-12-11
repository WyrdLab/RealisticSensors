#pragma once

#include "CoreMinimal.h"
#include "ThermalInertia.generated.h"

/**
 * EThermalInertia (M3.10.6b)
 *
 * Thermal time constant tau for Tier-1 dynamics, as a coarse preset a
 * non-expert can answer ("does this thing change temperature fast or slow?").
 * Mapped to seconds in GetThermalTimeConstant_s(); overridable per object via
 * ThermalTimeConstant_s. (Speedy testing — the thermal clock rate /
 * SolveSteadyState — is independent of these, so the values are physically
 * honest, not small.)
 *
 * NOTE: hoisted into its own header so both
 * `Control/ThermalObjectComponent.h` and `Thermal/MaterialThermal.h` can
 * include it without forming an include cycle — MaterialThermal.h needs this
 * enum, and ThermalObjectComponent.h now needs FMaterialThermal by value
 * (FThermalSlotOverride::InlineThermal). Keep this header dependency-free.
 */
UENUM(BlueprintType)
enum class EThermalInertia : uint8
{
    Fast    UMETA(DisplayName = "Fast (~2 min - thin sheet / fabric / small part)"),
    Medium  UMETA(DisplayName = "Medium (~30 min - wood / wall / typical prop)"),
    Slow    UMETA(DisplayName = "Slow (~4 h - concrete / masonry / thick block)")
};
