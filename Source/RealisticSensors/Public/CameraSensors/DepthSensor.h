#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Core/CapturedFrameStore.h"
#include "Core/SensorOutputTypes.h"
#include "DepthSensor.generated.h"

/** What a depth frame's computing found besides its records, for the frame's delivery (FCameraFrameOutput::Extension,
 *  UDepthSensor::DeliverFrameMetadata and OnFrameDelivered). Plain values. */
struct FDepthFrameResult : FCameraFrameExtension
{
    /** The frame's `depth_stats`, cm: its nearest and farthest depth, or an earlier frame's (FDepthRangeMemory). */
    float DetectedMinDepth = 0.0f;
    float DetectedMaxDepth = 0.0f;
    /** The frame had an output, or a live view, that maps depth through the range, and the range it was captured with
     *  is not one (UDepthSensor::IsDepthRangeUsable): skipped. The delivery says so, once per session. */
    bool bRangeNotUsable = false;
    /** That range: the Config.MinDepth and Config.MaxDepth the frame was captured with. */
    float ConfigMinDepth = 0.0f;
    float ConfigMaxDepth = 0.0f;
};

/** The detected depth range kept from one frame to the next (a frame with fewer than two distinct depths keeps the
 *  earlier one): touched only by the depth sensor's frame computings, one at a time in frame order on the frame
 *  worker, never by the game thread while a frame is in flight. */
struct FDepthRangeMemory
{
    /** cm; 0 before the first frame that has a range. */
    float MinDepth = 0.0f;
    float MaxDepth = 0.0f;
};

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
 *
 * Its frames are computed on the camera base's frame worker (RS ADR-0049): the game thread polls the readback
 * (GatherFrame), a pool thread makes the images, the detected range and the live view's pixels (ComputeFrame), and the
 * game thread hands them to the sinks one capture later (UCameraSensorBase::ComputesFramesOnWorker).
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
    /** Hands the detected range the properties hold to the frame computings (RangeMemory), then the base's init. */
    virtual void InitializeSensor() override;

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
    // NOTE: a frame is written with the Config, RGBExposure and Outputs in force when it was CAPTURED
    // (FDepthFrameSettings): a change applies from the next capture, not to the frames still in readback.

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
    // and IMU); this one counts from the component's creation (DepthSensor.cpp OnFrameDelivered
    // is its only write).
    /** Frames this sensor exported (its GPU readback landed and its outputs were handed to the
     *  sinks: counted at that delivery), since the component was created: never reset (a known bug).
     *  Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

    /** The nearest depth in the last delivered frame, cm, over pixels between 0 and 1e6 cm (sky
     *  counts where it reads 65504: see LastDetectedMaxDepth). Kept from an earlier frame when a frame has fewer than two
     *  distinct depths. Also its metadata's `depth_stats.detected_min_depth`. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float LastDetectedMinDepth = 0.0f;

    /** The farthest depth in the last delivered frame, cm, as LastDetectedMinDepth: 65504 for a
     *  frame with sky where the target saturates there (measured on D3D12, RGBA16f); a target that
     *  saturates to infinity leaves the sky out. Also its metadata's
     *  `depth_stats.detected_max_depth`. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float LastDetectedMaxDepth = 0.0f;

    /** Delivers the frames gathered before the session, re-arms the once-per-session Error of a range that is not
     *  usable (IsDepthRangeUsable), then the base's session start. */
    virtual void OnRecordingSessionStarted() override;

protected:
    virtual void TeardownSensor() override;

    /** Record this frame's Outputs, Config and RGBExposure (CapturedFrames), after the base's settings. */
    virtual void RecordFrameSettings(int64 Frame) override;
    /** A frame dropped by the session's backlog policy: its copy goes with the base's. */
    virtual void ReleaseFrameSettings(int64 Frame) override;

    // Visualization
    virtual bool SupportsVisualization() const override { return true; }

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    /** The base's, and the frame's own `depth_stats` (DeliveringResult): only inside a frame's delivery. */
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;

    /** Depth frames are computed on the frame worker. */
    virtual bool ComputesFramesOnWorker() const override { return true; }
    /** Poll the frame's readback raw (PollAsyncRawFrameForFrame: the bytes handed over, nothing converted here), take
     *  its capture-time copy, and hand back ComputeFrame over them. A frame with no copy is refused (an Error). */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FCameraFrameCompute& OutCompute) override;
    /** The base's metadata step, with the frame's own FDepthFrameResult for PopulateFrameMetadata. */
    virtual void DeliverFrameMetadata(const FCameraFrameOutput& Output, TArray<FString>&& OutputFiles) override;
    /** The Blueprint counters from the delivered frame, and the once-per-session Error of a range that is not usable. */
    virtual void OnFrameDelivered(const FCameraFrameOutput& Output) override;

    /** What a frame's computing reads of the sensor, copied at the frame's capture. */
    struct FDepthFrameSettings
    {
        TArray<FDepthSensorOutputConfig> Outputs;
        FDepthConfig Config;
        float RGBExposure = 0.0f;
    };

    /** Each frame captured and not yet exported, with its settings (RecordFrameSettings), as the base keeps its own
     *  (UCameraSensorBase::CapturedFrameSettings, the same capacity). Emptied at teardown; a frame number that comes
     *  round again after a readback reset is re-captured, which replaces its entry. */
    TCapturedFrameStore<FDepthFrameSettings> CapturedFrames{2 * FSensorAsyncReadback::MaxPendingRequests};

private:
    /** What one frame's computing owns: everything GatherFrame read for it, by value, and the range memory only the
     *  computings touch. */
    struct FDepthFrameInput
    {
        /** The frame's own timing (its readback's). */
        FSensorTimingInfo Timing;
        /** Its capture-time copy. */
        FDepthFrameSettings Settings;
        /** The raster it was captured at (GetFrameRaster of Timing). */
        FIntPoint Raster = FIntPoint::ZeroValue;
        /** The live view was on at its gather: make its pixels. */
        bool bVisualize = false;
        /** The polled frame as it landed, unconverted: HDR bytes (GatherFrame checks), scene colour with the depth
         *  (cm) in alpha. */
        FSensorReadbackFrame Pixels;
        /** The sensor's RangeMemory. */
        TSharedPtr<FDepthRangeMemory, ESPMode::ThreadSafe> RangeMemory;
    };

    /** One frame's computing, on any thread (the frame worker's rule: reads In alone; RangeMemory is the computings'
     *  own). The landed bytes widened, the depth taken out of alpha, the detected range (kept in RangeMemory), then one
     *  image record per output of the frame's settings, in their order, and the live view's pixels when In.bVisualize.
     *  Outputs that need the same pixels share one payload (two RGB outputs their tonemap; the colorized output and
     *  the live view). A range that is not usable skips the outputs that need it: FDepthFrameResult::bRangeNotUsable. */
    static FCameraFrameOutput ComputeFrame(FDepthFrameInput&& In);

    /** Whether Range can normalize depth: MinDepth < MaxDepth, both finite. Checked for each frame, on the values it was
     *  captured with, so it sees a range set at any time (configure_sensor, Blueprint), not only the one at the first
     *  InitializeSensor: a session end does not shut a sensor down, so the next session does not initialize it again. A
     *  range that is not one maps every depth to one value, so the 16-bit, 8-bit and colorized PNGs and the
     *  visualization were written flat with no log line (testbed 2.1i): they are skipped, with ONE Error per session
     *  (and per initialization) naming both values (OnFrameDelivered); the raw outputs still write.
     *  Test: RealisticSensors.Depth.Range.DegenerateSkipsNormalizedOutputs. */
    static bool IsDepthRangeUsable(const FDepthConfig& Range);

    /** A range that is not usable was reported in this session (OnFrameDelivered). */
    bool bReportedDegenerateRange = false;

    /** The detected range the frame computings keep between frames. Made from LastDetectedMinDepth / LastDetectedMaxDepth
     *  at each initialization (nothing is in flight then, so they hold what the last computing left, or what a
     *  duplicated component was given); like them it is never reset. */
    TSharedRef<FDepthRangeMemory, ESPMode::ThreadSafe> RangeMemory = MakeShared<FDepthRangeMemory, ESPMode::ThreadSafe>();

    /** The frame whose metadata is being written (DeliverFrameMetadata); null outside it. */
    const FDepthFrameResult* DeliveringResult = nullptr;
};
