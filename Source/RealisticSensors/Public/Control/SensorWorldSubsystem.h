#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Core/SensorInterface.h"
#include "Core/SensorTypes.h"
#include "Core/SensorInterfaceUtils.h"   // FSensorFolderRefusal
#include "Core/LandscapeGrassTypes.h"     // ERSLandscapeGrassMode
#include "Control/SensorCaptureDriver.h"
#include "Core/RsNameLedger.h"
#include "Utilities/RsActorNames.h"      // FRsActorNames
#include "UObject/WeakInterfacePtr.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/ObjectKey.h"
#include "Control/RsWorldLabels.h"
#include "SensorWorldSubsystem.generated.h"

class USensorController;
class APropertyTrackerActor;
class ARsContextKey;
class AWeatherEnvironmentVolume;
class FRSLandscapeGrassControl;
class ULevel;
class USemanticPaletteAsset;
class UPrimitiveComponent;

/** Outcome of USensorWorldSubsystem::ClearSessionFolder. */
enum class ERSSessionFolderClear : uint8
{
    Cleared,
    NothingToClear,
    NotASessionFolder,
    ContainsLink,
    Locked,
};

/** How a World recording session captures: each new world instant, at a fixed step of world time,
 *  or only when asked. */
UENUM(BlueprintType)
enum class ERSRecordingMode : uint8
{
    /** One capture per engine tick whose world time differs from the session's last capture: none while the world is
     *  paused, except the session's first tick, which captures the instant it started at. */
    EveryFrame          UMETA(DisplayName = "Every Frame"),
    /**
     * At most one capture per engine tick; the long-run rate is <= 1/FixedTimestep
     * of WORLD time (pause stops captures, time dilation scales them, and an external
     * world clock such as Tempo's drives them). A tick that advances the world by more
     * than a step leaves at most one step owed, which the next tick at a NEW world
     * instant captures whatever its advance (an instant is never captured twice); whole
     * steps beyond that are skipped, not caught up, and counted in
     * FRecordingSession::TotalTimestepsSkipped — so the achieved rate is tick-bound.
     * FixedTimestep must be >= MinFixedTimestep and finite; StartRecording refuses
     * anything else.
     *
     * NOTE: the count includes warm-up. The first capture's one-off cost (render
     * targets, shader compiles, the first thermal solve) lands in the NEXT tick's
     * delta and is counted as skipped steps. The count is true — those steps were
     * not captured — so do not gate a run on timesteps_skipped == 0.
     */
    FixedTimestep       UMETA(DisplayName = "Fixed Timestep"),
    /** Captures only when asked: CaptureManual (the `capture` RPC), one frame per call. */
    Manual              UMETA(DisplayName = "Manual Trigger")
};

/** One sensor's outcome in a global capture. */
struct FSensorCaptureReport
{
    TWeakObjectPtr<UObject> SensorObject;   // the component implementing ISensorInterface
    bool bCaptured = false;                 // PerformCapture()'s return
    float CostMs = 0.0f;                    // game-thread wall span of PerformCapture (Manual mode: includes sync readback drain + export enqueue)
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
    FOnRecordingStateChanged,
    ERSRecordingMode, NewMode,
    const FString&, SessionPath);

/** A World recording session, as USensorWorldSubsystem::GetCurrentSession reports it: the running
 *  session, or the last one with bIsActive false after it stopped; default values before the first. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FRecordingSession
{
    GENERATED_BODY()

    /** The session's id: its local start time, YYYYMMDD_HHMMSS. Also its folder's name when the start
     *  gave no session name. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    FString SessionId;

    /** The session's folder, resolved: the start's output path (a relative one joined to
     *  ProjectSavedDir) joined with the session name (or the id). */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    FString OutputPath;

    /** World time, seconds, when the session started. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    double StartGameTime = 0.0;

    /** Local wall-clock time when the session started. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    FDateTime StartRealTime;

    /** Captures the session has run: the driver's counter, the next frame number. It counts a capture
     *  even when every sensor refused it. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    int64 TotalFramesCaptured = 0;

    /** The step the session was started with, seconds of world time. Used only in FixedTimestep mode;
     *  stored as given in the others. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    float FixedTimestep = 0.0f;

    /** FixedTimestep mode: steps of WORLD time dropped (not caught up) because one tick advanced the world by more than the step. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    int64 TotalTimestepsSkipped = 0;

    /** Files the export queue refused while the session ran — not on disk (RS ADR-0041;
     *  FSensorCaptureDriver::GetExportAccount has the fine print). Final once the session stopped. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    int64 TotalExportsSkipped = 0;

    /** Times the game thread waited for a slot in the full export queue while the session ran. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    int64 TotalExportWaits = 0;

    /** Total time of those waits, ms: what the export queue's backpressure cost the game thread. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    double TotalExportWaitMs = 0.0;

    /** The session's backlog policy, as StartRecording was given it (ESensorBacklogPolicy). */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    ESensorBacklogPolicy BacklogPolicy = ESensorBacklogPolicy::Wait;

    /** Whole frames the session's sensors dropped under its Drop backlog policy (FSensorCaptureDriver::
     *  GetFramesDroppedByBacklogPolicy): asked for, not lost. 0 under Wait. Final once the session stopped. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    int64 TotalFramesDroppedByPolicy = 0;

    /** True while the session runs; false after it stopped and before the first. */
    UPROPERTY(BlueprintReadOnly, Category = "Recording")
    bool bIsActive = false;
};

/** What USensorWorldSubsystem::StartRecordingSession is asked for: StartRecording's parameters, and what only a C++
 *  caller says. */
struct FRSStartRecordingRequest
{
    /** Capture timing (StartRecording's Mode). */
    ERSRecordingMode Mode = ERSRecordingMode::FixedTimestep;
    /** Capture interval in seconds, FixedTimestep only (StartRecording's Timestep). */
    float Timestep = 0.033f;
    /** The session folder's name; empty names it by the time (StartRecording's SessionName). */
    FString SessionName;
    /** The base output path, relative to ProjectSavedDir or absolute (StartRecording's OutputPath). */
    FString OutputPath = TEXT("RealisticSensors");
    /** StartRecording's LandscapeGrass (RS ADR-0036). */
    ERSLandscapeGrassMode LandscapeGrass = ERSLandscapeGrassMode::Engine;
    /** StartRecording's BacklogPolicy. */
    ESensorBacklogPolicy BacklogPolicy = ESensorBacklogPolicy::Wait;
    /** Delete the session folder before recording into it (StartRecording's bFresh). */
    bool bFresh = false;
    /** A start always takes over a running session (it stops it). This decides only whether the Warning "Recording
     *  already active, stopping first" is logged when it does: true (the default) logs it; the start_recording RPC
     *  sets false, as its caller asked for the takeover with `force` (without it the RPC refuses first). */
    bool bWarnOnTakeOver = true;
};

/** Why USensorWorldSubsystem::StartRecordingSession refused a start; None when it started. */
enum class ERSStartRefusal : uint8
{
    None,
    /** FixedTimestep with a step that is not finite or is below MinFixedTimestep. */
    Timestep,
    /** bFresh with a session name that is not one plain folder (IsPlainSessionFolderName). */
    SessionName,
    /** A start that deletes nothing, into a folder that exists and is not a session folder (CanMarkSessionFolder). */
    FolderNotMarkable,
    /** A start that deletes nothing (bFresh false, or an empty SessionName), into a session folder that holds a frame
     *  file (FSensorCaptureDriver::HoldsFrameFiles), an earlier recording's or the running session's own: one folder
     *  holds one recording. */
    SessionFolderInUse,
    /** bFresh, and the folder may not, or could not, be deleted: FRSStartRecordingResult::FolderClear says which
     *  (NotASessionFolder, an empty folder without the marker included; ContainsLink; Locked). */
    FreshClear,
    /** bFresh, and the export queue did not drain before the delete. */
    ExportDrainTimeout,
    /** Landscape grass could not be held (RS ADR-0036). */
    LandscapeGrass,
};

/** A running session that a start stopped: as it was just before the stop, and what its stop reported. */
struct FRSStoppedSession
{
    /** GetCurrentSession() just before the stop. */
    FRecordingSession Before;
    /** Its recording mode. */
    ERSRecordingMode Mode = ERSRecordingMode::FixedTimestep;
    /** GetBaseOutputPath() before the stop: the output path its start was given. */
    FString OutputRoot;
    /** GetLandscapeGrassRecord() before the stop. */
    FString LandscapeGrass;
    /** GetLastStopExportsFlushed() after the stop. */
    bool bExportsFlushed = true;
    /** GetCurrentSession() after the stop: its final export account. */
    FRecordingSession After;
};

/** What USensorWorldSubsystem::StartRecordingSession did. */
struct FRSStartRecordingResult
{
    /** True when the session started. */
    bool bStarted = false;
    /** Why it did not; None when it started. */
    ERSStartRefusal Refusal = ERSStartRefusal::None;
    /** For a FreshClear refusal: what the delete found -- NotASessionFolder, ContainsLink, Locked, or NothingToClear
     *  (the folder was gone when the delete before the stop came, after the dry run had found it to delete). */
    ERSSessionFolderClear FolderClear = ERSSessionFolderClear::NothingToClear;
    /** The refusal's text, as GetLastStartRefusal gives it; empty when it started. */
    FString Message;
    /** A fresh start deleted the session folder's earlier contents. Set once the delete is done, so also true on
     *  a landscape-grass refusal that came after a delete before the stop (StartRecordingSession, 5); false on
     *  every refusal before a delete, the two after the stop included (the folder is there). Also true when the
     *  delete after the stop found the folder already gone, as the RPC's cleared_existing always said. */
    bool bClearedExisting = false;
    /** The running session this start stopped, if it stopped one; set on a refusal that came after the stop too. */
    TOptional<FRSStoppedSession> Stopped;
    /** StartRecordingSession logged the refusal itself (an Error, or the timestep's Warning). False for the fresh
     *  refusals the start_recording RPC only replies (a FreshClear other than an empty folder without the marker,
     *  ExportDrainTimeout): the Blueprint door logs those (StartRecording). */
    bool bRefusalLogged = false;
};

// ============================================================================
// Actor Tracking
// ============================================================================

/**
 * Flags specifying what data to export for a tracked actor.
 * Transform is always exported. Additional flags add more data.
 * RS_Track enables All by default (all are cheap per-frame queries).
 */
UENUM(BlueprintType, Meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EActorTrackFlags : uint8
{
    Transform     = 0         UMETA(DisplayName = "Transform"),
    Velocity      = 1 << 0    UMETA(DisplayName = "Velocity"),
    BoundingBox   = 1 << 1    UMETA(DisplayName = "Bounding Box"),
    ForwardVector = 1 << 2    UMETA(DisplayName = "Forward Vector"),

    All = Velocity | BoundingBox | ForwardVector
};
ENUM_CLASS_FLAGS(EActorTrackFlags)

/** Why a part's registration ended or changed id, noted where it happens (USensorWorldSubsystem::NotePartLeaving) and
 *  written as a TrackedActors `removed` entry's `reason`. The words and the code path of each: the table at
 *  USensorWorldSubsystem::ExportActorMetadata (SensorWorldTrackedActors.cpp). */
enum class ERsPartLeft : uint8
{
    Untagged,
    Unlabeled,
    Reclassified,
    Renumbered,
    Unnumbered,
    Unregistered,
};

/**
 * What a recording's TrackedActors stream holds for one part of a tracked actor (a tracked component): what the part's
 * last written record said. USensorWorldSubsystem::ExportActorMetadata writes the part again only when it differs from
 * this, and lists it in the frame's `removed` when the part is no longer tracked under this id (the table there).
 */
struct FTrackedPartWritten
{
    /** The instance_id its last record carried: a `removed` entry lists the part under it. */
    uint32 InstanceID = 0;

    /** Its last written pose relative to its actor. */
    FTransform Relative;

    /**
     * Its last written local bounds.
     *
     * Kept apart from the pose because a RIGGED mesh changes shape without moving:
     * its relative transform is constant while the skeleton animates, so a pose-only change
     * test would freeze its box. Measured downstream on the 2026-08-05 capture — 375 of
     * 15,063 annotation rows had a 2D raster box escaping its projected 3D box, and every
     * one belonged to a rigged component (SK_ConstructionTruck01FullyRigged, Vehicle_run1's
     * ForkLift), because instance_map.json's component box is a REGISTRATION snapshot.
     */
    FBox LocalBox = FBox(ForceInit);
};

/**
 * Tracking state for a single actor.
 */
USTRUCT()
struct FTrackedActor
{
    GENERATED_BODY()

    /** The tracked actor. Weak: a destroyed actor is removed at the next TrackedActors export (and listed in that
     *  frame's `removed` when the stream wrote it), or at the session's stop when bExportActorMetadata is off. */
    UPROPERTY()
    TWeakObjectPtr<AActor> Actor;

    EActorTrackFlags Flags = EActorTrackFlags::Transform;
    FTransform PreviousTransform;
    bool bHasPreviousTransform = false;

    /**
     * The actor's last EMITTED record, serialized. An actor whose record is unchanged is
     * omitted from the frame rather than repeated — measured on a real capture, 99.19% of
     * actor records were byte-identical to the previous one (353,975 of 356,876, 317 MB).
     *
     * Compared exactly rather than against a tolerance, for two reasons: unchanged inputs
     * produce bit-identical output, so a tolerance buys nothing; and an exact payload
     * comparison automatically covers bounding_box and velocity. That second point is
     * load-bearing — bounding_box is re-queried per frame for skeletal meshes, so an actor
     * animating in place changes bounds WITHOUT its transform moving, and a transform-only
     * test would freeze a box that is genuinely changing.
     */
    FString PreviousSerialized;
    bool bHasPreviousSerialized = false;

    /** The `name` its last written record carried: a `removed` entry lists the actor, and its parts, under it. */
    FString WrittenName;

    /** The parts of it this recording's TrackedActors wrote, by component, as last written: the parts' emit history
     *  and what can leave (`removed`). Keyed by FObjectKey, which outlives the component. A recording starts with
     *  none: every start builds its FTrackedActors anew (DiscoverTaggedActors; StopRecording empties them). */
    TMap<FObjectKey, FTrackedPartWritten> WrittenParts;
};

/** The span of frames an actor was tracked for, as observed in the stream. */
USTRUCT()
struct FActorFrameRange
{
    GENERATED_BODY()

    int64 FirstFrame = -1;
    int64 LastFrame = -1;
};

/**
 * One labeled sub-component whose pose is tracked relative to its owning actor.
 *
 * Registered by the world's numbering for each mesh it gives an instance number (RS ADR-0051), by a host
 * (RegisterTrackedComponent), or by both (RS ADR-0052 decision 14). Emitted into TrackedActors only when it MOVES or
 * its id changes — see USensorWorldSubsystem::ExportActorMetadata for the delta rule; what was emitted is its actor's
 * FTrackedActor::WrittenParts.
 */
USTRUCT()
struct FTrackedComponent
{
    GENERATED_BODY()

    /** The tracked component. Weak: a destroyed component is removed when its actor's record is next
     *  exported; one whose actor is not tracked stays until it is unregistered. */
    UPROPERTY()
    TWeakObjectPtr<USceneComponent> Component;

    /** The ID a consumer decodes out of the instance raster for this component. */
    uint32 InstanceID = 0;

    /** The numbering registered it and InstanceID is its number: when the number goes, the entry goes, or goes back
     *  to the host's id when a host registered it too (RS ADR-0052 decision 14). */
    bool bForNumber = false;

    /** A host registered it (RegisterTrackedComponent): the entry is never removed by the numbering. */
    bool bByHost = false;

    /** The id the host registered it under: InstanceID while the numbering gives it no number. */
    uint32 HostInstanceID = 0;
};

/** All tracked components belonging to one actor. */
USTRUCT()
struct FTrackedComponentSet
{
    GENERATED_BODY()

    /** The actor's tracked components. Their order sets the order of the actor's `components` in
     *  TrackedActors (last first, moved ones only), and a removal reorders it: key on instance_id. */
    UPROPERTY()
    TArray<FTrackedComponent> Components;
};

/**
 * Every live actor of a world by its export name (FRsNameRegistry::NameForLookup's rule, read
 * SILENTLY: FRsActorNames::GetRsName), in two namespaces as the ledger's writers clash
 * (FRsNameLedger::WritersClash): the property trackers apart from every other actor. A world session builds it as it starts (Build:
 * ONE walk of the world's actors) and keeps it true for what appears or changes afterwards without
 * another walk: Add for a spawn
 * (USensorWorldSubsystem's session spawn handler), for the actors of a level added to the world
 * (a streaming sublevel, a World Partition cell: FWorldDelegates::LevelAddedToWorld) and for a tag
 * edit it is told of (NotifyActorMutated); Remove for a destroyed actor (its OnDestroyed) and for
 * the actors of a level removed from the world. The weak pointer is also checked, and the entry
 * dropped, when its bucket is looked up (FindOthers) — and so is an entry whose actor no longer
 * carries the name.
 * NOTE: a tag edit that tells nobody (code that edits AActor::Tags directly) is not seen: an actor
 * renamed that way INTO a name is not found under it; one renamed OUT of it is dropped at the next
 * lookup.
 * Keys compare WITHOUT case (TMap's default for FString), as folders and the name ledger's holdings do.
 * Game thread. Tests: RealisticSensors.ActorNames.SharedNotHeld.*.
 */
struct REALISTICSENSORS_API FActorExportNameIndex
{
    /** Empty, then every live actor of World under its export name. Per actor: a read of its tags,
     *  its export name and two inserts (its bucket, and the map back to its name). Test:
     *  RealisticSensors.ActorNames.SharedNotHeld.IndexCoversEveryActor (its cost:
     *  RSPerf.ActorNames.SharedNotHeld.IndexBuildCost).
     *  @param World  The world to walk; null leaves the index empty. */
    void Build(const UWorld* World);
    /** One actor under the name it has now, once (an actor indexed under another name before leaves
     *  that bucket). Returns that name.
     *  @param Actor  The actor; a null or invalid one is not indexed.
     *  @return Its export name; "" for a null or invalid actor. */
    FString Add(AActor* Actor);
    /** Drop one actor (it was destroyed, or its level left the world). Returns the name it was
     *  indexed under, "" when it was not.
     *  @param Actor  The actor to drop.
     *  @return The name it was indexed under; "" when it was not indexed. */
    FString Remove(const AActor* Actor);
    /** The live actors indexed under Name in the given namespace that still carry it, are not in
     *  Holders and are not Except, into Out. Drops the entries it passes whose actor is gone or no
     *  longer carries the name.
     *  @param Name       The export name, compared without case.
     *  @param bTrackers  True to look among the property trackers, false among every other actor.
     *  @param Holders    Actors to leave out (the name's holders).
     *  @param Except     One more actor to leave out; may be null.
     *  @param Out        The actors found are appended to it; it is not emptied first. */
    void FindOthers(const FString& Name, bool bTrackers, const TSet<TWeakObjectPtr<AActor>>& Holders,
        const AActor* Except, TArray<AActor*>& Out);
    /** Empty the index, both namespaces. */
    void Reset();
    /** Fn for every indexed actor that is still there.
     *  @param Fn  Called once per indexed actor whose weak pointer still resolves. */
    void ForEachIndexed(TFunctionRef<void(AActor*)> Fn) const;
    /** Entries over both namespaces (stale ones not yet dropped included).
     *  @return The number of bucket entries. */
    int32 Num() const;

private:
    TMap<FString, TArray<TWeakObjectPtr<AActor>>> Actors;
    TMap<FString, TArray<TWeakObjectPtr<AActor>>> Trackers;
    /** Each indexed actor's name, the way back to its bucket (Add, Remove). */
    TMap<TWeakObjectPtr<AActor>, FString> IndexedAs;
};

/** One held context key, its value and who holds it (RS ADR-0047 decision A), as
 *  USensorWorldSubsystem::GetContextEntries returns it. */
struct FRsContextEntry
{
    /** The key, spelled as it was declared. */
    FString Key;
    /** The value a frame built now writes. "" only for a key an ARsContextKey actor holds with no value
     *  to write now (its Value is "" or breaks CheckContextValue): GetContextEntries lists it, a frame
     *  writes nothing for it (ADR-0047 decision C). A key the store holds always has a value. */
    FString Value;
    /** Who holds the key: USensorWorldSubsystem::ContextStoreOwner ("store") for the store, else the
     *  holding ARsContextKey actor's AActor::GetName (what the RPC calls an actor_id). */
    FString Owner;
};

// ============================================================================
// World Subsystem
// ============================================================================

// NOTE: Config=Game so a PROJECT (or a launch) chooses where World-mode output goes without code:
// +Sinks=files / +Sinks=ros under [/Script/RealisticSensors.SensorWorldSubsystem] in DefaultGame.ini.
// Any entry REPLACES the code default, so list "files" too when adding a sink. On the COMMAND LINE
// (-ini:Game:[/Script/RealisticSensors.SensorWorldSubsystem]:...) give each entry as a -Sinks=x
// +Sinks=x pair: UE 5.8 treats a command-line '+' as a non-unique add and applies the override
// twice, so a bare +Sinks=x lists x twice and its sink gets every record twice (the thermal host
// project's tools/dds/launch_ue_ros.sh does the pair).
/**
 * USensorWorldSubsystem
 *
 * Level-wide sensor management and recording coordination.
 * Sensors register themselves with this subsystem based on their ControlMode.
 *
 * The world recorder: an FSensorCaptureDriver (the members, their folders, the session, the cadence,
 * one capture, the stop order — RS ADR-0039) plus what only a whole-level session has: the start
 * refusals, landscape grass, the session folder and its marker, tracked actors and components, frame
 * costs, the Manual `capture`, and the recording-state delegate.
 */
UCLASS(Config=Game)
class REALISTICSENSORS_API USensorWorldSubsystem : public UWorldSubsystem, public ISensorCaptureDriverOwner
{
    GENERATED_BODY()

public:
    USensorWorldSubsystem();

    // ========================================================================
    // USubsystem Interface
    // ========================================================================

    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;
    virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
    /** UWorld::EndPlay calls it after every actor's EndPlay, before Deinitialize: a running world
     *  session is stopped (so its last writes are in the report), then the world's actor-name report
     *  is handed off to FRsNameReports (HandOffNameReport) — for a caller that judges after the world
     *  is gone (render_api, after the Movie Render Queue's play world). */
    virtual void OnWorldEndPlay(UWorld& InWorld) override;

    // ========================================================================
    // Sensor Registration
    // ========================================================================

    /**
     * Join the world recorder: the sensor becomes a member of this subsystem's capture driver
     * (FSensorCaptureDriver::AddSensor — and, when it is World mode and a session runs, joins it).
     * Only that: it does NOT enter the world's sensor list (JoinWorldSensors), which only
     * FSensorInterfaceUtils::RegisterSensorWithControllers enters — what a sensor's BeginPlay and a
     * control-mode change call, for every mode. A caller that registers a sensor here directly
     * (Blueprint, C++) and wants it told about late spawns and destroyed actors registers it
     * through RegisterSensorWithControllers instead.
     * Test: RealisticSensors.Lifecycle.Dispatch.WorldSensorExactlyOnce.
     * @param Sensor  The sensor component to add; null, or one already a member, does nothing.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|World")
    void RegisterSensor(TScriptInterface<ISensorInterface> Sensor);

    /**
     * Leave the world recorder: the mirror of RegisterSensor (FSensorCaptureDriver::RemoveSensor:
     * a running session it holds is closed for it first). The world's sensor list is left by
     * FSensorInterfaceUtils::UnregisterSensorFromControllers (EndPlay, a control-mode change).
     * @param Sensor  The sensor component to remove; null, or one not a member, does nothing.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|World")
    void UnregisterSensor(TScriptInterface<ISensorInterface> Sensor);

    /** Get count of registered sensors.
     *  @return The world recorder's members, including any outside the running session and
     *          destroyed ones not yet pruned. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|World")
    int32 GetSensorCount() const { return Driver.GetSensorCount(); }

    /**
     * Enter a sensor in the world's sensor list (WorldSensors): the sensors told about late spawns,
     * tag mutations and actor destruction (RescanActor / OnActorRemoved) when their RescanPolicy is
     * Subsystem, and rescanned by rescan_world. Independent of who drives the sensor's captures:
     * every sensor that has begun play is here, World, Group and Manual alike. ONE way in:
     * FSensorInterfaceUtils::RegisterSensorWithControllers calls this, then registers the sensor
     * with its owner (RegisterSensor here, or its controller's); no owner's RegisterSensor enters
     * this list. Held weakly; a second call for the same sensor is a no-op.
     * Test: RealisticSensors.Lifecycle.Dispatch.WorldSensorExactlyOnce.
     * @param Sensor  The sensor to enter; null does nothing.
     */
    void JoinWorldSensors(TScriptInterface<ISensorInterface> Sensor);

    /** Leave the world's sensor list: FSensorInterfaceUtils::UnregisterSensorFromControllers (EndPlay,
     *  a control-mode change's unregister), the mirror of JoinWorldSensors.
     *  @param Sensor  The sensor to remove; entries of destroyed sensors are removed with it. */
    void LeaveWorldSensors(TScriptInterface<ISensorInterface> Sensor);

    /** Live sensors in the world's sensor list (destroyed ones are not counted).
     *  @return That count. */
    int32 GetWorldSensorCount() const;

    /** Sensors refused for the current (or last) session because their folder, or the address a
     *  listed name-addressed sink gives them, was taken in it or held by a controller's running session
     *  (FSensorFolderRefusal, FSensorExportClaims), in refusal order. They persist until the next StartRecording
     *  (a refused sensor that unregisters is dropped at once); the RPCs report them only while
     *  the session runs.
     *  @return The refusals, oldest first; empty when none. */
    const TArray<FSensorFolderRefusal>& GetSessionFolderRefusals() const { return Driver.GetFolderRefusals(); }

    /** This sensor's refusal in the current session, or null (it is recorded, or not driven by it).
     *  @param Sensor  The sensor component.
     *  @return Its refusal in the current (or last) session; nullptr when it has none. */
    const FSensorFolderRefusal* FindSessionFolderRefusal(const UObject* Sensor) const { return Driver.FindFolderRefusal(Sensor); }

    /** The folders and sink addresses held by the running sessions of EVERY capture driver in
     *  this world — the world recorder's and each USensorController's (FSensorExportClaims). The
     *  drivers claim and release in it (FSensorCaptureDriver::AssignSensorExportPath); nothing
     *  else writes it.
     *  @return The world's claims; never null. */
    const TSharedRef<FSensorExportClaims, ESPMode::ThreadSafe>& GetExportClaims() const { return ExportClaims; }

    /** The ledger of actor names written in this world (FRsNameLedger): every writer records through
     *  FRsNameRegistry::NameForWriting; the capture drivers note their sessions' begin and end. It
     *  lives as long as this subsystem.
     *  @return The world's ledger. */
    FRsNameLedger& GetNameLedger() { return *NameLedger; }
    /** The ledger of actor names written in this world, read-only.
     *  @return The world's ledger. */
    const FRsNameLedger& GetNameLedger() const { return *NameLedger; }
    /** The same ledger, shared: what a capture driver holds weakly to end its session in from its
     *  destructor (FSensorCaptureDriver::NamesNotedIn).
     *  @return The shared reference to the ledger; never null. */
    const TSharedRef<FRsNameLedger, ESPMode::ThreadSafe>& GetNameLedgerShared() const { return NameLedger; }

    // ========================================================================
    // Actor names: the live Warnings
    // ========================================================================

    /*
     * What a world session SAYS about actor names while it runs (owner's decisions 2026-10-13 and
     * 2026-10-14). What the outputs WROTE is the ledger's (GetNameLedger): its clash Error the moment
     * two live objects are written under one name in one namespace (FRsNameLedger::Note), and its
     * report (FRsNameReport) in the recording replies and at the world's end (OnWorldEndPlay). Kept
     * here, read from the ledger — its new-entry hook (HandleNewNameEntry) and its holdings:
     *
     *  - THE NOT-HELD WARNING: a name a RUNNING session of any owner has written (the ledger's one
     *    rule for "held", FRsNameLedger::FindHeldActors) that other live actors of the world of the
     *    holder's kind (an actor, or a property tracker: FActorExportNameIndex) carry while nothing of
     *    a running session writes it for them — a Manual sensor's host, an actor nothing exports, a
     *    tracker excluded from capture. Only the written one's records carry the name, so the data is
     *    correct; every by-name lookup (find_sensor host_name, find_actors rs_name, the plugin's own)
     *    still cannot tell them apart. A WARNING, capped at MaxNotHeldNameWarningsLogged, then ONE
     *    line. Judged only while a WORLD session runs (the actor-name index): at its start once per
     *    held name (ReportNotHeldAtStart), afterwards once per arrival — a holder joining under such a
     *    name (the hook), or a not-held actor appearing under a held one (a spawn, judged one tick
     *    after it, when its tags are read; the actors of a level added to the world; a tag edit
     *    through set_actor_tags: JudgeNotHeldArrival). Each not-held actor once per session per name.
     *    On ANY level, marked or not. Not said: the host of a sensor a running session refused for the
     *    collision (that refusal's Error says it), an actor held under another name, a tracker against
     *    an actor or the other way round (owner's decision 2026-10-19: the report's
     *    `tracker_and_actor`). Tests: RealisticSensors.ActorNames.SharedNotHeld.*.
     *  - THE ARRIVAL WARNING of a MARKED level (NoteUnnamedArrival): an actor created at runtime that
     *    the running world session writes for the first time — or whose tags are changed through
     *    NotifyActorMutated while its TrackedActors writes it — while ONE usable RS_Name tag does not
     *    name it. Once per actor per session, capped at MaxUnnamedSpawnedWarningsLogged, then ONE
     *    line. Tests: RealisticSensors.ActorNames.LateArrival.*.
     *  - THE MARKED LEVEL'S SESSION-START WARNING (AuditMarkedLevelActorNames).
     *    Tests: RealisticSensors.ActorNames.SessionStart.*.
     * Names compare without case, as folders do. Game thread.
     */

    /** Does the actor carry the RS_Track tag (compared without case)? THE test for a tracked
     *  actor: DiscoverTaggedActors and RegisterTrackedActor track by it, and the actor-name
     *  audit's "exported" scope asks it (FRsNameRegistry::MightWrite).
     *  @param Actor  The actor; may be null.
     *  @return True when one of its tags is RS_Track, compared without case; false for null. */
    static bool IsTrackTagged(const AActor* Actor);

    /** How many Warnings about an unnamed actor created at runtime are logged in one session of a
     *  marked level before the log says further ones are not logged one by one
     *  (NoteUnnamedArrival). */
    static constexpr int32 MaxUnnamedSpawnedWarningsLogged = 16;

    /** How many not-held Warnings are logged in one world session before ONE line says further ones
     *  are not logged one by one. */
    static constexpr int32 MaxNotHeldNameWarningsLogged = 16;

    /** Diagnostics and tests: the entries of the world session's actor-name index (0 with no session
     *  running), and whether its handlers (spawn, level added, level removed) are registered.
     *  @return The index's entries over both namespaces (FActorExportNameIndex::Num). */
    int32 GetNameIndexEntryCount() const { return NameIndex.Num(); }
    /** Diagnostics and tests: the name index's own destroy subscriptions (the lifecycle dispatch keeps none: it binds
     *  an actor at its destroy, ArmActorDestroyDispatch).
     *  @return The actors whose OnDestroyed the name index is subscribed to. */
    int32 GetNameIndexDestroySubscriptionCount() const { return NameIndexDestroySubscribed.Num(); }
    /** Diagnostics and tests: the said-as-not-held marks over every held name (NotHeldSaid).
     *  @return The number of (name, actor) marks, summed over every name. */
    int32 GetNotHeldSaidMarkCount() const
    {
        int32 Count = 0;
        for (const TPair<FString, TSet<FString>>& Pair : NotHeldSaid) { Count += Pair.Value.Num(); }
        return Count;
    }
    /** Diagnostics and tests: whether the world session's name handlers are registered.
     *  @return True when any of the spawn, level-added or level-removed handlers is registered. */
    bool HasSessionNameHandlers() const
    {
        return SessionActorSpawnedHandle.IsValid() || LevelAddedForNamesHandle.IsValid() || LevelRemovedForNamesHandle.IsValid();
    }

    // ========================================================================
    // Property Tracker Registration
    // ========================================================================

    /** Register a property tracker. Called automatically by trackers in BeginPlay.
     *  @param Tracker  The tracker; null, or one already registered, does nothing. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|World")
    void RegisterPropertyTracker(APropertyTrackerActor* Tracker);

    /** Unregister a property tracker. Called automatically in EndPlay.
     *  @param Tracker  The tracker; null, or one not registered, does nothing. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|World")
    void UnregisterPropertyTracker(APropertyTrackerActor* Tracker);

    /** Get count of registered property trackers.
     *  @return The number registered, excluded ones included. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|World")
    int32 GetPropertyTrackerCount() const { return RegisteredPropertyTrackers.Num(); }

    /** The `properties` key the plugin writes its own entries under in every TrackedActors frame
     *  (RS ADR-0047 decision 2): `properties.rs.context`. A property tracker whose written name equals
     *  it ignoring case is refused (FJsonObject keys ignore case, so it would replace this entry). */
    static constexpr const TCHAR* ReservedPropertiesKey = TEXT("rs");

    /** Is Name the plugin's own `properties` key, ignoring case (RS ADR-0047 decision 2)? The ONE test
     *  both the refusal at runtime (RefuseReservedTrackerName) and the name prediction
     *  (FRsNameRegistry::WillWrite, the actor-name audit's) ask of a property tracker's export name, so
     *  the audit never predicts a write the session refuses.
     *  Tests: RealisticSensors.Context.Tracker.ReservedNameRefused,
     *  RealisticSensors.Names.Predict.ReservedTrackerNameIsNotWritten.
     *  @param Name  A property tracker's export name (FRsNameRegistry::NameForLookup's, or the silent
     *               FRsActorNames::GetRsName: the same name).
     *  @return True when Name equals ReservedPropertiesKey ignoring case: such a tracker is never written. */
    static bool IsReservedPropertiesKey(const FString& Name);

    // ========================================================================
    // Context: declared scene values (RS ADR-0047)
    // ========================================================================

    /*
     * One flat map of declared string values, held until changed or removed, written into every
     * TrackedActors frame as `properties.rs.context` (`{}` when nothing is held; keys in sorted
     * order). Each key has ONE owner, the first claimant (decision A): the store (Blueprint, C++, the
     * RPC) or one ARsContextKey actor (the render route), whose Value is read at every build. The
     * values live and die with this subsystem (decision 5): they survive a stop and a start. The
     * rules are CheckContextKey, CheckContextValue and CheckContextWrite, in ONE place (render_api's
     * validate_json.py mirrors them). Game thread.
     * Tests: RealisticSensors.Context.*.
     */

    /** Longest context key, in characters (ADR-0047 "Keys and values"). */
    static constexpr int32 MaxContextKeyLength = 64;
    /** Longest context value, in characters. */
    static constexpr int32 MaxContextValueLength = 1024;
    /** FRsContextEntry::Owner of a key the store holds. */
    static constexpr const TCHAR* ContextStoreOwner = TEXT("store");

    /** The key rule: 1 to MaxContextKeyLength characters of [A-Za-z0-9_-] (`.` is refused: it would
     *  read as nesting).
     *  @param Key     The key.
     *  @param OutWhy  Set to the reason when false is returned; untouched on true.
     *  @return True when Key is a valid key. */
    static bool CheckContextKey(const FString& Key, FString& OutWhy);

    /** The value rule: 1 to MaxContextValueLength characters (Unicode code points), with no NUL character
     *  and no lone UTF-16 surrogate, which the editor cannot carry (render_api's check_context_value
     *  refuses the same). "" is not a value: every route takes it as "remove" before asking (decision C).
     *  @param Value   The value.
     *  @param OutWhy  Set to the reason when false is returned; untouched on true.
     *  @return True when Value is a valid value. */
    static bool CheckContextValue(const FString& Value, FString& OutWhy);

    /**
     * Declare a context value in the store (Blueprint, C++). "" removes the key (RemoveContextValue).
     * Refused, with ONE Error saying why and nothing changed, for a bad key or value, a key that
     * differs only in case from a held key, or a key an ARsContextKey actor holds.
     * @param Key    The key.
     * @param Value  The value; "" removes the key.
     * @return True when the value is held (or removed); false when refused.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Context")
    bool SetContextValue(const FString& Key, const FString& Value);

    /**
     * Remove a key from the store. A valid key nobody holds is nothing to remove (true). Refused, with
     * ONE Error, for a bad key, a key that differs only in case from a held key, or a key an
     * ARsContextKey actor holds.
     * @param Key  The key.
     * @return True when the key is not held by the store afterwards; false when refused.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Context")
    bool RemoveContextValue(const FString& Key);

    /** Remove every key the STORE holds; the keys ARsContextKey actors hold stay (decision A). */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Context")
    void ClearContext();

    /** The values a TrackedActors frame built now would write: the store's and the ARsContextKey
     *  actors' (an actor's "" or invalid Value is left out). Not every held key: GetContextEntries
     *  lists those.
     *  @return Key -> value. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Context")
    TMap<FString, FString> GetContext() const;

    /**
     * Declare many values at once, all or nothing (the set_context RPC): with bClearFirst the store's
     * keys are emptied first (ClearContext), then each pair is applied in order — "" removes the key.
     * Each pair is judged against the store as the pairs before it left it, so two spellings of one
     * key in one call are refused like a held one. Any refusal: nothing changes, and OutRefusals holds
     * one line per refused pair ("'<key>': <why>"). A refusal logs nothing: the caller reports. A change
     * that is applied may log decision 8's one Warning (WarnContextNotWritten: a value is held while the
     * world session runs with bExportActorMetadata off, once per session).
     * @param Values       The pairs, key then value, applied in order.
     * @param bClearFirst  True to empty the store's keys before applying Values.
     * @param OutRefusals  One entry appended per refused pair; it is not emptied first.
     * @return True when every pair was applied; false when any was refused (nothing changed).
     */
    bool SetContextValues(const TArray<TPair<FString, FString>>& Values, bool bClearFirst, TArray<FString>& OutRefusals);

    /** Every HELD key with its owner (get_context, ADR-0047 decision A), in key order by
     *  case-sensitive ordinal comparison (what Python's sorted() gives for these keys). Unlike
     *  GetContext and a TrackedActors frame, which hold only the values a frame writes, a key an
     *  ARsContextKey actor holds is listed whatever its Value: with Value "" when the actor has no value
     *  to write now — its Value is "" (every key actor's state at time 0 on the render route) or breaks
     *  CheckContextValue (ONE Error per actor, said by whichever read meets it first).
     *  Test: RealisticSensors.Context.Owner.EntriesListEveryHeldKey.
     *  @return The entries, sorted by key. */
    TArray<FRsContextEntry> GetContextEntries() const;

    /** An ARsContextKey claims its Key (its BeginPlay). Refused, with ONE Error, for a bad key, a key
     *  that differs only in case from a held key, or a key the store or another actor holds. The key
     *  is the one read now: a later edit of the actor's Key is not seen.
     *  @param KeyActor  The actor; null does nothing. One already registered: true, nothing changes.
     *  @return True when the actor holds its key. */
    bool RegisterContextKey(ARsContextKey* KeyActor);

    /** An ARsContextKey gives its key back (its EndPlay).
     *  @param KeyActor  The actor; one not registered does nothing. */
    void UnregisterContextKey(ARsContextKey* KeyActor);

    /** Decision 8 for a controller (Group) recording, which writes no TrackedActors: a capture of a
     *  controller session (FSensorCaptureDriver::Capture) while a value is held gets ONE Warning per
     *  controller session, unless a world session runs that writes TrackedActors AND has built at least
     *  one TrackedActors frame in it (bTrackedActorsFrameBuilt). A world session that has built none
     *  (Manual with no capture yet, a long FixedTimestep) carries nothing yet, so the Warning is said.
     *  Test: RealisticSensors.Context.NotWritten.ControllerSessionWarnsOnce.
     *  @param SessionKey    The controller session's key (FSensorCaptureDriver::GetSessionKey).
     *  @param OwnerLogName  Its owner's log name, for the Warning. */
    void NoteControllerCapture(uint64 SessionKey, const FString& OwnerLogName);

    // ========================================================================
    // Recording Control
    // ========================================================================

    /** Smallest FixedTimestep StartRecording accepts, in seconds. Mirrors the schema's
     *  start_recording.timestep_seconds "minimum"; a smaller step asks for more captures
     *  than any tick rate can deliver. */
    static constexpr float MinFixedTimestep = 0.001f;

    /** The directory a session named SessionName under OutputPath writes to: the ONE rule
     *  StartRecording applies (relative OutputPath resolves against ProjectSavedDir), for the folder
     *  a fresh start deletes too.
     *  @param OutputPath   The base output path; relative resolves against ProjectSavedDir.
     *  @param SessionName  The session folder's name, joined on with FPaths::Combine (one path
     *                      element only for a plain name: IsPlainSessionFolderName).
     *  @return The session directory's path; nothing is created. */
    static FString ResolveSessionOutputPath(const FString& OutputPath, const FString& SessionName);

    /** True when SessionName is one plain folder name: non-empty and exactly what
     *  FSensorExportUtils::SanitizePathName leaves unchanged — so no separators, colons or other
     *  characters Windows forbids, no spaces, no trailing '.', no all-dot name and no reserved device
     *  name (CON, NUL, COM1...). A `fresh` start deletes <root>/<SessionName>, so a name that could
     *  climb out of the root, name the root itself, or mean another folder on Windows is refused.
     *  @param SessionName  The candidate folder name.
     *  @return True when it is one plain folder name; false for an empty name. */
    static bool IsPlainSessionFolderName(const FString& SessionName);

    /** The marker SetupSessionPaths writes into every session folder. `fresh` deletes only a folder
     *  that carries it, never an arbitrary folder output_path points at; and the marker goes only into
     *  a folder that was absent before the start or already a session's (CanMarkSessionFolder). */
    static constexpr const TCHAR* SessionMarkerFileName = TEXT(".rs_session");

    /** True when Dir is a recording-session folder: it carries SessionMarkerFileName. (A `FrameCosts/`
     *  child no longer counts: that rung, for folders recorded before the marker existed, was deleted in
     *  testbed 2.3. Test: RealisticSensors.Api.StartRecording.FrameCostsAloneIsNotASession.)
     *  @param Dir  The directory to test.
     *  @return True when Dir holds the marker file. */
    static bool IsSessionFolder(const FString& Dir);

    /** True when StartRecording may make Dir a session folder (write the marker into it): Dir does not
     *  exist (the start creates it), or already is a session folder (IsSessionFolder). Any other folder is
     *  refused, empty or not (testbed 2.3; 1.5 review F11 (b); the empty one since the step 1 fix round): a
     *  marker planted there would let a later start_recording(fresh=true) delete it, and whatever another
     *  program had put in it since. StartRecordingSession asks, for every route, before a running
     *  session is stopped. Tests: RealisticSensors.Api.StartRecording.ForeignFolderNotMarked,
     *  .Fresh.RefusesAFolderThatIsNotASession.
     *  @param Dir     The session folder a start would write (ResolveSessionOutputPath).
     *  @param OutWhy  Emptied when allowed; else why not, naming Dir.
     *  @return True when the folder may be marked. */
    static bool CanMarkSessionFolder(const FString& Dir, FString& OutWhy);

    /**
     * Delete a recording-session folder for a fresh start (StartRecordingSession, bFresh).
     *   NothingToClear     Dir does not exist, or is empty (left in place; a start into an empty one is
     *                      refused, as it holds no marker: CanMarkSessionFolder).
     *   NotASessionFolder  Dir is non-empty and not IsSessionFolder — never deleted.
     *   ContainsLink       Dir is, or holds, a symlink / junction / reparse point — never deleted:
     *                      a recursive delete would follow it into whatever it points at.
     *   Locked             still present after Attempts deletes RetrySeconds apart (a file held open).
     *   Cleared            deleted (with bDryRun: WOULD be deleted, nothing touched).
     * OutDetail names the link or the reason.
     * Links are looked for before emptiness: an empty Dir that is itself a link is ContainsLink.
     * @param Dir           The session folder to delete.
     * @param bDryRun       True to only report what would happen.
     * @param OutDetail     Optional. Set to the link's path (ContainsLink) or the reason
     *                      (NotASessionFolder, Locked); left as it is for the other results.
     * @param Attempts      Delete attempts before Locked; below 1 counts as 1.
     * @param RetrySeconds  Seconds slept between attempts. After each failed attempt the session
     *                      marker is written back, so the folder stays recognisable.
     * @return The outcome, as listed above.
     */
    static ERSSessionFolderClear ClearSessionFolder(const FString& Dir, bool bDryRun = false,
                                                    FString* OutDetail = nullptr,
                                                    int32 Attempts = 5, float RetrySeconds = 0.2f);

    /**
     * Start a recording session for all registered World sensors: the Blueprint and C++ door of
     * StartRecordingSession, which every start goes through (the start_recording RPC too).
     * Creates a timestamped session folder, assigns export paths, and initializes sensors.
     * Returns false — with a Warning, and without touching an active session — when
     * Mode is FixedTimestep and Timestep is non-finite or below MinFixedTimestep; with an Error when the
     * session folder already exists and is not a session folder (CanMarkSessionFolder), or when a start
     * that deletes nothing finds a frame file in it (one folder, one recording). Every refusal
     * (LandscapeGrass's below included) comes BEFORE a running session is stopped -- except two, both
     * of a fresh start into the folder the running session writes into (or under, or over): the
     * export queue not draining after that session's stop, and that folder not being deletable after
     * it; each leaves that session stopped and none started. The next session's landscape grass is
     * begun while the running session still runs. Every refusal is logged once: an Error (the
     * timestep's is a Warning), logged here for the fresh refusals StartRecordingSession leaves unlogged
     * for the RPC to reply. A Blueprint or C++ caller's OutputPath is not confined to the output roots
     * (USensorApiSubsystem::OutputRoots confines only the start_recording RPC). StartRecordingSession
     * has the fresh start's rules.
     *
     * @param Mode          Capture timing: EveryFrame, FixedTimestep, or Manual.
     * @param Timestep            Capture interval in seconds (FixedTimestep mode only).
     * @param SessionName         Folder name for this session. Empty generates a timestamp (YYYYMMDD_HHMMSS).
     * @param OutputPath          Base output path. Relative paths resolve against ProjectSavedDir.
     *                            Absolute paths are used as-is. Session folder is created beneath this.
     * @param LandscapeGrass      Who owns landscape grass residency for the session (RS ADR-0036):
     *                            Engine (default, the engine's view-driven residency) or Deterministic
     *                            (RS builds it around the session's sensors before every capture).
     *                            Deterministic is REFUSED — before any running session is stopped —
     *                            (false, GetLastStartRefusal says why) when a grass cvar it must hold
     *                            was set above SetByCode, a write to one does not land, or another
     *                            world holds them; on a world without landscape grass it is a no-op
     *                            and the session records "none". Over a running deterministic session
     *                            the hold is handed over unbroken.
     * @param BacklogPolicy       What a sensor of the session does when its own pipeline falls behind
     *                            (ESensorBacklogPolicy; testbed perf 3d decision 4): Wait (default: capture
     *                            slows, nothing is lost) or Drop (capture keeps its rate, whole frames are
     *                            dropped before they are computed and counted). Fixed for the session: the
     *                            driver hands it to every session sensor as the session begins, and a change
     *                            applies from the next session. Every sensor_config.json states it.
     * @param bFresh              True to delete the session folder before recording into it, so the session
     *                            starts in an empty folder; only a folder that carries the session marker and
     *                            holds no link is deleted, and a start that may not delete it is refused
     *                            (StartRecordingSession). False (the default, on purpose: a used folder is
     *                            replaced only when the caller asks) records into a folder that holds no frame
     *                            file and REFUSES one that holds a frame file (an earlier recording's, or the
     *                            running session's own), before a running session is touched. With an empty SessionName the folder is a new one
     *                            named by the time: nothing to delete (a time-named folder that already holds
     *                            frames, two starts in one second, is refused all the same). The placed
     *                            BP_SensorWorldSubsystem sets it true (test
     *                            RealisticSensors.Api.StartRecording.PlacedBlueprintAsksForFresh).
     * @return true when the session started; false when it was refused (GetLastStartRefusal says why).
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Recording")
    bool StartRecording(
        ERSRecordingMode Mode = ERSRecordingMode::FixedTimestep,
        float Timestep = 0.033f,
        const FString& SessionName = TEXT(""),
        const FString& OutputPath = TEXT("RealisticSensors"),
        ERSLandscapeGrassMode LandscapeGrass = ERSLandscapeGrassMode::Engine,
        ESensorBacklogPolicy BacklogPolicy = ESensorBacklogPolicy::Wait,
        bool bFresh = false);

    /**
     * Start a recording session: the ONE start, which StartRecording (Blueprint and C++) and the start_recording
     * RPC both call. Every folder decision of a start is made here. Every refusal comes before a running session
     * is stopped except the two of step 7 (a fresh start into the folder that session writes into, under or over:
     * the queue does not drain after its stop, or the folder cannot be deleted after it), which leave that session
     * stopped and none started. In this order (each says why in the result and in GetLastStartRefusal; nothing is
     * touched unless said):
     *   1. the timestep (a Warning), then, with bFresh, a session name that is not one plain folder (an Error);
     *   2. the folder. A start that deletes nothing (bFresh false, or an empty SessionName, which names a new
     *      folder by the time) is refused, with an Error, for a folder that exists without the session marker
     *      (CanMarkSessionFolder), and then for a session folder that holds a frame file at any depth
     *      (FSensorCaptureDriver::HoldsFrameFiles; SessionFolderInUse: one folder, one recording; the message names
     *      the folder and the ways out). The plugin never picks another folder. A fresh start is fenced: it deletes
     *      only a folder that carries the marker and holds no link (ClearSessionFolder), and refuses one that is not such a folder (an empty one without the
     *      marker with an Error; the others with no log line: the RPC replies them);
     *   3. a landscape-grass hold another holder or a higher priority refuses (CanBegin; an Error);
     *   4. a fresh start that will delete: the export queue must drain (5 s), then the folder is deleted, here,
     *      BEFORE a running session is stopped -- unless that session writes into, under or over the folder;
     *   5. the next session's landscape grass is begun while the running session still runs; a write that does
     *      not land is refused here (an Error) and the running session runs on, but a delete in 4 has happened;
     *   6. a running session is stopped (the Warning when bWarnOnTakeOver) and recorded in the result;
     *   7. when it wrote into, under or over the folder: the queue must drain, then the folder is deleted; a
     *      refusal here leaves that session stopped and none started.
     * @param Request  What to start (FRSStartRecordingRequest).
     * @return What happened: started or why not, whether a folder was deleted, and the session it stopped.
     */
    FRSStartRecordingResult StartRecordingSession(const FRSStartRecordingRequest& Request);

    /** Why the most recent StartRecording returned false (empty after a success).
     *  @return The refusal message; empty after a success or before any start. */
    const FString& GetLastStartRefusal() const { return LastStartRefusal; }

    /** The landscape-grass record of the current session (ADR-0036): "engine", "deterministic", or
     *  "none" (the world has no landscape grass). "engine" when no session is active. Written into
     *  every camera sensor's sensor_config.json and echoed by start_recording.
     *  @return "engine", "deterministic" or "none", as above. */
    FString GetLandscapeGrassRecord() const;

    /** True while a session owns landscape grass (deterministic on a world with landscape grass).
     *  @return True only while a world session is active and its grass control owns the grass. */
    bool IsLandscapeGrassOwned() const;

    /** The record one sensor's sensor_config.json carries (ADR-0036): "none" whenever the world has no
     *  landscape grass (whatever the sensor or the session — so a grass-free world writes the same bytes
     *  in either mode); else the session's record for a World sensor; else, for a
     *  controller (Group) or Manual sensor, "uncovered" while a world session owns the grass and
     *  "engine" otherwise.
     *  @param bWorldSessionSensor  True for a sensor of the world session (World mode).
     *  @return "none", "engine", "deterministic" or "uncovered", as above. */
    FString GetLandscapeGrassRecordFor(bool bWorldSessionSensor) const;

    /** Stop the active recording session. Shuts down World sensors and flushes exports. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Recording")
    void StopRecording();

    /** Whether the last StopRecording's export flush drained the queue in time (false: some of
     *  that session's files, its drained tail included, may not be on disk yet). The
     *  stop_recording RPC replies with it as `exports_flushed`, like `capture` does.
     *  @return True when the last stop's flush drained the queue; true before any stop. */
    bool GetLastStopExportsFlushed() const { return bLastStopExportsFlushed; }

    /** True if a recording session is currently active.
     *  @return true from StartRecording until StopRecording. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Recording")
    bool IsRecording() const { return Driver.IsSessionActive(); }

    /** Get the current recording session state (session ID, path, frame count, etc.): the capture
     *  driver's session plus this subsystem's own start times and timestep. After a stop it keeps
     *  the stopped session's values with bIsActive false.
     *  @return The session record; default values before the first session. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Recording")
    FRecordingSession GetCurrentSession() const;

    /** Get the recording mode set by the most recent StartRecording call.
     *  @return EveryFrame, FixedTimestep or Manual. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Recording")
    ERSRecordingMode GetRecordingMode() const { return RecordingMode; }

    // ========================================================================
    // Lifecycle / Rescan Dispatch
    // ========================================================================

    /**
     * Whole-world rescan. Runs the thermal tag pass (UThermalWorldSubsystem::
     * RescanWorldForThermalTags), then calls Rescan() once on every sensor in the lifecycle
     * list (JoinWorldSensors) — every sensor that has begun play, Group and Manual
     * ones included — regardless of RescanPolicy: this is an explicit request. Each sensor
     * walks the world and reconciles its per-actor state. Returns the number of sensors
     * rescanned. Used by the rescan_world RPC.
     * @return The number of sensors rescanned.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Lifecycle")
    int32 RescanAllSensors();

    /**
     * Notification that an actor's authoring state mutated externally (e.g.,
     * the `set_actor_tags` RPC or the `rescan_actor` manual hook). Two-phase:
     * (1) walks tags and synthesises / updates `UThermalObjectComponent` /
     * `UThermalOccluderComponent` so the registry reflects the new tag state,
     * then (2) dispatches `RescanActor` to every sensor with
     * `RescanPolicy == Subsystem`, whichever mode drives its captures.
     *
     * Internal callers that *already own the registry update* (e.g.,
     * `UThermalWorldSubsystem::RegisterThermalObject` reacting to a component
     * lifecycle event) should use `DispatchActorRescan` instead to skip the
     * tag-synth phase — running it from inside an Unregister could resurrect
     * the component we just removed.
     * @param Actor  The actor whose tags changed; null does nothing.
     */
    void NotifyActorMutated(AActor* Actor);

    /**
     * Pure dispatch primitive: call `RescanActor(Actor)` on every sensor in the
     * world's sensor list (JoinWorldSensors) with `RescanPolicy == Subsystem`.
     * No tag-synth, no registry side effects.
     * Use this when the registry is already in sync (e.g., a thermal
     * component just registered/unregistered) and you only need sensors to
     * refresh their per-actor caches.
     * Also offers the actor to actor tracking (RegisterTrackedActor), which takes in an RS_Track
     * actor that is new to a running session.
     * @param Actor  The actor to rescan; null does nothing.
     */
    void DispatchActorRescan(AActor* Actor);

    /**
     * Dispatch the late-spawn rescans still pending NOW (RescanActor for every actor spawned since
     * the last dispatch), instead of at the next world tick start. The world tick runs it first
     * thing; FSensorCaptureDriver::Capture runs it before every capture of every owner — a
     * USensorController's, later in the tick, and the world's `capture` between ticks — so a
     * capture in the tick an actor spawned sees it labelled. The thermal tags of what came late are read first
     * (UThermalWorldSubsystem::ReadLateActorTags). Nothing pending: returns at once.
     * Drains the queue once. New entries added during dispatch (e.g. a sensor's RescanActor
     * spawning more actors) are picked up by the next call, not this one — avoids unbounded recursion.
     */
    void DispatchPendingRescans();

    // ========================================================================
    // Capture Control
    // ========================================================================

    /**
     * Perform one synchronous global capture for a Manual-mode session and wait for its files.
     * Fails (returns false, OutError set) when no session is active, the session is not Manual, or
     * a capture is already in progress (asked for from inside a capture: a sensor's or a sink's
     * callback) — nothing is captured then and OutFrame is not written.
     * Test: RealisticSensors.WorldSubsystem.CaptureManual.NestedCaptureRefused.
     * OutFrame is the frame number every sensor received. OutExportsFlushed is false if the export
     * queue did not drain within 5 s. OutFlushMs is the wall-ms spent in that flush wait.
     * Reached over RPC as `capture`.
     * @param OutFrame           The frame number every sensor received; written only on success.
     * @param OutReport          One entry appended per session sensor the capture asked (whether
     *                           its PerformCapture returned true, and its game-thread cost); it is
     *                           not emptied first.
     * @param OutExportsFlushed  Written only on success: false when the export queue did not drain
     *                           within 5 s.
     * @param OutFlushMs         Written only on success: wall-clock ms spent in that flush wait.
     * @param OutError           The reason, set on failure; left as it is on success.
     * @return True when the frame was captured; false as above, or when the subsystem has no world.
     */
    bool CaptureManual(int64& OutFrame, TArray<FSensorCaptureReport>& OutReport,
        bool& OutExportsFlushed, double& OutFlushMs, FString& OutError);

    /**
     * Thermal solve wall-ms consumed by the most recent in-session global capture — what
     * that capture's FrameCosts entry recorded. Every world capture (AfterSensorsCapture) consumes the
     * accumulator (ConsumeSolveWallMs self-zeroes), and this getter re-exposes
     * what that consume took. StartRecording consumes what accumulated before the session
     * (logged, not booked), so frame 0's value is frame 0's own solve.
     * @return Wall-clock milliseconds; 0 before the first such capture.
     */
    double GetLastCaptureSolveMs() const { return LastCaptureSolveMs; }

    // ========================================================================
    // Output Configuration
    // ========================================================================

    /** Get the base output path set by the most recent StartRecording call (unresolved).
     *  @return That path, as passed to StartRecording. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Recording")
    FString GetBaseOutputPath() const { return BaseOutputPath; }

    /**
     * Where recorded output goes, by registered sink name (FSensorSinkRegistry): every
     * World sensor's records and the session's own (FrameCosts,
     * TrackedActors). Default: the file sink — the session tree on disk. Set it before
     * StartRecording; the session's sinks are told it opened and closed. Empty = nothing is
     * written (legal; a Warning once per session). An unknown name is an Error once and skipped.
     * (Set at world level for M1/M2.) `Config`: a project or launch
     * may set the start list (see the UCLASS note); runtime writes are unchanged.
     */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Recording")
    TArray<FName> Sinks = GetCodeDefaultSinks();

    /** Sinks' CODE default, before any Config: the CDO (GetDefault) carries whatever the project's
     *  ini set, so a test of the default reads this.
     *  @return The file sink's name alone. */
    static TArray<FName> GetCodeDefaultSinks() { return { FName(RS::FileSinkName) }; }

    /**
     * EveryFrame / FixedTimestep sessions: each capture blocks until its GPU readbacks land and
     * exports the frame in the tick that captured it — what a Manual session's `capture` always
     * does, and what USensorController::bSynchronousCapture does for a controller (its doc lists
     * the sensors covered, the DVS exception and the worst-case block; all apply here). For a
     * host that steps the world, where the frame of step N must exist before step N+1: without
     * it a frame is exported a few ticks after its capture, so the last one or two stay in
     * flight until the world steps again. Costs a GPU flush on the game thread per capture.
     * (FSensorTimingInfo::bSynchronous; RS ADR-0035, amendment 2026-10-01.)
     * NOTE: "exports" = handed to the sinks in that tick, as the controller's option. The file
     * sink's writes are queued to its writer threads, which need no world tick to finish; an
     * automatic capture does NOT wait for the bytes to be on disk. Only the Manual `capture`
     * does (CaptureManual: FlushPendingExports) — it has a reply that promises the files, a
     * tick's capture has none, and that wait can block the game thread up to 5 s per tick.
     * StopRecording flushes the queue either way.
     * No effect on a Manual session (always synchronous). Read at each capture, so it may be
     * set before or during a session. `Config`: a project or launch sets it like Sinks —
     * bSynchronousCapture=True under [/Script/RealisticSensors.SensorWorldSubsystem] in
     * DefaultGame.ini. There is deliberately no RPC parameter for it.
     */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Recording")
    bool bSynchronousCapture = false;

    // ========================================================================
    // Labels (RS ADR-0051): one data asset and one tag prefix per world
    // ========================================================================

    /**
     * The data asset (a USemanticPaletteAsset) every sensor of this world that reads labels uses: its classes'
     * names, numbers, colours and thermal values. A sensor's own palette setting no longer chooses it (RS ADR-0051).
     * Default: the CARLA palette in the plugin's content (RS::Labels::DefaultPalettePath). An empty path means no
     * asset: a number in a tag still labels, a class name does not resolve. `Config`, like Sinks: a project or a
     * launch sets it under [/Script/RealisticSensors.SensorWorldSubsystem] in DefaultGame.ini
     * (LabelPalette=/Game/MyPalette.MyPalette). At runtime it changes only through SetLabelDefinition, which refuses
     * while a sensor that reads labels is alive, so it is read-only to Blueprint. A path that is NOT empty and does not
     * load (a typing error, an asset left out of a package's cook) is one Error per world, and every sensor that reads
     * the class list is refused at its start while it does not load (JudgeLabelDefinition).
     */
    UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Labels")
    FSoftObjectPath LabelPalette = FSoftObjectPath(RS::Labels::DefaultPalettePath);

    /**
     * The tag prefix every sensor of this world that reads labels reads: "RS_Seg=" by default (tag "RS_Seg=Car" or
     * "RS_Seg=14"; FSensorExportUtils::ParseRsTag's rule: '=' or ':' separates, the key ignores case, the trailing
     * separator here is optional). Set like LabelPalette (LabelTagPrefix=... under the same section), or by
     * SetLabelDefinition. RS ADR-0051.
     */
    UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Labels")
    FString LabelTagPrefix = RS::Labels::DefaultTagPrefix;

    /**
     * A capture with instances draws twice from the start (RS ADR-0052), not only once a number above 255 is handed
     * out. Read when the world begins numbering: at its first instance reader, and again at each quiet session start
     * (NumberInstancesAgainAtSessionStart, RS ADR-0052 decision 12); a change in between does nothing until then. `Config`,
     * like LabelPalette (bStartInstancesInTwoDraws=True under the same section). No RPC sets it.
     */
    UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Labels")
    bool bStartInstancesInTwoDraws = false;

    /**
     * At a recording's first frame, a sensor that cuts the camera on every render (segmentation, thermal) blocks the
     * game thread until the engine has built every missing shader of every material the world's primitives use (and of
     * every loaded UI and post-process material and decal component in the process), so that frame is not drawn with
     * the engine's default material (RS ADR-0053). A wait also waits for textures still being built (the engine's
     * shader wait finishes them first in an editor build). Off: the sensor logs that the wait is off, asks the engine
     * once and does not wait, and logs one Warning when that ask found a material shader map being built or jobs
     * remain to be built after it. Either way, maps nothing is building (a material that does not compile) are not
     * waited for and are named in a Warning of their own (RS ADR-0053, decision 11). Read at each such
     * sensor's first capture of a recording. Editor builds only: a packaged game builds no shader at run time and never
     * reads it. `Config`, like LabelPalette (bWaitForShadersAtRecordingStart=False under the same section). No RPC sets
     * it, and no output file records it.
     */
    UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Recording")
    bool bWaitForShadersAtRecordingStart = true;

    /** The world's data asset (LabelPalette), loaded. The loaded asset is held by this subsystem from the first call
     *  on, so it stays loaded while the world lives. A path that does not load is tried again at each call and said in
     *  one Error per world and path.
     *  @return The asset LabelPalette names; null when the path is empty or names no USemanticPaletteAsset. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Labels")
    USemanticPaletteAsset* GetLabelPalette() const;

    /** Is the world's class list named and not loaded (LabelPalette not empty, GetLabelPalette null)? While it is, every
     *  sensor that reads the list is refused (JudgeLabelDefinition). An empty path is no list, and gives false.
     *  @return true when LabelPalette names a path that does not load as a USemanticPaletteAsset. */
    bool IsLabelPaletteMissing() const;

    /** The world's label tag prefix (LabelTagPrefix), as stored.
     *  @return LabelTagPrefix. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Labels")
    FString GetLabelTagPrefix() const { return LabelTagPrefix; }

    /**
     * Set the world's data asset and label tag prefix together (RS ADR-0051). Refused, changing nothing, while a
     * sensor that reads labels is alive (HasLabelReader), and when the prefix has no key (empty, or only a separator).
     * @param Palette     The data asset; null means none (numbers in tags still label, names do not).
     * @param TagPrefix   The label tag prefix ("RS_Seg=", "MyLabel:").
     * @param OutRefusal  Why it was refused; emptied when it was accepted.
     * @return true when both were set; false when refused.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Labels")
    bool SetLabelDefinition(USemanticPaletteAsset* Palette, const FString& TagPrefix, FString& OutRefusal);

    /** The data asset of Context's world: its USensorWorldSubsystem's (GetLabelPalette); for a world with none (an
     *  editor world, not a game world), the one a world of this project would start with (the class default, which
     *  carries the project's ini).
     *  @param Context  Any object of the world; null reads the class default.
     *  @return The asset; null when the path is empty or does not load. */
    static USemanticPaletteAsset* ResolveLabelPalette(const UObject* Context);

    /** The label tag prefix of Context's world, as ResolveLabelPalette chooses the world.
     *  @param Context  Any object of the world; null reads the class default.
     *  @return The prefix as stored. */
    static FString ResolveLabelTagPrefix(const UObject* Context);

    // ------------------------------------------------------------------------
    // The world labels (RS ADR-0051): the readers, the per-mesh records, the restore
    // ------------------------------------------------------------------------

    /**
     * A started sensor that reads labels joins the world's readers, FIRST in its InitializeSensor, before it writes
     * anything. Refused, with one Error and nothing recorded, when the world's class list is named and does not load,
     * or the sensor asks for another data asset or tag prefix than the world's (JudgeLabelDefinition). The first
     * reader makes the world label every mesh from its tags (RelabelWorld); a later segmentation reader makes it walk
     * them again. A sensor that is a reader already is granted as it is.
     * @param Sensor        The sensor; null is granted and records nothing.
     * @param Use           What it reads labels for.
     * @param AskedPalette  The sensor's own data asset setting; null means the world's.
     * @param AskedPrefix   The sensor's own tag prefix setting; empty means the world's.
     * @param OutRefusal    The refusal's text (also logged as an Error); emptied when granted.
     * @return true when granted; false when refused.
     */
    bool AddLabelReader(const UObject* Sensor, ERsLabelReaderUse Use, const USemanticPaletteAsset* AskedPalette,
        const FString& AskedPrefix, FString& OutRefusal);

    /** A reader leaves (its TeardownSensor, however it leaves). When it was the last, every mesh the world touched gets
     *  its own stencil and custom depth switch back (RS ADR-0051 decision 6). One that is no reader changes nothing.
     *  @param Sensor  The sensor. */
    void RemoveLabelReader(const UObject* Sensor);

    /** Would the world accept this sensor's own data asset and prefix (empty or null: the world's; equal to the
     *  world's: accepted)? Refused too while the world's class list is named and does not load (an empty path is no
     *  list, and accepted). Logs nothing of its own (the first ask of a list that does not load logs the world's one
     *  Error, GetLabelPalette); AddLabelReader logs its refusal. A sensor that reads labels without being a reader
     *  (thermal in material mode) asks this at its start.
     *  @param Sensor        The sensor, named in the refusal.
     *  @param AskedPalette  Its data asset setting.
     *  @param AskedPrefix   Its tag prefix setting.
     *  @param OutRefusal    The refusal's text when refused; untouched otherwise.
     *  @return true when accepted. */
    bool JudgeLabelDefinition(const UObject* Sensor, const USemanticPaletteAsset* AskedPalette, const FString& AskedPrefix,
        FString& OutRefusal) const;

    /** Is Sensor one of the world's label readers?
     *  @param Sensor  The sensor; null gives false.
     *  @return true from its granted AddLabelReader to its RemoveLabelReader. */
    bool IsLabelReader(const UObject* Sensor) const;

    /** A started sensor that built something of its own from the world's data asset without reading labels (thermal in
     *  material mode: its class materials) says so at its start; SetLabelDefinition is refused while one lives, as
     *  while a reader does (RS ADR-0051). Its leave (RemoveLabelDefinitionUser) lifts that.
     *  @param Sensor  The sensor. */
    void AddLabelDefinitionUser(const UObject* Sensor);

    /** A sensor that said AddLabelDefinitionUser leaves (its teardown); one that never did changes nothing.
     *  @param Sensor  The sensor. */
    void RemoveLabelDefinitionUser(const UObject* Sensor);

    /** Is any reader alive (so the world labels)?
     *  @return true when a reader that is not destroyed is listed. */
    bool HasLabelReader() const;

    /** A reader asks the world to label every mesh from its tags again (a segmentation sensor's Rescan or
     *  AutoLabelActorsFromTags). Honoured only for a reader, and once per rescan_world (RescanAllSensors labels
     *  first); a sensor that is not one changes nothing (said at Verbose).
     *  @param Requester  The asking sensor. */
    void RequestRelabelWorld(const UObject* Requester);

    /** A reader asks the world to label Actor from its tags again (a segmentation sensor's direct RescanActor or
     *  RegisterInstanceActor). Honoured only for a reader, and not for the actor DispatchActorRescan has just labelled.
     *  @param Actor      The actor.
     *  @param Requester  The asking sensor. */
    void RequestRelabelActor(AActor* Actor, const UObject* Requester);

    /** The world's record of a mesh: what it labelled it with, and its originals.
     *  @param Mesh  The mesh component.
     *  @return The record; null for a mesh the world has not touched since its first reader came. */
    const FRsMeshLabel* FindMeshLabel(const UMeshComponent* Mesh) const;

    /** A count that moves whenever a mesh's class in the world's records may have changed, or a number not a class
     *  changed hands (thermal's private number, an instance number: handed out, given back, numbered again,
     *  an actor with one destroyed), so whatever is built from the tables is built again: a relabel that changed one,
     *  a tag edit RS is told of while no reader lives (nothing is labelled then, but a tag reader that is no reader
     *  must read again), the first reader's start, the last reader's leave, SetLabelDefinition. A sensor that keeps
     *  classes of its own (thermal in material mode) asks FindRelabelledSince whose to drop when it moves.
     *  @return The count; equal counts mean no class changed in between. */
    uint32 GetLabelGeneration() const { return LabelGeneration; }

    /** The actors a mesh of which may have changed its class since a generation, so that whoever keeps something per actor
     *  looks at those alone. A number that changed hands moves the generation and names no actor.
     *  @param Generation  The label generation the asker last looked at (GetLabelGeneration).
     *  @param OutActors   The actors are added to it; one may be gone by now.
     *  @return False when any mesh's class may have changed since (the first reader's start, the last reader's leave,
     *          SetLabelDefinition), or when so much changed that it is no longer listed: OutActors is left as it was. */
    bool FindRelabelledSince(uint32 Generation, TSet<TObjectKey<AActor>>& OutActors) const;

    /** The world's tables (RS ADR-0051): what each stencil value stands for now. Built from the records the first time
     *  they are asked for after the label generation moved, never per frame; a segmentation frame copies them at its
     *  capture, so it decodes with what each value stood for when it was drawn.
     *  @return The tables, valid until the labels next change. */
    const FRsLabelTables& GetLabelTables() const;

    /** A mesh's class, from the world's record (labels come only from tags, RS ADR-0051 decision 3).
     *  @param Mesh  The mesh component.
     *  @return Its class; 0 when the world gave it none (no record, no tag, or a tag of class 0). */
    uint8 ClassOfMesh(const UMeshComponent* Mesh) const;

    /** A mesh's class, whether or not anybody labels: ClassOfMesh while the world has a record of it, else what its tags say
     *  now (ResolveTagClass). Writes nothing and makes no record.
     *  @param Mesh  The mesh component.
     *  @return Its class; 0 when no tag gives it one. */
    uint8 ClassOfMeshNow(const UMeshComponent* Mesh) const;

    /** A mesh's part class, from the world's record (RS ADR-0052): its own tag's class, read under an actor tag too;
     *  its actor's when it has none. Equal to ClassOfMesh without an actor tag.
     *  @param Mesh  The mesh component.
     *  @return Its part class; 0 when the world gave the mesh no class. */
    uint8 PartClassOf(const UMeshComponent* Mesh) const;

    /** The class of a mesh's owner, from the world's record (RS ADR-0052): its actor's label tag's class.
     *  @param Mesh        The mesh component.
     *  @param OutClassID  The owner's class; untouched when the result is false.
     *  @return true when the world gave the mesh a class and its actor carries a label tag. */
    bool OwnerClassOf(const UMeshComponent* Mesh, uint8& OutClassID) const;

    /** The class Actor's tags give Mesh with the world's asset and prefix, computed now: the actor's tag, else the
     *  mesh's own. Writes nothing and makes no record (thermal in material mode, which is no reader).
     *  @param Actor  The mesh's actor.
     *  @param Mesh   The mesh component; null for a component that is no mesh (a terrain's), which takes the actor's
     *                tag alone.
     *  @return The class; 0 when no tag gives one (or a tag resolves to no class). */
    int32 ResolveTagClass(const AActor* Actor, const UMeshComponent* Mesh) const;

    /** The meshes of Actor that a tag labels now, in GetComponents order (a segmentation sensor's registration).
     *  @param Actor  The actor.
     *  @param Out    Appended to. */
    void TagLabelledMeshes(const AActor* Actor, TArray<UMeshComponent*>& Out) const;

    /** Every class the world labels a mesh with now, each once, with an actor that carries it (a segmentation
     *  sensor's unlisted-class Warning at its start).
     *  @param Out  Appended to: (class, actor). */
    void CollectLabelledClasses(TArray<TPair<uint8, const AActor*>>& Out) const;

    /**
     * A started thermal sensor in stencil mode asks for a private number for a mesh with a per-actor thermal override
     * (RS ADR-0051). Every such mesh takes one, labelled or not (ADR-0051, commit 5). The world hands it out
     * from 255 down, skipping 0, the data asset's classes and every number at rest or handed out, writes it as what
     * rests in the mesh's stencil with custom depth on, and the tables
     * read it as the mesh's class (0 for an unlabelled mesh). A mesh that has one already keeps it,
     * and the sensor joins its holders.
     * @param Mesh     The mesh component.
     * @param Thermal  The thermal sensor; one that is not a started label reader gets none.
     * @return The private number; 0 when none could be handed out (an Error said so) or Thermal is no reader.
     */
    uint8 AcquirePrivateStencil(UMeshComponent* Mesh, const UObject* Thermal);

    /** A thermal sensor gives back the private numbers it asked for: of one actor's meshes (its rescan, the actor's
     *  removal) or of all (its teardown). A number its last holder gives back goes: the tables read it as itself again
     *  and the mesh rests on its class (or its own values).
     *  @param Actor    The actor whose meshes' numbers go; null for every mesh.
     *  @param Thermal  The thermal sensor. */
    void ReleasePrivateStencils(const AActor* Actor, const UObject* Thermal);

    /**
     * A started segmentation sensor with instance output asks for the world's instance numbers (its
     * AssignInstanceIDs; RS ADR-0051). The world numbers each labelled mesh once: the number in its own record of the mesh
     * (InstanceIDOfMesh), and the mesh registered as a tracked component under that number. A relabelled actor (RelabelActor,
     * RelabelWorld) keeps its numbers while every labelled mesh wears the number of its key (component name, class,
     * part class, owner: FRsActorLabel::KeyOf), and is numbered again otherwise: each mesh takes the number first
     * given to its key (a retag after an untag, a tag edited back), else the next, so any change of the key (a class,
     * a part tag edited under an actor tag, an actor tag added or removed) takes another number (RS ADR-0052). No
     * number rests in a stencil: the world lends them to an instance reader inside its capture (LendInstanceStencils).
     * The first such sensor makes the world number every labelled mesh, in actor name order from 1
     * (FRsActorOrder), mesh order within an actor; a later one reads the numbers that exist. A sensor that asked
     * before and asks again (its Rescan) restarts the numbering from 1, as one sensor did alone, when it is the only
     * sensor reading the numbers and rescan_world has not just numbered the world itself (RescanAllSensors); otherwise
     * it reads the numbers that exist.
     * @param Reader  The sensor.
     * @return true when the world's numbers are there for Reader to read; false when Reader is not a started label
     *         reader (nothing changed).
     */
    bool NumberInstances(const UObject* Reader);

    /** The actor id every segmentation sensor exports for Actor (instance_map.json `actor_id`; RS ADR-0051): handed out
     *  at the first registration that asks, from 1 in the order asked, so one sensor's ids are the ones it numbered by
     *  itself (name order from its start, a later actor next) and a second sensor reads the same. It goes back to 1
     *  wherever the instance numbers do (RenumberInstances, the last instance reader's leave); an actor's id goes when
     *  it is destroyed, or at a session start while it carries no number (RebaseInstanceNumbers), so a later
     *  registration of it takes the next id.
     *  @param Actor  The actor a segmentation sensor registers.
     *  @return Its id; 0 when the world numbers no instances. */
    uint32 ActorIDOf(AActor* Actor);

    /** A segmentation sensor asks for Actor's per-frame tracking (its bAutoTrackInstances): the world adds the RS_Track
     *  tag once, the one writer of what RS puts on an actor for its labels (RS ADR-0051).
     *  @param Actor  The actor; null does nothing. */
    void MarkActorTracked(AActor* Actor);

    /** A mesh's instance number, from the world's record (RS ADR-0051).
     *  @param Mesh  The mesh component.
     *  @return Its number; 0 when the world numbers no instance on it. */
    uint32 InstanceIDOfMesh(const UMeshComponent* Mesh) const;

    /** A session starts for a sensor that reads the world's instance numbers (its RebaseRecordsToSession): the world
     *  forgets the numbers of every actor whose meshes carry none now (untagged, or destroyed unseen) and that no other
     *  instance reader holds a record of, and of every component that is gone, as the sensor drops their records, so a
     *  retag later numbers them afresh. An actor another reader holds (a sensor of another owner whose session runs on)
     *  keeps them, so a retag gives every sensor one id. The next number is not rewound: a dropped number is never
     *  handed out again (until a quiet session start numbers the world again, NumberInstancesAgainAtSessionStart).
     *  @param Reader  The sensor; one that never asked for the numbers (NumberInstances) changes nothing. */
    void RebaseInstanceNumbers(const UObject* Reader);

    /**
     * A recording session is about to start in this world, the world recorder's or a controller's
     * (FSensorCaptureDriver::BeginSession, before the session runs in the ledger and before any of its sensors is given
     * its folder, initialized or opened). At a QUIET start the world first dispatches the rescans still pending (an
     * actor spawned or retagged since the last dispatch is labelled), then numbers its instances again from 1 in actor
     * name order (RenumberInstances; actor ids too), reads bStartInstancesInTwoDraws again as a numbering that begins
     * does, so the draws go back to 1 at 255 numbers or fewer unless the setting is on; and every instance reader builds
     * its records again from the new numbers, as after a full rescan (the label generation moves). A reader the
     * starting session does not take in writes its map again at its next capture outside a session, with one Warning.
     * Quiet is all of: no session of any owner runs in the world (this world's ledger of names, which every owner's driver notes its session in); no
     * instance reader holds a frame captured and not yet delivered (UCameraSensorBase::HoldsUndeliveredFrame); no
     * instance reader has its records open (a hand-driven sensor writing its own folder: its map there names the
     * numbers its frames were drawn with). A start that is not quiet keeps the numbers, with one line that names every
     * reason that held and the first sensor it held for: a Warning when a reader with open records is held by no
     * running session and not taken in by this one (it keeps the numbers until it shuts down), else a Log line. A world with no instance reader
     * numbers nothing. Inside a recording nothing changes: a number is never given to another mesh (RS ADR-0052
     * decision 12).
     * @param Starter           The starting owner's name, for the log line (its GetCaptureDriverLogName).
     * @param TakenInByThisStart  Does the starting session take this sensor in (its owner drives it)? A reader with
     *                          open records it takes in keeps the numbers for this session only (a Log reason).
     * @return true when the world numbered its instances again.
     */
    bool NumberInstancesAgainAtSessionStart(const FString& Starter,
        TFunctionRef<bool(const UObject*)> TakenInByThisStart);

    // ------------------------------------------------------------------------
    // The stencil loan (RS ADR-0052): instances drawn by stencil draws
    // ------------------------------------------------------------------------

    /**
     * The world's instance tables (RS ADR-0052): each number's class and the draws a capture with instances makes.
     * Built from the records the first time they are asked for after the label generation moved (every class change
     * and every number handed out or given back moves it), never per frame; the block is never written again, so a
     * frame that keeps the pointer decodes with the tables of its capture. Two reads at one generation return the
     * same block. A world that numbers no instances (no instance reader) has no number in them and one draw.
     * @return The tables; never null.
     */
    TSharedPtr<const FRsInstanceTables> GetInstanceTables() const;

    /**
     * Lend the stencil for one instance draw (RS ADR-0052): into every live mesh the world numbered, one byte of its
     * number; into a labelled mesh past MaxInstanceNumber, its class (low) or ClassOnlyHighByte (high), a pair that
     * reads only with two draws, so the world then draws twice (InstanceDraws); into every
     * other mesh the world holds a record of that shows custom depth (a thermal-only mesh, a mesh tagged with class 0),
     * 0. Only the stencil value is written; a dead mesh is skipped. Until ReturnLentStencils the world's writes of
     * label state are refused (a `check`). Lending twice (low, then high) before the return is one loan.
     * Nothing is lent, and false returned, in a world that numbers no instances (above).
     * @param Byte  Which byte of each number to write.
     * @return true when the stencils are lent (ReturnLentStencils must follow, in the same game-thread call).
     */
    bool LendInstanceStencils(ERsInstanceByte Byte);

    /** Put back what rests in every mesh a loan wrote (the resting value of its record) and end the loan. Nothing
     *  when no loan is out. */
    void ReturnLentStencils();

    /** Is Sensor one of the world's instance readers (RS ADR-0052)? Read-only: unlike NumberInstances it numbers
     *  nothing. A segmentation sensor asks it at every capture: a sensor that never asked for the numbers reads its
     *  class picture at rest, no loan. A segmentation sensor asks for them only when it was started with instance
     *  output on (decided at its start, never at a rescan, whatever its live switch says later).
     *  @param Sensor  The sensor; null gives false.
     *  @return true from its NumberInstances to its leave, while the world numbers instances. */
    bool IsInstanceReader(const UObject* Sensor) const;

    /** The draws a capture with instances makes (RS ADR-0052), as the instance tables say: 2 when
     *  bStartInstancesInTwoDraws was set when the numbering began, when a number above 255 has been handed out since
     *  it began, or when a labelled mesh got no number (past MaxInstanceNumber: the class-only pair, which reads only
     *  with two draws); it goes back to 1 only when the last instance reader leaves, or at a quiet session start that
     *  numbers the world again from 1 (NumberInstancesAgainAtSessionStart: no reader's frame in flight then). 1 while
     *  the world numbers no instances.
     *  @return 1 or 2. */
    int32 InstanceDraws() const;

    // ========================================================================
    // Actor Tracking
    // ========================================================================

    /** If true, export metadata for actors tagged with RS_Track. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Actor Tracking")
    bool bExportActorMetadata = true;

    // ------------------------------------------------------------------------
    // Component pose tolerance
    //
    // A tracked sub-component's relative pose is written only on its first
    // appearance and thereafter only when it moves by more than these amounts.
    // A tolerance is not optional: measured actor rotations carry float noise at
    // ~1e-16 deg, so exact comparison would emit every component every frame and
    // compress nothing. The values are exported into the segmentation sensor's
    // sensor_config so a consumer never has to guess how much motion was dropped.
    //
    // NOTE: a UWorldSubsystem has no Details panel, so EditAnywhere here is
    // decorative — set these from Blueprint or C++ before StartRecording, the
    // same way bExportActorMetadata is set.
    // ------------------------------------------------------------------------

    /** Location change (cm) below which a component counts as not having moved. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Actor Tracking")
    float ComponentPoseEpsilonCm = 0.01f;

    /** Rotation change (degrees, per axis) below which a component counts as not having moved. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Actor Tracking")
    float ComponentPoseEpsilonDeg = 0.01f;

    /** Scale change below which a component counts as not having moved. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Actor Tracking")
    float ComponentPoseEpsilonScale = 1e-4f;

    /** The world recorder's capture driver, read-only: only this subsystem begins, captures and
     *  ends its session. A sensor reaches the driver that drives it through
     *  FSensorInterfaceUtils::FindCaptureDriver, not through here.
     *  @return The world recorder's driver. */
    const FSensorCaptureDriver& GetCaptureDriver() const { return Driver; }

    // ========================================================================
    // Tracked Components
    // ========================================================================

    /**
     * Track a sub-component's pose relative to its owning actor, stamped with the
     * instance ID a consumer will decode for it. Re-registering the same component
     * updates its instance ID rather than duplicating it.
     * @param Owner       The owning actor; null does nothing.
     * @param Component   The sub-component to track; null does nothing.
     * @param InstanceID  The instance ID written with its pose; a re-registration under the id it was
     *                    last written with is not re-emitted until it moves; under another id it is
     *                    listed in the next TrackedActors frame's `removed` under the old one and
     *                    written again under the new one in that frame. While the world's numbering
     *                    gives the component a number, the number is written; the host's id again
     *                    once the number goes (RS ADR-0052 decision 14).
     */
    void RegisterTrackedComponent(AActor* Owner, USceneComponent* Component, uint32 InstanceID);

    /** Drop every tracked component belonging to an actor, a host's registrations included (the actor's removal, or a
     *  host taking its registrations back): each one a recording's TrackedActors wrote is listed in its next frame's
     *  `removed` ("unregistered"), unless the actor itself leaves, or the component is registered again under the same
     *  id before that frame.
     *  @param Owner  The owning actor; null does nothing. */
    void UnregisterTrackedComponents(AActor* Owner);

    /**
     * The frame span an actor was observed in the TrackedActors stream, by exported name.
     *
     * This is NOT the same as when a sensor registered the actor: registration is deferred a
     * tick and capture warms up, so a measured capture registered an actor at frame 208 and
     * first saw it at 210. A consumer deciding whether an actor is legitimately absent from
     * a frame must index against THIS range, not the registration frame.
     *
     * Keyed by name rather than by pointer so the range survives the actor's destruction —
     * which is exactly when a consumer most needs it. Returns false for an actor that never
     * entered the stream at all (a static actor is never RS_Track tagged, so it has no
     * range; its pose is the initial_transform in instance_map.json).
     * The ranges are the current session's, or after a stop the last session's: StartRecording
     * clears them.
     * @param ActorName      The actor's exported TrackedActors `name`, compared without case.
     * @param OutFirstFrame  The first frame it was written in; written only when true is returned.
     * @param OutLastFrame   The last frame it was written in; written only when true is returned.
     * @return True when the actor was written in TrackedActors in that session.
     */
    bool GetTrackedFrameRange(const FString& ActorName, int64& OutFirstFrame, int64& OutLastFrame) const;

    /** Get count of tracked actors.
     *  @return The number of actors the running session tracks; 0 when no session is active. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Actor Tracking")
    int32 GetTrackedActorCount() const { return TrackedActors.Num(); }

    /**
     * Register an actor for per-frame tracking mid-recording.
     * Actor must have RS_Track tag. No-op if already tracked or not recording.
     * @param Actor  The RS_Track-tagged actor to track from the next capture on.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Actor Tracking")
    void RegisterTrackedActor(AActor* Actor);

    // ========================================================================
    // Delegates
    // ========================================================================

    /** Broadcast when recording starts or stops. Provides the recording mode and session output path. */
    UPROPERTY(BlueprintAssignable, Category = "Realistic Sensors|World")
    FOnRecordingStateChanged OnRecordingStateChanged;

protected:
    /** The registered sensors (World mode is driven), their session folders and
     *  refusals, the session's state, frame counter and cadence (RS ADR-0039). */
    UPROPERTY(Transient)
    FSensorCaptureDriver Driver;

    /** See GetExportClaims. Shared so a driver can give its claims back from its destructor
     *  without reaching this object; the drivers hold it weakly, so it dies with the world. */
    TSharedRef<FSensorExportClaims, ESPMode::ThreadSafe> ExportClaims = MakeShared<FSensorExportClaims, ESPMode::ThreadSafe>();

    /** See GetNameLedger. Shared, as ExportClaims is, so a driver can end its session in it from its
     *  destructor without reaching this object; the drivers hold it weakly, so it dies with the world. */
    TSharedRef<FRsNameLedger, ESPMode::ThreadSafe> NameLedger = MakeShared<FRsNameLedger, ESPMode::ThreadSafe>();
    /** HandleActorDestroyedForNames: added in Initialize, removed in Deinitialize. */
    FDelegateHandle ActorDestroyedForNamesHandle;
    /** The world's actor-destroyed broadcast: the actor's object is gone in the ledger (FRsNameLedger::NoteDestroyed). */
    void HandleActorDestroyedForNames(AActor* Actor) { NameLedger->NoteDestroyed(Actor); }
    /** ArmActorDestroyDispatch: added in Initialize, removed in Deinitialize. */
    FDelegateHandle ActorDestroyedForLifecycleHandle;
    /** The world's actor-destroyed broadcast: binds HandleActorDestroyed to the actor's own OnDestroyed, broadcast later
     *  in the same destroy, after its EndPlay (the reasons at its definition).
     *  @param Actor  The actor being destroyed. */
    void ArmActorDestroyDispatch(AActor* Actor);
    /** The ledger's new-entry hook (FRsNameLedger::OnNewEntry, set in Initialize, cleared in
     *  Deinitialize): an actor's FIRST write in the running world session is judged for its own name
     *  (NoteUnnamedArrival); an entry of any running session is a holder joining under its name, said
     *  beside the not-held actors that carry it (FindNotHeldSharers) — unless the actor is being destroyed
     *  (its final records). Writes no name. */
    void HandleNewNameEntry(const AActor* Actor, const FRsNameLedgerObject& Object, const FRsNameLedgerEntry& Entry);
    /** The world's report (FRsNameReport::Build, the whole ledger) to FRsNameReports, once: from
     *  OnWorldEndPlay, else from Deinitialize (UWorld::EndPlay returns early for a world that did not
     *  fully begin play). */
    void HandOffNameReport();
    /** HandOffNameReport ran. */
    bool bNameReportHandedOff = false;
    /** A Game or PIE world: counted as started (FRsNameReports::NoteWorldStarted) and handed off at
     *  its end. Set in Initialize. */
    bool bCountsForNameReports = false;

    /** Every sensor in this world, whatever its mode (JoinWorldSensors). Registration order (it is
     *  dispatch order). Weak: a sensor destroyed without EndPlay drops out at the next dispatch.
     *  NOTE: not the recorder's member list (Driver: World-mode sensors, the session's membership).
     *  This is the ONLY list that reaches Manual and controller-driven sensors, so it is what the
     *  late-spawn rescans, OnActorRemoved and rescan_world go through: without it those sensors
     *  would silently stop seeing actors added or removed. (testbed 2.1c D1, owner 2026-10-22.) */
    TArray<TWeakInterfacePtr<ISensorInterface>> WorldSensors;

    /** Registered property trackers. */
    UPROPERTY(Transient)
    TArray<TWeakObjectPtr<APropertyTrackerActor>> RegisteredPropertyTrackers;

    /** The trackers refused for the reserved name (RefuseReservedTrackerName) in this session: each
     *  said once. Cleared at StartRecording. */
    TSet<TWeakObjectPtr<const APropertyTrackerActor>> ReservedNameTrackersSaid;
    /** Is Tracker written under ReservedPropertiesKey, ignoring case (IsReservedPropertiesKey of its
     *  export name, read without recording it)? Then it is refused: ONE Error per session per tracker,
     *  and true — the caller neither records its name (NameForWriting) nor writes its values (RS
     *  ADR-0047 decision 2). */
    bool RefuseReservedTrackerName(const APropertyTrackerActor* Tracker);

    /** The store's keys and values (decision A's "store" owner). Keys compare WITHOUT case (TMap's
     *  default for FString); CheckContextWrite keeps one spelling per key. */
    TMap<FString, FString> ContextValues;
    /** One registered ARsContextKey and the key it claimed at registration. */
    struct FContextKeyHolder
    {
        TWeakObjectPtr<ARsContextKey> Actor;
        FString Key;
    };
    /** The registered ARsContextKey actors, in registration order. */
    TArray<FContextKeyHolder> ContextKeyHolders;
    /** The actors whose invalid Value was said (CollectContext): once per actor. Mutable: said from a read. */
    mutable TSet<TWeakObjectPtr<const ARsContextKey>> ContextBadValueSaid;
    /** The ONE place the context rules are applied (RS ADR-0047 "Keys and values", A, B, C): Key by
     *  CheckContextKey; a non-empty Value by CheckContextValue ("" means remove, not checked); and the
     *  owner — a key equal ignoring case to a held key of another spelling is refused (B), and a key
     *  held by another owner than Claimant is refused (A: the store's against an actor's, an actor's
     *  against the store's or another actor's). */
    bool CheckContextWrite(const FString& Key, const FString& Value, const ARsContextKey* Claimant,
        const TMap<FString, FString>& Store, FString& OutWhy) const;
    /** The context entries, with their owners, sorted (the body of GetContext, GetContextEntries and
     *  the TrackedActors write). bEveryHeldKey false: only the values a frame writes now (an actor's ""
     *  or invalid Value left out). True: every held key, an actor's with Value "" when it has none to
     *  write (GetContextEntries). */
    void CollectContext(TArray<FRsContextEntry>& Out, bool bEveryHeldKey) const;
    /** Any value a frame built now would write (the store's, or an actor's Value that passes the
     *  write's own test, WritesActorValue in SensorWorldContext.cpp): decision 8's test. Logs nothing. */
    bool HasContextToWrite() const;
    /** Decision 8 for the world session: ONE Warning per session when it runs with bExportActorMetadata
     *  off and a value is held. Asked at the start, at each capture and after each declaration. */
    void WarnContextNotWritten();
    /** WarnContextNotWritten said its Warning in this session. Cleared at StartRecording. */
    bool bContextNotWrittenSaid = false;
    /** The controller sessions decision 8's Warning was said for (NoteControllerCapture), by session key. */
    TSet<uint64> ContextNotWrittenControllerSessions;
    /** The world session has built at least one TrackedActors frame (ExportActorMetadata): until then a
     *  controller capture's context reaches no file, and NoteControllerCapture says so. Cleared at
     *  StartRecording. */
    bool bTrackedActorsFrameBuilt = false;
    /** The weather volumes `properties.rs.environment` left out for a name another registered volume
     *  has (RS ADR-0048 decisions 2 and 11; RS::Thermal::EnvFormat::VolumesToJson): each said ONCE per
     *  session, not at every frame. Cleared at StartRecording. */
    TSet<TWeakObjectPtr<const AWeatherEnvironmentVolume>> EnvLeftOutVolumesSaid;

    /** Actors tagged for tracking. */
    UPROPERTY(Transient)
    TArray<FTrackedActor> TrackedActors;

    /** Labeled sub-components per owning actor, registered by the world's numbering or by a host. */
    UPROPERTY(Transient)
    TMap<TWeakObjectPtr<AActor>, FTrackedComponentSet> TrackedComponents;

    /** The asset GetLabelPalette loaded, and the path it was loaded from: held so the asset stays loaded. */
    UPROPERTY(Transient)
    TObjectPtr<USemanticPaletteAsset> LoadedLabelPalette;
    FSoftObjectPath LoadedLabelPalettePath;

    /** The LabelPalette whose failure to load GetLabelPalette has said (one Error per world and path). */
    FSoftObjectPath LabelPaletteFailureSaid;

    /** GetLabelTables' tables, and the label generation they were built at (MAX_uint32: never built). */
    mutable FRsLabelTables LabelTables;
    mutable uint32 LabelTablesGeneration = MAX_uint32;

    /** One label reader (AddLabelReader) and what it reads labels for. */
    struct FLabelReader
    {
        TWeakObjectPtr<const UObject> Sensor;
        ERsLabelReaderUse Use = ERsLabelReaderUse::ClassOnly;
    };
    /** The world's label readers, in the order they started. */
    TArray<FLabelReader> LabelReaders;
    /** The started sensors that built from the world's data asset without reading labels (AddLabelDefinitionUser). */
    TArray<TWeakObjectPtr<const UObject>> LabelDefinitionUsers;
    /** The world's record of every mesh it touched since its first reader came, by mesh component. */
    TMap<FObjectKey, FRsMeshLabel> MeshLabels;
    /** The world labels: from its first reader's start to its last reader's leave (RS ADR-0051 decision 5). */
    bool bLabelling = false;
    /** The actor DispatchActorRescan has just labelled, while its sensors rescan it: their requests for it are spent. */
    AActor* DispatchingActor = nullptr;
    /** RescanAllSensors has labelled the world, while its sensors rescan: their requests are spent. */
    bool bRescanningAllSensors = false;

    /** See GetLabelGeneration. */
    uint32 LabelGeneration = 0;
    /** The most entries Relabelled holds: far more than change between two captures. */
    static constexpr int32 MaxRelabelled = 8192;
    /** The actors relabelled, each with the generation that made, in order (FindRelabelledSince). */
    TArray<TPair<uint32, TObjectKey<AActor>>> Relabelled;
    /** Relabelled holds every actor relabelled after this generation. */
    uint32 RelabelledFrom = 0;
    /** A mesh of the actor changed its class, or may have: moves the generation. @param Actor  The actor. */
    void NoteActorRelabelled(const AActor& Actor);
    /** Any mesh of the world may have changed its class: moves the generation. */
    void NoteWorldRelabelled();
    /** The world numbers instances: from the first NumberInstances to the last instance reader's leave. */
    bool bNumbering = false;
    /** The sensors that asked for the world's instance numbers (NumberInstances), until they leave. */
    TArray<TWeakObjectPtr<const UObject>> InstanceReaders;
    /** The world's record of every actor whose meshes it numbered, by actor. */
    TMap<FObjectKey, FRsActorLabel> ActorLabels;
    /** The next instance number. */
    uint32 NextInstanceID = 1;
    /** The next actor id ActorIDOf hands out. */
    uint32 NextActorID = 1;
    /** What rests in the record's mesh: its private number, else its class, else its own values (custom depth off for
     *  a stencil typed by hand). */
    void RestingOf(const FRsMeshLabel& Rec, bool& bOutOn, int32& OutStencil) const;
    /** Write what rests in the record's mesh (RestingOf). */
    void WriteRestingLabel(const FRsMeshLabel& Rec);
    /** Drop Thermal (and destroyed holders) from the record's private number; the last one gone frees it. */
    void ReleasePrivateStencil(FRsMeshLabel& Rec, const UObject* Thermal);
    /** Number every labelled mesh from 1, in actor name order: the earlier numbering's tracked components go first. */
    void RenumberInstances();
    /** Number Actor's labelled meshes by the rules of NumberInstances (a relabel; RenumberInstances).
     *  @param Actor             The actor; null does nothing.
     *  @param WhyNumberChanges  What a tracked component's change of number is, if its number changes (NotePartLeaving):
     *                           Reclassified for a relabel (its label changed), Renumbered for a renumbering. */
    void NumberActorInstances(AActor* Actor, ERsPartLeft WhyNumberChanges);
    /** The last instance reader left: the world stops numbering and forgets its numbers; the sweep of the tracked
     *  components it registered for them is made at once (SweepNumberedComponents), inside a recording too. */
    void StopNumbering();
    /** Track Component as RegisterTrackedComponent does (bForNumber false), or for the numbering (true): the entry
     *  then shows that number until it goes (GiveBackNumber). */
    void TrackComponent(AActor* Owner, USceneComponent* Component, uint32 Id, bool bForNumber);
    /** The numbering's number on Tracked goes: the host's id comes back (bByHost), else the entry is to be removed.
     *  Returns true to remove it. */
    static bool GiveBackNumber(FTrackedComponent& Tracked);
    /** Give back every number the numbering put on Actor's tracked components (GiveBackNumber): before a relabel,
     *  an untag or a renumbering of the actor. An actor left with none is dropped from the table. Each one is noted as
     *  leaving (NotePartLeaving): a renumbering's, or a lost label's (LabelLostReason); one numbered again before the
     *  next TrackedActors frame is noted again by the numbering (NumberActorInstances), and listed only if its number
     *  changed.
     *  @param Actor        The actor whose numbers go.
     *  @param bLabelLost   The labels changed (a relabel, an untag); false for a renumbering. */
    void UnregisterNumberedComponents(AActor& Actor, bool bLabelLost);
    /** Give back the number of each of Actor's tracked components the numbering registered whose mesh is not among
     *  Labelled (it lost its own label while a sibling keeps one), each noted as leaving (LabelLostReason).
     *  @param Actor     The actor.
     *  @param Labelled  Actor's meshes that carry a label now. */
    void UnregisterUnlabelledNumberedComponents(AActor& Actor, const TArray<UMeshComponent*>& Labelled);
    /** Why Mesh lost its label, in the words of a segmentation sensor's instance map: Unlabeled while a label tag key
     *  stays on it or on its actor (a value that resolves to no class), else Untagged.
     *  @param Actor  The mesh's actor.
     *  @param Mesh   The mesh; null reads the actor's tags only.
     *  @return       Untagged or Unlabeled. */
    ERsPartLeft LabelLostReason(const AActor& Actor, const UMeshComponent* Mesh) const;
    /** A tracked component's registration ends or changes id, for Why: kept for the world recorder's next TrackedActors
     *  frame, which lists it in `removed` if the stream wrote it and it is not tracked again under the same id by then.
     *  Nothing is kept unless that recorder records with TrackedActors on; the frame build and every start and stop
     *  clear it.
     *  @param Component  The component; null does nothing.
     *  @param Why        Why. */
    void NotePartLeaving(const USceneComponent* Component, ERsPartLeft Why);
    /** NotePartLeaving's notes, by component, until the next TrackedActors frame is built. */
    TMap<FObjectKey, ERsPartLeft> PartLeaveReasons;
    /** The sweep (RS ADR-0052 decision 14), made when the numbering stops (StopNumbering): give back the number of
     *  every tracked component the numbering registered, every actor's, each noted as leaving (Unnumbered). */
    void SweepNumberedComponents();
    /** Drop instance readers that left the label readers or were destroyed; StopNumbering when none is left. */
    void SweepInstanceReaders();

    /** One mesh a loan writes (RS ADR-0052): the 16-bit value lent (its number; ClassOnlyHighByte and its class past
     *  the limit; 0 for a mesh with no number) and the stencil its record rests on. */
    struct FLoanEntry
    {
        TWeakObjectPtr<UMeshComponent> Mesh;
        uint16 Lent = 0;
        int32 Resting = 0;   // as RestingOf gives it: the setter clamps it at the return, as WriteRestingLabel's does
    };
    /** GetInstanceTables' block, the loan list built with it, and the label generation both were built at. */
    mutable TSharedPtr<const FRsInstanceTables> InstanceTables;
    mutable TArray<FLoanEntry> LoanList;
    mutable uint32 InstanceTablesGeneration = MAX_uint32;
    /** Build the instance tables and the loan list when the label generation moved. */
    void RefreshInstanceTables() const;
    /** A loan is out (LendInstanceStencils to ReturnLentStencils): the world's writes of label state are refused. */
    bool bStencilsLent = false;
    /** See InstanceDraws: bStartInstancesInTwoDraws was set when the numbering began, or since then a number above 255
     *  was handed out or a labelled mesh got none (the class-only pair). */
    bool bTwoDraws = false;
    /** The labelled meshes one numbering walk found past MaxInstanceNumber, for the one Warning of a numbering. */
    struct FPastTheLimit
    {
        int32 Count = 0;
        FString FirstMesh;
        FString FirstActor;
    };
    FPastTheLimit PastTheLimit;
    /** The numbering has said its Warning (once from RenumberInstances to the next, or to the last reader's leave). */
    bool bPastTheLimitSaid = false;
    /** The Warning for PastTheLimit, once per numbering; then PastTheLimit starts over for the next walk. */
    void SayPastTheLimit();

    /** The primitives that are not meshes whose custom depth the world switched off: a stencil typed by hand (RS
     *  ADR-0052, the hand-stencil rule widened to every primitive the walk meets). Each showed custom depth with a
     *  stencil above 0; the last reader's leave switches it on again. Its stencil is never written. */
    TMap<FObjectKey, TWeakObjectPtr<UPrimitiveComponent>> SwitchedOffPrimitives;

    /** The hand-stencilled meshes and other primitives one walk found (RelabelActorMeshes), for its one line. */
    struct FHandStencilled
    {
        int32 Count = 0;
        FString FirstMesh;
        FString FirstActor;
        int32 FirstStencil = 0;
    };
    /** Tell every started segmentation reader the dispatch did not reach (its RescanPolicy is not Subsystem, or it is
     *  not in the world's sensor list) that Actor's labels or numbers changed (its RescanActor) or that Actor is
     *  destroyed (its OnActorRemoved), so its own records match what the meshes show. Labels are the world's
     *  (RS ADR-0051): a sensor's policy keeps its meaning for its own state, not for a label change.
     *  @param Actor            The actor whose labels or numbers changed, or that is destroyed.
     *  @param Except           A reader not to tell (the one whose start made the change); null: none.
     *  @param bSkipDispatched  Skip the readers the world's dispatch reached already (policy Subsystem, in the list).
     *  @param bDestroyed       Tell of a destroyed actor (OnActorRemoved), not of a change (RescanActor). */
    void TellLabelReaders(AActor* Actor, const UObject* Except, bool bSkipDispatched, bool bDestroyed = false);
    /** Label every mesh of the world from its tags (the first reader; RescanAllSensors; a reader's request), sweeping
     *  the records of meshes that are gone; one Warning when it found hand-stencilled meshes. Nothing while no reader
     *  lives. */
    void RelabelWorld(TArray<AActor*>* OutChanged = nullptr);
    /** Label Actor's meshes from its tags again (a late spawn, a tag edit: DispatchActorRescan, before the sensors
     *  rescan it). Nothing while no reader lives. */
    void RelabelActor(AActor* Actor);
    /** Drop Actor's records, writing nothing (HandleActorDestroyed, after the sensors closed theirs). */
    void ForgetActorLabels(AActor* Actor);
    /** Every touched mesh gets its originals back; the records go; the world stops labelling (the last reader left). */
    void RestoreAllLabels();
    /** Drop readers destroyed without a teardown; when none is left, RestoreAllLabels. */
    void SweepStaleLabelReaders();
    /** A tag value's class: a number 0..255, else a class name of the world's asset (ignoring case); -1 for neither. */
    int32 ResolveTagValue(const FString& Value) const;
    /** The class Actor's own tags give all its meshes; -1 when none does. bOutConsumed: a tag of the key is there (an
     *  unresolvable one consumes the actor too: its meshes' own tags are not read). bWarn: say an unresolvable one. */
    int32 ResolveActorTagClass(const AActor* Actor, bool& bOutConsumed, bool bWarn) const;
    /** The class Mesh's own tags give it; -1 when none does. bOutInvalid: its tag resolves to no class (OutValue, when
     *  given, gets the tag's value). */
    int32 ResolveMeshTagClass(const UMeshComponent* Mesh, bool& bOutInvalid, bool bWarn, FString* OutValue = nullptr) const;
    /** Mesh's record, made with its originals at the first touch. */
    FRsMeshLabel& TouchMeshLabel(UMeshComponent* Mesh);
    /** Label Actor's meshes from its tags; an untagged hand-stencilled mesh, and any other primitive of Actor that shows
     *  a stencil typed by hand, is switched off and counted in Hand. */
    void RelabelActorMeshes(AActor* Actor, FHandStencilled& Hand);
    /** One line for the hand-stencilled meshes of a walk, when there were any. */
    void SayHandStencilled(const FHandStencilled& Hand, ELogVerbosity::Type Verbosity) const;

    /** Exported actor name -> the frame span it was observed in the stream. Survives destruction; cleared per session. */
    TMap<FString, FActorFrameRange> TrackedFrameRanges;

    /** The not-held Warnings' said marks: "<t|a>|<lower-case name>" (t: among property trackers) ->
     *  the object PATHS said as carrying the name while not held — each said once per session, also
     *  across its level's removal and return, and for a reloaded level whose actors are new objects at
     *  the same paths. One that comes to hold the name leaves it (HandleNewNameEntry); a destroyed one
     *  leaves every name it was said under (ForgetSaidAsNotHeld). Cleared at a session start. */
    TMap<FString, TSet<FString>> NotHeldSaid;
    /** NotHeldSaid's key for a name. */
    static FString NotHeldSaidKey(const FString& Name, bool bTrackers)
    {
        return FString(bTrackers ? TEXT("t|") : TEXT("a|")) + Name.ToLower();
    }

    /** Every live actor of the world by export name, while a world session runs (built in
     *  StartRecording, emptied in StopRecording and Deinitialize): what a held name is judged
     *  against for the actors no running session writes it for (the not-held Warning). */
    FActorExportNameIndex NameIndex;
    /** NameIndex is built and kept: a world session runs. */
    bool bNameIndexLive = false;
    /** The session's spawn handler (HandleSessionActorSpawned) and level handlers: added with the
     *  index, removed with it (EndNameIndex). */
    FDelegateHandle SessionActorSpawnedHandle;
    FDelegateHandle LevelAddedForNamesHandle;
    FDelegateHandle LevelRemovedForNamesHandle;
    /** Not-held Warnings logged since the last StartRecording, the cap line included. */
    int32 NotHeldNameWarningsLogged = 0;
    /** Object path -> the names (and kind: true = trackers) it was said under as not holding them:
     *  the way back for ForgetSaidAsNotHeld. Cleared with NotHeldSaid. */
    TMap<FString, TArray<TPair<bool, FString>>> NotHeldSaidUnder;
    /** Actors whose OnDestroyed the name index subscribed (HandleNameIndexActorDestroyed): every actor indexed at the
     *  session's start and every actor of a level added during it. Unsubscribed when their level leaves and in
     *  EndNameIndex. */
    TSet<TWeakObjectPtr<AActor>> NameIndexDestroySubscribed;
    /** Actors spawned during the session, judged against the held names one tick later, when
     *  their tags are read (JudgeNotHeldArrival). */
    TArray<TWeakObjectPtr<AActor>> PendingNameArrivals;

    /** The actor-name mark of the running session's level, as written, once the session-start
     *  audit has read it and audited by it (AuditMarkedLevelActorNames). Empty with no session,
     *  on an unmarked level and on one whose mark is not the one mark: nothing is then said about
     *  an arrival's name. */
    FString SessionLevelMark;

    /** The actors the arrival Warning judged UNNAMED in this session (NoteUnnamedArrival): each is
     *  said at most once per session, whether its first write or a later tag edit judged it. A named
     *  one is not remembered, so a tracked actor named at take-in and unnamed by a later edit is
     *  still said at that edit. Emptied at StartRecording and Deinitialize. */
    TSet<TWeakObjectPtr<AActor>> UnnamedArrivalsJudged;

    /** The actors created at runtime that the session-start Warning of a marked level named
     *  (AuditMarkedLevelActorNames): one of them that the session writes afterwards is not said a
     *  second time. Cleared at StartRecording. */
    TSet<TWeakObjectPtr<AActor>> UnnamedSpawnedSaidAtStart;

    /** NoteUnnamedArrival's Warnings since the last StartRecording, the one "further ones are not
     *  logged" line included: what its cap counts. */
    int32 UnnamedSpawnedWarningsLogged = 0;

    /** Relative paths resolve against ProjectSavedDir. Absolute paths used as-is. A session the
     *  start_recording RPC started holds the absolute folder it resolved inside the output roots. */
    FString BaseOutputPath;

    /** FRecordingSession's StartGameTime / StartRealTime / FixedTimestep for the current (or last)
     *  session; the rest of GetCurrentSession() is the driver's. Set by StartRecording. */
    double SessionStartGameTime = 0.0;
    FDateTime SessionStartRealTime;
    float SessionFixedTimestep = 0.0f;

    ERSRecordingMode RecordingMode = ERSRecordingMode::FixedTimestep;
    FDelegateHandle TickDelegateHandle;

    /** Thermal solve wall-ms the last world capture consumed off the thermal accumulator (AfterSensorsCapture). */
    double LastCaptureSolveMs = 0.0;

    // Lifecycle / Rescan dispatch state
    FDelegateHandle ActorSpawnedHandle;
    /** Actors whose deferred-one-tick RescanActor dispatch is pending. */
    TArray<TWeakObjectPtr<AActor>> PendingRescanActors;

    void OnWorldTick(UWorld* World, ELevelTick TickType, float TickDeltaTime);
    /** One synchronous capture of the session's sensors for `capture` (CaptureManual, which has
     *  checked a Manual session runs; the tick's captures are FSensorCaptureDriver::Tick's). False:
     *  nothing was captured — a capture is already in progress (an ensure), or there is no world. */
    bool PerformGlobalCapture(TArray<FSensorCaptureReport>* OutReport = nullptr);
    FString GenerateSessionId() const;
    /** Creates the session folder for SessionName under BaseOutputPath, writes its marker, and
     *  returns the folder. */
    FString SetupSessionPaths(const FString& SessionName);

    // ISensorCaptureDriverOwner — the world session's rule and its extras around a capture and at session end.
    virtual bool DrivesSensor(ISensorInterface& Sensor) const override;
    virtual FString GetCaptureDriverLogName() const override { return TEXT("SensorWorldSubsystem"); }
    virtual ERsNameOwner GetNameOwner() const override { return ERsNameOwner::World; }
    virtual TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> FindNameLedger() override { return NameLedger; }
    /** "tick_start"; "on_request" while RecordingMode is Manual. */
    virtual const TCHAR* GetCapturePoint() const override;
    virtual FCadenceWords GetCadenceWords() const override
    {
        return { TEXT("FixedTimestep"), TEXT("timestep"), TEXT("timesteps_skipped") };
    }
    virtual UWorld* GetDriverWorld() const override { return GetWorld(); }
    virtual const TCHAR* GetUnflushedStopNote() const override { return TEXT(" (stop_recording replies exports_flushed=false)"); }
    virtual const TCHAR* GetSkippedExportsStopNote() const override { return TEXT(" (stop_recording replies the count as exports_skipped)"); }
    virtual void GetOwnFrameFolders(const FString& InSessionRoot, TArray<FString>& OutFolders) const override
    {
        OutFolders.Add(InSessionRoot / TEXT("TrackedActors"));
    }
    virtual void BeforeSensorsCapture(FSensorTimingInfo& Timing) override;
    virtual void AfterSensorCaptured(ISensorInterface& Sensor, UObject* SensorObject, bool bCaptured, double CostMs) override;
    virtual void AfterSensorsCapture(const FSensorTimingInfo& Timing) override;
    virtual void BeforeSessionStops() override;

    // Actor tracking
    void DiscoverTaggedActors();
    /** The live actors of the world (NameIndex) that carry Name among actors (bTrackers: among
     *  property trackers) and that no running session holds under it (FRsNameLedger::FindHeldActors),
     *  Except aside — and not said under it yet in this session, not held under ANOTHER name, not the
     *  host of a sensor refused for the collision. Empty with no world session (no index). KnownHolders:
     *  the holders, when the caller found them already (FRsNameLedger::FindHeldActors). */
    void FindNotHeldSharers(const FString& Name, bool bTrackers, const AActor* Except, TArray<AActor*>& Out,
        const TArray<AActor*>* KnownHolders = nullptr);
    /** Build NameIndex and add the session's spawn handler (StartRecording); undo both
     *  (StopRecording, Deinitialize). */
    void BeginNameIndex();
    void EndNameIndex();
    /** The session spawn handler: index the actor at once, judge it one tick later. */
    void HandleSessionActorSpawned(AActor* Actor);
    /** A level added to (removed from) this world during a session: its actors indexed and judged
     *  (dropped). FWorldDelegates::LevelAddedToWorld / LevelRemovedFromWorld, filtered to this world. */
    void HandleLevelAddedForNames(ULevel* Level, UWorld* World);
    void HandleLevelRemovedForNames(ULevel* Level, UWorld* World);
    /** Drop an actor from the index; bDestroyed: from every name's NotHeldSaid too (a level that only
     *  leaves the world keeps its actors said: they are said once per session). */
    void ForgetIndexedActor(const AActor* Actor, bool bDestroyed);
    /** Mark Path said as not holding Name (and where: NotHeldSaidUnder), or forget it. */
    void MarkSaidAsNotHeld(const FString& Name, bool bTrackers, const FString& Path);
    void UnmarkSaidAsNotHeld(const FString& Name, bool bTrackers, const FString& Path);
    void ForgetSaidAsNotHeld(const FString& Path);
    /** The name index's OWN destroy subscription: it only forgets the index entry, and only for an actor this world's
     *  lifecycle dispatch is not bound to (one another world destroyed); otherwise HandleActorDestroyed forgets it.
     *  @param DestroyedActor  The actor whose OnDestroyed fired. */
    UFUNCTION()
    void HandleNameIndexActorDestroyed(AActor* DestroyedActor);
    /** Does a running session refuse a sensor of this actor for a folder or sink-address collision? */
    bool IsHostOfARefusedSensor(const AActor* Actor) const;
    /** The ONE Warning after the capped not-held ones. */
    void LogNotHeldNameCapReached();
    /** An actor that appeared (a spawn, one tick later) or was renamed (NotifyActorMutated) while a
     *  world session runs: index it under the name it has now, and — when a running session holds
     *  that name for another live actor and not for this one — say it as a not-held sharer, once. */
    void JudgeNotHeldArrival(AActor* Actor, bool bRenamed);
    /** ONE not-held Warning, within its cap (MaxNotHeldNameWarningsLogged): Holders write Name, NotHeld
     *  carry it unwritten. Arrival: the actor whose arrival is being said (a holder joining, or a
     *  not-held actor appearing), or null at a session start. */
    void LogNotHeldName(const FString& Name, bool bTrackers, const TArray<AActor*>& Holders, const TArray<AActor*>& NotHeld,
        const AActor* Arrival);
    /** The end of StartRecording's take-in: every name a running session holds, judged once for the
     *  live actors that carry it unwritten (FindNotHeldSharers -> LogNotHeldName). */
    void ReportNotHeldAtStart();
    /** A level that carries the actor-name mark (FRsActorNames::LevelMarkKey) declared how its
     *  actors are named: audit its exported actors (FRsActorNames::AuditWorld) and say, in ONE
     *  Warning, which PLACED ones do not hold to it and which created at RUNTIME are exported
     *  without one usable RS_Name. No mark: nothing is audited or said. */
    void AuditMarkedLevelActorNames();
    /** An actor the RUNNING world session has just written for the first time (HandleNewNameEntry:
     *  bUnnamed, ExportName and Problems from its ledger entry, bSpawned from its object), or whose tags
     *  were changed while its TrackedActors writes it (NotifyActorMutated: from
     *  FRsActorNames::JudgeActor): one created at runtime that ONE usable RS_Name does not name gets
     *  ONE Warning on a MARKED level, unless the session-start Warning named it already or it was
     *  judged unnamed earlier in this session (UnnamedArrivalsJudged).
     *  MaxUnnamedSpawnedWarningsLogged Warnings per session, then ONE line saying further ones are not
     *  logged one by one. A placed actor, an unmarked level, no session: nothing said. */
    void NoteUnnamedArrival(AActor* Actor, bool bUnnamed, bool bSpawned, const FString& ExportName, const FString& Problems);
    /** The registered property trackers whose name reaches this session's TrackedActors
     *  `properties` (not excluded from capture): each recorded from take-in (NameForWriting). */
    void NotePropertyTrackers();
    void ExportActorMetadata(const FSensorTimingInfo& TimingInfo);

    /** True when Current differs from Previous by more than the ComponentPoseEpsilon* budget. */
    bool HasComponentPoseChanged(const FTransform& Previous, const FTransform& Current) const;

private:
    /** The running session closes for a sensor it holds, which stays registered
     *  (FSensorCaptureDriver::LeaveSession). Only ISensorInterface::ShutdownSensor asks, through
     *  FSensorInterfaceUtils::LeaveRunningSession.
     *  NOTE: private: a leave on its own would keep an initialized member outside the session that
     *  nothing tears down. It belongs to the shutdown (and to UnregisterSensor). */
    friend class FSensorInterfaceUtils;
    void LeaveSession(const TScriptInterface<ISensorInterface>& Sensor);

    /** Runs DiscoverTaggedActors and reads TrackedActors' order without a session
     *  (RealisticSensors.ActorOrder.TrackedOrderIgnoresSpawnOrder). */
    friend class FRSActorOrderTrackedTest;
    /** Read the tracked components when the last instance reader leaves (RealisticSensors.Labels.Numbers.*). */
    friend class FRSLabelsTrackedGoWithLastInstanceReaderTest;
    friend class FRSLabelsTrackedGoInsideRecordingTest;
    friend class FRSLabelsTrackedHostRegistrationKeptTest;
    friend class FRSLabelsSweptAtOnceInRecordingTest;
    friend class FRSLabelsSweepWhateverSessionTest;
    /** Reads what the world recorder tracks (actors by object name, parts by actor and id) and the notes of why a part
     *  left (RealisticSensors.TrackedActors.Removed.*); it changes nothing. */
    friend struct FRsTrackedActorsTestAccess;
    /** Holds a test's own tables as the world's until its labels next change (the segmentation pixel tests). */
    friend struct FRsLabelTablesTestAccess;

    /** See GetLastStopExportsFlushed. */
    bool bLastStopExportsFlushed = true;

    /** See GetLastStartRefusal. */
    FString LastStartRefusal;

    /** Landscape grass residency for the session (ADR-0036). Shared (not unique) so the type can stay
     *  incomplete in this header. Lives as long as the world's subsystem. */
    TSharedPtr<FRSLandscapeGrassControl> GrassControl;

    /** One sensor's cost in the capture under way (AfterSensorCaptured -> AfterSensorsCapture). */
    struct FSensorCostEntry
    {
        FString Name;
        FString TypeName;
        double  CostMs = 0.0;
    };
    // NOTE: the three members below are valid only during ONE capture. CaptureCosts is reset by
    // every capture (BeforeSensorsCapture), the tick's included; CaptureReport is PerformGlobalCapture's
    // (`capture`, the only capture with a report). bCaptureInProgress is held through both kinds:
    // PerformGlobalCapture sets it, and OnWorldTick holds it around the driver's Tick. A capture
    // started from inside a capture is not supported: CaptureManual refuses it with an error, and
    // PerformGlobalCapture ensures, does nothing and returns false.
    /** A world capture is under way: PerformGlobalCapture, or OnWorldTick's FSensorCaptureDriver::Tick. */
    bool bCaptureInProgress = false;
    /** The capture under way: its sensors' costs so far, in capture order. Reset per capture. */
    TArray<FSensorCostEntry> CaptureCosts;
    /** The capture under way: where its per-sensor report goes, or null (nobody asked). */
    TArray<FSensorCaptureReport>* CaptureReport = nullptr;

    // Lifecycle dispatch helpers
    void HandleActorSpawned(AActor* Actor);
    /** The lifecycle dispatch of a destroyed actor (OnActorRemoved, the label readers, its label records, the name
     *  index), on the actor's own OnDestroyed (bound by ArmActorDestroyDispatch).
     *  @param DestroyedActor  The actor whose OnDestroyed fired. */
    UFUNCTION()
    void HandleActorDestroyed(AActor* DestroyedActor);
    /** Call Fn on every live sensor of WorldSensors whose RescanPolicy is Subsystem, in registration
     *  order; prunes destroyed ones. Initialized or not, as world-driven sensors always were: a
     *  thermal sensor's init scan runs only when its bAutoLabelOnInit is set, and thermal's
     *  OnActorRemoved removes the actor's level whether the sensor is initialized or not.
     *  bSubsystemPolicyOnly = false reaches the other policies too (an explicit whole-world
     *  rescan: RescanAllSensors). */
    void ForEachWorldSensor(TFunctionRef<void(ISensorInterface&)> Fn, bool bSubsystemPolicyOnly = true);
};
