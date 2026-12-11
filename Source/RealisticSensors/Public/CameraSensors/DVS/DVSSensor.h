#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/CameraSensorBase.h"
#include "CameraSensors/DVS/DVSTypes.h"
#include "CameraSensors/DVS/DVSEventGenerator.h"
#include "Core/SensorOutputTypes.h"
#include "DVSSensor.generated.h"

class UDVSSensorPreset;

/** What a DVS frame's export reads of the sensor beyond the base's FCameraFrameSettings, copied when the frame is
 *  captured (UDVSSensor::ProcessCapturedData) and read by the frame's two export steps, captures later: its source
 *  RGB when the readback lands (Find), then its batch when the generator hands it back (Take). A setting changed
 *  while the frame is in flight applies from the frame captured after the change (testbed perf 3d, decision 3).
 *  Plain values, no pointer into the sensor or the world. */
struct FDVSFrameSettings
{
    /** UDVSSensor::Outputs: which files the frame writes, where and how. */
    TArray<FDVSOutputConfig> Outputs;
    /** The visualization palette: Config.BackgroundColor, PositiveColor, NegativeColor. */
    FLinearColor BackgroundColor = FLinearColor::Black;
    FLinearColor PositiveColor = FLinearColor::Black;
    FLinearColor NegativeColor = FLinearColor::Black;
    /** Optical mode only: PostProcessSettings' DepthOfFieldFocalDistance (cm, X) and DepthOfFieldFstop (Y), the
     *  frame's metadata `optics`. Unset in Radiance mode. */
    TOptional<FVector2D> Optics;
    /** The capture's camera (its FSensorTimingInfo::CameraIntrinsics): what the frame's image records carry. */
    TOptional<FSensorCameraIntrinsics> Camera;
};

/** One step of a DVS frame computed on the frame worker (testbed perf 3d step 6), as its delivery reads it
 *  (FCameraFrameOutput::Extension, UDVSSensor::DeliverFrameMetadata): the frame's source RGB, or its batch. A frame's
 *  source RGB step is submitted before its batch step, so it is delivered before it. Plain values. */
struct FDVSFrameStep : FCameraFrameExtension
{
    enum class EKind : uint8
    {
        /** The source RGB images: the delivery keeps their output_files entries for the frame's batch. */
        SourceRgb,
        /** The batch's records: the delivery writes the frame's metadata, its source RGB's entries first. */
        Batch,
    };
    EKind Kind = EKind::SourceRgb;
    int64 FrameNumber = INDEX_NONE;

    // The batch step's, for the frame's metadata (PopulateFrameMetadata). Counted on the worker.
    /** The batch's pose: the frame's at its capture. */
    FTransform CaptureTransform = FTransform::Identity;
    /** FDVSEventBatch::Num, CountPositive, CountNegative, GetPositiveRatio. */
    int32 EventCount = 0;
    int32 PositiveEvents = 0;
    int32 NegativeEvents = 0;
    float PositiveRatio = 0.5f;
    /** How many captures after its own the batch was handed over (0 = inside its own capture), measured at its
     *  gather. */
    int32 LatencyFrames = 0;
    /** Whether the frame's source RGB was given up (LandSourceRgb). */
    bool bSourceRgbLost = false;
    /** FDVSFrameSettings::Optics. */
    TOptional<FVector2D> Optics;
};

/** What the DVS's frame computings carry from one frame to the next: touched only by them, one at a time in frame
 *  order on the frame worker, never by the game thread while a frame is in flight. */
struct FDVSComputeState
{
    /** The event visualization last painted: what a frame that is not painted emits and shows (the one buffer the
     *  sensor repainted per frame did that). Null before the first paint. */
    TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> LastVisualization;
};

/**
 * UDVSSensor
 *
 * Dynamic Vision Sensor (event camera) simulation.
 * Generates asynchronous brightness change events like biological retinas.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UDVSSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    UDVSSensor();

    // ========================================================================
    // UCameraSensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::DVSCamera; }
    /** The DVS's per-pixel work runs on the camera base's frame worker (testbed perf 3d step 6): the source RGB's
     *  read (an RGBA32f frame where it landed, an RGBA16f one widened), auto-exposure and tonemap, the event
     *  visualization, the batch's counts and records.
     *  @return true. */
    virtual bool ComputesFramesOnWorker() const override { return true; }
    virtual void ProcessCapturedData(const FSensorTimingInfo& TimingInfo) override;
    virtual void OnRenderTargetCreated() override;
    virtual ETextureRenderTargetFormat GetRenderTargetFormat() const override;

    /**
     * Reset to recommended defaults for DVS sensing.
     *
     * Sets CaptureSource to SCS_SceneColorHDR (required for intensity changes).
     * Disables base class async readback (DVS uses its own GPU pipeline).
     */
    virtual void ApplyRecommendedDefaults() override;

    // ========================================================================
    // Sensor Preset
    // ========================================================================

    /**
    * Apply the selected SensorPreset to this sensor's configuration now: stamps the fields it owns
    * (GetPresetOwnedPaths). InitializeSensor() stamps an assigned preset too, and the editor stamps one
    * when it is assigned, so the button only re-applies the values. ImageWidth / ImageHeight are
    * session-fixed: a preset of another raster goes through FSensorInterfaceUtils::ChangeSessionFixedField,
    * which refuses it (an Error, nothing stamped) while a running session records the sensor, and shuts
    * an initialized sensor down for the next session (a Manual one is initialized again in place).
    */
    UFUNCTION(CallInEditor, BlueprintCallable, Category = "Realistic Sensors")
    void ApplyPreset();

    /**
    * Optional hardware preset. While one is assigned it OWNS the fields it sets (GetPresetOwnedPaths):
    * they are stamped at InitializeSensor() and when the preset is assigned in the editor, the editor
    * shows them read-only, and attach_sensor / configure_sensor / a stage.json bake refuse a value for
    * one (-32012 preset_owned over RPC; testbed 2.1d T5). To set one by hand, clear SensorPreset (in the
    * same call works). Named in sensor_config.json as `preset` ("None" without one): the config names
    * the preset that was APPLIED, so one assigned after init is named from the next init.
    */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    TObjectPtr<UDVSSensorPreset> SensorPreset;

    /**
    * The dotted property paths the ASSIGNED preset sets — the fields it owns: ImageWidth, ImageHeight,
    * FOVAngle (only when the preset has a focal length), Config.PositiveThreshold,
    * Config.NegativeThreshold, Config.SigmaPositive, Config.SigmaNegative,
    * PostProcessSettings.bOverride_DepthOfFieldSensorWidth, PostProcessSettings.DepthOfFieldSensorWidth
    * (the optics' sensor width, from the preset's pixel pitch; read in Optical mode). Empty without a
    * preset. The list ApplyPreset writes, so the two cannot differ.
    * @return The paths; empty when no preset is assigned.
    */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors")
    TArray<FString> GetPresetOwnedPaths() const;

    virtual FObjectPropertyBase* GetPresetProperty() const override;
    virtual TArray<FString> GetPresetOwnedPathsFor(const UObject* Preset) const override;

#if WITH_EDITOR
    /** Remembers SensorPreset, so an assignment the session-fixed path refuses is put back. */
    virtual void PreEditChange(FProperty* PropertyAboutToChange) override;
    /** Assigning a preset stamps its values at once (ApplyPreset), so the read-only fields show the
     *  values in force. */
    virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
    /** A field the assigned preset owns is read-only. */
    virtual bool CanEditChange(const FProperty* InProperty) const override;
#endif

    // ========================================================================
    // DVS Configuration
    // ========================================================================

    /** DVS sensor configuration. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FDVSConfig Config;

    /** Update DVS configuration. A change of ProcessingMode or ReadbackMode rebuilds the event
     *  generator, which drops the events still pending in the old one, so it is refused whole
     *  while a running session records the sensor: a Warning naming the field and the recorder,
     *  and nothing is applied. Test: RealisticSensors.DVS.SetConfig.ModeChangeRefusedMidSession.
     *  @param NewConfig  The new configuration; its values are clamped to their ranges. A change of
     *                    ProcessingMode or ReadbackMode rebuilds the event generator (between
     *                    sessions only). */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|DVS")
    void SetConfig(const FDVSConfig& NewConfig);

    /** Convenience: set thresholds only.
     *  @param Positive  Contrast threshold C+ (log-intensity rise for an ON event), clamped to 0.01..1.
     *  @param Negative  Contrast threshold C- (log-intensity fall for an OFF event), clamped to 0.01..1. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|DVS")
    void SetThresholds(float Positive, float Negative);

    // ========================================================================
    // Output Configuration (Unified)
    // ========================================================================

    /** Unified output configurations for DVS data. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (TitleProperty = "Subfolder"))
    TArray<FDVSOutputConfig> Outputs;

    // ========================================================================
    // Event Access
    // ========================================================================

    // NOTE: there is no PollEventBatch (deleted, owner, testbed 2.1i): a batch it took was never
    // exported, because the sensor's own per-capture export drains the same queue. A caller reads
    // the batches through the sinks, or the last one exported through GetLastBatch.
    // Test: RealisticSensors.DVS.Blueprint.NoPollEventBatch.

    /** Whether a completed event batch is waiting in the generator for the next export.
     *  @return true when the generator holds a batch it has already found finished; false
     *          otherwise, and when the sensor is not initialized. On the GPU generator that is as
     *          of its last check (each capture): a readback that finished since then reads false
     *          until the next one. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|DVS")
    bool HasPendingEvents() const;

    /** The most recent event batch the sensor exported or flushed. A batch counts as exported when it is handed to
     *  the frame worker (its files reach the sinks at the frame's delivery, a capture later or at a flush point), as
     *  the session's frames_exported counts it.
     *  NOTE: the reference is to a batch the sensor shares, not a copy: it is valid until the sensor's next capture
     *  (the next batch handed over, a session end's drain, FlushPendingEvents, an init or a shutdown can release it).
     *  Copy it to keep it.
     *  @return That batch; before the first one, and after the sensor is initialized again or shut down, an empty
     *          batch whose ImageWidth and ImageHeight are 0. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|DVS")
    const FDVSEventBatch& GetLastBatch() const;

    /** Event-generator statistics: event counts, overflows, drops and timing.
     *  @return The generator's running statistics while the sensor holds one; otherwise the last
     *          ones the sensor copied (zeros before the first export). TotalEventsExported and
     *          TotalBatchesExported are the sensor's own: every event, and every non-empty batch,
     *          handed to an event output since the session started (or InitializeSensor) — the
     *          generator's stats' period too — generator or not (they read 0 while the generator
     *          existed, testbed 2.1i). Tests: RealisticSensors.DVS.Stats.ExportedCountsWhatWasExported,
     *          .ExportedCountsArePerSession. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|DVS")
    FDVSPipelineStats GetDVSStats() const;

    /** The generator's NOMINAL latency in captures (GPU Async 2, GPU Blocking and CPU 0): what
     *  its mode typically costs, not what a frame took. A frame's own measured value is its
     *  metadata's `dvs_stats.pipeline_latency_frames`.
     *  @return 2, or 0, as above; 0 when the sensor is not initialized. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|DVS")
    int32 GetPipelineLatency() const;

    // FIXME: every batch it takes is DISCARDED, not exported (only LastBatch keeps the last one),
    // and it is BlueprintCallable: a call mid-session takes events out of the session's files, the
    // loss PollEventBatch was deleted for (testbed 2.1i). Its own callers are SetConfig's generator
    // rebuild (between sessions only) and TeardownSensor. Delete it, make it export, or keep it
    // internal: the owner's call.
    /** Flush all pending events (blocking). The batches it takes are discarded, not exported
     *  (a known bug): a call mid-session loses them from the session's files. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|DVS")
    void FlushPendingEvents();

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;
    virtual void OnExportPathChanged() override;
    virtual void OnRecordingSessionStarted() override;
    /** Delivers the frame steps already handed to the frame worker, closes the diagnostic table (it is the ending
     *  session's), then the base's drain and final config. */
    virtual void OnRecordingSessionEnded() override;
    /** Exports the generator's in-flight batches (FlushAllPending) — never the base drain,
     *  whose ProcessCapturedData call would submit a frame. */
    virtual void DrainCapturedData() override;
    /** The generator reads the render target; a base readback would fill a queue no step of the DVS's export reads. */
    virtual bool EnqueuesBaseReadback() const override { return false; }

    // Visualization
    virtual bool SupportsVisualization() const override { return true; }

    bool NeedsVisualizationBuffer() const;
    /** NeedsVisualizationBuffer for a frame: the live view (bEnableVisualizationRT, the sensor's now) or a
     *  Visualization output among the frame's capture-time FrameOutputs. */
    bool NeedsVisualizationBuffer(const TArray<FDVSOutputConfig>& FrameOutputs) const;

    /** The camera account plus the generator's own, under keys nobody mistakes for a readback
     *  queue's: `generator_frames_dropped_incomplete` (a frame whose
     *  events were lost: its readback never landed or could not be copied, or it was discarded
     *  unexported) and `generator_request_limit` (that limit; 0 = the generator has none); its full-queue waits,
     *  `generator_waits` / `generator_wait_ms` and `source_rgb_waits` / `source_rgb_wait_ms` (wall time); the base's
     *  frame worker keys (`frame_worker_waits`, `frame_worker_wait_ms`, `frames_dropped_by_policy`). With the
     *  source RGB read back asynchronously, `channels.source_rgb` (all 0 when nothing was lost). The
     *  camera keys `frames_dropped_overflow` / `frames_dropped_incomplete` / `queue_capacity` /
     *  `queues` describe readback queues, which a DVS frame does not use: they stay 0 / empty.
     *  `frames_unaccounted` counts neither kind. (`generator_frames_dropped_overflow`, never written non-zero
     *  since perf fix 2 made a full queue wait, was deleted 2026-11-14, testbed perf 3d step 7.)
     *  Test: RealisticSensors.DVS.Synchronous.GeneratorDropsAreNamed. */
    virtual TSharedRef<FJsonObject> SessionStatsToJson(bool bFinal) const override;
    virtual void OnSessionStatsReset() override;

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;
    /** A delivered step of a frame (FDVSFrameStep): its source RGB's output_files entries are kept for its batch; its
     *  batch writes the frame's metadata, those entries first. */
    virtual void DeliverFrameMetadata(const FCameraFrameOutput& Output, TArray<FString>&& OutputFiles) override;

    /**
     * Queue this capture's source RGB readback (ProcessCapturedData, an asynchronous one). A target with no RHI
     * texture (NullRHI) cannot be queued: false, and the capture reads its source RGB itself, as before.
     * NOTE: virtual for the tests alone (as the base's PollAsyncRawFrameForFrame): under -nullrhi no target has a
     * texture, so a test sensor says it queued the frame and lands its bytes itself
     * (FSensorAsyncReadback::AddLandedFrameForTest). Test: RealisticSensors.DVS.OnWorker.*.
     * @param TimingInfo  The capture's timing, what the readback carries back.
     * @return true when the readback was queued.
     */
    virtual bool QueueSourceRgbReadback(const FSensorTimingInfo& TimingInfo);

    /**
     * Hand a frame step's computing to the frame worker. NOTE: virtual for the tests alone: a test sensor wraps
     * Compute (a gate that holds it mid-run) before Super's. Test: RealisticSensors.DVS.OnWorker.*.
     * @param Frame     The frame.
     * @param Kind      Which step.
     * @param Settings  The frame's capture-time settings (the delivery's scope).
     * @param Compute   The step's computing; it owns everything it reads.
     * @return false (an Error) when the worker refused it.
     */
    virtual bool SubmitFrameStep(int64 Frame, FDVSFrameStep::EKind Kind, FCameraFrameSettings&& Settings,
        FCameraFrameCompute&& Compute);

    // State
    TUniquePtr<IDVSEventGenerator> Generator;

    /** The most recent event batch the sensor exported or flushed (GetLastBatch); null after InitializeSensor and
     *  shutdown. Shared read-only with the frame's computing and its deferred event-file encodes: a batch is never
     *  changed once it is here. */
    TSharedPtr<const FDVSEventBatch, ESPMode::ThreadSafe> LastBatch;

    /** The generator's statistics as the sensor last copied them, at each export; what
     *  GetDVSStats returns while there is no generator. Zeroed at InitializeSensor. */
    UPROPERTY()
    FDVSPipelineStats Stats;

    /** GetDVSStats' TotalEventsExported / TotalBatchesExported: the generator does not count
     *  exports, so the sensor does, here, zeroed at InitializeSensor and each session start. */
    int64 EventsExported = 0;
    int32 BatchesExported = 0;

    /** The event visualization's size in pixels: ImageWidth x ImageHeight once a visualization was needed at init or
     *  with the render target (NeedsVisualizationBuffer), 0 before that and after teardown. A frame is painted only at
     *  this size, and none is emitted while it is 0 (a Visualization output added later, with the live view off, writes
     *  nothing until the next init). What the painted pixels were is the frame worker's (FDVSComputeState). */
    int32 VisualizationBufferNum = 0;
    /** The DVS's carried compute state, shared with each frame's computing; replaced at teardown, after the frame
     *  worker was flushed. */
    TSharedRef<FDVSComputeState, ESPMode::ThreadSafe> ComputeState = MakeShared<FDVSComputeState, ESPMode::ThreadSafe>();
    /** The frames whose batch step was handed to the frame worker and not yet delivered, oldest first: their source
     *  RGB's file names must stay (ForgetFramesNoLongerHeld) until their delivery takes them. */
    TArray<int64> BatchFramesInWorker;
    /** True while batches are being gathered (ProcessCompletedBatches, ExportFlushedBatches): a batch the generator
     *  handed over and not yet submitted is in no list ForgetFramesNoLongerHeld reads (a local, or the one in hand), so
     *  a delivery made inside the gather (the frame worker's cap wait, or under "drop" HasRoomForStep's delivery of
     *  finished steps) does not forget; the gather forgets after. */
    bool bGatheringBatches = false;
    /** A frame's source-RGB output_files entries (kept by its source RGB step's delivery, DeliverFrameMetadata),
     *  until its batch's delivery takes them. Emptied at a session start; an entry leaves when its frame's batch is
     *  delivered or refused — or, for a frame the generator lost, once neither the generator, the held batches nor
     *  the frame worker holds that frame or an older one (ForgetFramesNoLongerHeld). */
    TMap<int64, TArray<FString>> PendingSourceRGBFilePaths;

    /** Each frame captured and not yet exported, with its DVS settings (FDVSFrameSettings; the base keeps its own
     *  FCameraFrameSettings beside them), recorded by ProcessCapturedData. Read by the frame's source RGB
     *  (GatherSourceRgb), taken by its batch's export (ExportBatch). The capacity of the base's store (16). The
     *  frames that need an entry are the ones captured and not yet exported, well under 16: a capture waits (up to
     *  5 s, then gives up what has not landed) when SourceRgbMaxInFlight (7) source RGB are in flight, when the
     *  GPU generator has 4 readbacks in flight (an empty-window frame is ready at once and handed back in its own
     *  capture), and when the CPU generator has MaxQueuedFrames (7) frames queued, empty windows included
     *  (Test: RealisticSensors.DVS.CpuQueue.EmptyWindowBurstWaitsForRoom). A frame the generator loses leaves its entry until the capacity drops it (TCapturedFrameStore); a
     *  recapture of its number replaces it. Emptied at a session start (the generator's Reset discards every
     *  frame in flight) and at teardown. */
    TCapturedFrameStore<FDVSFrameSettings> CapturedDvsFrameSettings{2 * FSensorAsyncReadback::MaxPendingRequests};

    /** The source RGB's readback queue (RGBA32f), made with the render target: with Async readback (and the
     *  diagnostic log off) an asynchronous capture enqueues its frame here instead of reading the target in the
     *  capture, and the frame's source RGB is gathered for the frame worker when it lands (LandSourceRgb). perf fix 2. */
    TUniquePtr<FSensorAsyncReadback> SourceRgbReadback;
    /** A frame whose source RGB is in flight: its capture's timing stamped with the frame's window
     *  (StampFrameWindow), what its records carry when it lands. Oldest first in SourceRgbInFlight. */
    struct FSourceRgbInFlight
    {
        FSensorTimingInfo FrameTimingInfo;
    };
    TArray<FSourceRgbInFlight> SourceRgbInFlight;
    /** Batches the generator handed back whose frame's source RGB is still in flight (or that wait behind one that
     *  is), oldest first: a batch's metadata lists its frame's source RGB files, so it is exported after them. */
    TArray<FDVSEventBatch> BatchesAwaitingSourceRgb;
    /** The most source RGB in flight: a capture that reaches it waits (bounded) for them to land, as the generators
     *  do at their limits. One under the queue's own cap (FSensorAsyncReadback::MaxPendingRequests, 8), whose
     *  backstop would drop the oldest. */
    static constexpr int32 SourceRgbMaxInFlight = 7;
    /** Frames whose source RGB was given up (LandSourceRgb), with why, until their batch is exported. Counted at
     *  that export, once (the rendezvous's channel `source_rgb`: session_stats `channels.source_rgb`, the session's
     *  summary line and LOST DATA Warning), and written on the frame (dvs_stats.source_rgb_lost); a frame never
     *  exported is the generator's loss instead (generator_frames_dropped_incomplete), never both. */
    TMap<int64, FReadbackRendezvous::ECompanion> SourceRgbLostFrames;
    /** The source RGB's channel name in the session's account. */
    static constexpr const TCHAR* SourceRgbChannel = TEXT("source_rgb");

    /** InputMode actually applied at InitializeSensor — Config edits after init are ignored until re-init. */
    EDVSInputMode AppliedInputMode = EDVSInputMode::Radiance;
    bool bWarnedInputModeChanged = false;

    /** World time (ns) of the previous render the generator took (its brightness reference):
     *  the start of the next event window (ADR-0034 decision A). INDEX_NONE until the current
     *  generator has seen a render. */
    int64 PreviousRenderNs = INDEX_NONE;

    /** The preset ApplyPreset last stamped into this sensor — its ModelName, or the asset's own
     *  name when it has none; empty when the sensor initialized without one. What
     *  sensor_config.json writes as `preset`. */
    FString AppliedPresetName;

    // Diagnostic state (populated only when Config.bEnableDiagnosticLog is true)
    TArray<float> PrevLogLuminance;
    /** The export folder the diagnostic table was opened at (its rows are emitted with it, as
     *  the file was once pinned); empty = not open. Closed at a session's end, and re-armed —
     *  closed — at InitializeSensor, at an export-path change and at shutdown. */
    FString DiagnosticTablePath;
    /** The file sink's buffer for the diagnostic table while its file cannot be written. */
    static constexpr int32 DiagnosticMaxBufferedRows = 100000;
    /** Rows of the open diagnostic table the file sink dropped (its account, from each Emit). */
    int64 DiagnosticRowsDropped = 0;
    /** Rows of the open diagnostic table FSensorRows::AddRow refused (never emitted). */
    int64 DiagnosticRowsRefused = 0;

private:
    /** Writes every field the preset owns (no session-fixed check: InitializeSensor's stamp, before the
     *  base sizes anything, and ApplyPreset's write). SensorPreset must be set. */
    void StampPreset();
    /** ApplyPreset; false when the session-fixed path refused the preset's raster (nothing stamped). */
    bool ApplyPresetChecked();

#if WITH_EDITOR
    /** SensorPreset when an editor edit of it began (PreEditChange). */
    TWeakObjectPtr<UDVSSensorPreset> PresetBeforeEdit;
    bool bPresetBeforeEditKnown = false;
#endif

    void CreateGenerator();

    /** A frame's source RGB as its gather hands it to the frame's computing: the landed readback's bytes (converted
     *  there), or the HDR pixels read in the capture. */
    struct FSourceRgbPixels
    {
        FSensorReadbackFrame Landed;
        TArray<FLinearColor> Read;
        bool bLanded = false;
    };
    /** Gather a frame's source RGB for the frame worker, with the settings it was captured with (both copies read,
     *  left for its batch): its SourceRGB outputs, raster and camera, and Pixels; read from the render target (a read
     *  inside the capture) when Pixels holds no frame of the raster. A frame with no copy is not submitted (an Error;
     *  its batch's step logs another). Its delivery keeps its file names for the frame's metadata. */
    void GatherSourceRgb(const FSensorTimingInfo& FrameTimingInfo, FSourceRgbPixels&& Pixels);
    /** The source RGB step's computing (a pool thread): the landed pixels read in place (RGBA32f,
     *  FPixelProcessingUtils::ViewHdr32f) or widened (RGBA16f), auto-exposure and tonemap, then one image record per
     *  SourceRGB output, sharing one payload. */
    static FCameraFrameOutput ComputeSourceRgb(const FSensorTimingInfo& FrameTimingInfo, FSourceRgbPixels&& Pixels,
        const TArray<FDVSOutputConfig>& SourceOutputs, FIntPoint Raster);
    /** What a batch step's computing needs, gathered on the game thread (ExportBatch). */
    struct FBatchJob
    {
        TSharedPtr<const FDVSEventBatch, ESPMode::ThreadSafe> Batch;
        /** The frame's window and capture-time camera: every record of the batch carries it. */
        FSensorTimingInfo Timing;
        /** The frame's valid outputs, in order. */
        TArray<FDVSOutputConfig> Outputs;
        FColor BackgroundColor = FColor::Black;
        FColor PositiveColor = FColor::Black;
        FColor NegativeColor = FColor::Black;
        /** The frame's capture-time raster: the visualization's paint raster. */
        FIntPoint PaintRaster = FIntPoint::ZeroValue;
        /** GetFrameRaster of Timing: the visualization record's raster. */
        FIntPoint RecordRaster = FIntPoint::ZeroValue;
        /** Paint the visualization (it is needed, and the buffer is the paint raster's size). */
        bool bPaint = false;
        /** A visualization record may be emitted (VisualizationBufferNum not 0). */
        bool bHaveVisualization = false;
        /** The live view was on at the gather: the delivery uploads the visualization. */
        bool bLiveView = false;
        TSharedPtr<FDVSComputeState, ESPMode::ThreadSafe> State;
        FDVSFrameStep Step;
    };
    /** The batch step's computing (a pool thread): the visualization painted, the batch's counts, and its records in
     *  the order of its outputs (event files as deferred data records, the visualization as an image record). */
    static FCameraFrameOutput ComputeBatch(FBatchJob&& Job);
    /** Record what the frame's export will read of the DVS (CapturedDvsFrameSettings), from the sensor now and
     *  the capture's timing (its camera). */
    void RecordDvsFrameSettings(const FSensorTimingInfo& TimingInfo);

public:
    /**
     * The data record of one event file of a batch, its payload DEFERRED: the encode runs on the thread of the
     * payload's first reader (the file sink's export pool), never where the record is made or emitted. Public and
     * static so the export-queue tests emit exactly the record a frame's delivery emits
     * (RealisticSensors.Export.Queue.DVS*).
     * @param Type       EventsBinary (.dvs, DVS2), EventsCSV (.csv) or EventsEVT2 (.evt2); any other type is a
     *                   programming error (check).
     * @param Subfolder  The output's subfolder: the record's channel.
     * @param Batch      The batch, shared read-only with the encode.
     * @return The record (DataEncoding set).
     */
    static FCameraFrameRecord MakeEventFileRecord(EDVSOutputType Type, const FString& Subfolder,
        const TSharedRef<const FDVSEventBatch, ESPMode::ThreadSafe>& Batch);

    /**
     * Sort events by timestamp and encode them as Prophesee EVT2 bytes.
     *
     * Public and static only so the automation tests can drive the exact bytes
     * that an EVT2 event file holds (MakeEventFileRecord), rather than a reimplementation of them (same
     * reason USensorApiSubsystem::DecodeRequestBody is public). Takes Events by
     * value because it must sort them and callers own their batch.
     *
     * @param Events  The events; stably sorted by TimestampNs before encoding (events of one
     *                timestamp keep their order). A non-zero Polarity is ON; X and Y above 2047
     *                are masked (DVSEvt2::Encode).
     * @return The EVT2 words as bytes, 4 per word in the host's byte order (little-endian on
     *         every platform RS builds for), with no file header; empty when Events is empty.
     */
    static TArray<uint8> EncodeEventsToEvt2(TArray<FDVSEvent> Events);

    /**
     * Encode one batch as the bytes of a DVS2 `.dvs` file (README_DVS.md "DVS2 binary layout"):
     * the 40-byte header, then 13 bytes per event in the order given. Public and static for the
     * same reason as EncodeEventsToEvt2: a .dvs event file holds exactly these bytes (MakeEventFileRecord), and they
     * carry a time in every record, so a rendered reference cannot pin them.
     * Test: RealisticSensors.DVS.Dvs2.BytesMatchTheLayout.
     *
     * @param Events          The events: per event uint16 X, uint16 Y, int64 TimestampNs and uint8
     *                        Polarity, as they are.
     * @param FrameNumber     Written to the header as an int64.
     * @param CaptureStartNs  The event window's start, ns; written to the header as an int64.
     * @param CaptureEndNs    The event window's end, ns; written to the header as an int64.
     * @param Width           Image width; written to the header as an int32.
     * @param Height          Image height; written to the header as an int32.
     * @return "DVS2", the header fields in this order and the event count (int32), then the
     *         events; every value in the host's byte order (little-endian on every platform RS
     *         builds for). 40 + 13 * Events.Num() bytes.
     */
    static TArray<uint8> EncodeEventsToDvs2(const TArray<FDVSEvent>& Events, int64 FrameNumber,
        int64 CaptureStartNs, int64 CaptureEndNs, int32 Width, int32 Height);

private:
    /** Hand the batches that came back over (held for their source RGB where it is in flight). bStopAtCap (a "drop"
     *  session's asynchronous capture): only while the frame worker has room; the rest wait, in order, for a later
     *  capture. */
    void ProcessCompletedBatches(bool bStopAtCap);
    /** Wait for everything the generator holds (FlushAllPending) and export each batch, in frame
     *  order: a synchronous capture's delivery, and the session-end drain. Returns the count exported
     *  (a refused frame not counted). */
    int32 ExportFlushedBatches(bool bAtSessionEnd);
    /** Add the frames the generator lost since the last call to the session's account
     *  (SessionStatsToJson's `generator_*` keys; FReadbackRendezvous::NoteLostWithoutQueues). */
    void NoteGeneratorLosses();
    /** Count frames whose events were made but discarded unexported (generator_frames_dropped_incomplete), with a
     *  Warning. */
    void NoteDiscardedFrames(int32 Count);
    /** This session's generator losses: frames whose events were lost (FDVSPipelineStats::FailedBatches) or
     *  discarded unexported (NoteDiscardedFrames). */
    int64 SessionGeneratorDroppedIncomplete = 0;
    /** This session's full-queue waits (session_stats generator_waits / generator_wait_ms, source_rgb_waits /
     *  source_rgb_wait_ms): the generator's (the difference of IDVSEventGenerator::GetRoomWaitStats across each
     *  ProcessFrame) and the source RGB in flight's (LandSourceRgb's flush at SourceRgbMaxInFlight), in wall ms. */
    int64 SessionGeneratorWaits = 0;
    double SessionGeneratorWaitMs = 0.0;
    int64 SessionSourceRgbWaits = 0;
    double SessionSourceRgbWaitMs = 0.0;

    /** Frame number of the last capture, submitted to the generator or dropped by the session's backlog policy: how
     *  many captures after its own a batch is handed over is measured against it (per-frame metadata
     *  `dvs_stats.pipeline_latency_frames`). */
    int64 LastSubmittedFrameNumber = INDEX_NONE;
    /** The generator's loss counter (FDVSPipelineStats::FailedBatches) as last reported. Zeroed where the
     *  generator's own is: a session start (its Reset) and a new generator. */
    int32 NotedFailedBatches = 0;
    /** Export one completed batch: gathered here, on the game thread, with the settings its frame was captured
     *  with (the base's and CapturedDvsFrameSettings, both taken here), and handed to the frame worker, which
     *  computes its records; they and the frame's metadata reach the sinks at its delivery. A frame with either copy
     *  missing is not exported: an Error here, after the one its source RGB step logged (GatherSourceRgb), when it
     *  had a source RGB to emit. The per-tick poll and the session-end drain both go through here.
     *  @param Batch  The completed batch, moved in (shared read-only from here on).
     *  @return false when the frame was refused (a copy missing): the caller does not count it as
     *          exported, so it shows as lost (session_stats frames_unaccounted). */
    bool ExportBatch(FDVSEventBatch&& Batch);
    /** The batch step whose metadata is being written, for the length of it (PopulateFrameMetadata); null
     *  otherwise. */
    const FDVSFrameStep* ExportingFrame = nullptr;
    /** Drop what captures kept (PendingSourceRGBFilePaths, SourceRgbLostFrames) for every frame older than the oldest one the
     *  generator still holds. Called after a gather of batches (ProcessCompletedBatches, ExportFlushedBatches) and after a
     *  batch step's delivery made outside one (DeliverFrameMetadata), never while batches are being gathered
     *  (bGatheringBatches). */
    void ForgetFramesNoLongerHeld();

    /** The DVS window test installs a fake generator and drives ProcessCapturedData under
     *  -nullrhi (no render target content is read); a friend is the narrower change. */
    friend class FRSCaptureTimeDVSWindowTest;
    friend class FRSCaptureTimeDVSWindowResetsTest;
    /** The export-queue tests emit a frame's event-file records (MakeEventFileRecord) with the sensor's frame settings
     *  (MakeFrameSettings) (RealisticSensors.Export.Queue.DVS*). */
    friend struct FRSExportQueueTestAccess;
    /** The synchronous-capture tests install a generator and read the session's account
     *  (RealisticSensors.DVS.Synchronous.*). */
    friend struct FRSDVSSensorTestAccess;
    /** The GPU readback tests drive the real generator through ProcessCapturedData and open each
     *  capture's tick on the account (RealisticSensors.DVS.GpuReadback.*). */
    friend struct FRSDVSGpuReadbackTestAccess;
    /** Installs a generator, hand-feeds the source RGB and reads the records a frame emits
     *  (RealisticSensors.Sink.RecordsFromDVSFrame). */
    friend class FRSSinkDVSFrameRecordsTest;
    /** Hand-feeds HDR pixels to the diagnostic log and reads the rows it emits
     *  (RealisticSensors.Sink.RowsFromDVSDiagnostic). */
    friend class FRSSinkDVSDiagnosticRowsTest;
    /** Installs a generator, captures and lands frames and reads which settings their records used
     *  (RealisticSensors.DVS.CaptureTimeSettings.*). */
    friend struct FRSDVSCaptureTimeTestAccess;
    /** Opens the diagnostic table of a DVS whose frames go through the frame worker, where no row can be read under
     *  -nullrhi (RealisticSensors.DVS.OnWorker.TableClosesAfterHandedOverFrames). */
    friend struct FRSDVSWorkerTestAccess;

    /** Whether this capture's source RGB goes through SourceRgbReadback: Async readback, an asynchronous capture,
     *  the diagnostic log off (it reads the target in the capture anyway, and the source RGB shares that read), and a
     *  SourceRGB output; whether the target can be queued is QueueSourceRgbReadback's. */
    bool ReadsSourceRgbAsync(const FSensorTimingInfo& TimingInfo) const;
    /** Gather the source RGB of the frames in flight whose readback landed (GatherSourceRgb: the frame worker computes
     *  it, its delivery emits it), oldest first, stopping at the first still in flight; one that can never land is
     *  given up (SourceRgbLostFrames, a Warning). bWait: flush the queue
     *  first (bounded, 5 s) and give up on whatever still has not landed, so nothing is left in flight; OutWaitSeconds,
     *  when given, receives that flush's wall time. bStopAtCap (a "drop" session's asynchronous capture): stop, leaving
     *  the rest in flight, as soon as the frame worker has no room, instead of waiting for it. */
    void LandSourceRgb(bool bWait, bool bStopAtCap, double* OutWaitSeconds = nullptr);
    /** Export the held batches (BatchesAwaitingSourceRgb) from the oldest while the oldest's frame has no source RGB
     *  in flight (and, with bStopAtCap, while the frame worker has room). Returns how many were exported (a refused
     *  frame not counted). */
    int32 ExportBatchesAwaitingSourceRgb(bool bAtSessionEnd, bool bStopAtCap);
    /** The session's backlog policy "drop" at an asynchronous capture: why this frame would wait, so it is dropped whole
     *  before the generator takes it. Four reasons, judged in this order once what has landed went (LandSourceRgb) and
     *  the steps that have finished are delivered: the frame worker has no room for the frame's steps (two with a
     *  SourceRGB output, else one); the frames taken and not yet handed over would exceed MaxFramesTakenAhead; the
     *  generator's queue is at its limit (IDVSEventGenerator::HasRoomForFrame); or this frame's source RGB would bring
     *  the readbacks in flight to SourceRgbMaxInFlight.
     *  @param TimingInfo     The capture's timing.
     *  @param WindowStartNs  The frame's event-window start (what HasRoomForFrame is asked about).
     *  @return The reason, for the log; null when the frame is taken (Wait, a synchronous capture, or room everywhere). */
    const TCHAR* DropsFrameByPolicy(const FSensorTimingInfo& TimingInfo, int64 WindowStartNs);
    /** Under "drop" (bStopAtCap, a "drop" session's asynchronous capture): whether one more frame step can be handed to
     *  the frame worker without a cap wait, once the steps that have FINISHED are delivered (MakeFrameWorkerRoom, which
     *  never waits). A landed source RGB or a batch is held back for room only where "wait" would block.
     *  @param bStopAtCap  Whether the caller stops at the worker's cap.
     *  @return true when the step may be handed over now, and always when not bStopAtCap. */
    bool HasRoomForStep(bool bStopAtCap);

public:
    /**
     * Under a session's Drop backlog policy, the most frames the generator may have taken whose batch is not yet handed
     * to the frame worker (CountFramesTakenAhead), the frame about to be taken included: a capture that would exceed it
     * is dropped before the generator takes it. Why 8, the readback queues' depth: each such frame holds an entry in
     * two stores of 16 (the base's CapturedFrameSettings, CapturedDvsFrameSettings), and a dropped capture's entry is
     * released at its drop, so the stores hold at most these 8 plus the frames the generator lost (each kept until it
     * is the oldest of more than 16): a taken frame's copy is pushed out only after 8 or more lost frames newer than
     * it. It counts READY batches too, which both generators' own limits leave uncapped (GPU: requests not yet
     * ready, 4; CPU: frames not yet computed, 7), so the generator's lists never hold more than 8 frames under
     * "drop" (on the GPU generator, 8 event payloads). Above the deepest a GPU or CPU frame normally waits before its
     * batch is handed over (1-4 captures), so a session that keeps up drops nothing for it. Under Wait it is not
     * read: the waits bound the same lists.
     */
    static constexpr int32 MaxFramesTakenAhead = FSensorAsyncReadback::MaxPendingRequests;

protected:
    /** The frames the generator took whose batch is not yet handed to the frame worker: GetPendingCount (ready or not)
     *  plus BatchesAwaitingSourceRgb. Bounded by MaxFramesTakenAhead under "drop".
     *  @return That count. */
    int32 CountFramesTakenAhead() const;

private:
    /** Export a batch the generator handed back now, or hold it behind the source RGB its frame (or an older held
     *  batch) still waits for. */
    void ExportOrHoldBatch(FDVSEventBatch&& Batch);
    /** A capture's timing with the frame's window [WindowStartNs, the capture's end]: what every record of a DVS frame
     *  carries (ADR-0034 decision A). */
    static FSensorTimingInfo StampFrameWindow(const FSensorTimingInfo& TimingInfo, int64 WindowStartNs);
    /** Whether any of InOutputs is a valid SourceRGB output.
     *  @param InOutputs  The outputs: the sensor's (at a capture, or session-level) or a frame's copy. */
    static bool HasSourceRgbOutput(const TArray<FDVSOutputConfig>& InOutputs);
    /** Read HDR pixels synchronously from the render target. Returns false on failure. */
    bool ReadHDRPixels(TArray<FLinearColor>& OutPixels);

    /** What a capture emits itself, stamped with the frame's window [WindowStartNs, the capture's
     *  end]: the diagnostic row (HDRPixels given and the log enabled) and the source RGB (gathered for the frame
     *  worker), whose file names its delivery keeps for the frame's metadata. HDRPixels: the render target's contents
     *  when the caller already read them (moved from by the source RGB), else null (the source RGB reads them
     *  itself). */
    void EmitCaptureOutputs(const FSensorTimingInfo& TimingInfo, int64 WindowStartNs, TArray<FLinearColor>* HDRPixels);

    /** The columns of the table "DVS diagnostic": names, types, the text form the CSV always had. */
    static TArray<FSensorRowColumn> DiagnosticColumns();
    /** Emit one Rows record of the table at DiagnosticTablePath (rows, or none to open / close it). */
    void EmitDiagnosticRows(FSensorRows&& Rows, const FSensorTimingInfo* TimingInfo, bool bCloses);
    /** Open the table at the sensor's export folder of the moment (the file sink writes the header). */
    void OpenDiagnosticTable();
    /** Close the open table, if any: the next frame opens it again, where the sensor then points. */
    void CloseDiagnosticTable();

    /** Compute per-frame ΔL statistics from the HDR pixels and emit them as one row of the table. */
    void UpdateDiagnosticLog(const FSensorTimingInfo& TimingInfo, const TArray<FLinearColor>& HDRPixels);
};
