#pragma once

#include "CoreMinimal.h"
#include "Core/SensorBase.h"
#include "Core/SensorFramePipeline.h"
#include "LiDARSensors/LiDARTypes.h"
#include "Core/SensorOutputTypes.h"
#include "UObject/ObjectKey.h"
#include "LiDARSensor.generated.h"

class ULiDARSensorPreset;
class UNiagaraSystem;
class UNiagaraComponent;

/**
 * EPreviewColorMode
 *
 * Controls how accumulated scan preview points are colored.
 */
UENUM(BlueprintType)
enum class EPreviewColorMode : uint8
{
    Intensity       UMETA(DisplayName = "Intensity"),
    SemanticClass   UMETA(DisplayName = "Semantic Class"),
    Height          UMETA(DisplayName = "Height"),
    Age             UMETA(DisplayName = "Age")
};

/**
 * ULiDARSensor
 *
 * Simulated LiDAR sensor using CPU raycasting.
 * Produces per-frame point clouds with optional semantic labels and intensity.
 *
 * PIPELINE:
 *   Each PerformCapture():
 *   1. Update rotation/phase state, detect sweep completion
 *   2. Generate beam directions (mode-specific pattern)
 *   3. ParallelFor: LineTraceSingleByChannel per beam, then the hits in RAY order
 *   4. Apply noise (range jitter, ray drop) to each hit, from its own seeded draws
 *   5. Debug visualization
 *   6. Hand the frame over: its points, its Outputs and what its metadata says of it
 *      (FLiDARFrameInput), taken before the sweep is finalized
 *   7. Finalize sweep (increment sweep_id, reset accumulators)
 *   Then, through the frame pipeline (FSensorFramePipeline, RS ADR-0049):
 *   8. A pool thread builds the contents of the enabled outputs (KITTI bin, CSV, labels): ComputeFrame
 *   9. The game thread emits them, then the frame's metadata (incl. sweep_id, sweep_complete), at
 *      the sensor's next capture or flush once they are built; a synchronous capture does it before
 *      it returns
 *
 * UNITS:
 *   Internal: centimeters (Unreal units)
 *   Export:   meters (KITTI/ROS convention, converted at export)
 *
 * COORDINATE SYSTEM:
 *   Internal: Unreal (left-handed, Z-up, cm)
 *   Export:   Sensor-local, right-handed, X-forward (KITTI convention)
 *     kitti_x =  unreal_x / 100
 *     kitti_y = -unreal_y / 100
 *     kitti_z =  unreal_z / 100
 *
 * REPEATABILITY (RS ADR-0040, "what step 1 needs first"):
 *   Two sessions over the same scene, sensor motion and frame intervals write the same point
 *   files, byte for byte. What makes it so:
 *   - POINT ORDER is ray order: the order ComputeBeamDirections emits (Rotating / SolidState:
 *     channel by channel, each in scan order; NonRepetitive: pattern order), rays that returned
 *     nothing left out. The traces run in parallel; their results do not arrive in that order.
 *   - `instance_id` is a per-sensor, per-SESSION id: dense, starting at 1, given to each hit
 *     component in first-hit order (ray order within a frame, frame order within the session);
 *     0 = no instance (labels off). It is stable within a session and is NOT an engine object
 *     index: it means nothing in another session or to another sensor. A hit the noise model
 *     then drops has still taken its id, so the ids do not depend on the noise settings.
 *     The `.label` file's instance field is 16 bits: ids up to 65535 are written as they are
 *     and anything above as 65535 (saturated, one Warning per session); the CSV carries it whole.
 *   - NOISE is per ray: each draw is a function of (NoiseConfig.NoiseSeed, the frame's index in
 *     the session, the ray's index in the frame) and of nothing else — not of any other ray, so
 *     a hit that appears or disappears changes no other point's noise.
 *   - The SCAN restarts at every session start (and at init): rotation angle, sweep id, the
 *     non-repetitive phase, the once-per-session Warnings, the instance ids and the frame index
 *     the noise is drawn from.
 *   Tests: RealisticSensors.LiDAR.Repeat.*
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API ULiDARSensor : public USensorBase, public ISensorFrameSource
{
    GENERATED_BODY()

public:
    ULiDARSensor();

    // ========================================================================
    // USensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::LiDAR; }

    // ========================================================================
    // Presets
    // ========================================================================

    /**
     * Optional hardware preset. While one is assigned it OWNS the fields it sets (GetPresetOwnedPaths):
     * they are stamped at InitializeSensor() and when the preset is assigned in the editor, the editor
     * shows them read-only, and attach_sensor / configure_sensor / a stage.json bake refuse a value for
     * one (-32012 preset_owned over RPC; testbed 2.1d T5). To set one by hand, clear SensorPreset (in the
     * same call works). Named in sensor_config.json as `preset` ("None" without one): the config names
     * the preset that was APPLIED, so one assigned after init is named from the next init.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    TObjectPtr<ULiDARSensorPreset> SensorPreset;

    /**
     * Apply the selected SensorPreset to this sensor's configuration now: stamps the fields it owns
     * (GetPresetOwnedPaths). InitializeSensor() stamps an assigned preset too, and the editor stamps one
     * when it is assigned, so the button only re-applies the values.
     */
    UFUNCTION(CallInEditor, BlueprintCallable, Category = "Realistic Sensors")
    void ApplyPreset();

    /**
     * The dotted property paths the ASSIGNED preset sets — the fields it owns, all in ScanConfig:
     * ScanMode, Channels, UpperFOV, LowerFOV, HorizontalFOV, RotationFrequency, IntegrationPeriod,
     * PointsPerSecond, MaxRange, MinRange. Empty without a preset. The list ApplyPreset writes, so the
     * two cannot differ.
     * @return The paths; empty when no preset is assigned.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors")
    TArray<FString> GetPresetOwnedPaths() const;

    virtual FObjectPropertyBase* GetPresetProperty() const override;
    virtual TArray<FString> GetPresetOwnedPathsFor(const UObject* Preset) const override;

#if WITH_EDITOR
    /** Assigning a preset stamps its values at once (ApplyPreset), so the read-only fields show the
     *  values in force. */
    virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
    /** A field the assigned preset owns is read-only. */
    virtual bool CanEditChange(const FProperty* InProperty) const override;
#endif

    /**
     * Follow LabelConfig.bEnableSemanticLabels on a started sensor: with labels on it joins the world's label readers
     * (the call its start makes; a data asset that is not the world's logs one Error and leaves it no reader), with
     * labels off it leaves them (as its teardown). configure_sensor of a LabelConfig key and an editor edit of
     * LabelConfig call it after the write, and every capture calls it first when the switch and the sensor's place
     * among the readers disagree, so a plain write of the field (Blueprint, C++, a sequencer track) takes effect at the
     * next capture; a refused join is tried again at a capture only once the switch was seen off or
     * LabelConfig.PaletteAsset is no longer the asset it refused, and once more at each new recording session.
     * Nothing before the start.
     * Tests: RealisticSensors.Labels.Readers.LidarLabelsSwitchedOnLaterJoinsTheReaders,
     * .LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture.
     */
    void FollowLabelSwitch();

    /** Set/reset to recommended default output configuration. */
    UFUNCTION(CallInEditor, BlueprintCallable, Category = "Realistic Sensors")
    void SetRecommendedDefaults();

    //~ ========================================================================
    //~ Configuration
    //~ ========================================================================

    /** The scan's geometry and timing: mode, channels, field of view, rate and range (cm). An
     *  assigned SensorPreset owns most of it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FLiDARScanConfig ScanConfig;

    /** The noise model: range jitter, ray drop, atmosphere attenuation and the noise seed. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FLiDARNoiseConfig NoiseConfig;

    /** Whether points carry class and instance ids, and the palette named in sensor_config.json. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FLiDARLabelConfig LabelConfig;

    //~ ========================================================================
    //~ Output Configuration
    //~ ========================================================================

    /** The point outputs, one file per frame each: KITTI .bin, per-point CSV or SemanticKITTI
     *  .label, written to its Subfolder. Default: CSV in raw/ and .label in raw_labeled/. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (TitleProperty = "Subfolder"))
    TArray<FLiDAROutputConfig> Outputs;

    //~ ========================================================================
    //~ Statistics (read-only at runtime)
    //~ ========================================================================

    /** Frames whose files this sensor handed to its sinks since InitializeSensor (not reset by a
     *  session start), empty frames included. A frame counts when it is delivered: at a capture after
     *  its own, inside a synchronous capture, or wherever the frame worker is flushed (a session start
     *  or end, a path change, SetFrameCounter, a shutdown). Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

    /** Points in the last captured frame, after the noise model's drops; 0 for an empty frame. Set
     *  inside the capture, whether or not the frame has been delivered. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 LastPointCount = 0;

    /** Rotating mode: the scan's angle in degrees, [0, 360), at the end of the last frame's slice;
     *  0 at InitializeSensor and each session start, and in the other modes. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float CurrentRotationAngle = 0.0f;

    // ========================================================================
    // Debug Visualization
    // ========================================================================

    /** Draw each capture's hit points in the viewport (each held for one frame): coloured red to
     *  green by intensity, or by a hue per class for a labelled point. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Debug")
    bool bDrawDebugPoints = false;

    /** Also draw lines from sensor to each hit point. Expensive for high point counts. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Debug",
        meta = (EditCondition = "bDrawDebugPoints"))
    bool bDrawDebugLines = false;

    /** Max points to draw per frame, the first ones in ray order (0 = all). Limits draw overhead
     *  for dense sensors. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Debug",
        meta = (EditCondition = "bDrawDebugPoints", ClampMin = "0"))
    int32 DebugMaxDrawPoints = 5000;

    /** Point size for debug draw. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Debug",
        meta = (EditCondition = "bDrawDebugPoints", ClampMin = "1.0", ClampMax = "20.0"))
    float DebugPointSize = 4.0f;

    // ========================================================================
    // Scan Preview (Niagara)
    // ========================================================================

    /** Show accumulated scan coverage via Niagara point cloud (PreviewNiagaraSystem). Turning it on
     *  takes effect at the next InitializeSensor (the component is made there); turning it off
     *  stops the updates at once and leaves the last cloud showing. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Preview")
    bool bShowScanPreview = false;

    /** Niagara system asset for point cloud rendering. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Preview",
        meta = (EditCondition = "bShowScanPreview"))
    TSoftObjectPtr<UNiagaraSystem> PreviewNiagaraSystem;

    // FIXME: the ring buffer is sized from PreviewMaxPoints at InitializeSensor
    // (PreviewPositions / PreviewColors), but UpdateScanPreview indexes it modulo the LIVE value.
    // Raising it while the preview runs (a Blueprint write, or a Details-panel edit during PIE)
    // indexes past the buffer: TArray's range check, a fatal checkf in Development and editor
    // builds (Array.h RangeCheck); only Shipping / Test write past its end. A Blueprint write of 0
    // divides by zero (`% 0`): ClampMin limits only the editor.
    /** Maximum points in the preview ring buffer, read at InitializeSensor. Raising it, or setting 0,
     *  while the preview runs stops the engine (a known bug); change it between initializations. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Preview",
        meta = (EditCondition = "bShowScanPreview", ClampMin = "1000", ClampMax = "500000"))
    int32 PreviewMaxPoints = 100000;

    /** Visual size of preview points. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Preview",
        meta = (EditCondition = "bShowScanPreview", ClampMin = "0.5", ClampMax = "20.0"))
    float PreviewPointSize = 3.0f;

    /** How preview points are colored: by intensity (red to green), class (a hue per class, grey
     *  for 0), height (blue to red over +-MaxRange/2 about the sensor) or age (green newest). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Preview",
        meta = (EditCondition = "bShowScanPreview"))
    EPreviewColorMode PreviewColorMode = EPreviewColorMode::Intensity;

    // ========================================================================
    // Encoding
    // ========================================================================

    /**
     * The bytes of a KITTI `.bin` point file: per point x, y, z, intensity as float32, metres,
     * right-handed (Unreal Y negated). Public and static only so the automation tests can drive
     * the exact bytes a frame's computing writes (ComputeFrame), as UDVSSensor::EncodeEventsToEvt2.
     * Test: RealisticSensors.LiDAR.KittiBin.BytesMatchTheFormat.
     *
     * @param Points  The points, sensor-local (cm, Unreal's left-handed axes), in the order
     *                written.
     * @return 16 bytes per point: Position.X / 100, -Position.Y / 100, Position.Z / 100 and
     *         Intensity, as float32 in the host's byte order (little-endian on every platform RS
     *         builds for), no header; empty for no points.
     */
    static TArray<uint8> EncodeKittiBin(const TArray<FLiDARPoint>& Points);

    // ========================================================================
    // Frame pipeline
    // ========================================================================

    /** The session's backlog policy governs the LiDAR's frame worker stage (FSensorFramePipeline). */
    virtual void SetSessionBacklogPolicy(ESensorBacklogPolicy Policy) override { Pipeline.SetBacklogPolicy(Policy); }
    virtual ESensorBacklogPolicy GetSessionBacklogPolicy() const override { return Pipeline.GetBacklogPolicy(); }
    /** The frames dropped whole under the session's Drop policy.
     *  @return That count, this session's. */
    virtual int64 GetFramesDroppedByBacklogPolicy() const override { return Pipeline.GetFramesDroppedByPolicy(); }

    /** Test seam: the sensor's pipeline, for a test that delivers what is in flight or reads the account.
     *  @return The pipeline. */
    FSensorFramePipeline& GetFramePipelineForTest() { return Pipeline; }

    /** Test seam: the sensor's pipeline, read only.
     *  @return The pipeline. */
    const FSensorFramePipeline& GetFramePipelineForTest() const { return Pipeline; }

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;
    virtual bool ProcessCapture(const FSensorTimingInfo& TimingInfo) override;
    /** Delivers the frames in the frame worker, which have their own numbers, then sets the counter. */
    virtual void SetFrameCounter(int64 NewValue) override;
    /** Delivers the frames in the frame worker under the old path, then the base's. */
    virtual void OnExportPathChanged() override;
    /** Delivers the frames in the frame worker, which belong to no session that is starting; then a
     *  session starts the scan again: see REPEATABILITY in the class comment. */
    virtual void OnRecordingSessionStarted() override;
    /** Delivers every frame still in flight, then the base makes the session's account final and
     *  writes it. */
    virtual void OnRecordingSessionEnded() override;
    /** The base's account and the pipeline's, both from zero. */
    virtual void ResetSessionStats() override;
    /** The base's seven keys, counted by the pipeline, and the frame worker's three
     *  (`frame_worker_waits`, `frame_worker_wait_ms`, `frames_dropped_by_policy`). None of a camera's
     *  other keys: they describe readback queues, and this sensor has none.
     *  Test: RealisticSensors.LiDAR.OnWorker.SessionStatsHoldTheTenKeys. */
    virtual TSharedRef<FJsonObject> SessionStatsToJson() const override;

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    /** The base's, the frame's own pose and its `lidar` object, from the frame being delivered
     *  (DeliveringResult): only inside a frame's delivery. */
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo,
        FSensorMetadataBuilder& Builder) const override;
    /** One frame: a session's first capture has no interval, so no slice and no points. */
    virtual FSensorWarmup ComputeWarmup() const override;

    // ISensorFrameSource: what the pipeline asks of the LiDAR.
    virtual const TCHAR* GetFrameSourceClass() const override { return TEXT("LiDARSensor"); }
    virtual FString GetFrameSourceName() const override { return GetSensorName(); }
    /** None: the rays are cast inside the capture, which hands its frame over itself (HandOverFrame). */
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override {}
    virtual FSensorFrameSettings MakeFrameSettings() override;
    /** Never asked: the pipeline gathers only what a readback queue holds. Refused, with an Error. */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override;
    /** Emit the frame's metadata, from the frame's own FLiDARFrameResult. */
    virtual void DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles) override;
    /** Count the frame (FramesExported), and say once per session that its .label ids are saturated. */
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) override;

    /** What a frame's metadata says of it: every value PopulateFrameMetadata writes beside the timing,
     *  copied at the capture before the sweep is finalized. */
    struct FLiDARFrameDescription
    {
        /** The sensor's world transform at the capture. */
        FTransform CaptureTransform;
        int32 PointCount = 0;
        int64 SweepID = 0;
        bool bSweepComplete = false;
        /** The scan settings the frame was captured with (ScanConfig). */
        EScanMode ScanMode = EScanMode::Rotating;
        int32 Channels = 0;
        float MaxRangeCm = 0.0f;
        float RotationFrequency = 0.0f;
        float IntegrationPeriod = 0.0f;
        /** The slice the frame labels: its start angle (degrees) and its length (s). */
        float StartAngle = 0.0f;
        float SliceSeconds = 0.0f;
        /** NonRepetitive: the time accumulated in the sweep, this slice included (s). */
        float IntegrationElapsed = 0.0f;
    };

    /** What one frame's computing owns, by value: everything its files and its metadata are made of. */
    struct FLiDARFrameInput
    {
        /** The capture's own timing. */
        FSensorTimingInfo Timing;
        /** The frame's points, in ray order (moved out of FramePoints). */
        TArray<FLiDARPoint> Points;
        /** Outputs, as the frame was captured with them. */
        TArray<FLiDAROutputConfig> Outputs;
        FLiDARFrameDescription Description;
    };

    /** The LiDAR's own part of a computed frame, read at its delivery. */
    struct FLiDARFrameResult : FSensorFrameExtension
    {
        FLiDARFrameDescription Description;
        /** A .label output holds an instance id above 65535, written as 65535. */
        bool bLabelIdsSaturated = false;
    };

    /** One frame's computing, on the frame worker (its rule: SensorFrameWorker.h): the contents of every
     *  valid output, one record each, in the order of Outputs. Two outputs of one type are two records.
     *  @param Input  The frame, by value.
     *  @return Its records and its FLiDARFrameResult. */
    static FSensorFrameOutput ComputeFrame(FLiDARFrameInput&& Input);

    /** The computing HandOverFrame submits: ComputeFrame over Input. Virtual for the tests alone: one holds a
     *  frame in the worker, or looks at what was handed over.
     *  @param Input  The frame, by value.
     *  @return The computing. */
    virtual FSensorFrameCompute MakeFrameCompute(FLiDARFrameInput&& Input);

    /** The LiDAR's frames from capture to delivery, with the session's account of them. */
    FSensorFramePipeline Pipeline{*this};

private:
    /** The capture's frame, scanned, to the frame worker: FramePoints moved out, the rest copied, before the
     *  sweep is finalized. Under the session's Drop policy a frame the worker has no room for is dropped
     *  here, whole. A synchronous capture's frame is delivered before this returns.
     *  @param TimingInfo  This capture's timing. */
    void HandOverFrame(const FSensorTimingInfo& TimingInfo);

    /** The result of the frame being delivered, for PopulateFrameMetadata; null outside a delivery. */
    const FLiDARFrameResult* DeliveringResult = nullptr;

    /** The preset ApplyPreset last stamped into this sensor — its ModelName, or the asset's own
     *  name when it has none; empty when the sensor initialized without one. What
     *  sensor_config.json writes as `preset`. */
    FString AppliedPresetName;

    // ========================================================================
    // Rotation & Sweep State
    // ========================================================================

    float RotationAngle = 0.0f;         // current angle in degrees [0, 360) (Rotating mode)
    float FrameStartAngle = 0.0f;       // angle at start of this frame's slice
    float NonRepPhase = 0.0f;           // pattern phase for NonRepetitive mode [0, 1)
    float SweepAccumTime = 0.0f;        // accumulated time in current sweep (NonRepetitive)
    int64 CurrentSweepID = 0;           // monotonic sweep counter (all modes)
    int32 SweepPointCount = 0;          // points accumulated in current sweep
    bool bSweepComplete = false;        // did a sweep boundary occur this frame?
    FTransform LastCaptureTransform;    // sensor world transform at capture time
    float LastSliceSeconds = 0.0f;      // the slice this frame labels: the measured interval, capped
    bool bWarnedSliceCap = false;       // the cap's Warning is once per session
    bool bSessionHasFrame = false;      // this session (or, undriven, this init) has written a frame
    bool bWarnedZeroPoints = false;     // the zero-point Warning is once per session
    bool bWarnedLabelSaturated = false; // the .label instance-id saturation Warning is once per session
    bool bWarnedLabelsNoReader = false; // labels on and the join refused: one Warning per refusal
    bool bLabelJoinRefused = false;     // labels on and the world refused the join: a capture does not ask again
    FObjectKey RefusedLabelPaletteAsset; // the PaletteAsset that join asked with: a capture asks again once it changed
    bool bLabelJoinRefusedForWorldList = false; // that refusal's cause: the world's class list is named and does not load

    /** A frame is being written with zero points for a reason other than being the session's
     *  first (the declared warm-up): one Warning per session, further ones silent. */
    void WarnZeroPointFrame(int64 FrameNumber, const FString& Why);

    /** The longest slice one frame can label (s): one revolution (Rotating) or IntegrationPeriod
     *  (NonRepetitive, SolidState — the config's only frame period for a non-rotating scanner). */
    float GetMaxSliceSeconds() const;

    /** The slice cap test drives ProcessCapture under -nullrhi; a friend is the narrower change. */
    friend class FRSCaptureTimeLiDARSliceCapTest;
    /** The .label saturation test starts a session's ids near 65535 (65536 colliders are not a
     *  unit test): RealisticSensors.LiDAR.Repeat.LabelInstanceIdsSaturate. */
    friend struct FRSLiDARTestAccess;
    /** Casts rays outside a capture and reads their points' classes (RealisticSensors.Labels.Readers.Lidar*). */
    friend struct FRSLiDARLabelsTestAccess;

    /** Everything a scan carries from frame to frame, back to its start: rotation and frame start
     *  angle, sweep id and accumulators, the non-repetitive phase, the once-per-session Warnings,
     *  the instance ids, and the session frame index the noise is drawn from. InitializeSensor
     *  and OnRecordingSessionStarted both call it, so a session's files depend on nothing an
     *  earlier session did. Test: RealisticSensors.LiDAR.Repeat.SessionsAreByteIdentical. */
    void ResetScanState();

    // ========================================================================
    // Instance ids
    // ========================================================================

    /** The session's id of a hit component, assigned on first sight (the next id, from 1). Keyed
     *  by FObjectKey (index AND serial number), so a component destroyed mid-session does not
     *  hand its id to whatever reuses its slot.
     *  TODO(scope): the id -> actor / component names are not exported; a reader cannot yet say
     *  WHICH object an id is. The proper version writes the map beside the point files (as
     *  segmentation's instance_map.json does for its ids). */
    uint32 SessionInstanceId(const UPrimitiveComponent* Component);

    TMap<FObjectKey, uint32> SessionInstanceIds;
    uint32 NextSessionInstanceId = 1;

    // ========================================================================
    // Point Buffer
    // ========================================================================

    /** The points of the capture being made: filled by CastRays, read by the previews, and moved out when
     *  the frame is handed over (HandOverFrame), so empty between captures. */
    TArray<FLiDARPoint> FramePoints;

    // ========================================================================
    // Raycasting
    // ========================================================================

    /** Compute beam directions for this frame. Dispatches based on ScanMode. */
    void ComputeBeamDirections(
        int32 PointsThisFrame,
        TArray<FVector>& OutDirections,
        TArray<uint16>& OutChannelIDs);

    /** Rotating mode: angular slice from FrameStartAngle to FrameEndAngle. */
    void ComputeBeamDirections_Rotating(
        float StartAngle, float EndAngle, int32 PointsThisFrame,
        TArray<FVector>& OutDirections,
        TArray<uint16>& OutChannelIDs) const;

    /** SolidState mode: uniform grid across full FOV. */
    void ComputeBeamDirections_SolidState(
        int32 PointsThisFrame,
        TArray<FVector>& OutDirections,
        TArray<uint16>& OutChannelIDs) const;

    /** NonRepetitive mode: Lissajous-like pattern that advances each frame. */
    void ComputeBeamDirections_NonRepetitive(
        int32 PointsThisFrame,
        TArray<FVector>& OutDirections,
        TArray<uint16>& OutChannelIDs);

    /** Cast all rays (in parallel) and populate FramePoints with the hits, in ray order, each
     *  after its own noise (ApplyRayNoise) when the noise model is on. FrameIndex: this capture's
     *  0-based place in the session. */
    void CastRays(const TArray<FVector>& Directions,
        const TArray<uint16>& ChannelIDs,
        const FTransform& SensorTransform,
        int64 FrameIndex);

    // ========================================================================
    // Intensity
    // ========================================================================

    /** Compute intensity for a hit. V1: distance attenuation + default reflectance. */
    float ComputeIntensity(float DistanceCm, float CosIncidenceAngle) const;

    // ========================================================================
    // Noise
    // ========================================================================

    /** The noise model for ONE hit: ray drop (general, and by intensity) and Gaussian range
     *  jitter, drawn for that ray alone. False when the point is dropped. */
    bool ApplyRayNoise(FLiDARPoint& Point, int64 FrameIndex, int32 RayIndex) const;

    /** A uniform value in [0, 1) for draw Draw of ray RayIndex in session frame FrameIndex under
     *  Seed: stateless, so it does not depend on what any other ray drew, on how many rays hit,
     *  or on which thread asks. */
    static float RayNoise01(int32 Seed, int64 FrameIndex, int32 RayIndex, uint32 Draw);

    /** Captures since the session started (or since init): the frame index of the next one. */
    int64 SessionFrameIndex = 0;

    // ========================================================================
    // Debug Visualization
    // ========================================================================

    void DrawDebugPoints(const FTransform& SensorTransform);

    // ========================================================================
    // Scan Preview
    // ========================================================================

    void UpdateScanPreview(const FTransform& SensorTransform);

    TArray<FVector> PreviewPositions;
    TArray<FLinearColor> PreviewColors;
    int32 PreviewWriteIndex = 0;
    int32 PreviewPointCount = 0;

    /** The scan preview's Niagara component, made at InitializeSensor when bShowScanPreview is set
     *  and PreviewNiagaraSystem loads, attached to this sensor; destroyed at shutdown. */
    UPROPERTY()
    TObjectPtr<UNiagaraComponent> PreviewNiagaraComponent;

};
