#pragma once

#include "CoreMinimal.h"
#include "SensorCoreTypes.generated.h"

class USensorController;

// ============================================================================
// Sensor Identity
// ============================================================================

/**
 * What a sensor is, written as `sensor_type` in every sensor_config.json as the BARE value name
 * ("RGBCubeCamera"; FSensorMetadataBuilder::SetSensor). Readers key on those names: a rename here
 * changes the data contract (testbed 2.1d D6, which gave the cube and depth their own values and
 * dropped the "ESensorType::" prefix and the unused RGBDepthCamera, InstanceCamera and Radar).
 * Test: RealisticSensors.Export.ConfigSensorTypeIsTheBareName.
 */
UENUM(BlueprintType)
enum class ESensorType : uint8
{
    None                UMETA(DisplayName = "None"),
    DVSCamera           UMETA(DisplayName = "DVS Camera"),
    RGBCamera           UMETA(DisplayName = "RGB Camera"),
    RGBCubeCamera       UMETA(DisplayName = "RGB Cube Camera"),
    DepthCamera         UMETA(DisplayName = "Depth Camera"),
    SemanticCamera      UMETA(DisplayName = "Semantic Segmentation"),
    OpticalFlowCamera   UMETA(DisplayName = "Optical Flow"),
    ThermalCamera       UMETA(DisplayName = "Thermal Camera"),
    LiDAR               UMETA(DisplayName = "LiDAR"),
    IMU                 UMETA(DisplayName = "IMU"),
    Custom              UMETA(DisplayName = "Custom")
};

// ============================================================================
// Capture State
// ============================================================================

/** A sensor controller's capture state (USensorController::GetCaptureState): Stopped while no
 *  session runs, else Paused or Capturing. */
UENUM(BlueprintType)
enum class ESensorCaptureState : uint8
{
    Stopped         UMETA(DisplayName = "Stopped"),
    Capturing       UMETA(DisplayName = "Capturing"),
    Paused          UMETA(DisplayName = "Paused")
};

// ============================================================================
// Sensor Control Mode
// ============================================================================

/**
 * ESensorControlMode
 *
 * Determines how a sensor's lifecycle and capture timing are managed.
 * Sensors register themselves with the owner this mode names: one owner per mode.
 * NOTE: a fourth value, WorldPriority, was deleted (RS ADR-0039, owner's decision 2): it only
 * ever behaved as World. A saved asset that stored it loads as World through the enum value
 * redirect in Config/DefaultRealisticSensors.ini.
 */
UENUM(BlueprintType)
enum class ESensorControlMode : uint8
{
    /**
     * No automatic control.
     * User must call InitializeSensor(), PerformCapture(), ShutdownSensor() manually.
     * Sensor does not register with any controller. It still receives lifecycle
     * dispatch (late spawns, tag mutations, destroyed actors) per its RescanPolicy.
     */
    Manual          UMETA(DisplayName = "Manual"),

    /**
     * Controlled by USensorController.
     * Sensor registers with SensorController on its owning actor (or TargetController if set).
     * Controller handles initialization, capture timing, and export paths.
     */
    Group           UMETA(DisplayName = "Group (Actor Controller)"),

    /**
     * Controlled by USensorWorldSubsystem for global recording.
     * Sensor registers with WorldSubsystem.
     * Subsystem handles initialization, capture timing, and export paths.
     * The default (FSensorCommonSettings::ControlMode).
     */
    World           UMETA(DisplayName = "World (Global Subsystem)")
};

// ============================================================================
// Sensor Rescan Policy
// ============================================================================

/**
 * ERescanPolicy
 *
 * Determines how the sensor reacts to mid-session world changes — actors being
 * spawned, tags being mutated via set_actor_tags, or actors being destroyed.
 * Tag-aware sensors (thermal, segmentation) use this; tag-blind sensors ignore
 * it. The initial whole-world scan in InitializeSensor() does not depend on the
 * policy: thermal's runs when its bAutoLabelOnInit is set (segmentation has no such switch: the world labels
 * when its first label reader starts, RS ADR-0051).
 *
 * Labels are the world's (RS ADR-0051): the policy does not decide whether a sensor
 * follows a LABEL change. The world labels and numbers on every spawn and tag edit it
 * is told of, and every started label reader is then told, whatever its policy, so its
 * own records (a segmentation sensor's instance records and map) match what the meshes
 * show; so is every other started segmentation reader when a segmentation sensor's
 * start relabels the world. Manual keeps its meaning for a sensor's OWN state that is
 * not a label: thermal's per-actor overrides, materials and levels.
 */
UENUM(BlueprintType)
enum class ERescanPolicy : uint8
{
    /**
     * USensorWorldSubsystem auto-dispatches lifecycle events to this sensor,
     * whichever ControlMode drives its captures (World, Group or Manual), from BeginPlay to EndPlay, initialized or not.
     * Spawn events queue a deferred-one-tick RescanActor call; set_actor_tags
     * mutations notify synchronously; OnDestroyed releases allocations.
     * This is the default and right choice for most workflows.
     */
    Subsystem       UMETA(DisplayName = "Subsystem (auto-dispatch)"),

    /**
     * Sensor opts out of subsystem auto-dispatch. Lifecycle changes are only
     * picked up via explicit rescan_sensor / rescan_actor RPCs. Useful for
     * frozen-state regression tests, intentionally-isolated sensors, or
     * advanced workflows where the user needs full control over re-sync timing.
     */
    Manual          UMETA(DisplayName = "Manual (explicit rescan only)")
};

/**
 * What a recording session does when a sensor's own pipeline falls behind the capture rate (testbed perf 3d, owner's
 * decision 4). One setting per SESSION, given to StartRecording / the start_recording RPC (`backlog_policy`) or read
 * from a USensorController at StartCapturing; the session's capture driver hands it to every sensor it records at the
 * session's start, and every sensor_config.json states it (`backlog_policy`). It governs the frame worker stage (every
 * camera sensor, the cube and the LiDAR) and the DVS's own full queues (its source RGB in flight, the GPU generator's
 * readbacks, the CPU generator's queue). It does NOT govern the GPU readback queues, which drop a whole frame when
 * full (RS ADR-0035), nor the file export queue, which waits (RS ADR-0041). A capture outside a session, and a
 * synchronous capture, behave as Wait.
 */
UENUM(BlueprintType)
enum class ESensorBacklogPolicy : uint8
{
    /** The default: a full stage makes the capture wait for room, so capture slows and nothing is lost. The waits are
     *  counted in session_stats. */
    Wait            UMETA(DisplayName = "Wait (capture slows, nothing is lost)"),

    /** Capture keeps its rate: where a frame would wait for room, the WHOLE frame is dropped before it is computed
     *  (nothing of it is emitted, its number is not reused) and counted in session_stats `frames_dropped_by_policy`. */
    Drop            UMETA(DisplayName = "Drop (capture keeps its rate, whole frames dropped and counted)")
};

namespace RS
{
    /** The wire and file spelling of a backlog policy: what start_recording takes and sensor_config.json writes.
     *  @param Policy  The policy.
     *  @return "wait" or "drop". */
    inline const TCHAR* BacklogPolicyName(ESensorBacklogPolicy Policy)
    {
        return Policy == ESensorBacklogPolicy::Drop ? TEXT("drop") : TEXT("wait");
    }

    /** Read a backlog policy's wire spelling, matched ignoring case as every RPC enum parser matches (RS ADR-0044).
     *  @param Name    "wait" or "drop", any case.
     *  @param OutPolicy  Receives the policy; untouched when Name is neither.
     *  @return false when Name is neither. */
    inline bool ParseBacklogPolicy(const FString& Name, ESensorBacklogPolicy& OutPolicy)
    {
        if (Name.Equals(TEXT("wait"), ESearchCase::IgnoreCase)) { OutPolicy = ESensorBacklogPolicy::Wait; return true; }
        if (Name.Equals(TEXT("drop"), ESearchCase::IgnoreCase)) { OutPolicy = ESensorBacklogPolicy::Drop; return true; }
        return false;
    }
}

// ============================================================================
// Output sinks
// ============================================================================

namespace RS
{
    /** The file sink's registered name (FFileSink). Every sink list defaults to it, so an
     *  unconfigured recorder writes the same files it always has. */
    inline constexpr const TCHAR* FileSinkName = TEXT("files");
}

// ============================================================================
// Common Sensor Settings
// ============================================================================

/** The settings every sensor shares: what drives it (ControlMode), where it writes (OutputPath,
 *  Sinks), which metadata files it writes, and how it follows world changes (RescanPolicy). */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FSensorCommonSettings
{
    GENERATED_BODY()

    /** How this sensor's lifecycle and capture timing are managed. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    ESensorControlMode ControlMode = ESensorControlMode::World;

    /**
     * Optional target controller for Group mode.
     * If not set, uses the SensorController on the owning actor.
     * Allows cross-actor control (sensor on one actor controlled by another's controller).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "ControlMode == ESensorControlMode::Group"))
    TWeakObjectPtr<USensorController> TargetController;

    /**
     * Export path for sensor data.
     * Set by the controlling SensorController or WorldSubsystem when its session takes the
     * sensor in, and kept after it (a sensor switched to Manual then keeps that path). An
     * absolute path is used as is; a relative one, such as the default before any session,
     * resolves against the project's Saved folder, with the sensor's name appended.
     * Read-only in the editor and in Blueprint.
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    FString OutputPath = TEXT("RealisticSensors");

    /** If true, export sensor_config.json at initialization. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Export")
    bool bExportConfigMetadata = true;

    /** If true, export per-frame metadata JSON files. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Export")
    bool bExportFrameMetadata = true;

    /** Subfolder name for per-frame metadata files. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Export",
        meta = (EditCondition = "bExportFrameMetadata"))
    FString MetadataSubfolder = TEXT("metadata");

    /**
     * How the sensor reacts to mid-session world changes (spawn, set_actor_tags,
     * actor destroy). Tag-aware sensors (thermal, segmentation) use this; tag-
     * blind sensors ignore it. Default is Subsystem auto-dispatch.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Lifecycle")
    ERescanPolicy RescanPolicy = ERescanPolicy::Subsystem;

    /**
     * Where this sensor's output goes, by registered sink name (FSensorSinkRegistry). The list
     * is resolved along the control-mode ladder, like the export path: World uses
     * USensorWorldSubsystem::Sinks, Group USensorController::Sinks. THIS list is read in Manual mode, and as the
     * fallback when the owner up the ladder is missing (no controller, no subsystem).
     * Empty = nothing is written (legal; a Warning once per session). An unknown name is an
     * Error once and skipped.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Export")
    TArray<FName> Sinks = { FName(RS::FileSinkName) };
};
