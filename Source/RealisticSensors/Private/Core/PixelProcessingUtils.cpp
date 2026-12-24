#include "Core/PixelProcessingUtils.h"
#include "Core/PixelParallel.h"   // RS::ForEachPixelParallel
#include "Core/SensorAsyncReadback.h"   // FSensorReadbackFrame
#include "Core/RecycledArrays.h"   // RS::RecycledArrays — the tonemap's output, the auto-exposure's logs (testbed perf 4 step 2)
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "Templates/AlignmentTemplates.h"   // IsAligned

#include <limits>

bool FPixelProcessingUtils::ViewHdr32f(const FSensorReadbackFrame& Frame, TConstArrayView<FLinearColor>& OutPixels)
{
    const int32 NumPixels = Frame.Width * Frame.Height;
    if (Frame.Format != ESensorReadbackFormat::Hdr32f || Frame.Bytes.Num() != NumPixels * static_cast<int32>(sizeof(FLinearColor)))
    {
        OutPixels = TConstArrayView<FLinearColor>();
        return false;
    }
    // NOTE: the cast is sound. The bytes ARE FLinearColor values: RGBA32f staging data is four floats R, G, B, A per
    // pixel, which FSensorAsyncReadback::ConvertToLinear copies into its array as they are (its NOTE: UE 5.8
    // RHISurfaceDataConversion.h, ConvertRawR32G32B32A32DataToFLinearColor). Their alignment for float (4 bytes) is
    // the heap's: Bytes is a TArray<uint8> with the default allocator, whose buffer is the pointer FMemory::Realloc
    // returned (UE 5.8 ContainerAllocationPolicies.h, TSizedHeapAllocator::CallRealloc -> BaseMalloc::Realloc, with
    // alignof(uint8) or DEFAULT_ALIGNMENT), and the engine's alignment rule binds every allocator it can install, on
    // every platform: no block is aligned to less than MIN_ALIGNMENT, 8 bytes, and a block of 16 bytes or more at the
    // default alignment is aligned to 16 (UE 5.8 Core/Public/HAL/MemoryBase.h:21-27). Either covers a float's 4, so no
    // allocator needs naming. The readback's payload is such an array (SensorAsyncReadback.cpp, IssueCopy: taken from
    // RS::RecycledArrays, which makes a new one by SetNumUninitialized and hands a kept one back as it was made; then
    // moved to the frame, never copied). An empty frame has no buffer: a view of 0 pixels.
    checkSlow(NumPixels == 0 || IsAligned(Frame.Bytes.GetData(), alignof(FLinearColor)));
    OutPixels = TConstArrayView<FLinearColor>(reinterpret_cast<const FLinearColor*>(Frame.Bytes.GetData()), NumPixels);
    return true;
}

void FPixelProcessingUtils::ExtractDepthFromAlpha(const TArray<FLinearColor>& HDRPixels, TArray<float>& OutDepth)
{
    // From the recycler of whole-picture arrays (the loop below writes every value).
    RS::RecycledArrays::TakeInto(OutDepth, HDRPixels.Num());
    const FLinearColor* Src = HDRPixels.GetData();
    float* Dst = OutDepth.GetData();
    // SCS_SceneColorSceneDepth stores world-space depth in alpha channel
    // Units: Unreal units (centimeters by default)
    RS::ForEachPixelParallel(HDRPixels.Num(), [Src, Dst](int32 i) { Dst[i] = Src[i].A; });
}

void FPixelProcessingUtils::ExtractRGBFromHDR(TConstArrayView<FLinearColor> HDRPixels, TArray<FColor>& OutRGB, float Exposure)
{
    if (HDRPixels.Num() == 0)
    {
        OutRGB.Empty();
        return;
    }

    // Auto-exposure if Exposure <= 0
    float EffectiveExposure = Exposure;
    if (EffectiveExposure <= 0.0f)
    {
        EffectiveExposure = ComputeAutoExposure(HDRPixels);
    }

    // Every output pixel is a function of its own input pixel and the one exposure: run in fixed chunks, the
    // result is the serial loop's byte for byte (RS::ForEachPixelParallel's NOTE).
    // NOTE (perf fix 2): this tonemap was ~31 ms of a 1024x1024 DVS capture on the game thread, serial (Insights,
    // the issue rig, RS_DVS_SourceRGB self time); Test: RealisticSensors.DVS.SourceRgb.ToneMapMatchesSerialReference.
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Pixel_ToneMapHDR);
    // From the recycler of whole-picture arrays (the loop below writes every pixel): an array the process has touched.
    RS::RecycledArrays::TakeInto(OutRGB, HDRPixels.Num());
    const FLinearColor* Src = HDRPixels.GetData();
    FColor* Dst = OutRGB.GetData();
    RS::ForEachPixelParallel(HDRPixels.Num(), [Src, Dst, EffectiveExposure](int32 i)
    {
        const FLinearColor& LC = Src[i];

        // Step 1: Apply exposure multiplier
        float R = LC.R * EffectiveExposure;
        float G = LC.G * EffectiveExposure;
        float B = LC.B * EffectiveExposure;

        // Step 2: Reinhard tonemapping
        // Maps [0, infinity) -> [0, 1)
        R = R / (1.0f + R);
        G = G / (1.0f + G);
        B = B / (1.0f + B);

        // Step 3: Gamma correction (approximate sRGB)
        R = FMath::Pow(R, 1.0f / 2.2f);
        G = FMath::Pow(G, 1.0f / 2.2f);
        B = FMath::Pow(B, 1.0f / 2.2f);

        // Step 4: Convert to 8-bit
        Dst[i] = FColor(
            static_cast<uint8>(FMath::Clamp(R * 255.0f, 0.0f, 255.0f)),
            static_cast<uint8>(FMath::Clamp(G * 255.0f, 0.0f, 255.0f)),
            static_cast<uint8>(FMath::Clamp(B * 255.0f, 0.0f, 255.0f)),
            255  // Fully opaque
        );
    });
}

float FPixelProcessingUtils::ComputeAutoExposure(TConstArrayView<FLinearColor> HDRPixels)
{
    if (HDRPixels.Num() == 0)
    {
        return 1.0f;
    }

    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Pixel_AutoExposure);
    // Compute average log luminance
    // Luminance formula: 0.2126*R + 0.7152*G + 0.0722*B (Rec. 709)
    constexpr float Epsilon = 0.0001f;  // Avoid log(0)

    // NOTE: the per-pixel log runs in parallel chunks, the SUM serially in index order. A double sum combined per
    // chunk rounds differently from the serial one, and the exposure then moves every pixel of the frame; summed in
    // index order it is the serial loop's, bit for bit, at any worker count (the log is the costly part). A pixel at
    // or below the floor is marked NaN: a kept log is never NaN (Luminance > Epsilon > 0, so logf is finite or +Inf).
    // Test: RealisticSensors.DVS.SourceRgb.ToneMapMatchesSerialReference.
    // A whole-picture temporary, from the recycler of whole-picture arrays and given back after the sum: the loop
    // writes every element (a NaN mark or a log) before the sum reads one.
    TArray<float> LogLuminance = RS::RecycledArrays::Take<float>(HDRPixels.Num());
    const FLinearColor* Src = HDRPixels.GetData();
    float* Logs = LogLuminance.GetData();
    RS::ForEachPixelParallel(HDRPixels.Num(), [Src, Logs](int32 i)
    {
        const FLinearColor& LC = Src[i];
        const float Luminance = 0.2126f * LC.R + 0.7152f * LC.G + 0.0722f * LC.B;
        Logs[i] = Luminance > Epsilon ? FMath::Loge(Luminance) : std::numeric_limits<float>::quiet_NaN();
    });

    double SumLogLuminance = 0.0;
    int32 ValidPixels = 0;
    for (const float L : LogLuminance)
    {
        if (!FMath::IsNaN(L))
        {
            SumLogLuminance += L;
            ValidPixels++;
        }
    }
    RS::RecycledArrays::Give(MoveTemp(LogLuminance));

    if (ValidPixels == 0)
    {
        return 1.0f;
    }

    // Average log luminance -> geometric mean luminance
    float AvgLogLuminance = static_cast<float>(SumLogLuminance / ValidPixels);
    float GeometricMeanLuminance = FMath::Exp(AvgLogLuminance);

    // Target mid-gray after Reinhard tonemapping
    // We want: (L * Exposure) / (1 + L * Exposure) ≈ 0.18 (mid-gray)
    // Solving: Exposure ≈ 0.18 / (L * (1 - 0.18)) ≈ 0.22 / L
    constexpr float TargetMidGray = 0.18f;
    float Exposure = TargetMidGray / (GeometricMeanLuminance * (1.0f - TargetMidGray));

    // Clamp to reasonable range
    return FMath::Clamp(Exposure, 0.001f, 100.0f);
}

void FPixelProcessingUtils::ColorizeDepth(
    const TArray<float>& DepthValues,
    TArray<FColor>& OutPixels,
    float MinDepth,
    float MaxDepth,
    FColor NearColor,
    FColor FarColor)
{
    OutPixels.SetNumUninitialized(DepthValues.Num());

    // Ensure valid range to avoid division by zero
    float Range = FMath::Max(MaxDepth - MinDepth, 0.001f);

    for (int32 i = 0; i < DepthValues.Num(); i++)
    {
        float Depth = DepthValues[i];

        // Normalize to [0, 1] range
        float T = FMath::Clamp((Depth - MinDepth) / Range, 0.0f, 1.0f);

        // Linear interpolation between near and far colors
        OutPixels[i] = FColor(
            static_cast<uint8>(FMath::Lerp(static_cast<float>(NearColor.R), static_cast<float>(FarColor.R), T)),
            static_cast<uint8>(FMath::Lerp(static_cast<float>(NearColor.G), static_cast<float>(FarColor.G), T)),
            static_cast<uint8>(FMath::Lerp(static_cast<float>(NearColor.B), static_cast<float>(FarColor.B), T)),
            255  // Fully opaque
        );
    }
}
