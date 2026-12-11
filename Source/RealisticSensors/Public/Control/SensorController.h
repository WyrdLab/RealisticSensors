#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Core/SensorInterface.h"
#include "Core/SensorTypes.h"
#include "Core/SensorInterfaceUtils.h"   // FSensorFolderRefusal
#include "Control/SensorCaptureDriver.h"
#include "SensorController.generated.h"

/**
 * ESensorTickPolicy
 *
 * Timing policy for sensor capture. Every policy but Manual follows WORLD time through
 * FSensorCaptureCadence, the world recorder's cadence (RS ADR-0039): a tick at a world instant
 * the controller's session already captured captures nothing.
 * NOTE: the value names are a frozen RPC parameter (attach_controller's tick_policy).
 */
UENUM(BlueprintType)
enum class ESensorTickPolicy : uint8
{
    /** One capture per component tick whose world time is new (TG_PrePhysics). */
    EveryFrame      UMETA(DisplayName = "Every Frame"),
    /** At most one capture per tick; the long-run rate is <= 1/CaptureInterval of WORLD time.
     *  CaptureInterval must be finite and >= USensorWorldSubsystem::MinFixedTimestep: StartCapturing
     *  refuses anything else (an Error), and the tick captures nothing while it is invalid. The
     *  remainder past the interval is carried, one interval may stay owed, and whole intervals
     *  beyond that are skipped and counted (USensorController::GetIntervalsSkipped), as
     *  ERSRecordingMode::FixedTimestep does. */
    FixedInterval   UMETA(DisplayName = "Fixed Interval"),
    /** EveryFrame, ticked in TG_PostPhysics. */
    PostPhysics     UMETA(DisplayName = "Post Physics"),
    /** Only CaptureNow captures. */
    Manual          UMETA(DisplayName = "Manual")
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
    FOnControllerStateChanged,
    USensorController*, Controller,
    bool, bIsCapturing);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(
    FOnCaptureComplete,
    const FSensorTimingInfo&, TimingInfo);

/**
 * USensorController
 *
 * Actor-level timing controller for sensor components.
 * Sensors register themselves with this controller based on their ControlMode.
 *
 * An FSensorCaptureDriver for one actor (RS ADR-0039): the members, their folders and refusals,
 * the session, the frame counter, the cadence, one capture and the stop order are the driver's —
 * the same code the world recorder (USensorWorldSubsystem) runs. What is the controller's own:
 * which sensors it drives (Group), Paused, the tick policy and WHEN in the tick it captures (in
 * its component tick, after the engine advanced world time; the world recorder captures at tick
 * start), and its two delegates. Its session root is its resolved OutputPath, with no session
 * level: a sensor writes to <output>/<actor>/<sensor>.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API USensorController : public UActorComponent, public ISensorCaptureDriverOwner
{
    GENERATED_BODY()

public:
    USensorController();

    // ========================================================================
    // UActorComponent Interface
    // ========================================================================

    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void TickComponent(float DeltaTime, ELevelTick TickType,
        FActorComponentTickFunction* ThisTickFunction) override;

    // ========================================================================
    // Sensor Registration
    // ========================================================================

    /**
     * Register a sensor with this controller.
     * Called automatically by sensors in BeginPlay based on their ControlMode.
     * While a session runs (Capturing or Paused) a sensor this controller drives joins it: it is
     * given its folder (or refused), then initialized. On a Stopped controller nothing is
     * assigned or judged until StartCapturing. A sensor that left the running session and
     * registers again during it becomes a member OUTSIDE that session — not captured, given no
     * folder, told nothing of it — and the next session takes it (FSensorCaptureDriver::AddSensor).
     * @param Sensor  The sensor component to register; null, or one already registered, does nothing.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void RegisterSensor(TScriptInterface<ISensorInterface> Sensor);

    /**
     * Unregister a sensor from this controller.
     * Called automatically by sensors in EndPlay or when changing ControlMode.
     * A sensor the running session took in has the session closed for it first.
     * @param Sensor  The sensor component to remove; null, or one not registered, does nothing.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void UnregisterSensor(TScriptInterface<ISensorInterface> Sensor);

    //~ ========================================================================
    //~ Timing Configuration
    //~ ========================================================================

    /** When the controller captures: each new world instant (EveryFrame, PostPhysics), at most once
     *  per CaptureInterval of world time (FixedInterval), or only on CaptureNow (Manual). The tick
     *  group (pre- or post-physics) is set when capturing starts. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Controller")
    ESensorTickPolicy TickPolicy = ESensorTickPolicy::EveryFrame;

    /** FixedInterval only: seconds of WORLD time between captures (default 1/30 s). StartCapturing
     *  refuses a value that is not finite or is under 0.001 s (USensorWorldSubsystem::MinFixedTimestep). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Controller",
        meta = (EditCondition = "TickPolicy == ESensorTickPolicy::FixedInterval",
                ClampMin = "0.001"))
    float CaptureInterval = 1.0f / DefaultCaptureRateHz;

    /** The rate a controller starts at, Hz: the class default above and attach_controller's
     *  capture_rate_hz default (the schema's 30) both come from it.
     *  NOTE: CaptureInterval's default is 1 / this, the float CaptureIntervalForRate makes of it. A
     *  literal 0.033333f is not that float, so a controller attach_sensor auto-created read back
     *  30.0003 Hz and attach_controller with its name and default settings was refused
     *  controller_settings_differ. Test: RealisticSensors.Api.AttachController.AutoControllerByName. */
    static constexpr float DefaultCaptureRateHz = 30.0f;

    /** Sets CaptureInterval from a rate, clamped to [0.1, 1 / USensorWorldSubsystem::MinFixedTimestep] Hz
     *  with a Warning (NaN, zero and negative rates: 0.1 Hz), so the interval it leaves is always one
     *  StartCapturing accepts.
     *  @param RateHz  Captures per second under FixedInterval. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void SetCaptureRate(float RateHz);

    /** The CaptureInterval SetCaptureRate stores for a rate: the one conversion, for a caller that
     *  compares a requested rate with the stored one (attach_controller's same-name rule). Logs nothing.
     *  @param RateHz  The rate asked for, Hz.
     *  @return 1 / RateHz clamped to [USensorWorldSubsystem::MinFixedTimestep, 10] s; 10 s (0.1 Hz) for
     *          zero, a negative rate and NaN. */
    static float CaptureIntervalForRate(float RateHz);

    /** The FixedInterval capture rate.
     *  @return 1 / CaptureInterval, in Hz. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    float GetCaptureRate() const { return 1.0f / CaptureInterval; }

    /** Start capturing at BeginPlay. Off: nothing is captured until StartCapturing is called. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Controller")
    bool bAutoStart = true;

    /**
     * Each capture blocks until its GPU readbacks land and exports the frame in the tick that
     * captured it. For hosts that step the world, where the frame of step N must exist before
     * step N+1: without it a frame is exported a few ticks after its capture, so the last one
     * or two stay in flight until the world steps again. Costs a GPU flush on the game thread
     * per capture. (FSensorTimingInfo::bSynchronous; RS ADR-0035, amendment 2026-10-01.)
     * Covers camera sensors (thermal / segmentation companion passes included), the cube
     * sensor and the DVS sensor (its GPU generator reads that frame back on its blocking path,
     * whatever its ReadbackMode says).
     * Worst case: a required readback that never lands blocks the game thread for
     * FSensorAsyncReadback::RequiredFlushTimeoutSeconds (5 s) per readback per capture (a
     * companion 0.25 s; a cube sensor six faces, 30 s), and the frame is then DROPPED — where
     * an asynchronous capture would have delivered it late.
     * NOTE: "exports" = handed to the sinks in that tick. The file sink's writes are queued to
     * its writer threads, which need no world tick to finish; the capture does not wait for the
     * bytes to be on disk (the world's Manual `capture` does: FlushPendingExports).
     * USensorWorldSubsystem::bSynchronousCapture is the same option for a World session's
     * EveryFrame / FixedTimestep captures, with the same meaning of "exports".
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Controller")
    bool bSynchronousCapture = false;

    /** What a sensor of this controller's session does when its own pipeline falls behind (ESensorBacklogPolicy;
     *  testbed perf 3d decision 4): Wait (default: capture slows, nothing is lost) or Drop (capture keeps its rate,
     *  whole frames are dropped before they are computed and counted in session_stats `frames_dropped_by_policy`).
     *  Read at StartCapturing and fixed for the session: a change while it runs applies from the next StartCapturing
     *  (a resume from Paused continues the same session). Every sensor_config.json of the session states it
     *  (`backlog_policy`). A synchronous capture (bSynchronousCapture) never drops: it is delivered inside the call. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Controller")
    ESensorBacklogPolicy BacklogPolicy = ESensorBacklogPolicy::Wait;

    // ========================================================================
    // Output Configuration
    // ========================================================================

    /** Relative paths resolve against ProjectSavedDir. Absolute paths used as-is. The attach_controller RPC, and
     *  attach_sensor when it makes a controller, set it to a folder inside the output roots
     *  (USensorApiSubsystem::ResolveRpcOutputPath), resolved. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Controller")
    FString OutputPath = TEXT("RealisticSensors");

    /** The output folder as set.
     *  @return OutputPath, unresolved (a relative path is not yet joined to ProjectSavedDir). */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    FString GetOutputPath() const { return OutputPath; }

    /**
     * Where the output of the sensors this controller drives (Group mode) goes, by registered sink name
     * (FSensorSinkRegistry). Empty = nothing is written (legal; a Warning once per capture). See FSensorOutput for the ladder.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Controller")
    TArray<FName> Sinks = { FName(RS::FileSinkName) };

    // ========================================================================
    // Capture Control
    // ========================================================================

    /**
     * From Stopped: begin a session (FSensorCaptureDriver::BeginSession) — the frame counter and the
     * cadence restart, the sinks are told, every sensor this controller drives is given its folder
     * under the resolved OutputPath (or refused), initialized if it is not, has its own frame
     * counter set to 0 and has the session opened. From Paused: the same as ResumeCapturing.
     * Refused (an Error, the state unchanged) under FixedInterval with an invalid CaptureInterval.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void StartCapturing();

    /**
     * End the session (FSensorCaptureDriver::EndSession): every sensor it took in closes it (the
     * in-flight tail drains and exports), the queued exports are flushed, the sinks are told.
     * The sensors stay initialized — shutdown is the sensor's own EndPlay or an explicit
     * ShutdownSensor — and the next StartCapturing reuses them.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void StopCapturing();

    /** Capturing -> Paused: the session stays open, the tick captures nothing. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void PauseCapturing();

    /** Paused -> Capturing, in the same session: the frame counter and the previous capture time
     *  are kept, and the world time that passed while paused is neither owed nor a skip. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void ResumeCapturing();

    /** One capture now, whatever the cadence says, Capturing or Paused (FSensorCaptureDriver::Capture):
     *  pending late-spawn rescans are dispatched, stale metadata is written, then every sensor of
     *  the session captures. It initializes nothing. With no registered sensor it does nothing
     *  and counts no frame. REFUSED while Stopped (never started, or after StopCapturing): a
     *  Warning, no capture, no frame counted, no OnCaptureComplete — a capture belongs to a
     *  session, as the world recorder's `capture` does. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    void CaptureNow();

    /**
     * Whole-world rescan for every sensor managed by this controller. Runs the thermal tag
     * pass first (UThermalWorldSubsystem::RescanWorldForThermalTags — world-wide: the thermal
     * registry is the world's, as in USensorWorldSubsystem::RescanAllSensors), then
     * iterates the registered sensors in registration order (matches attach order),
     * calling Rescan() on each. Returns the number of sensors rescanned. Used by the
     * rescan_controller RPC. Order is
     * preserved so dependencies between sensors work correctly.
     * @return The number of registered sensors that were rescanned.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Controller")
    int32 RescanAllSensors();

    // ========================================================================
    // State Queries
    // ========================================================================

    /** Whether a session is running and not paused.
     *  @return true when GetCaptureState() is Capturing. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    bool IsCapturing() const { return GetCaptureState() == ESensorCaptureState::Capturing; }

    /** Whether a session is open but paused.
     *  @return true when GetCaptureState() is Paused. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    bool IsPaused() const { return GetCaptureState() == ESensorCaptureState::Paused; }

    /** Stopped: the driver has no session. Otherwise Capturing, or Paused (bPaused).
     *  @return Stopped, Capturing or Paused. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    ESensorCaptureState GetCaptureState() const
    {
        return !Driver.IsSessionActive() ? ESensorCaptureState::Stopped
             : bPaused                   ? ESensorCaptureState::Paused
                                         : ESensorCaptureState::Capturing;
    }

    /** Captures made in the current (or last) session — the frame number the next capture hands
     *  out. Inside OnCaptureComplete it has already moved past the completed frame.
     *  @return The frame count; 0 before the first session. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    int64 GetCurrentFrameNumber() const { return Driver.GetFrameNumber(); }

    /** FixedInterval intervals skipped (not captured, not owed) since StartCapturing: the world
     *  advanced more than two intervals in one tick.
     *  @return The number of skipped intervals. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    int64 GetIntervalsSkipped() const { return Driver.GetTimestepsSkipped(); }

    /** How many sensors are registered with this controller.
     *  @return The count, including any outside the running session and destroyed ones not yet
     *          pruned. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Controller")
    int32 GetSensorCount() const { return Driver.GetSensorCount(); }

    /** The sensors registered with this controller (its capture driver's members).
     *  @return The members, destroyed ones included until the next prune; in registration order
     *          until a capture drops a destroyed one (FSensorCaptureDriver::GetSensors). */
    const TArray<TScriptInterface<ISensorInterface>>& GetControlledSensors() const { return Driver.GetSensors(); }

    /** This controller's capture driver, read-only: only this controller begins, captures and
     *  ends its session. A sensor reaches the driver that drives it through
     *  FSensorInterfaceUtils::FindCaptureDriver, not through here.
     *  @return This controller's driver. */
    const FSensorCaptureDriver& GetCaptureDriver() const { return Driver; }

    /** This sensor's refusal in the current (or last) session, or null: a sensor this controller
     *  drives is refused for that session — not initialized or captured by it
     *  (FSensorFolderRefusal) — when another sensor of the session already holds its folder or the
     *  address a listed name-addressed sink gives it, or when ANOTHER owner's running session
     *  (another controller's, the world recorder's) holds either (FSensorExportClaims). Judged when the
     *  session begins or the sensor joins it, never again while it runs; dropped when the sensor
     *  is unregistered. Kept after the
     *  session stopped, until the next begins: the RPC replies (attach_sensor, list_sensors,
     *  find_sensor) report it only while the session runs.
     *  @param Sensor  The sensor component; null finds nothing.
     *  @return Its refusal; nullptr when it has none. */
    const FSensorFolderRefusal* FindFolderRefusal(const UObject* Sensor) const { return Driver.FindFolderRefusal(Sensor); }

    //~ ========================================================================
    //~ Delegates
    //~ ========================================================================

    /** Broadcast when capturing starts or resumes (bIsCapturing true) and when it stops or pauses
     *  (false). */
    UPROPERTY(BlueprintAssignable, Category = "Realistic Sensors|Controller")
    FOnControllerStateChanged OnStateChanged;

    /** Broadcast once per completed capture (a tick's or CaptureNow's), with its timing. In a handler
     *  GetCurrentFrameNumber already returns the next frame's number. */
    UPROPERTY(BlueprintAssignable, Category = "Realistic Sensors|Controller")
    FOnCaptureComplete OnCaptureComplete;

protected:
    /** The registered sensors (Group mode is driven), their session folders and refusals, the
     *  session's state, frame counter, previous capture time and cadence (RS ADR-0039). */
    UPROPERTY(Transient)
    FSensorCaptureDriver Driver;

    /** The session is open and the tick does not capture. Meaningful only while the driver's
     *  session is active (GetCaptureState). */
    bool bPaused = false;
    /** The driver's cadence for the tick policy as it is now (the controller's policy, RS ADR-0039
     *  decision 4): Manual while Paused or under the Manual policy, FixedStep under FixedInterval,
     *  else EveryInstant. */
    ESensorCadenceMode GetCadenceMode() const;
    /** Finite and >= USensorWorldSubsystem::MinFixedTimestep (FixedInterval's precondition). */
    bool IsCaptureIntervalValid() const;
    /** OnCaptureComplete for the capture the driver just completed (CompletedCaptureTiming), if any. */
    void BroadcastCompletedCapture();
    void UpdateTickGroup();

    // ISensorCaptureDriverOwner — which sensors this controller drives, and its extras around a capture.
    /** Group mode only. */
    virtual bool DrivesSensor(ISensorInterface& Sensor) const override;
    /** "SensorController on <owning actor>": the driver's lines say WHICH controller. */
    virtual FString GetCaptureDriverLogName() const override;
    virtual ERsNameOwner GetNameOwner() const override { return ERsNameOwner::Controller; }
    /** Its world's (USensorWorldSubsystem::GetNameLedgerShared); null outside a game world. */
    virtual TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> FindNameLedger() override;
    /** "on_request" under the Manual policy; otherwise the tick group in force:
     *  "tick_post_physics" (TG_PostPhysics) or "tick_pre_physics". */
    virtual const TCHAR* GetCapturePoint() const override;
    virtual FCadenceWords GetCadenceWords() const override
    {
        return { TEXT("CaptureInterval"), TEXT("interval"), TEXT("GetIntervalsSkipped()") };
    }
    /** False: with only members outside the session (or none) a capture counts no frame. */
    virtual bool CapturesWithoutMembers() const override { return false; }
    virtual UWorld* GetDriverWorld() const override { return GetWorld(); }
    virtual void BeforeSensorsCapture(FSensorTimingInfo& Timing) override;
    virtual void AfterSensorsCapture(const FSensorTimingInfo& Timing) override;

private:
    /** The running session closes for a sensor it holds, which stays registered
     *  (FSensorCaptureDriver::LeaveSession). Only ISensorInterface::ShutdownSensor asks, through
     *  FSensorInterfaceUtils::LeaveRunningSession.
     *  NOTE: private: a leave on its own would keep an initialized member outside the session that
     *  nothing tears down. It belongs to the shutdown (and to UnregisterSensor). */
    friend class FSensorInterfaceUtils;
    void LeaveSession(const TScriptInterface<ISensorInterface>& Sensor);

    FString GetResolvedOutputPath() const;

    /** The timing record of the capture under way, kept by AfterSensorsCapture for the
     *  OnCaptureComplete broadcast that follows the driver's Capture or Tick
     *  (BroadcastCompletedCapture). Unset: no capture completed. */
    TOptional<FSensorTimingInfo> CompletedCaptureTiming;

    /** The world session whose deterministic landscape grass this controller has already warned
     *  about (RS ADR-0036: controller captures are not covered); empty = not warned. */
    FString GrassWarnedSessionId;
};
