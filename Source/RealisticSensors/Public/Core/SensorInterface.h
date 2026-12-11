#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "Core/SensorCoreTypes.h"
#include "Core/SensorTimingTypes.h"
#include "SensorInterface.generated.h"

class FSensorMetadataBuilder;
class FProperty;
class FObjectPropertyBase;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
    FOnSensorCaptureComplete,
    UObject*, Sensor,
    int64, FrameNumber);

UINTERFACE(MinimalAPI, Blueprintable)
class USensorInterface : public UInterface
{
    GENERATED_BODY()
};

/**
 * ISensorInterface
 *
 * Common interface for all sensor types. Enables polymorphic sensor access
 * by SensorController, SensorWorldSubsystem, and user code.
 *
 * LIFECYCLE:
 *   1. InitializeSensor() - allocate resources
 *   2. PerformCapture() - called each frame by controller/subsystem
 *   3. ShutdownSensor() - leave a running session that holds the sensor, then release
 *      resources (non-virtual: the release is the sensor's TeardownSensor())
 *
 * REGISTRATION:
 *   Sensors register themselves with controllers based on their ControlMode.
 *   Registration happens automatically in BeginPlay for CameraSensorBase subclasses.
 */
class REALISTICSENSORS_API ISensorInterface
{
    GENERATED_BODY()

public:
    // ========================================================================
    // Lifecycle
    // ========================================================================

    /** Allocate the sensor's resources and mark it initialized (LIFECYCLE step 1). */
    virtual void InitializeSensor() = 0;
    /**
     * Release the sensor's resources. Not virtual: a sensor class changes what is released by
     * overriding TeardownSensor, never this entry, so every caller gets its rule. It runs:
     *   1. if a running session still holds the sensor, the session closes for it first
     *      (FSensorInterfaceUtils::LeaveRunningSession): its in-flight tail is exported and its
     *      final session_stats written. It stays registered (a member outside that session) until
     *      it unregisters, and the next session takes it in again;
     *   2. then TeardownSensor().
     */
    void ShutdownSensor();
    /**
     * Capture one frame (LIFECYCLE step 2): called by the capture driver that drives the sensor, or
     * by its caller for a sensor nothing drives.
     * @param TimingInfo  The capture's timing record (FSensorTimingInfo).
     * @return true when a capture was made; false when none was: both bases refuse a sensor that
     *         is not initialized, the camera base one with no render target, and USensorBase
     *         returns false when its subclass's ProcessCapture fails (a LiDAR with no world).
     */
    virtual bool PerformCapture(const FSensorTimingInfo& TimingInfo) = 0;
    /**
     * Whether the sensor is initialized.
     * @return true from a successful InitializeSensor until its TeardownSensor.
     */
    virtual bool IsInitialized() const = 0;

    // ========================================================================
    // Identity
    // ========================================================================

    /**
     * What kind of sensor this is (sensor_config.json `sensor_type`).
     * @return The sensor's type.
     */
    virtual ESensorType GetSensorType() const = 0;
    /**
     * The sensor's export name: its folder under its host's, and FSensorOutputRecord::SensorName.
     * @return The name; both bases give the full component name, path-sanitized
     *         (FSensorExportUtils::GetComponentExportName).
     */
    virtual FString GetSensorName() const = 0;

    // ========================================================================
    // Control
    // ========================================================================

    /**
     * The settings every sensor carries: control mode, target controller, output path, sinks,
     * metadata switches.
     * @return A mutable reference to the sensor's own.
     */
    virtual FSensorCommonSettings& GetCommonSettings() = 0;

    /**
     * If Property is one of this sensor's SESSION-FIXED fields — read at InitializeSensor to size
     * what the sensor builds (render targets, readback queues, buffers), so it cannot change while a
     * session records the sensor — the values it may take (its UPROPERTY clamps); unset otherwise.
     * None by default; a camera sensor's ImageWidth and ImageHeight (1..8192), the cube's
     * FaceResolution (64..2048). A value outside is refused: a render target of size 0 is a fatal
     * engine check at init. Every change to one goes through FSensorInterfaceUtils::ChangeSessionFixedField.
     *
     * @param Property  The property asked about.
     * @return The values the field may take (Min..Max) when Property is session-fixed; unset
     *         otherwise (always, by default).
     */
    virtual TOptional<FInt32Interval> GetSessionFixedRange(const FProperty* Property) const { return {}; }

    /**
     * The hardware preset this sensor applies at InitializeSensor (DVS, LiDAR): the UPROPERTY that holds
     * it; null for a sensor without presets.
     *
     * @return That property; null (the default) for a sensor without presets.
     */
    virtual FObjectPropertyBase* GetPresetProperty() const { return nullptr; }

    /**
     * The dotted property paths Preset sets when it is applied — the fields it OWNS while it is
     * assigned ("ImageWidth", "Config.PositiveThreshold", "ScanConfig.Channels", ...): the editor shows
     * them read-only (CanEditChange), and attach_sensor / configure_sensor and the stage bake
     * (rs_property_paths.apply_properties) refuse a value for one (testbed 2.1d T5). The sensor's own
     * list, the one its stamp writes, so the two cannot differ. Empty for a null preset and for a sensor
     * without presets. Preset is of GetPresetProperty()'s class.
     *
     * @param Preset  The preset: the assigned one, or one about to be assigned.
     * @return The paths; empty by default.
     */
    virtual TArray<FString> GetPresetOwnedPathsFor(const UObject* Preset) const { return {}; }

    // ========================================================================
    // Export Paths
    // ========================================================================

    /**
     * The folder the sensor's files go under (FSensorOutputRecord::ExportBasePath). Both bases: an
     * absolute CommonSettings.OutputPath as it is (a driver assigns the sensor's whole folder); a
     * relative one through FSensorInterfaceUtils::ResolveOutputPath, with GetSensorName appended.
     * @return The folder's path; nothing is created.
     */
    virtual FString GetExportBasePath() const = 0;
    /**
     * A per-frame file's path under GetExportBasePath (both bases:
     * FSensorExportUtils::BuildExportFilePath).
     * @param MethodName   The channel's subfolder ("rgb", "metadata").
     * @param FrameNumber  The frame, zero-padded in the file name.
     * @param Extension    The file extension, without the dot.
     * @return The path; nothing is created.
     */
    virtual FString GetExportPath(const FString& MethodName, int64 FrameNumber, const FString& Extension) const = 0;

    /**
     * Notification that ``CommonSettings.OutputPath`` was reassigned while the
     * sensor is already initialized (e.g. on a session takeover that reroutes
     * sensor output from one session folder to another). Implementations
     * should re-emit any path-keyed metadata (sensor_config.json) and discard
     * any in-flight async work that was bound to the old path so it doesn't
     * leak into the new session's folder. Per-SESSION state (records in the
     * session's frame numbering, files a session owns) belongs to
     * OnRecordingSessionEnded / OnRecordingSessionStarted instead: a restart
     * into the SAME folder changes no path but is still a new session.
     */
    virtual void OnExportPathChanged() = 0;

    /**
     * Set the sensor's frame counter to ``NewValue`` without re-creating
     * render targets or tearing down init state. Drops any in-flight async
     * readback queues so captures enqueued before the swap don't complete
     * with stale frame numbers under the new value.
     *
     * Called with 0 by FSensorCaptureDriver::BeginSession for a sensor already
     * initialized when a session starts (the world recorder's and a
     * controller's alike): every session numbers its frames from 0.
     *
     * Sensors that don't carry a frame counter leave the default no-op.
     *
     * @param NewValue  The counter's new value (the camera base ignores it while not initialized).
     */
    virtual void SetFrameCounter(int64 NewValue) {}

    /**
     * A recording session has begun for this sensor.
     *
     * USensorWorldSubsystem::StartRecording calls it for EVERY initialized World
     * sensor — including the ones it initialized a moment earlier — AFTER the
     * session frame counter is reset and every sensor's export path is assigned (and
     * SetFrameCounter applied), before tagged actors are discovered.
     * USensorWorldSubsystem::RegisterSensor calls it when an ALREADY-initialized sensor
     * joins an active session (one it initializes itself opens its records in
     * InitializeSensor). A USensorController session does the same, through the same
     * FSensorCaptureDriver: StartCapturing for every initialized sensor it drives, and
     * RegisterSensor for an already-initialized one joining its running session — a
     * controller capture is a session too.
     *
     * The export path is the session's; the frame number of the driver that drives the sensor
     * (FSensorInterfaceUtils::FindCaptureDriver) is the current recording frame. Always a NEW session for the sensor — even a restart
     * into the same folder: restate frame-numbered records in its numbering, re-arm
     * per-session files, write its opening metadata. (A sensor cannot leave a running
     * session and come back: SetControlMode is refused while a session holds it, and a sensor
     * that left a running session and registers again is a member outside it until the next
     * session — world recorder and controller alike.)
     *
     * The default restates sensor_config.json: a reroute rewrites it, but a later session in the
     * SAME folder (every controller session; a world session restarted under the same name,
     * fresh=true having cleared the folder) would otherwise keep the first session's description
     * (capture_point, sinks, time_owner, ...) or have none. Both bases use it, and an override that
     * does not call through loses the restatement. Two patterns exist. Both bases set the
     * per-session state their config describes FIRST (the camera base: the warm-up and readback
     * account; USensorBase: the session's account, the cube's rendezvous included) and then call
     * this. The IMU, LiDAR, DVS, segmentation and thermal call through first and then do their own
     * per-session work — and segmentation with instance output, whose config carries counts its
     * rebase changes, writes the config a second time after it, as a Stencil-mode thermal sensor
     * does when a stencil allocation's actor name changed (UThermalSensor::OnRecordingSessionStarted).
     * Tests: RealisticSensors.DrivenBy.NonCameraConfigRestatedPerControllerSession,
     * .NonCameraConfigRestatedOnSameNameWorldRestart, .NonCameraConfigEmissionsPerWorldSession,
     * .NonCameraConfigOffEmitsNoneAtSessionStart.
     */
    virtual void OnRecordingSessionStarted()
    {
        if (IsInitialized() && GetCommonSettings().bExportConfigMetadata)
        {
            ExportConfigMetadata();
        }
    }

    /**
     * The USensorWorldSubsystem recording session is ending for this sensor.
     *
     * Called by StopRecording — including the stop a takeover performs before it starts
     * the next session — for every initialized World sensor, and by
     * UnregisterSensor for any initialized sensor leaving an active session, whatever its
     * ControlMode now says (EndPlay, before its ShutdownSensor; detach_sensor), and by
     * ShutdownSensor for a sensor a running session still holds, before its teardown. FIRST, while
     * the export path still points at the ending session and the frame counter still holds
     * its final count. Finish per-session files here (final maps, buffered rows): after
     * this call the folder is no longer this sensor's to write.
     *
     * USensorController::StopCapturing and UnregisterSensor call it too, for every initialized
     * sensor its session took in: a controller capture is a session, and ends like one. Neither
     * shuts the sensor down. (Both leaves, the unregister's and ShutdownSensor's, are
     * FSensorCaptureDriver::LeaveSession, for either owner.)
     */
    virtual void OnRecordingSessionEnded() {}

    /**
     * Give the sensor the backlog policy of the session that records it (ESensorBacklogPolicy). The session's capture
     * driver calls it where it takes the sensor in (FSensorCaptureDriver::BeginSession, and AddSensor for a sensor that
     * joins a running session), BEFORE the sensor is initialized, rerouted or has the session opened, so every
     * sensor_config.json of the session states it; and again with Wait once the session has closed for the sensor
     * (CloseSessionFor), so a capture outside a session waits. A sensor never reads the policy from its world or its
     * owner: this is the one way it arrives. Both bases keep it; FSensorOutput::AddProvenance writes it.
     * @param Policy  The session's policy.
     */
    virtual void SetSessionBacklogPolicy(ESensorBacklogPolicy Policy) = 0;

    /**
     * The backlog policy SetSessionBacklogPolicy last gave the sensor.
     * @return That policy; Wait before any session.
     */
    virtual ESensorBacklogPolicy GetSessionBacklogPolicy() const = 0;

    /**
     * Frames this sensor dropped under its session's Drop policy (session_stats `frames_dropped_by_policy`), in its
     * current session, or its last one until the next begins. The capture driver totals them at each sensor's close
     * (the stop_recording reply's `frames_dropped_by_policy`).
     * @return That count; 0 for a sensor no stage of which the policy governs (the default).
     */
    virtual int64 GetFramesDroppedByBacklogPolicy() const { return 0; }

    /**
     * Write any metadata a lifecycle event marked stale since the last call.
     *
     * Sensors that rewrite a file in place on events (the segmentation instance map)
     * batch those rewrites here, so a burst of spawns / destroys costs one write, in
     * call order. Called once per world tick by USensorWorldSubsystem and before each
     * of its global captures, and by USensorController each tick and before each of its
     * captures (FSensorCaptureDriver::Tick and ::Capture, for both).
     */
    virtual void FlushDeferredMetadata() {}

    // ========================================================================
    // Lifecycle / Rescan
    // ========================================================================

    /**
     * Reconcile this sensor's per-actor state against the actor's current tags.
     * Called by USensorWorldSubsystem on actor-spawn (deferred-one-tick), on
     * set_actor_tags mutation, and from rescan_* RPCs. Tag-aware sensors
     * (thermal, segmentation) override this; non-tag-aware sensors leave the
     * default no-op. The implementation should:
     *   - read the actor's current Tags
     *   - compare against any per-actor allocations the sensor owns
     *   - apply / update / release as needed (handles add, change, remove)
     * Tag mutations that bypass set_actor_tags (Blueprint, direct C++) are
     * not observable; users must trigger a manual rescan in that case.
     *
     * @param Actor  The actor to reconcile.
     */
    virtual void RescanActor(AActor* Actor) {}

    /**
     * Notification that an actor is being destroyed. Sensors with per-actor
     * state should release allocations (stencil, instance ID, LUT slot) here.
     * Called synchronously from AActor::OnDestroyed; the actor pointer is
     * still valid but the actor will not exist on the next frame.
     *
     * @param Actor  The actor being destroyed.
     */
    virtual void OnActorRemoved(AActor* Actor) {}

    /**
     * Whole-world rescan entry point. Default no-op — non-tag-aware sensors
     * have nothing to do here. Tag-aware sensors override to run any pre-pass
     * (e.g. ThermalSensor's StencilUseCount) and then walk every actor in
     * the world calling RescanActor on each. Invoked by rescan_sensor /
     * rescan_world RPCs.
     */
    virtual void Rescan() {}

    // ========================================================================
    // Metadata
    // ========================================================================

    /**
     * Write the sensor's configuration into its sensor_config.json (ExportConfigMetadata builds
     * that record through this).
     * @param Builder  Receives the fields.
     */
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const = 0;
    /**
     * Write one frame's fields into its metadata record (ExportFrameMetadata builds that record
     * through this).
     * @param TimingInfo  The frame's timing record.
     * @param Builder     Receives the fields.
     */
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const = 0;
    /** Emit sensor_config.json (a synchronous sidecar record) through FSensorOutput::Emit. */
    virtual void ExportConfigMetadata() = 0;
    /**
     * Emit the frame's metadata record through FSensorOutput::Emit. OutputFiles is the frame's
     * file manifest (written as output_files): entries relative to GetExportBasePath(), as an
     * emitted record's GetRelativeFilePath gives them (FSensorOutput::EmitFrameImage / EmitFrameData).
     *
     * @param TimingInfo   The frame's timing record.
     * @param OutputFiles  The frame's file manifest, as above.
     */
    virtual void ExportFrameMetadata(const FSensorTimingInfo& TimingInfo, const TArray<FString>& OutputFiles) = 0;

    // ========================================================================
    // Delegates
    // ========================================================================

    /**
     * The delegate a capture broadcasts with the sensor and its frame number: both bases broadcast
     * it exactly when PerformCapture returns true.
     * @return The sensor's own delegate.
     */
    virtual FOnSensorCaptureComplete& OnCaptureCompleteDelegate() = 0;

protected:
    /** What ShutdownSensor releases: the sensor's resources and its initialized state. Each class
     *  releases its own first and calls Super last. Called only through ShutdownSensor. */
    virtual void TeardownSensor() = 0;
};
