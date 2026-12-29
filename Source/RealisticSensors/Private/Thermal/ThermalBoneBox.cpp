// ThermalBoneBox.cpp — see Thermal/ThermalBoneBox.h.
#include "Thermal/ThermalBoneBox.h"

#include "Engine/SkeletalMesh.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "UObject/ObjectKey.h"

namespace RS::Thermal::Use
{
    FBoneBox BoxOfBone(const int32 Bone, TConstArrayView<int32> Parents, TConstArrayView<FVector> Places, const int32 NumPoints,
                       TFunctionRef<FVector(int32)> PointAt, TFunctionRef<double(int32, const TBitArray<>&)> ShareOn)
    {
        FBoneBox Out;
        if (!Parents.IsValidIndex(Bone)) { return Out; }
        TBitArray<> Under(false, Parents.Num());   // the bone and all below it
        Under[Bone] = true;
        FBox Bones(ForceInit);
        for (int32 i = Bone + 1; i < Parents.Num(); ++i)
        {
            if (Parents[i] == INDEX_NONE || !Under[Parents[i]]) { continue; }
            Under[i] = true;
            Bones += Places[i];   // NOTE: not the bone itself: a hinge lies beside its part, not in it
        }
        for (int32 Point = 0; Point < NumPoints; ++Point) { if (ShareOn(Point, Under) >= 0.5) { Out.Box += PointAt(Point); } }
        Out.bByVertices = Out.Box.IsValid != 0;
        // Two of its sides at least: one bone below it is a place, and a row of them does not say how wide the part is.
        constexpr double LeastSide_cm = 5.0;
        const FVector Size = Bones.IsValid ? Bones.GetSize() : FVector::ZeroVector;
        if (!Out.bByVertices && Size.X + Size.Y + Size.Z - Size.GetMax() - Size.GetMin() >= LeastSide_cm) { Out.Box = Bones; }
        return Out;
    }

    FBoneBox BoxOfBone(const USkeletalMesh& Mesh, const FName Bone)
    {
        check(IsInGameThread());
        static TMap<TPair<FObjectKey, FName>, FBoneBox> Known;   // of the mesh as it was made: a new pose changes nothing in it
        const TPair<FObjectKey, FName> Key(&Mesh, Bone);
        if (const FBoneBox* const Kept = Known.Find(Key)) { return *Kept; }

        const FReferenceSkeleton& Skeleton = Mesh.GetRefSkeleton();
        const TArray<FTransform>& Pose = Skeleton.GetRefBonePose();
        TArray<int32> Parents;
        TArray<FTransform> InMesh;
        TArray<FVector> Places;
        for (int32 i = 0; i < Skeleton.GetNum(); ++i)
        {
            const int32 Parent = Parents.Add_GetRef(Skeleton.GetParentIndex(i));
            Places.Add(InMesh.Add_GetRef(Parent == INDEX_NONE ? Pose[i] : Pose[i] * InMesh[Parent]).GetLocation());
        }

        // Read where they stand: a copy of a car's vertices is megabytes, and one pass is all that is needed. NOTE: the buffers' own
        // flag says whether they still stand there. A packaged game that frees them (r.FreeSkeletalMeshBuffers 1) leaves the
        // pointers as they were.
        const FSkeletalMeshLODRenderData* Lod = nullptr;
        if (const FSkeletalMeshRenderData* const Data = Mesh.GetResourceForRendering())
        {
            for (const FSkeletalMeshLODRenderData& One : Data->LODRenderData)
            {
                const FPositionVertexBuffer& At = One.StaticVertexBuffers.PositionVertexBuffer;
                const FSkinWeightVertexBuffer& Skin = One.SkinWeightVertexBuffer;
                if (At.GetNumVertices() > 0 && At.GetAllowCPUAccess() && Skin.GetNumVertices() == At.GetNumVertices() && Skin.GetNeedsCPUAccess())
                {
                    Lod = &One;
                    break;
                }
            }
        }
        const FSkelMeshRenderSection* Section = nullptr;   // the one the last point was in: they come in order
        const int32 Bones = Lod ? static_cast<int32>(Lod->SkinWeightVertexBuffer.GetMaxBoneInfluences()) : 0;
        const FBoneBox Box = BoxOfBone(Skeleton.FindBoneIndex(Bone), Parents, Places,
            Lod ? static_cast<int32>(Lod->StaticVertexBuffers.PositionVertexBuffer.GetNumVertices()) : 0,
            [Lod](const int32 Point) { return FVector(Lod->StaticVertexBuffers.PositionVertexBuffer.VertexPosition(Point)); },
            [&](const int32 Point, const TBitArray<>& Under)
            {
                auto Holds = [Point](const FSkelMeshRenderSection& S) { return static_cast<uint32>(Point) - S.BaseVertexIndex < S.NumVertices; };
                if (!Section || !Holds(*Section)) { Section = Lod->RenderSections.FindByPredicate(Holds); }
                if (!Section) { return 0.0; }
                const FSkinWeightInfo Weights = Lod->SkinWeightVertexBuffer.GetVertexSkinWeights(Point);
                double All = 0.0, On = 0.0;
                for (int32 i = 0; i < Bones; ++i)
                {
                    if (Weights.InfluenceWeights[i] == 0 || !Section->BoneMap.IsValidIndex(Weights.InfluenceBones[i])) { continue; }
                    All += Weights.InfluenceWeights[i];
                    if (Under[Section->BoneMap[Weights.InfluenceBones[i]]]) { On += Weights.InfluenceWeights[i]; }
                }
                return All > 0.0 ? On / All : 0.0;
            });
        return Known.Add(Key, Box);
    }
}
