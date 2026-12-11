#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Core/SensorOutputTypes.h"
#include "DepthSensor.generated.h"

/**
 * UDepthSensor
 *
 * Combined RGB + Depth sensor using single SCS_SceneColorSceneDepth capture.
 * Efficiently captures both color and depth data simultaneously.
 *
 * OUTPUT STRUCTURE:
 *   BasePath/
 *    raw/             # Raw depth (EXR)
 *    raw_colorized/   # False-color depth visualization
 *    rgb/             # RGB images
 *    metadata/        # Per-frame JSON
 *    sensor_config.json
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UDepthSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    UDepthSensor();

    // ========================================================================
    // UCameraSensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::DepthCamera; }
    virtual bool ExportReadbackFrame(const FReadbackFrame& Frame) override;

    /**
     * Reset to recommended defaults for depth sensing.
     *
     * Sets CaptureSource to SCS_SceneColorSceneDepth for combined RGB+Depth.
     * Also initializes default output configurations.
     */
    virtual void ApplyRecommendedDefaults() override;

    // ========================================================================
    // Depth Configuration
    // ========================================================================

    /** The range (cm) and colours of the normalized depth outputs and the visualization
     *  (FDepthConfig); the raw EXR and the RGB outputs use none of it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FDepthConfig Config;

    // ========================================================================
    // Output Configuration (Unified)
    // ========================================================================

    /** Exposure multiplier for the RGB outputs: scene colour x this. PNG, JPG and BMP are then
     *  Reinhard tone-mapped with gamma 2.2, and 0 there means an automatic exposure per frame; an
     *  EXR RGB output is written linear, and 0 there means unscaled (x1). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", meta = (ClampMin = "0.0", ClampMax = "10.0"))
    float RGBExposure = 0.0f;

    /** Unified output configurations for RGB and depth data. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (TitleProperty = "Subfolder"))
    TArray<FDepthSensorOutputConfig> Outputs;

    //~ ========================================================================
    //~ Statistics
    //~ ========================================================================

    // FIXME: never reset. Every other sensor's FramesExported restarts at InitializeSensor
    // (OpticalFlowSensor.cpp InitializeSensor, the same for the cube, segmentation, thermal, LiDAR
    // and IMU); this one counts from the component's creation (DepthSensor.cpp ExportReadbackFrame
    // is its only write).
    /** Frames this sensor exported (its GPU readback landed and its outputs were handed to the
     *  sinks), since the component was created: never reset (a known bug). Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

    /** The nearest depth in the last exported frame, cm, over pixels between 0 and 1e6 cm (sky
     *  counts where it reads 65504: see LastDetectedMaxDepth). Kept from an earlier frame when a frame has fewer than two
     *  distinct depths. Also its metadata's `depth_stats.detected_min_depth`. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float LastDetectedMinDepth = 0.0f;

    /** The farthest depth in the last exported frame, cm, as LastDetectedMinDepth: 65504 for a
     *  frame with sky where the target saturates there (measured on D3D12, RGBA16f); a target that
     *  saturates to infinity leaves the sky out. Also its metadata's
     *  `depth_stats.detected_max_depth`. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float LastDetectedMaxDepth = 0.0f;

    /** Re-arms the once-per-session Error of IsDepthRangeUsable, then the base's session start. */
    virtual void OnRecordingSessionStarted() override;

protected:
    virtual void TeardownSensor() override;

    // Visualization
    virtual bool SupportsVisualization() const override { return true; }
    virtual void GenerateVisualizationPixels(TArray<FColor>& OutPixels) override;

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;

    // Cached data
    TArray<FLinearColor> CachedHDRPixels;
    TArray<float> CachedDepth;
    TArray<FColor> CachedRGB;
    FSensorTimingInfo CachedTimingInfo;

private:
    TArray<FString> ExportOutputs(const FSensorTimingInfo& TimingInfo);
    void DetectDepthRange();

    // Each emits one image record (UCameraSensorBase::EmitImageChannel / EmitHdrChannel) and returns
    // the frame's output_files entry for it: empty unless the file sink took the record.
    FString ExportRGB(const FDepthSensorOutputConfig& Config, const FSensorTimingInfo& TimingInfo);
    FString ExportDepthRawEXR(const FString& Subfolder, const FSensorTimingInfo& TimingInfo);
    FString ExportDepthNormalized16PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo);
    FString ExportDepthNormalized8PNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo);
    FString ExportDepthColorizedPNG(const FString& Subfolder, const FSensorTimingInfo& TimingInfo);

    FDepthNormalizer GetDepthNormalizer() const { return FDepthNormalizer(Config); }

    /** Whether Config's range can normalize depth: MinDepth < MaxDepth, both finite. Checked where
     *  the normalized outputs are made (each frame's export), so it sees a range set at any time
     *  (configure_sensor, Blueprint), not only the one at the first InitializeSensor: a session end
     *  does not shut a sensor down, so the next session does not initialize it again. A range that
     *  is not one maps every depth to one value, so the 16-bit, 8-bit and colorized PNGs and the
     *  visualization were written flat with no log line (testbed 2.1i): they are skipped, with ONE
     *  Error per session (and per initialization) naming both values; the raw outputs still write.
     *  Test: RealisticSensors.Depth.Range.DegenerateSkipsNormalizedOutputs. */
    bool IsDepthRangeUsable();
    /** The degenerate range was reported in this session (IsDepthRangeUsable). */
    bool bReportedDegenerateRange = false;

    /** Seeds the caches and drives ExportOutputs against a recording sink: a readback needs a
     *  renderer the -nullrhi test world has not got. A friend is the narrower change. */
    friend class FRSSinkDepthFrameRecordsTest;
    /** Drives ExportOutputs across sessions (RealisticSensors.Depth.Range.DegenerateSkipsNormalizedOutputs). */
    friend class FRSDepthRangeDegenerateTest;
};
