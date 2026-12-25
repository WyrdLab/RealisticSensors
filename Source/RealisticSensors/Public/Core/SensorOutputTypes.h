// ==========================================================================
// RealisticSensors Plugin - Output Configuration Types
// ==========================================================================
//
// PURPOSE:
//   Defines export formats, output configurations, and helper utilities for
//   sensor data export. Provides a flexible multi-output architecture where
//   a single sensor can export to multiple formats simultaneously.
//
// CONTENTS:
//   Enums:
//   - EImageExportFormat:  Standard image file formats (PNG, JPG, EXR, BMP)
//   - EDepthScaleMode:     Depth value normalization/scaling modes
//   - EDepthSensorOutputType: Unified output types for DepthSensor
//   - ESemanticOutputType: Unified output types for SemanticSegmentationSensor
//   - EDVSOutputType:      Unified output types for DVSSensor
//
//   Structs:
//   - FImageOutputConfig:  Configuration for RGB/color image output
//   - FDepthConfig:        Depth capture settings (range, colors, scale mode)
//   - FDepthNormalizer:    Helper for depth value normalization
//   - FDepthSensorOutputConfig: Unified config for DepthSensor outputs
//   - FSemanticOutputConfig: Unified config for SemanticSensor outputs
//   - FDVSOutputConfig:    Unified config for DVSSensor outputs
//   - ELiDAROutputType:     Output types for LiDARSensor
//   - FLiDAROutputConfig:   Config for LiDARSensor outputs
// 
//   Namespace:
//   - SensorOutputHelpers:  Output subfolder listing
//
// UNITS:
//   - Depth values: Unreal units (centimeters by default)
//   - MinDepth/MaxDepth: Also in Unreal units (cm)
//   - To convert to meters: divide by 100
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "SensorOutputTypes.generated.h"

// ============================================================================
// Image Export Format
// ============================================================================

/** An image file format: PNG (lossless, 8-bit), JPG (lossy; the output's Quality applies), EXR (float;
 *  an 8-bit image is written as 0-1 values) or BMP (uncompressed). */
UENUM(BlueprintType)
enum class EImageExportFormat : uint8
{
    PNG         UMETA(DisplayName = "PNG"),
    JPG         UMETA(DisplayName = "JPG"),
    EXR         UMETA(DisplayName = "EXR (HDR)"),
    BMP         UMETA(DisplayName = "BMP")
};

// ============================================================================
// Image Output Configuration
// ============================================================================

/** The image output of an RGB camera sensor or the cube sensor: whether it writes, its channel, its
 *  format. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FImageOutputConfig
{
    GENERATED_BODY()

    /** Write this output. Off, or with an empty Subfolder, nothing is written for it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    bool bEnabled = true;

    /** The output's channel: the folder the file sink writes it to, under the sensor's export folder
     *  (the cube sensor appends each face's name). Empty: nothing is written. Default "rgb". */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    FString Subfolder = TEXT("rgb");

    /** The image file format. EXR keeps HDR values only from an HDR capture; an 8-bit capture is
     *  written as its 8-bit values over 255: for a colour picture those are sRGB codes, not light (RS ADR-0056). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    EImageExportFormat Format = EImageExportFormat::PNG;

    /** JPG quality, read only for JPG and passed to the engine unchanged: 40-100 as given (higher
     *  is sharper and bigger), 0 means 85, 1 means 100, 2-39 and below 0 mean 40, above 100 means
     *  100. The editor limits it to 1-100. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (EditCondition = "Format == EImageExportFormat::JPG", ClampMin = "1", ClampMax = "100"))
    int32 Quality = 90;

    FImageOutputConfig() = default;

    FImageOutputConfig(bool bInEnabled, const FString& InSubfolder, 
                       EImageExportFormat InFormat, int32 InQuality = 90)
        : bEnabled(bInEnabled)
        , Subfolder(InSubfolder)
        , Format(InFormat)
        , Quality(InQuality)
    {
    }

    /** The file extension of Format.
     *  @return FSensorExportUtils::GetImageExtension(Format): "png", "jpg", "exr" or "bmp". */
    FString GetExtension() const;
    /** Whether this output writes anything.
     *  @return true when enabled with a non-empty Subfolder. */
    bool IsValid() const { return bEnabled && !Subfolder.IsEmpty(); }
};

// ============================================================================
// Depth Scaling Mode
// ============================================================================

/** How a depth sensor's normalized outputs map a depth between MinDepth and MaxDepth onto 0-1:
 *  linearly, logarithmically, or by inverse depth (disparity: 1 at MinDepth; every pixel 0 when
 *  1/MinDepth and 1/MaxDepth differ by under 1e-4). */
UENUM(BlueprintType)
enum class EDepthScaleMode : uint8
{
    Linear          UMETA(DisplayName = "Linear"),
    Logarithmic     UMETA(DisplayName = "Logarithmic"),
    Inverse         UMETA(DisplayName = "Inverse (Disparity)")
};

// ============================================================================
// Depth Configuration
// ============================================================================

/** A depth sensor's range and colours for its normalized outputs: the Normalized16 PNG (a 16-bit
 *  value in R and G of an 8-bit PNG), the 8-bit and colorized PNGs, and the visualization. Depths in
 *  cm. The raw EXR output uses none of it. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FDepthConfig
{
    GENERATED_BODY()

    /** Near end of the normalized range, cm: a depth at or below it reads 0 (1 for Inverse, but see
     *  ScaleMode). It must
     *  be finite and below MaxDepth, or the normalized outputs are skipped, with an Error once per
     *  session. ClampMin limits it in the editor only. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Range",
        meta = (ClampMin = "0"))
    float MinDepth = 0.0f;

    /** Far end of the normalized range, cm (default 50000, 500 m): a depth at or beyond it, and a NaN
     *  depth, reads 1 (0 for Inverse). ClampMin limits it in the editor only. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Range",
        meta = (ClampMin = "1"))
    float MaxDepth = 50000.0f;

    /** How a depth maps onto 0-1 between MinDepth and MaxDepth: Linear, Logarithmic
     *  (log(d - MinDepth + 1) / log(MaxDepth - MinDepth + 1)) or Inverse (disparity, 1 at MinDepth;
     *  every pixel 0 when |1/MinDepth - 1/MaxDepth| is under 1e-4, depths read as at least 0.1 cm). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Range")
    EDepthScaleMode ScaleMode = EDepthScaleMode::Linear;

    /** Colour at MinDepth in the colorized PNG and the visualization, blended linearly toward FarColor
     *  by the normalized depth. Inverse runs that depth the other way, so there it is the colour at
     *  MaxDepth. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Visualization")
    FColor NearColor = FColor(255, 64, 0);

    /** Colour at MaxDepth in the colorized PNG and the visualization (at MinDepth for Inverse). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Visualization")
    FColor FarColor = FColor(0, 64, 255);

    FDepthConfig() = default;

    /** The depth span the normalized outputs map onto 0..1.
     *  @return MaxDepth - MinDepth in cm, at least 0.001; 0.001 also when it is NaN. */
    float GetRange() const { return FMath::Max(MaxDepth - MinDepth, 0.001f); }
};

// ============================================================================
// Depth Normalization Helper
// ============================================================================

struct REALISTICSENSORS_API FDepthNormalizer
{
    float MinDepth;
    float MaxDepth;
    EDepthScaleMode ScaleMode;

    FDepthNormalizer()
        : MinDepth(0.0f)
        , MaxDepth(50000.0f)
        , ScaleMode(EDepthScaleMode::Linear)
    {
    }

    explicit FDepthNormalizer(const FDepthConfig& Config)
        : MinDepth(Config.MinDepth)
        , MaxDepth(Config.MaxDepth)
        , ScaleMode(Config.ScaleMode)
    {
    }

    /** As FDepthConfig::GetRange.
     *  @return MaxDepth - MinDepth in cm, at least 0.001; 0.001 also when it is NaN. */
    float GetRange() const { return FMath::Max(MaxDepth - MinDepth, 0.001f); }

    /** A depth mapped onto 0..1 by ScaleMode, after clamping it to MinDepth..MaxDepth.
     *  With MinDepth above MaxDepth the result is flat — 0 everywhere (Linear, Logarithmic) or 1
     *  everywhere (Inverse): UDepthSensor checks the range each frame was captured with and skips
     *  its normalized outputs for such a range, with an Error once per session (IsDepthRangeUsable).
     *  @param Depth  The depth, cm. FMath::Clamp is Max(Min(X, hi), lo): with MinDepth <= MaxDepth a
     *                NaN clamps to MaxDepth and reads as the far end; with MinDepth above MaxDepth
     *                every depth, NaN included, clamps to MinDepth.
     *  @return 0..1. Linear and Logarithmic: 0 at MinDepth, 1 at MaxDepth (0 everywhere when
     *          MinDepth is above MaxDepth). Inverse (disparity): 1 at MinDepth, 0 at MaxDepth, each
     *          depth taken as at least 0.1 cm (1 everywhere when MinDepth is above MaxDepth), and 0
     *          everywhere when |1/MinDepth - 1/MaxDepth| is under 0.0001. */
    float Normalize(float Depth) const
    {
        float ClampedDepth = FMath::Clamp(Depth, MinDepth, MaxDepth);
        float Result = 0.0f;

        switch (ScaleMode)
        {
            case EDepthScaleMode::Linear:
                Result = (ClampedDepth - MinDepth) / GetRange();
                break;

            case EDepthScaleMode::Logarithmic:
            {
                float ShiftedDepth = ClampedDepth - MinDepth + 1.0f;
                float ShiftedMax = GetRange() + 1.0f;
                Result = FMath::Loge(ShiftedDepth) / FMath::Loge(ShiftedMax);
                break;
            }

            case EDepthScaleMode::Inverse:
            {
                float SafeDepth = FMath::Max(ClampedDepth, 0.1f);
                float SafeMin = FMath::Max(MinDepth, 0.1f);
                float SafeMax = FMath::Max(MaxDepth, 0.1f);

                float InvDepth = 1.0f / SafeDepth;
                float InvMin = 1.0f / SafeMin;
                float InvMax = 1.0f / SafeMax;

                float InvRange = InvMin - InvMax;
                if (FMath::Abs(InvRange) < 0.0001f)
                {
                    Result = 0.0f;
                }
                else
                {
                    Result = (InvDepth - InvMax) / InvRange;
                }
                break;
            }

            default:
                Result = (ClampedDepth - MinDepth) / GetRange();
                break;
        }

        return FMath::Clamp(Result, 0.0f, 1.0f);
    }
};

// ============================================================================
// DepthSensor Output Types (Unified)
// ============================================================================

/**
 * EDepthSensorOutputType
 *
 * Unified output types for DepthSensor combining RGB and depth outputs.
 *
 * RGB: Selectable image format (PNG, JPG, EXR, BMP)
 * Depth variants: Format inherent to type (EXR for raw, PNG for normalized/colorized)
 *
 * DEPTH ENCODING:
 *   - DepthRawEXR: 32-bit float, preserves exact depth values in Unreal units
 *   - DepthNormalized16: an 8-bit RGBA PNG carrying a 16-bit value, R=high byte, G=low byte, B=0
 *   - DepthNormalized8: 8-bit grayscale, lower precision
 *   - DepthColorized: Color gradient visualization
 */
UENUM(BlueprintType)
enum class EDepthSensorOutputType : uint8
{
    //~ RGB from scene capture (format selectable)
    RGB                 UMETA(DisplayName = "RGB"),

    //~ Depth variants (format inherent to type)
    DepthRawEXR         UMETA(DisplayName = "Depth Raw (EXR)"),
    /** The normalized depth as a 16-bit value packed into an 8-bit PNG: R = high byte, G = low
     *  byte, B = 0. Not a 16-bit PNG. */
    DepthNormalized16   UMETA(DisplayName = "Depth Normalized (16-bit value in 8-bit PNG R+G)"),
    DepthNormalized8    UMETA(DisplayName = "Depth Normalized (8-bit PNG)"),
    DepthColorized      UMETA(DisplayName = "Depth Colorized (PNG)")
};

/** One output of a depth sensor (UDepthSensor::Outputs): its RGB image or one form of its depth. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FDepthSensorOutputConfig
{
    GENERATED_BODY()

    /** Write this output. Off, or with an empty Subfolder, nothing is written for it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    bool bEnabled = true;

    /** The output's channel: the folder the file sink writes it to, under the sensor's export folder.
     *  Empty: nothing is written. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    FString Subfolder;

    /** What this output writes: the RGB image, the raw depth (float RGBA EXR, R = G = B = planar depth
     *  in cm), or the depth normalized by the sensor's Config (a 16-bit value in an 8-bit PNG's R and
     *  G, an 8-bit grey PNG, or colorized; skipped while Config's range is not usable). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    EDepthSensorOutputType OutputType = EDepthSensorOutputType::RGB;

    /** Image format (RGB output only). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (EditCondition = "OutputType == EDepthSensorOutputType::RGB", EditConditionHides))
    EImageExportFormat RGBFormat = EImageExportFormat::PNG;

    /** Image quality (RGB with JPG format only). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (ClampMin = "1", ClampMax = "100",
                EditCondition = "OutputType == EDepthSensorOutputType::RGB && RGBFormat == EImageExportFormat::JPG",
                EditConditionHides))
    int32 Quality = 90;

    FDepthSensorOutputConfig() = default;

    FDepthSensorOutputConfig(bool bInEnabled, const FString& InSubfolder, EDepthSensorOutputType InType)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType) {}

    FDepthSensorOutputConfig(bool bInEnabled, const FString& InSubfolder, EDepthSensorOutputType InType,
                             EImageExportFormat InFormat, int32 InQuality = 90)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType)
        , RGBFormat(InFormat), Quality(InQuality) {}

    /** Whether this output writes anything.
     *  @return true when enabled with a non-empty Subfolder. */
    bool IsValid() const { return bEnabled && !Subfolder.IsEmpty(); }
    /** Whether this is the RGB output.
     *  @return true for EDepthSensorOutputType::RGB. */
    bool IsRGBOutput() const { return OutputType == EDepthSensorOutputType::RGB; }
    /** Whether this is a depth output.
     *  @return true for every type but RGB. */
    bool IsDepthOutput() const { return !IsRGBOutput(); }

    /** The file extension of this output.
     *  @return RGB: RGBFormat's ("png", "jpg", "exr", "bmp"; "png" for another value); "exr" for
     *          DepthRawEXR; "png" for the other depth types. */
    FString GetExtension() const
    {
        if (OutputType == EDepthSensorOutputType::RGB)
        {
            switch (RGBFormat)
            {
                case EImageExportFormat::PNG: return TEXT("png");
                case EImageExportFormat::JPG: return TEXT("jpg");
                case EImageExportFormat::EXR: return TEXT("exr");
                case EImageExportFormat::BMP: return TEXT("bmp");
                default: return TEXT("png");
            }
        }
        return OutputType == EDepthSensorOutputType::DepthRawEXR ? TEXT("exr") : TEXT("png");
    }
};

// ============================================================================
// SemanticSegmentationSensor Output Types (Unified)
// ============================================================================

/**
 * ESemanticOutputType
 *
 * Unified output types for SemanticSegmentationSensor.
 *
 * ClassID:    Grayscale image where pixel value = class ID (raw stencil data)
 * InstanceID: RGB image: R=classID, G+B=instanceID (up to 65535 instances).
 *             Requires Config.bEnableInstanceOutput = true. Skipped if disabled.
 * Colorized:  Palette-mapped visualization
 */
UENUM(BlueprintType)
enum class ESemanticOutputType : uint8
{
    //~ Raw
    ClassID         UMETA(DisplayName = "Class ID (Grayscale)"),
    InstanceID      UMETA(DisplayName = "Instance ID (RGB: R=class, GB=instance)"),

    //~ Processed
    Colorized       UMETA(DisplayName = "Colorized")
};

/** One output of a semantic segmentation sensor: its class ids, its instance ids or its colorized
 *  image. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FSemanticOutputConfig
{
    GENERATED_BODY()

    /** Write this output. Off, or with an empty Subfolder, nothing is written for it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    bool bEnabled = true;

    /** The output's channel: the folder the file sink writes it to, under the sensor's export folder.
     *  Empty: nothing is written. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    FString Subfolder;

    /** What this output writes: the class-id image, the instance-id image (R = class, G and B =
     *  instance; skipped, with a Warning, unless the sensor's Config.bEnableInstanceOutput is on), or
     *  the palette-colorized image. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    ESemanticOutputType OutputType = ESemanticOutputType::ClassID;

    /** The image file format. PNG (the default) and BMP keep the ids exact; JPG changes them, and EXR
     *  writes them as 0-1 floats. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    EImageExportFormat Format = EImageExportFormat::PNG;

    /** JPG quality, read only for JPG and passed to the engine unchanged: 40-100 as given (higher
     *  is sharper and bigger), 0 means 85, 1 means 100, 2-39 and below 0 mean 40, above 100 means
     *  100. The editor limits it to 1-100. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (ClampMin = "1", ClampMax = "100",
                EditCondition = "Format == EImageExportFormat::JPG", EditConditionHides))
    int32 Quality = 90;

    FSemanticOutputConfig() = default;

    FSemanticOutputConfig(bool bInEnabled, const FString& InSubfolder,
                          ESemanticOutputType InType, EImageExportFormat InFormat = EImageExportFormat::PNG)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType), Format(InFormat) {}

    /** Whether this output writes anything.
     *  @return true when enabled with a non-empty Subfolder (an InstanceID output also needs the
     *          sensor's instance output on, which this does not check). */
    bool IsValid() const { return bEnabled && !Subfolder.IsEmpty(); }

    /** The file extension of Format.
     *  @return "png", "jpg", "exr" or "bmp"; "png" for another value. */
    FString GetExtension() const
    {
        switch (Format)
        {
            case EImageExportFormat::PNG: return TEXT("png");
            case EImageExportFormat::JPG: return TEXT("jpg");
            case EImageExportFormat::EXR: return TEXT("exr");
            case EImageExportFormat::BMP: return TEXT("bmp");
            default: return TEXT("png");
        }
    }
};

// ============================================================================
// DVSSensor Output Types (Unified)
// ============================================================================

/**
 * EDVSOutputType
 *
 * Unified output types for DVSSensor.
 *
 * Event outputs: Format embedded in type name (Binary or CSV)
 * Image outputs: Format selectable (PNG, JPG, etc.)
 */
UENUM(BlueprintType)
enum class EDVSOutputType : uint8
{
    //~ Raw event data
    EventsBinary        UMETA(DisplayName = "Events (Binary)"),
    EventsCSV           UMETA(DisplayName = "Events (CSV)"),

    //~ Reference/Processed images
    SourceRGB           UMETA(DisplayName = "Source RGB"),
    Visualization       UMETA(DisplayName = "Event Visualization"),

    //~ APPEND-ONLY BELOW THIS LINE. FDVSOutputConfig is a UPROPERTY on
    //~ UDVSSensor::Outputs and is serialized into Blueprint assets (BP_EventSensor
    //~ and its variants) by ordinal, not by name. Inserting a value above would
    //~ silently retype every already-saved output config on load — a CSV lane
    //~ would come back as something else with no error.
    EventsEVT2          UMETA(DisplayName = "Events (Prophesee EVT2)")
};

/** One output of a DVS (event camera) sensor: its events in one of three formats, the source RGB
 *  image, or the event visualization. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FDVSOutputConfig
{
    GENERATED_BODY()

    /** Write this output. Off, or with an empty Subfolder, nothing is written for it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    bool bEnabled = true;

    /** The output's channel: the folder the file sink writes it to, under the sensor's export folder.
     *  Empty: nothing is written. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    FString Subfolder;

    /** What this output writes: each batch's events (binary .dvs, CSV or Prophesee EVT2; a batch with
     *  no events writes no file), the source RGB image, or the event visualization. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    EDVSOutputType OutputType = EDVSOutputType::EventsBinary;

    /** Image format (SourceRGB and Visualization only). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (EditCondition = "OutputType == EDVSOutputType::SourceRGB || OutputType == EDVSOutputType::Visualization",
                EditConditionHides))
    EImageExportFormat ImageFormat = EImageExportFormat::PNG;

    /** Image quality (SourceRGB and Visualization with JPG only). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (ClampMin = "1", ClampMax = "100",
                EditCondition = "ImageFormat == EImageExportFormat::JPG && (OutputType == EDVSOutputType::SourceRGB || OutputType == EDVSOutputType::Visualization)",
                EditConditionHides))
    int32 Quality = 90;

    FDVSOutputConfig() = default;

    FDVSOutputConfig(bool bInEnabled, const FString& InSubfolder, EDVSOutputType InType)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType) {}

    FDVSOutputConfig(bool bInEnabled, const FString& InSubfolder, EDVSOutputType InType,
                     EImageExportFormat InFormat, int32 InQuality = 90)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType)
        , ImageFormat(InFormat), Quality(InQuality) {}

    /** Whether this output writes anything.
     *  @return true when enabled with a non-empty Subfolder. */
    bool IsValid() const { return bEnabled && !Subfolder.IsEmpty(); }
    /** Whether this output writes events.
     *  @return true for EventsBinary, EventsCSV and EventsEVT2. */
    bool IsEventOutput() const
    {
        return OutputType == EDVSOutputType::EventsBinary
            || OutputType == EDVSOutputType::EventsCSV
            || OutputType == EDVSOutputType::EventsEVT2;
    }
    /** Whether this output writes images.
     *  @return true for every type that is not an event output (SourceRGB, Visualization). */
    bool IsImageOutput() const { return !IsEventOutput(); }

    /** The file extension of this output.
     *  @return "dvs", "csv" or "evt2" for the event types; for an image type ImageFormat's ("png",
     *          "jpg", "exr", "bmp"; "png" for another value). */
    FString GetExtension() const
    {
        switch (OutputType)
        {
            case EDVSOutputType::EventsBinary: return TEXT("dvs");
            case EDVSOutputType::EventsCSV: return TEXT("csv");
            // Not ".raw": that extension is claimed by the Prophesee RAW *container*
            // (a text header followed by EVT2 payload). This writes bare EVT2 words,
            // which the reader side detects by content probing.
            case EDVSOutputType::EventsEVT2: return TEXT("evt2");
            default:
                switch (ImageFormat)
                {
                    case EImageExportFormat::PNG: return TEXT("png");
                    case EImageExportFormat::JPG: return TEXT("jpg");
                    case EImageExportFormat::EXR: return TEXT("exr");
                    case EImageExportFormat::BMP: return TEXT("bmp");
                    default: return TEXT("png");
                }
        }
    }
};

// ============================================================================
// OpticalFlowSensor Output Types (Unified)
// ============================================================================

/**
 * EOpticalFlowOutputType
 *
 * FlowRawEXR:    4-channel float RGBA: R=dx, G=dy in pixel displacement, B=0, A=1. ML-ready.
 * FlowFLO:       Middlebury .flo format (widely supported by flow evaluation tools).
 * FlowColorized: HSV color-wheel visualization (angle=direction, saturation=magnitude).
 */
UENUM(BlueprintType)
enum class EOpticalFlowOutputType : uint8
{
    FlowRawEXR      UMETA(DisplayName = "Flow Raw (EXR, float RGBA: R=dx, G=dy)"),
    FlowFLO         UMETA(DisplayName = "Flow FLO (Middlebury format)"),
    FlowColorized   UMETA(DisplayName = "Flow Colorized (HSV wheel)")
};

/** One output of an optical-flow sensor: the raw flow (EXR), a Middlebury .flo file, or the
 *  colour-wheel image. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FOpticalFlowOutputConfig
{
    GENERATED_BODY()

    /** Write this output. Off, or with an empty Subfolder, nothing is written for it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    bool bEnabled = true;

    /** The output's channel: the folder the file sink writes it to, under the sensor's export folder.
     *  Empty: nothing is written. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    FString Subfolder;

    /** What this output writes: the flow as a float RGBA EXR (R = dx, G = dy in pixels, B = 0, A = 1),
     *  a Middlebury .flo file, or the colour-wheel image (hue = direction, saturation = magnitude). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    EOpticalFlowOutputType OutputType = EOpticalFlowOutputType::FlowRawEXR;

    /** Image format for colorized output only. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (EditCondition = "OutputType == EOpticalFlowOutputType::FlowColorized",
                EditConditionHides))
    EImageExportFormat ImageFormat = EImageExportFormat::PNG;

    /** JPG quality of the colorized output, read only for JPG and passed to the engine unchanged:
     *  40-100 as given (higher is sharper and bigger), 0 means 85, 1 means 100, 2-39 and below 0
     *  mean 40, above 100 means 100. The editor limits it to 1-100. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (ClampMin = "1", ClampMax = "100",
                EditCondition = "OutputType == EOpticalFlowOutputType::FlowColorized && ImageFormat == EImageExportFormat::JPG",
                EditConditionHides))
    int32 Quality = 90;

    FOpticalFlowOutputConfig() = default;

    FOpticalFlowOutputConfig(bool bInEnabled, const FString& InSubfolder, EOpticalFlowOutputType InType)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType) {}

    /** Whether this output writes anything.
     *  @return true when enabled with a non-empty Subfolder. */
    bool IsValid() const { return bEnabled && !Subfolder.IsEmpty(); }

    /** The file extension of this output.
     *  @return "exr" for FlowRawEXR, "flo" for FlowFLO, ImageFormat's for FlowColorized ("png",
     *          "jpg", "exr", "bmp"; "png" for another value); "exr" for another type. */
    FString GetExtension() const
    {
        switch (OutputType)
        {
            case EOpticalFlowOutputType::FlowRawEXR: return TEXT("exr");
            case EOpticalFlowOutputType::FlowFLO: return TEXT("flo");
            case EOpticalFlowOutputType::FlowColorized:
                switch (ImageFormat)
                {
                    case EImageExportFormat::PNG: return TEXT("png");
                    case EImageExportFormat::JPG: return TEXT("jpg");
                    case EImageExportFormat::EXR: return TEXT("exr");
                    case EImageExportFormat::BMP: return TEXT("bmp");
                    default: return TEXT("png");
                }
            default: return TEXT("exr");
        }
    }
};

// ============================================================================
// LiDARSensor Output Types
// ============================================================================

/**
 * ELiDAROutputType
 *
 * PointCloudBin:   KITTI binary format (x,y,z,intensity as float32).
 *                  The standard for ML pipelines (OpenPCDet, MMDetection3D).
 * PointCloudCSV:   Full-fidelity CSV with all per-point fields (position,
 *                  normals, intensity, incidence angle, class, instance, color).
 *                  Canonical source of truth for Python conversion to PLY,
 *                  PCD, LAS, or any other format.
 * SemanticLabels:  SemanticKITTI .label format (uint32 per point:
 *                  lower 16 bits = semantic ID, upper 16 bits = instance ID).
 */
UENUM(BlueprintType)
enum class ELiDAROutputType : uint8
{
    PointCloudBin       UMETA(DisplayName = "Point Cloud (KITTI .bin)"),
    PointCloudCSV       UMETA(DisplayName = "Point Cloud (CSV)"),
    SemanticLabels      UMETA(DisplayName = "Semantic Labels (.label)")
};

/** One output of a LiDAR sensor: its point cloud (KITTI .bin or CSV) or its SemanticKITTI labels. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FLiDAROutputConfig
{
    GENERATED_BODY()

    /** Write this output. Off, or with an empty Subfolder, nothing is written for it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    bool bEnabled = true;

    /** The output's channel: the folder the file sink writes it to, under the sensor's export folder.
     *  Empty: nothing is written. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    FString Subfolder;

    /** What this output writes per scan: KITTI .bin (x, y, z, intensity as float32), the full
     *  per-point CSV, or SemanticKITTI .label (class in the low 16 bits, instance in the high 16). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    ELiDAROutputType OutputType = ELiDAROutputType::PointCloudBin;

    FLiDAROutputConfig() = default;

    FLiDAROutputConfig(bool bInEnabled, const FString& InSubfolder, ELiDAROutputType InType)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType) {
    }

    /** Whether this output writes anything.
     *  @return true when enabled with a non-empty Subfolder. */
    bool IsValid() const { return bEnabled && !Subfolder.IsEmpty(); }

    /** The file extension of this output.
     *  @return "bin" for PointCloudBin, "csv" for PointCloudCSV, "label" for SemanticLabels; "bin"
     *          for another type. */
    FString GetExtension() const
    {
        switch (OutputType)
        {
        case ELiDAROutputType::PointCloudBin: return TEXT("bin");
        case ELiDAROutputType::PointCloudCSV: return TEXT("csv");
        case ELiDAROutputType::SemanticLabels: return TEXT("label");
        default: return TEXT("bin");
        }
    }
};

// ============================================================================
// ThermalSensor Output Types
// ============================================================================

/**
 * EThermalColorPalette
 *
 * False-color palettes for thermal visualization output.
 */
UENUM(BlueprintType)
enum class EThermalColorPalette : uint8
{
    WhiteHot    UMETA(DisplayName = "White Hot"),
    BlackHot    UMETA(DisplayName = "Black Hot"),
    Ironbow     UMETA(DisplayName = "Ironbow"),
    Rainbow     UMETA(DisplayName = "Rainbow")
};

/**
 * EThermalOutputType
 *
 * TemperatureRawEXR:  4-channel float RGBA, R=G=B= the output's DebugChannel in its own unit
 *                     (°C for the default, the apparent temperature), A=1. ML-ready.
 * TemperatureNorm16:  an 8-bit RGBA PNG carrying a 16-bit value, R=high byte, G=low byte, B=0
 *                     (same encoding as depth).
 * Grayscale8:         8-bit grayscale simulating uncalibrated thermal camera.
 * Colorized:          False-color visualization (WhiteHot, BlackHot, Ironbow, Rainbow).
 */
UENUM(BlueprintType)
enum class EThermalOutputType : uint8
{
    TemperatureRawEXR   UMETA(DisplayName = "Raw (EXR, float — values in the channel's native unit)"),
    /** The channel over its display range as a 16-bit value packed into an 8-bit PNG: R = high byte,
     *  G = low byte, B = 0 (NaN is 0). Not a 16-bit PNG. */
    TemperatureNorm16   UMETA(DisplayName = "Normalized (16-bit value in 8-bit PNG R+G, channel range -> 0..65535)"),
    Grayscale8          UMETA(DisplayName = "Grayscale 8-bit (PNG, channel range -> 0..255)"),
    Colorized           UMETA(DisplayName = "Colorized (false-color PNG, channel range -> palette)")
};

// EThermalDebugChannel (M3.10.7)
//
// Which per-pixel quantity an FThermalOutputConfig visualizes. All of these are
// already computed every frame — picking a non-default channel just points the
// exporter at a different cached array (and at a channel-appropriate display range
// for the normalized/colorized outputs).
//
//   ApparentTemperature  - what the LWIR camera sees, °C (default — the original behaviour).
//   SurfaceTemperature   - the physical surface temperature before the (1-ε) reflected-sky mix, °C.
//   Emissivity           - per-pixel IR emissivity ε [0..1]: the one in force, which on a mirroring pixel falls
//                          toward a grazing view (RS ADR-0060).
//   SkyViewFactor        - per-pixel sky-view factor F_sky [0..1] (material mode: min((1+n·up)/2, env SkyOpenness)).
//                          MEANING UNCHANGED by ADR-0032 — no graph edit was made, so this is still the
//                          CLAMPED value, not a purely geometric one. What is new is that the CPU also
//                          INVERTS it to a surface tilt (`cos β = 2·F_sky − 1`) to pick the reflected sky,
//                          which is exact only where the effective openness is 1 (every outdoor profile);
//                          see RS::Thermal::CosTiltFromSkyViewFactor for the bias where it is not.
//   ApparentMinusSurface - ApparentTemperature − SurfaceTemperature, °C — the reflected-environment shift
//                          (≈0 on high-ε surfaces, noticeably negative on shiny ones under a cold sky).
//   HeatingRate          - per-pixel d(ApparentTemperature)/dt in °C per *simulated* minute (i.e. it follows
//                          the thermal clock, not wall-clock): warming is positive, cooling negative.
//                          NaN on the first frame, while physics is frozen, or where the previous frame was NaN.
/** Which per-pixel quantity a thermal output writes: the apparent temperature (the default), the
 *  surface temperature, emissivity, sky-view factor, the reflected-sky shift, the heating rate, the
 *  measured temperature, the material-type id or the temperature of what the surface reflects. */
UENUM(BlueprintType)
enum class EThermalDebugChannel : uint8
{
    ApparentTemperature   UMETA(DisplayName = "Apparent Temperature (°C, default)"),
    SurfaceTemperature    UMETA(DisplayName = "Surface Temperature (°C, pre-reflection)"),
    Emissivity            UMETA(DisplayName = "Emissivity (0..1)"),
    /** The F_sky the render used, not a purely geometric one: in material mode min((1 + n·up)/2,
     *  the environment's sky openness); in stencil mode the openness alone (0 where unlabeled). NaN on
     *  a mirroring pixel (RS ADR-0060), whose reflection it does not describe: ReflectedTemperature does. */
    SkyViewFactor         UMETA(DisplayName = "Sky-View Factor (0..1)"),
    ApparentMinusSurface  UMETA(DisplayName = "Apparent − Surface (°C, reflected-sky shift)"),
    /** d(apparent temperature)/dt per minute of thermal-clock time. NaN on the first frame, while the
     *  thermal clock has not moved since the last frame, and where either frame is NaN. */
    HeatingRate           UMETA(DisplayName = "Heating Rate (°C / simulated minute)"),
    MeasuredTemperature   UMETA(DisplayName = "Measured Temperature (°C, after DetectorStack)"),
    //~ A new channel goes LAST (UENUM serialized by value; inserting mid-list would shift
    //~ existing FThermalOutputConfig.DebugChannel values in saved assets).
    /** The material-type id: 0 background, 1 untyped, 2 + index a library type (ADR-0023). */
    MaterialType          UMETA(DisplayName = "Material Type (categorical id, ADR-0023)"),
    /** The temperature of the radiance each surface reflects, T_env in
     *  L = emissivity * B(T_surface) + (1 - emissivity) * B(T_env), a mirroring surface's too (RS ADR-0060). NaN where there is
     *  no surface. */
    ReflectedTemperature  UMETA(DisplayName = "Reflected Environment Temperature (°C)")
};

/** One output of a thermal sensor: one per-pixel quantity (DebugChannel), written raw or as an
 *  image. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalOutputConfig
{
    GENERATED_BODY()

    /** Write this output. Off, or with an empty Subfolder, nothing is written for it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    bool bEnabled = true;

    /** The output's channel: the folder the file sink writes it to, under the sensor's export folder.
     *  Empty: nothing is written. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    FString Subfolder;

    /** How DebugChannel is written: as a raw float EXR (the values as they are), as a 16-bit value in
     *  an 8-bit PNG's R and G or an 8-bit grey PNG over the channel's display range, or as a false-colour
     *  image in the sensor's palette (MaterialType: a fixed categorical palette). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    EThermalOutputType OutputType = EThermalOutputType::TemperatureRawEXR;

    /** Which per-pixel quantity this output visualizes. Default = apparent
     *  temperature (the original behaviour). Non-default channels reuse the same
     *  EXR / packed-16-bit / grayscale / colorized encoding, with a range appropriate to
     *  the channel (temperatures use the sensor's display window, Manual or AGC;
     *  emissivity / sky-view are 0..1; Apparent−Surface is ±5 °C; the heating rate
     *  ±2 °C per simulated minute; the material type 0 to the number of library
     *  types + 2). A raw EXR has no range. See also the
     *  sensor's `bExportAllDebugChannels` for a one-shot dump of every channel. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output")
    EThermalDebugChannel DebugChannel = EThermalDebugChannel::ApparentTemperature;

    /** Image format for Colorized output only. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (EditCondition = "OutputType == EThermalOutputType::Colorized",
                EditConditionHides))
    EImageExportFormat ImageFormat = EImageExportFormat::PNG;

    /** JPG quality of the colorized output, read only for JPG and passed to the engine unchanged:
     *  40-100 as given (higher is sharper and bigger), 0 means 85, 1 means 100, 2-39 and below 0
     *  mean 40, above 100 means 100. The editor limits it to 1-100. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Output",
        meta = (ClampMin = "1", ClampMax = "100",
                EditCondition = "OutputType == EThermalOutputType::Colorized && ImageFormat == EImageExportFormat::JPG",
                EditConditionHides))
    int32 Quality = 90;

    FThermalOutputConfig() = default;

    FThermalOutputConfig(bool bInEnabled, const FString& InSubfolder, EThermalOutputType InType)
        : bEnabled(bInEnabled), Subfolder(InSubfolder), OutputType(InType) {}

    /** Whether this output writes anything.
     *  @return true when enabled with a non-empty Subfolder. */
    bool IsValid() const { return bEnabled && !Subfolder.IsEmpty(); }

    /** Short label for a debug channel — used to name auto-generated `debug_<label>/`
     *  subfolders when the sensor's `bExportAllDebugChannels` is on.
     *  @param Channel  The channel.
     *  @return Its label ("surface_temp", "emissivity", ...); "apparent_temp" for
     *          ApparentTemperature and for a value that is none of the channels. */
    static FString GetDebugChannelLabel(EThermalDebugChannel Channel)
    {
        switch (Channel)
        {
            case EThermalDebugChannel::SurfaceTemperature:   return TEXT("surface_temp");
            case EThermalDebugChannel::Emissivity:           return TEXT("emissivity");
            case EThermalDebugChannel::SkyViewFactor:        return TEXT("sky_view_factor");
            case EThermalDebugChannel::ApparentMinusSurface: return TEXT("apparent_minus_surface");
            case EThermalDebugChannel::HeatingRate:          return TEXT("heating_rate");
            case EThermalDebugChannel::MeasuredTemperature:  return TEXT("measured_temp");
            case EThermalDebugChannel::MaterialType:         return TEXT("material_type");
            case EThermalDebugChannel::ReflectedTemperature: return TEXT("reflected_env_temp");
            case EThermalDebugChannel::ApparentTemperature:  default: return TEXT("apparent_temp");
        }
    }

    /** The channel's values are degrees Celsius (an absolute temperature, not a difference):
     *  what a raw EXR of it is tagged as for sinks (ESensorPixelEncoding::FloatCelsius).
     *  @param Channel  The channel.
     *  @return true for ApparentTemperature, SurfaceTemperature, MeasuredTemperature and
     *          ReflectedTemperature; false for the rest (ApparentMinusSurface is a difference, HeatingRate a rate). */
    static bool IsCelsiusChannel(EThermalDebugChannel Channel)
    {
        return Channel == EThermalDebugChannel::ApparentTemperature
            || Channel == EThermalDebugChannel::SurfaceTemperature
            || Channel == EThermalDebugChannel::MeasuredTemperature
            || Channel == EThermalDebugChannel::ReflectedTemperature;
    }

    /** The file extension of this output.
     *  @return "exr" for TemperatureRawEXR, "png" for TemperatureNorm16 and Grayscale8, ImageFormat's
     *          for Colorized ("png", "jpg", "exr", "bmp"; "png" for another value); "exr" for another
     *          type. */
    FString GetExtension() const
    {
        switch (OutputType)
        {
            case EThermalOutputType::TemperatureRawEXR: return TEXT("exr");
            case EThermalOutputType::TemperatureNorm16:
            case EThermalOutputType::Grayscale8: return TEXT("png");
            case EThermalOutputType::Colorized:
                switch (ImageFormat)
                {
                    case EImageExportFormat::PNG: return TEXT("png");
                    case EImageExportFormat::JPG: return TEXT("jpg");
                    case EImageExportFormat::EXR: return TEXT("exr");
                    case EImageExportFormat::BMP: return TEXT("bmp");
                    default: return TEXT("png");
                }
            default: return TEXT("exr");
        }
    }
};

// ============================================================================
// Output Helpers
// ============================================================================

namespace SensorOutputHelpers
{
    /** Get subfolders from unified configs
     *  @param Configs            The sensor's output configs; only the valid ones (IsValid) count.
     *  @param MetadataSubfolder  Also listed when not empty.
     *  @return Each such Subfolder once, compared ignoring case (a TSet<FString>), in no promised
     *          order. */
    REALISTICSENSORS_API TArray<FString> GetOutputSubfolders(
        const TArray<FDepthSensorOutputConfig>& Configs,
        const FString& MetadataSubfolder = FString());

    /** As the FDepthSensorOutputConfig overload, for a segmentation sensor's outputs.
     *  @param Configs            The sensor's output configs; only the valid ones (IsValid) count.
     *  @param MetadataSubfolder  Also listed when not empty.
     *  @return As the FDepthSensorOutputConfig overload's. */
    REALISTICSENSORS_API TArray<FString> GetOutputSubfolders(
        const TArray<FSemanticOutputConfig>& Configs,
        const FString& MetadataSubfolder = FString());

    /** As the FDepthSensorOutputConfig overload, for a DVS sensor's outputs.
     *  @param Configs            The sensor's output configs; only the valid ones (IsValid) count.
     *  @param MetadataSubfolder  Also listed when not empty.
     *  @return As the FDepthSensorOutputConfig overload's. */
    REALISTICSENSORS_API TArray<FString> GetOutputSubfolders(
        const TArray<FDVSOutputConfig>& Configs,
        const FString& MetadataSubfolder = FString());

    /** As the FDepthSensorOutputConfig overload, for an optical-flow sensor's outputs.
     *  @param Configs            The sensor's output configs; only the valid ones (IsValid) count.
     *  @param MetadataSubfolder  Also listed when not empty.
     *  @return As the FDepthSensorOutputConfig overload's. */
    REALISTICSENSORS_API TArray<FString> GetOutputSubfolders(
        const TArray<FOpticalFlowOutputConfig>& Configs,
        const FString& MetadataSubfolder = FString());

    /** As the FDepthSensorOutputConfig overload, for a LiDAR sensor's outputs.
     *  @param Configs            The sensor's output configs; only the valid ones (IsValid) count.
     *  @param MetadataSubfolder  Also listed when not empty.
     *  @return As the FDepthSensorOutputConfig overload's. */
    REALISTICSENSORS_API TArray<FString> GetOutputSubfolders(
        const TArray<FLiDAROutputConfig>& Configs,
        const FString& MetadataSubfolder = FString());

    /** As the FDepthSensorOutputConfig overload, for a thermal sensor's outputs.
     *  @param Configs            The sensor's output configs; only the valid ones (IsValid) count.
     *  @param MetadataSubfolder  Also listed when not empty.
     *  @return As the FDepthSensorOutputConfig overload's. */
    REALISTICSENSORS_API TArray<FString> GetOutputSubfolders(
        const TArray<FThermalOutputConfig>& Configs,
        const FString& MetadataSubfolder = FString());
}
