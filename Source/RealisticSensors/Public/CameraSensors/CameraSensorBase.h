#pragma once

#include "CoreMinimal.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Core/SensorInterface.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorOutputTypes.h"
#include "Core/SensorSink.h"
#include "Core/SensorOutput.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorFramePipeline.h"
#include "Core/PackedWorld.h"
#include "CameraSensors/CameraSensorTypes.h"
#include "CameraSensors/FirstFrameShaders.h"
#include "Engine/TextureRenderTarget2D.h"
#include "CameraSensorBase.generated.h"

class USensorController;

/** The base of RS's camera sensors (RGB, depth, optical flow, DVS, segmentation, thermal): a scene
 *  capture that renders ImageWidth x ImageHeight at each capture, reads the frame back from the GPU
 *  a few frames later and exports it through the sensor's sinks. What happens to a frame between its capture and the
 *  sinks is its FSensorFramePipeline's; the camera's own (targets, passes, live view, config) is here. Abstract. */
UCLASS(Abstract, ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UCameraSensorBase : public USceneCaptureComponent2D, public ISensorInterface, public ISensorFrameSource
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

    virtual void SetSessionBacklogPolicy(ESensorBacklogPolicy Policy) override { Pipeline.SetBacklogPolicy(Policy); }
    virtual ESensorBacklogPolicy GetSessionBacklogPolicy() const override { return Pipeline.GetBacklogPolicy(); }
    /** The frames the rendezvous's gather (or the DVS at its capture) dropped whole under the session's Drop policy
     *  (FReadbackRendezvous::FStats::FramesDroppedByPolicy).
     *  @return That count, this session's. */
    virtual int64 GetFramesDroppedByBacklogPolicy() const override { return Pipeline.GetFramesDroppedByPolicy(); }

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
     * readback frames through the rendezvous (FSensorFramePipeline::ExportReady): each is gathered for
     * the frame worker (GatherFrame; RS ADR-0049). DVS, which reads no readback queue, overrides it to
     * submit the frame to its generator and hand the finished steps to the frame worker — and, when
     * TimingInfo.bSynchronous, to collect and export what the generator holds.
     * @param TimingInfo  This tick's capture timing; its bSynchronous says the queues were
     *                    flushed. Each exported frame gets it as FReadbackFrame::TimingInfo.
     */
    virtual void ProcessCapturedData(const FSensorTimingInfo& TimingInfo);

    /**
     * Gather ONE frame the rendezvous decided on, for the frame worker, on
     * the game thread and inside the frame's export (GetFrameSettings, IsFrameHDR and GetFrameRaster read the
     * frame's capture-time settings): poll each slot the frame Has() for exactly Frame.Frame (a poll issues render
     * commands: it stays here), take the sensor's own capture-time copies out of its stores, and hand back the
     * frame's computing, which owns everything it reads by value (the polled pixels, the copies) and touches
     * nothing of the sensor. The pipeline adds the frame's FSensorFrameSettings to its output.
     * @param Frame       The decided frame: its number, a fallback timing, and each slot's state.
     * @param OutCompute  Receives the computing; left unset when the poll found no data (nothing is submitted, and
     *                    the frame counts as exported, as an export that found none always did).
     * @return false when the frame is REFUSED (a capture-time copy of the sensor's own missing; an Error logged):
     *         it is not exported and counts as lost. The base refuses every frame (an Error): a sensor whose frames come
     *         back through readback queues overrides it.
     */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override;

    /**
     * One frame was delivered: called on the game thread by the delivery,
     * after the frame's images, its live view and its metadata went out, inside its export scope (GetFrameSettings
     * reads its capture-time settings), in frame order. For what a sensor does per delivered frame that the in-tick
     * export did after its emits (segmentation's FramesExported). Must not flush or collect the frame worker (it is
     * handing frames out: a nested delivery is refused). The base does nothing.
     * @param Output  The delivered frame (its images already handed to the sinks).
     */
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) override {}

    /**
     * The metadata step of a delivered frame: called on the game thread by
     * the delivery after the frame's records and its live view went out, before OnFrameDelivered, inside its export
     * scope. The base writes the frame's metadata (ExportFrameMetadata) with OutputFiles. A sensor whose frame is
     * delivered in steps overrides it (the DVS: its source RGB step keeps OutputFiles for its batch, and its batch
     * step writes the metadata with them, from its FSensorFrameOutput::Extension).
     * @param Output       The delivered frame.
     * @param OutputFiles  The output_files entries of its records the file sink took, in emit order.
     */
    virtual void DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles) override;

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

#endif

    /**
     * Wait for what a recording's first frame needs beside its shaders, in every build: called once, at the first capture
     * after a recording begins (ResetRendezvousSession), before the shader rounds. It waits wall-clock time inside one
     * tick, as those do. The base has nothing to wait for; thermal waits for the pictures of its warm spots.
     */
    virtual void WaitForAssetsAtRecordingStart() {}

    /** Block until every managed readback's in-flight requests are retrievable.
     *  The base's own AsyncReadback is registered as managed, so it is covered. */
    void FlushManagedReadbacks();

    /** NOTE: wall time (ms) of the last PerformCapture's synchronous FlushManagedReadbacks — 0 when
     *  the capture was not synchronous. The thermal stage report books it. */
    double LastReadbackFlushMs = 0.0;

    // ISensorFrameSource: what the pipeline asks of the sensor. The base's log lines name every camera sensor so.
    virtual const TCHAR* GetFrameSourceClass() const override { return TEXT("CameraSensorBase"); }
    virtual FString GetFrameSourceName() const override { return GetSensorName(); }
    /** Uploads a delivered frame's live view (UploadVisualizationPayload), while bEnableVisualizationRT is set. */
    virtual void ShowLiveView(const FSensorPayloadRef& Pixels) override;

    /**
     * The queues one frame of this sensor is made of, primary first. The
     * base: its own AsyncReadback ("image") when it enqueues one. A sensor with companion
     * passes lists them with bRequired = false, under the channel name its warm-up and
     * session_stats use; the list must match what CapturePasses enqueues this tick.
     */
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override;

    /**
     * Enqueue one pass's readback into Queue, a queue of this sensor's readback slots. A refused
     * enqueue (FSensorAsyncReadback::EnqueueReadback false: no render-target resource) is told to
     * the pipeline (FSensorFramePipeline::NoteEnqueueRefused), so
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
     * Record what this frame's export will read of the sensor beyond the pipeline's own copy
     * (FSensorFrameSettings, MakeFrameSettings), keyed by Frame. FSensorFramePipeline::RecordFrame calls it for
     * every capture, after the room-making export and before PrepareCapture. The base has nothing to add. A sensor that
     * keeps a per-frame copy of its own (the RGB sensor's Outputs, segmentation's tables and settings) records it
     * here; the DVS records its own in ProcessCapturedData (it carries the capture's camera,
     * from the capture's timing).
     * @param Frame  The captured frame's number (FSensorTimingInfo::FrameNumber), the key its export takes
     *               the copies by.
     */
    virtual void RecordFrameSettings(int64 Frame) override {}

    /** Release the sensor's own copies of Frame, for a frame the session's Drop policy dropped
     *  (FSensorFramePipeline::ReleaseFrame, which releases the pipeline's itself). The base has none.
     *  @param Frame  The dropped frame. */
    virtual void ReleaseFrameSettings(int64 Frame) override {}

    /**
     * Export every frame still in flight at session end. Runs after FlushManagedReadbacks,
     * so every queued request is retrievable: the base runs the rendezvous flushed (nothing
     * pending will still arrive), emptying the export queue before each frame. DVS, whose
     * frames are in its generator, overrides it. Must never capture or enqueue.
     */
    virtual void DrainCapturedData();

    /** The sensor's frames from capture to delivery, with the session's account of them. */
    FSensorFramePipeline Pipeline{*this};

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

    /**
     * The base AsyncReadback's result for exactly Frame, UNCONVERTED (FSensorAsyncReadback::PollRawForFrame): the
     * poll of every sensor that reads the base image. Its GatherFrame hands the bytes to the
     * frame's computing, which converts them there (FSensorAsyncReadback::ConvertToColor / ConvertToLinear): the
     * game thread copies no pixel.
     * NOTE: virtual (as IsAsyncReadbackEnabled) for the tests alone: no readback lands under -nullrhi, so a
     * test sensor hands back a frame it made up — stamped as another frame than the current one — to hold
     * that an export carries the LANDED frame's number, times and camera.
     * Tests: RealisticSensors.CameraSensor.RgbOnWorker.*, RealisticSensors.Sink.LandedFrameCarriesItsOwnStamp.
     * @param Frame          The frame sought.
     * @param OutFrame       On a match, the frame's bytes, format and raster.
     * @param OutTimingInfo  On a match, the timing its capture stamped.
     * @return true when the frame landed and was handed over; false otherwise (no queue, not landed, missed).
     */
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo);

    /**
     * Upload a delivered frame's live-view pixels to the visualization target, with no copy: the render command
     * reads the payload, which is shared and never changes. Not uploaded without a target, or for a payload that
     * is not an LdrImage of ImageWidth x ImageHeight pixels (a frame of another raster).
     * NOTE: virtual for the tests alone (under -nullrhi the target is never drawn): a test sensor sees what its
     * delivery uploads. Test: RealisticSensors.CameraSensor.RgbOnWorker.LiveViewSamePixels.
     * @param Pixels  The frame's FSensorFrameOutput::Visualization.
     */
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels);

    /** The raster of the frame TimingInfo belongs to: its capture's camera; for a timing
     *  no capture stamped, the raster the frame being exported was captured at (GetFrameSettings).
     *  @param TimingInfo  The frame's timing.
     *  @return That raster; (0, 0) for a timing no capture stamped outside a frame export, where nothing is
     *          emitted (GetFrameSettings). */
    FIntPoint GetFrameRaster(const FSensorTimingInfo& TimingInfo) const;

    /** GetFrameRaster with the frame's capture-time settings given, for a gather outside the frame's export scope.
     *  @param TimingInfo  The frame's timing.
     *  @param Settings    The frame's capture-time settings (its raster, for a timing no capture stamped).
     *  @return Its capture's camera raster; Settings.Raster for a timing no capture stamped. */
    static FIntPoint GetFrameRaster(const FSensorTimingInfo& TimingInfo, const FSensorFrameSettings& Settings);

    /** Whether the frame being exported is HDR: its capture-time bIsHDR (GetFrameSettings). Only inside a
     *  frame export (a gather, a delivery), which always has its copy: anywhere else is a
     *  programming error (checkf).
     *  @return The frame's bIsHDR. */
    bool IsFrameHDR() const
    {
        checkf(Pipeline.IsInFrameExport(), TEXT("IsFrameHDR outside a frame export"));
        return Pipeline.GetFrameSettings()->bIsHDR;
    }

    /** The settings of the frame being gathered or delivered (FSensorFramePipeline::GetFrameSettings).
     *  @return The frame's copy; null (Error logged) outside a frame export. */
    const FSensorFrameSettings* GetFrameSettings() const { return Pipeline.GetFrameSettings(); }

    /** The sensor's settings now, as one frame's export reads them (FSensorFrameSettings). The pipeline
     *  records them for each capture. Outside a running session the host name is asked of the host
     *  actor, and recorded in the name ledger (FSensorOutput::ResolveIdentity).
     *  @return The settings. */
    virtual FSensorFrameSettings MakeFrameSettings() override;

    /** Wait for and deliver every frame in the frame worker (FSensorFramePipeline::FlushFrameWorker): a sensor's own flush
     *  point, before it emits something that must follow the frames already gathered (segmentation's
     *  instance_map.json). Never from inside a delivery (OnFrameDelivered): refused there, with an Error. */
    void FlushFrameWorker() { Pipeline.FlushFrameWorker(); }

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
     * extra readbacks (ThermalDataAsyncReadback, InstanceAsyncReadback)
     * call ``RegisterManagedReadback`` after their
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

    /** The `session_stats` object written to sensor_config.json: the pipeline's account
     *  (FSensorFramePipeline::SessionStatsToJson). A sensor whose frames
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

    /** Does this sensor hold a frame captured and not yet delivered (FSensorFramePipeline::HoldsUndeliveredFrame)?
     *  @return true when a readback queue or the frame worker holds one. */
    bool HoldsUndeliveredFrame() { return Pipeline.HoldsUndeliveredFrame(); }

    /** Test seam: the sensor's pipeline, for a test that decides, records or delivers a frame itself (under -nullrhi
     *  nothing renders or reads back), or that looks at the frame worker. Never called by RS itself.
     *  @return The pipeline. */
    FSensorFramePipeline& GetFramePipelineForTest() { return Pipeline; }

    /** Test seam: the sensor's pipeline, read only.
     *  @return The pipeline. */
    const FSensorFramePipeline& GetFramePipelineForTest() const { return Pipeline; }

private:
    /** Set when a recording begins (ResetRendezvousSession), cleared by its first capture (WaitForAssetsAtRecordingStart). */
    bool bAssetsBeforeFirstFramePending = true;
#if WITH_EDITOR
    /** A session-fixed field's value when an editor edit began: put back when the edit is refused. */
    FSessionFixedEditorEdit SessionFixedEdit;
    /** Set when a recording begins (ResetRendezvousSession), cleared by its first capture, which makes the shader
     *  rounds for a sensor that cuts the camera on every render (RS ADR-0053). */
    bool bShadersBeforeFirstFramePending = true;
#endif

    bool bFirstCapture = true;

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

    /** Write sensor_config.json from a built description. */
    void EmitConfig(const FSensorMetadataBuilder& Builder);
    /** True from the session-end drain to the next session start: session_stats are final. */
    bool bSessionStatsFinal = false;
    /** The session-end rewrite: the last-written description plus the final session_stats. */
    void ExportSessionEndConfig();
    FSensorMetadataBuilder LastConfigBuilder;
    bool bHaveLastConfig = false;
};
