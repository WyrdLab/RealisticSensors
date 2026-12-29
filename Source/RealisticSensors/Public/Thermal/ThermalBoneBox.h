// ThermalBoneBox.h — how large the part is that a bone of a mesh moves (RS ADR-0062).
//
// A bone is where its part TURNS: a car's hood hangs on a hinge below the windscreen, half a metre from the hood's middle. A
// recipe that lays a warm spot on a part named by a bone needs the part itself: its box.
#pragma once

#include "CoreMinimal.h"

class USkeletalMesh;

namespace RS::Thermal::Use
{
    /** The part a bone moves. */
    struct FBoneBox
    {
        /** In the mesh's own axes in its reference pose, cm; not valid where nothing tells the size. */
        FBox Box = FBox(ForceInit);
        /** By the vertices that follow the bone; else by the bones below it. */
        bool bByVertices = false;
    };

    /**
     * The box of what a bone moves: of the points that follow it or a bone below it with at least half their weight; without
     * such a point, the box the bones below it span.
     * @param Bone     The bone.
     * @param Parents  The parent of each bone, INDEX_NONE for the root; a parent comes before its children.
     * @param Places   Where each bone lies in the reference pose, cm.
     * @param NumPoints  How many points the skin has; 0 when they cannot be read.
     * @param PointAt  Where a point lies in the reference pose, cm.
     * @param ShareOn  The share of a point's weight, 0 to 1, on the bones that are set.
     * @return The box. Not valid when no point follows the bone and the bones below it span no surface (one of them, or a line).
     */
    REALISTICSENSORS_API FBoneBox BoxOfBone(int32 Bone, TConstArrayView<int32> Parents, TConstArrayView<FVector> Places, int32 NumPoints,
                                            TFunctionRef<FVector(int32 Point)> PointAt, TFunctionRef<double(int32 Point, const TBitArray<>& Bones)> ShareOn);

    /**
     * The same for a bone of a mesh, from the finest level of detail whose vertices can be read. A packaged game keeps them unless
     * it frees them (r.FreeSkeletalMeshBuffers 1), and then only where the mesh asks for it; without them it is as if no point
     * followed the bone. Worked out once for a mesh and a bone, and kept.
     * @param Mesh  The mesh.
     * @param Bone  Its bone.
     * @return The box.
     */
    REALISTICSENSORS_API FBoneBox BoxOfBone(const USkeletalMesh& Mesh, FName Bone);
}
