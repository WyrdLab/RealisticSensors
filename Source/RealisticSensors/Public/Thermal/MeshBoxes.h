// MeshBoxes.h — a mesh as a few boxes, for the surfaces that mirror it (FThermalConfig::bMirrorNeighbours).
//
// A mirror shows a thing by its outline: a car is a body with a cabin on it, a tree a crown on a stem, and one box round either is
// a block that is not there. So a mesh is cut into up to MaxMeshBoxes boxes where that leaves out the most empty room, and each
// box says how much of its outline is solid. Pure code over triangles; the boxes are kept beside the mesh's sun-exposure table
// (Thermal/MeshSunTable.h), so a packaged game, which cannot read triangles, has them too.
#pragma once

#include "CoreMinimal.h"
#include "MeshBoxes.generated.h"

/** One box of a mesh, along the axes of the mesh's own frame. */
USTRUCT()
struct REALISTICSENSORS_API FRsMeshBox
{
    GENERATED_BODY()

    /** Its middle, cm, in the mesh's frame. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Box")
    FVector3f Centre = FVector3f::ZeroVector;

    /** Half its size along each axis, cm. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Box")
    FVector3f Half = FVector3f::ZeroVector;

    /** Seen along each axis, how much of its outline the mesh covers, 0 to 1. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Box")
    FVector3f Solid = FVector3f::OneVector;

    /** The mesh's surface in it, cm2, by material slot; the slots after the last one with any are left out. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Box")
    TArray<float> SlotAreas;
};

namespace RS::Thermal::Mirror
{
    /** The most boxes a mesh is cut into. */
    inline constexpr int32 MaxMeshBoxes = 6;

    struct FMeshTriangle
    {
        FVector3f P[3];
        int32 Slot = 0;
        /** Its material has holes (a masked one: leaves, a grid). Where they are is not known, so half of it counts. */
        bool bHoles = false;
    };

    /**
     * Cut a mesh into boxes.
     * @param Triangles  The mesh, cm.
     * @return The box round all of it first, then the boxes it is cut into: one when nothing is worth a cut. Empty for no triangle.
     */
    REALISTICSENSORS_API TArray<FRsMeshBox> FitBoxes(TConstArrayView<FMeshTriangle> Triangles);

    /** How much of the first of FitBoxes' boxes the others take up, 0 to 1. @param Boxes  What FitBoxes gave. @return The share. */
    REALISTICSENSORS_API float FilledShare(TConstArrayView<FRsMeshBox> Boxes);
}
