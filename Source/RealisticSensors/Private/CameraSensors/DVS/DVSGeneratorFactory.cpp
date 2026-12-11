#include "CameraSensors/DVS/DVSEventGenerator.h"
#include "CameraSensors/DVS/DVSEventGenerator_CPU.h"
#include "CameraSensors/DVS/DVSEventGenerator_GPU.h"
#include "CameraSensors/DVS/DVSComputeShader.h"
#include "Core/LogCategories.h"

// ============================================================================
// FDVSGeneratorFactory
// ============================================================================

TUniquePtr<IDVSEventGenerator> FDVSGeneratorFactory::Create(EDVSProcessingMode Mode)
{
    switch (Mode)
    {
    case EDVSProcessingMode::CPU:
        UE_LOG(LogRealisticSensors, Log, TEXT("DVSGeneratorFactory: Creating CPU generator"));
        return MakeUnique<FDVSEventGenerator_CPU>();

    case EDVSProcessingMode::GPU:
        if (IsGPUAvailable())
        {
            UE_LOG(LogRealisticSensors, Log, TEXT("DVSGeneratorFactory: Creating GPU generator"));
            return MakeUnique<FDVSEventGenerator_GPU>();
        }
        UE_LOG(LogRealisticSensors, Warning, TEXT("DVSGeneratorFactory: GPU not available, falling back to CPU"));
        return MakeUnique<FDVSEventGenerator_CPU>();

    case EDVSProcessingMode::Auto:
    default:
        if (IsGPUAvailable())
        {
            UE_LOG(LogRealisticSensors, Log, TEXT("DVSGeneratorFactory: Auto selected GPU"));
            return MakeUnique<FDVSEventGenerator_GPU>();
        }
        UE_LOG(LogRealisticSensors, Log, TEXT("DVSGeneratorFactory: Auto selected CPU"));
        return MakeUnique<FDVSEventGenerator_CPU>();
    }
}

bool FDVSGeneratorFactory::IsGPUAvailable()
{
    return FDVSComputeShaderUtils::IsComputeShaderSupported();
}
