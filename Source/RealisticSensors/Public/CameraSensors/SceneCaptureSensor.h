#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Core/CapturedFrameStore.h"
#include "Core/SensorOutputTypes.h"
#include "SceneCaptureSensor.generated.h"

/**
 * USceneCaptureSensor
 *
 * Simple scene capture sensor - thin wrapper around USceneCaptureComponent2D.
 * Captures and exports what the engine renders with minimal processing.
 *
 * Default: SCS_FinalColorLDR (fully tonemapped, exposure-adjusted output)
 * For raw HDR data, change CaptureSource to SCS_SceneColorHDR.
 *
 * Its frames are computed on the camera base's frame worker (perf 3d step 4): the game thread polls the readback
 * (GatherFrame), a pool thread makes the image and the live view's pixels (ComputeFrame), and the game thread hands
 * them to the sinks one capture later (UCameraSensorBase::ComputesFramesOnWorker).
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API USceneCaptureSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    USceneCaptureSensor();

    // ========================================================================
    // UCameraSensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::RGBCamera; }
    virtual void ApplyRecommendedDefaults() override;

    // ========================================================================
    // Output Configuration
    // ========================================================================

    /** Image output configuration. A frame is written with the Outputs in force when it was CAPTURED: a
     *  change applies from the next capture, not to the frames still in readback. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FImageOutputConfig Outputs;

protected:
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    /** Record this frame's Outputs (CapturedOutputs), after the base's settings. */
    virtual void RecordFrameSettings(int64 Frame) override;
    /** A frame dropped by the session's backlog policy: its Outputs copy goes with the base's. */
    virtual void ReleaseFrameSettings(int64 Frame) override;
    virtual void TeardownSensor() override;
    /** The finished 8-bit picture is sRGB (RS ADR-0056).
     *  @return RS::ScreenGamma for SCS_FinalColorLDR; 0 for every other CaptureSource, which the engine does not
     *          encode. */
    virtual float GetRenderTargetGamma() const override;
    /** The live view shows the saved 8-bit picture, or an HDR frame's tonemap, which
     *  FPixelProcessingUtils::ExtractRGBFromHDR encodes. Read after the render target is made (it sets bIsHDR).
     *  @return RS::ScreenGamma for an HDR target; else the render target's gamma. */
    virtual float GetVisualizationGamma() const override;

    // Visualization (pass-through of captured image)
    virtual bool SupportsVisualization() const override { return true; }

    /** RGB frames are computed on the frame worker. */
    virtual bool ComputesFramesOnWorker() const override { return true; }
    /** Poll the frame's readback raw (PollAsyncRawFrameForFrame: the bytes handed over, nothing converted here),
     *  take its Outputs copy, and hand back ComputeFrame over them. A frame with no Outputs copy is refused (an
     *  Error). */
    virtual bool GatherFrame(const FReadbackFrame& Frame, FCameraFrameCompute& OutCompute) override;

private:
    /** Automation fence for the sink seam (RealisticSensors.Sink.RecordsFromSceneCapture): the test
     *  hands ComputeFrame made-up pixels (a readback needs a renderer) and delivers the result, to assert
     *  the record's pixel-encoding tag, LDR and HDR. A friend is the narrower change. */
    friend class FRSSinkSceneCaptureRecordsTest;
    /** The same route, to compare the record's typed intrinsics with the sensor's sensor_config. */
    friend class FRSSinkImageRecordsCarryIntrinsicsTest;
    /** The LDR computing's test reads ComputeFrame's output for each Outputs and live-view case. */
    friend class FRSRgbOnWorkerComputeLdrTest;
    /** ComputeFrame's output with the recycler of whole-picture arrays empty and poisoned (RealisticSensors.
     *  CameraSensor.RgbOnWorker.UnderPoisonedRecycler). */
    friend class FRSRgbOnWorkerUnderPoisonTest;
    /** Reads whether a frame the session's Drop policy dropped released its Outputs copy (ReleaseFrameSettings;
     *  RealisticSensors.BacklogPolicy.Drop.RgbWholeFrame). */
    friend struct FRSBacklogPolicyTestAccess;

    /** What one frame's computing owns: everything GatherFrame read for it, by value. */
    struct FRgbFrameInput
    {
        /** The frame's own timing (its readback's). */
        FSensorTimingInfo Timing;
        /** Its capture-time Outputs. */
        FImageOutputConfig Outputs;
        /** The raster it was captured at (GetFrameRaster of Timing). */
        FIntPoint Raster = FIntPoint::ZeroValue;
        /** Its capture-time bIsHDR: which of the two buffers holds its pixels. */
        bool bIsHDR = false;
        /** The live view was on at its gather: make its pixels. */
        bool bVisualize = false;
        /** The polled frame as it landed, unconverted (PollAsyncRawFrameForFrame): Ldr8 bytes, or HDR ones when
         *  bIsHDR. ComputeFrame converts them. */
        FSensorReadbackFrame Pixels;
    };

    /** One frame's computing, on any thread (the frame worker's rule: reads In alone). The landed bytes converted
     *  first (FSensorAsyncReadback::ConvertToColor / ConvertToLinear, what the converting poll ran on the game
     *  thread; an HDR frame is RGBA16f, the base's HDR queue, so it is always widened), then the image as Outputs says (an LDR capture's pixels; an HDR capture's as EXR, or tonemapped by
     *  FPixelProcessingUtils::ExtractRGBFromHDR at auto exposure), and the live view's pixels when In.bVisualize
     *  (the LDR pixels, or that tonemap). The tonemap is computed ONCE and its payload shared by the image and the
     *  live view.
     *  Test: RealisticSensors.CameraSensor.RgbOnWorker.HdrToneMapOnce. */
    static FCameraFrameOutput ComputeFrame(FRgbFrameInput&& In);

    /** Each frame captured and not yet exported, with its Outputs (RecordFrameSettings), as the base keeps its
     *  settings (UCameraSensorBase::CapturedFrameSettings, the same capacity). A store of its own rather than
     *  a field of the base's settings: the base stays free of one sensor's output config. Emptied at teardown;
     *  a frame number that comes round again after a readback reset is re-captured, which replaces its entry. */
    TCapturedFrameStore<FImageOutputConfig> CapturedOutputs{2 * FSensorAsyncReadback::MaxPendingRequests};
};
