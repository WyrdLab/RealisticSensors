# 0056 — Colour pictures are screen-encoded, exactly once

> **Status: Accepted 2026-12-12 — the owner's choice ("Okay let's go ahead and do it. And if at some point we notice
> issues or something funky we can revisit").** It changes every 8-bit picture of the colour camera and of the cube
> camera, and the reference files that hold them.

## In plain terms

An ordinary picture file does not hold amounts of light. It holds light passed once through a standard curve (sRGB)
that lifts the dark and middle tones, and every viewer expects that. The colour camera's pictures came out without
it, so they were too dark. The cube camera applied it twice, so its pictures looked washed out. Now both apply it once,
and a picture looks like the same view on the screen.

## Context

- The engine can encode in two places: the tonemapper, by the target's display gamma
  (`UTextureRenderTarget2D::GetDisplayGamma`), and the hardware, when the texture is an sRGB one (`IsSRGB`).
- The colour camera's target (`InitAutoFormat`, `RTF_RGBA8`) has display gamma 1 and is not sRGB. At display gamma 1
  the tonemapper writes sRGB(x^2.2) (`PostProcessTonemap.cpp`, `InverseGamma.y`; `PostProcessCombineLUTs.usf`): close to
  x where it is bright, and well below x in the dark. The cube's target (`InitCustomFormat(..., bInForceLinearGamma =
  false)`) had display gamma 2.2 AND an sRGB texture: two encodings.
- No record gives a reason for either. Both were so from the first version in the archived history (the colour camera
  2026-01-15, the cube 2026-02-16), without a word in a commit or a note. The code around them points the other way:
  `SceneCaptureSensor.cpp` says "what you see is what you get", its HDR route encodes what it saves
  (`FPixelProcessingUtils::ExtractRGBFromHDR`), and rsforge's input contract calls the picture sRGB.
- **Measured** on an outdoor stage, sensor and screen at one pose and one exposure, Lumen off in the sensor. Before:
  the colour camera differed from the screen by a median of 40 of 255, the cube by 27. After: the colour camera by a
  median of 0, 95 % of samples within 2; with the tone curve off everywhere, the cube too.

## Decision

1. An 8-bit picture meant to be looked at is encoded by the tonemapper: a target that is linear by format, with
   `TargetGamma = RS::ScreenGamma` (`Core/ScreenGamma.h`). Never `RTF_RGBA8_SRGB`: the hardware would encode again.
2. Only the colour camera at `SCS_FinalColorLDR` (its default) and the cube do this. `UCameraSensorBase::
   GetRenderTargetGamma` gives 0 to every other sensor, whose pixels are data, and to the colour camera's other
   capture sources, which the engine never encodes.
3. `ASensorDisplay` draws a picture as light, so it decodes a source whose display gamma is above 1
   (`IsEncodedSource` on `M_SensorDisplay`); a snapshot keeps whether the picture it copied was encoded.

## Consequences

- **Old colour pictures can be repaired, except their darkest pixels.** With v an old value over 255, the new one is
  sRGB(decode(v)^(1/2.2)), decode being the inverse sRGB curve. Checked on the recordings above: 95 % of samples within
  4 of 255 of the screen where v was 13 or more; below that 8 bits kept too little. Old cube faces: decode once.
- An EXR written from an 8-bit capture holds the sRGB codes over 255, not light. For light, capture an HDR source.
- The cube still switches off the tone curve and eye adaptation, so with default settings it differs in look from the
  colour camera. That is a separate choice, not made here.
- A material of a consumer's own that samples `GetRenderTarget()` of a colour camera must decode it.
- The event camera's source RGB and the depth camera's RGB encode themselves and do not change.

**Tests:** `RealisticSensors.ColourEncoding.OneEncodingPerTarget` (any RHI),
`RealisticSensors.ColourEncoding.KnownGreysReadAsSrgb` (a real RHI: known greys against IEC 61966-2-1).
