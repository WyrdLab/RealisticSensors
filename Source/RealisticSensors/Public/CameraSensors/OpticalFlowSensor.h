#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Core/CapturedFrameStore.h"
#include "Core/SensorOutputTypes.h"
#include "OpticalFlowSensor.generated.h"

/**
 * FOpticalFlowConfig
 *
 * MaxFlow: The largest flow the sensor encodes, per axis, as a fraction of the
 *   image: 0.5 = half the image width in x and half its height in y, per frame.
 *   Increase for high-speed scenes; decrease for precision in slow scenes.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FOpticalFlowConfig
{
    GENERATED_BODY()

    /**
     * Largest encodable flow, per axis, as a fraction of the image: dx is cut at
     * +-MaxFlow * ImageWidth pixels and dy at +-MaxFlow * ImageHeight.
     * 0.5 = half the image per frame (good general default).
     * Lower = more precision for slow motion: flow is floored to a step of
     * MaxFlow * image size / 1024 pixels (rightward or upward flow under one
     * step reads 0; README_OpticalFlow.md "Known limits").
     * Read at InitializeSensor: a change takes effect at the next one. A value
     * that is not positive and finite is an Error there, and the default is used.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Optical Flow",
        meta = (ClampMin = "0.01", ClampMax = "2.0"))
    float MaxFlow = 0.5f;
};

/** What a flow frame's computing found besides its records, for the frame's delivery (FCameraFrameOutput::Extension,
 *  UOpticalFlowSensor::DeliverFrameMetadata and OnFrameDelivered). Plain values. */
struct FOpticalFlowFrameResult : FCameraFrameExtension
{
    /** The largest finite flow magnitude in the frame, pixels (NaN pixels left out); 0 when there is none. */
    float MaxMagnitude = 0.0f;
};

/**
 * UOpticalFlowSensor
 *
 * Camera sensor that captures per-pixel screen-space motion vectors
 * (optical flow) from UE5's velocity buffer.
 *
 * PIPELINE:
 *   A post-process material reads SceneTextures:Velocity and encodes the
 *   signed XY flow into [0,1] range via bias+scale. The sensor captures
 *   via SCS_FinalColorHDR preserving float precision. C++ decodes back
 *   to signed pixel displacements and exports in standard ML formats.
 *   Frames are computed on the camera base's frame worker (RS ADR-0049): the
 *   game thread polls the readback (GatherFrame), a pool thread decodes the
 *   flow and makes the outputs and the live view's pixels (ComputeFrame), and
 *   the game thread hands them to the sinks one capture later
 *   (UCameraSensorBase::ComputesFramesOnWorker).
 *
 * UNITS AND SIGNS (every output):
 *   flow = (pixel position now) - (pixel position in the previous frame) of the
 *   same scene point, in pixels of this image, +x right, +y DOWN (the Middlebury
 *   convention). A camera turning right (positive yaw) gives negative dx; a
 *   camera pitching up gives positive dy. The one conversion is DecodeFlowPixels.
 *
 * OUTPUT FORMATS:
 *   FlowRawEXR:  4-channel float EXR (R=dx, G=dy in pixels, B=0, A=1). Direct ML input.
 *   FlowFLO:     Middlebury .flo format (standard optical flow benchmark format).
 *   FlowColorized: HSV color-wheel visualization (angle=direction, sat=magnitude
 *                  relative to the frame's largest).
 *
 * SETUP:
 *   1. Ensure velocity pass is enabled (Project Settings > Rendering > Velocity Pass).
 *      Default is "Write during base pass" which is fine.
 *   2. The sensor auto-loads MI_OpticalFlow from plugin Content.
 *      Custom materials must encode: output = (velocity / MaxFlowScale) + 0.5,
 *      velocity being SceneTexture:Velocity (the image 2 units wide and 2 high,
 *      +y up); the sensor sets the scalar parameter MaxFlowScale = 4 * MaxFlow.
 *   3. Configure MaxFlow based on expected motion speed.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UOpticalFlowSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    UOpticalFlowSensor();

    // ========================================================================
    // UCameraSensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::OpticalFlowCamera; }
    virtual void ApplyRecommendedDefaults() override;

    //~ ========================================================================
    //~ Configuration
    //~ ========================================================================

    /** The flow's encoding limit (FOpticalFlowConfig::MaxFlow), read at InitializeSensor. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FOpticalFlowConfig Config;

    /**
     * Post-process material that reads velocity buffer and encodes to emissive.
     * Defaults to plugin's MI_OpticalFlow (also used when this is null). Override for custom
     * encoding. Read at InitializeSensor.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    TObjectPtr<UMaterialInterface> FlowMaterial;

    //~ ========================================================================
    //~ Output Configuration
    //~ ========================================================================

    /** The flow outputs, each written to its Subfolder: the raw flow EXR, a Middlebury .flo file or
     *  the colour-wheel image. Default: the EXR in raw/ and the colorized image in raw_colorized/.
     *  A frame is written with the Outputs in force when it was CAPTURED: a change applies from the
     *  next capture, not to the frames still in readback. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (TitleProperty = "Subfolder"))
    TArray<FOpticalFlowOutputConfig> Outputs;

    //~ ========================================================================
    //~ Statistics
    //~ ========================================================================

    /** Frames this sensor exported (its GPU readback landed and its outputs were handed to the
     *  sinks: counted at that delivery) since InitializeSensor; not reset by a session start.
     *  Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

    /** The largest finite flow magnitude in the last delivered frame, pixels (NaN pixels left out);
     *  also its metadata's `max_flow_magnitude_px`. 0 until the component's first delivery; not
     *  reset by InitializeSensor. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float LastMaxMagnitude = 0.0f;

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;

    /** Record this frame's Outputs and effective MaxFlow (CapturedFrames), after the base's settings. */
    virtual void RecordFrameSettings(int64 Frame) override;
    /** A frame dropped by the session's backlog policy: its copy goes with the base's. */
    virtual void ReleaseFrameSettings(int64 Frame) override;

    /** Frame 0 has no previous frame to take velocity against (1 frame). */
    virtual FSensorWarmup ComputeWarmup() const override;
    /** False, on purpose.
     *  FIXME: this sensor always keeps a view state (its image is a post-process material's), so
     *  its render is culled by the occlusion results of the previous capture and misses surfaces
     *  for a few frames after the host moves (UCameraSensorBase::CapturePasses: measured on a
     *  depth sensor, 121 to 5803 pixels in the first frame after a move). A camera cut is not the
     *  answer here: it restarts the previous-view info the flow is measured against, so a frame
     *  rendered as a cut has no flow. The proper version has to stop the engine using the old
     *  occlusion results WITHOUT a cut, or decide that flow's first frames after a move are not data. */
    virtual bool CutsCameraOnEveryRender() const override { return false; }

    // Visualization
    virtual bool SupportsVisualization() const override { return true; }

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    /** The base's, and the frame's own `max_flow_magnitude_px` (DeliveringResult): only inside a frame's delivery. */
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;

    /** Flow frames are computed on the frame worker. */
    virtual bool ComputesFramesOnWorker() const override { return true; }
    /** Poll the frame's readback raw (PollAsyncRawFrameForFrame: the bytes handed over, nothing converted here), take
     *  its capture-time copy, and hand back ComputeFrame over them. A frame with no copy is refused (an Error). */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FCameraFrameCompute& OutCompute) override;
    /** The base's metadata step, with the frame's own FOpticalFlowFrameResult for PopulateFrameMetadata. */
    virtual void DeliverFrameMetadata(const FCameraFrameOutput& Output, TArray<FString>&& OutputFiles) override;
    /** The Blueprint counters, from the delivered frame. */
    virtual void OnFrameDelivered(const FCameraFrameOutput& Output) override;

    /** What a frame's computing reads of the sensor, copied at the frame's capture. */
    struct FFlowFrameSettings
    {
        TArray<FOpticalFlowOutputConfig> Outputs;
        /** GetEffectiveMaxFlow: the limit the material that drew the frame was given, not Config.MaxFlow. */
        float MaxFlow = 0.0f;
    };

    /** Each frame captured and not yet exported, with its settings (RecordFrameSettings), as the base keeps its own
     *  (UCameraSensorBase::CapturedFrameSettings, the same capacity). Emptied at teardown; a frame number that comes
     *  round again after a readback reset is re-captured, which replaces its entry. */
    TCapturedFrameStore<FFlowFrameSettings> CapturedFrames{2 * FSensorAsyncReadback::MaxPendingRequests};

private:
    void ApplyFlowMaterial();

    /** What one frame's computing owns: everything GatherFrame read for it, by value. */
    struct FFlowFrameInput
    {
        /** The frame's own timing (its readback's). */
        FSensorTimingInfo Timing;
        /** Its capture-time copy. */
        FFlowFrameSettings Settings;
        /** The raster it was captured at (GetFrameRaster of Timing): the decode's and the .flo header's too. */
        FIntPoint Raster = FIntPoint::ZeroValue;
        /** The live view was on at its gather: make its pixels. */
        bool bVisualize = false;
        /** The polled frame as it landed, unconverted: HDR bytes (GatherFrame checks), the encoded flow. */
        FSensorReadbackFrame Pixels;
    };

    /** One frame's computing, on any thread (the frame worker's rule: reads In alone). The landed bytes widened and
     *  decoded (DecodeFlowPixels), the largest magnitude, then one record per output of the frame's settings, in their
     *  order, and the live view's pixels when In.bVisualize. Outputs that need the same pixels share one payload
     *  (the colorized output and the live view). */
    static FCameraFrameOutput ComputeFrame(FFlowFrameInput&& In);

    /** The frame whose metadata is being written (DeliverFrameMetadata); null outside it. */
    const FOpticalFlowFrameResult* DeliveringResult = nullptr;

    /** The MaxFlow this initialisation runs with: Config.MaxFlow as InitializeSensor found it,
     *  sanitised. The material's scale, the decode and sensor_config.json all use it. 0 = not
     *  initialized. */
    float AppliedMaxFlow = 0.0f;

    /** AppliedMaxFlow, or — not initialized — what InitializeSensor would take now. */
    float GetEffectiveMaxFlow() const;

    /** Reads the material's scale (FlowMID) on a real sensor under -nullrhi; a friend is the narrower change. */
    friend class FRSFlowDecodeUsesPushedScaleTest;

    /** Dynamic material instance created at init to sync MaxFlowScale parameter. */
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> FlowMID;

    // HSV color wheel for flow visualization
    static FColor FlowToColor(float Dx, float Dy, float MaxMagnitude);
    /** The colour-wheel image of a whole frame (FlowToColor per pixel, relative to MaxMagnitude). */
    static FSensorPayloadRef ColorizeFlow(const TArray<float>& FlowX, const TArray<float>& FlowY, float MaxMagnitude);

public:
    /**
     * The bytes of a Middlebury `.flo` file: "PIEH", width, height, then Width * Height (dx, dy)
     * float pairs, row-major. Public and static only so the automation tests can drive the exact
     * bytes a .flo record holds (as UDVSSensor::EncodeEventsToEvt2). FlowX and FlowY hold at
     * least Width * Height values. Test: RealisticSensors.OpticalFlow.Flo.BytesMatchTheFormat.
     *
     * @param FlowX   Per pixel dx, pixels, row-major; the first Width * Height are written.
     * @param FlowY   Per pixel dy, pixels, row-major; the first Width * Height are written.
     * @param Width   Image width, written to the header as an int32.
     * @param Height  Image height, written to the header as an int32.
     * @return 12 + 8 * Width * Height bytes: the magic as the float 202021.25 ("PIEH"), then the
     *         rest, every value in the host's byte order (little-endian on every platform RS
     *         builds for); NaNs are written as they are.
     */
    static TArray<uint8> EncodeFlo(const TArray<float>& FlowX, const TArray<float>& FlowY,
        int32 Width, int32 Height);

    /** sensor_config.json optical_flow_config.flow_convention: what every flow value means. */
    static inline const TCHAR* const FlowConvention = TEXT("px_now_minus_previous_x_right_y_down");

    /**
     * Requested when it is a positive finite number (bOutUsable true), else the default of
     * FOpticalFlowConfig (bOutUsable false). Test: RealisticSensors.OpticalFlow.MaxFlow.*.
     *
     * @param Requested   The asked-for MaxFlow, a fraction of the image.
     * @param bOutUsable  Receives true when Requested is finite and > 0.
     * @return Requested when usable; otherwise FOpticalFlowConfig's default MaxFlow (0.5).
     */
    static float SanitizeMaxFlow(float Requested, bool& bOutUsable);

    /**
     * What ApplyFlowMaterial sets the material's MaxFlowScale to, so that a flow of MaxFlow of
     * the image is the end of the [0,1] encoding: 4 * MaxFlow (the engine's velocity spans 2
     * units across the image, and the encoding reaches 0.5 either side of its bias).
     *
     * @param MaxFlow  The flow limit, a fraction of the image; used as given (SanitizeMaxFlow is
     *                 the check).
     * @return 4 * MaxFlow.
     */
    static float MaterialScaleForMaxFlow(float MaxFlow);

    /**
     * Encoded pixels (R, G as the material wrote them with MaterialScaleForMaxFlow(MaxFlow)) to
     * flow in pixels of a Width x Height image: (pixel now) - (pixel in the previous frame),
     * +x right, +y down, each axis cut at +-MaxFlow of the image. A NaN stays a NaN. The ONE
     * place the sensor converts units; public and static for the automation tests
     * (RealisticSensors.OpticalFlow.Decode.*).
     *
     * @param Encoded  The readback pixels; R and G are read, each cut to [0, 1] (a NaN kept).
     * @param Width    Image width, pixels: scales dx (it does not size the output).
     * @param Height   Image height, pixels: scales dy.
     * @param MaxFlow  The MaxFlow the material's scale was set from; used as given (a value
     *                 that is not positive and finite gives a meaningless flow).
     * @param OutDx    Resized to Encoded.Num() and filled with dx, pixels, in [-MaxFlow * Width,
     *                 +MaxFlow * Width], or NaN where the pixel's R is NaN.
     * @param OutDy    Resized to Encoded.Num() and filled with dy, pixels, in [-MaxFlow * Height,
     *                 +MaxFlow * Height], or NaN where the pixel's G is NaN.
     */
    static void DecodeFlowPixels(const TArray<FLinearColor>& Encoded, int32 Width, int32 Height,
        float MaxFlow, TArray<float>& OutDx, TArray<float>& OutDy);
};
