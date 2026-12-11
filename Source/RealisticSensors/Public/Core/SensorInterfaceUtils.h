#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "UObject/ScriptInterface.h"

class FProperty;
class USceneComponent;
class AActor;
class USensorController;
class USensorWorldSubsystem;
class ISensorInterface;
class ISensorCaptureDriverOwner;
struct FSensorCaptureDriver;
struct FSensorCommonSettings;

/**
 * A sensor REFUSED because another sensor already exports to its folder: two hosts carrying one
 * RS_Name value, or one FName in two sublevels (the owner's
 * rule is that folders never collide) — judged inside one session, and across the running
 * sessions of every driver in the world (FSensorExportClaims: the second claimant of a resolved
 * folder, or of the address a name-addressed sink such as `ros` gives a sensor, is refused — the
 * address within one session as well as across them).
 * The refusing owner never initializes, captures or closes
 * it (one initialized by an EARLIER session stays initialized, but writes nothing). A refusal
 * belongs to ONE session, a world recorder's or a controller's (FSensorCaptureDriver): it is kept
 * until the owner's next session begins (a refused sensor that unregisters is dropped at once),
 * and reported only while that session runs — by start_recording, get_recording_status,
 * attach_sensor, list_sensors and find_sensor.
 */
struct FSensorFolderRefusal
{
    TWeakObjectPtr<UObject> Sensor;
    /** The sensor that holds the folder (or, across drivers, the sink address). */
    TWeakObjectPtr<UObject> TakenBy;
    /** The folder the refused sensor would export to — TakenBy's own folder too, unless TakenBy is
     *  in another driver's session under another root (refused for a name-addressed sink). */
    FString Folder;
};

/** A value a session-fixed field (ISensorInterface::GetSessionFixedRange) is about to take. */
struct FSessionFixedValue
{
    const FProperty* Property = nullptr;
    int64 Value = 0;
};

/** What FSensorInterfaceUtils::ChangeSessionFixedField did. */
enum class ESessionFixedChange : uint8
{
    Applied,
    /** A value outside its field's range: nothing written. */
    OutOfRange,
    /** A running session records the sensor: nothing written. */
    InRunningSession,
};

#if WITH_EDITOR
/**
 * The editor's side of FSensorInterfaceUtils::ChangeSessionFixedField. The editor writes a field BEFORE
 * the sensor hears of it (PostEditChangeProperty), so a refused edit must be put back by hand: Begin, from
 * the sensor's PreEditChange, remembers the value a session-fixed field had; End, from its
 * PostEditChangeProperty, takes the new value through the one path and, when that refuses it (out of
 * range, or a running session records the sensor), writes the remembered value back. Without it the
 * refused value stayed in the field (2.1c follow-up, testbed 2.1d T5): a raster the session did not
 * render, read back as the sensor's at the next init.
 * Ref: UCameraShakeSourceComponent::PreEditChange / PostEditChangeProperty
 * (Engine/Source/Runtime/Engine/Private/Camera/CameraShakeSourceComponent.cpp, UE 5.8): the engine's own
 * "remember in PreEditChange, revert in PostEditChangeProperty when the edit is refused".
 * Test: RealisticSensors.SessionFixed.EditorRefusalReverts.
 */
struct REALISTICSENSORS_API FSessionFixedEditorEdit
{
    /** Remember PropertyAboutToChange's value when it is one of the sensor's session-fixed fields.
     *  @param SensorComponent        The sensor (an ISensorInterface component).
     *  @param PropertyAboutToChange  What PreEditChange(FProperty*) was given. */
    void Begin(const USceneComponent* SensorComponent, const FProperty* PropertyAboutToChange);

    /** Take an edit of a session-fixed field through ChangeSessionFixedField; put the remembered value
     *  back when it is refused. Nothing for any other property.
     *  @param SensorComponent  The sensor.
     *  @param MemberProperty   The edited member (FPropertyChangedEvent::MemberProperty).
     *  @return What ChangeSessionFixedField did (Applied for a field that is not session-fixed). */
    ESessionFixedChange End(USceneComponent* SensorComponent, const FProperty* MemberProperty);

private:
    const FProperty* Property = nullptr;
    int64 ValueBefore = 0;
};
#endif

/**
 * Who drives a sensor going by its ControlMode ALONE (FSensorInterfaceUtils::FindOwnerByMode):
 * World -> the world's USensorWorldSubsystem when the world has one; Group -> the sensor's
 * target controller. At most one is set;
 * neither for Manual, and when the owner the mode names does not exist.
 */
struct FSensorModeOwner
{
    USensorWorldSubsystem* World = nullptr;
    USensorController* Controller = nullptr;
};

/**
 * FSensorInterfaceUtils
 *
 * Static utility functions for ISensorInterface implementations.
 * Provides path building, parent hierarchy helpers, and registration utilities.
 */
class REALISTICSENSORS_API FSensorInterfaceUtils
{
public:
    // ========================================================================
    // Registration
    // ========================================================================

    /**
     * Register a sensor with appropriate controller(s) based on its ControlMode.
     * Call this from sensor's BeginPlay().
     *
     * @param SensorComponent  The sensor component (must implement ISensorInterface)
     */
    static void RegisterSensorWithControllers(USceneComponent* SensorComponent);

    /**
     * Unregister a sensor from all controllers.
     * Call this from sensor's EndPlay() or when changing ControlMode.
     *
     * @param SensorComponent  The sensor component (must implement ISensorInterface)
     */
    static void UnregisterSensorFromControllers(USceneComponent* SensorComponent);

    /**
     * Get the target SensorController for a sensor.
     * Returns explicit TargetController if set, otherwise owner's controller.
     *
     * @param Settings      Sensor's common settings (contains TargetController)
     * @param OwningActor   Actor that owns the sensor
     * @return Target controller, or nullptr if none found
     */
    static USensorController* GetTargetController(const FSensorCommonSettings& Settings, AActor* OwningActor);

    /**
     * The owner a sensor's mode names (FSensorModeOwner), for two users: FindCaptureDriver's
     * fallback and FSensorOutput::ResolveSinks (whose sink list applies).
     * NOTE: not every mode decision goes through here. Each owner's DrivesSensor,
     * RegisterSensorWithControllers and USemanticSegmentationSensor::HasTickFlush still decide
     * from the mode themselves.
     * Test: RealisticSensors.DrivenBy.Lookup (the ladder); RealisticSensors.Sinks.* (the sink lists).
     *
     * @param SensorObject  The sensor; one without the native ISensorInterface (null included)
     *                      names no owner.
     * @return World: the world's USensorWorldSubsystem; Group: GetTargetController — the sensor's
     *         explicit TargetController when set, else its owning actor's USensorController;
     *         neither for Manual or a missing owner.
     */
    static FSensorModeOwner FindOwnerByMode(const UObject* SensorObject);

    /**
     * The capture driver that drives a sensor (RS ADR-0039 decision 5), or null: a sensor asks
     * THIS for its session's frame number and per-session file claims, never the world recorder
     * directly. The rule, in order:
     *   1. the driver whose RUNNING session holds the sensor (FSensorCaptureDriver::
     *      HoldsInRunningSession) — the sensor's target controller's first, then the world
     *      subsystem's — whatever the sensor's ControlMode says by now;
     *   2. with no session holding it, the owner its mode names (FindOwnerByMode);
     *   3. null: a Manual sensor, or one whose mode names an owner that does not exist (a Group
     *      sensor with no controller).
     * Read-only: a session is begun, captured and ended by its owner alone, and a sensor
     * changes nothing in its driver. (The per-session file claim it once made here is the file
     * sink's: FFileSink::ClaimTableFile.)
     * Tests: RealisticSensors.DrivenBy.Lookup, .HeldWhileLeavingSession, .HeldWhileInitializing.
     *
     * @param SensorObject  The sensor (an ISensorInterface component).
     * @param OutOwner      When given, set to the driver's owner (null with a null result).
     * @return The driver by the rule above; null by rule 3, and for an object without the native
     *         ISensorInterface.
     */
    static const FSensorCaptureDriver* FindCaptureDriver(const UObject* SensorObject,
        const ISensorCaptureDriverOwner** OutOwner = nullptr);

    /**
     * If a RUNNING session holds the sensor (FindCaptureDriver's rule 1: its target controller's,
     * then the world subsystem's), that session closes for it now: its owner's LeaveSession
     * (FSensorCaptureDriver::LeaveSession) drains its in-flight tail and writes its final
     * session_stats. It stays registered. Nothing happens for a sensor no running session holds.
     * ISensorInterface::ShutdownSensor calls it before the sensor's teardown.
     * Tests: RealisticSensors.Lifecycle.ShutdownMidSessionDrainsTail.Controller, .World,
     * RealisticSensors.Lifecycle.DrainRunsBeforeTeardown.
     *
     * @param SensorObject  The sensor; one without the native ISensorInterface does nothing.
     */
    static void LeaveRunningSession(UObject* SensorObject);

    /**
     * Who owns landscape grass residency for the session that records a sensor the world recorder
     * builds grass around — a camera or the cube (RS ADR-0036): what each writes as
     * sensor_config.json `landscape_grass`. "engine", "deterministic", "uncovered" (a controller
     * or Manual sensor while a world session owns the grass — it gets no per-frame record), or
     * "none" (the world has no landscape grass, or there is no world subsystem).
     * NOTE: the world recorder's record is for the sensors the world recorder DRIVES — the driver
     * whose running session holds the sensor, else the one its mode names (FindCaptureDriver) —
     * not for the current mode: a sensor detached mid-session has its mode set to Manual before
     * it restates its config on leaving, and that final config is still the session's.
     * Tests: RealisticSensors.LandscapeGrass.ConfigFollowsRecordedSession,
     * .CubeConfigCarriesGrassAndProjection.
     *
     * @param SensorComponent  The sensor.
     * @return One of the four strings above; "none" also for a null sensor or one with no world.
     */
    static FString GetLandscapeGrassRecord(const USceneComponent* SensorComponent);

    /**
     * Is the sensor being recorded right now — does a RUNNING session (the world recorder's, or
     * its controller's: Capturing or Paused) HOLD it (FSensorCaptureDriver::HoldsInRunningSession)?
     * SetControlMode refuses to run then: a sensor that left a running session and came back
     * would have missed every lifecycle event in between.
     * NOTE: by the driver's recorded session set, the one FindCaptureDriver reads — not by mode
     * and registration. A member a running session does not hold (it left that session — shut
     * down under it, or registered again — was refused for its folder, or was never taken in) is recorded by
     * nothing and may change mode.
     *
     * @param SensorComponent  The sensor; null, or one without the native ISensorInterface, gives
     *                         false.
     * @param OutWhat          Set to what is recording it, for the refusal message: "a world
     *                         recording session" or "controller '<name>'"; left as it was when
     *                         false is returned.
     * @return true when a running session holds the sensor.
     */
    static bool IsInRunningSession(USceneComponent* SensorComponent, FString& OutWhat);

    /**
     * THE path for a change to a sensor's session-fixed fields (ISensorInterface::
     * GetSessionFixedRange): UCameraSensorBase::SetResolution, configure_sensor and attach_sensor's
     * config, and the editor's PostEditChangeProperty all take it. Write makes the change.
     *   - a value outside its field's range: REFUSED (OutOfRange). Write is not called.
     *   - a RUNNING session holds the sensor (IsInRunningSession): REFUSED (InRunningSession). Write
     *     is not called; OutError names the fields and what records the sensor.
     *   - not initialized: Write, nothing else (attach_sensor's config, before the first session).
     *   - initialized and Manual (its folder is its caller's, and nothing else would initialize
     *     it): ShutdownSensor, Write, InitializeSensor, in place.
     *   - initialized and any other mode: ShutdownSensor, then Write. The next session that drives
     *     it initializes it, at that session's folder.
     * Tests: RealisticSensors.SessionFixed.*, RealisticSensors.Thermal.ResizeBetweenSessionsKeepsLevels.
     *
     * @param SensorComponent  The sensor (an ISensorInterface component).
     * @param Values           The value each changed session-fixed field will take.
     * @param Write            Sets the field(s); called at most once.
     * @param OutError         Set when refused.
     * @return Applied, or why it was refused (nothing written).
     */
    static ESessionFixedChange ChangeSessionFixedField(USceneComponent* SensorComponent,
        TConstArrayView<FSessionFixedValue> Values, TFunctionRef<void()> Write, FString& OutError);

    /**
     * The fields Preset owns on the sensor (ISensorInterface::GetPresetOwnedPathsFor), as the properties
     * their paths end at: what the editor's CanEditChange and the RPC's preset check compare a property
     * against — a property, not a spelling. A path that resolves to no property is left out with an Error
     * (a typo in a sensor's list; Test: RealisticSensors.PresetLock.OwnedPaths).
     * @param SensorObject  The sensor (an ISensorInterface).
     * @param Preset        The preset that counts: the assigned one, or one a call is about to assign.
     * @return The properties, in the order of the sensor's paths (each path's segments looked up
     *         as FNames, so ignoring case); empty for a null Preset or an object without the native
     *         ISensorInterface.
     */
    static TArray<const FProperty*> GetPresetOwnedProperties(const UObject* SensorObject, const UObject* Preset);

    /** The preset assigned to the sensor now (its GetPresetProperty()'s value); null for none, and for a
     *  sensor without presets.
     *  @param SensorObject  The sensor; one without the native ISensorInterface gives null.
     *  @return The assigned preset, or null. */
    static UObject* GetAssignedPreset(const UObject* SensorObject);

    // ========================================================================
    // Path Building
    // ========================================================================

    /**
     * Resolve a user-provided output path to an absolute filesystem path.
     *
     * - Empty string returns ProjectSavedDir().
     * - Relative paths are resolved against ProjectSavedDir().
     * - Absolute paths are returned as-is (normalized).
     * (ProjectSavedDir() is replaced by SetRelativeRootOverrideForTest's root while one is set.)
     *
     * @param RawPath  User-provided path (empty, relative, or absolute)
     * @return Normalized absolute path
     */
    static FString ResolveOutputPath(const FString& RawPath);

    /** TEST HOOK: resolve empty and relative output paths against Root instead of ProjectSavedDir()
     *  (empty Root = ProjectSavedDir() again). For a test that runs content it cannot edit — a map
     *  whose Blueprint starts a session under the relative "RealisticSensors" — so that content
     *  writes under the tests' own output root, not the real one. Game thread, between captures:
     *  set it before the session starts and clear it after the session ends. Absolute paths are
     *  not redirected.
     *  @param Root  The root; empty clears the override. Off the game thread is a programming error
     *               (check). */
    static void SetRelativeRootOverrideForTest(const FString& Root);

    /**
     * THE host of a sensor: the actor its records name (FSensorOutputRecord::HostName, through
     * FRsNameRegistry::NameForWriting), whose folder its export path sits in and whose
     * name the capture drivers claim for it — one function, so the three cannot disagree. The
     * owner of the sensor AS AN ACTOR COMPONENT (every sensor is one; not every component is a
     * scene component); null for an object that is not a component or has no owning actor.
     * Test: RealisticSensors.Controller.ExportName.OneHostForRecordsAndClaims.
     *
     * @param SensorObj  The sensor.
     * @return The component's owning actor; null as above.
     */
    static AActor* GetSensorHostActor(const UObject* SensorObj);

    /**
     * Build the export path for a sensor.
     * Used by the capture drivers (FSensorCaptureDriver::AssignSensorExportPath) to assign paths
     * to sensors.
     *
     * Path structure: BasePath/HostName/SensorName/
     *
     * The caller reads the host's name (FRsNameRegistry::NameForLookup on GetSensorHostActor) and
     * records the write itself (FRsNameRegistry::NameForWriting) once the sensor is admitted, so a
     * refused sensor records nothing.
     *
     * @param BasePath         Controller/session base path
     * @param HostName         The host actor's export name; empty for no host (no host segment)
     * @param SensorName       The sensor's export name (ISensorInterface::GetSensorName)
     * @return Full path: BasePath/HostName/SensorName/ (BasePath/SensorName/ for an empty HostName)
     */
    static FString BuildSensorExportPath(
        const FString& BasePath,
        const FString& HostName,
        const FString& SensorName);

    /**
     * The sensor among Sensors (other than SensorObj) that already exports to Path, or null.
     * Only the sensors HoldsFolder accepts count — the ones whose OutputPath is the CURRENT
     * session's (another's may still name a previous session's folder: a reused session name
     * then read as a collision). Two sensors meet here only when two hosts carry one RS_Name
     * value or share an FName across sublevels. When there is one it logs an Error naming both;
     * the caller REFUSES SensorObj for its session (FSensorFolderRefusal) — folders never
     * collide. Owner names the caller in the message.
     *
     * @param Sensors      The sensors to search, in order.
     * @param SensorObj    The sensor asking; never its own holder.
     * @param Path         The folder; compared with each sensor's CommonSettings.OutputPath as a
     *                     string, ignoring case (FString ==), with no normalisation.
     * @param Owner        The caller's name, for the Error.
     * @param HoldsFolder  Whether a sensor's OutputPath is the current session's.
     * @return The first such sensor; null when there is none.
     */
    static UObject* FindExportPathHolder(
        const TArray<TScriptInterface<ISensorInterface>>& Sensors, const UObject* SensorObj,
        const FString& Path, const TCHAR* Owner,
        TFunctionRef<bool(const UObject*)> HoldsFolder);
};

namespace RS
{
    /** The clock the write retries back off against (the file sink's tables, segmentation's
     *  instance map): FPlatformTime::Seconds() plus AdvanceRetryClockForTest's offset, 0 outside tests.
     *  @return The clock, in seconds. */
    REALISTICSENSORS_API double RetryNowSeconds();

    /** TEST HOOK: move RetryNowSeconds forward by Seconds (> 0), so a test steps past a retry
     *  interval instead of sleeping through it. Game thread, like the retries it moves.
     *  NOTE: the offset only grows; it is never reset. The file sink is one per process, and the
     *  retry times it keeps (FFileSink's NextRetry_s) outlive the test that set them: winding the
     *  clock back would push a later test's retries into the future.
     *  @param Seconds  How far, in seconds; not above 0 (NaN included), or off the game thread,
     *                  is a programming error (check). */
    REALISTICSENSORS_API void AdvanceRetryClockForTest(double Seconds);
}
