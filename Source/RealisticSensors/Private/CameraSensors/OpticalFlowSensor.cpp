#include "CameraSensors/OpticalFlowSensor.h"
#include "Core/PixelParallel.h"    // RS::ForEachPixelParallel
#include "Core/RecycledArrays.h"   // RS::RecycledArrays: the frame's whole-picture arrays
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "UObject/ConstructorHelpers.h"
#include "Dom/JsonObject.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes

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

void UOpticalFlowSensor::RecordFrameSettings(int64 Frame)
{
    Super::RecordFrameSettings(Frame);
    FFlowFrameSettings& Settings = CapturedFrames.Capture(Frame);
    Settings.Outputs = Outputs;
    // The MaxFlow whose scale the material was given (InitializeSensor), not the live property.
    Settings.MaxFlow = GetEffectiveMaxFlow();
}

void UOpticalFlowSensor::ReleaseFrameSettings(int64 Frame)
{
    FFlowFrameSettings Released;
    CapturedFrames.Take(Frame, Released);
    Super::ReleaseFrameSettings(Frame);
}

void UOpticalFlowSensor::TeardownSensor()
{
    CapturedFrames.Empty();   // the readback queues go with Super's teardown: no frame is left to export
    FlowMID = nullptr;
    AppliedMaxFlow = 0.0f;   // the next InitializeSensor takes Config.MaxFlow again

    Super::TeardownSensor();
}

// ============================================================================
// Gather and delivery (game thread)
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

bool UOpticalFlowSensor::GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute)
{
    // What the frame was captured with (RecordFrameSettings). A frame with no copy is not exported, as one with no
    // base copy: written with the settings now, it could take another frame's channels or be decoded with another
    // material's scale.
    FFlowFrameInput In;
    if (!CapturedFrames.Take(Frame.Frame, In.Settings))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("OpticalFlowSensor %s: frame %lld has no capture-time Outputs and MaxFlow; not exported"),
            *GetSensorName(), Frame.Frame);
        return false;   // lost, not exported (RealisticSensors.OpticalFlow.OnWorker.NoCopyIsLost)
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
        // The encoded flow is float: an 8-bit CaptureSource does not hold it. The converting poll refused such a
        // payload (its size is the other kind's), so the frame counts as one that did not land.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("OpticalFlowSensor %s: frame %lld came back as LDR pixels, which hold no encoded flow - not delivered"),
            *GetSensorName(), Frame.Frame);
        bHaveData = false;
    }
    if (!bHaveData)
    {
        return true;   // nothing landed for it: counted as exported, as it always was
    }

    // NOTE: the raster of the landed pixels, not the camera's (GetFrameRaster): ImageWidth and ImageHeight written
    // directly on a running sensor (SetResolution refuses it; a Blueprint can) change the next capture's camera and not
    // its render target, and a .flo made at the camera's size would read past the end of the flow. The two agree in
    // every other case. Test: RealisticSensors.OpticalFlow.OnWorker.SettingsAreTheCaptures (its frame 4).
    In.Raster = FIntPoint(In.Pixels.Width, In.Pixels.Height);
    // NOTE: the live view (the switch and the target as they are now), read here on the game thread: it decides
    // only whether the computing makes the live view's pixels, never what the outputs hold.
    In.bVisualize = bEnableVisualizationRT && VisualizationRT;
    OutCompute = [In = MoveTemp(In)]() mutable { return ComputeFrame(MoveTemp(In)); };
    return true;
}

void UOpticalFlowSensor::DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles)
{
    DeliveringResult = static_cast<const FOpticalFlowFrameResult*>(Output.Extension.Get());
    Super::DeliverFrameMetadata(Output, MoveTemp(OutputFiles));
    DeliveringResult = nullptr;
}

void UOpticalFlowSensor::OnFrameDelivered(const FSensorFrameOutput& Output)
{
    const FOpticalFlowFrameResult* Result = static_cast<const FOpticalFlowFrameResult*>(Output.Extension.Get());
    checkf(Result, TEXT("UOpticalFlowSensor: a delivered frame without its result"));
    LastMaxMagnitude = Result->MaxMagnitude;
    FramesExported++;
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
    // From the recycler of whole-picture arrays (the loop below writes every value).
    const int32 NumPixels = Encoded.Num();
    RS::RecycledArrays::TakeInto(OutDx, NumPixels);
    RS::RecycledArrays::TakeInto(OutDy, NumPixels);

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

    const FLinearColor* Src = Encoded.GetData();
    float* Dx = OutDx.GetData();
    float* Dy = OutDy.GetData();
    RS::ForEachPixelParallel(NumPixels, [Src, Dx, Dy, PixelsPerEncodedX, PixelsPerEncodedY, ClampEncoded](int32 i)
    {
        // 0.5 - y, not -(y - 0.5): a pixel at rest is +0.0 in both channels.
        Dx[i] = (ClampEncoded(Src[i].R) - 0.5f) * PixelsPerEncodedX;
        Dy[i] = (0.5f - ClampEncoded(Src[i].G)) * PixelsPerEncodedY;
    });
}

// ============================================================================
// Computing (frame worker)
// ============================================================================

// Each makes a whole picture from the decoded flow; every pixel is a function of its own input pixel, so the parallel
// ranges give the serial loop's bytes (RS::ForEachPixelParallel's NOTE).
namespace FlowFrameImages
{
    /** The largest FINITE magnitude: a NaN pixel stays NaN in the data files and is left out of the frame's maximum
     *  (FMath::Max with a NaN depends on the argument order). NOTE: one serial walk, a shared accumulator (what
     *  ForEachPixelParallel must not be given). */
    static float MaxFiniteMagnitude(const TArray<float>& FlowX, const TArray<float>& FlowY)
    {
        float MaxMag = 0.0f;
        for (int32 i = 0; i < FlowX.Num(); i++)
        {
            const float Mag = FMath::Sqrt(FlowX[i] * FlowX[i] + FlowY[i] * FlowY[i]);
            if (FMath::IsFinite(Mag) && Mag > MaxMag)
            {
                MaxMag = Mag;
            }
        }
        return MaxMag;
    }

    /** dx in R, dy in G, 0 in B, 1 in A. */
    static FSensorPayloadRef MakeRawFlow(const TArray<float>& FlowX, const TArray<float>& FlowY)
    {
        TArray<FLinearColor> Pixels = RS::RecycledArrays::Take<FLinearColor>(FlowX.Num());
        const float* Dx = FlowX.GetData();
        const float* Dy = FlowY.GetData();
        FLinearColor* Dst = Pixels.GetData();
        RS::ForEachPixelParallel(Pixels.Num(), [Dx, Dy, Dst](int32 i) { Dst[i] = FLinearColor(Dx[i], Dy[i], 0.0f, 1.0f); });
        return FSensorPayload::MakeHdr(MoveTemp(Pixels));
    }
}

// Every output is a record the base's delivery emits, in the order of the frame's Outputs (RS ADR-0040 steps 2 and 4):
// the raw EXR and the colorized image are image records, the Middlebury .flo a data record. The sinks the frame was
// captured under take them, and the "files" sink writes the files. Nothing here writes a file.
// Test: RealisticSensors.Sink.RecordsFromFlowFrame.
FSensorFrameOutput UOpticalFlowSensor::ComputeFrame(FFlowFrameInput&& In)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_ComputeFlowFrame);
    FSensorFrameOutput Out;
    Out.Timing = MoveTemp(In.Timing);
    const TSharedRef<FOpticalFlowFrameResult, ESPMode::ThreadSafe> Result = MakeShared<FOpticalFlowFrameResult, ESPMode::ThreadSafe>();
    Out.Extension = Result;

    // Pixel displacements, +x right, +y down, one float per pixel each.
    TArray<float> FlowX;
    TArray<float> FlowY;
    const RS::RecycledArrays::TGiveOnExit<float> GiveFlow{ &FlowX, &FlowY };
    {
        TArray<FLinearColor> Encoded;
        const RS::RecycledArrays::TGiveOnExit<FLinearColor> GiveEncoded{ &Encoded };
        // It cannot fail: the gather handed over only a whole HDR frame.
        if (!FSensorAsyncReadback::ConvertToLinear(In.Pixels, Encoded))
        {
            return Out;
        }
        DecodeFlowPixels(Encoded, In.Raster.X, In.Raster.Y, In.Settings.MaxFlow, FlowX, FlowY);
    }
    Result->MaxMagnitude = FlowFrameImages::MaxFiniteMagnitude(FlowX, FlowY);

    // Each picture is made once, by the first output (or the live view) that needs it, and shared by the others.
    using FSharedPayload = TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe>;
    FSharedPayload RawFlow, Flo, Colorized;
    auto Once = [](FSharedPayload& Payload, auto&& Make) -> FSensorPayloadRef
    {
        if (!Payload.IsValid()) { Payload = Make(); }
        return Payload.ToSharedRef();
    };
    auto MakeColorized = [&FlowX, &FlowY, &Result]() { return ColorizeFlow(FlowX, FlowY, Result->MaxMagnitude); };
    auto AddRecord = [&Out, &In](const FString& Channel, const FString& Extension, FSensorPayloadRef Payload) -> FSensorFrameRecord&
    {
        FSensorFrameRecord& Record = Out.Records.Emplace_GetRef(MoveTemp(Payload));
        Record.Channel = Channel;
        Record.Extension = Extension;
        Record.Raster = In.Raster;
        Record.Camera = Out.Timing.CameraIntrinsics;
        return Record;
    };

    for (const FOpticalFlowOutputConfig& Output : In.Settings.Outputs)
    {
        if (!Output.IsValid())
        {
            continue;
        }

        switch (Output.OutputType)
        {
            case EOpticalFlowOutputType::FlowRawEXR:
            {
                FSensorFrameRecord& Record = AddRecord(Output.Subfolder, TEXT("exr"),
                    Once(RawFlow, [&]() { return FlowFrameImages::MakeRawFlow(FlowX, FlowY); }));
                // NOTE: a tag of its own, not FloatScalar ("one float in R"): the data is TWO floats a pixel,
                // and a sink that re-encodes by tag would drop dy.
                Record.Encoding = ESensorPixelEncoding::FloatFlowPx;
                Record.Format = EImageExportFormat::EXR;
                break;
            }

            case EOpticalFlowOutputType::FlowFLO:
            {
                FSensorFrameRecord& Record = AddRecord(Output.Subfolder, TEXT("flo"),
                    Once(Flo, [&]() { return FSensorPayload::MakeBinary(EncodeFlo(FlowX, FlowY, In.Raster.X, In.Raster.Y)); }));
                Record.DataEncoding = ESensorDataEncoding::FlowMiddleburyFlo;
                break;
            }

            case EOpticalFlowOutputType::FlowColorized:
            {
                FSensorFrameRecord& Record = AddRecord(Output.Subfolder, Output.GetExtension(), Once(Colorized, MakeColorized));
                Record.Encoding = ESensorPixelEncoding::Bgra8FalseColor;
                Record.Format = Output.ImageFormat;
                Record.Quality = Output.Quality;
                break;
            }
        }
    }

    if (In.bVisualize)
    {
        Out.Visualization = Once(Colorized, MakeColorized);
    }
    return Out;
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

    TArray<uint8> Data = RS::RecycledArrays::Take<uint8>(HeaderSize + BodySize);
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
    const float* Dx = FlowX.GetData();
    const float* Dy = FlowY.GetData();
    RS::ForEachPixelParallel(NumPixels, [Ptr, Dx, Dy](int32 i)
    {
        uint8* Pair = Ptr + static_cast<SIZE_T>(i) * (2 * sizeof(float));
        FMemory::Memcpy(Pair, &Dx[i], sizeof(float));
        FMemory::Memcpy(Pair + sizeof(float), &Dy[i], sizeof(float));
    });

    return Data;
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

FSensorPayloadRef UOpticalFlowSensor::ColorizeFlow(const TArray<float>& FlowX, const TArray<float>& FlowY, float MaxMagnitude)
{
    TArray<FColor> Pixels = RS::RecycledArrays::Take<FColor>(FlowX.Num());
    const float MaxMag = FMath::Max(MaxMagnitude, 0.001f);
    const float* Dx = FlowX.GetData();
    const float* Dy = FlowY.GetData();
    FColor* Dst = Pixels.GetData();
    RS::ForEachPixelParallel(Pixels.Num(), [Dx, Dy, Dst, MaxMag](int32 i) { Dst[i] = FlowToColor(Dx[i], Dy[i], MaxMag); });
    return FSensorPayload::MakeLdr(MoveTemp(Pixels));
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
    // The frame's own result, never LastMaxMagnitude (the last DELIVERED frame's).
    checkf(DeliveringResult, TEXT("UOpticalFlowSensor::PopulateFrameMetadata outside a frame's delivery"));

    Super::PopulateFrameMetadata(TimingInfo, Builder);

    Builder.AddCustomField(TEXT("max_flow_magnitude_px"), static_cast<double>(DeliveringResult->MaxMagnitude));
}
