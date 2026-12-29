// ThermalTerrain.h — the landscapes of a world, as what lies under a road or a canopy a smooth surface could mirror
// (ThermalNeighbourList.h). Game thread only.
#pragma once

#include "CoreMinimal.h"

class ALandscapeProxy;
class UWorld;

namespace RS::Thermal::Mirror
{
    class REALISTICSENSORS_API FTerrain
    {
    public:
        /** The landscapes that are there now: made anew at every capture. */
        explicit FTerrain(const UWorld& World);

        /** Another number once a landscape came, went, moved or got other collision heights. A brush stroke in the editor is seen when the
         *  engine makes the heights anew or the stroke changes how high or low a component reaches. */
        uint64 GetState() const { return State; }

        /** A landscape under a point. @param OutTop  Its height there, cm. @return False where there is none. */
        bool HeightUnder(const FVector& From, double& OutTop) const;

    private:
        void Add(const ALandscapeProxy& Landscape);

        TArray<const ALandscapeProxy*, TInlineAllocator<8>> Landscapes;
        uint64 State = 0;
    };
}
