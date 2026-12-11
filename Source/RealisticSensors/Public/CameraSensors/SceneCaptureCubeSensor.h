#pragma once

#include "CoreMinimal.h"
#include "Core/SensorBase.h"
#include "Core/ReadbackRendezvous.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorOutputTypes.h"
#include "Core/SensorInterfaceUtils.h"
#include "SceneCaptureCubeSensor.generated.h"

class USceneCaptureComponent2D;
class UTextureRenderTarget2D;

/**
 * USceneCaptureCubeSensor
 *
 * Captures 6 face images (cubemap) using individual SceneCaptureComponent2D instances.
 * Each face has 90 degree FOV, square resolution, oriented along +-X/Y/Z axes.
 * Exports 6 images per frame (PNG by default) for use in LiDAR point cloud colorization
 * or environment mapping pipelines. A USensorBase, not a camera sensor.
 *
 * Each face looks along the axis it is named for, in the sensor's frame (RS ADR-0046):
 *   PosX (+X, forward), NegX (-X, back)
 *   PosY (+Y, right),   NegY (-Y, left)
 *   PosZ (+Z, up),      NegZ (-Z, down)
 * sensor_config.json `faces[].rotation_offset` states each face's rotation; for a capture made
 * before ADR-0046 it is the only reliable record of which way a face looks.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API USceneCaptureCubeSensor : public USensorBase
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

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;
    virtual bool ProcessCapture(const FSensorTimingInfo& TimingInfo) override;
    virtual void SetFrameCounter(int64 NewValue) override;
    /** Resets the six face queues and the readback account, then rewrites the config (USensorBase). */
    virtual void OnExportPathChanged() override;
    /** Flushes the six face queues and exports the frames still in flight, then the base makes
     *  the session's account final and writes it. */
    virtual void OnRecordingSessionEnded() override;
    /** A new session's readback account: the rendezvous's stats zeroed over the six face queues
     *  (and the base's flag: not final). Before any config write that opens a session (init,
     *  reroute, session start — USensorBase calls it) and at shutdown. */
    virtual void ResetSessionStats() override;
    /** The rendezvous's account (six face queues), not the base's queue-less one. */
    virtual TSharedRef<FJsonObject> SessionStatsToJson() const override;

    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    /** None declared (unmeasured — see the definition). */
    virtual FSensorWarmup ComputeWarmup() const override;

    /** One face's readback for exactly Frame (FaceReadbacks[Face]->PollResultForFrame); Missed
     *  when the face has no queue. Virtual for the tests alone: no readback lands under
     *  -nullrhi (RealisticSensors.Sink.RecordsFromCubeFrame, "landed later"). */
    virtual FSensorAsyncReadback::EFramePollVerdict PollFaceForFrame(int32 Face, int64 Frame, TArray<FColor>& OutPixels,
        FSensorTimingInfo& OutTimingInfo);

private:
#if WITH_EDITOR
    /** FaceResolution's value when an editor edit began: put back when the edit is refused. */
    FSessionFixedEditorEdit SessionFixedEdit;
#endif
    /** Reads FaceRenderTargets to show a resize rebuilt all six (testbed 2.1c C3). */
    friend class FRSSessionFixedCubeTest;

    static constexpr int32 NumFaces = 6;
    static const TCHAR* FaceNames[NumFaces];
    /** A face's rendezvous slot name: its stats key (session_stats `queues`), and the name a
     *  refused enqueue is reported under (NoteEnqueueRefused). */
    static FString FaceSlotName(int32 Face);
    static const FRotator FaceRotations[NumFaces];

    /** The six face captures, in FaceNames order, made at InitializeSensor and attached to this
     *  sensor (90 degrees, FaceRotations); destroyed at shutdown. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<USceneCaptureComponent2D>> CaptureComponents;

    /** The six faces' 8-bit render targets, FaceResolution square, in FaceNames order. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<UTextureRenderTarget2D>> FaceRenderTargets;

    TUniquePtr<FSensorAsyncReadback> FaceReadbacks[NumFaces];
    TArray<FColor> FacePixels[NumFaces];
    /** The session's first capture drains the render thread, in every mode (see ProcessCapture). */
    bool bFirstCapture = true;

    void CreateFaceCaptures();
    void DestroyFaceCaptures();
    /** Emit one face's image record; the frame's output_files entry for it, or empty. */
    FString ExportFaceImage(int32 FaceIndex, const FSensorTimingInfo& TimingInfo);
    /** Export one frame the rendezvous decided (all six faces landed). Polls only. */
    void ExportFaceFrame(int64 Frame);
    /** The six face queues as rendezvous slots (all required). */
    void WithFaceSlots(TFunctionRef<void(TArrayView<const FReadbackQueueSlot>)> Fn);
    /** One frame = six faces; overflow and catch-up as the camera base. */
    FReadbackRendezvous Rendezvous;

    /** Seeds the face pixels and drives the face export against a recording sink: a readback
     *  needs a renderer the -nullrhi test world has not got. A friend is the narrower change. */
    friend class FRSSinkCubeFrameRecordsTest;
    /** Read FaceRotations, and the faces' render targets after a real capture (RS ADR-0046). */
    friend class FRSCubeFacesLookAlongTheirNamesTest;
    friend class FRSCubeFacesRenderTheirNamedAxisTest;
};
