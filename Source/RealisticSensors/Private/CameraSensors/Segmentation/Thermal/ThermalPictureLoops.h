// ThermalPictureLoops.h — the whole-picture loops of a thermal capture's processor work: the material-pass and
// id-pass decodes, the radiance balance and the heating rate.
//
// Each loop is a per-pixel body plus a whole-picture walk over it, run on several cores (RS::ForEachPixelParallel).
// RS::Thermal::ComputeFrame (ThermalFrameCompute.h) calls the whole-picture functions, on the frame worker; the
// automation tests call both. For the radiance balance and the heating rate they check the walk against the very body a
// frame runs. A decode walk's body is one call of the pixel decode and its assignments, and there the tests repeat the
// assignments.
// Each body reads its own pixel of the input arrays and values fixed for the whole picture, and writes its own pixel
// of the output arrays, nothing else.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"
#include "Thermal/ThermalSky.h"   // RS::Thermal::TiltTableEntries

namespace RS::Thermal
{
    /** What the radiance balance reads that is the same for every pixel of one picture. */
    struct FTemperatureFieldSetup
    {
        /** The picture's radiance model (R-grey or R-band); must outlive the loop. */
        const FThermalRadianceModel* Radiance = nullptr;

        /** Whether the per-tilt sky table is valid (RS ADR-0032); false falls back to SkyEndpoint and AirEndpoint. */
        bool bHaveTiltTable = false;

        /** The per-tilt sky in the radiance model's units, one entry per TiltTableStepDeg from face-up. */
        float SkyEndpointByTilt[TiltTableEntries] = {};

        /** The hemispherical in-band sky and the air, in the radiance model's units (the no-tilt-table fallback). */
        float SkyEndpoint = 0.0f;
        float AirEndpoint = 0.0f;

        /** The ground a leaning surface faces, in the radiance model's units (with the tilt table). */
        float GroundEndpoint = 0.0f;

        /** What a background pixel reads: the in-band sky temperature, deg C (RS ADR-0031). */
        float BackgroundTemperatureC = 0.0f;

        /** The sky-view factor of a pixel past the end of the sky-view array: the environment's openness in [0, 1]. */
        float FallbackSkyView = 0.0f;

        /** What a mirroring pixel's place 0 and 1 stand for, in the radiance model's units (RS ADR-0060), and the place where the
         *  stored one bends (1: nowhere). */
        float ReflectedCold = 0.0f;
        float ReflectedWarm = 0.0f;
        float ReflectedKnee = 1.0f;
    };

    /** The arrays of one picture's radiance balance. The outputs are sized by the caller to T_surface.Num(). */
    struct FTemperatureFieldArrays
    {
        /** Surface temperature, deg C; NaN where there is no thermal data. */
        const TArray<float>& T_surface;
        /** Emissivity, one per pixel. */
        const TArray<float>& Eps;
        /** Sky-view factor; a pixel past its end takes FTemperatureFieldSetup::FallbackSkyView. */
        const TArray<float>& SkyView;
        /** True where the pass drew no geometry (the sky); used only when it holds one entry per pixel. */
        const TArray<bool>& Background;

        /** Out: the clean apparent temperature, deg C. */
        TArray<float>& Temperature;
        /** Out: apparent minus surface temperature, deg C (NaN where there is no surface). */
        TArray<float>& ApparentMinusSurface;
        /** Out: whether the pixel carries thermal data (the detector stack's valid mask). */
        TArray<bool>& Valid;

        /** The reflected radiance's stored place between the setup's ReflectedCold and ReflectedWarm (FDecodedPixel::Reflected);
         *  NaN at a pixel that does not mirror. Null: no pixel does. */
        const TArray<float>* Reflected = nullptr;
        /** Out, when not null: the temperature of the reflected radiance, deg C (NaN where there is no surface). */
        TArray<float>* ReflectedTemperature = nullptr;
    };

    /**
     * The radiance balance at one pixel: background, no data, or a surface's apparent temperature.
     * @param Index   The pixel, in [0, Arrays.T_surface.Num()).
     * @param Setup   The picture's fixed values.
     * @param Arrays  The picture's arrays; writes pixel Index of the three outputs only.
     */
    REALISTICSENSORS_API void TemperatureFieldPixel(int32 Index, const FTemperatureFieldSetup& Setup,
                                                    const FTemperatureFieldArrays& Arrays);

    /**
     * The radiance balance over the whole picture (TemperatureFieldPixel at every pixel).
     * @param Setup   The picture's fixed values.
     * @param Arrays  The picture's arrays, the outputs already sized to T_surface.Num().
     */
    REALISTICSENSORS_API void TemperatureFieldPixels(const FTemperatureFieldSetup& Setup,
                                                     const FTemperatureFieldArrays& Arrays);

    /**
     * The heating rate at one pixel: (T - TPrev) / DtMin, NaN without a previous picture or where either is NaN.
     * @param Index        The pixel, in [0, Temperature.Num()).
     * @param Temperature  This picture's clean apparent temperature, deg C.
     * @param Previous     The previous picture's; read only when bHavePrevious.
     * @param bHavePrevious Whether a previous picture of this size exists and the thermal clock moved since it.
     * @param DtMin        Simulated minutes between the two pictures.
     * @param OutRate      Out, sized to Temperature.Num(): deg C per simulated minute; writes pixel Index only.
     */
    REALISTICSENSORS_API void HeatingRatePixel(int32 Index, const TArray<float>& Temperature,
                                               const TArray<float>& Previous, bool bHavePrevious, float DtMin,
                                               TArray<float>& OutRate);

    /**
     * The heating rate over the whole picture (HeatingRatePixel at every pixel).
     * @param Temperature  This picture's clean apparent temperature, deg C.
     * @param Previous     The previous picture's; read only when bHavePrevious.
     * @param bHavePrevious Whether a previous picture of this size exists and the thermal clock moved since it.
     * @param DtMin        Simulated minutes between the two pictures.
     * @param OutRate      Out, sized to Temperature.Num() by the caller.
     */
    REALISTICSENSORS_API void HeatingRatePixels(const TArray<float>& Temperature, const TArray<float>& Previous,
                                                bool bHavePrevious, float DtMin, TArray<float>& OutRate);

    /**
     * Decode the material pass over the whole picture (RS::Thermal::DecodeMaterialPassPixel at every pixel).
     * @param RGBA           The material pass's readback.
     * @param OutEps         Out, sized here to RGBA.Num(): emissivity.
     * @param OutT_surface   Out, sized here: surface temperature, deg C (NaN on background).
     * @param OutSkyView     Out, sized here: sky-view factor.
     * @param OutBackground  Out, sized here: true where the pass drew no geometry.
     * @param OutReflected   Out when not null, sized here: a mirroring pixel's reflected radiance, as
     *                       FDecodedPixel::Reflected (NaN at any other).
     */
    REALISTICSENSORS_API void DecodeMaterialPassPicture(const TArray<FLinearColor>& RGBA, TArray<float>& OutEps,
                                                        TArray<float>& OutT_surface, TArray<float>& OutSkyView,
                                                        TArray<bool>& OutBackground, TArray<float>* OutReflected = nullptr);

    /**
     * Decode the material-id pass over the whole picture (RS::MaterialTypeId::DecodeIdSample of R at every pixel).
     * @param RGBA          The id pass's readback.
     * @param OutMaterialType Out, sized here to RGBA.Num(): the id as a float.
     */
    REALISTICSENSORS_API void DecodeIdPassPicture(const TArray<FLinearColor>& RGBA, TArray<float>& OutMaterialType);
}
