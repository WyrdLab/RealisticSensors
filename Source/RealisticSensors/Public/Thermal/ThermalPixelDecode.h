// ThermalPixelDecode.h — the per-pixel material-pass decode rule, as a pure function.
//
// One rule, one place: `UThermalSensor::DecodeMaterialPassPixels` walks the readback
// with it, and the automation tests call the same function on synthetic pixels. If the
// G-buffer layout or the background sentinel changes, it changes HERE.
#pragma once

#include "CoreMinimal.h"
#include <limits>

namespace RS::Thermal
{
    /** One decoded material-pass pixel. */
    struct FDecodedPixel
    {
        float Eps   = 0.0f;   // longwave emissivity, [0,1]
        float T_C   = 0.0f;   // surface temperature, deg C; NaN when there is no surface
        float FSky  = 0.0f;   // per-pixel sky-view factor, [0,1]
        bool  bBackground = false;  // no geometry here — this pixel IS the sky
    };

    /**
     * Decode one RGBA16f material-pass texel.
     *
     * THE LAYOUT, stated here only (the material writes it with Shaders/Private/ThermalPixelEncode.ush):
     *   R = emissivity
     *   G = |T_surface|, deg C
     *   B = per-pixel F_sky where T_surface >= 0; F_sky + 2 where T_surface < 0
     *   A = validity
     * The temperature cannot carry its own sign: the engine cuts a material's emissive colour at 0
     * (MaterialTemplate.ush, GetMaterialEmissive), so a negative G arrived as 0 and every surface below
     * 0 deg C read exactly 0. The material property that lifts the cut (Allow Negative Emissive Color)
     * exists for unlit materials only, and the landscape's is lit. The sign rides in B and not as an
     * offset on T because the target is half float: T + 100 would keep a quarter of the precision of an
     * ordinary temperature. So a surface at 0 deg C or above keeps the bytes it always had, and one below
     * has its F_sky to 1/512.
     * The decode takes the sign at B >= 1.5, the middle of the gap between the two ranges (F_sky is at most
     * 1, F_sky + 2 at least 2), and not at 2.0: a landscape's material blends its own look with the thermal
     * one, and a 2.0 that comes out of a blend or a half float a step low would read as a surface above 0.
     * A material that writes the channels without that encode keeps the engine's cut: its surfaces below
     * 0 deg C read 0.
     * Test: RealisticSensors.Thermal.PixelDecode.BelowZero.
     *
     * BACKGROUND TEST — both halves are load-bearing:
     *   A < 0.5                     : nothing was rendered into this texel at all.
     *   R == G == B == 0 with A >= 0.5: measured on the M1 map (probe session
     *                                 `BgProbe_1788219251`, frame 1): all 72,105 sky
     *                                 pixels arrive VALID and all-zero, so the A test
     *                                 alone never fires there. Decoded as a surface,
     *                                 `Evaluate(T=0, eps=0, F_sky=0)` returns the pure
     *                                 reflected environment = the air temperature, day
     *                                 and night — plausible output standing in for the
     *                                 sky.
     *
     * NOTE: eps == 0 EXACTLY is not a physical surface — the lowest real emissivities
     * (polished metal) are 0.05-0.3, and an authored 0 would still render its own
     * T and F_sky rather than an all-zero texel. That is what makes all-zero safe as
     * a sentinel rather than a collision with real content.
     *
     * A background pixel HAS NO SURFACE, and these are surface fields: eps 0, F_sky 0,
     * and T_C = NaN, the sentinel every downstream consumer already skips (the harness
     * crops reduce with nanmean/nanmin/nanmax, and `mask_zero` drops the eps-0 pixels).
     * What the CAMERA sees at that pixel is a blackbody sky, and that belongs in the
     * apparent-temperature image, not in the surface description — `bBackground` is how
     * `ComputeTemperatureField` knows to put the sky there (contract section 9, "empty pixels
     * encode sky") — since ADR-0031 that is `SkyTemperatureInband_C`, the 8-14 µm sky a camera
     * actually sees, not the broadband `SkyTemperature_C` the energy balance uses.
     *
     * @param Px  One texel of the material-pass readback.
     * @return Background (bBackground true, Eps 0, T_C NaN, FSky 0) when A < 0.5 or R, G
     *         and B are all 0. Otherwise Eps = R; where B >= 1.5, T_C = -G and FSky = B - 2; else
     *         T_C = G and FSky = B. Eps and FSky are clamped to [0, 1] (a NaN channel reads 1: UE's
     *         Clamp returns the maximum for NaN), T_C in °C is not clamped. A NaN A is not < 0.5, so
     *         it decodes as a surface.
     */
    FORCEINLINE FDecodedPixel DecodeMaterialPassPixel(const FLinearColor& Px)
    {
        FDecodedPixel Out;
        const bool bAllZero = (Px.R == 0.0f && Px.G == 0.0f && Px.B == 0.0f);
        if (Px.A < 0.5f || bAllZero)
        {
            Out.bBackground = true;
            Out.Eps  = 0.0f;
            Out.T_C  = std::numeric_limits<float>::quiet_NaN();
            Out.FSky = 0.0f;
            return Out;
        }
        const bool bBelowZero = (Px.B >= 1.5f);
        Out.Eps  = FMath::Clamp(Px.R, 0.0f, 1.0f);
        Out.T_C  = bBelowZero ? -Px.G : Px.G;
        Out.FSky = FMath::Clamp(bBelowZero ? Px.B - 2.0f : Px.B, 0.0f, 1.0f);
        return Out;
    }
}
