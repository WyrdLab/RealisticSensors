#pragma once

#include "CoreMinimal.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Core/SensorInterface.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/CapturedFrameStore.h"
#include "Core/SensorMetadata.h"
#include "Core/ReadbackRendezvous.h"
#include "Core/SensorOutputTypes.h"
#include "Core/SensorSink.h"
#include "Core/SensorOutput.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorFrameWorker.h"
#include "Core/PackedWorld.h"
#include "CameraSensors/CameraSensorTypes.h"
#include "CameraSensors/FirstFrameShaders.h"
#include "Engine/TextureRenderTarget2D.h"
#include "CameraSensorBase.generated.h"

class USensorController;

/** A frame the readback rendezvous decided to export. */
struct FReadbackFrame
{
    /** The frame to export — every required queue has it landed. */
    int64 Frame = INDEX_NONE;
    /** This tick's capture timing: a fallback only; the export uses the readback's own. */
    FSensorTimingInfo TimingInfo;
    /** Per slot, in UCameraSensorBase::GatherReadbackSlots order: its name and its state. */
    TArray<FString, TInlineAllocator<8>> SlotNames;
    TArray<FReadbackRendezvous::ECompanion, TInlineAllocator<8>> PerSlot;

    /** The named slot's entry for Frame landed and can be polled (required slots always).
     *  @param SlotName  The slot's name (FCameraReadbackSlot::Name), matched ignoring case
     *                   (FString's == with a TCHAR*).
     *  @return true when SlotNames holds the name and its PerSlot state is Matched; false for a
     *          name it does not hold, and for a slot that Missed, failed its copy or timed out. */
    bool Has(const TCHAR* SlotName) const
    {
        const int32 i = SlotNames.IndexOfByKey(SlotName);
        return i != INDEX_NONE && PerSlot.IsValidIndex(i) && PerSlot[i] == FReadbackRendezvous::ECompanion::Matched;
    }
};

/** One readback queue of a camera sensor's frame set. */
struct FCameraReadbackSlot
{
    IReadbackRendezvousQueue* Queue = nullptr;   // an FSensorAsyncReadback (a fake in the tests)
    FString Name;
    bool bRequired = true;
    /** Unset: part of every frame. Set: whether the frame of that number was captured with this queue's pass, as
     *  the frame recorded it at its capture (FReadbackQueueSlot::IsPartOfFrame, RS ADR-0052). */
    TFunction<bool(int64 Frame)> IsPartOfFrame;
};

/** What a camera frame's export reads of the sensor besides its pixels and its timing, copied when the
 *  frame is captured (UCameraSensorBase::PerformCapture) and taken out by its export, ticks later: a
 *  setting changed while the frame is in flight applies from the frame captured after the change
 *  (testbed perf 3d, decision 3). Plain values, no pointer into the sensor or the world. The pose and
 *  the camera travel in the frame's FSensorTimingInfo instead. */
struct FCameraFrameSettings
{
    /** The identity the frame's records carry (FSensorOutput::ResolveIdentity). */
    FSensorRecordIdentity Identity;
    /** The sink list the frame's records go to (FSensorOutput::ResolveEmitTarget). */
    FSensorEmitTarget Target;
    /** ImageWidth x ImageHeight. */
    FIntPoint Raster = FIntPoint::ZeroValue;
    /** bIsHDR: which of the readback's formats the frame's pixels are. */
    bool bIsHDR = false;
    /** CommonSettings.bExportFrameMetadata. */
    bool bExportFrameMetadata = false;
    /** CommonSettings.MetadataSubfolder. */
    FString MetadataSubfolder;
};

/** One record a camera frame emits, built by the frame's computing on the frame worker and handed to the sinks when
 *  the frame is delivered: an image (FSensorOutput::EmitFrameImage) or, with a DataEncoding, a data file
 *  (FSensorOutput::EmitFrameData: the DVS's event files). Every field of that call but the record identity and the
 *  sink list, which are the frame's capture-time settings (FCameraFrameOutput::Settings). Plain values and a
 *  thread-safe payload: made on any thread, emitted on the game thread. */
struct FCameraFrameRecord
{
    explicit FCameraFrameRecord(FSensorPayloadRef InPayload) : Payload(MoveTemp(InPayload)) {}

    /** The channel (the file sink's subfolder). */
    FString Channel;
    /** The file extension, without the dot. */
    FString Extension;
    /** An image: the pixels, an LdrImage or HdrImage payload. A data record: its Binary or Text bytes (may be
     *  deferred, FSensorPayload::MakeDeferredBinary / MakeDeferredText). */
    FSensorPayloadRef Payload;
    /** None: an image, and the fields below say how. Anything else: a data record of that encoding, and the fields
     *  below are not read. */
    ESensorDataEncoding DataEncoding = ESensorDataEncoding::None;
    /** What the pixels mean; of Payload's kind. */
    ESensorPixelEncoding Encoding = ESensorPixelEncoding::None;
    /** The file sink's encoding. */
    EImageExportFormat Format = EImageExportFormat::PNG;
    /** JPG quality. */
    int32 Quality = 90;
    /** The raster the frame was captured at (UCameraSensorBase::GetFrameRaster at its gather). */
    FIntPoint Raster = FIntPoint::ZeroValue;
    /** The camera at capture (FSensorTimingInfo::CameraIntrinsics); unset for none. */
    TOptional<FSensorCameraIntrinsics> Camera;
};

/** A sensor's own part of a frame computed on the frame worker: what the frame's computing found that only that
 *  sensor's delivery reads (UCameraSensorBase::DeliverFrameMetadata). A sensor derives its own; plain values, safe to
 *  make and destroy on any thread. */
struct FCameraFrameExtension
{
    virtual ~FCameraFrameExtension() = default;
};

/** One camera frame computed on the sensor's frame worker (UCameraSensorBase::ComputesFramesOnWorker): what the
 *  game thread hands to the sinks, the live view and the frame metadata when the frame is delivered. Safe to make
 *  and destroy on any thread (the frame worker's rule): no UObject, no pointer into the sensor. */
struct FCameraFrameOutput
{
    /** The frame's own timing: its readback's, as its capture stamped it. */
    FSensorTimingInfo Timing;
    /** The frame's capture-time settings, taken out of the store at its gather (the base fills it). */
    FCameraFrameSettings Settings;
    /** The records to emit, in the order they are emitted. */
    TArray<FCameraFrameRecord, TInlineAllocator<2>> Records;
    /** The live view's pixels (an LdrImage payload at the frame's raster), when the live view was on at the gather;
     *  may be one of Records' payloads, shared. */
    TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> Visualization;
    /** The sensor's own part (FCameraFrameExtension), for its DeliverFrameMetadata; null for none. */
    TSharedPtr<const FCameraFrameExtension, ESPMode::ThreadSafe> Extension;
};

/** A camera frame's computing (TSensorFrameWorker's FCompute): runs on a pool thread, obeys the frame worker's rule
 *  (SensorFrameWorker.h), and returns the frame's finished output. */
using FCameraFrameCompute = TUniqueFunction<FCameraFrameOutput()>;

/** The base of RS's camera sensors (RGB, depth, optical flow, DVS, segmentation, thermal): a scene
 *  capture that renders ImageWidth x ImageHeight at each capture, reads the frame back from the GPU
 *  a few frames later and exports it through the sensor's sinks. Abstract. */
UCLASS(Abstract, ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UCameraSensorBase : public USceneCaptureComponent2D, public ISensorInterface
{
    GENERATED_BODY()

public:
    UCameraSensorBase();
    virtual ~UCameraSensorBase();

    // ========================================================================
    // UActorComponent Interface
    // ========================================================================

    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void OnAttachmentChanged() override;

#if WITH_EDITOR
    /** Remembers a session-fixed field's value, so a refused edit is put back (FSessionFixedEditorEdit). */
    virtual void PreEditChange(FProperty* PropertyAboutToChange) override;
    virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
    /** A session-fixed field is not editable while a running session records the sensor. */
    virtual bool CanEditChange(const FProperty* InProperty) const override;
#endif

    // ========================================================================
    // ISensorInterface Implementation
    // ========================================================================

    virtual void InitializeSensor() override;
    virtual bool PerformCapture(const FSensorTimingInfo& TimingInfo) override;

    virtual bool IsInitialized() const override { return bIsInitialized; }
    virtual ESensorType GetSensorType() const override PURE_VIRTUAL(UCameraSensorBase::GetSensorType, return ESensorType::None;);
    virtual FString GetSensorName() const override;

    virtual FSensorCommonSettings& GetCommonSettings() override { return CommonSettings; }
    /** ImageWidth and ImageHeight, 1..8192: every target, queue and buffer is sized from them at init. */
    virtual TOptional<FInt32Interval> GetSessionFixedRange(const FProperty* Property) const override;

    virtual FString GetExportBasePath() const override;
    virtual FString GetExportPath(const FString& MethodName, int64 FrameNumber, const FString& Extension) const override;

    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;
    virtual void ExportConfigMetadata() override;
    virtual void ExportFrameMetadata(const FSensorTimingInfo& TimingInfo, const TArray<FString>& OutputFiles) override;
    virtual void OnExportPathChanged() override;
    virtual void SetFrameCounter(int64 NewValue) override;

    /** Flushes every managed readback, then exports what was still in flight
     *  (DrainCapturedData) — while the path and frame counter are still the ending
     *  session's. Without it the last ~3 frames of a free-running session
     *  were never written. */
    virtual void OnRecordingSessionEnded() override;
    /** Sets the session's warm-up declaration and readback account, then restates sensor_config.json
     *  (ISensorInterface's default). */
    virtual void OnRecordingSessionStarted() override;

    virtual FOnSensorCaptureComplete& OnCaptureCompleteDelegate() override { return OnCaptureComplete; }

    virtual void SetSessionBacklogPolicy(ESensorBacklogPolicy Policy) override { SessionBacklogPolicy = Policy; }
    virtual ESensorBacklogPolicy GetSessionBacklogPolicy() const override { return SessionBacklogPolicy; }
    /** The frames the rendezvous's gather (or the DVS at its capture) dropped whole under the session's Drop policy
     *  (FReadbackRendezvous::FStats::FramesDroppedByPolicy).
     *  @return That count, this session's; 0 for a sensor not on the frame worker. */
    virtual int64 GetFramesDroppedByBacklogPolicy() const override { return Rendezvous.GetStats().FramesDroppedByPolicy; }

    // ========================================================================
    // Control Mode
    // ========================================================================

    /**
     * Change the control mode at runtime.
     * Automatically unregisters from old controller(s) and registers with new one(s).
     * REFUSED while the sensor is being recorded (an active world session it is registered
     * in, or a capturing / paused controller that drives it): an Error is logged and nothing
     * changes — there is no return value, so check GetCommonSettings().ControlMode. Stop
     * recording / capturing first.
     * @param NewMode  The control mode to switch to; the current mode does nothing.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Control")
    void SetControlMode(ESensorControlMode NewMode);

    /**
     * Get the effective target controller.
     * Returns explicit TargetController if set, otherwise owner's SensorController.
     * @return The controller; nullptr when no TargetController is set and the owner has no
     *         SensorController.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Control")
    USensorController* GetTargetController() const;

    // ========================================================================
    // Recommended Defaults
    // ========================================================================

    /** Set/reset recommended default parameters. These are set when the sensor is first added.
    * Use this to revert any changes made to sensor configuration variables.
    * Refused WHOLE while a running session records the sensor: one Error, nothing changed (a
    * partial reset mid-session changed outputs, capture source and a DVS's modes under a running
    * session). Otherwise ApplyRecommendedDefaults writes the class's defaults, then the 640x480
    * raster goes through SetResolution: an initialized sensor is shut down for its next session to
    * initialize or, Manual, initialized again in place. Test:
    * RealisticSensors.SessionFixed.RecommendedDefaultsTakeTheOnePath.
    */
    UFUNCTION(CallInEditor, BlueprintCallable, Category = "Realistic Sensors")
    void SetRecommendedDefaults();

    //~ ========================================================================
    //~ Common Settings
    //~ ========================================================================

    /** The settings every sensor shares (FSensorCommonSettings): what drives it, where it writes,
     *  which metadata it writes and how it follows world changes. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", meta = (ShowOnlyInnerProperties))
    FSensorCommonSettings CommonSettings;

    // ========================================================================
    // Resolution Configuration
    // ========================================================================

    /** The image width in pixels (default 640).
     *  Session-fixed (with ImageHeight; range 1..8192, GetSessionFixedRange): change it through
     *  SetResolution or configure_sensor, which refuse it while a session records the sensor and
     *  rebuild the sensor between sessions. A direct C++ or Blueprint write bypasses that check. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (ClampMin = "1", ClampMax = "8192"))
    int32 ImageWidth = 640;

    /** The image height in pixels (default 480). Session-fixed: see ImageWidth. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (ClampMin = "1", ClampMax = "8192"))
    int32 ImageHeight = 480;

    /**
     * Set the raster, through FSensorInterfaceUtils::ChangeSessionFixedField: refused outside 1..8192
     * and while a running session records the sensor; between sessions an initialized sensor is shut
     * down (the next session that drives it initializes it) or, Manual, initialized again in place.
     * @param Width   New image width in pixels, 1..8192.
     * @param Height  New image height in pixels, 1..8192.
     * @return false when refused (logged with the reason); the raster is unchanged.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Resolution")
    bool SetResolution(int32 Width, int32 Height);

    /**
     * The image's width-to-height ratio.
     * @return ImageWidth / ImageHeight; 1 when ImageHeight is not positive.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Resolution")
    float GetAspectRatio() const;

    /**
     * The image width.
     * @return ImageWidth, in pixels.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Resolution")
    int32 GetImageWidth() const { return ImageWidth; }

    /**
     * The image height.
     * @return ImageHeight, in pixels.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Resolution")
    int32 GetImageHeight() const { return ImageHeight; }

    /**
     * The number of pixels in one image.
     * @return ImageWidth * ImageHeight.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Resolution")
    int32 GetPixelCount() const { return ImageWidth * ImageHeight; }

    //~ ========================================================================
    //~ Lumen / SunSky Compatibility
    //~ ========================================================================

    // NOTE: with this on, RGB and depth keep a view state and do not cut, so a capture just after a
    // camera move is culled by the previous capture's occlusion: the FIXME in CapturePasses.
    /** Force Lumen global illumination and reflections on this capture (overriding its post-process
     *  settings) and keep a persistent view state for their history. Off: the project's methods, and
     *  no view state unless the image is a post-process material's or
     *  bThermalUsesDistanceFieldShadows is set. Default on; applied at init and on an editor change.
     *  With it on, RGB and depth can miss surfaces for a few captures after a camera move (a known
     *  bug). With it off the engine's auto exposure has no history to adapt from: on a map that
     *  relies on auto exposure a finished-colour picture can come out black; fix the exposure in
     *  this sensor's PostProcessSettings (AutoExposureMethod Manual) or leave this on. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Advanced")
    bool bUsingLumen = true;

    // Opt in to material-driven Global Distance Field sun-shadow (ADR-0014, its folded GDF section; S09).
    // Forces a persistent FSceneViewState on this capture so the GDF is prepared for
    // the capture view — without it a one-shot/unlit capture destroys its ViewState
    // each frame and GetDistanceToNearestSurfaceGlobal reads a dead uniform 0.
    // Independent of bUsingLumen so an *unlit* thermal pass can
    // enable it. When set, sensor init asserts the mesh-DF cvars are live (fail loud
    // if a level disabled DFs under HWRT). Default off — costs a retained ViewState.
    /** Thermal, the dormant Global Distance Field sun-shadow path (bThermalUsesSunShadowDepthMap
     *  replaced it): keep a persistent view state on this capture, and log an Error at init when
     *  mesh distance fields are not generated. Default off; costs a retained view state. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Advanced")
    bool bThermalUsesDistanceFieldShadows = false;

    // Opt in to sun-POV depth-shadow-map cast shadows (ADR-0014, S09 slice-2 —
    // REPLACES the GDF path above, which is kept dormant). When set, the thermal
    // capture path asks UThermalWorldSubsystem to render a sun-POV orthographic
    // depth render-target just before this capture, and pushes its world→shadow
    // basis to MPC_ThermalScene; the thermal material samples that RT to cool
    // shadowed ground (Vis → solar-gain seam). General (any geometry, no authored
    // heightmap), any-GPU, headless-safe. Default off — costs one extra ortho
    // depth render per capture. Mutually exclusive with the GDF flag above.
    /** Thermal sensor, material mode: render a depth map from the sun just before each capture, so
     *  the thermal material cools ground in the shadow of any geometry. Default off; costs one
     *  extra depth render per capture. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Advanced")
    bool bThermalUsesSunShadowDepthMap = false;

    // ========================================================================
    // Async Readback Configuration
    // ========================================================================

    // NOTE: there is no setting that turns the readback off. Every camera sensor reads its frames
    // back through GPU readback queues, and a frame is delivered in the tick that captured it by
    // FSensorTimingInfo::bSynchronous (the world subsystem's Manual mode or its bSynchronousCapture,
    // a USensorController's bSynchronousCapture) — not by a per-sensor flag. A sensor CLASS that
    // reads its own passes instead of the base image says so in EnqueuesBaseReadback().

    /** True once the base readback queue is up: on every initialized camera sensor. Whether the
     *  sensor's captures fill it is EnqueuesBaseReadback() (GatherReadbackSlots lists it only then).
     *  @return true when the queue is initialized; false before the sensor is initialized and after
     *          shutdown. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Readback")
    virtual bool IsAsyncReadbackEnabled() const;

    /**
     * How many frames a capture typically waits for its GPU readback.
     * @return 3 while the readback queue is initialized; 0 otherwise.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Readback")
    int32 GetAsyncLatencyFrames() const;

    //~ ========================================================================
    //~ Visualization Render Target
    //~ ========================================================================

    /** Keep an 8-bit preview render target (GetVisualizationRenderTarget, shown by ASensorDisplay),
     *  updated as each frame is exported. Read at init; an editor change makes or releases it at
     *  once; a change from Blueprint or C++ neither makes nor releases it (cleared, it stops updating). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    bool bEnableVisualizationRT = true;

    /**
     * Whether the sensor has a visualization render target to show.
     * @return true when bEnableVisualizationRT is set and the target exists (it is made when the
     *         sensor initializes, for a sensor class that supports visualization).
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Visualization")
    bool IsVisualizationEnabled() const { return bEnableVisualizationRT && VisualizationRT != nullptr; }

    // ========================================================================
    // Render Target Access
    // ========================================================================

    /**
     * The render target the sensor captures into.
     * @return The target; nullptr before the sensor is initialized and after shutdown.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|RenderTarget")
    UTextureRenderTarget2D* GetRenderTarget() const { return RenderTarget; }

    /**
     * The 8-bit render target for previews and displays.
     * @return The target; nullptr when the sensor has none. Clearing bEnableVisualizationRT at
     *         runtime does not release it: the target is then returned but no longer updated.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|RenderTarget")
    UTextureRenderTarget2D* GetVisualizationRenderTarget() const { return VisualizationRT; }

    /**
     * Whether the capture render target holds floating-point (HDR) pixels.
     * @return true for a 16- or 32-bit float format; false for any other, and before the sensor is
     *         first initialized.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|RenderTarget")
    bool IsHDR() const { return bIsHDR; }

    // ========================================================================
    // Camera Intrinsics
    // ========================================================================

    /** The PINHOLE model from FOVAngle. NOTE: meaningless for an orthographic camera
     *  (ProjectionType), whose render never reads FOVAngle; its model is OrthoWidth — what
     *  sensor_config.json exports under "ortho".
     *  @return The pinhole intrinsics for ImageWidth x ImageHeight at FOVAngle. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Intrinsics")
    FCameraIntrinsics GetIntrinsics() const;

    /** The camera as its output states it: the raster, the projection, and — for a perspective
     *  camera only — the pinhole from GetIntrinsics(). THE one producer of both readings of it:
     *  sensor_config.json's "resolution" / "projection" / "intrinsics" (PopulateConfigMetadata) and
     *  the typed intrinsics on every image record (FSensorOutputRecord::CameraIntrinsics).
     *  NOTE: it is the camera NOW, and its two readers call it at different moments. PerformCapture
     *  snapshots it into the frame's timing record (FSensorTimingInfo::CameraIntrinsics), so an
     *  image record carries the camera its frame was CAPTURED with whenever it is exported; the
     *  config states the camera when the config was written (init, session start and end). After a
     *  FOV, projection or resolution change mid-session the frames captured before it carry the
     *  old camera, and the config on disk is the last one written.
     *  Tests: RealisticSensors.Sink.ImageRecordsCarryIntrinsics,
     *  RealisticSensors.CameraSensor.RecordCarriesCaptureTimeIntrinsics.
     *  @return ImageWidth x ImageHeight and the projection (ProjectionType); for a perspective
     *          camera also Fx, Fy, Cx, Cy in pixels from GetIntrinsics(), for an orthographic one
     *          those stay 0. */
    FSensorCameraIntrinsics DescribeCamera() const;

    // ========================================================================
    // Post-Process Material Support
    // ========================================================================

    /**
     * Load a post-process material by object path and add it to this capture's blendables.
     * @param MaterialPath  Object path of the material, e.g. "/Game/Folder/M_Name.M_Name".
     * @param Weight        Blend weight of the material in the post-process chain (1 = full).
     * @return false when nothing loads from MaterialPath (logged); true once it is added.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|PostProcess")
    bool AddPostProcessingMaterial(const FString& MaterialPath, float Weight = 1.0f);

    /**
     * Add a loaded material to this capture's blendables: its shaders are compiled first (in the
     * editor), PostProcessBlendWeight is set to 1, the post-process show flags are turned on and
     * Bloom, MotionBlur, ToneCurve, EyeAdaptation and ColorGrading off, and — when the sensor
     * decodes the material's output (DrawsPostProcessMaterialData) — bAlwaysPersistRenderingState
     * is set to true. Each call adds another entry; nothing is deduplicated.
     * @param Material  The material; null does nothing. One whose domain is not Post Process is
     *                  added anyway, with a Warning.
     * @param Weight    Blend weight of the material in the post-process chain (1 = full); stored
     *                  as given, not clamped.
     */
    void AddPostProcessingMaterial(UMaterialInterface* Material, float Weight = 1.0f);

    /**
     * Locked-final-color recipe: capture the full post-process chain
     * (SCS_FinalColorHDR = linear working-space HDR, no film tone curve) with exposure
     * fully deterministic — AEM_Manual (no adaptation lag by construction), physical-
     * camera exposure off, EyeAdaptation/ToneCurve/LocalExposure/ColorGrading/Bloom/
     * Vignette show flags off. Post-process optics (depth of field) reach the output.
     * Sibling of AddPostProcessingMaterial; no sensor calls this by default (the DVS's Optical
     * mode does; EDVSInputMode has the measurements behind the recipe). SCS_FinalColorHDR is
     * linear working-space HDR without the film tone curve; EyeAdaptation off forces AEM_Manual,
     * and LocalExposure and ColorGrading must be off too or a LUT and local exposure still apply.
     * @param ExposureBiasEV  The manual exposure, in EV (stops), written to
     *                        PostProcessSettings.AutoExposureBias as given (not clamped).
     */
    void SetupLockedFinalColorCapture(float ExposureBiasEV);

    // ========================================================================
    // Subclass Interface
    // ========================================================================

    /**
     * What the sensor does after this tick's passes are enqueued. The base exports the ready
     * readback frames through the rendezvous: up to FReadbackRendezvous::CatchUpFramesPerTick, every
     * frame under pressure, and everything when TimingInfo.bSynchronous (the queues were flushed).
     * Each frame is ExportReadbackFrame's, or, for a sensor that ComputesFramesOnWorker, gathered for
     * the frame worker (GatherFrame; RS ADR-0049). DVS, which reads no readback queue, overrides it to
     * submit the frame to its generator and hand the finished steps to the frame worker — and, when
     * TimingInfo.bSynchronous, to collect and export what the generator holds.
     * @param TimingInfo  This tick's capture timing; its bSynchronous says the queues were
     *                    flushed. Each exported frame gets it as FReadbackFrame::TimingInfo.
     */
    virtual void ProcessCapturedData(const FSensorTimingInfo& TimingInfo);

    /**
     * Export ONE frame the rendezvous decided on, inside the tick, for a sensor that does NOT
     * ComputesFramesOnWorker (depth, optical flow, thermal): poll each slot the frame Has() for exactly
     * Frame.Frame (PollAsyncPixelsHDRForFrame / PollResultForFrame), and export without the
     * others. Whatever it leaves in a queue for that frame is discarded after it returns. A sensor on
     * the frame worker writes GatherFrame instead and never reaches it.
     * @param Frame  The decided frame: its number, a fallback timing, and each slot's state.
     * @return false when the export REFUSED the frame (a capture-time copy of the sensor's own was
     *         missing, an Error logged): the rendezvous then does not count it as exported, and it
     *         shows as lost (frames_unaccounted). true otherwise, a poll that found no data included.
     */
    virtual bool ExportReadbackFrame(const FReadbackFrame& Frame)
        PURE_VIRTUAL(UCameraSensorBase::ExportReadbackFrame, return false;);

    /**
     * Whether this sensor's frames are computed on its frame worker (perf 3d): a class decision, read at init. When
     * true, the rendezvous's export of a frame GATHERS it (GatherFrame) instead of ExportReadbackFrame, the worker
     * computes it, and the game thread delivers it at the start of the sensor's next capture (or where the worker
     * is flushed: a synchronous capture, a session end or start, a path change, SetFrameCounter, teardown). A sensor
     * whose frames do not go through the rendezvous (the DVS) submits its own computings (SubmitFrameCompute).
     * @return false in the base; the RGB, segmentation and DVS sensors say true.
     */
    virtual bool ComputesFramesOnWorker() const { return false; }

    /**
     * Gather ONE frame the rendezvous decided on, for the frame worker (a sensor that ComputesFramesOnWorker), on
     * the game thread and inside the frame's export (GetFrameSettings, IsFrameHDR and GetFrameRaster read the
     * frame's capture-time settings): poll each slot the frame Has() for exactly Frame.Frame (a poll issues render
     * commands: it stays here), take the sensor's own capture-time copies out of its stores, and hand back the
     * frame's computing, which owns everything it reads by value (the polled pixels, the copies) and touches
     * nothing of the sensor. The base adds the frame's FCameraFrameSettings to its output.
     * @param Frame       The decided frame: its number, a fallback timing, and each slot's state.
     * @param OutCompute  Receives the computing; left unset when the poll found no data (nothing is submitted, and
     *                    the frame counts as exported, as an export that found none always did).
     * @return false when the frame is REFUSED (a capture-time copy of the sensor's own missing; an Error logged):
     *         it is not exported and counts as lost. The base refuses every frame (an Error): a sensor that
     *         ComputesFramesOnWorker overrides it.
     */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FCameraFrameCompute& OutCompute);

    /**
     * One frame of a sensor that ComputesFramesOnWorker was delivered: called on the game thread by the delivery,
     * after the frame's images, its live view and its metadata went out, inside its export scope (GetFrameSettings
     * reads its capture-time settings), in frame order. For what a sensor does per delivered frame that the in-tick
     * export did after its emits (segmentation's FramesExported). Must not flush or collect the frame worker (it is
     * handing frames out: a nested delivery is refused). The base does nothing.
     * @param Output  The delivered frame (its images already handed to the sinks).
     */
    virtual void OnFrameDelivered(const FCameraFrameOutput& Output) {}

    /**
     * The metadata step of a delivered frame (a sensor that ComputesFramesOnWorker): called on the game thread by
     * the delivery after the frame's records and its live view went out, before OnFrameDelivered, inside its export
     * scope. The base writes the frame's metadata (ExportFrameMetadata) with OutputFiles. A sensor whose frame is
     * delivered in steps overrides it (the DVS: its source RGB step keeps OutputFiles for its batch, and its batch
     * step writes the metadata with them, from its FCameraFrameOutput::Extension).
     * @param Output       The delivered frame.
     * @param OutputFiles  The output_files entries of its records the file sink took, in emit order.
     */
    virtual void DeliverFrameMetadata(const FCameraFrameOutput& Output, TArray<FString>&& OutputFiles);

    /** The format of the sensor's render target, read each time the target is created; an RGBA16f,
     *  RGBA32f, R16f or R32f one makes the sensor HDR (bIsHDR).
     *  @return The base: RGBA16f for SCS_SceneColorHDR, SCS_FinalColorHDR and
     *          SCS_SceneColorSceneDepth; R32f for SCS_SceneDepth and SCS_DeviceDepth; RGBA8 for
     *          every other CaptureSource. */
    virtual ETextureRenderTargetFormat GetRenderTargetFormat() const;
    /** The TargetGamma of the sensor's render target, read each time the target is created: the curve the
     *  tonemapper applies to the pixels it writes.
     *  @return The base: 0, the engine's choice by format, which is no curve for every format
     *          GetRenderTargetFormat gives. A sensor whose pixels are a picture to look at returns
     *          RS::ScreenGamma (RS ADR-0056); one whose pixels are data must not. */
    virtual float GetRenderTargetGamma() const { return 0.0f; }
    /** The TargetGamma of the live view's target. Nothing draws into that target (the pixels are uploaded), so the
     *  value changes no pixel: it only tells ASensorDisplay whether they are screen-encoded (RS ADR-0056).
     *  @return The base: 0, shown as they are; RS::ScreenGamma has the display decode them. */
    virtual float GetVisualizationGamma() const { return 0.0f; }
    /** Called after the render target is created (each InitializeSensor), before the readback
     *  queues and the config are; the base does nothing. */
    virtual void OnRenderTargetCreated() {}
    /** Whether the sensor draws a preview: the visualization target is created only when this and
     *  bEnableVisualizationRT are both true.
     *  @return false in the base. */
    virtual bool SupportsVisualization() const { return false; }
    /** Fill the preview image from the sensor's latest data; the base writes nothing. A subclass
     *  calls it itself, for the visualization target and for its own colorized exports (depth, optical
     *  flow, thermal: the sensors not on the frame worker; one on it hands its live view over as
     *  FCameraFrameOutput::Visualization).
     *  @param OutPixels  Receives the image, ImageWidth x ImageHeight row-major for an upload to the
     *                    visualization target (any other size is not uploaded). The base leaves it
     *                    unchanged. */
    virtual void GenerateVisualizationPixels(TArray<FColor>& OutPixels) {}

    //~ ========================================================================
    //~ Delegates
    //~ ========================================================================

    /** Fires after each successful capture, with the sensor and the frame number. The frame's
     *  files may not be written yet: they follow its GPU readback, a few frames later, unless the
     *  capture was synchronous. */
    UPROPERTY(BlueprintAssignable, Category = "Realistic Sensors")
    FOnSensorCaptureComplete OnCaptureComplete;

protected:
    /** Write this class's recommended defaults, all but the raster (SetRecommendedDefaults sets that
     *  after, through SetResolution). The constructors call it directly (the raster's member
     *  defaults are already 640x480); an override calls Super first. */
    virtual void ApplyRecommendedDefaults();

    /** Releases the render target, the readback queues and the visualization target (ISensorInterface::
     *  ShutdownSensor calls it). An override releases its own state first and calls Super last. */
    virtual void TeardownSensor() override;

    /**
     * Render every pass of this frame and enqueue its readbacks.
     *
     * Subclasses that add passes (the thermal material/id pass, the segmentation
     * instance pass) override this and call Super first, so that a synchronous
     * capture can drain ALL of a frame's readbacks before ProcessCapturedData
     * runs. Enqueueing a pass after PerformCapture returned would leave that
     * pass one frame behind the base colour pass.
     */
    virtual void CapturePasses(const FSensorTimingInfo& CaptureTimingInfo);

    /**
     * ONE render of the capture in progress through this component. Every pass of every camera
     * sensor renders through here, never through CaptureScene directly, because this is where
     * each render is told to the engine as a camera cut for the sensors that ask for it
     * (CutsCameraOnEveryRender): for them EVERY render of the capture is a cut (both draws of a
     * two-draw segmentation capture, RS ADR-0052 decision 9; both renders of material-mode
     * thermal with its material-id pass, RS ADR-0023, 2026-11-23); for every other sensor none
     * is. The flag is clear again when this returns, whatever the scene did with it. Why, and
     * what was measured, is at the definition.
     * NOTE: virtual for the tests alone, as the raw polls: a test sensor reads what the world lent the stencils at
     * each render of a real capture (RealisticSensors.Segmentation.Lookup.RealCaptureLendsEachByteAndReturnsTheRest).
     */
    virtual void RenderCapturePass();

    /**
     * Whether every render of this sensor's captures goes to the engine as a camera cut, so none
     * is culled by occlusion results this component's view state holds from another render (the
     * PREVIOUS capture's, or an earlier render of the same capture). A class decision, opt-in:
     * thermal (both modes) and segmentation say true — their image is a per-pixel function of
     * what is drawn, with nothing carried from an earlier frame, and the pictures one capture
     * makes are made under the same conditions. A sensor whose image uses the previous view must
     * not (optical flow), and for the lit sensors it is undecided: see the FIXME in CapturePasses.
     * @return True for a sensor whose every render is a camera cut; false (the default) for one
     *         that never cuts.
     */
    virtual bool CutsCameraOnEveryRender() const { return false; }

    /** What this sensor does with the objects of a world packed by FastGeo, for the one Warning it gives when it starts
     *  in such a world (Core/PackedWorld.h). Read at InitializeSensor.
     *  @return The base: Picture (draws them, labels nothing itself). Segmentation and thermal say their own. */
    virtual RS::PackedWorld::ESensorKind GetPackedWorldKind() const { return RS::PackedWorld::ESensorKind::Picture; }

#if WITH_EDITOR
    /**
     * The engine calls of the shader step a sensor that cuts the camera on every render makes (RS ADR-0053): the
     * early ask at InitializeSensor, and the rounds of "ask, wait" at a recording's first frame
     * (RS::FirstFrameShaders::RunAtRecordingStart). Editor builds only.
     * NOTE: virtual for the tests alone: a test sensor counts the calls and fakes what they find, with no GPU.
     * @return The engine's calls for this sensor's world (RS::FirstFrameShaders::EngineCallsFor).
     */
    virtual RS::FirstFrameShaders::FEngineCalls GetFirstFrameShaderCalls() const;

    /**
     * The rounds of "ask, wait" (RS ADR-0053, decision 2; RS::FirstFrameShaders::RunAtRecordingStart) at the first
     * capture of a recording, once: the first call after a recording begins (ResetRendezvousSession) makes them for a
     * sensor that cuts the camera on every render, and every later call of that recording does nothing. Reads the
     * world's switch (USensorWorldSubsystem::bWaitForShadersAtRecordingStart). Editor builds only.
     * @param TimingInfo The capture's timing: its frame number is the one the lines name.
     */
    void MakeFirstFrameShaderRoundsIfPending(const FSensorTimingInfo& TimingInfo);

    /**
     * Whether this recording's first-frame shader rounds are still to be made (MakeFirstFrameShaderRoundsIfPending
     * has not run since the recording began). Editor builds only.
     * @return True from a recording's start until its rounds ran.
     */
    bool AreFirstFrameShaderRoundsPending() const { return bShadersBeforeFirstFramePending; }

    /**
     * The rounds of "ask, wait" now, whatever the pending flag says, and without clearing it: for a sensor that draws
     * a pass with OTHER materials before the pass the flag's rounds cover (material-mode thermal's distance picture,
     * RS ADR-0055, which draws the scene's own materials before the swap). Nothing for a sensor that does not cut the
     * camera on every render. Editor builds only.
     * @param TimingInfo The capture's timing: its frame number is the one the lines name.
     * @param ForWhat    Named in the lines after the sensor's name, so these rounds' lines are told from the flag's.
     */
    void MakeFirstFrameShaderRoundsFor(const FSensorTimingInfo& TimingInfo, const FString& ForWhat);

    /**
     * Whether this sensor makes its first-frame shader rounds itself, later in its capture than PerformCapture would
     * (by calling MakeFirstFrameShaderRoundsIfPending from its own passes), because what it draws is set up only
     * there: material-mode thermal, after its material swap (RS ADR-0053, decision 10). The base then skips its own
     * call, so the rounds run once per recording either way. Editor builds only.
     * @return False (the default): PerformCapture makes the rounds before the passes.
     */
    virtual bool MakesFirstFrameShaderRoundsItself() const { return false; }
#endif

    /** Block until every managed readback's in-flight requests are retrievable.
     *  The base's own AsyncReadback is registered as managed, so it is covered. */
    void FlushManagedReadbacks();

    /** NOTE: wall time (ms) of the last PerformCapture's synchronous FlushManagedReadbacks — 0 when
     *  the capture was not synchronous. The thermal stage report books it. */
    double LastReadbackFlushMs = 0.0;

    /**
     * The queues one frame of this sensor is made of, primary first. The
     * base: its own AsyncReadback ("image") when it enqueues one. A sensor with companion
     * passes lists them with bRequired = false, under the channel name its warm-up and
     * session_stats use; the list must match what CapturePasses enqueues this tick.
     */
    virtual void GatherReadbackSlots(TArray<FCameraReadbackSlot>& Out) const;

    /**
     * Enqueue one pass's readback into Queue, a queue of this sensor's readback slots. A refused
     * enqueue (FSensorAsyncReadback::EnqueueReadback false: no render-target resource) is told to
     * the rendezvous under that slot's name and role (FReadbackRendezvous::NoteEnqueueRefused), so
     * the frame is a named drop (a required part) or exports without the channel as `missed` (a
     * companion) — never `frames_unaccounted`. Every pass of every camera sensor enqueues here.
     */
    void EnqueueSlotReadback(FSensorAsyncReadback& Queue, UTextureRenderTarget2D* Target, const FSensorTimingInfo& TimingInfo);

    /** Whether CapturePasses reads the base render target back. Thermal material mode reads
     *  its own passes instead, and DVS hands the render target to its generator, so neither
     *  fills a queue nobody reads. The ONLY way out of the base readback: a class decision,
     *  never a user setting (a sensor that enqueued nothing and overrode nothing captured every
     *  tick and exported nothing, silently).
     *  Test: RealisticSensors.CameraSensor.BaseReadbackSlotUnlessClassOptsOut. */
    virtual bool EnqueuesBaseReadback() const { return true; }

    /** Whether the base capture's image IS a post-process material's output (segmentation,
     *  stencil thermal, flow). Such a capture needs a persistent view state: without one the
     *  engine drops every post-process blendable. Default: any
     *  blendable is present. Thermal material mode carries the stencil blendable but strips it
     *  for its own passes and never reads the base image, so it says false. */
    virtual bool DrawsPostProcessMaterialData() const
    {
        return PostProcessSettings.WeightedBlendables.Array.Num() > 0;
    }

    /**
     * Snapshot this frame's capture-time state (environment, optics...) for the passes about to
     * render. Runs AFTER the base made room in its queues — which may export an OLDER frame and
     * restore THAT frame's state (thermal's AdoptCaptureViewForFrame) — and BEFORE CapturePasses,
     * so the passes always render with this frame's state.
     */
    virtual void PrepareCapture(const FSensorTimingInfo& CaptureTimingInfo) {}

    /**
     * Record what this frame's export will read of the sensor, keyed by Frame: the base's copy
     * (FCameraFrameSettings, MakeFrameSettings, into CapturedFrameSettings). PerformCapture calls it for
     * every capture, after the room-making export and before PrepareCapture. A sensor that keeps a
     * per-frame copy of its own (the RGB sensor's Outputs, segmentation's tables and settings) records it
     * here, after Super's; the DVS records its own in ProcessCapturedData (it carries the capture's camera,
     * from the capture's timing).
     * @param Frame  The captured frame's number (FSensorTimingInfo::FrameNumber), the key its export takes
     *               the copies by.
     */
    virtual void RecordFrameSettings(int64 Frame);

    /**
     * Run Export as Frame's export: its capture-time settings taken out of CapturedFrameSettings into
     * ExportFrameSettings for the length of the call (GetFrameSettings reads them), unset after. A frame with
     * none is NOT exported: Export does not run, and one Error names the sensor and the frame. The rendezvous
     * export runs every frame through it; the DVS, whose frames do not go through the rendezvous, runs its
     * own two steps through it (the source RGB keeping the copy, then the batch taking it).
     * @param Frame          The frame being exported.
     * @param Export         The export.
     * @param bKeepSettings  false: the copy is taken out of the store (the frame's last export step). true: it is
     *                       copied and left there, for a later step of the same frame's export.
     * @return Whether Export ran: false when no capture-time settings were held for Frame.
     */
    bool ExportWithCapturedSettings(int64 Frame, TFunctionRef<void()> Export, bool bKeepSettings = false);

    /**
     * Export every frame still in flight at session end. Runs after FlushManagedReadbacks,
     * so every queued request is retrievable: the base runs the rendezvous flushed (nothing
     * pending will still arrive), emptying the export queue before each frame. DVS, whose
     * frames are in its generator, overrides it. Must never capture or enqueue.
     */
    virtual void DrainCapturedData();

    /** Per-session rendezvous state and stats (sensor_config.json `session_stats`). */
    FReadbackRendezvous Rendezvous;

    /**
     * This sensor's start-of-session warm-up, written to sensor_config.json as
     * `warmup_frames` / `warmup_channels` (ADR-0034 "Coverage"). Frames are always written;
     * this declares which leading ones may be unsettled or lack a channel. It may depend on
     * state the session's first frames consume (segmentation's instance warm-up did, until RS
     * ADR-0052), so it is computed ONCE as a session opens — init,
     * reroute, session start — into SessionWarmup, and every later rewrite of the config in
     * that session (the segmentation map's session-end rewrite) restates the same value.
     * Each declared value carries its evidence at the override.
     */
    virtual FSensorWarmup ComputeWarmup() const;

    /** The open session's declaration (see ComputeWarmup). */
    FSensorWarmup SessionWarmup;

    /** The base AsyncReadback's result for exactly Frame, as HDR pixels; false unless it has landed.
     *  For a sensor not on the frame worker (depth, optical flow, thermal): the conversion runs here, on the game
     *  thread.
     *  NOTE: virtual (as IsAsyncReadbackEnabled) for the tests alone: no readback lands under -nullrhi, so a
     *  test sensor hands back a frame it made up — stamped as another frame than the current one — to hold
     *  that an export carries the LANDED frame's number, times and camera.
     *  Test: RealisticSensors.Sink.LandedFrameCarriesItsOwnStamp. */
    virtual bool PollAsyncPixelsHDRForFrame(int64 Frame, TArray<FLinearColor>& OutPixels, FSensorTimingInfo& OutTimingInfo);

    /**
     * The base AsyncReadback's result for exactly Frame, UNCONVERTED (FSensorAsyncReadback::PollRawForFrame): the
     * poll of a sensor whose frames are computed on the frame worker. Its GatherFrame hands the bytes to the
     * frame's computing, which converts them there (FSensorAsyncReadback::ConvertToColor / ConvertToLinear): the
     * game thread copies no pixel.
     * NOTE: virtual for the tests alone, as PollAsyncPixelsHDRForFrame (under -nullrhi a test sensor makes the
     * landed bytes up). Test: RealisticSensors.CameraSensor.RgbOnWorker.*.
     * @param Frame          The frame sought.
     * @param OutFrame       On a match, the frame's bytes, format and raster.
     * @param OutTimingInfo  On a match, the timing its capture stamped.
     * @return true when the frame landed and was handed over; false otherwise (no queue, not landed, missed).
     */
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo);
    void UploadVisualizationPixels(const TArray<FColor>& Pixels);

    /**
     * Upload a delivered frame's live-view pixels to the visualization target, with no copy: the render command
     * reads the payload, which is shared and never changes. Not uploaded without a target, or for a payload that
     * is not an LdrImage of ImageWidth x ImageHeight pixels (a frame of another raster).
     * NOTE: virtual for the tests alone (under -nullrhi the target is never drawn): a test sensor sees what its
     * delivery uploads. Test: RealisticSensors.CameraSensor.RgbOnWorker.LiveViewSamePixels.
     * @param Pixels  The frame's FCameraFrameOutput::Visualization.
     */
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels);

    /**
     * Emit one per-frame image channel through the sink seam (FSensorOutput::EmitFrameImage, the
     * record builder both sensor bases share), the pixels
     * MOVED into its payload. The record's raster and camera are the frame's at CAPTURE
     * (TimingInfo.CameraIntrinsics, stamped by PerformCapture); a timing no capture stamped gives
     * ImageWidth x ImageHeight and no camera. Returns the channel's file relative to the export
     * folder when the file sink took it — the frame's output_files entry, a file-mode notion —
     * else empty.
     */
    FString EmitImageChannel(const FSensorTimingInfo& TimingInfo, const FString& Channel, const FString& Extension,
                             TArray<FColor>&& Pixels, ESensorPixelEncoding Encoding, EImageExportFormat Format, int32 Quality);
    FString EmitHdrChannel(const FSensorTimingInfo& TimingInfo, const FString& Channel, TArray<FLinearColor>&& Pixels,
                           ESensorPixelEncoding Encoding);
    /** The raster of the frame TimingInfo belongs to (see EmitImageChannel): its capture's camera; for a timing
     *  no capture stamped, the raster the frame being exported was captured at (GetFrameSettings).
     *  @param TimingInfo  The frame's timing.
     *  @return That raster; (0, 0) for a timing no capture stamped outside a frame export, where nothing is
     *          emitted (GetFrameSettings). */
    FIntPoint GetFrameRaster(const FSensorTimingInfo& TimingInfo) const;

    /** GetFrameRaster with the frame's capture-time settings given, for a gather outside the frame's export scope.
     *  @param TimingInfo  The frame's timing.
     *  @param Settings    The frame's capture-time settings (its raster, for a timing no capture stamped).
     *  @return Its capture's camera raster; Settings.Raster for a timing no capture stamped. */
    static FIntPoint GetFrameRaster(const FSensorTimingInfo& TimingInfo, const FCameraFrameSettings& Settings);

    /** Frame's capture-time settings out of the store (CapturedFrameSettings): taken, or with bKeepSettings copied and
     *  left there. A frame with none: one Error naming the sensor and the frame.
     *  @param Frame          The frame.
     *  @param Out            Receives the settings; untouched when there are none.
     *  @param bKeepSettings  false: taken out (the frame's last step). true: copied and left, for a later step.
     *  @return false when no capture-time settings were held for Frame. */
    bool TakeFrameSettings(int64 Frame, FCameraFrameSettings& Out, bool bKeepSettings);

    /**
     * Hand one computing to the frame worker, for a sensor that ComputesFramesOnWorker: the rendezvous's gathered
     * frames go through it, and so does a sensor that gathers its own (the DVS). At the worker's cap it first waits
     * for the oldest frame and delivers it ("wait", testbed perf 3d decision 4: nothing is lost; counted,
     * GetFrameWorkerWaitStats). The computing runs after every one submitted before it, and its output is delivered
     * in that order (DeliverFrame), with Settings as its capture-time settings. The worker is made here when the
     * sensor has none yet (a sensor driven before its first init: the tests).
     * @param Frame     The frame's number: the worker's key.
     * @param Settings  The frame's capture-time settings, taken (TakeFrameSettings) or copied: the delivery's export
     *                  scope.
     * @param Compute   The frame's computing; obeys the frame worker's rule (SensorFrameWorker.h).
     * @return false (an Error) when the worker refused it; a sensor that does not ComputesFramesOnWorker refuses
     *         every computing.
     */
    bool SubmitFrameCompute(int64 Frame, FCameraFrameSettings&& Settings, FCameraFrameCompute&& Compute);

    /** Whether the frame being exported is HDR: its capture-time bIsHDR (GetFrameSettings). Only inside a
     *  frame export (ExportReadbackFrame, a gather, a delivery), which always has its copy: anywhere else is a
     *  programming error (checkf).
     *  @return The frame's bIsHDR. */
    bool IsFrameHDR() const
    {
        checkf(ExportFrameSettings.IsSet(), TEXT("IsFrameHDR outside a frame export"));
        return ExportFrameSettings->bIsHDR;
    }

    /**
     * The settings of the frame being exported: the copy its capture made (FCameraFrameSettings), which
     * ExportWithCapturedSettings sets for the length of the frame's export (the rendezvous's ExportReadbackFrame or
     * gather, the DVS's source RGB and batch gathers, a frame worker delivery). Every per-frame emit reads them
     * (EmitImageChannel, EmitHdrChannel, ExportFrameMetadata, a delivered frame's records, and a sensor's own emits:
     * optical flow's .flo). Outside such an export there are none, nothing may be emitted, and one Error says so.
     * @return The frame's copy; null (Error logged) outside a frame export.
     */
    const FCameraFrameSettings* GetFrameSettings() const;

    /** The sensor's settings now, as one frame's export reads them (FCameraFrameSettings). PerformCapture
     *  records them for each capture. Outside a running session the host name is asked of the host
     *  actor, and recorded in the name ledger (FSensorOutput::ResolveIdentity).
     *  @return The settings. */
    FCameraFrameSettings MakeFrameSettings();

    /** Wait for and deliver every frame in the frame worker, in frame order, under this sensor's export account
     *  (FScopedExportAccount): the base's flush points (a synchronous capture, a session start or end, a path change,
     *  SetFrameCounter, teardown) and a sensor's own, before it emits something that must follow the frames already
     *  gathered (segmentation's instance_map.json). Nothing in flight, or no worker: does nothing. Never from inside
     *  a delivery (OnFrameDelivered): refused there, with an Error.
     *  @param bRoomPerFrame  Empty the export queue before each frame, as the session-end drain does. */
    void FlushFrameWorker(bool bRoomPerFrame = false);

    /** For a session's Drop backlog policy: whether the frame worker can take Computings more without a cap wait, once
     *  the frames that have FINISHED computing are delivered (CollectFinishedFrames, when it reads fuller; it never waits).
     *  So "drop" drops only where "wait" would have blocked. Never called under Wait.
     *  @param Computings  The computings about to be handed over (the DVS: two for a frame with a source RGB output).
     *  @return true when that many fit; true for a sensor with no worker. */
    bool MakeFrameWorkerRoom(int32 Computings);

    /** Release Frame's capture-time copies, for a frame the session's Drop policy dropped: the base's
     *  (CapturedFrameSettings); a sensor with copies of its own releases them too and calls Super. A dropped frame's
     *  copy then never pushes a frame still in flight out of a store of fixed capacity.
     *  @param Frame  The dropped frame. */
    virtual void ReleaseFrameSettings(int64 Frame);

    /** The render target the sensor captures into: ImageWidth x ImageHeight in
     *  GetRenderTargetFormat's format, made at init, released at shutdown. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> RenderTarget;

    /** The 8-bit preview target (see bEnableVisualizationRT); null when the sensor has none. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> VisualizationRT;

    bool bIsHDR = false;
    TUniquePtr<FSensorAsyncReadback> AsyncReadback;
    bool bIsInitialized = false;

    /**
     * Async readbacks owned by this sensor (raw pointers — non-owning). The
     * base class registers ``AsyncReadback`` automatically; subclasses with
     * extra readbacks (ThermalDataAsyncReadback, InstanceAsyncReadback, the
     * per-face cube readbacks) call ``RegisterManagedReadback`` after their
     * own ``Initialize()`` and ``UnregisterManagedReadback`` before their
     * own ``Shutdown()``. Lifecycle hooks (``OnExportPathChanged``,
     * ``SetFrameCounter``) iterate this list and call ``Reset()`` on each
     * so captures enqueued under a prior session can't bleed into the new
     * path with stale frame numbers.
     */
    TArray<FSensorAsyncReadback*> ManagedReadbacks;

    /** Add a subclass-owned readback to the lifecycle-managed list. */
    void RegisterManagedReadback(FSensorAsyncReadback* Readback);
    /** Remove a subclass-owned readback (call before destroying the readback). */
    void UnregisterManagedReadback(FSensorAsyncReadback* Readback);
    int64 CurrentFrameNumber = 0;
    FSensorTimingInfo LastTimingInfo;

    /** The smallest frame number the NEXT PerformCapture can carry when its caller numbers frames
     *  upward: the counter as set (0 at InitializeSensor, or SetFrameCounter's value) before the
     *  first capture, one past the last captured frame after it. */
    int64 GetNextFrameNumberLowerBound() const { return bFirstCapture ? CurrentFrameNumber : CurrentFrameNumber + 1; }
    FSensorCaptureStats CaptureStats;

    mutable TWeakObjectPtr<USceneComponent> CachedParentGroupComponent;
    mutable bool bParentCacheDirty = true;

    /** Zero the session stats against this session's slots (a session start, an init, a reroute),
     *  then OnSessionStatsReset. */
    void ResetRendezvousSession();

    /** A new session's account begins: a subclass zeroes per-session counts of its own. */
    virtual void OnSessionStatsReset() {}

    /** The `session_stats` object written to sensor_config.json: the rendezvous's account
     *  (FReadbackRendezvous::StatsToJson) and, for a sensor that ComputesFramesOnWorker, the frame worker's:
     *  `frame_worker_waits`, `frame_worker_wait_ms` (wall time) and `frames_dropped_by_policy`. A sensor whose frames
     *  do not go through readback queues adds what its own pipeline lost or waited for under keys of its own (the DVS:
     *  its generator's and its source RGB's). */
    virtual TSharedRef<FJsonObject> SessionStatsToJson(bool bFinal) const;

public:
    /** Renders this sensor has sent to the engine flagged as a camera cut, since it was created
     *  (RenderCapturePass). For a sensor that cuts (CutsCameraOnEveryRender), one per render: two a
     *  capture for a two-draw segmentation capture and for material-mode thermal with its
     *  material-id pass, one for the other captures; none for a sensor that does not cut.
     *  Test: RealisticSensors.CameraSensor.FirstRenderCut.*.
     *  @return The count of renders sent as a camera cut, over the component's lifetime (not
     *          reset by a session or an init). */
    int64 GetCameraCutRenderCount() const { return CameraCutRenders; }

    /** How many renders the last capture made through this component (RenderCapturePass).
     *  @return The renders since PerformCapture last began its passes (it zeroes the count before
     *          CapturePasses); 0 before the first capture. */
    int32 GetRenderCountOfLastCapture() const { return RendersThisCapture; }

    /** Does this sensor hold a frame captured and not yet delivered? Such a frame is in one of two places: an entry in a
     *  readback queue its rendezvous lists now (landed or not; the rendezvous removes it when it exports, drops or
     *  loses the frame), or a frame its frame worker took and has not delivered. A session's end lands its own tail,
     *  so after it only a capture outside a session, or a session whose driver was destroyed before it ended, can leave
     *  one (this check covers both). The world asks its instance readers at a session
     *  start (USensorWorldSubsystem::NumberInstancesAgainAtSessionStart, RS ADR-0052 decision 12).
     *  NOTE: not const: a queue's snapshot refreshes its entries' readiness, as each tick's rendezvous does.
     *  @return true when either holds a frame. */
    bool HoldsUndeliveredFrame();

    /** Test seam: record Frame's capture-time copies from the sensor as it is now (RecordFrameSettings), as
     *  a capture records them, for a test that exports a frame no capture made (under -nullrhi nothing
     *  renders or reads back). Never called by RS itself.
     *  @param Frame  The frame number the copies are kept under. */
    void RecordFrameSettingsForTest(int64 Frame) { RecordFrameSettings(Frame); }

    /** Test seam: whether the base store holds Frame's capture-time copy (CapturedFrameSettings). Never called by RS
     *  itself.
     *  @param Frame  The frame.
     *  @return true when its copy is held. */
    bool HoldsCapturedFrameSettingsForTest(int64 Frame) const { return CapturedFrameSettings.Contains(Frame); }

    /** The cap waits of this sensor's frame worker since its session began (FSensorFrameWorkerWaitStats: a hand-over
     *  that found the worker full waited for its oldest frame), written as session_stats `frame_worker_waits` /
     *  `frame_worker_wait_ms` (SessionStatsToJson).
     *  @return The waits and their time; zeros for a sensor that does not ComputesFramesOnWorker. */
    FSensorFrameWorkerWaitStats GetFrameWorkerWaitStats() const
    {
        return FrameWorker ? FrameWorker->GetWaitStats() : FSensorFrameWorkerWaitStats();
    }

    /** Test seam: this sensor's frame worker, to see whether its frames have finished computing
     *  (FRSFrameWorkerTestAccess). Never called by RS itself.
     *  @return The worker; null for a sensor that does not ComputesFramesOnWorker, or before its first init. */
    const FSensorFrameWorker* GetFrameWorkerForTest() const { return FrameWorker.Get(); }

    /** Test seam: wait for and deliver every frame in the frame worker now, as a flush point does, for a test that
     *  checks what a capture's export emitted without capturing again (the delivery a later capture would make).
     *  Never called by RS itself. */
    void FlushFrameWorkerForTest() { FlushFrameWorker(); }

    /** Test seam: gather Frame and hand its computing to the frame worker, as the rendezvous export of a sensor that
     *  ComputesFramesOnWorker does (its capture-time settings taken, GatherFrame, Submit): for a test that decides
     *  a frame itself (under -nullrhi no readback lands). Delivered by a later capture or FlushFrameWorkerForTest.
     *  Never called by RS itself.
     *  @param Frame  The decided frame: its number, a fallback timing, and each slot's state.
     *  @return false when the frame was refused (an Error logged), or the sensor has no frame worker. */
    bool GatherAndSubmitFrameForTest(const FReadbackFrame& Frame) { return FrameWorker && GatherAndSubmitFrame(Frame); }

    /** Test seam: deliver Output as the frame worker's delivery does, with Frame's capture-time settings taken out of
     *  the store into it (what the gather takes), for a test that drives a sensor's computing itself. Never called by
     *  RS itself.
     *  @param Frame   The frame being delivered.
     *  @param Output  Its computed output; its Settings are replaced.
     *  @return false (an Error logged, nothing emitted) when no capture-time settings were held for Frame. */
    bool DeliverCapturedFrameForTest(int64 Frame, FCameraFrameOutput&& Output);

    /** Test seam: run Export as the readback rendezvous runs a frame's export (ExportWithCapturedSettings),
     *  for a test that drives ExportReadbackFrame, or a sensor's emit stage, itself. Never called by RS
     *  itself.
     *  @param Frame   The frame being exported: its capture-time settings are taken out of the store.
     *  @param Export  The export (an ExportReadbackFrame call, or a sensor's emit stage).
     *  @return Whether Export ran: false (an Error logged, as the rendezvous export) when no capture-time
     *          settings were held for Frame. */
    bool ExportCapturedFrameForTest(int64 Frame, TFunctionRef<void()> Export)
    {
        return ExportWithCapturedSettings(Frame, Export);
    }

private:
#if WITH_EDITOR
    /** A session-fixed field's value when an editor edit began: put back when the edit is refused. */
    FSessionFixedEditorEdit SessionFixedEdit;
    /** Set when a recording begins (ResetRendezvousSession), cleared by its first capture, which makes the shader
     *  rounds for a sensor that cuts the camera on every render (RS ADR-0053). */
    bool bShadersBeforeFirstFramePending = true;
#endif

    bool bFirstCapture = true;

    /** The backlog policy of the session that records the sensor (SetSessionBacklogPolicy, from its capture driver);
     *  Wait outside a session. */
    ESensorBacklogPolicy SessionBacklogPolicy = ESensorBacklogPolicy::Wait;

    /** Renders of the capture in progress so far (RenderCapturePass); PerformCapture resets it. Read by
     *  GetRenderCountOfLastCapture (the tests), nothing else. */
    int32 RendersThisCapture = 0;
    int64 CameraCutRenders = 0;

    void CreateRenderTarget();
    void ApplyLumenSettings();
    /** Fail-loud check that mesh distance fields are actually generated when
     *  bThermalUsesDistanceFieldShadows is set — see ADR-0014 (the folded GDF section) "THE LANDMINE". */
    void VerifyDistanceFieldSupport() const;
    void InitializeAsyncReadback();
    void ShutdownAsyncReadback();
    void EnqueueAsyncReadback(const FSensorTimingInfo& TimingInfo);
    void CreateVisualizationRT();
    void ReleaseVisualizationRT();
    void UpdateStats(float ProcessingTimeMs);
    void RefreshParentCache() const;
    USceneComponent* GetParentGroupComponent() const;

    /** Build this tick's rendezvous slots (GatherReadbackSlots behind adapters) and run Fn. */
    void WithReadbackSlots(TFunctionRef<void(TArrayView<const FReadbackQueueSlot>)> Fn);
    /** Each frame captured and not yet exported, with its settings (MakeFrameSettings), oldest first: the
     *  readback queues hold at most FSensorAsyncReadback::MaxPendingRequests frames, and twice that leaves
     *  room for frames that were dropped and never exported (as segmentation's tables). Emptied wherever
     *  the queues are reset: teardown, a path change, a frame counter set. */
    TCapturedFrameStore<FCameraFrameSettings> CapturedFrameSettings{2 * FSensorAsyncReadback::MaxPendingRequests};
    /** The settings of the frame ExportReadbackFrame is exporting (GetFrameSettings); unset outside it. */
    TOptional<FCameraFrameSettings> ExportFrameSettings;

    /** Run Export as a frame's export: Settings are the frame's capture-time settings (GetFrameSettings) for the
     *  length of the call, moved in and moved back out after, unchanged; whatever was set before (an outer
     *  frame's) is put back after. */
    void ExportWithFrameSettings(FCameraFrameSettings& Settings, TFunctionRef<void()> Export);

    /** The frame worker of a sensor that ComputesFramesOnWorker, made at its first init (or its first submitted
     *  computing, EnsureFrameWorker) with the readback queues' depth as its cap
     *  (FSensorAsyncReadback::MaxPendingRequests); null for every other sensor. Destroyed with the
     *  sensor: that cancels what it holds (a frame mid-run finishes and is dropped), the one place a gathered frame
     *  is not delivered. */
    TUniquePtr<TSensorFrameWorker<FCameraFrameOutput>> FrameWorker;
    /** Make FrameWorker when the sensor ComputesFramesOnWorker and has none yet. Returns whether it has one. */
    bool EnsureFrameWorker();

    /** A frame the rendezvous decided, for a sensor on the frame worker: its settings taken, GatherFrame, then the
     *  computing submitted under the frame's number (after waiting for room when the worker is full: the oldest
     *  frame is delivered, nothing is lost). Returns false when the frame is refused. */
    bool GatherAndSubmitFrame(const FReadbackFrame& Frame);
    /** One finished frame on the game thread, inside its own export scope (its Settings): its images emitted in
     *  order, the live view uploaded, its frame metadata with the files the emits returned. */
    void DeliverFrame(FCameraFrameOutput&& Output);
    /** Deliver the frames the worker has finished, in frame order, without waiting (a capture's start). */
    void CollectFinishedFrames();
    /** Emit one record of a delivered frame (an image, or a data file), with the frame's capture-time identity and
     *  sinks (GetFrameSettings). Returns its output_files entry when the file sink took it, else empty. */
    FString EmitFrameRecord(const FSensorTimingInfo& TimingInfo, const FCameraFrameRecord& Record);

    /** The rendezvous export callback: one ExportReadbackFrame, with the frame's capture-time settings
     *  (ExportWithCapturedSettings), or for a sensor on the frame worker its gather. Returns Refused when the frame
     *  was refused (no capture-time settings, or ExportReadbackFrame / the gather refused it): the rendezvous counts
     *  it as lost, not exported; DroppedByPolicy when the session's backlog policy is Drop, the capture is not
     *  synchronous and the frame worker has no room: the frame is dropped whole, before its gather. */
    FReadbackRendezvous::EExportResult ExportDecidedFrame(int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot,
                            const FSensorTimingInfo& TimingInfo);
    /** Write sensor_config.json from a built description. */
    void EmitConfig(const FSensorMetadataBuilder& Builder);
    /** True from the session-end drain to the next session start: session_stats are final. */
    bool bSessionStatsFinal = false;
    /** The slot names of the last WithReadbackSlots, for FReadbackFrame::Has(Name). */
    TArray<FString, TInlineAllocator<8>> CurrentSlotNames;
    /** The session-end rewrite: the last-written description plus the final session_stats. */
    void ExportSessionEndConfig();
    FSensorMetadataBuilder LastConfigBuilder;
    bool bHaveLastConfig = false;
};
