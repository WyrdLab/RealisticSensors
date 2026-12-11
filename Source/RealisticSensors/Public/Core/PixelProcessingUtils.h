// ==========================================================================
// RealisticSensors Plugin - Pixel Processing Utilities
// ==========================================================================
//
// PURPOSE:
//   Static utility functions for processing pixel data from sensor captures.
//   These utilities are camera-agnostic and can be used by any code that
//   works with pixel arrays.
//
// CONTENTS:
//   - FPixelProcessingUtils: Static utility class
//
// USAGE:
//   // Extract depth from HDR pixels (SCS_SceneColorSceneDepth):
//   TArray<float> DepthValues;
//   FPixelProcessingUtils::ExtractDepthFromAlpha(HDRPixels, DepthValues);
//
//   // Convert HDR to LDR with tonemapping:
//   TArray<FColor> RGBPixels;
//   FPixelProcessingUtils::ExtractRGBFromHDR(HDRPixels, RGBPixels, 1.0f);
//
//   // Create colorized depth visualization:
//   TArray<FColor> VisualizationPixels;
//   FPixelProcessingUtils::ColorizeDepth(DepthValues, VisualizationPixels, 0.f, 10000.f);
//
// THREAD SAFETY:
//   All methods are thread-safe (pure functions operating on passed data).
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"

struct FSensorReadbackFrame;

/**
 * FPixelProcessingUtils
 *
 * Static utility functions for pixel data processing.
 * Extracted from UCameraSensorBase to enable reuse across sensor types.
 */
class REALISTICSENSORS_API FPixelProcessingUtils
{
public:
    /**
     * Extract depth values from alpha channel of HDR pixels.
     *
     * For use with SCS_SceneColorSceneDepth capture source, which stores
     * world-space depth in the alpha channel.
     *
     * @param HDRPixels  Input HDR pixels with depth in alpha
     * @param OutDepth   Output depth values in Unreal units (cm)
     */
    static void ExtractDepthFromAlpha(const TArray<FLinearColor>& HDRPixels, TArray<float>& OutDepth);

    /**
     * An Hdr32f readback frame's pixels where they landed: a view over its bytes, no copy. Its pixels are the
     * FLinearColor values FSensorAsyncReadback::ConvertToLinear copies out of the same bytes (RGBA32f staging data IS
     * FLinearColor), so a reader of the view reads the floats a reader of that copy reads.
     *
     * @param Frame      The frame (FSensorAsyncReadback::PollRawForFrame's); it must outlive the view.
     * @param OutPixels  Set to the frame's Width * Height pixels; emptied when the frame is not such a frame.
     * @return false when Frame is not an Hdr32f frame of Width * Height pixels (ConvertToLinear's checks for that
     *         format; an Hdr16f frame is refused too: it has to be widened).
     */
    static bool ViewHdr32f(const FSensorReadbackFrame& Frame, TConstArrayView<FLinearColor>& OutPixels);

    /**
     * Extract RGB from HDR pixels with tonemapping.
     *
     * Applies:
     * 1. Exposure adjustment (auto-calculated if Exposure <= 0)
     * 2. Reinhard tonemapping: x / (1 + x)
     * 3. Gamma correction (sRGB ~2.2)
     * 4. 8-bit quantization
     *
     * @param HDRPixels  Input HDR linear color pixels (an array, or a view of a landed frame: ViewHdr32f)
     * @param OutRGB     Output LDR pixels
     * @param Exposure   Exposure multiplier. Use <= 0 for auto-exposure (recommended for unknown scenes)
     */
    static void ExtractRGBFromHDR(TConstArrayView<FLinearColor> HDRPixels, TArray<FColor>& OutRGB, float Exposure = 0.0f);

    /**
     * Compute auto-exposure from HDR pixels.
     *
     * Uses average log luminance to derive an exposure value that maps
     * the scene's average brightness to mid-gray (~0.18).
     *
     * @param HDRPixels  Input HDR linear color pixels (an array, or a view of a landed frame: ViewHdr32f)
     * @return           Computed exposure multiplier
     */
    static float ComputeAutoExposure(TConstArrayView<FLinearColor> HDRPixels);

    /**
     * Colorize depth values for visualization.
     *
     * Maps depth range to color gradient for human-readable display.
     * Values outside [MinDepth, MaxDepth] are clamped.
     *
     * @param DepthValues  Input depth values in Unreal units (cm)
     * @param OutPixels    Output colorized pixels
     * @param MinDepth     Minimum depth (maps to NearColor)
     * @param MaxDepth     Maximum depth (maps to FarColor)
     * @param NearColor    Color for near depths (default: orange)
     * @param FarColor     Color for far depths (default: blue)
     */
    static void ColorizeDepth(
        const TArray<float>& DepthValues,
        TArray<FColor>& OutPixels,
        float MinDepth,
        float MaxDepth,
        FColor NearColor = FColor(255, 64, 0),
        FColor FarColor = FColor(0, 64, 255));
};
