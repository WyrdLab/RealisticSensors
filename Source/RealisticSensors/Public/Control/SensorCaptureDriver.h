#pragma once

#include "CoreMinimal.h"
#include "Core/RsNameRegistry.h"          // ERsNameOwner
#include "Core/SensorExportUtils.h"       // FExportAccount, FExportQueueStats
#include "Core/SensorInterface.h"
#include "Core/SensorInterfaceUtils.h"   // FSensorFolderRefusal
#include "Core/SensorTimingTypes.h"
#include "Control/SensorCaptureCadence.h"
#include "Internationalization/LocKeyFuncs.h"   // FLocKeyMapFuncs: FString keys compared with case
#include "UObject/ObjectKey.h"
#include "SensorCaptureDriver.generated.h"

class FRsNameLedger;
class UWorld;

/**
 * ISensorCaptureDriverOwner
 *
 * What an FSensorCaptureDriver asks of whoever owns it (RS ADR-0039 decision 3): which sensors it
 * drives, what is extra around a capture, and what is extra at session end. A plain C++ interface, not a UInterface. The owner is
 * passed to each driver call that needs it rather than stored, so a copied driver never holds
 * another object's pointer.
 */
class REALISTICSENSORS_API ISensorCaptureDriverOwner
{
public:
    virtual ~ISensorCaptureDriverOwner() = default;

    /** The mode rule: does this owner's driver initialize, capture and close Sensor?
     *  (USensorWorldSubsystem: ControlMode World. USensorController: Group.)
     *  @param Sensor  A member sensor.
     *  @return True when this owner drives it. */
    virtual bool DrivesSensor(ISensorInterface& Sensor) const = 0;

    /** The owner's name at the head of the driver's log lines: WHICH owner, when there can be
     *  several ("SensorWorldSubsystem"; "SensorController on <actor>").
     *  @return The name, as above. */
    virtual FString GetCaptureDriverLogName() const = 0;

    /** WHERE this owner calls FSensorCaptureDriver::Capture from, as its session is configured now
     *  (RS ADR-0039 owner's decision 1) — what a sensor writes as `capture_point` in
     *  sensor_config.json (FSensorOutput::AddProvenance). USensorWorldSubsystem: "tick_start"
     *  (OnWorldTickStart, before the engine advances world time), or "on_request" in Manual mode
     *  (the `capture` RPC, between ticks). USensorController: "tick_pre_physics" /
     *  "tick_post_physics" (its component tick, after the engine advanced world time: the tick
     *  group IN FORCE, not the policy), or "on_request" under its Manual policy.
     *  NOTE: it labels the SESSION, not a frame: a CaptureNow made during a ticking controller
     *  session is labelled "tick_*", not "on_request".
     *  @return One of the labels above. */
    virtual const TCHAR* GetCapturePoint() const = 0;

    /** Who this owner is to the name registry: the world recorder or a Sensor Controller. Read at
     *  each write from the owner the driver is called with (FRsNameRegistry::WriteBy), never stored.
     *  @return The owner kind. */
    virtual ERsNameOwner GetNameOwner() const = 0;

    /** The ledger of names this owner's sessions write into (FRsNameLedger): where
     *  FSensorCaptureDriver::BeginSession notes the session's begin, and EndSession its end. Null:
     *  none — a driver held outside a game world, or a test owner. (USensorWorldSubsystem: its own.
     *  USensorController: its world's.)
     *  @return The ledger; nullptr by default. */
    virtual TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> FindNameLedger() { return nullptr; }

    /** Appended to the driver's "exports NOT flushed" Warning at session end: what the owner's
     *  caller is told of it, when it has a reply that says so (USensorWorldSubsystem: the
     *  stop_recording field). Empty by default.
     *  @return Text appended as it is, so it brings its own leading space; "" by default. */
    virtual const TCHAR* GetUnflushedStopNote() const { return TEXT(""); }

    /** Appended to the driver's "LOST n file(s)" Error at session end, on the same terms
     *  (USensorWorldSubsystem: the stop_recording field). Empty by default.
     *  @return Text appended as it is, so it brings its own leading space; "" by default. */
    virtual const TCHAR* GetSkippedExportsStopNote() const { return TEXT(""); }

    /** How this owner names its cadence in the driver's tick lines (FSensorCaptureDriver::Tick): the
     *  setting the step comes from, one step, and where the skip count is read. */
    struct FCadenceWords
    {
        const TCHAR* Setting;
        const TCHAR* Step;
        const TCHAR* SkipCount;
    };
    /** (USensorWorldSubsystem: FixedTimestep / timestep / timesteps_skipped. USensorController:
     *  CaptureInterval / interval / GetIntervalsSkipped().)
     *  @return The three words; by default Step / step / FSensorCaptureDriver::GetTimestepsSkipped(). */
    virtual FCadenceWords GetCadenceWords() const
    {
        return { TEXT("Step"), TEXT("step"), TEXT("FSensorCaptureDriver::GetTimestepsSkipped()") };
    }

    /** Does a capture happen when no member is there to capture (FSensorCaptureDriver::
     *  HasMembersToCapture is false)? True by default: USensorWorldSubsystem's frame has its own
     *  records (TrackedActors, FrameCosts). USensorController: false — no frame is counted and
     *  nothing is announced.
     *  @return True when a capture goes ahead with no member to capture. */
    virtual bool CapturesWithoutMembers() const { return true; }

    /** The folders of the owner's own per-frame files in a session (USensorWorldSubsystem: TrackedActors), which every
     *  session start (each numbers its frames from 0) looks into beside its sensors' folders for frames of an earlier
     *  recording (FSensorCaptureDriver::BeginSession's one Warning).
     *  @param InSessionRoot  The session's root folder.
     *  @param OutFolders     Receives the folders; none by default. */
    virtual void GetOwnFrameFolders(const FString& InSessionRoot, TArray<FString>& OutFolders) const {}

    /** The world this owner captures: where FSensorCaptureDriver::Capture finds the late-spawn
     *  rescans still pending (USensorWorldSubsystem::DispatchPendingRescans). Null: none — a test
     *  owner, or one outside a world — and no rescan is dispatched.
     *  @return The world; nullptr by default. */
    virtual UWorld* GetDriverWorld() const { return nullptr; }

    /** After the capture's timing record is made and before any member renders; may write into it
     *  (USensorWorldSubsystem: tracked actors, landscape grass -> Timing.LandscapeGrass).
     *  @param Timing  The capture's timing record, handed after this returns to the PerformCapture
     *                 of every session sensor (IsSessionSensor). */
    virtual void BeforeSensorsCapture(FSensorTimingInfo& Timing) {}

    /** Once per captured member, in capture order, right after its PerformCapture. CostMs is the
     *  game-thread wall span of that call. (USensorWorldSubsystem: the cost entry, the report.)
     *  @param Sensor        The member that was asked to capture.
     *  @param SensorObject  Its object (the component).
     *  @param bCaptured     What its PerformCapture returned.
     *  @param CostMs        Game-thread wall-clock milliseconds of that PerformCapture. */
    virtual void AfterSensorCaptured(ISensorInterface& Sensor, UObject* SensorObject, bool bCaptured, double CostMs) {}

    /** After the last member captured, before the frame counter moves on.
     *  (USensorWorldSubsystem: the FrameCosts record, the thermal solve consume.
     *  USensorController: keeps the timing record for OnCaptureComplete, which it broadcasts
     *  once Capture has returned.)
     *  @param Timing  The capture's timing record, as the members received it. */
    virtual void AfterSensorsCapture(const FSensorTimingInfo& Timing) {}

    /** Inside FSensorCaptureDriver::EndSession, after the sensors closed the session, the exports
     *  were flushed and the sinks were told, while the session still reads as active — the owner's
     *  own teardown. (USensorWorldSubsystem: landscape grass goes back to the engine, the
     *  skipped-timesteps summary.) */
    virtual void BeforeSessionStops() {}
};

struct FSensorCaptureDriver;

/**
 * FSensorExportClaims
 *
 * What the RUNNING sessions of every capture driver in one world hold, so that two drivers never
 * send two sensors' output to one destination. A driver sees only its own session's folders; each
 * USensorController runs its own driver and the world recorder another, and two actors that
 * resolve to one export name (two spawned copies of one Blueprint carry the same class-default
 * RS_Name) can be recorded by different owners. A claim is for what actually collides:
 *
 *   - the sensor's resolved export FOLDER, always: two drivers that resolve to one folder on disk
 *     overwrite each other's files whatever their sinks are;
 *   - for each sink in the sensor's list that addresses records by export name
 *     (ISensorSink::GetExportNameAddress — not the file sink), the ADDRESS that sink gives the
 *     sensor, in the sink's own spelling: the ros sink's topic prefix "/rs/<host>/<sensor>" is the
 *     same for two same-named actors whatever folder each writes, and for two names its
 *     sanitiser spells alike.
 *
 * So N copies of one Blueprint, each with a controller writing files under its OWN output root,
 * all record; with a name-addressed sink in the lists, or under one root, the second claimant is
 * refused exactly as a taken folder is inside one session (FSensorFolderRefusal), with one Error.
 * The claims are judged WITHIN a session as well as across drivers: two sensors of one session
 * that a listed sink gives one address (two names it spells alike) are two folders and one
 * destination, and the second is refused whole — its files too.
 *
 * One per world, held by USensorWorldSubsystem (GetExportClaims). A driver claims in
 * AssignSensorExportPath — when its session begins and when a sensor joins it; a name or a sink
 * list changed later is not looked at again by the running session — and releases when the sensor
 * leaves the session, when it was taken in and did not initialize, when the session ends, and when the driver
 * itself is destroyed. A claim
 * whose sensor was destroyed holds nothing. Folders compare without case, addresses with it.
 * Claim and ReleaseSensor: game thread. ReleaseDriver: any thread (a driver's destructor may run
 * on the garbage collector's).
 * Tests: RealisticSensors.Controller.ExportName.*.
 */
struct REALISTICSENSORS_API FSensorExportClaims
{
    struct FClaim
    {
        /** The sensor that holds the destination. A destroyed holder holds nothing. */
        TWeakObjectPtr<UObject> Sensor;
        /** The driver whose session holds it for that sensor. An identity only, never dereferenced. */
        const FSensorCaptureDriver* Driver = nullptr;
        /** That driver's ISensorCaptureDriverOwner::GetCaptureDriverLogName, for the refusal's Error. */
        FString Owner;
    };

    /** The key of a resolved export folder (absolute, normalized, lower case).
     *  @param Folder  The folder; a relative one is made absolute against the process's base dir
     *                 (FPaths::ConvertRelativePathToFull).
     *  @return "folder|" and the absolute, normalized folder in lower case. */
    static FString FolderKey(const FString& Folder);
    /** The key of the address a name-addressed sink gives a sensor (ISensorSink::GetExportNameAddress).
     *  The sink's name without case (an FName), the address with it.
     *  @param Sink     The sink's registered name.
     *  @param Address  The address that sink gives the sensor, in its own spelling.
     *  @return "sink|", the sink's name in lower case, "|" and the address as given. */
    static FString AddressKey(FName Sink, const FString& Address);

    /**
     * Take Key for Sensor in Driver's session. True: it is Sensor's (it was free, its holder was
     * destroyed, or Sensor already held it). False: a LIVE other sensor holds it — OutHeldBy says
     * which, nothing changed, and the caller refuses Sensor.
     * @param Key           A FolderKey or AddressKey spelling, compared with case.
     * @param Sensor        The sensor taking it.
     * @param Driver        The driver whose session takes it; an identity only.
     * @param OwnerLogName  That driver's owner's log name, kept for another claimant's refusal.
     * @param OutHeldBy     Set to the live holder's claim when false is returned; untouched on true.
     * @return True when Key is now Sensor's; false when a live other sensor holds it.
     */
    bool Claim(const FString& Key, UObject* Sensor, const FSensorCaptureDriver* Driver, const FString& OwnerLogName,
        FClaim& OutHeldBy);

    /** Drop everything Driver's session holds for Sensor (it left the session, or was refused part
     *  of the way). What another driver's session holds for the same sensor is left alone.
     *  Every claim whose holder was destroyed is dropped too, whoever's it was.
     *  @param Sensor  The sensor whose claims to drop.
     *  @param Driver  The driver whose session held them. */
    void ReleaseSensor(const UObject* Sensor, const FSensorCaptureDriver* Driver);

    /** Drop everything Driver holds (its session ended, or the driver is gone).
     *  @param Driver  The driver, by identity only: never dereferenced, no sensor looked at. */
    void ReleaseDriver(const FSensorCaptureDriver* Driver);

    /** Claims held by live sensors. Game thread.
     *  @return The number of keys whose holder is still alive. */
    int32 Num() const;

    /** The keys Sensor holds, sorted (FolderKey / AddressKey spellings): what a refused sensor
     *  must not have any of. Game thread.
     *  @param Sensor  The sensor.
     *  @return Its keys over every driver, in ascending order compared ignoring case (FString's
     *          operator<); empty when it holds none. */
    TArray<FString> GetKeysHeldBy(const UObject* Sensor) const;

private:
    mutable FCriticalSection Lock;
    /** Key -> its holder. Keys compare WITH case (FolderKey lower-cases its path). */
    TMap<FString, FClaim, FDefaultSetAllocator, FLocKeyMapFuncs<FClaim>> Claims;
};

/**
 * FSensorCaptureDriver
 *
 * One capture session over a set of member sensors (RS ADR-0039 decision 1): the members, the
 * folder each was given and the refusals, the session's state, frame counter and previous capture
 * time, the cadence, join and leave during a session, the metadata flush, one capture, and the
 * stop order. Owned by value; the owner (ISensorCaptureDriverOwner) says which sensors it drives
 * and supplies the extras around a capture and at session end, and decides WHEN in the tick the driver runs
 * (decision 4). A USTRUCT only so the member list stays visible to the garbage collector: hold it
 * as a UPROPERTY(Transient) member.
 *
 * Owned by USensorWorldSubsystem (the world recorder) and by each USensorController. Where the two
 * once differed the world recorder's rule is the one here (RS ADR-0039 decision 6).
 * Tests: RealisticSensors.CaptureDriver.* (the owner hooks, the recorded session set); every session
 * behaviour is covered through its owners (RealisticSensors.WorldSubsystem.*, .Export.*,
 * .CaptureTime.*, RealisticSensors.Controller.*).
 */
USTRUCT()
struct REALISTICSENSORS_API FSensorCaptureDriver
{
    GENERATED_BODY()

    /** A driver that goes away with its session still running (its owner was destroyed with no
     *  EndPlay, so no EndSession) gives back what the session held, and ends the session in the
     *  ledger of names: nothing else would, and its sensors may outlive it. Touches no UObject (it
     *  may run on the garbage collector's thread).
     *  Tests: RealisticSensors.Controller.ExportName.DriverDestroyedReleasesClaims,
     *  RealisticSensors.Names.Ledger.DestroyedDriverEndsItsSession. */
    ~FSensorCaptureDriver();

    // ========================================================================
    // Members
    // ========================================================================

    /**
     * Add Sensor to the members. False (nothing added) when it is null or already a member. During
     * a session a driven sensor joins it: it is given its folder, then initialized — or, when
     * already initialized, has the session opened. A sensor that LEFT the running session does not
     * join it again: it is a member outside that session (a Warning says so) and the next
     * BeginSession takes it.
     * @param Owner   This driver's owner: says whether it drives Sensor.
     * @param Sensor  The sensor to add.
     * @return True when it was added as a member (also when it is refused for the running session,
     *         or left it and is kept out); false when it is null or already a member.
     */
    bool AddSensor(ISensorCaptureDriverOwner& Owner, const TScriptInterface<ISensorInterface>& Sensor);

    /** A sensor the RUNNING session holds leaves it: the session is closed for it
     *  (OnRecordingSessionEnded: its in-flight tail drained, its final session_stats written),
     *  whatever its ControlMode says by then; its folder and claims are freed, and it is no longer
     *  held, captured or closed by this session, nor can it rejoin it (AddSensor). It stays a member
     *  and in the session's taken-in set until it is removed. RemoveSensor calls it, and so does
     *  ISensorInterface::ShutdownSensor (through its owner, FSensorInterfaceUtils::
     *  LeaveRunningSession). A no-op for a sensor the running session does not hold.
     *  @param Sensor  The sensor leaving; null does nothing. */
    void LeaveSession(const TScriptInterface<ISensorInterface>& Sensor);

    /** Remove Sensor from the members. During a session a sensor the session took in leaves it
     *  first (LeaveSession) BEFORE removal. Its refusal, if any, is dropped.
     *  @param Owner   This driver's owner, named in the log line.
     *  @param Sensor  The sensor to remove; null, or one not a member, changes no membership. */
    void RemoveSensor(ISensorCaptureDriverOwner& Owner, const TScriptInterface<ISensorInterface>& Sensor);

    /** Drop every member, with no session close (the owner is going away). */
    void ClearSensors() { Sensors.Empty(); }

    /** Every member, destroyed ones included until the next prune.
     *  @return The members: in registration order until Capture drops a destroyed one, which
     *          moves the last member into its place (RemoveAtSwap). */
    const TArray<TScriptInterface<ISensorInterface>>& GetSensors() const { return Sensors; }

    /** Members, destroyed ones included until the next prune.
     *  @return That count. */
    int32 GetSensorCount() const { return Sensors.Num(); }

    /** Sensors refused for the current (or last) session because their folder, or the address a
     *  listed name-addressed sink gives them, was taken in it or held by another driver's running
     *  session (FSensorFolderRefusal, FSensorExportClaims), in refusal order. They persist
     *  until the next BeginSession (a refused sensor that is removed is dropped at once).
     *  @return The refusals, oldest first; empty when none. */
    const TArray<FSensorFolderRefusal>& GetFolderRefusals() const { return FolderRefusals; }

    /** This sensor's refusal in the current session, or null (it is recorded, or not a member).
     *  @param Sensor  The sensor component; null finds nothing.
     *  @return Its refusal in the current (or last) session; nullptr when it has none. */
    const FSensorFolderRefusal* FindFolderRefusal(const UObject* Sensor) const;

    /** THE definition of session membership: the current (or last) session took this sensor in
     *  (SessionSensors: it was driven and its folder was free when the session began or when it
     *  joined), it has not left it (LeaveSession), and it is initialized. The session is opened, captured and closed on exactly these,
     *  whatever a sensor's ControlMode says by now.
     *  @param Sensor  The sensor.
     *  @return True when all three hold; false for null. */
    bool IsSessionSensor(const TScriptInterface<ISensorInterface>& Sensor) const;

    /** Where every member stands in the current (or last) session. The four cases exclude each
     *  other and add up to Members. */
    struct FSessionMemberCount
    {
        int32 Members = 0;
        /** IsSessionSensor: the session took it in and it is initialized — what is captured. */
        int32 Held = 0;
        /** Refused for the session: its folder, or its address in a name-addressed sink, was taken. */
        int32 Refused = 0;
        /** Taken in, but not initialized (its InitializeSensor did not take, or it was shut down:
         *  it then left the session too). */
        int32 NotInitialized = 0;
        /** Not taken in: the owner does not drive it (its control mode names another owner), or it
         *  left the running session and registered again. */
        int32 NotTakenIn = 0;
    };
    /** Count where every member stands in the current (or last) session (FSessionMemberCount).
     *  @return The counts; destroyed members not yet pruned are not counted. */
    FSessionMemberCount CountSessionMembers() const;

    /** The members of FSessionMemberCount::NotInitialized: taken in by the current (or last) session and not
     *  initialized, whatever the reason (an InitializeSensor that did not take -- a sensor refused for another
     *  data asset or tag prefix than its world's, RS ADR-0051 --, or a shutdown). The start_recording and get_recording_status replies'
     *  not_initialized_sensors. Test: RealisticSensors.Api.StartRecording.NotInitializedSensorsListed.
     *  @return Those sensors, in member order; empty when none. */
    TArray<const UObject*> GetNotInitializedMembers() const;

    /** Is there a member a capture has to look at: any member but one that left the running
     *  session and registered again (AddSensor) — such a member is outside the session by rule,
     *  so an owner with nothing else has nothing to capture, exactly as with no member at all.
     *  (A member that is merely not captured — shut down, refused, not taken in — still counts:
     *  Capture names it.) Tests: RealisticSensors.Controller.Driver.LeftMemberAloneIsNoCapture,
     *  .CaptureDoesNotInitialize.
     *  @return True when such a member exists; false with no live member. */
    bool HasMembersToCapture() const;

    /** A session is RUNNING, it took this sensor in, and the sensor has not left it — initialized
     *  or not: a sensor asks while its InitializeSensor runs (sensor_config.json), and until its
     *  OnRecordingSessionEnded has returned (LeaveSession marks it left after). What makes this driver the one that drives the sensor, whatever its ControlMode
     *  says by now (FSensorInterfaceUtils::FindCaptureDriver).
     *  @param Sensor  The sensor component.
     *  @return True when a session runs and holds it, as above. */
    bool HoldsInRunningSession(const UObject* Sensor) const;

    /** The host name the RUNNING session admitted this sensor under — the one read its folder and
     *  claims were built from (AssignSensorExportPath) — or null: no session runs, the sensor was not
     *  admitted (refused, left, never taken in), or it has no host. Every record of a sensor the
     *  session holds carries it (S13 of the name registry: FSensorOutput's FillSensorIdentity), from
     *  the sensor_config.json its InitializeSensor writes to its session-end restatement, whatever
     *  its host's tags say meanwhile. Game thread.
     *  Test: RealisticSensors.Names.Lock.HostNameIsTheFolders.
     *  @param Sensor  The sensor component.
     *  @return The host name; nullptr in the cases above. */
    const FString* FindHostName(const UObject* Sensor) const;

    // ========================================================================
    // Session
    // ========================================================================

    /**
     * Open a session rooted at InSessionRoot, in this order: the per-session sets are cleared and
     * the frame counter, the previous capture time and the cadence reset; the sinks are told
     * (FSensorOutput::NotifySessionStarted(Sinks, SinkOwner, ...)); destroyed members are pruned;
     * every driven member is given its folder (or refused) — which takes it into the session —,
     * initialized if needed and has its frame counter set to 0 (every session numbers its frames
     * from 0, as the driver's own frame number does); then the session is opened on every
     * initialized sensor it took in.
     * @param Owner             This driver's owner: which members it drives, its name ledger.
     * @param InSessionRoot     The folder the session writes under.
     * @param InSessionId       The session's id, handed to the sinks.
     * @param WorldNow          World time in seconds at the start; the cadence measures from it.
     * @param Sinks            The sinks told the session started.
     * @param SinkOwner         The object the sinks key the session to (passed through to
     *                          FSensorOutput::NotifySessionStarted).
     * @param InBacklogPolicy   The session's backlog policy (ESensorBacklogPolicy), fixed for the session: handed to
     *                          every sensor the session takes in (ISensorInterface::SetSessionBacklogPolicy) before it
     *                          is given its folder, initialized or has the session opened, and to every sensor that
     *                          joins later (AddSensor). Default Wait.
     * @return the driven, not refused members that are initialized.
     */
    int32 BeginSession(ISensorCaptureDriverOwner& Owner, const FString& InSessionRoot, const FString& InSessionId,
        double WorldNow, const TArray<FName>& Sinks, const UObject* SinkOwner,
        ESensorBacklogPolicy InBacklogPolicy = ESensorBacklogPolicy::Wait);

    /**
     * End the running session, in this order: every initialized sensor the session took in closes
     * it (OnRecordingSessionEnded), the queued exports are flushed (5 s), what the export queue
     * did during the session is totalled (GetExportAccount; ONE Error naming the session and the
     * count when it refused files, one Log line when the game thread waited for it), the sinks are told,
     * Owner.BeforeSessionStops runs, and only then is IsSessionActive() false and is what the
     * session held free for another driver (FSensorExportClaims). Returns whether the
     * flush drained. Root, id, frame count and skip counts keep their final values until the next
     * BeginSession. With no session running it does nothing (an ensure) and returns true.
     * NOTE: the session reads as active through all of it, the owner's hook included — the owner's
     * own teardown (USensorWorldSubsystem: landscape grass) runs against a running session.
     * Test: RealisticSensors.CaptureDriver.SessionActiveInsideStopHook (and that the hook runs
     * AFTER the sinks were told).
     * @param Owner      This driver's owner: its stop notes and BeforeSessionStops.
     * @param Sinks      The sinks told the session ended.
     * @param SinkOwner  The object the sinks key the session to, as given to BeginSession.
     * @return True when the export flush drained within 5 s (and with no session running).
     */
    bool EndSession(ISensorCaptureDriverOwner& Owner, const TArray<FName>& Sinks, const UObject* SinkOwner);

    /** Whether a session is running.
     *  @return True from BeginSession until EndSession turns it off, at its very end. */
    bool IsSessionActive() const { return bSessionActive; }
    /** The running session's key, unique in the process (FSensorSinkSession::SessionKey: what the
     *  sinks are told, and what a record of one of its sensors carries); 0 with no session running.
     *  @return That key, or 0. */
    uint64 GetSessionKey() const { return bSessionActive ? SessionKey : 0; }
    /** The running or the last session's key (0 before the first): what a reply about the session
     *  just stopped asks the ledger with (FRsNameLedger::GetSessionBeganSeq).
     *  @return That key, or 0. */
    uint64 GetLastSessionKey() const { return SessionKey; }

    /** The folder the current (or last) session writes under.
     *  @return The session root as given to BeginSession; empty before the first. */
    const FString& GetSessionRoot() const { return SessionRoot; }

    /** FSensorExportClaims::FolderKey of the current (or last) session root: the namespace its writes land in (FRsNameWrite::Namespace).
     *  @return That key; empty before the first session. */
    const FString& GetNameNamespace() const { return NameNamespace; }

    /** The current (or last) session's id, as given to BeginSession.
     *  @return The id; empty before the first session. */
    const FString& GetSessionId() const { return SessionId; }

    /** The current (or last) session's backlog policy, as given to BeginSession.
     *  @return That policy; Wait before the first session. */
    ESensorBacklogPolicy GetBacklogPolicy() const { return BacklogPolicy; }

    /**
     * Frames the current (or last) session's sensors dropped whole under its Drop backlog policy
     * (ISensorInterface::GetFramesDroppedByBacklogPolicy): every sensor's count taken where the session closed for it
     * (EndSession, LeaveSession), plus, while the session runs, the count so far of each sensor it still holds. What
     * the stop_recording and get_recording_status replies carry as `frames_dropped_by_policy`. Not a loss: the session
     * asked for them.
     * @return That total; 0 before the first session and under Wait.
     */
    int64 GetFramesDroppedByBacklogPolicy() const;

    /** Captures made in the current (or last) session — the frame number the NEXT capture hands out.
     *  @return That count; 0 before the first capture of a session. */
    int64 GetFrameNumber() const { return FrameNumber; }

    /**
     * What the export queue (FSensorExportUtils, bounded at MaxPendingExports) did while the
     * current session ran, or over the whole of the last one (RS ADR-0041): FilesSkipped — files
     * it refused, which are NOT on disk — and Waits / WaitMs — how often and how long the game
     * thread waited for a slot, the cost of not losing them. Zeros before any session.
     * NOTE: the queue is process-wide, so this is everything in the session's SPAN: with two
     * sessions open at once (two worlds, a world and a controller) each also counts the other's.
     * A sensor's own share is its sensor_config.json `session_stats`.
     * @return The running session's account so far, or the last session's final one.
     */
    FExportAccount GetExportAccount() const;


    // ========================================================================
    // Cadence and capture
    // ========================================================================

    /**
     * One tick of the owner, at world time WorldNow — the owner decides WHEN in the engine tick it
     * calls this (RS ADR-0039 decision 4: USensorWorldSubsystem at tick start, USensorController in
     * its component tick) and which cadence Mode its own setting maps to; the rest is here, in this
     * order:
     *   1. the metadata flush (FlushSensorMetadata), every tick, recording or not;
     *   2. with no session running, nothing more;
     *   3. a FixedStep whose Step is not valid (IsValidCadenceStep) captures nothing and is not owed
     *      (a Rebase), with ONE Error per session naming the owner's setting (GetCadenceWords);
     *   4. the cadence (FSensorCaptureCadence::Tick) against this session's previous capture —
     *      Manual is a Rebase —, and steps it dropped are said: a Warning the first time in a
     *      session, Verbose after;
     *   5. when the cadence says so, Capture(Owner, WorldNow, bSynchronous).
     * @param Owner         This driver's owner.
     * @param WorldNow      World time in seconds at this tick.
     * @param Mode          The cadence mode the owner's setting maps to.
     * @param Step          FixedStep's step in world seconds; ignored by the other modes.
     * @param bSynchronous  Passed to Capture.
     */
    void Tick(ISensorCaptureDriverOwner& Owner, double WorldNow, ESensorCadenceMode Mode, float Step, bool bSynchronous);

    /** FixedStep's precondition: Step is finite and >= USensorWorldSubsystem::MinFixedTimestep.
     *  @param Step  The step, in seconds.
     *  @return True when it is valid. */
    static bool IsValidCadenceStep(float Step);

    /** Does Folder, or a folder below it, hold a frame file of an earlier recording: a file whose name before its
     *  extension is all digits, six or more (BuildExportFilePath's NNNNNN)? sensor_config.json, the session marker and
     *  the tables are no frame files. Asked once per folder at a start, never per frame: a folder that does not exist
     *  costs one check, and the walk stops at the first frame file. The ONE test of a used folder: BeginSession asks it
     *  per sensor folder and per owner frame folder (its Warning), USensorWorldSubsystem::StartRecordingSession once
     *  for the session folder (its refusal).
     *  @param Folder  The folder to look into; empty or absent holds nothing.
     *  @return True when a frame file was found at any depth. */
    static bool HoldsFrameFiles(const FString& Folder);

    /** The owner did not run Tick for a while and that world time is not owed
     *  (FSensorCaptureCadence::Rebase): a controller resumed from Paused.
     *  @param WorldNow  World time in seconds the next Tick measures its advance from. */
    void RebaseCadence(double WorldNow) { Cadence.Rebase(WorldNow); }

    /** Steps the cadence dropped since BeginSession (FSensorCaptureCadence::GetTotalSkipped) — the
     *  ONE skip count of a session.
     *  @return That count; the last session's after it ended, until the next BeginSession. */
    int64 GetTimestepsSkipped() const { return Cadence.GetTotalSkipped(); }

    /**
     * One capture of every session sensor (IsSessionSensor), at world time WorldNow, in this
     * order: nothing at all when there is no member to capture and the owner does not capture
     * without one (Owner.CapturesWithoutMembers); the late-spawn rescans still pending in the
     * world (USensorWorldSubsystem::DispatchPendingRescans, in Owner.GetDriverWorld(): an actor
     * spawned since the world tick's own dispatch is captured labelled); the metadata flush; the timing
     * record (FSensorTimingInfo::AtCapture with this
     * session's frame number and previous capture, bSynchronous as given);
     * Owner.BeforeSensorsCapture; each session sensor's PerformCapture, last registered first, each
     * followed by Owner.AfterSensorCaptured; Owner.AfterSensorsCapture; then the frame number
     * moves on. It initializes nothing: a member is initialized when the session begins or when
     * it joins. A member the owner drives that is NOT captured — the session did not take it in,
     * or it is no longer initialized — is named in ONE Warning per sensor per session (a member
     * refused for its folder was already reported as that).
     * Needs a running session: with none it does nothing (an ensure) — the owners refuse first.
     * @param Owner         This driver's owner: its hooks around the capture.
     * @param WorldNow      World time in seconds of the capture instant.
     * @param bSynchronous  Written into the timing record every session sensor's PerformCapture
     *                      receives (FSensorTimingInfo::bSynchronous; RS ADR-0035).
     */
    void Capture(ISensorCaptureDriverOwner& Owner, double WorldNow, bool bSynchronous);

private:
    /** ISensorInterface::FlushDeferredMetadata on every initialized, not refused member that has not
     *  left the running session. Tick runs it every tick; Capture runs it first. */
    void FlushSensorMetadata();

    /** Tick already said this session's step is not valid. Reset by BeginSession. */
    bool bInvalidStepLogged = false;

    /** The members, in registration order. */
    UPROPERTY(Transient)
    TArray<TScriptInterface<ISensorInterface>> Sensors;

    /** Sensors the current session had taken in that left it while it ran (LeaveSession: shut
     *  down, or removed) — initialized or not at that moment. A left sensor is not held
     *  (IsHeldInSession); AddSensor keeps one that registers again out of that session (members
     *  only) until the next BeginSession clears the set. */
    TSet<TWeakObjectPtr<UObject>> SensorsLeftSession;

    /** Sensors the current session took in: driven members given a folder in it, at BeginSession
     *  or when they joined. Two things are decided by it. (1) Folder collisions: these are the
     *  only sensors a new sensor's folder can collide with (another sensor's OutputPath may be a
     *  PREVIOUS session's). (2) Who closes the session: THIS, not the sensor's current
     *  ControlMode — detach_sensor sets Manual before it destroys the component, and a mode can be
     *  written directly — and, with it, who is captured (IsSessionSensor). Only sensors the owner drives enter it, so a World sensor
     *  registered with a controller but driven by the world recorder is never in the controller's
     *  — exactly one owner closes each session. A sensor that LEFT (SensorsLeftSession) stays here
     *  until it is removed, and is held by neither question (IsHeldInSession); cleared by
     *  BeginSession.
     *  Test: RealisticSensors.CaptureDriver.SessionMembershipIsRecorded. */
    TSet<TWeakObjectPtr<UObject>> SessionSensors;

    /** The session took Sensor in (SessionSensors) and it has not left (SensorsLeftSession): what
     *  the folder collisions, the capture and the close count, running session or last one. */
    bool IsHeldInSession(const UObject* Sensor) const;

    /** See FindHostName: filled where a sensor is taken into SessionSensors (and only for one with a
     *  host), an entry removed where it leaves (LeaveSession) or is removed; emptied by BeginSession and at the end of EndSession. */
    TMap<TObjectKey<UObject>, FString> HostNames;

    /** See GetFolderRefusals. */
    TArray<FSensorFolderRefusal> FolderRefusals;

    /** A sensor this session took in that did not initialize: what the session claimed for it goes back
     *  (FSensorExportClaims::ReleaseSensor); it writes nothing there.
     *  @param Sensor  The sensor. */
    void ReleaseClaimsOfUnstarted(const UObject* Sensor);

    /** Where one member stands in the current (or last) session: the four cases of FSessionMemberCount. */
    enum class EMemberStanding : uint8 { Held, Refused, NotInitialized, NotTakenIn };
    /** The one classification CountSessionMembers and GetNotInitializedMembers share.
     *  @param Sensor  A live member.
     *  @return Its standing. */
    EMemberStanding StandingOf(const TScriptInterface<ISensorInterface>& Sensor) const;

    bool bSessionActive = false;
    FString SessionRoot;
    /** See GetNameNamespace. */
    FString NameNamespace;
    FString SessionId;
    /** This driver, and the session it runs, as numbers no other driver or session in the
     *  process has (FSensorSinkSession::OwnerKey / SessionKey): a sink keeps per-session state on
     *  them, since two drivers may run sessions in one folder. Not properties: a copy of the
     *  struct's properties does not copy a driver's identity. */
    uint64 DriverKey = NewKey();
    uint64 SessionKey = 0;
    static uint64 NewKey();
    int64 FrameNumber = 0;

    /** See GetBacklogPolicy. Not a property: a session's setting, set by BeginSession. */
    ESensorBacklogPolicy BacklogPolicy = ESensorBacklogPolicy::Wait;
    /** The policy drops of the sensors the session has closed for so far (CloseSessionFor). Reset by BeginSession. */
    int64 FramesDroppedByPolicyOfClosed = 0;
    /** The sensors whose counts are in FramesDroppedByPolicyOfClosed: not counted again while the session still reads
     *  as running (EndSession closes every sensor before it stops). Cleared by BeginSession. */
    TSet<TWeakObjectPtr<UObject>> SensorsClosedThisSession;

    /** FSensorExportUtils' process totals when the session began. */
    FExportQueueStats ExportStatsAtBegin;
    /** GetExportAccount of the last ended session (set by EndSession). */
    FExportAccount ExportAccountAtEnd;

    /** The export queue's process totals now, less ExportStatsAtBegin. */
    FExportAccount ExportAccountSinceBegin() const;

    /** World time (ns) of the previous Capture of the CURRENT session; INDEX_NONE = none yet.
     *  Reset by BeginSession (ADR-0034): a session's first frame has no interval, in direct and
     *  reattach alike — the tracked actors are rediscovered there too, so no previous pose survives
     *  into the session either. */
    int64 PreviousCaptureNs = INDEX_NONE;

    /** When to capture, from the world time at each tick of the owner. Reset by BeginSession. */
    FSensorCaptureCadence Cadence;

    /** False: the sensor is REFUSED for this session — a sensor of this session, or of ANOTHER
     *  driver's running session, already holds its folder or the address one of its
     *  name-addressed sinks gives it (recorded in FolderRefusals; its OutputPath is left as it
     *  was). */
    bool AssignSensorExportPath(ISensorCaptureDriverOwner& Owner, ISensorInterface* Sensor, UObject* SensorObj);

    /** Record the sensor's host name as written by this session (FRsNameRegistry::NameForWriting,
     *  writer SensorHost, with the name-addressed sinks in its list) — called where a sensor joins
     *  the session (IsSessionSensor), at BeginSession and in AddSensor. The name is the one the
     *  session admitted it under (FindHostName), not its tags read again. Nothing for no host. */
    void NoteHostWritten(const ISensorCaptureDriverOwner& Owner, const TScriptInterface<ISensorInterface>& Sensor);

    /** The world claims this driver last claimed in (FSensorExportClaims): what EndSession and
     *  the destructor release from. Weak: the claims live and die with the world's subsystem. */
    TWeakPtr<FSensorExportClaims, ESPMode::ThreadSafe> ClaimedIn;

    /** The ledger this driver's running session is noted in (ISensorCaptureDriverOwner::FindNameLedger,
     *  read at BeginSession): what EndSession and the destructor end it in. Weak: the ledger lives
     *  and dies with the world's subsystem. */
    TWeakPtr<FRsNameLedger, ESPMode::ThreadSafe> NamesNotedIn;

    /** Drop members whose object was destroyed. */
    void CleanupInvalidSensors();

    /** Sensors whose OnRecordingSessionEnded is running (CloseSessionFor): LeaveSession does not
     *  close them again. */
    TSet<TWeakObjectPtr<UObject>> SensorsClosing;

    /** OnRecordingSessionEnded on Sensor, marked in SensorsClosing while it runs: the one close of
     *  EndSession and LeaveSession. Then its policy drops are added to FramesDroppedByPolicyOfClosed and it is given
     *  the Wait policy back (a capture outside a session waits). */
    void CloseSessionFor(const TScriptInterface<ISensorInterface>& Sensor);

    /** Driven members Capture already named as not captured in the current session (its Warning
     *  is once per sensor per session). Cleared by BeginSession. */
    TSet<TWeakObjectPtr<UObject>> SensorsWarnedNotCaptured;

    /** Capture's Warning for a member that is not a session sensor although the owner drives it
     *  and its folder was not refused; silent for any other member, and the second time. */
    void WarnIfDrivenButNotCaptured(ISensorCaptureDriverOwner& Owner, const TScriptInterface<ISensorInterface>& Sensor);
};
