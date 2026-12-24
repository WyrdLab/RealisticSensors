#include "CameraSensors/DepthSensor.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "Core/PixelParallel.h"    // RS::ForEachPixelParallel
#include "Core/PixelProcessingUtils.h"
#include "Core/RecycledArrays.h"   // RS::RecycledArrays: the frame's whole-picture arrays
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "Dom/JsonObject.h"

// ============================================================================
// Construction
// ============================================================================

UDepthSensor::UDepthSensor()
{
    ApplyRecommendedDefaults();
}

// ============================================================================
// Recommended Defaults
// ============================================================================

void UDepthSensor::ApplyRecommendedDefaults()
{
    Super::ApplyRecommendedDefaults();

    // Depth sensor requires SceneColorSceneDepth for combined RGB+Depth capture
    CaptureSource = ESceneCaptureSource::SCS_SceneColorSceneDepth;

    Outputs.Empty();
    Outputs.Add(FDepthSensorOutputConfig(true, TEXT("raw"), EDepthSensorOutputType::DepthRawEXR));
    Outputs.Add(FDepthSensorOutputConfig(true, TEXT("raw_colorized"), EDepthSensorOutputType::DepthColorized));
    Outputs.Add(FDepthSensorOutputConfig(true, TEXT("rgb"), EDepthSensorOutputType::RGB));
}

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void UDepthSensor::InitializeSensor()
{
    if (!IsInitialized())
    {
        // NOTE: a new object, not a write into the old one: only the computings touch that.
        RangeMemory = MakeShared<FDepthRangeMemory, ESPMode::ThreadSafe>(FDepthRangeMemory{ LastDetectedMinDepth, LastDetectedMaxDepth });
    }
    Super::InitializeSensor();
}

void UDepthSensor::OnRecordingSessionStarted()
{
    // NOTE: the frames gathered before the session are delivered BEFORE the Error is re-armed (Super flushes too, but
    // after): one of them with a range that is not usable would else use up this session's Error.
    // Test: RealisticSensors.Depth.OnWorker.RangeErrorOncePerSession.
    FlushFrameWorker();
    bReportedDegenerateRange = false;   // each session says it once
    Super::OnRecordingSessionStarted();
}

bool UDepthSensor::IsDepthRangeUsable(const FDepthConfig& Range)
{
    // NOTE: checked for each frame, not at init (testbed 2.1i review): an init check missed every range
    // set after the first InitializeSensor. The fields' ClampMin bounds each field alone, in the
    // editor only. Skipped, not repaired: a guessed range would be plausible output from a wrong
    // setting; the raw outputs do not use the range and still write.
    return FMath::IsFinite(Range.MinDepth) && FMath::IsFinite(Range.MaxDepth) && Range.MinDepth < Range.MaxDepth;
}

void UDepthSensor::RecordFrameSettings(int64 Frame)
{
    Super::RecordFrameSettings(Frame);
    FDepthFrameSettings& Settings = CapturedFrames.Capture(Frame);
    Settings.Outputs = Outputs;
    Settings.Config = Config;
    Settings.RGBExposure = RGBExposure;
}

void UDepthSensor::ReleaseFrameSettings(int64 Frame)
{
    FDepthFrameSettings Released;
    CapturedFrames.Take(Frame, Released);
    Super::ReleaseFrameSettings(Frame);
}

void UDepthSensor::TeardownSensor()
{
    // The frames still in the worker first (as at a session start), then the Error is re-armed.
    FlushFrameWorker();
    bReportedDegenerateRange = false;   // the next initialization says it again
    CapturedFrames.Empty();   // the readback queues go with Super's teardown: no frame is left to export

    Super::TeardownSensor();
}

// ============================================================================
// Gather (game thread)
// ============================================================================

bool UDepthSensor::GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute)
{
    // What the frame was captured with (RecordFrameSettings). A frame with no copy is not exported, as one with no
    // base copy: written with the settings now, it could take another frame's channels, range or exposure.
    FDepthFrameInput In;
    if (!CapturedFrames.Take(Frame.Frame, In.Settings))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DepthSensor %s: frame %lld has no capture-time Outputs, Config and RGBExposure; not exported"),
            *GetSensorName(), Frame.Frame);
        return false;   // lost, not exported (RealisticSensors.Depth.OnWorker.NoCopyIsLost)
    }

    // NOTE: the poll issues render commands, so it stays on the game thread; it hands the landed bytes over
    // unconverted, and the worker widens them (ComputeFrame).
    bool bHaveData = false;
    if (IsAsyncReadbackEnabled())
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_PollReadback);
        bHaveData = PollAsyncRawFrameForFrame(Frame.Frame, In.Pixels, In.Timing);
    }
    if (bHaveData && !In.Pixels.IsHDR())
    {
        // The depth is in a float picture's alpha: an 8-bit CaptureSource has none. The converting poll refused such
        // a payload (its size is the other kind's), so the frame counts as one that did not land.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("DepthSensor %s: frame %lld came back as LDR pixels, which hold no depth - not delivered"),
            *GetSensorName(), Frame.Frame);
        bHaveData = false;
    }
    if (!bHaveData)
    {
        return true;   // nothing landed for it: counted as exported, as it always was
    }

    In.Raster = GetFrameRaster(In.Timing);
    // NOTE: the live view (the switch and the target as they are now), read here on the game thread: it decides
    // only whether the computing makes the live view's pixels, never what the images hold.
    In.bVisualize = bEnableVisualizationRT && VisualizationRT;
    In.RangeMemory = RangeMemory;
    OutCompute = [In = MoveTemp(In)]() mutable { return ComputeFrame(MoveTemp(In)); };
    return true;
}

// ============================================================================
// Delivery (game thread, a capture later)
// ============================================================================

void UDepthSensor::DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles)
{
    DeliveringResult = static_cast<const FDepthFrameResult*>(Output.Extension.Get());
    Super::DeliverFrameMetadata(Output, MoveTemp(OutputFiles));
    DeliveringResult = nullptr;
}

void UDepthSensor::OnFrameDelivered(const FSensorFrameOutput& Output)
{
    const FDepthFrameResult* Result = static_cast<const FDepthFrameResult*>(Output.Extension.Get());
    checkf(Result, TEXT("UDepthSensor: a delivered frame without its result"));
    LastDetectedMinDepth = Result->DetectedMinDepth;
    LastDetectedMaxDepth = Result->DetectedMaxDepth;
    FramesExported++;

    if (Result->bRangeNotUsable && !bReportedDegenerateRange)
    {
        bReportedDegenerateRange = true;
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DepthSensor '%s': Config.MinDepth = %g and Config.MaxDepth = %g are not a depth range (both finite, ")
            TEXT("MinDepth below MaxDepth): its normalized outputs (16-bit, 8-bit and colorized PNG, the visualization) ")
            TEXT("are skipped; the raw outputs are still written. Said once per session."),
            *GetSensorName(), Result->ConfigMinDepth, Result->ConfigMaxDepth);
    }
}

// ============================================================================
// Metadata
// ============================================================================

void UDepthSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    // Depth configuration
    TSharedPtr<FJsonObject> DepthConfigObj = MakeShared<FJsonObject>();
    DepthConfigObj->SetNumberField(TEXT("min_depth"), Config.MinDepth);
    DepthConfigObj->SetNumberField(TEXT("max_depth"), Config.MaxDepth);
    DepthConfigObj->SetStringField(TEXT("scale_mode"), UEnum::GetValueAsString(Config.ScaleMode));
    Builder.AddCustomObject(TEXT("depth_config"), DepthConfigObj);

    // RGB exposure
    Builder.AddCustomField(TEXT("rgb_exposure"), RGBExposure);

    // Unified outputs
    TArray<TSharedPtr<FJsonValue>> OutputsArray;
    for (const FDepthSensorOutputConfig& OutputConfig : Outputs)
    {
        TSharedPtr<FJsonObject> OutputObj = MakeShared<FJsonObject>();
        OutputObj->SetBoolField(TEXT("enabled"), OutputConfig.bEnabled);
        OutputObj->SetStringField(TEXT("subfolder"), OutputConfig.Subfolder);
        OutputObj->SetStringField(TEXT("output_type"), UEnum::GetValueAsString(OutputConfig.OutputType));

        if (OutputConfig.IsRGBOutput())
        {
            OutputObj->SetStringField(TEXT("format"), UEnum::GetValueAsString(OutputConfig.RGBFormat));
            if (OutputConfig.RGBFormat == EImageExportFormat::JPG)
            {
                OutputObj->SetNumberField(TEXT("quality"), OutputConfig.Quality);
            }
        }

        OutputsArray.Add(MakeShared<FJsonValueObject>(OutputObj));
    }
    Builder.GetJsonObject()->SetArrayField(TEXT("outputs"), OutputsArray);

    // Visualization configuration
    TSharedPtr<FJsonObject> VisualizationConfig = MakeShared<FJsonObject>();
    VisualizationConfig->SetBoolField(TEXT("realtime_rt_enabled"), bEnableVisualizationRT);

    TArray<TSharedPtr<FJsonValue>> NearColorArray;
    NearColorArray.Add(MakeShared<FJsonValueNumber>(Config.NearColor.R));
    NearColorArray.Add(MakeShared<FJsonValueNumber>(Config.NearColor.G));
    NearColorArray.Add(MakeShared<FJsonValueNumber>(Config.NearColor.B));
    VisualizationConfig->SetArrayField(TEXT("near_color_rgb"), NearColorArray);

    TArray<TSharedPtr<FJsonValue>> FarColorArray;
    FarColorArray.Add(MakeShared<FJsonValueNumber>(Config.FarColor.R));
    FarColorArray.Add(MakeShared<FJsonValueNumber>(Config.FarColor.G));
    FarColorArray.Add(MakeShared<FJsonValueNumber>(Config.FarColor.B));
    VisualizationConfig->SetArrayField(TEXT("far_color_rgb"), FarColorArray);

    Builder.AddCustomObject(TEXT("visualization_config"), VisualizationConfig);

    // Output subfolders summary
    TArray<FString> Subfolders = SensorOutputHelpers::GetOutputSubfolders(
        Outputs,
        CommonSettings.bExportFrameMetadata ? CommonSettings.MetadataSubfolder : FString());
    Builder.AddCustomArray(TEXT("output_subfolders"), Subfolders);
}

void UDepthSensor::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    // The frame's own result, never LastDetectedMinDepth / LastDetectedMaxDepth (the last DELIVERED frame's).
    checkf(DeliveringResult, TEXT("UDepthSensor::PopulateFrameMetadata outside a frame's delivery"));

    Super::PopulateFrameMetadata(TimingInfo, Builder);

    TSharedPtr<FJsonObject> DepthStats = MakeShared<FJsonObject>();
    DepthStats->SetNumberField(TEXT("detected_min_depth"), DeliveringResult->DetectedMinDepth);
    DepthStats->SetNumberField(TEXT("detected_max_depth"), DeliveringResult->DetectedMaxDepth);
    Builder.AddCustomObject(TEXT("depth_stats"), DepthStats);
}

// ============================================================================
// Computing (frame worker)
// ============================================================================

// Each makes one output's pixels, as a payload its record and the live view can share. Every pixel is a function of its
// own input pixel, so the parallel ranges give the serial loop's bytes (RS::ForEachPixelParallel's NOTE).
namespace DepthFrameImages
{
    /** Scene colour times the exposure, linear; an exposure of 0 or less leaves it unscaled. */
    static FSensorPayloadRef MakeSceneColor(const TArray<FLinearColor>& ScenePixels, float Exposure)
    {
        TArray<FLinearColor> Pixels = RS::RecycledArrays::Take<FLinearColor>(ScenePixels.Num());
        const FLinearColor* Src = ScenePixels.GetData();
        FLinearColor* Dst = Pixels.GetData();
        const float EffectiveExposure = (Exposure > 0.0f) ? Exposure : 1.0f;
        RS::ForEachPixelParallel(Pixels.Num(), [Src, Dst, EffectiveExposure](int32 i)
        {
            // The depth in the readback's alpha is replaced by 1.
            Dst[i] = FLinearColor(
                Src[i].R * EffectiveExposure,
                Src[i].G * EffectiveExposure,
                Src[i].B * EffectiveExposure,
                1.0f);
        });
        return FSensorPayload::MakeHdr(MoveTemp(Pixels));
    }

    static FSensorPayloadRef MakeToneMapped(const TArray<FLinearColor>& ScenePixels, float Exposure)
    {
        // The central tonemap (an exposure of 0 or less triggers auto-exposure).
        TArray<FColor> Pixels;
        FPixelProcessingUtils::ExtractRGBFromHDR(ScenePixels, Pixels, Exposure);
        return FSensorPayload::MakeLdr(MoveTemp(Pixels));
    }

    static FSensorPayloadRef MakeRawDepth(const TArray<float>& Depth)
    {
        TArray<FLinearColor> Pixels = RS::RecycledArrays::Take<FLinearColor>(Depth.Num());
        const float* Src = Depth.GetData();
        FLinearColor* Dst = Pixels.GetData();
        RS::ForEachPixelParallel(Pixels.Num(), [Src, Dst](int32 i)
        {
            const float D = Src[i];
            Dst[i] = FLinearColor(D, D, D, 1.0f);
        });
        return FSensorPayload::MakeHdr(MoveTemp(Pixels));
    }

    /** An LDR picture whose pixel is ToColor(the pixel's depth normalized by Config to 0..1). */
    template <typename ToColorType>
    static FSensorPayloadRef MakeNormalized(const TArray<float>& Depth, const FDepthConfig& Config, ToColorType ToColor)
    {
        TArray<FColor> Pixels = RS::RecycledArrays::Take<FColor>(Depth.Num());
        const FDepthNormalizer Normalizer(Config);
        const float* Src = Depth.GetData();
        FColor* Dst = Pixels.GetData();
        RS::ForEachPixelParallel(Pixels.Num(), [Src, Dst, Normalizer, ToColor](int32 i)
        {
            Dst[i] = ToColor(Normalizer.Normalize(Src[i]));
        });
        return FSensorPayload::MakeLdr(MoveTemp(Pixels));
    }

    static FSensorPayloadRef MakeNormalized16(const TArray<float>& Depth, const FDepthConfig& Config)
    {
        return MakeNormalized(Depth, Config, [](float T)
        {
            const uint16 Value16 = static_cast<uint16>(T * 65535.0f);
            const uint8 High = (Value16 >> 8) & 0xFF;
            const uint8 Low = Value16 & 0xFF;
            return FColor(High, Low, 0, 255);
        });
    }

    static FSensorPayloadRef MakeNormalized8(const TArray<float>& Depth, const FDepthConfig& Config)
    {
        return MakeNormalized(Depth, Config, [](float T)
        {
            const uint8 Value8 = static_cast<uint8>(T * 255.0f);
            return FColor(Value8, Value8, Value8, 255);
        });
    }

    static FSensorPayloadRef MakeColorized(const TArray<float>& Depth, const FDepthConfig& Config)
    {
        const FColor Near = Config.NearColor;
        const FColor Far = Config.FarColor;
        return MakeNormalized(Depth, Config, [Near, Far](float T)
        {
            return FColor(
                static_cast<uint8>(FMath::Lerp(static_cast<float>(Near.R), static_cast<float>(Far.R), T)),
                static_cast<uint8>(FMath::Lerp(static_cast<float>(Near.G), static_cast<float>(Far.G), T)),
                static_cast<uint8>(FMath::Lerp(static_cast<float>(Near.B), static_cast<float>(Far.B), T)),
                255);
        });
    }

    /** The nearest and farthest depth between 0 and 1e6 cm into Memory; a frame with fewer than two distinct ones
     *  leaves what an earlier frame put there. */
    static void DetectDepthRange(const TArray<float>& Depth, FDepthRangeMemory& Memory)
    {
        // NOTE: one serial walk, a shared pair of accumulators (what ForEachPixelParallel must not be given). A NaN
        // fails both comparisons, so it never reaches Min or Max.
        float DetectedMin = TNumericLimits<float>::Max();
        float DetectedMax = TNumericLimits<float>::Lowest();
        for (const float D : Depth)
        {
            if (D > 0.0f && D < 1000000.0f)
            {
                DetectedMin = FMath::Min(DetectedMin, D);
                DetectedMax = FMath::Max(DetectedMax, D);
            }
        }
        if (DetectedMin < DetectedMax)
        {
            Memory.MinDepth = DetectedMin;
            Memory.MaxDepth = DetectedMax;
        }
    }
}

// Every depth output is an image record (RS ADR-0040 step 2) the base's delivery emits, in the order of the frame's
// Outputs: the sinks the frame was captured under take it, and the "files" sink writes the file: an output's Subfolder
// is its record's channel. Nothing here writes a file. Test: RealisticSensors.Sink.RecordsFromDepthFrame.
FSensorFrameOutput UDepthSensor::ComputeFrame(FDepthFrameInput&& In)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_ComputeDepthFrame);
    const FDepthConfig& Range = In.Settings.Config;
    const float Exposure = In.Settings.RGBExposure;

    TArray<FLinearColor> ScenePixels;   // scene colour in RGB, depth (cm) in alpha
    TArray<float> Depth;
    const RS::RecycledArrays::TGiveOnExit<FLinearColor> GiveScenePixels{ &ScenePixels };
    const RS::RecycledArrays::TGiveOnExit<float> GiveDepth{ &Depth };
    // The conversion cannot fail: the gather handed over only a whole HDR frame.
    const bool bConverted = FSensorAsyncReadback::ConvertToLinear(In.Pixels, ScenePixels);
    if (bConverted)
    {
        FPixelProcessingUtils::ExtractDepthFromAlpha(ScenePixels, Depth);
        DepthFrameImages::DetectDepthRange(Depth, *In.RangeMemory);
    }

    FSensorFrameOutput Out;
    Out.Timing = MoveTemp(In.Timing);
    const TSharedRef<FDepthFrameResult, ESPMode::ThreadSafe> Result = MakeShared<FDepthFrameResult, ESPMode::ThreadSafe>();
    Result->DetectedMinDepth = In.RangeMemory->MinDepth;
    Result->DetectedMaxDepth = In.RangeMemory->MaxDepth;
    Result->ConfigMinDepth = Range.MinDepth;
    Result->ConfigMaxDepth = Range.MaxDepth;
    Out.Extension = Result;
    if (!bConverted)
    {
        return Out;
    }

    // Each picture is made once, by the first output (or the live view) that needs it, and shared by the others.
    using FSharedImage = TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe>;
    FSharedImage SceneColor, ToneMapped, RawDepth, Normalized16, Normalized8, Colorized;
    auto Once = [](FSharedImage& Image, auto&& Make) -> FSensorPayloadRef
    {
        if (!Image.IsValid()) { Image = Make(); }
        return Image.ToSharedRef();
    };
    auto MakeColorized = [&Depth, &Range]() { return DepthFrameImages::MakeColorized(Depth, Range); };
    auto AddImage = [&Out, &In](const FString& Channel, FSensorPayloadRef Payload, const FString& Extension,
        ESensorPixelEncoding Encoding, EImageExportFormat Format, int32 Quality)
    {
        FSensorFrameRecord& Image = Out.Records.Emplace_GetRef(MoveTemp(Payload));
        Image.Channel = Channel;
        Image.Extension = Extension;
        Image.Encoding = Encoding;
        Image.Format = Format;
        Image.Quality = Quality;
        Image.Raster = In.Raster;
        Image.Camera = Out.Timing.CameraIntrinsics;
    };
    constexpr int32 ExrQuality = 90;   // read by no EXR writer; what an HDR emit has always carried

    const bool bRangeUsable = IsDepthRangeUsable(Range);
    for (const FDepthSensorOutputConfig& Output : In.Settings.Outputs)
    {
        if (!Output.IsValid())
        {
            continue;
        }
        if (Output.OutputType != EDepthSensorOutputType::RGB && Output.OutputType != EDepthSensorOutputType::DepthRawEXR && !bRangeUsable)
        {
            Result->bRangeNotUsable = true;   // the normalized kinds: skipped, and said at the delivery
            continue;
        }

        switch (Output.OutputType)
        {
            case EDepthSensorOutputType::RGB:
                if (Output.RGBFormat == EImageExportFormat::EXR)
                {
                    AddImage(Output.Subfolder, Once(SceneColor, [&]() { return DepthFrameImages::MakeSceneColor(ScenePixels, Exposure); }),
                        TEXT("exr"), ESensorPixelEncoding::FloatRgba, EImageExportFormat::EXR, ExrQuality);
                }
                else
                {
                    AddImage(Output.Subfolder, Once(ToneMapped, [&]() { return DepthFrameImages::MakeToneMapped(ScenePixels, Exposure); }),
                        Output.GetExtension(), ESensorPixelEncoding::Bgra8Color, Output.RGBFormat, Output.Quality);
                }
                break;

            case EDepthSensorOutputType::DepthRawEXR:
                // NOTE: a tag of its own, not FloatScalar: the value is the engine's SceneDepth in
                // centimetres (FPixelProcessingUtils::ExtractDepthFromAlpha), and a sink that publishes a
                // depth image has to know the unit — a ROS depth image is metres by convention.
                AddImage(Output.Subfolder, Once(RawDepth, [&]() { return DepthFrameImages::MakeRawDepth(Depth); }),
                    TEXT("exr"), ESensorPixelEncoding::FloatDepthCm, EImageExportFormat::EXR, ExrQuality);
                break;

            case EDepthSensorOutputType::DepthNormalized16:
                // R = high byte, G = low byte, B = 0: the packing Norm16RG names (thermal's 16-bit PNG is the same).
                AddImage(Output.Subfolder, Once(Normalized16, [&]() { return DepthFrameImages::MakeNormalized16(Depth, Range); }),
                    TEXT("png"), ESensorPixelEncoding::Norm16RG, EImageExportFormat::PNG, 0);
                break;

            case EDepthSensorOutputType::DepthNormalized8:
                AddImage(Output.Subfolder, Once(Normalized8, [&]() { return DepthFrameImages::MakeNormalized8(Depth, Range); }),
                    TEXT("png"), ESensorPixelEncoding::Gray8, EImageExportFormat::PNG, 0);
                break;

            case EDepthSensorOutputType::DepthColorized:
                AddImage(Output.Subfolder, Once(Colorized, MakeColorized),
                    TEXT("png"), ESensorPixelEncoding::Bgra8FalseColor, EImageExportFormat::PNG, 0);
                break;
        }
    }

    if (In.bVisualize)
    {
        if (bRangeUsable)
        {
            Out.Visualization = Once(Colorized, MakeColorized);
        }
        else
        {
            Result->bRangeNotUsable = true;
        }
    }
    return Out;
}
