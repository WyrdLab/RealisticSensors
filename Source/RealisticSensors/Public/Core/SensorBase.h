#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "Core/SensorInterface.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorTypes.h"
#include "Core/SensorMetadata.h"
#include "SensorBase.generated.h"

class USensorController;

/**
 * USensorBase
 *
 * Abstract base class for non-camera sensor components.
 * Implements ISensorInterface for polymorphic sensor operations.
 *
 * SUBCLASS REQUIREMENTS:
 *   Must implement:
 *   - GetSensorType(): Return appropriate ESensorType
 *   - ProcessCapture(): Actual capture/processing work
 *
 *   May override:
 *   - InitializeSensor(): Resource allocation (call Super::)
 *   - TeardownSensor(): Resource cleanup (call Super::), run by ShutdownSensor()
 *   - PopulateStaticConfig(): Add sensor-specific static metadata
 *   - PopulateFrameMetadata(): Add sensor-specific per-frame metadata
 */
UCLASS(Abstract, ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API USensorBase : public USceneComponent, public ISensorInterface
{
    GENERATED_BODY()

public:
    USensorBase();

    // ========================================================================
    // UActorComponent Interface
    // ========================================================================

    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void OnAttachmentChanged() override;

    // ========================================================================
    // Common Settings
    // ========================================================================

    /** Sensor configuration (control mode, export settings, output path). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (ShowOnlyInnerProperties))
    FSensorCommonSettings CommonSettings;

    // ========================================================================
    // ISensorInterface - Lifecycle
    // ========================================================================

    virtual void InitializeSensor() override;
    virtual bool PerformCapture(const FSensorTimingInfo& TimingInfo) override;
    /** Starts the session's account again (ResetSessionStats), then restates the config. An
     *  override calls through: FIRST if its own per-session work does not show in the config. */
    virtual void OnRecordingSessionStarted() override;
    /** Makes the session's account final and writes it (sensor_config.json `session_stats`). An
     *  override does its own session-end work — a drain, a final flush — FIRST, inside an
     *  FScopedExportAccount on SessionExports if it submits files, and calls through LAST. */
    virtual void OnRecordingSessionEnded() override;

    // ========================================================================
    // ISensorInterface - State
    // ========================================================================

    virtual bool IsInitialized() const override { return bIsInitialized; }
    virtual ESensorType GetSensorType() const override { return ESensorType::Custom; }
    virtual FString GetSensorName() const override;

    // ========================================================================
    // ISensorInterface - Settings
    // ========================================================================

    virtual FSensorCommonSettings& GetCommonSettings() override { return CommonSettings; }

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
    // ISensorInterface - Export Paths
    // ========================================================================

    virtual FString GetExportBasePath() const override;
    virtual FString GetExportPath(const FString& MethodName, int64 FrameNumber, const FString& Extension) const override;

    // ========================================================================
    // ISensorInterface - Metadata
    // ========================================================================

    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;
    virtual void ExportConfigMetadata() override;
    virtual void ExportFrameMetadata(const FSensorTimingInfo& TimingInfo, const TArray<FString>& OutputFiles) override;
    virtual void OnExportPathChanged() override;

    // ========================================================================
    // ISensorInterface - Delegates
    // ========================================================================

    virtual FOnSensorCaptureComplete& OnCaptureCompleteDelegate() override { return OnCaptureComplete; }

    /** Kept, and stated in sensor_config.json (`backlog_policy`); nothing of the IMU acts on it (it has no
     *  stage the policy governs). The cube and the LiDAR hand it to their frame pipeline instead. */
    virtual void SetSessionBacklogPolicy(ESensorBacklogPolicy Policy) override { SessionBacklogPolicy = Policy; }
    virtual ESensorBacklogPolicy GetSessionBacklogPolicy() const override { return SessionBacklogPolicy; }

    /** Delegate fired when a capture completes. */
    UPROPERTY(BlueprintAssignable, Category = "Realistic Sensors")
    FOnSensorCaptureComplete OnCaptureComplete;

    // ========================================================================
    // State Queries
    // ========================================================================

    /**
     * The frame number of the sensor's most recent capture.
     * @return That frame number; 0 after the sensor is initialized and before its first capture.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|State")
    int64 GetCurrentFrameNumber() const { return CurrentFrameNumber; }

    /**
     * The timing of the sensor's most recent capture.
     * @return Its timing info (frame, timestamps, capture transform); default values after the
     *         sensor is initialized and before its first capture.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|State")
    const FSensorTimingInfo& GetLastTimingInfo() const { return LastTimingInfo; }

    /**
     * Running capture statistics since the sensor was initialized.
     * @return Frames captured, average rate and processing times; reset at each initialization.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|State")
    const FSensorCaptureStats& GetCaptureStats() const { return CaptureStats; }

    // ========================================================================
    // Parent Hierarchy
    // ========================================================================

    /**
     * The component this sensor is attached to, when that is not the owner's root component.
     * @return That component; nullptr when the sensor is unattached, has no owner, or is attached
     *         to the owner's root.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Export")
    USceneComponent* GetParentGroupComponent() const;

    /**
     * Whether the sensor is attached to a component other than the owner's root.
     * @return true when GetParentGroupComponent() is not nullptr.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Export")
    bool HasParentGroupComponent() const;

protected:
    /** Flushes pending exports and clears the initialized state (ISensorInterface::ShutdownSensor
     *  calls it). An override releases its own state first and calls Super last. */
    virtual void TeardownSensor() override;

    // ========================================================================
    // State
    // ========================================================================

    bool bIsInitialized = false;
    int64 CurrentFrameNumber = 0;
    FSensorTimingInfo LastTimingInfo;
    FSensorCaptureStats CaptureStats;

    mutable TWeakObjectPtr<USceneComponent> CachedParentGroupComponent;
    mutable bool bParentCacheDirty = true;

    // ========================================================================
    // Per-session account (sensor_config.json `session_stats`)
    // ========================================================================

    /** What the export queue did to the files this sensor submitted this session (RS ADR-0041):
     *  PerformCapture opens an FScopedExportAccount on it around ProcessCapture, so every file a
     *  capture submits — written by the file sink from its records — is this sensor's. */
    FExportAccount SessionExports;
    /** Captures of the session: PerformCapture calls on the initialized sensor. */
    int64 SessionFramesCaptured = 0;
    /** ...of which ProcessCapture handed a frame to export (it returned true). As for a camera,
     *  HANDED to export: a file of the frame the queue then refused is in SessionExports. A sensor with a
     *  frame pipeline (the cube, the LiDAR) writes its pipeline's count instead. */
    int64 SessionFramesExported = 0;
    /** True from the session's end to the next session start, init or reroute: until then the
     *  numbers are not a session's (readers treat them as unknown). */
    bool bSessionStatsFinal = false;

    /**
     * Start the account again: zero counts, not final. Called before every config write that
     * opens a session (init, reroute, session start). An override zeroes its own counts too and
     * calls through.
     */
    virtual void ResetSessionStats();

    /**
     * The `session_stats` object. The keys mean what a camera's mean
     * (FReadbackRendezvous::StatsToJson) — `final`, `frames_captured`, `frames_exported`,
     * `frames_unaccounted`, `files_skipped`, `export_waits`, `export_wait_ms` — less the ones
     * that describe readback queues, which this sensor has none of. Every field, always. A
     * subclass adds its own counts (the IMU: rows), returns the account of a frame pipeline it
     * owns instead (the cube), or keeps these keys with its pipeline's counts in them and adds the
     * frame worker's three (the LiDAR).
     * Tests: RealisticSensors.SensorBase.SessionStats.NonCameraLifecycle,
     * RealisticSensors.Export.Queue.NonCameraSkippedFileIsCounted.
     */
    virtual TSharedRef<FJsonObject> SessionStatsToJson() const;

    // ========================================================================
    // Subclass Hooks
    // ========================================================================

    /**
     * Perform the actual capture/processing work.
     * MUST be implemented by subclasses.
     *
     * @param TimingInfo  Timing information for this capture
     * @return true if capture succeeded
     */
    virtual bool ProcessCapture(const FSensorTimingInfo& TimingInfo)
        PURE_VIRTUAL(USensorBase::ProcessCapture, return false;);

    /**
     * This sensor's start-of-session warm-up, written to sensor_config.json as
     * `warmup_frames` / `warmup_channels` (ADR-0034 "Coverage") — the declaration
     * UCameraSensorBase::ComputeWarmup makes for cameras. Frames are always written; this
     * declares which leading ones are not yet data. None by default; each declared value
     * carries its evidence at the override.
     * Test: RealisticSensors.CaptureTime.NonCameraWarmupDeclared.
     */
    virtual FSensorWarmup ComputeWarmup() const;

    // ========================================================================
    // Internal Helpers
    // ========================================================================

    void UpdateStats(float ProcessingTimeMs);

private:
    void RefreshParentCache() const;

    /** The session-end rewrite: the description as last written plus the final session_stats
     *  (UCameraSensorBase::ExportSessionEndConfig's rule, for its reason). */
    void ExportSessionEndConfig();
    void EmitConfig(const FSensorMetadataBuilder& Builder);
    FSensorMetadataBuilder LastConfigBuilder;
    bool bHaveLastConfig = false;

    /** The backlog policy of the session that records the sensor (SetSessionBacklogPolicy); Wait outside a session. */
    ESensorBacklogPolicy SessionBacklogPolicy = ESensorBacklogPolicy::Wait;
};
