#pragma once

#include "CoreMinimal.h"
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"
#include "RenderGraphResources.h"
#include "RenderGraphBuilder.h"

struct FDVSPixelOutput
{
    uint8 EventCount;
    uint8 Polarity;
    uint8 Padding[2];
};
static_assert(sizeof(FDVSPixelOutput) == 4, "FDVSPixelOutput must be 4 bytes for GPU alignment");

BEGIN_SHADER_PARAMETER_STRUCT(FDVSComputeShaderParameters, )
    SHADER_PARAMETER(uint32, ImageWidth)
    SHADER_PARAMETER(uint32, ImageHeight)
    SHADER_PARAMETER(float, PositiveThreshold)
    SHADER_PARAMETER(float, NegativeThreshold)
    SHADER_PARAMETER(float, SigmaPositive)
    SHADER_PARAMETER(float, SigmaNegative)
    SHADER_PARAMETER(float, LogEpsilon)
    SHADER_PARAMETER(uint32, bUseLogIntensity)
    SHADER_PARAMETER(uint32, bIsHDR)
    SHADER_PARAMETER(uint32, Padding0)
    SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D<float4>, InputTexture)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, ReferenceLuminanceBuffer)
    SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, ThresholdMismatchBuffer)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, PixelOutputBuffer)
END_SHADER_PARAMETER_STRUCT()

class FDVSComputeShader : public FGlobalShader
{
public:
    DECLARE_GLOBAL_SHADER(FDVSComputeShader);
    SHADER_USE_PARAMETER_STRUCT(FDVSComputeShader, FGlobalShader);

    using FParameters = FDVSComputeShaderParameters;

    /** The engine's shader-compile hook: whether this shader is compiled for a platform.
     *  @param Parameters  The platform and permutation being compiled.
     *  @return true when the platform supports feature level SM5. */
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
    {
        return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
    }

    /** The engine's shader-compile hook: the global shader's defines, then a 16 x 16 thread group
     *  (THREADGROUP_SIZE_X / _Y).
     *  @param Parameters      The platform and permutation being compiled.
     *  @param OutEnvironment  Receives the defines. */
    static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
    {
        FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
        OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_X"), 16);
        OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_Y"), 16);
    }
};

class FDVSFirstFrameShader : public FGlobalShader
{
public:
    DECLARE_GLOBAL_SHADER(FDVSFirstFrameShader);
    SHADER_USE_PARAMETER_STRUCT(FDVSFirstFrameShader, FGlobalShader);

    using FParameters = FDVSComputeShaderParameters;

    /** The engine's shader-compile hook: whether this shader is compiled for a platform.
     *  @param Parameters  The platform and permutation being compiled.
     *  @return true when the platform supports feature level SM5. */
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
    {
        return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
    }

    /** The engine's shader-compile hook: the global shader's defines, a 16 x 16 thread group
     *  (THREADGROUP_SIZE_X / _Y) and FIRST_FRAME_INIT = 1.
     *  @param Parameters      The platform and permutation being compiled.
     *  @param OutEnvironment  Receives the defines. */
    static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
    {
        FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
        OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_X"), 16);
        OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_Y"), 16);
        OutEnvironment.SetDefine(TEXT("FIRST_FRAME_INIT"), 1);
    }
};

class REALISTICSENSORS_API FDVSComputeShaderUtils
{
public:
    /** Whether this process can run the DVS compute shaders.
     *  @return true when the highest feature level of the running RHI (GMaxRHIFeatureLevel) is
     *          SM5 or above. */
    static bool IsComputeShaderSupported();
};
