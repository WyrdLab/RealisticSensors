#include "CameraSensors/DepthSensor.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "Core/PixelProcessingUtils.h"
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

void UDepthSensor::OnRecordingSessionStarted()
{
    bReportedDegenerateRange = false;   // each session says it once
    Super::OnRecordingSessionStarted();
}

bool UDepthSensor::IsDepthRangeUsable()
{
    // NOTE: checked at export, not at init (testbed 2.1i review): an init check missed every range
    // set after the first InitializeSensor. The fields' ClampMin bounds each field alone, in the
    // editor only. Skipped, not repaired: a guessed range would be plausible output from a wrong
    // setting; the raw outputs do not use the range and still write.
    if (FMath::IsFinite(Config.MinDepth) && FMath::IsFinite(Config.MaxDepth) && Config.MinDepth < Config.MaxDepth)
    {
        return true;
    }
    if (!bReportedDegenerateRange)
    {
        bReportedDegenerateRange = true;
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DepthSensor '%s': Config.MinDepth = %g and Config.MaxDepth = %g are not a depth range (both finite, ")
            TEXT("MinDepth below MaxDepth): its normalized outputs (16-bit, 8-bit and colorized PNG, the visualization) ")
            TEXT("are skipped; the raw outputs are still written. Said once per session."),
            *GetSensorName(), Config.MinDepth, Config.MaxDepth);
    }
    return false;
}

// ============================================================================
// UCameraSensorBase Interface
// ============================================================================

bool UDepthSensor::ExportReadbackFrame(const FReadbackFrame& Frame)
{
    bool bHaveData = false;
    FSensorTimingInfo EffectiveTimingInfo = Frame.TimingInfo;

    // Get pixel data via async readback
    if (IsAsyncReadbackEnabled())
    {
        FSensorTimingInfo AsyncTimingInfo;
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Depth_Poll);
        if (PollAsyncPixelsHDRForFrame(Frame.Frame, CachedHDRPixels, AsyncTimingInfo))
        {
            bHaveData = true;
            EffectiveTimingInfo = AsyncTimingInfo;
            CachedTimingInfo = AsyncTimingInfo;
        }
    }

    if (!bHaveData)
    {
        return true;   // nothing landed for it: counted as exported, as it always was
    }

    // Extract depth from alpha channel
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Depth_ExtractDepth);
        FPixelProcessingUtils::ExtractDepthFromAlpha(CachedHDRPixels, CachedDepth);
    }

    // Update depth statistics
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Depth_DetectRange);
        DetectDepthRange();
    }

    // Export all configured outputs
    TArray<FString> OutputFiles;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Depth_ExportOutputs);
        OutputFiles = ExportOutputs(EffectiveTimingInfo);
    }

    // Export per-frame metadata
    ExportFrameMetadata(EffectiveTimingInfo, OutputFiles);

    // Update visualization RT
    if (bEnableVisualizationRT && VisualizationRT && IsDepthRangeUsable())
    {
        TArray<FColor> VisualizationPixels;
        GenerateVisualizationPixels(VisualizationPixels);
        UploadVisualizationPixels(VisualizationPixels);
    }

    FramesExported++;
    return true;
}

void UDepthSensor::TeardownSensor()
{
    bReportedDegenerateRange = false;   // the next initialization says it again
    CachedHDRPixels.Empty();
    CachedDepth.Empty();
    CachedRGB.Empty();

    Super::TeardownSensor();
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
    Super::PopulateFrameMetadata(TimingInfo, Builder);

    TSharedPtr<FJsonObject> DepthStats = MakeShared<FJsonObject>();
    DepthStats->SetNumberField(TEXT("detected_min_depth"), LastDetectedMinDepth);
    DepthStats->SetNumberField(TEXT("detected_max_depth"), LastDetectedMaxDepth);
    Builder.AddCustomObject(TEXT("depth_stats"), DepthStats);
}

// ============================================================================
// Export Processing
// ============================================================================

// Every depth output is an image record emitted through the camera base (RS ADR-0040 step 2): the
// sinks resolved for this sensor take it, and the "files" sink writes the file this sensor used
// to write itself — the same folder (an output's Subfolder is its record's channel), frame name,
// extension, raster and encoder settings, so the same bytes. Nothing here writes a file. The
// returned entries are the files the file sink took, relative to the export folder: the frame's
// output_files. Test: RealisticSensors.Sink.RecordsFromDepthFrame.
TArray<FString> UDepthSensor::ExportOutputs(const FSensorTimingInfo& TimingInfo)
{
    TArray<FString> ExportedPaths;

    for (const FDepthSensorOutputConfig& OutputConfig : Outputs)
    {
        if (!OutputConfig.IsValid())
        {
            continue;
        }

        FString FilePath;

        switch (OutputConfig.OutputType)
        {
            case EDepthSensorOutputType::RGB:
                FilePath = ExportRGB(OutputConfig, TimingInfo);
                break;

            case EDepthSensorOutputType::DepthRawEXR:
                FilePath = ExportDepthRawEXR(OutputConfig.Subfolder, TimingInfo);
                break;

            case EDepthSensorOutputType::DepthNormalized16:
                if (IsDepthRangeUsable()) { FilePath = ExportDepthNormalized16PNG(OutputConfig.Subfolder, TimingInfo); }
                break;

            case EDepthSensorOutputType::DepthNormalized8:
                if (IsDepthRangeUsable()) { FilePath = ExportDepthNormalized8PNG(OutputConfig.Subfolder, TimingInfo); }
                break;

            case EDepthSensorOutputType::DepthColorized:
                if (IsDepthRangeUsable()) { FilePath = ExportDepthColorizedPNG(OutputConfig.Subfolder, TimingInfo); }
                break;
        }

        if (!FilePath.IsEmpty())
        {
            ExportedPaths.Add(FilePath);
        }
    }

    return ExportedPaths;
}

FString UDepthSensor::ExportRGB(const FDepthSensorOutputConfig& OutputConfig, const FSensorTimingInfo& TimingInfo)
{
    if (OutputConfig.RGBFormat == EImageExportFormat::EXR)
    {
        // Export HDR directly (apply exposure if set, otherwise raw)
        TArray<FLinearColor> HDRPixelsCopy;
        HDRPixelsCopy.SetNumUninitialized(CachedHDRPixels.Num());

        float EffectiveExposure = (RGBExposure > 0.0f) ? RGBExposure : 1.0f;
        for (int32 i = 0; i < CachedHDRPixels.Num(); i++)
        {
            const FLinearColor& Src = CachedHDRPixels[i];
            HDRPixelsCopy[i] = FLinearColor(
                Src.R * EffectiveExposure,
                Src.G * EffectiveExposure,
                Src.B * EffectiveExposure,
                1.0f);
        }

        // Linear scene colour (the depth in the readback's alpha is replaced by 1 above).
        return EmitHdrChannel(TimingInfo, OutputConfig.Subfolder, MoveTemp(HDRPixelsCopy), ESensorPixelEncoding::FloatRgba);
    }

    // Tonemap to LDR using central utility (RGBExposure <= 0 triggers auto-exposure)
    TArray<FColor> LDRPixels;
    FPixelProcessingUtils::ExtractRGBFromHDR(CachedHDRPixels, LDRPixels, RGBExposure);

    return EmitImageChannel(TimingInfo, OutputConfig.Subfolder, OutputConfig.GetExtension(), MoveTemp(LDRPixels),
        ESensorPixelEncoding::Bgra8Color, OutputConfig.RGBFormat, OutputConfig.Quality);
}

FString UDepthSensor::ExportDepthRawEXR(const FString& Subfolder, const FSensorTimingInfo& TimingInfo)
{
    TArray<FLinearColor> DepthPixels;
    DepthPixels.SetNumUninitialized(CachedDepth.Num());

    for (int32 i = 0; i < CachedDepth.Num(); i++)
    {
        float D = CachedDepth[i];
        DepthPixels[i] = FLinearColor(D, D, D, 1.0f);
    }

    // NOTE: a tag of its own, not FloatScalar: the value is the engine's SceneDepth in
    // centimetres (FPixelProcessingUtils::ExtractDepthFromAlpha), and a sink that publishes a
    // depth image has to know the unit — a ROS depth image is metres by convention.
    return EmitHdrChannel(TimingInfo, Subfolder, MoveTemp(DepthPixels), ESensorPixelEncoding::FloatDepthCm);
}

FString UDepthSensor::ExportDepthNormalized16PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo)
{
    FDepthNormalizer Normalizer = GetDepthNormalizer();

    TArray<FColor> NormalizedPixels;
    NormalizedPixels.SetNumUninitialized(CachedDepth.Num());

    for (int32 i = 0; i < CachedDepth.Num(); i++)
    {
        float T = Normalizer.Normalize(CachedDepth[i]);
        uint16 Value16 = static_cast<uint16>(T * 65535.0f);
        uint8 High = (Value16 >> 8) & 0xFF;
        uint8 Low = Value16 & 0xFF;
        NormalizedPixels[i] = FColor(High, Low, 0, 255);
    }

    // R = high byte, G = low byte, B = 0: the packing Norm16RG names (thermal's 16-bit PNG is the same).
    return EmitImageChannel(TimingInfo, Subfolder, TEXT("png"), MoveTemp(NormalizedPixels), ESensorPixelEncoding::Norm16RG,
        EImageExportFormat::PNG, 0);
}

FString UDepthSensor::ExportDepthNormalized8PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo)
{
    FDepthNormalizer Normalizer = GetDepthNormalizer();

    TArray<FColor> NormalizedPixels;
    NormalizedPixels.SetNumUninitialized(CachedDepth.Num());

    for (int32 i = 0; i < CachedDepth.Num(); i++)
    {
        float T = Normalizer.Normalize(CachedDepth[i]);
        uint8 Value8 = static_cast<uint8>(T * 255.0f);
        NormalizedPixels[i] = FColor(Value8, Value8, Value8, 255);
    }

    return EmitImageChannel(TimingInfo, Subfolder, TEXT("png"), MoveTemp(NormalizedPixels), ESensorPixelEncoding::Gray8,
        EImageExportFormat::PNG, 0);
}

FString UDepthSensor::ExportDepthColorizedPNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo)
{
    TArray<FColor> ColorizedPixels;
    GenerateVisualizationPixels(ColorizedPixels);

    if (ColorizedPixels.Num() == 0)
    {
        return FString();
    }

    return EmitImageChannel(TimingInfo, Subfolder, TEXT("png"), MoveTemp(ColorizedPixels), ESensorPixelEncoding::Bgra8FalseColor,
        EImageExportFormat::PNG, 0);
}

// ============================================================================
// Visualization
// ============================================================================

void UDepthSensor::GenerateVisualizationPixels(TArray<FColor>& OutPixels)
{
    if (CachedDepth.Num() == 0)
    {
        return;
    }

    FDepthNormalizer Normalizer = GetDepthNormalizer();

    OutPixels.SetNumUninitialized(CachedDepth.Num());

    for (int32 i = 0; i < CachedDepth.Num(); i++)
    {
        float T = Normalizer.Normalize(CachedDepth[i]);

        OutPixels[i] = FColor(
            static_cast<uint8>(FMath::Lerp(static_cast<float>(Config.NearColor.R), static_cast<float>(Config.FarColor.R), T)),
            static_cast<uint8>(FMath::Lerp(static_cast<float>(Config.NearColor.G), static_cast<float>(Config.FarColor.G), T)),
            static_cast<uint8>(FMath::Lerp(static_cast<float>(Config.NearColor.B), static_cast<float>(Config.FarColor.B), T)),
            255);
    }
}

// ============================================================================
// Depth Statistics
// ============================================================================

void UDepthSensor::DetectDepthRange()
{
    if (CachedDepth.Num() == 0)
    {
        return;
    }

    float DetectedMin = TNumericLimits<float>::Max();
    float DetectedMax = TNumericLimits<float>::Lowest();

    for (float D : CachedDepth)
    {
        if (D > 0.0f && D < 1000000.0f)
        {
            DetectedMin = FMath::Min(DetectedMin, D);
            DetectedMax = FMath::Max(DetectedMax, D);
        }
    }

    if (DetectedMin < DetectedMax)
    {
        LastDetectedMinDepth = DetectedMin;
        LastDetectedMaxDepth = DetectedMax;
    }
}
