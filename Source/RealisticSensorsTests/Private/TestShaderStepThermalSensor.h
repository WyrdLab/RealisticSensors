// A thermal sensor whose first-frame shader rounds (RS ADR-0053) make fake engine calls:
// RealisticSensors.Thermal.FirstFrameShaders.*.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "TestCameraSensor.h"   // RealisticSensorsTests::FFakeShaderEngine
#include "TestShaderStepThermalSensor.generated.h"

UCLASS()
class UTestShaderStepThermalSensor : public UThermalSensor
{
    GENERATED_BODY()

public:
#if WITH_EDITOR
    RealisticSensorsTests::FFakeShaderEngine ShaderEngine;
#endif

protected:
#if WITH_EDITOR
    virtual RS::FirstFrameShaders::FEngineCalls GetFirstFrameShaderCalls() const override
    {
        return const_cast<UTestShaderStepThermalSensor*>(this)->ShaderEngine.Make();
    }
#endif
};
