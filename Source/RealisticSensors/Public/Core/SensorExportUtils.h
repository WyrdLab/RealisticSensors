// ==========================================================================
// RealisticSensors Plugin - Sensor Export Utilities
// ==========================================================================
//
// PURPOSE:
//   Static utility class for sensor file export operations. Provides
//   centralized path building, async file export with backpressure
//   control, and format-specific encoding.
//
// CONTENTS:
//   - SENSOR_FRAME_NUMBER_PADDING: Frame number format constant
//   - FExportQueueStats: Queue statistics struct
//   - FExportAccount / FScopedExportAccount: who the queue's refusals are counted for
//   - FSensorExportUtils: Static utility class
//
// KEY FEATURES:
//   1. ASYNC FILE EXPORT, ORDERED PER FILE
//      - Exports run on the plugin's own thread pool (rs.Export.Threads; RS ADR-0041), not
//        the engine's; a synchronous write (a record's bSynchronous) runs on the caller's thread
//      - Writes to one file land in submission order; different files run in parallel
//      - Automatic directory creation
//
//   2. BACKPRESSURE CONTROL (RS ADR-0041)
//      - MaxPendingExports limits queue depth (default: 100)
//      - When the queue is full the GAME thread WAITS for a slot (up to ExportWaitSeconds):
//        capture slows to the rate files reach disk, and nothing is lost. The wait is counted
//        (`export_waits` / `export_wait_ms`).
//      - A file is skipped only when that wait runs out (an Error), or at once when the
//        submitter is another thread (a Warning) — and COUNTED: in the process totals
//        (GetQueueStats), for the session that was running (stop_recording `exports_skipped`)
//        and for the sensor that submitted it (sensor_config.json `session_stats.files_skipped`)
//      - Prevents unbounded memory growth during high-frequency capture
//
//   3. CENTRALIZED PATH BUILDING
//      - Consistent frame number formatting (6-digit zero-padded)
//      - Sanitized actor/component names for filesystem safety
//
// THREAD SAFETY:
//   
//    Method                     Thread Safety                              
//   â”¼
//    Write*() (FFileSink's)     Call from game thread; work on the export pool
//                               (bSynchronous: on the calling thread). The game
//                               thread may BLOCK up to ExportWaitSeconds on a full
//                               queue; any other thread never waits (it skips)
//    BuildExportFilePath()      Thread-safe (pure function)                
//    GetComponentExportName()   Call from game thread only
//    GetQueueStats()            Thread-safe (atomic reads)                 
//    FlushPendingExports()      Call from game thread; blocks until done   
//   
//
// USAGE EXAMPLES:
//   // An image is not written from here by a sensor: the sensor emits a record and the file
//   // sink writes it (a frame's computing fills an FSensorFrameRecord, which FSensorFramePipeline
//   // hands to FSensorOutput::EmitFrameImage at the frame's delivery):
//   FSensorFrameRecord& Image = Output.Records.Emplace_GetRef(FSensorPayload::MakeLdr(MoveTemp(Pixels)));
//   Image.Channel = "rgb";
//   Image.Extension = "png";
//   Image.Encoding = ESensorPixelEncoding::Bgra8Color;
//   
//   // JSON metadata is a record too (the bases emit it: ISensorInterface::ExportFrameMetadata):
//   FSensorOutput::Emit(*this, FSensorOutput::MakeFrameRecord(*this, TimingInfo, "metadata", "json",
//       FSensorPayload::MakeText(Builder.ToJSON(true))));
//   
//   // Check queue health:
//   FExportQueueStats Stats = FSensorExportUtils::GetQueueStats();
//   if (Stats.TotalExportsSkipped > 0) { /* files were lost: reduce capture rate */ }
//   
//   // Ensure all exports complete before shutdown:
//   FSensorExportUtils::FlushPendingExports(5.0f);
//
// FRAME NUMBER FORMAT:
//   6-digit zero-padded: 000000, 000001, ..., 999999
//   Supports ~9.25 hours at 30 fps, or ~4.6 hours at 60 fps
//   Change SENSOR_FRAME_NUMBER_PADDING to increase if needed.
//
// RELATED FILES:
//   - SensorOutputTypes.h: EImageExportFormat enum
//   - SensorBase.h: Uses ExportSensorConfig(), ExportFrameMetadata()
//   - CameraSensorBase.h: Uses for image export
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include <atomic>
#include "Core/SensorOutputTypes.h"
#include "Core/SensorSink.h"
#include "SensorExportUtils.generated.h"

class FJsonObject;

/** 
 * Frame number zero-padding width.
 * 
 * 6 digits supports:
 * - 999,999 frames maximum
 * - ~9.25 hours at 30 fps
 * - ~4.6 hours at 60 fps
 * - ~2.3 hours at 120 fps
 */
static constexpr int32 SENSOR_FRAME_NUMBER_PADDING = 6;

/**
 * FExportQueueStats
 * 
 * Export queue statistics for monitoring and diagnostics.
 * Each value is read atomically on its own, so together they are close to one moment, not
 * exactly one (FSensorExportUtils::GetQueueStats).
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FExportQueueStats
{
    GENERATED_BODY()

    /** 
     * Current number of pending exports.
     * High values indicate disk I/O bottleneck or capture rate too high.
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 PendingExports = 0;

    /** 
     * Total exports completed since startup.
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 TotalExportsCompleted = 0;

    /** 
     * Total exports skipped due to queue full, since startup. Each is a file that was never
     * written. Non-zero indicates capture rate exceeds disk write speed. A capture session
     * reports its own share (FSensorCaptureDriver::GetExportAccount).
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 TotalExportsSkipped = 0;

    /**
     * Times the game thread found the queue full and waited for a slot, since startup
     * (counted as the wait begins). Non-zero: capture ran faster than files reach disk and
     * was slowed to that rate.
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 TotalExportWaits = 0;

    /** Total time those waits took, in milliseconds (added as each wait ends). */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    double TotalExportWaitMs = 0.0;

    /** 
     * Peak queue depth observed (high-water mark).
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 PeakQueueDepth = 0;
};

/**
 * FExportAccount
 *
 * What the export queue did to the files ONE submitter handed it — a sensor over a session
 * (sensor_config.json `session_stats`), or everything submitted in a capture session's span
 * (FSensorCaptureDriver::GetExportAccount). RS ADR-0041. The process totals (FExportQueueStats)
 * count every submission whoever made it.
 */
struct REALISTICSENSORS_API FExportAccount
{
    /** Files the queue refused because it was full (MaxPendingExports): not written. */
    int64 FilesSkipped = 0;
    /** Times the game thread waited for a slot in a full queue. */
    int64 Waits = 0;
    /** Total time those waits took, ms: what backpressure cost the game thread. */
    double WaitMs = 0.0;
};

/**
 * FScopedExportAccount
 *
 * While in scope, what the export queue does to the files THIS THREAD submits is counted in
 * Account as well as in the process totals. A sensor opens one around the code that exports
 * its frames (its capture, its session-end drain), so every file it submits there — through
 * the file sink — is attributed to it without the queue knowing
 * about sensors. Scopes nest; the innermost one counts. Account must outlive the scope.
 */
class REALISTICSENSORS_API FScopedExportAccount
{
public:
    explicit FScopedExportAccount(FExportAccount& Account);
    ~FScopedExportAccount();

    FScopedExportAccount(const FScopedExportAccount&) = delete;
    FScopedExportAccount& operator=(const FScopedExportAccount&) = delete;

private:
    FExportAccount* Previous = nullptr;
};

/** What an actor's tags say about its RS_Name (FRsNameTags::Status). */
enum class ERsNameTagStatus : uint8
{
    /** No tag carries the RS_Name key at all: the actor was never named. */
    None,
    /** The first non-empty value is a safe folder name: it is the actor's name. */
    Valid,
    /** The first non-empty value is not a safe folder name (IsSafePathName): refused as identity. */
    Unsafe,
    /** Tags carry the key, and none has a value: each does not parse, or parses empty. */
    Malformed,
};

/**
 * FRsNameTags
 *
 * An actor's RS_Name tags as they stand, read by FSensorExportUtils::ReadRsNameTags with no side
 * effect: nothing is logged and nothing is remembered. The resolver (GetRsActorName) is this read
 * plus its two once-per-actor log lines, so what a caller learns here is what the resolver decides.
 *
 * Tags are walked in tag order. A tag that carries the key with an EMPTY value is passed over and
 * the walk goes on; the FIRST non-empty value decides — Valid, or Unsafe — and no later tag changes
 * that ("RS_Name=bad name" then "RS_Name=Good" is Unsafe). A tag "carries the key" when ParseRsTag
 * accepts it for RS_Name or IsMalformedRsTag says it meant to ("RS_Name", "RS_Name =X", "RS_NameX").
 *
 * Status, Name and RefusedValue are the same at either read depth (ERsNameTagRead). TagCount and
 * Values are filled ONLY by the full read (AllTags); the read that stops at the decision leaves
 * them 0 and empty.
 */
struct REALISTICSENSORS_API FRsNameTags
{
    ERsNameTagStatus Status = ERsNameTagStatus::None;

    /** Valid only: the name, as GetRsActorName returns it. */
    FString Name;

    /** Unsafe only: the value that was refused. */
    FString RefusedValue;

    /** AllTags read only: tags that carry the RS_Name key, well-formed or not. More than one is
     *  legal to read (the first non-empty value decides) and is what a stale tag beside a new one
     *  looks like. */
    int32 TagCount = 0;

    /** AllTags read only: one entry per such tag, in tag order — its value, trimmed; empty for a
     *  tag that parses to an empty value and for one that does not parse. Values.Num() == TagCount. */
    TArray<FString> Values;
};

/** How far FSensorExportUtils::ReadRsNameTags walks an actor's tags. */
enum class ERsNameTagRead : uint8
{
    /** Stop at the tag that decides (the first non-empty value). What the resolver uses: it runs
     *  per tracked actor per frame (FRsNameRegistry::NameForWriting), so it reads no tag it does not need and
     *  fills neither TagCount nor Values. */
    Decision,
    /** Every tag: the same decision, plus TagCount and Values. */
    AllTags,
};

/**
 * FSensorExportUtils
 *
 * Static utility class for sensor file export operations.
 * 
 * DESIGN NOTES:
 * - All export methods use move semantics (data is moved, not copied)
 * - Exports run on the plugin's export pool; game thread returns immediately
 * - Backpressure: when queue is full the game thread waits for a slot (ExportWaitSeconds);
 *   an export is skipped, and counted, only when that runs out or off the game thread
 * - Directory creation is automatic and happens on game thread before async dispatch
 * 
 * PERFORMANCE CONSIDERATIONS:
 * - PNG encoding is slow (~50-100ms for 1080p); use JPG for speed
 * - EXR encoding is very slow; use only when HDR precision is required
 * - BMP is fastest (no compression) but largest files
 * - Queue depth affects memory usage (each pending export holds pixel data)
 */
class REALISTICSENSORS_API FSensorExportUtils
{
public:
    // ========================================================================
    // Configuration
    // ========================================================================

    /** 
     * Maximum pending exports. A request beyond it WAITS (game thread, ExportWaitSeconds) or is
     * skipped and counted (TotalExportsSkipped).
     * 
     * Set to 0 to disable limit (not recommended).
     * Default: 100
     * 
     * Tune based on:
     * - Available disk I/O bandwidth
     * - Capture rate and image size
     * - Available memory for queued data
     */
    static int32 MaxPendingExports;

    /** How long a synchronous write waits behind earlier queued writes of the same file
     *  before it gives up on order (Error) and writes on the calling thread. Default 10 s;
     *  settable (like MaxPendingExports) so a test can drive the timeout in well under that.
     *  Game thread only. */
    static double SynchronousWaitSeconds;

    /**
     * How long the GAME thread waits for a slot when it submits to a full queue, before the
     * file is skipped (an Error; counted). Default 5 s; settable (like MaxPendingExports) so a
     * test can drive the timeout in milliseconds, and so a host that must bound its tick time
     * can choose a dropped file over a stalled tick (RS ADR-0041: "What would make it wrong");
     * 0 or less never waits — the file is skipped at once (a Warning; counted).
     * A submitter on any other thread never waits — an export job that submits another export
     * must not be able to stall the pool that would free its slot. Nor does the game thread
     * wait while the engine is exiting, or once ONE wait has run out its whole bound and no
     * export has completed since: the queue is then not moving, and those files are skipped
     * (counted) at once until a completion re-arms the wait. Not applied to synchronous
     * writes (not queued) or to FlushPendingExports.
     */
    static double ExportWaitSeconds;

    // ========================================================================
    // Path Building
    // ========================================================================

    /**
     * Build standardized export file path.
     * 
     * Creates directory if it doesn't exist.
     * 
     * @param BasePath     Base output directory (e.g., "/Saved/RealisticSensors/Session_01/Vehicle/Camera")
     * @param MethodName   Output method name (e.g., "rgb", "depth", "dvs", "metadata")
     * @param FrameNumber  Frame number (will be zero-padded)
     * @param Extension    File extension without dot (e.g., "png", "json", "bin")
     * @return Full path: BasePath/MethodName/NNNNNN.Extension
     *
     * Pure: it creates no directory. Only a write does.
     * 
     * EXAMPLE:
     *   BuildExportFilePath("/Saved/Sensors/Camera", "rgb", 42, "png")
     *   Returns: "/Saved/Sensors/CameraSensors/rgb/000042.png"
     */
    static FString BuildExportFilePath(
        const FString& BasePath,
        const FString& MethodName,
        int64 FrameNumber,
        const FString& Extension);

    /** 
     * Format frame number with zero-padding.
     * 
     * @param FrameNumber  Frame number to format
     * @return Zero-padded string (e.g., "000042")
     */
    static FString FormatFrameNumber(int64 FrameNumber);

    /** 
     * Get configured frame number padding width.
     * @return SENSOR_FRAME_NUMBER_PADDING (default: 6)
     */
    static int32 GetFrameNumberPadding() { return SENSOR_FRAME_NUMBER_PADDING; }

private:
    // ========================================================================
    // Writers (FFileSink's ALONE; payload-based, per-file ordered)
    // ========================================================================
    //
    // NOTE: private, with FFileSink the friend that calls them. A sensor does not write a file:
    // it emits a record (FSensorOutput::EmitFrameImage / EmitFrameData / Emit), and the "files"
    // sink — when the sensor's sink list names it — writes it here (RS ADR-0040 step 6). The
    // direct entry points sensors once called (Export*Async) are deleted with their last caller.
    //
    // The shared payload is never mutated and never copied by the writer: every sink the
    // record fanned out to holds the same buffer. Writes to ONE file land in submission
    // order — async and synchronous alike — while different files write in parallel.
    //
    // bSynchronous = false: queued on the export pool; returns true if queued, false for
    //   invalid input or a full queue (MaxPendingExports) — on the game thread only after
    //   waiting ExportWaitSeconds for a slot. A file skipped for a full queue is counted
    //   (TotalExportsSkipped, the calling thread's FScopedExportAccount) and logged by name: an
    //   Error after a wait; a Warning off the game thread or while the engine is exiting; while
    //   the queue is stalled an Error for the first file and then at most one per
    //   StalledSkipLogSeconds with a running count. A failed write logs a Warning.
    // bSynchronous = true: written before the call returns, after every earlier write to the
    //   same file — on the calling thread when the file has no write pending, else on the
    //   file's drainer thread while the caller waits (at most SynchronousWaitSeconds; then an
    //   Error naming the file, and the caller writes it itself). Returns true if WRITTEN. Not
    //   subject to backpressure. A write failure is NOT logged above Verbose — the emitter
    //   reports it (it owns the retry policy).

    /**
     * Write an LDR image (payload kind LdrImage) as PNG / JPG / BMP / EXR.
     *
     * ALPHA CONTRACT: the alpha channel is written fully opaque (255). LDR sensor images are
     * visual artifacts; readback alpha is renderer coverage state, not signal (MRQ renders
     * force r.PostProcessing.PropagateAlpha=1 globally, which otherwise turns every rgb PNG
     * transparent — see implementation note, 2026-07-06). Lanes that need alpha as data must
     * use WriteImageHDR (EXR), which is untouched.
     *
     * FORMAT NOTES:
     * - PNG: Lossless, ~50-100ms encode time for 1080p
     * - JPG: Lossy, ~10-20ms encode time, smaller files (Quality 1-100)
     * - BMP: Lossless, fastest (no compression), largest files
     * - EXR: For LDR data, converts to float internally (slow)
     */
    static bool WriteImage(
        const FSensorPayloadRef& Pixels,
        int32 Width,
        int32 Height,
        const FString& FilePath,
        EImageExportFormat Format,
        int32 Quality,
        bool bSynchronous);

    /** Write an HDR image (payload kind HdrImage) as OpenEXR, RGBA 32-bit float. */
    static bool WriteImageHDR(
        const FSensorPayloadRef& Pixels,
        int32 Width,
        int32 Height,
        const FString& FilePath,
        bool bSynchronous);

    /** Write text (payload kind Text) — JSON metadata and sidecars — as UTF-8 without a BOM. Empty text is refused. */
    static bool WriteString(const FSensorPayloadRef& Text, const FString& FilePath, bool bSynchronous);

    /** Write bytes (payload kind Binary). Empty data is refused unless bAllowEmpty: a caller for
     *  which no bytes IS the data (a LiDAR frame with zero points) asks for the empty file. */
    static bool WriteBinary(const FSensorPayloadRef& Bytes, const FString& FilePath, bool bSynchronous,
        bool bAllowEmpty = false);

    /** The one caller of the writers above. */
    friend class FFileSink;
    /** Automation fence (RealisticSensors.Export.Queue.*, RealisticSensors.Sink.SamePathWrites…,
     *  .SynchronousWrite…): the queue's own tests submit a text write to a path of their choice,
     *  below the sink (RealisticSensorsTests/Private/TestExportAccess.h). */
    friend struct FRSFileWriterTestAccess;

public:
    // ========================================================================
    // RS_ actor-tag grammar
    // ========================================================================

    /**
     * THE grammar for every `RS_` actor/component tag in this plugin:
     *
     *     RS_<Key><sep><value>       sep is '=' OR ':'  —  both accepted, always
     *
     * The key is matched CASE-INSENSITIVELY and must be followed by a separator,
     * so key "RS_Thermal" does not match tag "RS_ThermalTex=Foo". The value is the
     * remainder, trimmed; it may itself contain ':' and '=' (the RS_Thermal kwarg
     * forms depend on that, and "RS_Name=Vehicle:run1" yields "Vehicle:run1").
     *
     * `Key` may be passed WITH a trailing separator — every configured prefix
     * string ("RS_Seg=", "RS_Thermal=", …) is a valid Key, so no serialized config
     * had to change when either separator became legal. One trailing separator is
     * stripped before matching. The converse is a REAL narrowing: a configured
     * prefix written WITHOUT a trailing separator is now a key that demands one
     * after it, so a prefix of "Seg_" no longer matches the tag "Seg_Car" the way
     * a bare StartsWith did — re-author such a prefix as "Seg" (or "Seg_x=" for
     * whatever separator you meant).
     *
     * The either-separator rule governs the KEY/VALUE split ONLY. Value grammars
     * nested inside a value are untouched and keep their own '=' — RS_Thermal's
     * kwargs are still "RS_Thermal=45,eps=0.3,tau=fast", never ':'.
     *
     * Owner decision, 2026-09-01: "= and : should both be accepted for tagging."
     * Canonical WRITTEN spellings are unchanged — RS_Name is written "RS_Name:",
     * everything else "RS_Key=" — this rule governs READS only. Ref: ADR-0024.
     *
     * @param Tag       The whole tag, e.g. "RS_Seg=Car"
     * @param Key       "RS_Seg" or "RS_Seg=" or "RS_Seg:" — all equivalent
     * @param OutValue  Trimmed value on success; untouched on failure. May be empty.
     * @return true when Tag is this key's tag.
     */
    static bool ParseRsTag(const FString& Tag, const FString& Key, FString& OutValue);

    /** FName overload of ParseRsTag — actor and component tags are FNames.
     *  @param Tag       The whole tag; read as its ToString.
     *  @param Key       As the FString overload's.
     *  @param OutValue  As the FString overload's.
     *  @return As the FString overload's. */
    static bool ParseRsTag(const FName& Tag, const FString& Key, FString& OutValue);

    /** ParseRsTag's predicate half: does Tag carry this key, either separator?
     *  @param Tag  The whole tag.
     *  @param Key  As ParseRsTag's (compared ignoring case; one trailing separator is stripped).
     *  @return true exactly when ParseRsTag would succeed, an empty value included. */
    static bool IsRsTagKey(const FString& Tag, const FString& Key);

    /**
     * The KEY an arbitrary tag claims: everything before its first '=' or ':' after
     * trimming, or the whole trimmed tag when it carries neither. The WRITE side of
     * the grammar above — ParseRsTag matches a key you already know, this one names
     * the key a caller's tag is about (set_actor_tags' replace rule). Case is
     * PRESERVED; match with it case-insensitively.
     *
     * @param Tag  The whole tag.
     * @return The key. The tag is trimmed before the split, the key after it is not: "RS_Name =X"
     *         gives "RS_Name " (with the space).
     */
    static FString GetRsTagKey(const FString& Tag);

    /**
     * Tag looks like it MEANT this key but does not parse: it starts with Key
     * (case-insensitive) yet ParseRsTag rejects it, or parses to an empty value.
     * Catches "RS_Name" bare, "RS_Name =X", "RS_NameX", "RS_Name=".
     *
     * Only meaningful for a key with no longer siblings sharing its spelling —
     * "RS_ThermalTex=x" is a perfectly good tag that would be called malformed
     * against key "RS_Thermal". Used for RS_Name, which has no such family.
     *
     * @param Tag  The whole tag; trimmed before the test.
     * @param Key  The key; one trailing '=' or ':' is stripped, and an empty key gives false.
     * @return true when the trimmed tag starts with Key (ignoring case) and either does not parse
     *         or parses to an empty value.
     */
    static bool IsMalformedRsTag(const FString& Tag, const FString& Key);

    /**
     * Read an actor's RS_Name tags (FRsNameTags) — the rule GetRsActorName resolves by, with NO
     * side effect: no log line, no warned-once memory. For a caller that must know what the tags
     * say without the resolver's reporting: whether the actor carries a name tag at all, whether
     * its name was refused and what the refused value was, and — at Depth AllTags only — how many
     * tags claim the key and what each says.
     * GetRsActorName returns true exactly when the Status here is Valid, with this Name, at either
     * depth. A null actor reads as None. Game thread (it reads AActor::Tags).
     * Test: RealisticSensors.Export.RsNameReaderAgreesWithResolver.
     *
     * @param Actor  The actor; null reads as None.
     * @param Depth  Decision: stop at the deciding tag. AllTags: read every tag, for TagCount and
     *               Values too.
     * @return The tags' reading: its Status, and Name (Valid) or RefusedValue (Unsafe).
     */
    static FRsNameTags ReadRsNameTags(const AActor* Actor, ERsNameTagRead Depth);

    /**
     * The actor's RS_Name value, if it carries a well-formed one. The single
     * implementation behind FRsNameRegistry's two doors and the thermal sensor's
     * actor_override level key, so an actor is EXPORTED and ADDRESSED under one
     * name by construction.
     *
     * A malformed or empty RS_Name is NOT identity — it falls back to the FName —
     * but it warns once per ACTOR INSTANCE (FObjectKey, so two sublevels' identically
     * named actors each get their say) rather than degrading silently, because a stage
     * whose levels quietly re-key to StaticMeshActor_UAID_… looks exactly like a
     * stage that never had tags.
     *
     * Neither is a value that is not a safe folder name (IsSafePathName, the attach_sensor
     * name rule): it names the folder sanitized but is used raw for selection and the level
     * key, so one actor would have two names. It is refused — an Error once per actor
     * instance, identity falls back to the FName; never renamed.
     * set_actor_tags refuses to write one. NOTE: that includes the Windows device names in
     * ANY case and with any extension — RS_Name "Aux", "con", "Nul" or "COM1.x" is refused
     * (they were exported as "_Aux" etc. before).
     *
     * The decision itself is ReadRsNameTags at Depth Decision; this adds the two log lines above
     * and nothing else.
     *
     * @param Actor    The actor; null gives false.
     * @param OutName  Receives the RS_Name value, trimmed, when true is returned; otherwise left
     *                 as it was.
     * @return true when the actor's RS_Name is Valid; false for None, Malformed and Unsafe.
     */
    static bool GetRsActorName(const AActor* Actor, FString& OutName);

    /** Forget which actors have been warned about a malformed RS_Name. Called from
     *  USensorWorldSubsystem::Deinitialize so each world starts clean. */
    static void ResetMalformedTagWarnings();

    /**
     * A sensor's export folder name: its FULL component name, path-sanitized, nothing
     * stripped (stripping a numeric suffix put Cam_1 and
     * Cam_2 into one folder).
     * Sanitizes invalid path characters.
     * 
     * @param Component  Component to get name from (may be nullptr)
     * @return Sanitized name, or "Unknown" if Component is null
     * 
     * EXAMPLES:
     *   "Cam_1" -> "Cam_1"
     *   "MySensor123" -> "MySensor123"
     *   "Test Sensor" -> "Test_Sensor"
     */
    static FString GetComponentExportName(const UActorComponent* Component);

    /**
     * Actor bounding box in its LOCAL, unrotated, unscaled frame.
     *
     * Wraps AActor::CalculateComponentsBoundingBoxInLocalSpace(bNonColliding=true) so it
     * covers ALL components (matching our world AABB call GetActorBounds(false, ...)).
     * The engine factors the actor's world scale back OUT, so the box is scale-1: combine
     * center+extent with the separately-exported actor transform (position + rotation_pyr
     * + scale) to recover a tight ORIENTED world box. Unlike the world AABB, this does not
     * inflate under rotation.
     *
     * @param Actor  Actor to measure (may be nullptr)
     * @return Local-space FBox; an invalid (zero) box if Actor is null or has no primitives.
     */
    static FBox GetActorLocalBounds(const AActor* Actor);

    /**
     * Write "bounding_box_local": { "center": [x,y,z], "extent": [x,y,z] } onto Parent from
     * a local-space box (see GetActorLocalBounds). Values in Unreal cm. Emits zeros for an
     * invalid box. Single source of truth for the local-OBB JSON shape shared by the
     * TrackedActors export and the segmentation instance_map export.
     *
     * @param Parent    The object the field is set on (replacing one already there); null does
     *                  nothing.
     * @param LocalBox  The local-space box, cm.
     */
    static void WriteLocalBoundingBoxJson(const TSharedPtr<FJsonObject>& Parent, const FBox& LocalBox);

    /**
     * Get file extension for image format.
     * 
     * @param Format  Image format enum
     * @return Extension without dot ("png", "jpg", "exr", "bmp")
     */
    static FString GetImageExtension(EImageExportFormat Format);

    /** 
     * Ensure directory exists for file path.
     * 
     * Creates entire directory tree if needed.
     * 
     * @param FilePath  Full file path (directory extracted from this)
     * @return true if directory exists or was created
     */
    static bool EnsureDirectoryExists(const FString& FilePath);

    /**
     * One path segment that is safe and means one thing on every file system RS records to:
     * path separators, Windows-forbidden characters (space : * ? " < > |) and control
     * characters become '_'; trailing dots become '_' (so "." and ".." cannot be names); a
     * Windows device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9, with or without an extension)
     * gets a leading '_'. Never empty.
     *
     * @param Name  The name; case is kept.
     * @return The safe segment; "_" for an empty Name.
     */
    static FString SanitizePathName(const FString& Name);

    /** Name is already a safe path segment (SanitizePathName leaves it unchanged). attach_sensor
     *  refuses a component name that is not, rather than export it under another name.
     *  @param Name  The name.
     *  @return true when SanitizePathName(Name) equals Name; false for an empty Name. */
    static bool IsSafePathName(const FString& Name);

public:
    // ========================================================================
    // Queue Management
    // ========================================================================

    /** 
     * Get current queue statistics.
     * 
     * Thread-safe, but not one snapshot: each field is read on its own (a separate atomic load,
     * PendingExports first, then TotalExportsCompleted), so the fields together need not agree.
     * A write that completes between the reads can be counted in two fields (pending and
     * completed). The writer also moves its two counters separately (the pending decrement, then
     * the completed or skipped increment), so a read between those two moves counts that write
     * in neither field.
     *
     * @return The process-wide totals since startup (never reset), the pending count and the peak
     *         queue depth.
     */
    static FExportQueueStats GetQueueStats();

    /** 
     * Get number of pending exports.
     *
     * @return The queued writes admitted to the queue that have not yet run to their end or been
     *         abandoned with the pool.
     */
    static int32 GetPendingCount();

    /** 
     * Flush all pending exports (BLOCKING).
     * 
     * Waits for all queued exports to complete.
     * Call during shutdown to ensure all data is written.
     * 
     * @param TimeoutSeconds  Maximum time to wait (default: 5.0)
     * @return true if all exports completed within timeout
     */
    static bool FlushPendingExports(float TimeoutSeconds = 5.0f);

    // ========================================================================
    // The export pool (RS ADR-0041)
    // ========================================================================
    //
    // Queued writes run on a thread pool this plugin owns, created by the first queued export
    // with `rs.Export.Threads` threads (console variable; 0 = the default: half the logical
    // cores, at least 4, at most 32; read ONCE, at creation — set it at startup, see its help).

    /** Threads in the export pool. 0 while there is none: no export was queued yet, the platform
     *  has no threads, or the pool was shut down.
     *  @return The pool's thread count; 0 with no pool. */
    static int32 GetExportThreadCount();

    /**
     * Module shutdown: flush what is queued (5 s), then destroy the pool. A lane the pool had
     * not started is released and its writes are counted as skipped. Afterwards a queued export
     * is written on the thread that submits it — never handed to a pool that is gone — until
     * StartupExportPool. Game thread.
     */
    static void ShutdownExportPool();

    /** Module startup: a queued export may create the pool (again, after a ShutdownExportPool). */
    static void StartupExportPool();

    /** A capture session begins: if the pool could not be created (an Error; exports are then
     *  written on the submitting thread), the next queued export tries again — and reports
     *  again, so the failure is an Error in every session, not once per process. */
    static void RetryExportPool();

private:
    // ========================================================================
    // Internal State (atomic for thread safety)
    // ========================================================================

    /** Current number of pending exports. */
    static std::atomic<int32> PendingCount;
    
    /** Total exports completed. */
    static std::atomic<int64> TotalCompleted;
    
    /** Total exports skipped due to queue full. */
    static std::atomic<int64> TotalSkipped;

    /** Game-thread waits for a slot: how many began, and their total time in microseconds. */
    static std::atomic<int64> TotalWaits;
    static std::atomic<int64> TotalWaitMicros;
    
    /** Peak queue depth (high-water mark). */
    static std::atomic<int32> PeakDepth;

    /** 
     * Take a slot in the queue. Full: the game thread waits for one (WaitForSlot); any other
     * thread does not.
     * @param FilePath  the file being submitted, for the skip line
     * @return true if a slot was taken, false if the queue stayed full (the skip is counted)
     */
    static bool TryIncrementPending(const FString& FilePath);

    /** Game thread: block until the queue has a free slot or ExportWaitSeconds have passed;
     *  counts the wait and its time. True when a slot is free. */
    static bool WaitForSlot();
    
    /** Decrement pending count after export completes. */
    static void DecrementPending();

    /** ShutdownExportPool's body. bAllowRecreate: the next queued export creates a new pool
     *  (reading rs.Export.Threads again) — the automation fence for the thread count.
     *  FlushSeconds: how long what is queued is waited for first. */
    static void DestroyExportPool(bool bAllowRecreate, float FlushSeconds);

    /** A queued async write that will never run gives its slot back and is counted as skipped. */
    static void AbandonPending(const FString& FilePath);

    /** WaitForSlot's backstop: how often it looks at the queue again without being signalled.
     *  Default 50 ms. Automation fence (…Queue.GameThreadWaitsForSlot sets it long, so only the
     *  completing export's signal can end the wait in time). */
    static double SlotRecheckSeconds;

    /** The least time between two "Export skipped ... no export has completed since ..." Errors
     *  while the queue is stalled (TryIncrementPending): the first skipped file of a stall is
     *  logged, later ones at most once per this, with a running count. Default 1 s. Automation
     *  fence (…Queue.StalledSkipsAreNotAFlood sets it long, then to 0). */
    static double StalledSkipLogSeconds;

    /** Is the engine exiting? (IsEngineExitRequested.) Automation fence (…Queue.NoWaitWhileExiting):
     *  the real flag cannot be raised in a test without exiting the process. */
    static bool (*ExitRequestedFn)();

    /**
     * Run Write for FilePath on that file's lane (see the Writers section). What prefixes the
     * log line ("HDR ", "binary "). Returns queued (async) or written (synchronous).
     */
    static bool Submit(const FString& FilePath, TUniqueFunction<bool()>&& Write, bool bSynchronous, const TCHAR* What);

    /** Automation fence (RealisticSensors.Sink.FileSink.SynchronousWriteLandsAfterQueuedWrites):
     *  the hand-off branch needs an async write to ARRIVE while a synchronous write owns the
     *  lane, which only a Write callback submitting it can make deterministic. */
    friend class FRSSinkSynchronousAfterQueuedTest;
    /** Automation fence (…SynchronousWriteTimesOutAndWritesOnce): a lane job that BLOCKS until
     *  the test releases it is the only deterministic way to make a synchronous write time out. */
    friend class FRSSinkSynchronousTimeoutTest;
    /** Automation fence (RealisticSensors.Export.Queue.*): the same blocking lane jobs are the
     *  only deterministic way to hold the queue FULL. */
    friend struct FRSExportQueueTestAccess;
};
