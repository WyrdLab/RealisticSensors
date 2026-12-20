// ThermalNonSurface.h — what a thermal picture never draws as a surface: an effect, a sprite, the sky, a light-like
// material. Its own look would decode as a temperature (the picture's pixels ARE the numbers), and none of them is a
// surface a thermal camera sees as one: smoke and sparks are drawn by their own colour, a sky dome is where the sky
// model belongs, and a material that adds to or scales what is behind it has no colour of its own to replace.
//
// Both modes keep such a component out of the thermal picture, so what is behind it shows (a surface, or the sky model
// where there is none): material mode hides it for the pass (UThermalSensor::CaptureThermalPass), branch mode leaves
// it off the capture's drawn list and puts it on its hidden list (UThermalSensor::ResolveBranchRows). The thermal pictures' show flags also
// switch particles and clouds off (SetThermalPassShowFlags), so an effect the walk never saw (one attached after it)
// draws nothing either.
//
// A component is not a surface only when EVERY slot is one (sky or light-like): a mesh with one light-like slot among
// surface slots is a surface. Material mode draws such a mesh whole, as it always has; branch mode draws its surface
// slots and lets the light-like slot add nothing (its switch: UThermalSensor::ResolveBranchRows).
#pragma once

#include "CoreMinimal.h"

class UMaterialInterface;
class UPrimitiveComponent;

namespace RS::Thermal
{
    /** The actor or component tag that marks a primitive as not a surface, in both modes ("RS_ThermalNotSurface"). */
    REALISTICSENSORS_API extern const FName NotSurfaceTag;

    /**
     * Whether a material is the sky's: its base material's IsSky, or the engine's stock sky material
     * (M_Sky_Panning_Clouds2, which carries no IsSky), an instance of either included.
     * @param Material  The material.
     * @return True for a sky material.
     */
    REALISTICSENSORS_API bool IsSkyMaterial(const UMaterialInterface& Material);

    /**
     * Whether a material is light-like: an additive, modulated or alpha-holdout blend, its own or an instance's.
     * @param Material  The material.
     * @return True for a light-like material.
     */
    REALISTICSENSORS_API bool IsLightLikeMaterial(const UMaterialInterface& Material);

    /**
     * Why a component is kept out of a thermal picture whatever its material carries, or null when it is not.
     * In order: the tag NotSurfaceTag on the component or its actor; a particle effect (any FX system component:
     * Niagara, Cascade); a material billboard (a sprite); the engine's stock sky sphere (an actor of BP_Sky_Sphere or a
     * blueprint made from it); a component every slot of which is the sky (IsSkyMaterial) or light-like
     * (IsLightLikeMaterial). An empty slot draws the engine's default material, a surface.
     * @param Prim  The component.
     * @return A short reason, for a log line and the left-out list; null for a component drawn as a surface.
     */
    REALISTICSENSORS_API const TCHAR* NonSurfaceReason(const UPrimitiveComponent& Prim);
}
