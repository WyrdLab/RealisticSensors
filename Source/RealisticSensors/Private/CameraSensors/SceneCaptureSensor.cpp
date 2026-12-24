#include "CameraSensors/SceneCaptureSensor.h"
#include "Core/PixelProcessingUtils.h"
#include "Core/ScreenGamma.h"
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "Core/RecycledArrays.h"   // RS::RecycledArrays::TGiveOnExit — the widened pixels (testbed perf 4 step 2)
#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"

USceneCaptureSensor::USceneCaptureSensor()
{
    ApplyRecommendedDefaults();
}

void USceneCaptureSensor::ApplyRecommendedDefaults()
{
    Super::ApplyRecommendedDefaults();

    // Use final tonemapped output by default - what you see is what you get
    CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;

    Outputs.bEnabled = true;
    Outputs.Subfolder = TEXT("rgb");
    Outputs.Format = EImageExportFormat::PNG;
    Outputs.Quality = 90;
}

float USceneCaptureSensor::GetRenderTargetGamma() const
{
    // NOTE: by source, not by format: SCS_BaseColor, SCS_Normal and others also give an 8-bit target, and the
    // engine never encodes those (RS ADR-0056).
    return CaptureSource == ESceneCaptureSource::SCS_FinalColorLDR ? RS::ScreenGamma : 0.0f;
}

float USceneCaptureSensor::GetVisualizationGamma() const
{
    return bIsHDR ? RS::ScreenGamma : GetRenderTargetGamma();
}

void USceneCaptureSensor::ReleaseFrameSettings(int64 Frame)
{
    FImageOutputConfig Released;
    CapturedOutputs.Take(Frame, Released);
    Super::ReleaseFrameSettings(Frame);
}

void USceneCaptureSensor::RecordFrameSettings(int64 Frame)
{
    Super::RecordFrameSettings(Frame);
    CapturedOutputs.Capture(Frame) = Outputs;
}

void USceneCaptureSensor::TeardownSensor()
{
    CapturedOutputs.Empty();   // the readback queues go with Super's teardown: no frame is left to export
    Super::TeardownSensor();
}

bool USceneCaptureSensor::GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute)
{
    // What the frame was captured with: its Outputs (RecordFrameSettings) and its HDR-ness (the base's settings).
    // A frame with no Outputs copy is not exported, as one with no base copy (the base's rendezvous export):
    // written with the Outputs now, it could take another frame's channel and format.
    FRgbFrameInput In;
    if (!CapturedOutputs.Take(Frame.Frame, In.Outputs))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SceneCaptureSensor %s: frame %lld has no capture-time Outputs; not exported"),
            *GetSensorName(), Frame.Frame);
        return false;   // lost, not exported (RealisticSensors.CameraSensor.RefusedFrameIsLost.RgbOutputs)
    }
    In.bIsHDR = IsFrameHDR();

    // NOTE: the readback queue is live state, polled on the game thread (a poll issues render commands): the poll
    // stays here. It hands the landed bytes over unconverted (moved out of the copy's buffer), and the worker converts
    // them (ComputeFrame): the game thread copies no pixel.
    bool bHaveData = false;
    if (IsAsyncReadbackEnabled())
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_PollReadback);
        bHaveData = PollAsyncRawFrameForFrame(Frame.Frame, In.Pixels, In.Timing);
    }
    if (bHaveData && In.Pixels.IsHDR() != In.bIsHDR)
    {
        // The converting poll of the frame's kind refused such a payload (its size is the other kind's): so is this.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SceneCaptureSensor %s: frame %lld came back as %s pixels, captured as %s - not delivered"),
            *GetSensorName(), Frame.Frame, In.Pixels.IsHDR() ? TEXT("HDR") : TEXT("LDR"), In.bIsHDR ? TEXT("HDR") : TEXT("LDR"));
        bHaveData = false;
    }
    if (!bHaveData)
    {
        return true;   // nothing landed for it: counted as exported, as it always was
    }

    In.Raster = GetFrameRaster(In.Timing);
    // NOTE: the live view (the switch and the target as they are now), read here on the game thread: it decides
    // only whether the computing makes the live view's pixels, never what the image holds.
    In.bVisualize = bEnableVisualizationRT && VisualizationRT;
    OutCompute = [In = MoveTemp(In)]() mutable { return ComputeFrame(MoveTemp(In)); };
    return true;
}

FSensorFrameOutput USceneCaptureSensor::ComputeFrame(FRgbFrameInput&& In)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_ComputeRgbFrame);
    FSensorFrameOutput Out;
    Out.Timing = MoveTemp(In.Timing);
    const bool bWrite = In.Outputs.IsValid();
    auto AddImage = [&Out, &In](FSensorPayloadRef Payload, FString Extension, ESensorPixelEncoding Encoding,
        EImageExportFormat Format, int32 Quality)
    {
        FSensorFrameRecord& Image = Out.Records.Emplace_GetRef(MoveTemp(Payload));
        Image.Channel = In.Outputs.Subfolder;
        Image.Extension = MoveTemp(Extension);
        Image.Encoding = Encoding;
        Image.Format = Format;
        Image.Quality = Quality;
        Image.Raster = In.Raster;
        Image.Camera = Out.Timing.CameraIntrinsics;
    };

    if (In.bIsHDR)
    {
        // The widen the HDR poll ran on the game thread, here (RS_Readback_WidenToLinear). It cannot fail: the gather
        // handed over only a whole frame of the kind it was captured as. NOTE: always a widen, never an in-place read:
        // the base's HDR queue is RGBA16f (UCameraSensorBase::InitializeAsyncReadback), so there are no floats to read
        // where they landed (the DVS's RGBA32f source RGB has them: UDVSSensor::ComputeSourceRgb).
        TArray<FLinearColor> HDRPixels;   // taken from the recycler by the widen; given back unless EXR moved it
        const RS::RecycledArrays::TGiveOnExit<FLinearColor> GiveHDRPixels{ &HDRPixels };
        if (!FSensorAsyncReadback::ConvertToLinear(In.Pixels, HDRPixels))
        {
            return Out;
        }
        const bool bExr = In.Outputs.Format == EImageExportFormat::EXR;
        // NOTE: the HDR tonemap (auto exposure over the frame, then Reinhard) once, for the image and the live view
        // both: they ran it twice with the same input, so one result is the same bytes for each.
        TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> ToneMapped;
        if ((bWrite && !bExr) || In.bVisualize)
        {
            TArray<FColor> LDRPixels;
            FPixelProcessingUtils::ExtractRGBFromHDR(HDRPixels, LDRPixels, 0.0f);
            ToneMapped = FSensorPayload::MakeLdr(MoveTemp(LDRPixels));
        }
        if (bWrite && bExr)
        {
            // The HDR pixels as they came back (moved: the tonemap above has read them already).
            AddImage(FSensorPayload::MakeHdr(MoveTemp(HDRPixels)), TEXT("exr"), ESensorPixelEncoding::FloatRgba,
                EImageExportFormat::EXR, /*Quality: an EXR has none, the record's default*/ 90);
        }
        else if (bWrite)
        {
            AddImage(ToneMapped.ToSharedRef(), In.Outputs.GetExtension(), ESensorPixelEncoding::Bgra8Color,
                In.Outputs.Format, In.Outputs.Quality);
        }
        if (In.bVisualize)
        {
            Out.Visualization = ToneMapped;
        }
        return Out;
    }

    // LDR: the image IS the polled pixels (the copy the LDR poll made on the game thread, made here), and the live
    // view shows the same payload (no copy for either).
    TArray<FColor> LdrPixels;
    if (!FSensorAsyncReadback::ConvertToColor(In.Pixels, LdrPixels))
    {
        return Out;
    }
    const FSensorPayloadRef Pixels = FSensorPayload::MakeLdr(MoveTemp(LdrPixels));
    if (bWrite)
    {
        AddImage(Pixels, In.Outputs.GetExtension(), ESensorPixelEncoding::Bgra8Color, In.Outputs.Format, In.Outputs.Quality);
    }
    if (In.bVisualize)
    {
        Out.Visualization = Pixels;
    }
    return Out;
}

void USceneCaptureSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    TSharedPtr<FJsonObject> OutputObj = MakeShared<FJsonObject>();
    OutputObj->SetBoolField(TEXT("enabled"), Outputs.bEnabled);
    OutputObj->SetStringField(TEXT("subfolder"), Outputs.Subfolder);
    OutputObj->SetStringField(TEXT("format"), UEnum::GetValueAsString(Outputs.Format));
    if (Outputs.Format == EImageExportFormat::JPG)
    {
        OutputObj->SetNumberField(TEXT("quality"), Outputs.Quality);
    }
    Builder.AddCustomObject(TEXT("output"), OutputObj);
}
