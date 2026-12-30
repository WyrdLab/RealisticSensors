#include "CameraSensors/Segmentation/Thermal/ThermalFrameCompute.h"
#include "CameraSensors/Segmentation/Thermal/ThermalPictureLoops.h"   // the decode, radiance and heating-rate loops
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"
#include "Core/PixelParallel.h"    // RS::ForEachPixelParallel
#include "Core/RecycledArrays.h"   // RS::RecycledArrays: the frame's whole-picture arrays
#include "Thermal/MaterialTypeId.h"
#include "Thermal/ThermalPixelDecode.h"
#include <limits>

namespace
{
    using RS::Thermal::EStage;
    using RS::Thermal::FFrameMemory;
    using RS::Thermal::FFrameResult;

    /** One frame's per-pixel channels, each empty until its step fills it. The arrays are the recycler's, and go back with
     *  the picture. */
    struct FThermalPicture
    {
        TArray<float> Eps;                    // emissivity
        TArray<float> T_surface;              // surface temperature, deg C; NaN = no thermal data at this pixel
        TArray<float> SkyView;                // the sky-view factor F_sky, 0..1, of the (1 - eps) reflected term
        TArray<float> Temperature;            // the CLEAN apparent temperature, deg C (no detector effects: ground truth)
        TArray<float> Measured;               // apparent temperature after the full detector stack
        TArray<float> ApparentMinusSurface;   // Temperature - T_surface: the reflected-environment shift
        TArray<float> HeatingRate;            // d(Temperature)/dt, deg C per simulated minute; NaN on the first frame and
                                              //   while the thermal clock stands
        TArray<float> MaterialType;           // ADR-0023: the material-type id (0 background, 1 untyped, 2 + index a
                                              //   library type); empty in stencil mode and without an id pass
        TArray<float> Reflected;              // RS ADR-0060: a mirroring pixel's reflected radiance, by its stored place between
                                              //   the picture's coldest and warmest surroundings, NaN at any other; empty
                                              //   when no surface mirrors
        TArray<float> ReflectedTemperature;   // the temperature of the reflected radiance, deg C; empty when no output asks

        FThermalPicture() = default;
        FThermalPicture(const FThermalPicture&) = delete;
        FThermalPicture& operator=(const FThermalPicture&) = delete;
        ~FThermalPicture()
        {
            for (TArray<float>* Array : { &Eps, &T_surface, &SkyView, &Temperature, &Measured, &ApparentMinusSurface, &HeatingRate, &MaterialType,
                                          &Reflected, &ReflectedTemperature })
            {
                RS::RecycledArrays::Give(MoveTemp(*Array));
            }
        }

        /** The array of a debug channel (Temperature for the default channel and for a value that is none of them). */
        const TArray<float>& Channel(EThermalDebugChannel Which) const
        {
            switch (Which)
            {
                case EThermalDebugChannel::SurfaceTemperature:   return T_surface;
                case EThermalDebugChannel::Emissivity:           return Eps;
                case EThermalDebugChannel::SkyViewFactor:        return SkyView;
                case EThermalDebugChannel::ApparentMinusSurface: return ApparentMinusSurface;
                case EThermalDebugChannel::HeatingRate:          return HeatingRate;
                case EThermalDebugChannel::MeasuredTemperature:  return Measured;
                case EThermalDebugChannel::MaterialType:         return MaterialType;
                case EThermalDebugChannel::ReflectedTemperature: return ReflectedTemperature;
                case EThermalDebugChannel::ApparentTemperature:
                default:                                         return Temperature;
            }
        }
    };
}

// ============================================================================
// Per-Pixel Population (stencil mode → LUT lookup)
// ============================================================================

void RS::Thermal::PopulatePerPixelFromLUT(const TArray<FLinearColor>& StencilPixels, const FThermalFrameSettings& Frame,
    TArray<float>& OutEps, TArray<float>& OutT_surface, TArray<float>& OutSkyView, TArray<bool>& OutBackground)
{
    // Each pixel's stencil indexes the stencil table of the frame's capture (RS ADR-0051): what each value stood for when
    // it was drawn, whatever changed since.
    // Test: RealisticSensors.Labels.Readers.ThermalFrameExportsWithTheTableOfItsCapture.
    checkf(Frame.StencilTable.IsValid(), TEXT("a stencil-mode thermal frame without its stencil table"));
    const FThermalStencilTable& Table = *Frame.StencilTable;
    const int32 PixelCount = StencilPixels.Num();
    RS::RecycledArrays::TakeInto(OutEps, PixelCount);
    RS::RecycledArrays::TakeInto(OutT_surface, PixelCount);
    RS::RecycledArrays::TakeInto(OutSkyView, PixelCount);
    OutBackground.SetNumUninitialized(PixelCount);

    // M3.10.7: stencil mode has no per-pixel actor or normal, so the whole frame
    // shares the environment resolved at the sensor's location (Frame.Env),
    // a flat sun mask of 1.0, and the global sun-elevation factor (0 at night, so
    // no daytime solar bump after dark). "No sun" can also mean SolarSurfaceGain_C
    // == 0 in the climate profile (overcast).
    const float AirT = Frame.Env.AirTemperature_C;
    // The CAPTURE's sun elevation, not the current one: this runs on a readback that is
    // 1-2 frames old (ADR-0025).
    //
    // NOTE: `sin(elev)^k` is CORRECT HERE, and is deliberately not the atmospheric-only factor
    // the MATERIAL-mode pushes moved to in 2026-09-20's F1 fix. That fix exists because a
    // material pattern multiplies the gain by a per-pixel `sat(N·Sun)`, which already carries
    // the geometric sin(elev) — so the gain beside it may only be the atmospheric remainder.
    // Stencil mode has no per-pixel normal and no such factor (the comment above: "a flat sun
    // mask of 1.0"): `T = air + α·gain` is the face-up-sheet form, whose whole solar factor IS
    // `m·sin^(k−1)` with `m = sin(elev)`, i.e. `sin^k`. Changing this line would make a stencil
    // frame 1/sin(elev) too warm. This is now the ONLY remaining per-pixel consumer of the
    // elevation factor: the other candidate, `ComputeEnvFieldTexel`'s representative flat-terrain
    // `T_surf`, turned out to be DEAD and was deleted with its ElevFac parameter (2026-09-20)
    // rather than annotated as a second flat-sheet site.
    const float SolarSurfGain = Frame.Env.SolarSurfaceGain_C * Frame.ElevFac;
    // Stencil mode has no per-pixel normal, so the sky-view factor is uniform =
    // the environment's SkyOpenness (the per-pixel isotropic SVF is a material-mode
    // refinement — Task C). Filled for all pixels; ComputeTemperatureField only
    // uses it on the low-emissivity ones.
    const float UniformSkyView = FMath::Clamp(Frame.Env.SkyOpenness, 0.0f, 1.0f);

    // Each pixel is a function of its own stencil and of values fixed for the picture, so the parallel ranges give the
    // serial loop's bytes (RS::ForEachPixelParallel's NOTE).
    RS::ForEachPixelParallel(PixelCount, [&](int32 i)
    {
        const uint8 Stencil = static_cast<uint8>(
            FMath::RoundToInt(FMath::Clamp(StencilPixels[i].R * 255.0f, 0.0f, 255.0f)));

        // Stencil mode cannot tell sky from an unlabeled mesh — an unlabeled pixel is NOT a
        // sky pixel, so nothing here is background and the NaN/invalid path handles it.
        OutBackground[i] = false;

        // Unlabeled pixels (stencil 0) → NaN sentinel, ComputeTemperatureField skips
        if (Stencil == 0)
        {
            OutT_surface[i] = std::numeric_limits<float>::quiet_NaN();
            OutEps[i] = 0.0f;
            OutSkyView[i] = 0.0f;
            return;
        }

        OutEps[i] = Table.Emissivity[Stencil];
        OutSkyView[i] = UniformSkyView;
        if (Table.Fixed[Stencil])
        {
            OutT_surface[i] = Table.Temperature[Stencil];
        }
        else
        {
            OutT_surface[i] = AirT + Table.SolarAbsorptivity[Stencil] * SolarSurfGain;
        }
    });
}

namespace
{
// ============================================================================
// Per-Pixel Population (material mode → RGBA decode)
// ============================================================================
//
// What M_ThermalPass renders (how the four channels carry it, the sign of T_surface in
// particular: Thermal/ThermalPixelDecode.h):
//   Emissivity (0–1), in R
//   T_surface  (°C; computed in shader via texture sample or
//                   Lerp(BaseT_C + α_s·SolarGain_C·sunShade, FixedTemperature_C, IsFixed),
//                   where BaseT_C / SolarGain_C are per-actor MID scalars set from
//                   GetEnvironmentAt(actor centroid) and sunShade = max(0, n·SunDir)·SunVisibility)
//   F_sky      (M3.10.7 Task C: the per-pixel sky-view factor
//               min(saturate((1 + n·up)/2), SkyOpenness) — drives the (1-ε) reflected
//               term in ComputeTemperatureField below. If the material hasn't been
//               updated yet it writes 0 in B, in which case low-emissivity surfaces
//               reflect at air temperature rather than the cold sky — see EDITOR_TODO Task C.)
//   validity, in A (1 = a pixel M_ThermalPass rendered; 0 = nothing rendered here)
//
// BACKGROUND IS NOT "A == 0". Measured on the M1 map (probe session
// `BgProbe_1788219251`, frame 1): all 72,105 sky pixels arrive VALID and ALL-ZERO —
// A >= 0.5 with R = G = B = 0, i.e. eps 0, T 0.0 (not NaN), F_sky 0. Decoded as a
// surface those produce `Evaluate(T=0, eps=0, F_sky=0)` = the pure reflected
// environment = the air temperature exactly, day and night: plausible output standing
// in for the sky. So the all-zero test below is required, and the decode is shared with
// the automation tests through RS::Thermal::DecodeMaterialPassPixel
// (Thermal/ThermalPixelDecode.h).
//
// WHAT A BACKGROUND PIXEL WRITES TO EACH CHANNEL. The debug channels describe a
// SURFACE, and a background pixel has none, so they carry the sentinel every consumer
// already skips; the apparent-temperature images carry what the CAMERA sees, which is
// a blackbody sky (contract section 9, "empty pixels encode sky"):
//     debug_surface_temp           NaN     (no surface)
//     debug_emissivity             0       (no surface)
//     debug_sky_view_factor        0       (no surface)
//     debug_apparent_minus_surface NaN     (no surface to take a difference against)
//     debug_material_type          0       (unchanged — the id pass clears to 0)
//     debug_reflected_env_temp     NaN     (no surface to reflect anything)
//     raw / debug_measured_temp    T_sky   (Frame.Env.SkyTemperatureInband_C —
//                                           the 8-14 µm sky since ADR-0031, because this is
//                                           what the CAMERA sees, not what the balance uses)
// The stage harness reduces crops with nanmean/nanmin/nanmax and drops exact-zero
// pixels (`mask_zero`), so this is the encoding it is already built to skip.
//   (The per-pixel material-type id is NOT in this pass — it comes from the gated
//    second id pass; RS::Thermal::DecodeIdPassPicture, ADR-0023.)


/** The landed bytes into P's surface channels and Memory's background mask, by the frame's source mode.
 *  @return false when the bytes do not fill their raster (no such frame passes the gather). */
bool DecodeFrame(const RS::Thermal::FFrameInput& In, FThermalPicture& P, FFrameMemory& Memory)
{
    TArray<FLinearColor> RGBA;
    const RS::RecycledArrays::TGiveOnExit<FLinearColor> GiveRGBA{ &RGBA };
    if (!FSensorAsyncReadback::ConvertToLinear(In.Pixels, RGBA))
    {
        return false;
    }
    const int32 PixelCount = RGBA.Num();
    if (!RS::Thermal::UsesPassInstances(In.Settings.SourceMode))
    {
        // Stencil mode: derive per-pixel (Eps, T_surface) from LUT.
        RS::Thermal::PopulatePerPixelFromLUT(RGBA, In.Settings, P.Eps, P.T_surface, P.SkyView, Memory.Background);
        return true;
    }
    // The decodes size their outputs themselves: at this size already, they keep these.
    RS::RecycledArrays::TakeInto(P.Eps, PixelCount);
    RS::RecycledArrays::TakeInto(P.T_surface, PixelCount);
    RS::RecycledArrays::TakeInto(P.SkyView, PixelCount);
    const bool bShine = In.Settings.ShineStrength > 0.0f;
    if (bShine) { RS::RecycledArrays::TakeInto(P.Reflected, PixelCount); }
    RS::Thermal::DecodeMaterialPassPicture(RGBA, P.Eps, P.T_surface, P.SkyView, Memory.Background, bShine ? &P.Reflected : nullptr);

    // ADR-0023: decode the gated material-id pass. In that pass the thermal side floods
    // emissive with its MaterialTypeId (bEmitMaterialId=1 in the values table), so every channel carries
    // the id; read R. Background clears to 0 (the id itself encodes validity, so no A
    // test is needed here). Without the pass the channel stays empty, and its outputs are not written.
    if (In.IdPixels.Bytes.Num() > 0 && FSensorAsyncReadback::ConvertToLinear(In.IdPixels, RGBA))
    {
        RS::RecycledArrays::TakeInto(P.MaterialType, RGBA.Num());
        RS::Thermal::DecodeIdPassPicture(RGBA, P.MaterialType);
    }
    return true;
}

// ============================================================================
// Temperature Field Computation
// ============================================================================
//
// Mode-agnostic: reads P.Eps + P.T_surface (populated by either the
// stencil-mode LUT lookup or the material-mode RGBA decode), runs the
// Stefan-Boltzmann radiance balance into the clean P.Temperature, then the detector stack
// (MTF, FPN, NETD, dead pixels) into the P.Measured copy only (RS ADR-0048 decision 13).

/** Whether bExportAllDebugChannels writes a channel: the reflected temperature only while surfaces mirror, so a recording
 *  with FThermalConfig::ShineStrength 0 has the files it had before RS ADR-0060; an output of its own always writes it. */
bool InDebugDump(const FThermalFrameSettings& Frame, EThermalDebugChannel Channel)
{
    return Channel != EThermalDebugChannel::ReflectedTemperature || Frame.ShineStrength > 0.0f;
}

FThermalRadianceModel RadianceModelOf(const FThermalFrameSettings& Frame)
{
    FThermalRadianceModel Radiance;
    if (Frame.SpectralMode == EThermalSpectralMode::RBand)
    {
        Radiance.InitRBand(Frame.BandLowMicrons, Frame.BandHighMicrons);
    }
    else
    {
        Radiance.InitRGrey();
    }
    return Radiance;
}

/** The frame's sky by tilt (ADR-0032), from its captured environment. */
RS::Thermal::FSkyTiltTable SkyTiltOf(const FThermalFrameSettings& Frame)
{
    return RS::Thermal::BuildSkyTiltTable(
        Frame.Env.SkyInbandTotalEmissivityLBL,
        Frame.Env.SkyInbandClearEmissivity,
        Frame.Env.CloudFractionEffective,
        Frame.Env.AirTemperature_C);
}

/** A sky of this in-band window emissivity, in the radiance model's units. */
float SkyEndpointOf(const FThermalRadianceModel& Radiance, const FThermalFrameSettings& Frame, float WindowEmissivity)
{
    return Radiance.EnvEndpoint(RS::Thermal::SkyTemperatureInbandFromEmissivity(WindowEmissivity, Frame.Env.AirTemperature_C));
}

void ComputeTemperatureField(const FThermalFrameSettings& Frame, FIntPoint Raster, FThermalPicture& P, FFrameMemory& Memory,
    RS::Thermal::FSkyTiltTable& SkyTilt)
{
    using namespace RS::Thermal;
    const int32 PixelCount = P.T_surface.Num();
    RS::RecycledArrays::TakeInto(P.Temperature, PixelCount);            // CLEAN apparent-T (ground truth)
    RS::RecycledArrays::TakeInto(P.ApparentMinusSurface, PixelCount);   // debug channel (from the clean channel)

    // The per-pixel loop is three named stages —
    // RadianceModel (physics) → DetectorStack (hardware) → Display (view) —
    // see ThermalRadiancePipeline.h. R-grey behaviour is bit-identical to the
    // pre-refactor fused loop.
    //
    // Slice 2 channel split: the per-pixel loop fills the CLEAN apparent-T
    // (P.Temperature, no detector effects) + a valid mask; the DetectorStack
    // then runs as a whole-image pass into P.Measured (the measured_temp
    // channel). MTF needs neighbours, so it cannot live in the per-pixel loop.
    const FThermalRadianceModel Radiance = RadianceModelOf(Frame);

    // Resolve the frame's detector settings into the stack. Dead-pixel stuck value
    // is resolved here (the struct stays UE-Config-free so it g++-compiles offline).
    // ADR-0048 decision 13 (amended 2026-11-12): from the frame's own copy, the settings it was
    // CAPTURED under (UThermalSensor::RecordFrameSettings), never the live Config — the computing runs
    // a few ticks after the capture, and a configure_sensor in between belongs to later frames.
    const FThermalDetectorSettings& Settings = Frame.Detector;
    FThermalDetectorStack Detector;
    Detector.bEnableMTF        = Settings.bEnableMTF;
    Detector.MTFSigmaPixels    = Settings.MTFBlurSigmaPixels;
    Detector.bEnableFPN        = Settings.bEnableFPN;
    Detector.FPNGainSigma      = Settings.FPNGainSigma;
    Detector.FPNOffsetSigmaC   = Settings.FPNOffsetSigmaC;
    Detector.NETD_C            = Settings.NETD_C;
    Detector.bEnableDeadPixels = Settings.bEnableDeadPixels;
    Detector.DeadPixelFraction = Settings.DeadPixelFraction;
    Detector.FixedPatternSeed  = Settings.FixedPatternSeed;
    switch (Settings.DeadPixelMode)
    {
        case EThermalDeadPixelMode::StuckHot:
            Detector.DeadMode = FThermalDetectorStack::EDeadMode::StuckHot;
            Detector.DeadStuckValueC = Settings.MaxDisplayTemp_C;
            break;
        case EThermalDeadPixelMode::Dead:
            Detector.DeadMode = FThermalDetectorStack::EDeadMode::Dead;
            Detector.DeadStuckValueC = std::numeric_limits<float>::quiet_NaN();
            break;
        case EThermalDeadPixelMode::StuckCold:
        default:
            Detector.DeadMode = FThermalDetectorStack::EDeadMode::StuckCold;
            Detector.DeadStuckValueC = Settings.MinDisplayTemp_C;
            break;
    }

    // Memory.Valid[i] = pixel carries thermal data (not the NaN "unlabeled" sentinel).
    // Threaded into the detector so a dead site on an unlabeled pixel stays NaN.
    Memory.Valid.SetNumUninitialized(PixelCount);

    // Uniform endpoints for the (1-ε) reflected term: the sky-open fraction sees
    // the cold sky (T_sky), the remainder sees air-temperature surroundings
    // (buildings, ground, atmosphere). M3.10.7: T_sky / T_air from the capture-time
    // environment at the sensor's location; the *mix* is per-pixel — P.SkyView[i]
    // is the per-pixel sky-view factor F_sky (material mode: min(isotropic SVF from
    // the surface normal, env SkyOpenness); stencil mode: uniform = env SkyOpenness).
    // Endpoints are in the radiance model's native units (Kelvin⁴ for R-grey, in-band
    // radiance for R-band); precomputed once, the per-pixel F_sky mix is in Evaluate.
    //
    // ADR-0031: the sky endpoint is the IN-BAND (8-14 µm) sky, not the broadband one. What the
    // camera sees reflected is window radiance; what a surface loses heat to is the broadband
    // hemisphere. `ComputeEquilibrium_C` keeps `SkyTemperature_C` and this keeps
    // `SkyTemperatureInband_C` — one resolve, two numbers, each read where it is the right
    // quantity. The difference is 24-37 K of sky, which on ε = 0.05 is 17-30 K of picture.
    //
    // ADR-0032: the hemispherical sky above is now only the beta = 0 ROW. Each pixel reflects the
    // sky ITS OWN TILT sees, recovered from the same F_sky channel, and the `(1 − F_sky)` partner
    // is the GROUND rather than the air. What ADR-0031 left as a DEBT here — "right only for a
    // HORIZONTAL DIFFUSE reflector", a vertical surface ~28-39 K too cold — is what the table
    // below pays. A SMOOTH surface's mirrored direction needs the normal's azimuth, which no channel
    // carries: the thermal pass works its reflected radiance out itself and the pixel carries that
    // (ADR-0060, FThermalConfig::ShineStrength).
    //
    // TODO(test): NO UNIT TEST GUARDS THIS LINE. The automation suite's
    // `Sky.Inband.ApparentTemperatureError` proves the SIZE of the change by running the same
    // `FThermalRadianceModel` directly on both skies — it does not read a sensor, and reverting
    // this line to `SkyTemperature_C` leaves the whole suite GREEN (measured 2026-09-21). What
    // actually catches it is the stage staircase: S13's "background reads the in-band T_sky"
    // check separates the two skies by 22.8 K at a 0.1 °C tolerance, and S12's radiometric ladder
    // moves with it. The cheap missing fence is a ComputeFrame call on one reflecting pixel: it needs
    // no world, sensor or render target. Until it exists, a change here is
    // only verified by running the stages.
    const float SkyEndpoint = Radiance.EnvEndpoint(Frame.Env.SkyTemperatureInband_C);
    const float AirEndpoint = Radiance.EnvEndpoint(Frame.Env.AirTemperature_C);

    // ---- ADR-0032: the per-tilt sky, and the ground under it ---------------------------------
    //
    // ONE table per capture, 37 entries over beta = 0…180° in 5° steps. Built from the environment's own
    // resolve outputs, so it cannot disagree with the hemispherical sky beside it: entry 0 IS
    // `SkyInbandEmissivity` by construction (see `BuildSkyTiltTable`), which is what makes a
    // FACE-UP pixel bit-unchanged against ADR-0031 and is why S12's horizontal plates do not move.
    //
    // A hand-built environment (one that never went through the resolve — every field 0) yields
    // an invalid table, and the code below falls back to the single hemispherical endpoint, i.e.
    // to ADR-0031 exactly. That is the honest degenerate: with no resolve there is no eps_s and
    // therefore no angular law to apply.
    SkyTilt = SkyTiltOf(Frame);
    const bool bHaveTiltTable = SkyTilt.IsValid();

    // The table in the RADIANCE MODEL's own units, resolved once here rather than per pixel.
    // Per-pixel we would need `B⁻¹(eps_w·B(T_air))` and then `EnvEndpoint` of that — a bisection
    // per pixel, ~260k of them at 512². Precomputing the few of the table and interpolating the ENDPOINTS
    // is exact for R-band (the endpoint is linear in eps_w there, because `EnvEndpoint` of the
    // band inverse of `eps_w·B(T_air)` IS `eps_w·B(T_air)` up to the LUT round-trip — the
    // structure ADR-0031's reviewer verified and this deliberately keeps) and second-order in
    // R-grey, the degenerate rung.
    FTemperatureFieldSetup Setup;
    Setup.Radiance = &Radiance;
    Setup.bHaveTiltTable = bHaveTiltTable;
    Setup.SkyEndpoint = SkyEndpoint;
    Setup.AirEndpoint = AirEndpoint;
    Setup.BackgroundTemperatureC = Frame.Env.SkyTemperatureInband_C;
    Setup.FallbackSkyView = FMath::Clamp(Frame.Env.SkyOpenness, 0.0f, 1.0f);
    for (int32 j = 0; j < RS::Thermal::TiltTableEntries; ++j)
    {
        Setup.SkyEndpointByTilt[j] = SkyEndpointOf(Radiance, Frame, SkyTilt.WindowEmissivity[j]);
    }

    // ADR-0032 decision 2. The `(1 − F_sky)` partner is the GROUND the surface faces, not the air
    // — by day the landscape level runs well above air and by night below it, and that half of a
    // leaning surface's hemisphere is the larger term of the two in daylight. Falls back to air
    // where there is no landscape level (logged once, in UThermalSensor::PrepareCapture).
    //
    // DEBT(physics): the BALANCE still uses `T_ground ≡ T_air` — see the DEBT at
    // `ComputeEquilibrium_C`. That is ADR-0026's domain and changing it moves every level, so
    // ADR-0032 deliberately moved only the RENDER. The two therefore disagree about what is under
    // a surface, and the render is the one that is right.
    Setup.GroundEndpoint = Radiance.EnvEndpoint(Frame.GroundTemperature_C);

    // ADR-0060: what the thermal pass measured a mirroring pixel's reflected radiance between (ResolveShine).
    Setup.ReflectedCold = Frame.ReflectedCold;
    Setup.ReflectedWarm = Frame.ReflectedWarm;
    Setup.ReflectedKnee = Frame.ReflectedKnee;
    const bool bWantsReflected = (Frame.bExportAllDebugChannels && InDebugDump(Frame, EThermalDebugChannel::ReflectedTemperature))
        || Frame.Outputs.ContainsByPredicate([](const FThermalOutputConfig& O)
            { return O.IsValid() && O.DebugChannel == EThermalDebugChannel::ReflectedTemperature; });
    if (bWantsReflected) { RS::RecycledArrays::TakeInto(P.ReflectedTemperature, PixelCount); }

    // The per-pixel balance (background, no data, or a surface): RS::Thermal::TemperatureFieldPixel.
    RS::Thermal::TemperatureFieldPixels(Setup, RS::Thermal::FTemperatureFieldArrays{
        P.T_surface, P.Eps, P.SkyView, Memory.Background,
        P.Temperature, P.ApparentMinusSurface, Memory.Valid,
        P.Reflected.Num() == PixelCount ? &P.Reflected : nullptr, bWantsReflected ? &P.ReflectedTemperature : nullptr});

    // DetectorStack (Plan 2 Slice 2): measured_temp = clean apparent-T + the ordered
    // hardware stages (MTF → gain/offset → NETD → dead pixels). When no stage is
    // enabled, P.Measured is a verbatim copy of the clean channel (zero drift) —
    // this is the no-regression gate (staircase asserts on the clean P.Temperature).
    RS::RecycledArrays::TakeInto(P.Measured, PixelCount);
    FMemory::Memcpy(P.Measured.GetData(), P.Temperature.GetData(), static_cast<SIZE_T>(PixelCount) * sizeof(float));
    if (Detector.AnyStageEnabled())
    {
        // NOTE: serial, in pixel order: the read noise draws from one stream (FFrameMemory::Noise).
        Detector.ApplyImage(P.Measured, Memory.Valid, Raster.X, Raster.Y, Memory.Noise);
    }

    // Heating-rate debug channel (M3.10.7): d(apparent temp)/dt in °C per *simulated*
    // minute, using the subsystem's one thermal clock (so it's physically meaningful
    // regardless of the clock rate; the counter is advanced by Tick AND by one-shot
    // solves, so a spin-up's span counts too). NaN while the clock is frozen, on the
    // first frame, or where either frame is NaN. ComputeFrame then keeps this frame's picture for the next.
    //
    // Per-pixel behaviour at near-equilibrium / mult=1: when ΔT for a given pixel falls
    // below the float32 representable step (~1e-5 °C around 30 °C), the subtraction
    // rounds to exactly 0 and the rate prints as 0 °C/min — a *correct* answer for
    // "this pixel didn't measurably change since the last capture". The CARLA palette
    // happens to map 0 to bg-green; pixels near equilibrium therefore visually merge
    // into the background. That's a colormap quirk, not a math bug.
    {
        // The CAPTURE's thermal seconds, not the live clock: both ends of this difference
        // have to belong to the frames being differenced, or a solve that lands between a
        // capture and its readback is attributed to the wrong frame (ADR-0025).
        const double NowSim = Frame.ThermalSeconds;
        const bool   bHavePrev = (Memory.PreviousTemperature.Num() == PixelCount && Memory.PreviousThermalSeconds >= 0.0 && NowSim > Memory.PreviousThermalSeconds);
        const float  DtMin = bHavePrev ? (float)((NowSim - Memory.PreviousThermalSeconds) / 60.0) : 0.0f;

        RS::RecycledArrays::TakeInto(P.HeatingRate, PixelCount);
        RS::Thermal::HeatingRatePixels(P.Temperature, Memory.PreviousTemperature, bHavePrev, DtMin, P.HeatingRate);
    }
}

// ============================================================================
// Temperature Statistics
// ============================================================================

void DetectTemperatureRange(const TArray<float>& Temperature, FFrameResult& Result)
{
    float DetectedMin = TNumericLimits<float>::Max();
    float DetectedMax = TNumericLimits<float>::Lowest();

    for (float T : Temperature)
    {
        if (FMath::IsNaN(T)) { continue; }
        DetectedMin = FMath::Min(DetectedMin, T);
        DetectedMax = FMath::Max(DetectedMax, T);
    }

    Result.MinTemperature = DetectedMin;
    Result.MaxTemperature = DetectedMax;
}

/** What ResolveShine works out from the frame's copy: every place, and the two ends. False: no resolved sky. */
bool ResolveSurroundings(const FThermalFrameSettings& Frame, RS::Thermal::Branch::FShineValues& Out)
{
    const RS::Thermal::FSkyTiltTable Tilt = SkyTiltOf(Frame);
    if (!Tilt.IsValid()) { return false; }

    const FThermalRadianceModel Radiance = RadianceModelOf(Frame);
    const RS::Thermal::FSkyDirectionTable Direction = RS::Thermal::BuildSkyDirectionTable(Frame.Env.SkyInbandTotalEmissivityLBL,
        Frame.Env.SkyInbandClearEmissivity, Frame.Env.CloudFractionEffective, Frame.Env.AirTemperature_C);
    Out.Ground = Radiance.EnvEndpoint(Frame.GroundTemperature_C);
    // The two ends: over everything a pixel can reflect, so no place falls outside 0..1. Mostly the zenith and the warmer of
    // the ground and the air; a frozen ground under a warm cloud, or an indoor ceiling, may be an end too.
    float Cold = FMath::Min(Out.Ground, Radiance.EnvEndpoint(Frame.Env.AirTemperature_C));
    float Warm = FMath::Max(Out.Ground, Radiance.EnvEndpoint(Frame.Env.AirTemperature_C));
    auto Fill = [&Radiance, &Frame, &Cold, &Warm](const float* Emissivity, float* Endpoint, int32 Num)
    {
        for (int32 j = 0; j < Num; ++j)
        {
            Endpoint[j] = SkyEndpointOf(Radiance, Frame, Emissivity[j]);
            Cold = FMath::Min(Cold, Endpoint[j]);
            Warm = FMath::Max(Warm, Endpoint[j]);
        }
    };
    Fill(Tilt.WindowEmissivity, Out.SkyByTilt, RS::Thermal::TiltTableEntries);
    Fill(Direction.WindowEmissivity, Out.SkyByDirection, RS::Thermal::SkyDirectionEntries);
    if (!FMath::IsFinite(Cold) || !FMath::IsFinite(Warm) || !(Warm > 0.0f)) { return false; }

    // One temperature all round (an indoor room at its air's): a span of nothing would divide by 0.
    const float Span = FMath::Max(Warm - Cold, 1.0e-6f * Warm);
    auto Place = [Cold, Span](float& Value) { Value = FMath::Clamp((Value - Cold) / Span, 0.0f, 1.0f); };
    Place(Out.Ground);
    for (float& Value : Out.SkyByTilt) { Place(Value); }
    for (float& Value : Out.SkyByDirection) { Place(Value); }
    Out.ReflectedCold = Cold;
    Out.ReflectedWarm = Cold + Span;
    return true;
}
}

bool RS::Thermal::ResolveShine(FThermalFrameSettings& Frame, float Strength, Branch::FShineValues& Out)
{
    Frame.ShineStrength = Frame.ReflectedCold = Frame.ReflectedWarm = 0.0f;
    Frame.ReflectedKnee = 1.0f;
    if (!FMath::IsFinite(Strength) || !(Strength > 0.0f)) { Out.Strength = 0.0f; return true; }

    // About 0.2 ms of the game thread, so only when something it reads has changed since the last capture.
    const float From[] = { Frame.Env.SkyInbandTotalEmissivityLBL, Frame.Env.SkyInbandClearEmissivity,
        Frame.Env.CloudFractionEffective, Frame.Env.AirTemperature_C, Frame.GroundTemperature_C,
        (float)Frame.SpectralMode, Frame.BandLowMicrons, Frame.BandHighMicrons };
    static_assert(sizeof(From) == sizeof(Out.From));
    if (!(Out.ReflectedWarm > 0.0f) || FMemory::Memcmp(From, Out.From, sizeof(From)) != 0)
    {
        if (!ResolveSurroundings(Frame, Out)) { Out = Branch::FShineValues(); return false; }
        FMemory::Memcpy(Out.From, From, sizeof(From));
    }
    Out.Strength = FMath::Min(Strength, 1.0f);
    Frame.ShineStrength = Out.Strength;
    Frame.ReflectedCold = Out.ReflectedCold;
    Frame.ReflectedWarm = Out.ReflectedWarm;
    Frame.ReflectedKnee = Out.ReflectedKnee;
    return true;
}

// ============================================================================
// Temperature Normalization & Colorization
// ============================================================================

float RS::Thermal::NormalizeValue(float V, float MinV, float MaxV)
{
    const float Range = FMath::Max(MaxV - MinV, (float)KINDA_SMALL_NUMBER);
    return FMath::Clamp((V - MinV) / Range, 0.0f, 1.0f);
}

void RS::Thermal::GetDisplayRange(EThermalDebugChannel Channel, const TArray<float>& Field, const FThermalFrameSettings& Frame,
    float& OutMin, float& OutMax)
{
    switch (Channel)
    {
        // Semantic channels carry their own fixed, physically-meaningful ranges —
        // the Display window (Manual/AGC) applies only to TEMPERATURE channels.
        case EThermalDebugChannel::Emissivity:
        case EThermalDebugChannel::SkyViewFactor:        OutMin = 0.0f;  OutMax = 1.0f;  return;
        case EThermalDebugChannel::ApparentMinusSurface: OutMin = -5.0f; OutMax = 5.0f;  return;   // °C
        case EThermalDebugChannel::HeatingRate:          OutMin = -2.0f; OutMax = 2.0f;  return;   // °C / simulated minute
        case EThermalDebugChannel::MaterialType:                                                   // ADR-0023: categorical id
            OutMin = 0.0f; OutMax = (float)(Frame.NumMaterialTypes + RS::MaterialTypeId::FirstType); return;   // 0..Types+2, not a Display quantity
        case EThermalDebugChannel::SurfaceTemperature:                                             // temperature channels →
        case EThermalDebugChannel::MeasuredTemperature:                                            //   Display leg (rung b):
        case EThermalDebugChannel::ReflectedTemperature:
        case EThermalDebugChannel::ApparentTemperature:                                            //   Manual window or AGC.
        default:                                         break;
    }

    // Plan 2 rung (b): the Display leg resolves the temperature-channel window —
    // Manual returns the static knobs; AGC percentile-clips the actual field.
    FThermalDisplay Display;
    Display.WindowMode = (Frame.DisplayMode == EThermalDisplayMode::AGC)
                             ? FThermalDisplay::EWindowMode::AGC
                             : FThermalDisplay::EWindowMode::Manual;
    Display.ManualMinC        = Frame.Detector.MinDisplayTemp_C;
    Display.ManualMaxC        = Frame.Detector.MaxDisplayTemp_C;
    Display.AGCLowPercentile  = Frame.AGCLowPercentile;
    Display.AGCHighPercentile = Frame.AGCHighPercentile;
    Display.AGCMinSpanC       = Frame.AGCMinSpanC;
    Display.ResolveWindow(Field, OutMin, OutMax);
}

FColor RS::Thermal::ValueToColor(float Value, float MinV, float MaxV, EThermalColorPalette Palette, bool bInvertPolarity)
{
    // NaN / no-data pixels render as black
    if (FMath::IsNaN(Value)) { return FColor(0, 0, 0, 255); }

    float T = NormalizeValue(Value, MinV, MaxV);

    // Plan 2 rung (b): polarity flips the normalized value before the palette, so a
    // single toggle gives white-hot ↔ black-hot for EVERY palette (grayscale, Ironbow,
    // Rainbow). View-only — the raw EXR field is untouched.
    if (bInvertPolarity) { T = 1.0f - T; }

    switch (Palette)
    {
    case EThermalColorPalette::WhiteHot:
    {
        uint8 V = static_cast<uint8>(T * 255.0f);
        return FColor(V, V, V, 255);
    }

    case EThermalColorPalette::BlackHot:
    {
        uint8 V = static_cast<uint8>((1.0f - T) * 255.0f);
        return FColor(V, V, V, 255);
    }

    case EThermalColorPalette::Ironbow:
    {
        float R, G, B;
        if (T < 0.25f)
        {
            float S = T / 0.25f;
            R = 0.0f; G = 0.0f; B = 0.5f + 0.5f * S;
        }
        else if (T < 0.5f)
        {
            float S = (T - 0.25f) / 0.25f;
            R = S; G = 0.0f; B = 1.0f - S;
        }
        else if (T < 0.75f)
        {
            float S = (T - 0.5f) / 0.25f;
            R = 1.0f; G = S; B = 0.0f;
        }
        else
        {
            float S = (T - 0.75f) / 0.25f;
            R = 1.0f; G = 1.0f; B = S;
        }
        return FColor(
            static_cast<uint8>(R * 255.0f),
            static_cast<uint8>(G * 255.0f),
            static_cast<uint8>(B * 255.0f), 255);
    }

    case EThermalColorPalette::Rainbow:
    {
        float Hue = (1.0f - T) * 240.0f;
        return FLinearColor::MakeFromHSV8(
            static_cast<uint8>(Hue / 360.0f * 255.0f), 230, 230).ToFColor(false);
    }

    default:
    {
        uint8 V = static_cast<uint8>(T * 255.0f);
        return FColor(V, V, V, 255);
    }
    }
}

// ============================================================================
// Encodings
// ============================================================================

namespace
{
// ADR-0023: fixed qualitative palette for the categorical material_type channel — a
// continuous ramp would blur adjacent ids, so eyeball it with a discrete LUT (mirrors
// the seg sensor's ClassColorLUT). 0 = background (black), 1 = untyped (grey),
// 2+ = library type (tab10-style, cycled).
FColor MaterialTypeIdToColor(int32 Id)
{
    if (Id <= RS::MaterialTypeId::Background) { return FColor(0, 0, 0, 255); }
    if (Id == RS::MaterialTypeId::Untyped)   { return FColor(128, 128, 128, 255); }
    static const FColor Palette[] = {
        FColor(31, 119, 180, 255),  FColor(255, 127, 14, 255),
        FColor(44, 160, 44, 255),   FColor(214, 39, 40, 255),
        FColor(148, 103, 189, 255), FColor(140, 86, 75, 255),
        FColor(227, 119, 194, 255), FColor(188, 189, 34, 255),
        FColor(23, 190, 207, 255),  FColor(120, 120, 120, 255),
    };
    return Palette[(Id - RS::MaterialTypeId::FirstType) % UE_ARRAY_COUNT(Palette)];
}

/** A raw EXR's pixels: the values as they are, NaN included (standard "no data" for float images). */
FSensorPayloadRef MakeRaw(const TArray<float>& Field)
{
    TArray<FLinearColor> Pixels = RS::RecycledArrays::Take<FLinearColor>(Field.Num());
    const float* Src = Field.GetData();
    FLinearColor* Dst = Pixels.GetData();
    RS::ForEachPixelParallel(Pixels.Num(), [Src, Dst](int32 i)
    {
        const float V = Src[i];
        Dst[i] = FLinearColor(V, V, V, 1.0f);
    });
    return FSensorPayload::MakeHdr(MoveTemp(Pixels));
}

/** An LDR picture whose pixel is ToColor(the pixel's value). */
template <typename ToColorType>
FSensorPayloadRef MakeImage(const TArray<float>& Field, ToColorType ToColor)
{
    TArray<FColor> Pixels = RS::RecycledArrays::Take<FColor>(Field.Num());
    const float* Src = Field.GetData();
    FColor* Dst = Pixels.GetData();
    RS::ForEachPixelParallel(Pixels.Num(), [Src, Dst, ToColor](int32 i) { Dst[i] = ToColor(Src[i]); });
    return FSensorPayload::MakeLdr(MoveTemp(Pixels));
}

FSensorPayloadRef MakeNorm16(const TArray<float>& Field, float MinV, float MaxV)
{
    return MakeImage(Field, [MinV, MaxV](float V)
    {
        if (FMath::IsNaN(V)) { return FColor(0, 0, 0, 255); }
        const uint16 V16 = static_cast<uint16>(RS::Thermal::NormalizeValue(V, MinV, MaxV) * 65535.0f);
        return FColor((V16 >> 8) & 0xFF, V16 & 0xFF, 0, 255);
    });
}

FSensorPayloadRef MakeGrayscale8(const TArray<float>& Field, float MinV, float MaxV)
{
    return MakeImage(Field, [MinV, MaxV](float V)
    {
        if (FMath::IsNaN(V)) { return FColor(0, 0, 0, 255); }
        const uint8 V8 = static_cast<uint8>(RS::Thermal::NormalizeValue(V, MinV, MaxV) * 255.0f);
        return FColor(V8, V8, V8, 255);
    });
}

FSensorPayloadRef MakeColorized(const TArray<float>& Field, float MinV, float MaxV, const FThermalFrameSettings& Frame)
{
    return MakeImage(Field, [MinV, MaxV, Palette = Frame.ColorPalette, bInvert = Frame.bInvertPolarity](float V)
    {
        return RS::Thermal::ValueToColor(V, MinV, MaxV, Palette, bInvert);
    });
}

/** Makes a frame's image records in the order they are asked for. A channel's display window is resolved once (under AGC
 *  that is a full sort of its field), and the pixels of a channel in one encoding are made once: every reader of the same
 *  (channel, encoding) gets the same bytes, because the window and the palette are the frame's. */
class FThermalEncoder
{
public:
    FThermalEncoder(const FThermalFrameSettings& InFrame, const FThermalPicture& InPicture, FIntPoint InRaster,
        FSensorFrameOutput& InOut, RS::Thermal::FStageClock& InStages)
        : Frame(InFrame), Picture(InPicture), Raster(InRaster), Out(InOut), Stages(InStages)
    {
    }

    /** One output's record; none for a channel this frame has no picture of (the material type without an id pass). */
    void Add(const FThermalOutputConfig& Cfg)
    {
        // Raw EXR channels and image (PNG) channels are booked to separate stages.
        const bool bRawExr = (Cfg.OutputType == EThermalOutputType::TemperatureRawEXR);
        const RS::Thermal::FScopedStage ChannelStage(Stages, bRawExr ? EStage::OutRaw : EStage::OutPng);
        if (Picture.Channel(Cfg.DebugChannel).Num() == 0)
        {
            return;
        }

        switch (Cfg.OutputType)
        {
        case EThermalOutputType::TemperatureRawEXR:
            // The quality is read by no EXR writer; 90 is what an HDR emit has always carried.
            Emit(Cfg, TEXT("exr"), FThermalOutputConfig::IsCelsiusChannel(Cfg.DebugChannel)
                ? ESensorPixelEncoding::FloatCelsius : ESensorPixelEncoding::FloatScalar, EImageExportFormat::EXR, 90);
            break;
        case EThermalOutputType::TemperatureNorm16:
            Emit(Cfg, TEXT("png"), ESensorPixelEncoding::Norm16RG, EImageExportFormat::PNG, 0);
            break;
        case EThermalOutputType::Grayscale8:
            Emit(Cfg, TEXT("png"), ESensorPixelEncoding::Gray8, EImageExportFormat::PNG, 0);
            break;
        case EThermalOutputType::Colorized:
            Emit(Cfg, Cfg.GetExtension(), ESensorPixelEncoding::Bgra8FalseColor, Cfg.ImageFormat, Cfg.Quality);
            break;
        }
    }

    /** The live view's pixels: the clean apparent temperature in the Manual window, whatever the display mode says. */
    FSensorPayloadRef LiveView()
    {
        const float MinV = Frame.Detector.MinDisplayTemp_C;
        const float MaxV = Frame.Detector.MaxDisplayTemp_C;
        const FImage* Made = Images.Find({ EThermalDebugChannel::ApparentTemperature, EThermalOutputType::Colorized });
        if (Made)
        {
            const FWindow& Window = WindowOf(EThermalDebugChannel::ApparentTemperature);
            if (Window.Key == MinV && Window.Value == MaxV)
            {
                return Made->ToSharedRef();
            }
        }
        return MakeColorized(Picture.Temperature, MinV, MaxV, Frame);
    }

private:
    using FImage = TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe>;
    using FWindow = TPair<float, float>;

    /** The channel's display window, resolved at its first reader. */
    const FWindow& WindowOf(EThermalDebugChannel Channel)
    {
        if (const FWindow* Known = Windows.Find(Channel)) { return *Known; }
        FWindow Window(0.0f, 1.0f);
        RS::Thermal::GetDisplayRange(Channel, Picture.Channel(Channel), Frame, Window.Key, Window.Value);
        return Windows.Add(Channel, Window);
    }

    /** The channel's pixels in one encoding, made at the first output that needs them. The display window is read only by
     *  the 8/16-bit and colorized encodings; a raw EXR writes the field as it is, so none is resolved for one. */
    FSensorPayloadRef ImageOf(EThermalDebugChannel Channel, EThermalOutputType Type)
    {
        if (const FImage* Known = Images.Find({ Channel, Type })) { return Known->ToSharedRef(); }
        const TArray<float>& Field = Picture.Channel(Channel);
        FImage Image;
        if (Type == EThermalOutputType::TemperatureRawEXR)
        {
            Image = MakeRaw(Field);
        }
        else
        {
            const FWindow Window = WindowOf(Channel);
            if (Type == EThermalOutputType::TemperatureNorm16)
            {
                Image = MakeNorm16(Field, Window.Key, Window.Value);
            }
            else if (Type == EThermalOutputType::Grayscale8)
            {
                Image = MakeGrayscale8(Field, Window.Key, Window.Value);
            }
            else if (Channel == EThermalDebugChannel::MaterialType)
            {
                // ADR-0023: the material_type channel is categorical — colorize it with the discrete
                // qualitative LUT; every other channel keeps the continuous ValueToColor ramp.
                Image = MakeImage(Field, [](float Id) { return MaterialTypeIdToColor(FMath::RoundToInt(Id)); });
            }
            else
            {
                Image = MakeColorized(Field, Window.Key, Window.Value, Frame);
            }
        }
        return Images.Add({ Channel, Type }, Image).ToSharedRef();
    }

    void Emit(const FThermalOutputConfig& Cfg, const FString& Extension, ESensorPixelEncoding Encoding,
        EImageExportFormat Format, int32 Quality)
    {
        FSensorFrameRecord& Record = Out.Records.Emplace_GetRef(ImageOf(Cfg.DebugChannel, Cfg.OutputType));
        Record.Channel = Cfg.Subfolder;
        Record.Extension = Extension;
        Record.Encoding = Encoding;
        Record.Format = Format;
        Record.Quality = Quality;
        Record.Raster = Raster;
        Record.Camera = Out.Timing.CameraIntrinsics;
    }

    const FThermalFrameSettings& Frame;
    const FThermalPicture& Picture;
    const FIntPoint Raster;
    FSensorFrameOutput& Out;
    RS::Thermal::FStageClock& Stages;
    TMap<EThermalDebugChannel, FWindow> Windows;
    TMap<TPair<EThermalDebugChannel, EThermalOutputType>, FImage> Images;
};

/** The frame's records, in order: its outputs, then with bExportAllDebugChannels every debug channel. */
void AddOutputs(const FThermalFrameSettings& Frame, FThermalEncoder& Encoder)
{
    for (const FThermalOutputConfig& OutputConfig : Frame.Outputs)
    {
        if (OutputConfig.IsValid()) { Encoder.Add(OutputConfig); }
    }

    // M3.10.7: one-shot dump of every debug channel (default off — pure extra I/O; the
    // channels are computed every frame regardless). Writes EXR (raw °C / unitless float)
    // *and* a sibling colorized PNG, mirroring the `raw/` + `raw_colorized/` pattern so test
    // scripts can read precise per-pixel values while authors keep the visualization.
    if (!Frame.bExportAllDebugChannels)
    {
        return;
    }
    constexpr EThermalDebugChannel AllDebugChannels[] = {
        EThermalDebugChannel::SurfaceTemperature,
        EThermalDebugChannel::Emissivity,
        EThermalDebugChannel::SkyViewFactor,
        EThermalDebugChannel::ApparentMinusSurface,
        EThermalDebugChannel::HeatingRate,
        EThermalDebugChannel::MeasuredTemperature,   // Plan 2 Slice 2 — measured_temp
        EThermalDebugChannel::MaterialType,          // ADR-0023 — material_type (categorical GT mask)
        EThermalDebugChannel::ReflectedTemperature,  // ADR-0060 — reflected_env_temp, while surfaces mirror
    };
    for (EThermalDebugChannel Ch : AllDebugChannels)
    {
        if (!InDebugDump(Frame, Ch)) { continue; }
        const FString DebugSub = FString::Printf(TEXT("debug_%s"), *FThermalOutputConfig::GetDebugChannelLabel(Ch));

        // EXR: raw float field, deterministic, what test.py asserts against.
        FThermalOutputConfig ExrCfg(true, DebugSub, EThermalOutputType::TemperatureRawEXR);
        ExrCfg.DebugChannel = Ch;
        Encoder.Add(ExrCfg);

        // Colorized PNG sibling: matches the `raw/` ↔ `raw_colorized/` convention.
        FThermalOutputConfig PngCfg(true, DebugSub + TEXT("_colorized"), EThermalOutputType::Colorized);
        PngCfg.DebugChannel = Ch;
        Encoder.Add(PngCfg);
    }
}
}

// ============================================================================
// The frame
// ============================================================================

// Every thermal output is an image record (RS ADR-0040) the base's delivery emits, in the order they are added here: the
// sinks the frame was captured under take it, and the "files" sink writes the file. Nothing here writes a file.
FSensorFrameOutput RS::Thermal::ComputeFrame(FFrameInput&& In)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_ComputeThermalFrame);
    FFrameMemory& Memory = *In.Memory;
    const TSharedRef<FFrameResult, ESPMode::ThreadSafe> Result = MakeShared<FFrameResult, ESPMode::ThreadSafe>();
    FSensorFrameOutput Out;
    Out.Timing = MoveTemp(In.Timing);
    Out.Extension = Result;

    // NOTE: the raster of the landed pixels, not the camera's nor the sensor's: ImageWidth and ImageHeight written
    // directly on a running sensor change the camera and leave the render target as it was, and a walk over the camera's
    // size would read past the pixels.
    const FIntPoint Raster(In.Pixels.Width, In.Pixels.Height);

    FThermalPicture Picture;
    bool bDecoded = false;
    {
        RS_THERMAL_STAGE_SCOPE(Result->Stages, Decode);
        bDecoded = DecodeFrame(In, Picture, Memory);
    }
    Result->Settings = MoveTemp(In.Settings);
    const FThermalFrameSettings& Frame = Result->Settings;
    if (!bDecoded)
    {
        return Out;   // cannot happen: the gather handed over only a whole HDR frame
    }

    {
        RS_THERMAL_STAGE_SCOPE(Result->Stages, TempField);
        ComputeTemperatureField(Frame, Raster, Picture, Memory, Result->SkyTilt);
    }
    {
        RS_THERMAL_STAGE_SCOPE(Result->Stages, Range);
        DetectTemperatureRange(Picture.Temperature, *Result);
        for (const bool bBackground : Memory.Background) { Result->BackgroundPixels += bBackground ? 1 : 0; }
    }

    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Thermal_ExportOutputs);
        FThermalEncoder Encoder(Frame, Picture, Raster, Out, Result->Stages);
        AddOutputs(Frame, Encoder);
        if (In.bVisualize)
        {
            RS_THERMAL_STAGE_SCOPE(Result->Stages, Visualization);
            Out.Visualization = Encoder.LiveView();
        }
    }

    // This frame is the next one's "previous" (the heating rate).
    RS::RecycledArrays::Give(MoveTemp(Memory.PreviousTemperature));
    Memory.PreviousTemperature = MoveTemp(Picture.Temperature);
    Memory.PreviousThermalSeconds = Frame.ThermalSeconds;
    return Out;
}
