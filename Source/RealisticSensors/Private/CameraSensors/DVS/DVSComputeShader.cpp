#include "CameraSensors/DVS/DVSComputeShader.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "ShaderParameterUtils.h"
#include "GlobalShader.h"
#include "Core/LogCategories.h"

// ============================================================================
// Shader Implementations
// ============================================================================

// Implement the global shaders
// Path: /RealisticSensors/Private/DVSComputeShader.usf (mapped from Shaders/Private/)
IMPLEMENT_GLOBAL_SHADER(FDVSComputeShader, "/RealisticSensors/Private/DVSComputeShader.usf", "MainCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FDVSFirstFrameShader, "/RealisticSensors/Private/DVSComputeShader.usf", "FirstFrameCS", SF_Compute);

// ============================================================================
// FDVSComputeShaderUtils Implementation
// ============================================================================

bool FDVSComputeShaderUtils::IsComputeShaderSupported()
{
    // Check if the current RHI supports compute shaders
    // SM5 is required for compute shaders
    return GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5;
}
