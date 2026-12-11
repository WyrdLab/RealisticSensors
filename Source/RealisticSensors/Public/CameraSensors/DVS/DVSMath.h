#pragma once

#include "CoreMinimal.h"
#include "Engine/TextureRenderTarget2D.h"

/**
 * Shared CPU math for DVS processing. These implementations MUST match
 * the HLSL compute shader (DVSComputeShader.usf). When one changes the other
 * must change with it — otherwise CPU-side diagnostics and the shader see
 * different log-luminance values, which corrupts the DC-shift diagnostic
 * and any CPU-computed uniforms passed back to the shader.
 */
namespace DVSMath
{
    /**
     * RGB to luminance. Mirrors RGBToLuminance() in DVSComputeShader.usf.
     * Rec. 709 for HDR (linear), Rec. 601 for LDR (gamma-encoded).
     * The CPU generator does not call it: its own luminance is always Rec. 709, which agrees
     * because the DVS render target is always RGBA32f (HDR).
     *
     * @param Color   The pixel; only R, G and B are read, not clamped (a NaN propagates).
     * @param bIsHDR  true for a float target (IsHDRFormat): Rec. 709 weights; false: Rec. 601.
     * @return        The weighted sum of R, G and B.
     */
    FORCEINLINE float RGBToLuminance(const FLinearColor& Color, bool bIsHDR)
    {
        if (bIsHDR)
        {
            return Color.R * 0.2126f + Color.G * 0.7152f + Color.B * 0.0722f;
        }
        return Color.R * 0.299f + Color.G * 0.587f + Color.B * 0.114f;
    }

    /**
     * Log-luminance transform. Mirrors ComputeLogLuminance() in DVSComputeShader.usf.
     *
     * @param Color             The pixel (see RGBToLuminance).
     * @param bIsHDR            Which luminance weights (see RGBToLuminance).
     * @param bUseLogIntensity  true: ln(LogEpsilon + luminance); false: the luminance itself.
     * @param LogEpsilon        Added before the log (FDVSConfig::Validate keeps the config's in
     *                          [0.0001, 0.1]); used as given here, so LogEpsilon + luminance <= 0
     *                          gives -inf or NaN.
     * @return                  The log-luminance, or the luminance when not bUseLogIntensity.
     */
    FORCEINLINE float ComputeLogLuminance(const FLinearColor& Color, bool bIsHDR, bool bUseLogIntensity, float LogEpsilon)
    {
        const float Luminance = RGBToLuminance(Color, bIsHDR);
        if (bUseLogIntensity)
        {
            return FMath::Loge(LogEpsilon + Luminance);
        }
        return Luminance;
    }

    /**
     * The event time at the fraction Num/Den of [Start, Start + Span], in INTEGER nanoseconds.
     * Never outside the window (0 <= Num <= Den). The float32 `t * Span` it replaces rounded
     * a span to 16-32 ns steps and put Uniform's last event PAST the window end (ADR-0034).
     *
     * @param Start  The window start, ns.
     * @param Span   The window length, ns.
     * @param Num    The fraction's numerator.
     * @param Den    The fraction's denominator; <= 0 gives Start.
     * @return       Start + (Span * Num) / Den in int64, the division truncated toward zero.
     */
    FORCEINLINE int64 EventTimeAtFraction(int64 Start, int64 Span, int64 Num, int64 Den)
    {
        return Den > 0 ? Start + (Span * Num) / Den : Start;
    }

    /**
     * Is the render target format HDR (float)? Mirrors DVSEventGenerator_GPU::DetectHDRFormat.
     *
     * @param Format  The render target's format.
     * @return        true for RTF_RGBA16f, RTF_RGBA32f, RTF_R16f and RTF_R32f.
     */
    FORCEINLINE bool IsHDRFormat(ETextureRenderTargetFormat Format)
    {
        return Format == ETextureRenderTargetFormat::RTF_RGBA16f
            || Format == ETextureRenderTargetFormat::RTF_RGBA32f
            || Format == ETextureRenderTargetFormat::RTF_R16f
            || Format == ETextureRenderTargetFormat::RTF_R32f;
    }
}
