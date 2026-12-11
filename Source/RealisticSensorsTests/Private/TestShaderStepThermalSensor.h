// A thermal sensor whose first-frame shader rounds (RS ADR-0053) make fake engine calls, and which notes at each call
// whether its material pass's swap is in place on one mesh: RealisticSensors.Thermal.FirstFrameShaders.*.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/MeshComponent.h"
#include "Materials/MaterialInterface.h"
#include "TestCameraSensor.h"   // RealisticSensorsTests::FFakeShaderEngine
#include "TestShaderStepThermalSensor.generated.h"

UCLASS()
class UTestShaderStepThermalSensor : public UThermalSensor
{
    GENERATED_BODY()

public:
#if WITH_EDITOR
    RealisticSensorsTests::FFakeShaderEngine ShaderEngine;
    /** The mesh whose first material slot tells whether the pass's swap is in place at a call. */
    TWeakObjectPtr<UMeshComponent> WatchedMesh;
    /** One letter per engine call (ask or wait), in order: 'y' when WatchedMesh's first material was one of the
     *  pass material's (the swap in place), 'n' otherwise. */
    FString SwapAtCall;
    /** One digit per engine call (ask or wait), in order: the renders the capture had sent at that call (0 before
     *  any; capped at 9). */
    FString RendersAtCall;
#endif

protected:
#if WITH_EDITOR
    virtual RS::FirstFrameShaders::FEngineCalls GetFirstFrameShaderCalls() const override
    {
        UTestShaderStepThermalSensor* Self = const_cast<UTestShaderStepThermalSensor*>(this);
        RS::FirstFrameShaders::FEngineCalls Calls = Self->ShaderEngine.Make();
        TWeakObjectPtr<UTestShaderStepThermalSensor> Weak(Self);
        auto Note = [Weak]()
        {
            if (UTestShaderStepThermalSensor* S = Weak.Get())
            {
                S->NoteSwap();
            }
        };
        Calls.Ask = [Note, Ask = MoveTemp(Calls.Ask)]() { Note(); return Ask(); };
        Calls.Wait = [Note, Wait = MoveTemp(Calls.Wait)]() { Note(); Wait(); };
        return Calls;
    }

    void NoteSwap()
    {
        const UMeshComponent* Mesh = WatchedMesh.Get();
        const UMaterialInterface* Now = Mesh ? Mesh->GetMaterial(0) : nullptr;
        const UMaterialInterface* Pass = Config.ThermalPassMaterial;
        const bool bSwapped = Now && Pass && Now->GetMaterial() == Pass->GetMaterial();
        SwapAtCall.AppendChar(bSwapped ? TEXT('y') : TEXT('n'));
        RendersAtCall.AppendChar(TCHAR(TEXT('0') + FMath::Clamp(GetRenderCountOfLastCapture(), 0, 9)));
    }
#endif
};
