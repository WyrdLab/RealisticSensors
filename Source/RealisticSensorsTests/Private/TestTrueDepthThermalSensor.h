// A thermal sensor that notes the capture state at each of its renders, and reaches the true-depth check's pieces
// (RS ADR-0055) for RealisticSensors.Thermal.TrueDepth.* and RealisticSensors.CameraSensor.FirstRenderCut.*.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/MeshComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Control/ThermalWorldSubsystem.h"
#include "TestTrueDepthThermalSensor.generated.h"

/** What one render of a capture was sent with. */
struct FTrueDepthRenderSeen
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
    /** MPC_ThermalScene's TrueDepth_Params.x (the check's switch) as the render was sent; -1 when unreadable. */
    float TrueDepthSwitch = -1.0f;
    /** MPC_ThermalScene's TrueDepth_Params in full as the render was sent; all -1 when unreadable. */
    FLinearColor TrueDepthParams = FLinearColor(-1.0f, -1.0f, -1.0f, -1.0f);
};

UCLASS()
class UTestTrueDepthThermalSensor : public UThermalSensor
{
    GENERATED_BODY()

public:
    /** Meshes whose first material slot is noted at each render. */
    TArray<TWeakObjectPtr<UMeshComponent>> WatchedMeshes;
    /** One entry per render, in order; the test empties it between captures. */
    TArray<FTrueDepthRenderSeen> Renders;
    /** The check's switch (TrueDepth_Params.x) at each sun shadow map render, in order; -1 when unreadable. */
    TArray<float> SunShadowSwitch;

    /** MPC_ThermalScene's TrueDepth_Params in this sensor's world now; all -1 when it cannot be read. */
    FLinearColor ReadTrueDepthParams() const
    {
        UWorld* World = GetWorld();
        const UMaterialParameterCollectionInstance* MPCI =
            (World && Config.ThermalSceneMPC) ? World->GetParameterCollectionInstance(Config.ThermalSceneMPC) : nullptr;
        FLinearColor V;
        return (MPCI && MPCI->GetVectorParameterValue(FName(TEXT("TrueDepth_Params")), V)) ? V
            : FLinearColor(-1.0f, -1.0f, -1.0f, -1.0f);
    }

    /** MPC_ThermalScene's TrueDepth_Params.x in this sensor's world now; -1 when it cannot be read. */
    float ReadTrueDepthSwitch() const { return ReadTrueDepthParams().R; }

    UTextureRenderTarget2D* GetTrueDepthRT() const { return TrueDepthRT; }
    UMaterialInstanceDynamic* GetAmbientMID() const { return AmbientFallbackMID; }
    UMaterialInstanceDynamic* FindTwin(UMaterialInstanceDynamic* Checked) const
    {
        const TObjectPtr<UMaterialInstanceDynamic>* Found = UncheckedTwins.Find(Checked);
        return Found ? Found->Get() : nullptr;
    }
    int32 NumTwins() const { return UncheckedTwins.Num(); }
    UMaterialInstanceDynamic* MakeTwin(UMaterialInstanceDynamic* Checked) { return UncheckedTwinOf(Checked); }
    UMaterialInstanceDynamic* FindDepthShiftTwin(UMaterialInstanceDynamic* Checked) const
    {
        const TObjectPtr<UMaterialInstanceDynamic>* Found = DepthShiftTwins.Find(Checked);
        return Found ? Found->Get() : nullptr;
    }
    int32 NumDepthShiftTwins() const { return DepthShiftTwins.Num(); }
    UMaterialInstanceDynamic* MakeDepthShiftTwin(UMaterialInstanceDynamic* Checked) { return DepthShiftTwinOf(Checked); }
    void WriteScalar(UMaterialInstanceDynamic* MID, FName Name, float Value) const { SetPassScalar(MID, Name, Value); }

protected:
    virtual void RenderCapturePass() override
    {
        FTrueDepthRenderSeen& Seen = Renders.AddDefaulted_GetRef();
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
        Seen.TrueDepthParams = ReadTrueDepthParams();
        Seen.TrueDepthSwitch = Seen.TrueDepthParams.R;
        Super::RenderCapturePass();
    }

    virtual void RenderSunShadowDepthMap(UThermalWorldSubsystem& ThermalSubsys, const bool bDepthOnlyShowFlags) override
    {
        SunShadowSwitch.Add(ReadTrueDepthSwitch());
        Super::RenderSunShadowDepthMap(ThermalSubsys, bDepthOnlyShowFlags);
    }
};
