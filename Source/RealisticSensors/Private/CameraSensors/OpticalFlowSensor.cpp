#include "CameraSensors/OpticalFlowSensor.h"
#include "Core/SensorOutput.h"
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "UObject/ConstructorHelpers.h"
#include "Dom/JsonObject.h"

// ============================================================================
// Construction
// ============================================================================

UOpticalFlowSensor::UOpticalFlowSensor()
{
    ApplyRecommendedDefaults();

    static ConstructorHelpers::FObjectFinder<UMaterialInterface> DefaultMaterial(
        TEXT("/RealisticSensors/Materials/MI_OpticalFlow.MI_OpticalFlow"));
    if (DefaultMaterial.Succeeded())
    {
        FlowMaterial = DefaultMaterial.Object;
    }
}

// ============================================================================
// Recommended Defaults
// ============================================================================

void UOpticalFlowSensor::ApplyRecommendedDefaults()
{
    Super::ApplyRecommendedDefaults();

    // HDR capture preserves exact encoded flow values (no gamma/sRGB corruption)
    CaptureSource = ESceneCaptureSource::SCS_FinalColorHDR;

    Outputs.Empty();
    Outputs.Add(FOpticalFlowOutputConfig(true, TEXT("raw"), EOpticalFlowOutputType::FlowRawEXR));
    Outputs.Add(FOpticalFlowOutputConfig(true, TEXT("raw_colorized"), EOpticalFlowOutputType::FlowColorized));
}

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void UOpticalFlowSensor::InitializeSensor()
{
    // NOTE: an initialized sensor is left exactly as it is, as the base leaves it (its early
    // return): InitializeSensor is public, and a caller that cannot tell whether a session has
    // already initialized the sensor may call it again. Taking MaxFlow and making the material again here moved the
    // scale mid-session, while the sensor_config.json on disk — which a redundant call does not
    // rewrite — kept the old limit.
    // Test: RealisticSensors.OpticalFlow.MaxFlow.RedundantInitChangesNothing.
    if (IsInitialized())
    {
        return;
    }

    // NOTE: the MaxFlow of this initialisation is fixed HERE — before Super, which writes
    // sensor_config.json — and the material's scale, the decode and the config all use that one
    // value until the next InitializeSensor. The decode used to read the live Config.MaxFlow
    // while the material kept the scale it got at init: a value changed mid-session silently
    // decoded with the wrong scale.
    bool bUsable = true;
    AppliedMaxFlow = SanitizeMaxFlow(Config.MaxFlow, bUsable);
    if (!bUsable)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("OpticalFlowSensor '%s': Config.MaxFlow = %g is not a positive finite fraction of the image; ")
            TEXT("using the default %g (the property's ClampMin is not applied to a value set over RPC or in code)."),
            *GetSensorName(), Config.MaxFlow, AppliedMaxFlow);
    }

    Super::InitializeSensor();

    ApplyFlowMaterial();
    FramesExported = 0;

    UE_LOG(LogRealisticSensors, Log,
        TEXT("OpticalFlowSensor: Initialized %dx%d HDR, MaxFlow=%.2f"),
        ImageWidth, ImageHeight, AppliedMaxFlow);
}

float UOpticalFlowSensor::SanitizeMaxFlow(float Requested, bool& bOutUsable)
{
    // A scale of zero decodes every pixel to 0, a negative one mirrors the flow, and a NaN or an
    // infinity makes every pixel NaN: none is a flow limit.
    bOutUsable = FMath::IsFinite(Requested) && Requested > 0.0f;
    return bOutUsable ? Requested : FOpticalFlowConfig().MaxFlow;
}

float UOpticalFlowSensor::GetEffectiveMaxFlow() const
{
    if (AppliedMaxFlow > 0.0f)
    {
        return AppliedMaxFlow;
    }
    // Not initialized (a config written before init, a test): what an init now would take.
    bool bUsable = true;
    return SanitizeMaxFlow(Config.MaxFlow, bUsable);
}

void UOpticalFlowSensor::ApplyFlowMaterial()
{
    PostProcessSettings.WeightedBlendables.Array.Empty();

    UMaterialInterface* BaseMaterial = FlowMaterial;
    if (!BaseMaterial)
    {
        BaseMaterial = LoadObject<UMaterialInterface>(nullptr,
            TEXT("/RealisticSensors/Materials/MI_OpticalFlow.MI_OpticalFlow"));
    }

    if (BaseMaterial)
    {
        FlowMID = UMaterialInstanceDynamic::Create(BaseMaterial, this);
        const float MaterialScale = MaterialScaleForMaxFlow(GetEffectiveMaxFlow());
        FlowMID->SetScalarParameterValue(TEXT("MaxFlowScale"), MaterialScale);
        AddPostProcessingMaterial(FlowMID, 1.0f);

        UE_LOG(LogRealisticSensors, Log,
            TEXT("OpticalFlowSensor: Material '%s', MaxFlowScale=%.2f"),
            *BaseMaterial->GetName(), MaterialScale);
    }
    else
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("OpticalFlowSensor: No FlowMaterial assigned and MI_OpticalFlow not found."));
    }
}

void UOpticalFlowSensor::TeardownSensor()
{
    CachedFlowX.Empty();
    CachedFlowY.Empty();
    FlowMID = nullptr;
    AppliedMaxFlow = 0.0f;   // the next InitializeSensor takes Config.MaxFlow again

    Super::TeardownSensor();
}

// ============================================================================
// ExportReadbackFrame
// ============================================================================

FSensorWarmup UOpticalFlowSensor::ComputeWarmup() const
{
    // NOTE: the session's first frame is a warm-up: its flow comes from the velocity buffer,
    // and a velocity is the displacement since the PREVIOUS frame, which frame 0 does not have
    // in this session. Declared 1 by the owner's decision (2026-09-25), and MEASURED 2026-10-05
    // (S12_Radiometry, Manual captures, bUsingLumen = false): with the host moved by the same
    // step before EVERY capture, frame 0 — the sensor's first capture — read zero flow and
    // frames 1..4 read the step (max 7.12 px each; written as 14.24 then, when the sensor wrote
    // twice the displacement). A static scene cannot show it: there,
    // frames 0..5 were the same bytes, all zero. (The removed
    // AsyncWarmupFrames = 4 comment claimed the PP material "needs warmup frames to settle"; the
    // likely mechanism was found on the stencil PP material — its shaders compiled on demand, so
    // the first draw of a fresh process rendered a fallback — and is now closed for every PP
    // material by UCameraSensorBase::AddPostProcessingMaterial (2026-09-26).
    // The warm-up of 1 stays for the missing previous frame, not for the material.)
    FSensorWarmup Warmup;
    Warmup.Frames = 1;
    return Warmup;
}

bool UOpticalFlowSensor::ExportReadbackFrame(const FReadbackFrame& Frame)
{
    bool bHaveData = false;
    FSensorTimingInfo EffectiveTimingInfo = Frame.TimingInfo;

    if (IsAsyncReadbackEnabled())
    {
        TArray<FLinearColor> HDRPixels;
        FSensorTimingInfo AsyncTimingInfo;
        if (PollAsyncPixelsHDRForFrame(Frame.Frame, HDRPixels, AsyncTimingInfo))
        {
            DecodeFlow(HDRPixels);
            bHaveData = true;
            EffectiveTimingInfo = AsyncTimingInfo;
            CachedTimingInfo = AsyncTimingInfo;
        }
    }

    if (!bHaveData)
    {
        return true;   // nothing landed for it: counted as exported, as it always was
    }

    TArray<FString> OutputFiles = ExportOutputs(EffectiveTimingInfo);

    if (bEnableVisualizationRT && VisualizationRT)
    {
        TArray<FColor> VisualizationPixels;
        GenerateVisualizationPixels(VisualizationPixels);
        UploadVisualizationPixels(VisualizationPixels);
    }

    ExportFrameMetadata(EffectiveTimingInfo, OutputFiles);
    FramesExported++;
    return true;
}

// ============================================================================
// Flow Decoding
// ============================================================================

float UOpticalFlowSensor::MaterialScaleForMaxFlow(float MaxFlow)
{
    // The material writes velocity / MaxFlowScale + 0.5, and the engine's velocity spans 2 units
    // across the image: MaxFlow of the image is 2 * MaxFlow of velocity, and that has to land on
    // the end of the encoding, 0.5 from the bias.
    return 4.0f * MaxFlow;
}

void UOpticalFlowSensor::DecodeFlowPixels(const TArray<FLinearColor>& Encoded, int32 Width, int32 Height,
    float MaxFlow, TArray<float>& OutDx, TArray<float>& OutDy)
{
    const int32 NumPixels = Encoded.Num();
    OutDx.SetNumUninitialized(NumPixels);
    OutDy.SetNumUninitialized(NumPixels);

    // THE conversion from what the material wrote to what every output holds (EXR, .flo, the
    // colorized image, max_flow_magnitude_px): flow = (pixel now) - (pixel in the previous frame)
    // of the same scene point, +x right, +y DOWN, in pixels of this image.
    //   encoded  = velocity / MaxFlowScale + 0.5      (M_OpticalFlow; MaxFlowScale = 4 * MaxFlow)
    //   velocity = the engine's screen-space velocity: position now - position in the previous
    //              frame in clip space — x right, y UP, the image 2 units wide and 2 high
    //   dx = velocity.x * Width / 2,  dy = -velocity.y * Height / 2
    // NOTE: the material's output is cut at 0 and not at 1 — a post-process material's emissive
    // goes through max(EmissiveColor, 0) (Ref: UE 5.8 MaterialTemplate.ush GetMaterialEmissive,
    // unless MATERIAL_ALLOW_NEGATIVE_EMISSIVECOLOR), and nothing bounds it above (measured
    // 2026-10-05: a camera rotation past the limit read exactly the limit one way and several
    // times it the other). So the clamp that makes MaxFlow the limit on BOTH sides is this one.
    // DEBT: the flow is FLOORED, with a dead zone. The encoded value lands in an RGBA16f render
    // target (GetRenderTargetFormat for SCS_FinalColorHDR): a half float has a 10-bit mantissa,
    // and the +0.5 bias spends it on the bias — between 0.5 and 1 the next half float is 2^-11
    // away, MaxFlow * image size / 1024 pixels — and a float32 written to a float16 target is
    // rounded toward zero, not to nearest (Ref: Direct3D 11.3 Functional Specification 3.2.2,
    // "Round-to-zero must be used during conversion to another float format"; measured
    // 2026-10-05: every recorded value was the half float just below the pinhole model's, none
    // above). So flow to the right or upward reads the multiple of that step BELOW it, and under
    // one step reads exactly 0; flow to the left or downward reads the multiple of HALF that step
    // beyond it (the halves get finer past half of MaxFlow), so any such motion reads at least
    // half a step. README_OpticalFlow.md "Known limits" has the numbers. The proper version is an
    // encoding with no bias — the positive and the negative part of each axis in channels of
    // their own, so a half float's precision is relative to the flow — and that needs
    // M_OpticalFlow edited (and MaxFlow would then only be the clamp).
    const float HalfMaterialScale = 0.5f * MaterialScaleForMaxFlow(MaxFlow);
    const float PixelsPerEncodedX = HalfMaterialScale * static_cast<float>(Width);
    const float PixelsPerEncodedY = HalfMaterialScale * static_cast<float>(Height);

    // Two comparisons, both false for a NaN: a NaN in the readback stays a NaN in the EXR and the
    // .flo. (FMath::Clamp returns a bound for a NaN, which would write a saturated flow.)
    auto ClampEncoded = [](float Value)
    {
        return Value < 0.0f ? 0.0f : (Value > 1.0f ? 1.0f : Value);
    };

    for (int32 i = 0; i < NumPixels; i++)
    {
        // 0.5 - y, not -(y - 0.5): a pixel at rest is +0.0 in both channels.
        OutDx[i] = (ClampEncoded(Encoded[i].R) - 0.5f) * PixelsPerEncodedX;
        OutDy[i] = (0.5f - ClampEncoded(Encoded[i].G)) * PixelsPerEncodedY;
    }
}

void UOpticalFlowSensor::DecodeFlow(const TArray<FLinearColor>& HDRPixels)
{
    // The MaxFlow whose scale the material was given (InitializeSensor), not the live property.
    DecodeFlowPixels(HDRPixels, ImageWidth, ImageHeight, GetEffectiveMaxFlow(), CachedFlowX, CachedFlowY);

    // The largest FINITE magnitude: a NaN pixel stays NaN in the data files and is left out of
    // the frame's maximum (FMath::Max with a NaN depends on the argument order).
    float MaxMag = 0.0f;
    for (int32 i = 0; i < CachedFlowX.Num(); i++)
    {
        const float Mag = FMath::Sqrt(CachedFlowX[i] * CachedFlowX[i] + CachedFlowY[i] * CachedFlowY[i]);
        if (FMath::IsFinite(Mag) && Mag > MaxMag)
        {
            MaxMag = Mag;
        }
    }

    LastMaxMagnitude = MaxMag;
}

// ============================================================================
// Export
// ============================================================================

// Every output is a record (RS ADR-0040 steps 2 and 4): the raw EXR and the colorized image are
// image records emitted through the camera base, the Middlebury .flo a data record
// (FSensorOutput::EmitFrameData). The sinks resolved for this sensor take them, and the "files"
// sink writes the files this sensor used to write itself — same folder, frame name, extension
// and bytes. Nothing here writes a file. The returned entries are the frame's output_files.
// Test: RealisticSensors.Sink.RecordsFromFlowFrame.
TArray<FString> UOpticalFlowSensor::ExportOutputs(const FSensorTimingInfo& TimingInfo)
{
    TArray<FString> ExportedPaths;

    for (const FOpticalFlowOutputConfig& OutputConfig : Outputs)
    {
        if (!OutputConfig.IsValid())
        {
            continue;
        }

        FString FilePath;

        switch (OutputConfig.OutputType)
        {
            case EOpticalFlowOutputType::FlowRawEXR:
                FilePath = ExportFlowRawEXR(OutputConfig.Subfolder, TimingInfo);
                break;

            case EOpticalFlowOutputType::FlowFLO:
                FilePath = ExportFlowFLO(OutputConfig.Subfolder, TimingInfo);
                break;

            case EOpticalFlowOutputType::FlowColorized:
                FilePath = ExportFlowColorized(OutputConfig, TimingInfo);
                break;
        }

        if (!FilePath.IsEmpty())
        {
            ExportedPaths.Add(FilePath);
        }
    }

    return ExportedPaths;
}

FString UOpticalFlowSensor::ExportFlowRawEXR(const FString& Subfolder, const FSensorTimingInfo& TimingInfo)
{
    // Pack dx into R, dy into G (2-channel float EXR)
    TArray<FLinearColor> FlowPixels;
    FlowPixels.SetNumUninitialized(CachedFlowX.Num());

    for (int32 i = 0; i < CachedFlowX.Num(); i++)
    {
        FlowPixels[i] = FLinearColor(CachedFlowX[i], CachedFlowY[i], 0.0f, 1.0f);
    }

    // NOTE: a tag of its own, not FloatScalar ("one float in R"): the data is TWO floats a pixel,
    // and a sink that re-encodes by tag would drop dy.
    return EmitHdrChannel(TimingInfo, Subfolder, MoveTemp(FlowPixels), ESensorPixelEncoding::FloatFlowPx);
}

FString UOpticalFlowSensor::ExportFlowFLO(const FString& Subfolder, const FSensorTimingInfo& TimingInfo)
{
    // The frame's capture-time identity and sink list (GetFrameSettings), as the images the base emits for it:
    // the .flo goes to the list the frame was captured under (RealisticSensors.CameraSensor.CaptureTimeSettings.FlowFlo).
    const FCameraFrameSettings* Settings = GetFrameSettings();
    if (!Settings)
    {
        return FString();   // outside a frame export: nothing is emitted (Error logged)
    }
    // Encoded here, on the game thread, as it always was (a memcpy per pixel).
    // DEBT: the header's raster is ImageWidth x ImageHeight NOW, not the frame's capture-time raster: the rest
    // of the flow sensor's export was not moved to its capture-time settings (testbed perf 3d step 2b moved
    // only this emit's identity and sinks). The proper version: the frame's captured raster (its
    // FCameraFrameSettings::Raster, or its camera's).
    return FSensorOutput::EmitFrameData(Settings->Identity, Settings->Target, TimingInfo, Subfolder, TEXT("flo"),
        FSensorPayload::MakeBinary(EncodeFlo(CachedFlowX, CachedFlowY, ImageWidth, ImageHeight)),
        ESensorDataEncoding::FlowMiddleburyFlo);
}

TArray<uint8> UOpticalFlowSensor::EncodeFlo(const TArray<float>& FlowX, const TArray<float>& FlowY,
    int32 Width, int32 Height)
{
    // Middlebury .flo format:
    // Header: "PIEH" magic (4 bytes) + width (int32) + height (int32)
    // Body: width * height pairs of (float dx, float dy), row-major

    const int32 NumPixels = Width * Height;
    const int32 HeaderSize = 4 + 4 + 4; // magic + width + height
    const int32 BodySize = NumPixels * 2 * sizeof(float);

    TArray<uint8> Data;
    Data.SetNumUninitialized(HeaderSize + BodySize);
    uint8* Ptr = Data.GetData();

    // Magic number "PIEH" = 202021.25f
    const float Magic = 202021.25f;
    FMemory::Memcpy(Ptr, &Magic, 4);
    Ptr += 4;

    FMemory::Memcpy(Ptr, &Width, 4);
    Ptr += 4;

    FMemory::Memcpy(Ptr, &Height, 4);
    Ptr += 4;

    // Interleaved (dx, dy) pairs
    for (int32 i = 0; i < NumPixels; i++)
    {
        FMemory::Memcpy(Ptr, &FlowX[i], sizeof(float));
        Ptr += sizeof(float);
        FMemory::Memcpy(Ptr, &FlowY[i], sizeof(float));
        Ptr += sizeof(float);
    }

    return Data;
}

FString UOpticalFlowSensor::ExportFlowColorized(const FOpticalFlowOutputConfig& OutputConfig, const FSensorTimingInfo& TimingInfo)
{
    TArray<FColor> ColorizedPixels;
    GenerateVisualizationPixels(ColorizedPixels);

    if (ColorizedPixels.Num() == 0)
    {
        return FString();
    }

    return EmitImageChannel(TimingInfo, OutputConfig.Subfolder, OutputConfig.GetExtension(), MoveTemp(ColorizedPixels),
        ESensorPixelEncoding::Bgra8FalseColor, OutputConfig.ImageFormat, OutputConfig.Quality);
}

// ============================================================================
// Visualization (HSV Color Wheel)
// ============================================================================

FColor UOpticalFlowSensor::FlowToColor(float Dx, float Dy, float MaxMagnitude)
{
    // Hue = flow direction (angle), Saturation = magnitude/max, Value = 1.
    // With +y down: flow to the left is red (hue 0), up yellow-green (0.25), right cyan (0.5),
    // down violet (0.75) — the Middlebury wheel turned half a turn (there, right is red).

    // A pixel with no finite flow is black: no wheel colour is (the wheel's Value is 1).
    if (!FMath::IsFinite(Dx) || !FMath::IsFinite(Dy))
    {
        return FColor(0, 0, 0, 255);
    }

    float Magnitude = FMath::Sqrt(Dx * Dx + Dy * Dy);
    float Angle = FMath::Atan2(Dy, Dx); // [-PI, PI]

    // Normalize angle to [0, 1] for hue
    float Hue = (Angle + PI) / (2.0f * PI);

    // Normalize magnitude to [0, 1] for saturation
    float Saturation = (MaxMagnitude > 0.0f) ? FMath::Clamp(Magnitude / MaxMagnitude, 0.0f, 1.0f) : 0.0f;
    float Value = 1.0f;

    // HSV to RGB
    float C = Value * Saturation;
    float H6 = Hue * 6.0f;
    float X = C * (1.0f - FMath::Abs(FMath::Fmod(H6, 2.0f) - 1.0f));

    float R1 = 0.0f, G1 = 0.0f, B1 = 0.0f;
    if (H6 < 1.0f)      { R1 = C; G1 = X; }
    else if (H6 < 2.0f) { R1 = X; G1 = C; }
    else if (H6 < 3.0f) { G1 = C; B1 = X; }
    else if (H6 < 4.0f) { G1 = X; B1 = C; }
    else if (H6 < 5.0f) { R1 = X; B1 = C; }
    else                 { R1 = C; B1 = X; }

    float M = Value - C;
    return FColor(
        static_cast<uint8>((R1 + M) * 255.0f),
        static_cast<uint8>((G1 + M) * 255.0f),
        static_cast<uint8>((B1 + M) * 255.0f),
        255);
}

void UOpticalFlowSensor::GenerateVisualizationPixels(TArray<FColor>& OutPixels)
{
    if (CachedFlowX.Num() == 0)
    {
        return;
    }

    const float MaxMag = FMath::Max(LastMaxMagnitude, 0.001f);

    OutPixels.SetNumUninitialized(CachedFlowX.Num());
    for (int32 i = 0; i < CachedFlowX.Num(); i++)
    {
        OutPixels[i] = FlowToColor(CachedFlowX[i], CachedFlowY[i], MaxMag);
    }
}

// ============================================================================
// Metadata
// ============================================================================

void UOpticalFlowSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    TSharedPtr<FJsonObject> FlowConfig = MakeShared<FJsonObject>();
    // What the flow files of this folder hold. A capture whose config has NO flow_convention is
    // older than the field: its values are twice the pixel displacement with +y UP (the
    // engine's screen-space velocity times the image size), cut on one side only.
    // Test: RealisticSensors.OpticalFlow.Config.SaysUnitsAndLimit.
    FlowConfig->SetStringField(TEXT("flow_convention"), FlowConvention);
    // The limit of each axis as a fraction of the image (dx: of the width, dy: of the height) —
    // the value the material was given, which is not Config.MaxFlow when that was unusable or
    // changed after init. Was "max_flow_uv", when the cut was at half of it, on one side.
    FlowConfig->SetNumberField(TEXT("max_flow_fraction_of_image"), GetEffectiveMaxFlow());

    if (FlowMaterial)
    {
        FlowConfig->SetStringField(TEXT("flow_material"), FlowMaterial->GetPathName());
    }

    Builder.AddCustomObject(TEXT("optical_flow_config"), FlowConfig);

    // Outputs
    TArray<TSharedPtr<FJsonValue>> OutputsArray;
    for (const FOpticalFlowOutputConfig& OutputConfig : Outputs)
    {
        TSharedPtr<FJsonObject> OutputObj = MakeShared<FJsonObject>();
        OutputObj->SetBoolField(TEXT("enabled"), OutputConfig.bEnabled);
        OutputObj->SetStringField(TEXT("subfolder"), OutputConfig.Subfolder);
        OutputObj->SetStringField(TEXT("output_type"), UEnum::GetValueAsString(OutputConfig.OutputType));
        if (OutputConfig.OutputType == EOpticalFlowOutputType::FlowColorized)
        {
            OutputObj->SetStringField(TEXT("format"), UEnum::GetValueAsString(OutputConfig.ImageFormat));
        }
        OutputsArray.Add(MakeShared<FJsonValueObject>(OutputObj));
    }
    Builder.GetJsonObject()->SetArrayField(TEXT("outputs"), OutputsArray);

    Builder.AddCustomField(TEXT("realtime_rt_enabled"), bEnableVisualizationRT);

    TArray<FString> Subfolders = SensorOutputHelpers::GetOutputSubfolders(
        Outputs,
        CommonSettings.bExportFrameMetadata ? CommonSettings.MetadataSubfolder : FString());
    Builder.AddCustomArray(TEXT("output_subfolders"), Subfolders);
}

void UOpticalFlowSensor::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    Super::PopulateFrameMetadata(TimingInfo, Builder);

    Builder.AddCustomField(TEXT("max_flow_magnitude_px"), static_cast<double>(LastMaxMagnitude));
}
