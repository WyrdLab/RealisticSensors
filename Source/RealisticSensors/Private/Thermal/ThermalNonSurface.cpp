// ThermalNonSurface.cpp — see Thermal/ThermalNonSurface.h.
#include "Thermal/ThermalNonSurface.h"

#include "Components/MaterialBillboardComponent.h"
#include "Components/MeshComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Particles/ParticleSystemComponent.h"   // UFXSystemComponent

namespace RS::Thermal
{
    const TCHAR* NonSurfaceReason(const UPrimitiveComponent& Prim)
    {
        if (Prim.IsA<UFXSystemComponent>()) { return TEXT("an effect (particles)"); }
        if (Prim.IsA<UMaterialBillboardComponent>()) { return TEXT("a sprite (a material billboard)"); }
        // A mesh's materials are its slots' (GetUsedMaterials reads a static mesh's render data, which a mesh not built
        // for rendering yet has not got); any other component's, all it uses.
        TArray<UMaterialInterface*> Mats;
        if (const UMeshComponent* Mesh = Cast<UMeshComponent>(&Prim))
        {
            for (int32 i = 0; i < Mesh->GetNumMaterials(); ++i) { Mats.Add(Mesh->GetMaterial(i)); }
        }
        else
        {
            Prim.GetUsedMaterials(Mats);
        }
        for (const UMaterialInterface* M : Mats)
        {
            if (!M) { continue; }
            const UMaterial* const Base = M->GetMaterial_Concurrent();
            if (Base && Base->bIsSky) { return TEXT("the sky (a sky material)"); }
            const EBlendMode Blend = M->GetBlendMode();
            if (Blend == BLEND_Additive || Blend == BLEND_Modulate || Blend == BLEND_AlphaHoldout)
            {
                return TEXT("light-like (an additive, modulated or holdout blend)");
            }
        }
        return nullptr;
    }
}
