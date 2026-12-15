// ThermalNonSurface.cpp — see Thermal/ThermalNonSurface.h.
#include "Thermal/ThermalNonSurface.h"

#include "Components/MaterialBillboardComponent.h"
#include "Components/MeshComponent.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/Actor.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Particles/ParticleSystemComponent.h"   // UFXSystemComponent

namespace RS::Thermal
{
    const FName NotSurfaceTag(TEXT("RS_ThermalNotSurface"));

    namespace
    {
        // The engine's stock sky sphere and its material. NOTE: the material carries no IsSky flag (it is an unlit
        // opaque material on a large sphere), so neither the flag nor the blend tells it apart: it is known by name.
        const TCHAR* const StockSkySphereClass = TEXT("/Engine/EngineSky/BP_Sky_Sphere.BP_Sky_Sphere_C");
        const TCHAR* const StockSkyMaterial = TEXT("/Engine/EngineSky/M_Sky_Panning_Clouds2.M_Sky_Panning_Clouds2");

        bool IsStockSkySphere(const AActor& Actor)
        {
            for (const UClass* C = Actor.GetClass(); C; C = C->GetSuperClass())
            {
                if (C->GetPathName() == StockSkySphereClass) { return true; }
            }
            return false;
        }
    }

    bool IsSkyMaterial(const UMaterialInterface& Material)
    {
        const UMaterial* const Base = Material.GetMaterial_Concurrent();
        return Base && (Base->bIsSky || Base->GetPathName() == StockSkyMaterial);
    }

    bool IsLightLikeMaterial(const UMaterialInterface& Material)
    {
        const EBlendMode Blend = Material.GetBlendMode();
        return Blend == BLEND_Additive || Blend == BLEND_Modulate || Blend == BLEND_AlphaHoldout;
    }

    const TCHAR* NonSurfaceReason(const UPrimitiveComponent& Prim)
    {
        const AActor* const Owner = Prim.GetOwner();
        if (Prim.ComponentHasTag(NotSurfaceTag) || (Owner && Owner->ActorHasTag(NotSurfaceTag)))
        {
            return TEXT("marked not a surface (the tag RS_ThermalNotSurface)");
        }
        if (Prim.IsA<UFXSystemComponent>()) { return TEXT("an effect (particles)"); }
        if (Prim.IsA<UMaterialBillboardComponent>()) { return TEXT("a sprite (a material billboard)"); }
        if (Owner && IsStockSkySphere(*Owner)) { return TEXT("the sky (the engine's stock sky sphere)"); }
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
        // Not a surface only when every slot is not one: one surface slot makes the component a surface.
        bool bAnySky = false;
        for (const UMaterialInterface* M : Mats)
        {
            if (!M) { return nullptr; }   // an empty slot draws the engine's default material: a surface
            if (IsSkyMaterial(*M)) { bAnySky = true; continue; }
            if (!IsLightLikeMaterial(*M)) { return nullptr; }
        }
        if (Mats.Num() == 0) { return nullptr; }
        return bAnySky ? TEXT("the sky (a sky material)")
                       : TEXT("light-like (an additive, modulated or holdout blend)");
    }
}
