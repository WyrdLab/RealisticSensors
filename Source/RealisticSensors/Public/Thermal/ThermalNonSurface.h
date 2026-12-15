// ThermalNonSurface.h — what a thermal picture never draws as a surface: an effect, a sprite, the sky, a light-like
// material. Its own look would decode as a temperature (the picture's pixels ARE the numbers), and none of them is a
// surface a thermal camera sees as one: smoke and sparks are drawn by their own colour, a sky dome is where the sky
// model belongs, and a material that adds to or scales what is behind it has no colour of its own to replace.
//
// Both modes keep such a component out of the thermal picture, so what is behind it shows (a surface, or the sky model
// where there is none): material mode hides it for the pass (UThermalSensor::CaptureThermalPass), branch mode leaves
// it off the capture's show-only list (UThermalSensor::ResolveBranchRows). The thermal pictures' show flags also
// switch particles and clouds off (SetThermalPassShowFlags), so an effect the walk never saw (one attached after it)
// draws nothing either.
#pragma once

#include "CoreMinimal.h"

class UPrimitiveComponent;

namespace RS::Thermal
{
    /**
     * Why a component is kept out of a thermal picture whatever its material carries, or null when it is not.
     * In order: a particle effect (any FX system component: Niagara, Cascade); a material billboard (a sprite);
     * a material of the sky (its base material's IsSky); a light-like material (an additive, modulated or alpha-holdout
     * blend, its own or an instance's).
     * @param Prim  The component.
     * @return A short reason, for a log line and the left-out list; null for a component drawn as a surface.
     */
    REALISTICSENSORS_API const TCHAR* NonSurfaceReason(const UPrimitiveComponent& Prim);
}
