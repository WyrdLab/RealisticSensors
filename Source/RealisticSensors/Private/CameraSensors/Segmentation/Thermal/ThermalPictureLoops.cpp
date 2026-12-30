#include "CameraSensors/Segmentation/Thermal/ThermalPictureLoops.h"
#include "Core/PixelParallel.h"      // RS::ForEachPixelParallel
#include "Thermal/MaterialTypeId.h"     // RS::MaterialTypeId::DecodeIdSample
#include "Thermal/ThermalPixelDecode.h" // RS::Thermal::DecodeMaterialPassPixel, ReflectedPlace
#include <limits>

namespace
{
    // Interpolate the endpoint table at a tilt given by its cosine — the same indexing
    // `FSkyTiltTable::EvaluateAtCosTilt` uses, on the endpoint array instead of the eps_w one.
    float SkyEndpointAtCosTilt(const float (&SkyEndpointByTilt)[RS::Thermal::TiltTableEntries], float CosBeta)
    {
        const float Ct  = FMath::Clamp(CosBeta, -1.0f, 1.0f);
        const float Pos = FMath::Clamp(FMath::RadiansToDegrees(FMath::Acos(Ct))
                                           / RS::Thermal::TiltTableStepDeg,
                                       0.0f, float(RS::Thermal::TiltTableEntries - 1));
        const int32 Lo   = FMath::Clamp(FMath::FloorToInt(Pos), 0,
                                        RS::Thermal::TiltTableEntries - 2);
        return FMath::Lerp(SkyEndpointByTilt[Lo], SkyEndpointByTilt[Lo + 1], Pos - float(Lo));
    }
}

// THREE-WAY SPLIT on what this pixel is:
//   1. BACKGROUND (material mode only) — no surface, but the camera still sees
//      something: a blackbody sky. Apparent T = T_sky, VALID (the detector stack
//      applies to sky pixels too — a real bolometer's noise does not stop at the
//      horizon), and apparent-minus-surface is NaN because there is no surface to
//      difference against. Contract section 9.
//   2. NaN surface that is NOT background — stencil mode's unlabeled pixel, or a
//      mesh the material pass could not resolve. No data at all: NaN out, INVALID.
//   3. A real surface — the radiance balance below.
void RS::Thermal::TemperatureFieldPixel(int32 Index, const FTemperatureFieldSetup& Setup,
                                        const FTemperatureFieldArrays& Arrays)
{
    const int32 i = Index;
    const float T_surface = Arrays.T_surface[i];
    if (Arrays.ReflectedTemperature) { (*Arrays.ReflectedTemperature)[i] = std::numeric_limits<float>::quiet_NaN(); }

    if (Arrays.Background.Num() == Arrays.T_surface.Num() && Arrays.Background[i])
    {
        // ADR-0031: the background pixel IS the sky as the camera sees it — the same
        // in-band number the reflected term uses, not the balance's broadband one.
        // It is the one place the two skies are directly comparable in the product, so a
        // reader who doubts the reflected term can read the background instead.
        Arrays.Temperature[i] = Setup.BackgroundTemperatureC;
        Arrays.ApparentMinusSurface[i] = std::numeric_limits<float>::quiet_NaN();
        Arrays.Valid[i] = true;
        return;
    }

    // NaN sentinel → unlabeled / no thermal data
    if (FMath::IsNaN(T_surface))
    {
        Arrays.Temperature[i] = std::numeric_limits<float>::quiet_NaN();
        Arrays.ApparentMinusSurface[i] = std::numeric_limits<float>::quiet_NaN();
        Arrays.Valid[i] = false;
        return;
    }
    Arrays.Valid[i] = true;

    const float Eps = Arrays.Eps[i];
    const float Fsv = Arrays.SkyView.IsValidIndex(i) ? Arrays.SkyView[i] : Setup.FallbackSkyView;

    // RadianceModel: (T_surf, ε, F_sky, env) → radiance L → apparent T (the radiance balance).
    // This is the CLEAN apparent-T — NO detector effects (those go to the measured channel, after this loop).
    //
    // ADR-0032 decision 1 — THE TILT RECOVERY, and it runs on EVERY pixel with an F_sky,
    // deliberately without a landscape or a stencil special case:
    //
    //   * MESH pixels (material mode) carry `sat((1 + N·up)/2)` and invert exactly to their
    //     own tilt — that is the whole ADR.
    //   * LANDSCAPE pixels carry a UNIFORM authored `Land_SkyView`, which IS the profile's
    //     `SkyOpenness`. Every outdoor climate preset authors that at 1.0, so terrain lands on
    //     `cos β = 1`, beta = 0, the hemispherical row — unchanged, for free, with no gate to
    //     get wrong. Terrain is face-up to first order, so that is also the right answer.
    //   * STENCIL mode fills the sky-view channel uniformly with the same `SkyOpenness`, so a
    //     stencil frame is one uniform beta — again 0 under any outdoor profile.
    //
    // A GATE WAS CONSIDERED AND REJECTED: there is no reliable per-pixel landscape
    // discriminator on the CPU. The material-type channel is a material-TYPE id from the GATED id
    // pass and is emptied on any frame that pass did not pair, so a gate keyed on it would
    // silently change behaviour depending on whether a debug channel happened to be on.
    //
    // WHERE THIS IS EXACT, AND WHERE IT IS BIASED: see `CosTiltFromSkyViewFactor`. Short
    // version — exact wherever the effective openness is 1, which is every outdoor stage and
    // all of M1; biased toward "leaning" (too warm a reflected sky) on S06's `svf=`-tagged
    // content, which is the DEBT(physics) recorded there.
    //
    // ADR-0060: a mirroring pixel carries the radiance it reflects (its sky view reads NaN), and none of this applies to it.
    const float Stored = Arrays.Reflected ? (*Arrays.Reflected)[i] : std::numeric_limits<float>::quiet_NaN();
    FThermalRadianceResult Rad;
    float Environment;   // the reflected radiance, in the radiance model's units
    if (!FMath::IsNaN(Stored))
    {
        Environment = FMath::Lerp(Setup.ReflectedCold, Setup.ReflectedWarm, ReflectedPlace(Stored, Setup.ReflectedKnee));
        Rad = Setup.Radiance->Balance(T_surface, Eps, Environment);
    }
    else
    {
        const float CosBeta = RS::Thermal::CosTiltFromSkyViewFactor(Fsv);
        // No resolve behind this environment → no eps_s → no angular law. ADR-0031 exactly.
        const float Sky = Setup.bHaveTiltTable ? SkyEndpointAtCosTilt(Setup.SkyEndpointByTilt, CosBeta) : Setup.SkyEndpoint;
        const float Rest = Setup.bHaveTiltTable ? Setup.GroundEndpoint : Setup.AirEndpoint;
        Rad = Setup.Radiance->Evaluate(T_surface, Eps, Fsv, Sky, Rest);
        Environment = Fsv * Sky + (1.0f - Fsv) * Rest;
    }
    if (Arrays.ReflectedTemperature) { (*Arrays.ReflectedTemperature)[i] = Setup.Radiance->ApparentTempC(Environment); }

    // Display (view layer): native channel = clean apparent T; apparent-minus-surface debug.
    // TODO(refactor): Display is an inline section, not yet an FThermalDisplay struct —
    // deferred until raw-radiance / palette / AGC become real choices (Plan 2 Slice 2+);
    // an empty struct now would be overcomplication. See ThermalRadiancePipeline.h.
    Arrays.Temperature[i] = Rad.ApparentTempC;
    Arrays.ApparentMinusSurface[i] = Rad.ApparentTempC - T_surface;   // reflected-environment shift (debug channel)
}

// NOTE: the four whole-picture walks below run their pixels on several cores (RS::ForEachPixelParallel). That gives
// the serial loop's bytes because each body is a pure function of its own pixel and of values fixed for the picture:
// it writes only its own pixel of arrays sized before the walk, and keeps no sum, count, minimum or random stream
// across pixels. A step that needs one (the picture's range, the detector's NETD stream, the MTF blur's neighbours)
// stays outside these walks, serial. Test: RealisticSensors.Thermal.PictureLoops.*.
void RS::Thermal::TemperatureFieldPixels(const FTemperatureFieldSetup& Setup, const FTemperatureFieldArrays& Arrays)
{
    RS::ForEachPixelParallel(Arrays.T_surface.Num(), [&Setup, &Arrays](int32 i)
    {
        TemperatureFieldPixel(i, Setup, Arrays);
    });
}

void RS::Thermal::HeatingRatePixel(int32 Index, const TArray<float>& Temperature, const TArray<float>& Previous,
                                   bool bHavePrevious, float DtMin, TArray<float>& OutRate)
{
    const int32 i = Index;
    if (!bHavePrevious || FMath::IsNaN(Temperature[i]) || FMath::IsNaN(Previous[i]))
    {
        OutRate[i] = std::numeric_limits<float>::quiet_NaN();
    }
    else
    {
        OutRate[i] = (Temperature[i] - Previous[i]) / DtMin;
    }
}

void RS::Thermal::HeatingRatePixels(const TArray<float>& Temperature, const TArray<float>& Previous,
                                    bool bHavePrevious, float DtMin, TArray<float>& OutRate)
{
    RS::ForEachPixelParallel(Temperature.Num(), [&Temperature, &Previous, bHavePrevious, DtMin, &OutRate](int32 i)
    {
        HeatingRatePixel(i, Temperature, Previous, bHavePrevious, DtMin, OutRate);
    });
}

void RS::Thermal::DecodeMaterialPassPicture(const TArray<FLinearColor>& RGBA, TArray<float>& OutEps,
                                            TArray<float>& OutT_surface, TArray<float>& OutSkyView,
                                            TArray<bool>& OutBackground, TArray<float>* OutReflected)
{
    const int32 PixelCount = RGBA.Num();
    OutEps.SetNumUninitialized(PixelCount);
    OutT_surface.SetNumUninitialized(PixelCount);
    OutSkyView.SetNumUninitialized(PixelCount);
    OutBackground.SetNumUninitialized(PixelCount);
    if (OutReflected) { OutReflected->SetNumUninitialized(PixelCount); }

    RS::ForEachPixelParallel(PixelCount, [&RGBA, &OutEps, &OutT_surface, &OutSkyView, &OutBackground, OutReflected](int32 i)
    {
        const FDecodedPixel D = DecodeMaterialPassPixel(RGBA[i]);
        OutEps[i]        = D.Eps;
        OutT_surface[i]  = D.T_C;
        OutSkyView[i]    = D.FSky;
        // TemperatureFieldPixel turns this into the blackbody-sky apparent T; the
        // surface channels above stay at their no-surface sentinels.
        OutBackground[i] = D.bBackground;
        if (OutReflected) { (*OutReflected)[i] = D.Reflected; }
    });
}

void RS::Thermal::DecodeIdPassPicture(const TArray<FLinearColor>& RGBA, TArray<float>& OutMaterialType)
{
    const int32 PixelCount = RGBA.Num();
    OutMaterialType.SetNumUninitialized(PixelCount);
    RS::ForEachPixelParallel(PixelCount, [&RGBA, &OutMaterialType](int32 i)
    {
        OutMaterialType[i] = (float)RS::MaterialTypeId::DecodeIdSample(RGBA[i].R);
    });
}
