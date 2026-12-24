// A thermal sensor that notes the capture state at each of its renders (what a render was sent with), for the
// thermal tests that judge what a capture drew.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "TestRenderNotingThermalSensor.generated.h"

/** What one render of a capture was sent with. */
struct FThermalRenderSeen
{
    ESceneCapturePrimitiveRenderMode RenderMode = ESceneCapturePrimitiveRenderMode::PRM_LegacySceneCapture;
    TArray<const UPrimitiveComponent*> ShowOnly;
};

UCLASS()
class UTestRenderNotingThermalSensor : public UThermalSensor
{
    GENERATED_BODY()

public:
    /** One entry per render, in order; the test empties it between captures. */
    TArray<FThermalRenderSeen> Renders;

protected:
    virtual void RenderCapturePass() override
    {
        FThermalRenderSeen& Seen = Renders.AddDefaulted_GetRef();
        Seen.RenderMode = PrimitiveRenderMode;
        for (const TWeakObjectPtr<UPrimitiveComponent>& C : ShowOnlyComponents)
        {
            Seen.ShowOnly.Add(C.Get());
        }
        Super::RenderCapturePass();
    }
};
