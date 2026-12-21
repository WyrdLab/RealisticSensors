// A thermal sensor that notes the capture state at each of its renders (what a render was sent with), for the
// thermal tests that judge what a capture drew.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/MeshComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "TestRenderNotingThermalSensor.generated.h"

/** What one render of a capture was sent with. */
struct FThermalRenderSeen
{
    ESceneCaptureSource Source = SCS_FinalColorLDR;
    const UTextureRenderTarget2D* Target = nullptr;
    ESceneCapturePrimitiveRenderMode RenderMode = ESceneCapturePrimitiveRenderMode::PRM_LegacySceneCapture;
    TArray<const UPrimitiveComponent*> ShowOnly;
    TArray<const UPrimitiveComponent*> Hidden;
    bool bParticles = true;
    bool bCloud = true;
    bool bDecals = true;
    /** The first material slot of each watched mesh, in WatchedMeshes' order. */
    TArray<const UMaterialInterface*> WatchedMaterials;
    bool bGlobalIllumination = true;
    bool bSkyLighting = true;
    bool bDynamicShadows = true;
    bool bLumenGlobalIllumination = true;
    bool bTranslucency = true;
};

UCLASS()
class UTestRenderNotingThermalSensor : public UThermalSensor
{
    GENERATED_BODY()

public:
    /** Meshes whose first material slot is noted at each render. */
    TArray<TWeakObjectPtr<UMeshComponent>> WatchedMeshes;
    /** One entry per render, in order; the test empties it between captures. */
    TArray<FThermalRenderSeen> Renders;

protected:
    virtual void RenderCapturePass() override
    {
        FThermalRenderSeen& Seen = Renders.AddDefaulted_GetRef();
        Seen.Source = CaptureSource;
        Seen.Target = TextureTarget;
        Seen.RenderMode = PrimitiveRenderMode;
        for (const TWeakObjectPtr<UPrimitiveComponent>& C : ShowOnlyComponents)
        {
            Seen.ShowOnly.Add(C.Get());
        }
        for (const TWeakObjectPtr<UPrimitiveComponent>& C : HiddenComponents)
        {
            Seen.Hidden.Add(C.Get());
        }
        Seen.bParticles = ShowFlags.Particles != 0;
        Seen.bCloud = ShowFlags.Cloud != 0;
        Seen.bDecals = ShowFlags.Decals != 0;
        for (const TWeakObjectPtr<UMeshComponent>& Mesh : WatchedMeshes)
        {
            Seen.WatchedMaterials.Add(Mesh.IsValid() ? Mesh->GetMaterial(0) : nullptr);
        }
        Seen.bGlobalIllumination = ShowFlags.GlobalIllumination != 0;
        Seen.bSkyLighting = ShowFlags.SkyLighting != 0;
        Seen.bDynamicShadows = ShowFlags.DynamicShadows != 0;
        Seen.bLumenGlobalIllumination = ShowFlags.LumenGlobalIllumination != 0;
        Seen.bTranslucency = ShowFlags.Translucency != 0;
        Super::RenderCapturePass();
    }
};
