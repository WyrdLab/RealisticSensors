// ThermalFrameCompute.h — one thermal frame's computing: the landed pass, raw, to the frame's finished records.
//
// UThermalSensor::GatherFrame polls the frame's readbacks on the game thread and hands an FFrameInput over; the camera
// base's frame worker runs ComputeFrame on it (RS ADR-0049); the frame's delivery, back on the game thread and one
// capture later, emits the records and reads the FFrameResult. Nothing here touches a UObject, the sensor or the world:
// a computing reads its input alone, and FFrameMemory, which only the computings touch, one at a time in frame order.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"   // FThermalFrameSettings: the frame's capture-time copy
#include "Core/SensorAsyncReadback.h"
#include "Math/RandomStream.h"
#include "Thermal/ThermalBranchTable.h"   // Branch::FShineValues
#include "Thermal/ThermalSky.h"
#include "Thermal/ThermalStageTiming.h"

namespace RS::Thermal
{
    /** What the thermal computings keep from one frame to the next. Only they touch it, in frame order: "previous" is the
     *  frame computed before this one. The game thread writes it only where no computing can run: at the sensor's
     *  construction (the noise seed) and at its teardown, once the worker is flushed (ForgetPicture). */
    struct FFrameMemory
    {
        /** The previous frame's clean apparent temperature, deg C, for the heating rate; empty before the first. */
        TArray<float> PreviousTemperature;
        /** The thermal clock at that frame's capture, s (UThermalWorldSubsystem::GetThermalSeconds); -1 = none yet. */
        double PreviousThermalSeconds = -1.0;
        /** The read noise's stream (NETD). Runs on across frames, sessions and initializations. */
        FRandomStream Noise;

        /** The computing's two masks, sized and written in full by each frame, and read by no later one. Kept here because
         *  RS::RecycledArrays holds no arrays of bool. Background: material mode, true where the pass drew no geometry
         *  (the sky); stencil mode leaves it all false: an UNLABELED pixel is not a sky pixel (it is a mesh the
         *  stencil pass did not label). Valid: the pixel carries thermal data. */
        TArray<bool> Background;
        TArray<bool> Valid;

        /** Drop the previous picture and the masks, so the next frame's heating rate starts empty; the noise runs on. */
        void ForgetPicture()
        {
            PreviousTemperature.Empty();
            PreviousThermalSeconds = -1.0;
            Background.Empty();
            Valid.Empty();
        }
    };

    /** What one frame's computing owns: everything the gather read for it, by value, and the memory only the computings
     *  touch. */
    struct FFrameInput
    {
        /** The frame's own timing (its readback's). */
        FSensorTimingInfo Timing;
        /** Its capture-time copy. */
        FThermalFrameSettings Settings;
        /** The polled frame as it landed, unconverted, HDR bytes (the gather checks): the thermal pass (material mode) or
         *  the base image, whose red is the stencil over 255 (stencil mode). Its raster is the frame's. */
        FSensorReadbackFrame Pixels;
        /** Material mode: the material-id pass, HDR bytes of Pixels' raster (the gather checks both); no bytes when the
         *  frame has none, which leaves the material-type channel empty. */
        FSensorReadbackFrame IdPixels;
        /** The live view was on at its gather: make its pixels. */
        bool bVisualize = false;
        /** The sensor's memory. */
        TSharedPtr<FFrameMemory, ESPMode::ThreadSafe> Memory;
    };

    /** What a frame's computing found that its delivery reads: the frame metadata's `thermal_stats`, the Blueprint values
     *  and the stage times. */
    struct FFrameResult : FSensorFrameExtension
    {
        /** The frame's capture-time copy, handed on by its computing. */
        FThermalFrameSettings Settings;
        /** The clean apparent temperature's range, deg C, NaN pixels left out; 3.4e38 and -3.4e38 for a frame with no
         *  such pixel (the FIXME at UThermalSensor::LastMinTemperature). */
        float MinTemperature = 0.0f;
        float MaxTemperature = 0.0f;
        /** How many pixels are sky (FFrameMemory::Background). */
        int32 BackgroundPixels = 0;
        /** ADR-0032 — the 37-entry `eps_w(β)` table this frame reflected against, built from its captured
         *  environment, so the frame's metadata reports the very numbers the pixels used rather than re-deriving them.
         *  Entry 0 equals the environment's `SkyInbandEmissivity` by construction. */
        FSkyTiltTable SkyTilt;
        /** What each of the computing's own stages took (RunsOnFrameWorker). */
        FStageClock Stages;
    };

    /**
     * One frame's computing, on any thread (the frame worker's rule: it reads In alone; In.Memory is the computings' own).
     * The landed bytes decoded, the radiance balance, the range, the detector stack and the heating rate, then one image
     * record per output of the frame's settings and per debug channel, in the order FThermalFrameSettings::Outputs and
     * then bExportAllDebugChannels give them, and the live view's pixels when In.bVisualize. Outputs that need the same
     * pixels share one payload; a channel's display window is resolved once. The raster is the landed pixels'.
     * @param In  The frame; consumed.
     * @return The frame's records and live view, with an FFrameResult as its Extension.
     */
    REALISTICSENSORS_API FSensorFrameOutput ComputeFrame(FFrameInput&& In);

    /**
     * What mirroring surfaces reflect in one picture (RS ADR-0060), from the frame's own copy: the ground, the sky by tilt and
     * the sky by direction, each as a radiance's place between the coldest and the warmest of them. One function of the copy
     * the frame's computing reads, called when the copy is made, so what the thermal pass draws with and what the picture is
     * decoded with cannot come from two moments.
     * Test: RealisticSensors.Thermal.Shine.SurroundingsAreTheCaptures.
     * @param Frame     The frame's copy, its environment and ground filled in; its ShineStrength, ReflectedCold,
     *                  ReflectedWarm and ReflectedKnee are set here (0, and a knee of 1, when no surface mirrors).
     * @param Strength  FThermalConfig::ShineStrength; clamped to 0..1, not finite reads 0.
     * @param Out       In: the sensor's last ones, kept while what they were worked out from is unchanged. Out: the values
     *                  for the thermal pass's scene line; Strength 0 when no surface mirrors.
     * @return False when the strength is above 0 and the environment has no resolved sky: nothing says what a mirror would
     *         show, so none does.
     */
    REALISTICSENSORS_API bool ResolveShine(FThermalFrameSettings& Frame, float Strength, Branch::FShineValues& Out);

    // ---- The steps the automation tests also call ----------------------------------------------------------------

    /**
     * Stencil mode: each pixel's emissivity, surface temperature and sky view from the stencil table of the frame's
     * capture (RS ADR-0051).
     * @param StencilPixels   The base image; red is the stencil over 255.
     * @param Frame           The frame's capture-time copy: its table (must be valid) and environment.
     * @param OutEps          Out, sized here to the pixel count: emissivity (0 for an unlabeled pixel).
     * @param OutT_surface    Out, sized here: surface temperature, deg C (NaN for an unlabeled pixel).
     * @param OutSkyView      Out, sized here: the environment's sky openness (0 for an unlabeled pixel).
     * @param OutBackground   Out, sized here: all false.
     */
    REALISTICSENSORS_API void PopulatePerPixelFromLUT(const TArray<FLinearColor>& StencilPixels, const FThermalFrameSettings& Frame,
        TArray<float>& OutEps, TArray<float>& OutT_surface, TArray<float>& OutSkyView, TArray<bool>& OutBackground);

    /**
     * The display range of a channel's 8-bit, 16-bit and colorized outputs. Temperature channels, the reflected one too, use the
     * frame's display window (Manual, or AGC on the channel's own field); Emissivity and SkyViewFactor are 0..1, ApparentMinusSurface
     * -5..+5 deg C, HeatingRate -2..+2 deg C per simulated minute, MaterialType 0 to the library's types + 2.
     * @param Channel  The channel.
     * @param Field    Its picture (read under AGC alone).
     * @param Frame    The frame's capture-time copy.
     * @param OutMin   Out: what reads 0.
     * @param OutMax   Out: what reads 1.
     */
    REALISTICSENSORS_API void GetDisplayRange(EThermalDebugChannel Channel, const TArray<float>& Field,
        const FThermalFrameSettings& Frame, float& OutMin, float& OutMax);

    /**
     * Value's place in a display range.
     * @param Value  The value; not NaN.
     * @param MinV   What reads 0.
     * @param MaxV   What reads 1.
     * @return 0..1, clamped.
     */
    REALISTICSENSORS_API float NormalizeValue(float Value, float MinV, float MaxV);

    /**
     * Value's false colour.
     * @param Value            The value; NaN (no data) reads black.
     * @param MinV             The display range's low end.
     * @param MaxV             Its high end.
     * @param Palette          The palette.
     * @param bInvertPolarity  Flip the normalized value before the palette.
     * @return The colour, opaque.
     */
    REALISTICSENSORS_API FColor ValueToColor(float Value, float MinV, float MaxV, EThermalColorPalette Palette, bool bInvertPolarity);
}
