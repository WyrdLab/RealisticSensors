#pragma once

#include "CoreMinimal.h"
#include "Core/SensorBase.h"
#include "Core/CapturedFrameStore.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorFramePipeline.h"
#include "Core/SensorOutputTypes.h"
#include "Core/SensorInterfaceUtils.h"
#include "SceneCaptureCubeSensor.generated.h"

class USceneCaptureComponent2D;
class UTextureRenderTarget2D;

/** What a cube frame's computing reads (USceneCaptureCubeSensor::ComputeFrame): plain values, the six faces' landed bytes
 *  and the frame's capture-time Outputs. */
struct FCubeFrameInput
{
    static constexpr int32 NumFaces = 6;
    /** The six faces as they landed, not converted, in face order; each says its own raster. */
    FSensorReadbackFrame Faces[NumFaces];
    /** Face 0's own timing: the frame's. */
    FSensorTimingInfo Timing;
    FImageOutputConfig Outputs;
};

/**
 * USceneCaptureCubeSensor
 *
 * Captures 6 face images (cubemap) using individual SceneCaptureComponent2D instances.
 * Each face has 90 degree FOV, square resolution, oriented along +-X/Y/Z axes.
 * Exports 6 images per frame (PNG by default) for use in LiDAR point cloud colorization
 * or environment mapping pipelines. A USensorBase, not a camera sensor. Its frames go through the
 * pipeline every sensor with readbacks shares (FSensorFramePipeline, RS ADR-0049): the game thread
 * polls the six faces (GatherFrame), a pool thread makes the six images (ComputeFrame), and the game
 * thread hands them to the sinks one capture later. One frame is six faces or nothing.
 *
 * Each face looks along the axis it is named for, in the sensor's frame (RS ADR-0046):
 *   PosX (+X, forward), NegX (-X, back)
 *   PosY (+Y, right),   NegY (-Y, left)
 *   PosZ (+Z, up),      NegZ (-Z, down)
 * sensor_config.json `faces[].rotation_offset` states each face's rotation; for a capture made
 * before ADR-0046 it is the only reliable record of which way a face looks.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API USceneCaptureCubeSensor : public USensorBase, public ISensorFrameSource
{
    GENERATED_BODY()

public:
    USceneCaptureCubeSensor();

    virtual ESensorType GetSensorType() const override { return ESensorType::RGBCubeCamera; }
    /** FaceResolution, 64..2048: the six face targets and queues are sized from it at init. */
    virtual TOptional<FInt32Interval> GetSessionFixedRange(const FProperty* Property) const override;

#if WITH_EDITOR
    /** Remembers FaceResolution, so a refused edit is put back (FSessionFixedEditorEdit). */
    virtual void PreEditChange(FProperty* PropertyAboutToChange) override;
    virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
    /** FaceResolution is not editable while a running session records the sensor. */
    virtual bool CanEditChange(const FProperty* InProperty) const override;
#endif

    /** Set/reset to recommended default output configuration. */
    UFUNCTION(CallInEditor, BlueprintCallable, Category = "Realistic Sensors")
    void SetRecommendedDefaults();

    // ========================================================================
    // Configuration
    // ========================================================================

    /** Resolution of each face in pixels (square). Session-fixed (range 64..2048): change it through
     *  configure_sensor (FSensorInterfaceUtils::ChangeSessionFixedField), which refuses it while a
     *  session records the cube and rebuilds the cube between sessions. A direct C++ or Blueprint
     *  write bypasses that check. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (ClampMin = "64", ClampMax = "2048"))
    int32 FaceResolution = 512;

    /** Enable Lumen GI/reflections for capture, with a persistent view state per face. Disable for
     *  non-Lumen levels. Read when the faces are made, at InitializeSensor. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    bool bUsingLumen = true;

    /** Image output configuration. Face name subfolders are appended automatically. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FImageOutputConfig Outputs;

    //~ ========================================================================
    //~ Statistics
    //~ ========================================================================

    /** Frames this sensor exported (all six faces' readbacks landed and were handed to the sinks)
     *  since InitializeSensor. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

    /** The session's backlog policy governs the cube's frame worker stage, as a camera's (FSensorFramePipeline). */
    virtual void SetSessionBacklogPolicy(ESensorBacklogPolicy Policy) override { Pipeline.SetBacklogPolicy(Policy); }
    virtual ESensorBacklogPolicy GetSessionBacklogPolicy() const override { return Pipeline.GetBacklogPolicy(); }
    /** The frames dropped whole under the session's Drop policy.
     *  @return That count, this session's. */
    virtual int64 GetFramesDroppedByBacklogPolicy() const override { return Pipeline.GetFramesDroppedByPolicy(); }

    /** Test seam: the sensor's pipeline, for a test that decides, records or delivers a frame itself (under -nullrhi
     *  nothing renders or reads back), or that looks at the frame worker. Never called by RS itself.
     *  @return The pipeline. */
    FSensorFramePipeline& GetFramePipelineForTest() { return Pipeline; }

    /** Test seam: the sensor's pipeline, read only.
     *  @return The pipeline. */
    const FSensorFramePipeline& GetFramePipelineForTest() const { return Pipeline; }

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;
    virtual bool ProcessCapture(const FSensorTimingInfo& TimingInfo) override;
    virtual void SetFrameCounter(int64 NewValue) override;
    /** Delivers the frames in the frame worker under the old path, resets the six face queues and the
     *  account, then rewrites the config (USensorBase). */
    virtual void OnExportPathChanged() override;
    /** Delivers the frames in the frame worker, which belong to no session that is starting, then the base's. */
    virtual void OnRecordingSessionStarted() override;
    /** Flushes the six face queues and delivers every frame still in flight, then the base makes
     *  the session's account final and writes it. */
    virtual void OnRecordingSessionEnded() override;
    /** A new session's account: the pipeline's, over the six face queues
     *  (and the base's flag: not final). Before any config write that opens a session (init,
     *  reroute, session start — USensorBase calls it) and at shutdown. */
    virtual void ResetSessionStats() override;
    /** The pipeline's account (six face queues and the frame worker), not the base's queue-less one. */
    virtual TSharedRef<FJsonObject> SessionStatsToJson() const override;

    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    /** None declared (unmeasured — see the definition). */
    virtual FSensorWarmup ComputeWarmup() const override;

    /** Render the six faces and enqueue their readbacks, each stamped with TimingInfo. A refused enqueue (no
     *  render-target resource) is told to the pipeline under the face's slot name. Virtual for the tests alone: under
     *  -nullrhi nothing renders (UTestQueuedCubeSensor).
     *  @param TimingInfo  This capture's timing. */
    virtual void CaptureFaces(const FSensorTimingInfo& TimingInfo);

    // ISensorFrameSource: what the pipeline asks of the cube.
    virtual const TCHAR* GetFrameSourceClass() const override { return TEXT("SceneCaptureCubeSensor"); }
    virtual FString GetFrameSourceName() const override { return GetSensorName(); }
    /** The six face queues, all required: one frame = six faces. */
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override;
    virtual FSensorFrameSettings MakeFrameSettings() override;
    /** Copy Outputs, as the frame is captured with them. */
    virtual void RecordFrameSettings(int64 Frame) override;
    virtual void ReleaseFrameSettings(int64 Frame) override;
    /** Poll the six faces raw for exactly Frame and take its Outputs copy; the computing is ComputeFrame. Refused (the
     *  frame is lost, and counted so) when a face does not poll it, or no Outputs copy is held. */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override;
    virtual void DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles) override;
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) override;

    /** One face's readback for exactly Frame, unconverted (FaceReadbacks[Face]->PollRawForFrame); Missed
     *  when the face has no queue. Virtual for the tests alone: no readback lands under
     *  -nullrhi (RealisticSensors.Sink.RecordsFromCubeFrame, RealisticSensors.CubeSensor.OnWorker.*). */
    virtual FSensorAsyncReadback::EFramePollVerdict PollFaceForFrame(int32 Face, int64 Frame, FSensorReadbackFrame& OutFrame,
        FSensorTimingInfo& OutTimingInfo);

    /** A face's rendezvous slot name: its stats key (session_stats `queues`), and the name a
     *  refused enqueue is reported under (NoteEnqueueRefused). */
    static FString FaceSlotName(int32 Face);

    /** Each captured and not yet gathered frame's Outputs (RecordFrameSettings), beside the pipeline's own copies (the
     *  same capacity). Emptied where the six queues are reset. */
    TCapturedFrameStore<FImageOutputConfig> CapturedOutputs{2 * FSensorAsyncReadback::MaxPendingRequests};

    /** The cube's frames from capture to delivery, with the session's account of them. */
    FSensorFramePipeline Pipeline{*this};

private:
#if WITH_EDITOR
    /** FaceResolution's value when an editor edit began: put back when the edit is refused. */
    FSessionFixedEditorEdit SessionFixedEdit;
#endif
    /** Reads FaceRenderTargets to show a resize rebuilt all six (testbed 2.1c C3). */
    friend class FRSSessionFixedCubeTest;

    static constexpr int32 NumFaces = FCubeFrameInput::NumFaces;
    static const TCHAR* FaceNames[NumFaces];
    static const FRotator FaceRotations[NumFaces];

    /** The six face captures, in FaceNames order, made at InitializeSensor and attached to this
     *  sensor (90 degrees, FaceRotations); destroyed at shutdown. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<USceneCaptureComponent2D>> CaptureComponents;

    /** The six faces' 8-bit render targets, FaceResolution square, in FaceNames order. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<UTextureRenderTarget2D>> FaceRenderTargets;

    TUniquePtr<FSensorAsyncReadback> FaceReadbacks[NumFaces];
    /** The session's first capture drains the render thread, in every mode (see ProcessCapture). */
    bool bFirstCapture = true;

    void CreateFaceCaptures();
    void DestroyFaceCaptures();
    /** The six queues emptied (a frame counter set, a path change): the frames in them are dropped, their copies too. */
    void ResetFaceReadbacks();

    /** One frame's computing, on a pool thread: each face's landed bytes as its image record, in face order.
     *  @param In  The frame as gathered.
     *  @return Its records; none when its Outputs write nothing. */
    static FSensorFrameOutput ComputeFrame(FCubeFrameInput&& In);

    /** Read FaceRotations, and the faces' render targets after a real capture (RS ADR-0046). */
    friend class FRSCubeFacesLookAlongTheirNamesTest;
    friend class FRSCubeFacesRenderTheirNamedAxisTest;
};
