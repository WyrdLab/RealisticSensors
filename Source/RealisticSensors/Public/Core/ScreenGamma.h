#pragma once

namespace RS
{
    /** The TargetGamma of a render target that holds a picture to look at: the engine's display gamma 2.2, which its
     *  tonemapper writes as the sRGB curve. NOTE: such a target must be LINEAR by format (bForceLinearGamma true, or
     *  InitAutoFormat with RTF_RGBA8). On an sRGB texture (RTF_RGBA8_SRGB, or bForceLinearGamma false) the hardware
     *  encodes again and the picture comes out washed out (RS ADR-0056).
     *  Ref: UTextureRenderTarget2D::GetDisplayGamma and IsSRGB, Engine/Private/TextureRenderTarget2D.cpp (UE 5.8).
     *  Test: RealisticSensors.ColourEncoding.KnownGreysReadAsSrgb, .OneEncodingPerTarget. */
    inline constexpr float ScreenGamma = 2.2f;
}
