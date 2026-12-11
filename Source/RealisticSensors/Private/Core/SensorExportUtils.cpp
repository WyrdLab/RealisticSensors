// ==========================================================================
// RealisticSensors Plugin - Sensor Export Utilities Implementation
// ==========================================================================
//
// See SensorExportUtils.h for class documentation.
//
// IMPLEMENTATION NOTES:
//
// WRITE PATTERN (Submit):
//   Every writer follows the same pattern:
//   1. Validate input (return false if invalid)
//   2. Async only: take a slot in the queue — the game thread waits for one when it is full
//      (bounded: ExportWaitSeconds); return false if none was had (counted)
//   3. Ensure directory exists (on the calling thread, before dispatch)
//   4. Queue the write on the file's lane (per-path, submission order; lanes drain on the
//      export pool, below) — or, synchronous,
//      run it once every earlier write to that file has landed: on the calling thread when
//      none is pending, else on the lane's drainer while the caller waits (bounded; see
//      SynchronousWaitSeconds)
//   5. An async job writes the file and decrements the pending count when done
//
// IMAGE ENCODING:
//   Uses Unreal's IImageWrapper module for PNG/JPG/EXR encoding.
//   BMP uses FFileHelper::CreateBitmap() (no compression, fastest).
//   
//   PNG and JPG expect BGRA byte order (Unreal's native FColor format).
//   EXR expects RGBAF float format (converted from FColor or FLinearColor).
//
// BACKPRESSURE (RS ADR-0041):
//   TryIncrementPending() uses lock-free atomic operations.
//   compare_exchange_weak is used for peak tracking to avoid locks.
//   When queue is full, the GAME thread waits for an export to complete (an event the
//   completing job signals; bounded by ExportWaitSeconds), and the wait is counted. Only when
//   the bound runs out — or at once, when the submitter is any other thread, the engine is
//   exiting, or a wait has already run out and no export has completed since (the queue is
//   not moving) — is the export skipped (data is discarded) and COUNTED: in the process
//   totals and in the calling thread's FScopedExportAccount, if it has one.
//
// ==========================================================================
#include "Core/SensorExportUtils.h"
#include "HAL/IConsoleManager.h"
#include "Misc/IQueuedWork.h"
#include "Misc/QueuedThreadPool.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/PlatformFileManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
#include "Core/LogCategories.h"
#include "Core/SensorSink.h"
#include "Async/Future.h"
#include "Dom/JsonObject.h"
#include "GameFramework/Actor.h"
#include "UObject/ObjectKey.h"   // FObjectKey — per-instance warn-once key

// ============================================================================
// Static Member Initialization
// ============================================================================

int32 FSensorExportUtils::MaxPendingExports = 100;
double FSensorExportUtils::SynchronousWaitSeconds = 10.0;
double FSensorExportUtils::ExportWaitSeconds = 5.0;
double FSensorExportUtils::SlotRecheckSeconds = 0.05;
double FSensorExportUtils::StalledSkipLogSeconds = 1.0;
bool (*FSensorExportUtils::ExitRequestedFn)() = [] { return IsEngineExitRequested(); };

std::atomic<int32> FSensorExportUtils::PendingCount{0};
std::atomic<int64> FSensorExportUtils::TotalCompleted{0};
std::atomic<int64> FSensorExportUtils::TotalSkipped{0};
std::atomic<int64> FSensorExportUtils::TotalWaits{0};
std::atomic<int64> FSensorExportUtils::TotalWaitMicros{0};
std::atomic<int32> FSensorExportUtils::PeakDepth{0};

// ============================================================================
// Path Building
// ============================================================================

FString FSensorExportUtils::BuildExportFilePath(
    const FString& BasePath,
    const FString& MethodName,
    int64 FrameNumber,
    const FString& Extension)
{
    // Build directory path: BasePath/MethodName/
    FString FullDir = FPaths::Combine(BasePath, MethodName);

    // NOTE: a NAME only — nothing is created here. The directory is made by the WRITE
    // (QueueWrite, and FFileHelper under it). This function made it, so asking where a file
    // WOULD be — the `capture` reply's metadata path — left an empty metadata/ folder behind for
    // a sensor with no "files" sink. Test: RealisticSensors.Export.PathForAFileCreatesNothing.

    // Build filename with padded frame number
    FString PaddedFrame = FormatFrameNumber(FrameNumber);
    
    return FPaths::Combine(FullDir, PaddedFrame + TEXT(".") + Extension);
}

FString FSensorExportUtils::FormatFrameNumber(int64 FrameNumber)
{
    FString NumStr = FString::Printf(TEXT("%lld"), FrameNumber);
    while (NumStr.Len() < (int32)SENSOR_FRAME_NUMBER_PADDING)
    {
        NumStr = TEXT("0") + NumStr;
    }
    return NumStr;
}

// ============================================================================
// Queue Management
// ============================================================================

namespace
{
    /** The account this thread's submissions are counted in (FScopedExportAccount), if any. */
    thread_local FExportAccount* GThreadExportAccount = nullptr;

    /** Set while the game thread waits for a slot: a completing export then signals the event. */
    std::atomic<bool> bGameThreadWaitsForSlot{false};

    /** Set when a wait ran out its whole bound; cleared when an export completes (or is
     *  abandoned). While it is set the queue is not moving, and the game thread does not wait
     *  again (TryIncrementPending). */
    std::atomic<bool> bSlotWaitRanOut{false};

    /** The log of ONE stall, kept by the game thread — the only thread that waits, so the only
     *  one that finds the queue stalled: files skipped since the wait that ran out (that file
     *  included), how many of them had an Error line of their own, and when the last line was.
     *  A stalled queue skips every file of every frame; an Error each was a flood at capture
     *  rate (TryIncrementPending). The counters (TotalSkipped, the accounts) are not this. */
    struct FStalledSkipLog
    {
        int64 Skipped = 0;
        int64 Logged = 0;
        double LastLineSeconds = 0.0;
    };
    FStalledSkipLog GStalledSkipLog;

    /** Signalled by a completing export while the game thread waits. AUTO-reset, so a signal
     *  sent between the waiter's last look at the queue and its wait is kept, not lost.
     *  Process lifetime (never returned to the pool). */
    FEvent* SlotFreedEvent()
    {
        static FEvent* Event = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ false);
        return Event;
    }
}

FScopedExportAccount::FScopedExportAccount(FExportAccount& Account)
    : Previous(GThreadExportAccount)
{
    GThreadExportAccount = &Account;
}

FScopedExportAccount::~FScopedExportAccount()
{
    GThreadExportAccount = Previous;
}

bool FSensorExportUtils::WaitForSlot()
{
    // Counted as it BEGINS (a reader, or a test, can see a wait in progress); timed as it ends.
    ++TotalWaits;
    if (GThreadExportAccount)
    {
        GThreadExportAccount->Waits++;
    }

    const double Start = FPlatformTime::Seconds();
    const double Deadline = Start + ExportWaitSeconds;
    FEvent* SlotFreed = SlotFreedEvent();
    bool bHasSlot = false;

    bGameThreadWaitsForSlot = true;
    for (;;)
    {
        // Looked at AFTER the flag is up: a job that completed before it saw the flag has
        // already lowered the count read here; one that completes later signals.
        if (PendingCount.load() < MaxPendingExports)
        {
            bHasSlot = true;
            break;
        }
        const double Remaining = Deadline - FPlatformTime::Seconds();
        if (Remaining <= 0.0)
        {
            break;
        }
        // Sleeps on the event (no spin). The wake-up is the completing export's signal; the
        // re-check slice (SlotRecheckSeconds) is only a backstop for a signal that never comes.
        SlotFreed->Wait(FTimespan::FromSeconds(FMath::Min(Remaining, SlotRecheckSeconds)));
    }
    bGameThreadWaitsForSlot = false;
    if (!bHasSlot)
    {
        bSlotWaitRanOut = true;   // not again until an export completes
        // NOTE: looked at once more AFTER the flag is up. An export that completed between the
        // loop's last look and the line above cleared the flag before it was set (DecrementPending
        // lowers the count, then clears the flag): the flag would stay up over a queue that HAS
        // moved, and the next full queue would be skipped unwaited although nothing stalled. A
        // completion after this look clears the flag itself. (No test: it needs that interleaving.)
        if (PendingCount.load() < MaxPendingExports)
        {
            bSlotWaitRanOut = false;
            bHasSlot = true;
        }
    }

    const double Waited = FPlatformTime::Seconds() - Start;
    TotalWaitMicros += static_cast<int64>(Waited * 1.0e6);
    if (GThreadExportAccount)
    {
        GThreadExportAccount->WaitMs += Waited * 1000.0;
    }
    return bHasSlot;
}

bool FSensorExportUtils::TryIncrementPending(const FString& FilePath)
{
    // Check if queue limit is enforced
    if (MaxPendingExports > 0)
    {
        int32 Current = PendingCount.load();
        if (Current >= MaxPendingExports)
        {
            // Queue full. The GAME thread waits for a slot (RS ADR-0041): capture slows to the
            // rate files reach disk instead of losing them, and the stalled ticks show where a
            // stalled game thread already shows (FixedTimestep's skipped timesteps).
            // It does NOT wait, and the file is skipped at once:
            //   - on any OTHER thread: a submitter that is itself an export job would be holding
            //     a pool thread while it waited for the pool to free a slot;
            //   - when the engine is exiting: a shutdown must not park for the bound per file;
            //   - when a wait has ALREADY run out its whole bound and no export has completed
            //     since: the queue is not moving (a stalled disk), and waiting the bound again
            //     for every file would turn that into minutes of frozen game thread. The first
            //     export that completes re-arms the wait.
            // Tests: RealisticSensors.Export.Queue.GameThreadWaitsForSlot, .OffGameThreadNeverWaits,
            // .NoWaitWhileExiting, .WaitGivesUpUntilTheQueueMoves.
            const TCHAR* NotWaited = nullptr;   // why this submission may not wait, if it may not
            bool bStalledQueue = false;
            if (!IsInGameThread() || ExportWaitSeconds <= 0.0)
            {
                NotWaited = TEXT("");
            }
            else if (ExitRequestedFn())
            {
                NotWaited = TEXT(", not waited for (the engine is exiting)");
            }
            else if (bSlotWaitRanOut.load())
            {
                NotWaited = TEXT(", not waited for (no export has completed since a wait for the queue ran out)");
                bStalledQueue = true;
            }

            if (NotWaited || !WaitForSlot())
            {
                // Skip this export. The file is LOST, so it is counted where a reader looks:
                // the process total (a capture session reports its share,
                // FSensorCaptureDriver::GetExportAccount) and the submitter's own account.
                // Test: RealisticSensors.Export.Queue.SkippedFileIsCounted.
                TotalSkipped++;
                if (GThreadExportAccount)
                {
                    GThreadExportAccount->FilesSkipped++;
                }
                if (!NotWaited)
                {
                    UE_LOG(LogRealisticSensors, Error,
                        TEXT("SensorExportUtils: Export skipped - queue full (%d pending) after the game thread "
                             "waited %.2f s for a slot: %s"), Current, ExportWaitSeconds, *FilePath);
                    GStalledSkipLog = FStalledSkipLog{1, 1, 0.0};   // a stall begins: this file is its first
                }
                else if (bStalledQueue)
                {
                    // A stalled queue in a live session loses EVERY file submitted, frame after
                    // frame. The first is an Error naming it; after that at most one line per
                    // StalledSkipLogSeconds, naming the latest file with a running count — an
                    // Error for each was a flood at capture rate. Every file is still counted
                    // (above), and the session's end states the total.
                    // Test: RealisticSensors.Export.Queue.StalledSkipsAreNotAFlood.
                    ++GStalledSkipLog.Skipped;
                    const double Now = FPlatformTime::Seconds();
                    const bool bFirstUnwaited = GStalledSkipLog.Skipped == 2;   // 1 is the file that waited
                    if (bFirstUnwaited || Now - GStalledSkipLog.LastLineSeconds >= StalledSkipLogSeconds)
                    {
                        GStalledSkipLog.LastLineSeconds = Now;
                        ++GStalledSkipLog.Logged;
                        UE_LOG(LogRealisticSensors, Error,
                            TEXT("SensorExportUtils: Export skipped - queue full (%d pending)%s: %s (%lld file(s) skipped "
                                 "since the queue stalled, %lld of them not logged; while it is stalled this line is "
                                 "written at most once per %g s)"),
                            Current, NotWaited, *FilePath, GStalledSkipLog.Skipped,
                            GStalledSkipLog.Skipped - GStalledSkipLog.Logged, StalledSkipLogSeconds);
                    }
                }
                else
                {
                    UE_LOG(LogRealisticSensors, Warning,
                        TEXT("SensorExportUtils: Export skipped - queue full (%d pending)%s: %s"), Current, NotWaited, *FilePath);
                }
                return false;
            }
        }
    }

    // Increment pending count
    int32 NewCount = ++PendingCount;
    
    // Update peak (high-water mark) using lock-free compare-exchange
    int32 CurrentPeak = PeakDepth.load();
    while (NewCount > CurrentPeak && !PeakDepth.compare_exchange_weak(CurrentPeak, NewCount))
    {
        // Retry if another thread updated peak concurrently
    }

    // Update Unreal stat
    SET_DWORD_STAT(STAT_PendingExports, NewCount);

    return true;
}

void FSensorExportUtils::DecrementPending()
{
    int32 NewCount = --PendingCount;
    ++TotalCompleted;

    // The queue moved: a wait is worth it again (see TryIncrementPending).
    bSlotWaitRanOut = false;

    // A slot is free: wake the game thread if it is waiting for one (WaitForSlot).
    if (bGameThreadWaitsForSlot.load())
    {
        SlotFreedEvent()->Trigger();
    }
    
    // Update Unreal stat
    SET_DWORD_STAT(STAT_PendingExports, NewCount);
}

void FSensorExportUtils::AbandonPending(const FString& FilePath)
{
    // A queued write that will never run (its lane was abandoned with the pool): it gives its
    // slot back like a completed one, and is a file that is NOT on disk like a skipped one.
    const int32 NewCount = --PendingCount;
    ++TotalSkipped;
    bSlotWaitRanOut = false;
    if (bGameThreadWaitsForSlot.load())
    {
        SlotFreedEvent()->Trigger();
    }
    SET_DWORD_STAT(STAT_PendingExports, NewCount);
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SensorExportUtils: Export skipped - the export pool was destroyed before it was written: %s"), *FilePath);
}

int32 FSensorExportUtils::GetPendingCount()
{
    return PendingCount.load();
}

FExportQueueStats FSensorExportUtils::GetQueueStats()
{
    FExportQueueStats Stats;
    Stats.PendingExports = PendingCount.load();
    Stats.TotalExportsCompleted = TotalCompleted.load();
    Stats.TotalExportsSkipped = TotalSkipped.load();
    Stats.TotalExportWaits = TotalWaits.load();
    Stats.TotalExportWaitMs = static_cast<double>(TotalWaitMicros.load()) / 1000.0;
    Stats.PeakQueueDepth = PeakDepth.load();
    return Stats;
}

bool FSensorExportUtils::FlushPendingExports(float TimeoutSeconds)
{
    double StartTime = FPlatformTime::Seconds();
    double EndTime = (TimeoutSeconds > 0) ? StartTime + TimeoutSeconds : DBL_MAX;

    // Spin-wait for all pending exports to complete
    while (PendingCount.load() > 0)
    {
        if (FPlatformTime::Seconds() > EndTime)
        {
            UE_LOG(LogRealisticSensors, Warning, 
                TEXT("SensorExportUtils: FlushPendingExports timeout with %d exports remaining"),
                PendingCount.load());
            return false;
        }
        FPlatformProcess::Sleep(0.01f);  // 10ms sleep to avoid busy-waiting
    }

    return true;
}

// ============================================================================
// Path Helpers
// ============================================================================

FString FSensorExportUtils::SanitizePathName(const FString& Name)
{
    // One path segment that means the same thing on every file system this records to.
    // Test: RealisticSensors.Export.SanitizePathName.
    FString Clean;
    Clean.Reserve(Name.Len() + 1);
    for (const TCHAR C : Name)
    {
        // Path separators and the characters Windows forbids in a name, and control characters.
        const bool bBad = C < 0x20 || C == 0x7F || FCString::Strchr(TEXT(" /\\:*?\"<>|"), C) != nullptr;
        Clean.AppendChar(bBad ? TEXT('_') : C);
    }
    if (Clean.IsEmpty())
    {
        return TEXT("_");
    }

    // Windows drops trailing dots (and spaces, already replaced), so "Cam." and "Cam" are one
    // folder there — and "." / ".." are not folders at all.
    for (int32 i = Clean.Len() - 1; i >= 0 && Clean[i] == TEXT('.'); --i)
    {
        Clean[i] = TEXT('_');
    }

    // Reserved device names, with or without an extension (Ref: Microsoft, "Naming Files,
    // Paths, and Namespaces" — CON, PRN, AUX, NUL, COM1-9, LPT1-9).
    FString Stem = Clean;
    int32 Dot = INDEX_NONE;
    if (Stem.FindChar(TEXT('.'), Dot))
    {
        Stem.LeftInline(Dot);
    }
    Stem.ToUpperInline();
    const bool bDevice = Stem == TEXT("CON") || Stem == TEXT("PRN") || Stem == TEXT("AUX") || Stem == TEXT("NUL")
        || (Stem.Len() == 4 && (Stem.StartsWith(TEXT("COM")) || Stem.StartsWith(TEXT("LPT")))
            && Stem[3] >= TEXT('1') && Stem[3] <= TEXT('9'));
    if (bDevice)
    {
        Clean.InsertAt(0, TEXT('_'));
    }
    return Clean;
}

bool FSensorExportUtils::IsSafePathName(const FString& Name)
{
    return SanitizePathName(Name) == Name;
}

bool FSensorExportUtils::ParseRsTag(const FString& Tag, const FString& Key, FString& OutValue)
{
    // One trailing separator on the Key is decoration, not part of the key: every
    // configured prefix in this plugin is spelled "RS_Foo=", and they all keep working.
    FString Bare = Key;
    if (Bare.EndsWith(TEXT("="), ESearchCase::CaseSensitive) ||
        Bare.EndsWith(TEXT(":"), ESearchCase::CaseSensitive))
    {
        Bare = Bare.LeftChop(1);
    }
    if (Bare.IsEmpty()) { return false; }

    const FString Trimmed = Tag.TrimStartAndEnd();
    if (!Trimmed.StartsWith(Bare, ESearchCase::IgnoreCase)) { return false; }

    // A key must be FOLLOWED by a separator, or "RS_Thermal" would swallow
    // "RS_ThermalTex=..." and decode a texture path as a temperature.
    const int32 SepIdx = Bare.Len();
    if (Trimmed.Len() <= SepIdx) { return false; }
    const TCHAR Sep = Trimmed[SepIdx];
    if (Sep != TEXT('=') && Sep != TEXT(':')) { return false; }

    OutValue = Trimmed.Mid(SepIdx + 1).TrimStartAndEnd();
    return true;
}

bool FSensorExportUtils::ParseRsTag(const FName& Tag, const FString& Key, FString& OutValue)
{
    return ParseRsTag(Tag.ToString(), Key, OutValue);
}

bool FSensorExportUtils::IsRsTagKey(const FString& Tag, const FString& Key)
{
    FString Unused;
    return ParseRsTag(Tag, Key, Unused);
}

FString FSensorExportUtils::GetRsTagKey(const FString& Tag)
{
    const FString S = Tag.TrimStartAndEnd();
    int32 EqIdx = INDEX_NONE, ColonIdx = INDEX_NONE;
    S.FindChar(TEXT('='), EqIdx);
    S.FindChar(TEXT(':'), ColonIdx);

    int32 SepIdx = INDEX_NONE;
    if (EqIdx != INDEX_NONE && ColonIdx != INDEX_NONE) { SepIdx = FMath::Min(EqIdx, ColonIdx); }
    else if (EqIdx != INDEX_NONE)                      { SepIdx = EqIdx; }
    else                                               { SepIdx = ColonIdx; }

    return SepIdx != INDEX_NONE ? S.Left(SepIdx) : S;
}

bool FSensorExportUtils::IsMalformedRsTag(const FString& Tag, const FString& Key)
{
    FString Bare = Key;
    if (Bare.EndsWith(TEXT("="), ESearchCase::CaseSensitive) ||
        Bare.EndsWith(TEXT(":"), ESearchCase::CaseSensitive))
    {
        Bare = Bare.LeftChop(1);
    }
    if (Bare.IsEmpty()) { return false; }

    const FString Trimmed = Tag.TrimStartAndEnd();
    if (!Trimmed.StartsWith(Bare, ESearchCase::IgnoreCase)) { return false; }

    FString Value;
    return !ParseRsTag(Trimmed, Bare, Value) || Value.IsEmpty();
}

// Actors already warned about a malformed / unsafe RS_Name. File-static rather than a class
// member so the sets never appear in the public header; reset per world below.
static TSet<FObjectKey> GWarnedMalformedRsName;
static TSet<FObjectKey> GWarnedUnsafeRsName;

void FSensorExportUtils::ResetMalformedTagWarnings()
{
    GWarnedMalformedRsName.Empty();
    GWarnedUnsafeRsName.Empty();
}

FRsNameTags FSensorExportUtils::ReadRsNameTags(const AActor* Actor, ERsNameTagRead Depth)
{
    FRsNameTags Read;
    if (!Actor) { return Read; }

    // NOTE: the ORDER is the rule, and GetRsActorName resolves by exactly this walk: a tag with an
    // empty value is passed over, the first NON-EMPTY value decides, and an unsafe one decides
    // "refused" even when a safe one follows it. At Depth Decision the walk ends there — this runs
    // per tracked actor per frame; at AllTags every tag is still looked at, for the count and the
    // values only.
    // Test: RealisticSensors.Export.RsNameReaderAgreesWithResolver.
    const bool bAllTags = Depth == ERsNameTagRead::AllTags;
    bool bDecided = false;
    for (const FName& Tag : Actor->Tags)
    {
        FString Value;
        const bool bParsed = ParseRsTag(Tag, TEXT("RS_Name"), Value);
        if (bParsed && !Value.IsEmpty())
        {
            if (bAllTags)
            {
                ++Read.TagCount;
                Read.Values.Add(Value);
            }
            if (bDecided) { continue; }
            bDecided = true;
            if (IsSafePathName(Value))
            {
                Read.Status = ERsNameTagStatus::Valid;
                Read.Name = MoveTemp(Value);
            }
            else
            {
                Read.Status = ERsNameTagStatus::Unsafe;
                Read.RefusedValue = MoveTemp(Value);
            }
            if (!bAllTags) { break; }
            continue;
        }

        // Not a value. Is it this key's tag at all ("RS_Name", "RS_Name=", "RS_NameX")? Only asked
        // where the answer is used: for the count, or while "malformed" is still undecided.
        if (!bAllTags && Read.Status == ERsNameTagStatus::Malformed) { continue; }
        if (!bParsed && !IsMalformedRsTag(Tag.ToString(), TEXT("RS_Name")))
        {
            continue;   // another key's tag
        }
        if (bAllTags)
        {
            ++Read.TagCount;
            Read.Values.AddDefaulted();
        }
        if (!bDecided)
        {
            Read.Status = ERsNameTagStatus::Malformed;
        }
    }
    return Read;
}

bool FSensorExportUtils::GetRsActorName(const AActor* Actor, FString& OutName)
{
    if (!Actor) { return false; }

    // The decision is the reader's; what is added here is that a name which is NOT taken says so.
    FRsNameTags Read = ReadRsNameTags(Actor, ERsNameTagRead::Decision);
    if (Read.Status == ERsNameTagStatus::Valid)
    {
        OutName = MoveTemp(Read.Name);
        return true;
    }

    if (Read.Status == ERsNameTagStatus::Unsafe)
    {
        // REFUSED, never renamed in silence. The value names the actor's FOLDER (sanitized)
        // and is also used RAW — selection (find_actors rs_name), the thermal
        // actor_override level key — so "Truck 1" exported as Truck_1 while clients
        // addressed "Truck 1": one actor, two names.
        // Identity falls back to the FName, loudly, once per actor instance.
        // Test: RealisticSensors.Export.UnsafeRsNameRefused.
        const FObjectKey ActorKey(Actor);
        if (!GWarnedUnsafeRsName.Contains(ActorKey))
        {
            GWarnedUnsafeRsName.Add(ActorKey);
            UE_LOG(LogRealisticSensors, Error,
                TEXT("Actor '%s' carries RS_Name '%s', which is not a safe folder name (it would export "
                     "as '%s'): REFUSED as identity — the actor is exported and addressed by its FName. "
                     "The attach_sensor name rule applies: no spaces, / \\ : * ? \" < > |, control "
                     "characters, trailing dots or Windows device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9)."),
                *Actor->GetName(), *Read.RefusedValue, *SanitizePathName(Read.RefusedValue));
        }
        return false;
    }

    if (Read.Status == ERsNameTagStatus::Malformed)
    {
        // Warn ONCE per ACTOR INSTANCE. An RS_Name that does not parse degrades the
        // actor to its FName everywhere at once — export name, actor_override level
        // key — and the degraded state is indistinguishable from "never tagged", so it
        // has to say so.
        //
        // Keyed on FObjectKey, not FName: two sublevels can each hold a
        // `StaticMeshActor_3`, and an FName key would let the second one's bad tag pass
        // in silence. FObjectKey also renews across a PIE restart, so a re-run warns
        // again instead of going quiet after the first session. Cleared per world by
        // ResetMalformedTagWarnings (USensorWorldSubsystem::Deinitialize).
        // Game thread only (every tag read is), hence a plain static.
        const FObjectKey ActorKey(Actor);
        if (!GWarnedMalformedRsName.Contains(ActorKey))
        {
            GWarnedMalformedRsName.Add(ActorKey);
            FString Tags;
            for (const FName& Tag : Actor->Tags)
            {
                if (IsMalformedRsTag(Tag.ToString(), TEXT("RS_Name")))
                {
                    if (!Tags.IsEmpty()) { Tags += TEXT(", "); }
                    Tags += FString::Printf(TEXT("'%s'"), *Tag.ToString());
                }
            }
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("Actor '%s' carries a malformed RS_Name tag (%s) — identity falls back to "
                     "the FName. The grammar is RS_Name=<value> or RS_Name:<value>: a separator "
                     "is required, no space before it, and the value may not be empty."),
                *Actor->GetName(), *Tags);
        }
    }
    return false;
}

FString FSensorExportUtils::GetComponentExportName(const UActorComponent* Component)
{
    if (!Component) return TEXT("Unknown");

    // The FULL component name, sanitized and otherwise untouched (owner decision).
    // This used to strip a trailing "_<digits>" or bare trailing digits, so
    // Cam_1 and Cam_2 on one host both exported into Cam/ and overwrote each other with no
    // warning. Component names are unique within their actor, so the folders are too.
    // Test: RealisticSensors.Export.SensorFolderIsFullComponentName.
    return SanitizePathName(Component->GetName());
}

FBox FSensorExportUtils::GetActorLocalBounds(const AActor* Actor)
{
    if (!Actor)
    {
        return FBox(ForceInit);
    }
    // bNonColliding=true => include ALL components, matching GetActorBounds(false, ...).
    return Actor->CalculateComponentsBoundingBoxInLocalSpace(/*bNonColliding=*/true);
}

void FSensorExportUtils::WriteLocalBoundingBoxJson(const TSharedPtr<FJsonObject>& Parent, const FBox& LocalBox)
{
    if (!Parent.IsValid())
    {
        return;
    }

    const FVector Center = LocalBox.IsValid ? LocalBox.GetCenter() : FVector::ZeroVector;
    const FVector Extent = LocalBox.IsValid ? LocalBox.GetExtent() : FVector::ZeroVector;

    TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();

    TArray<TSharedPtr<FJsonValue>> CenterArray;
    CenterArray.Add(MakeShared<FJsonValueNumber>(Center.X));
    CenterArray.Add(MakeShared<FJsonValueNumber>(Center.Y));
    CenterArray.Add(MakeShared<FJsonValueNumber>(Center.Z));
    Obj->SetArrayField(TEXT("center"), CenterArray);

    TArray<TSharedPtr<FJsonValue>> ExtentArray;
    ExtentArray.Add(MakeShared<FJsonValueNumber>(Extent.X));
    ExtentArray.Add(MakeShared<FJsonValueNumber>(Extent.Y));
    ExtentArray.Add(MakeShared<FJsonValueNumber>(Extent.Z));
    Obj->SetArrayField(TEXT("extent"), ExtentArray);

    Parent->SetObjectField(TEXT("bounding_box_local"), Obj);
}

FString FSensorExportUtils::GetImageExtension(EImageExportFormat Format)
{
    switch (Format)
    {
        case EImageExportFormat::PNG: return TEXT("png");
        case EImageExportFormat::JPG: return TEXT("jpg");
        case EImageExportFormat::EXR: return TEXT("exr");
        case EImageExportFormat::BMP: return TEXT("bmp");
        default: return TEXT("png");
    }
}

bool FSensorExportUtils::EnsureDirectoryExists(const FString& FilePath)
{
    FString Directory = FPaths::GetPath(FilePath);
    if (Directory.IsEmpty())
    {
        return true;  // No directory component
    }

    IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
    if (!PlatformFile.DirectoryExists(*Directory))
    {
        return PlatformFile.CreateDirectoryTree(*Directory);
    }
    return true;
}


// ============================================================================
// Encoding (worker side)
// ============================================================================
//
// These read the shared payload and never mutate it: every sink that received the record
// holds the same buffer.

namespace
{
    bool SaveCompressed(const TArray64<uint8>& CompressedData, const FString& FilePath)
    {
        if (CompressedData.Num() == 0)
        {
            return false;
        }
        TArray<uint8> OutputData;
        OutputData.SetNumUninitialized(CompressedData.Num());
        FMemory::Memcpy(OutputData.GetData(), CompressedData.GetData(), CompressedData.Num());
        return FFileHelper::SaveArrayToFile(OutputData, *FilePath);
    }

    bool EncodeAndSaveLdr(const TArray<FColor>& Pixels, int32 Width, int32 Height,
                          const FString& FilePath, EImageExportFormat Format, int32 Quality)
    {
        // LDR sensor images are always fully opaque. Alpha arriving here from GPU
        // readback is renderer-internal coverage data, not sensor signal: MRQ forces
        // r.PostProcessing.PropagateAlpha=1 for the whole render (GameOverrideSetting,
        // driven by cvar MoviePipeline.AlphaOutputOverride, engine default true), which
        // made every rgb PNG captured during an MRQ render transparent — viewers
        // composite that as solid black (2026-07-06). Audit of all
        // LDR callers: none packs data into alpha (16-bit lanes pack into R+G, A=255).
        // HDR/EXR exports are deliberately untouched — optical flow packs data into
        // channels there, and EXR alpha is legitimately wanted for compositing.
        // NOTE: forced in each encoder's own scratch copy, never in the payload, which is
        // shared with every other sink the record fanned out to.

        switch (Format)
        {
            case EImageExportFormat::PNG:
            case EImageExportFormat::JPG:
            {
                SCOPE_CYCLE_COUNTER(STAT_ExportEncode);

                IImageWrapperModule& ImageWrapperModule =
                    FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
                TSharedPtr<IImageWrapper> ImageWrapper = ImageWrapperModule.CreateImageWrapper(
                    Format == EImageExportFormat::PNG ? EImageFormat::PNG : EImageFormat::JPEG);
                if (!ImageWrapper.IsValid())
                {
                    return false;
                }

                // FColor is BGRA, which IImageWrapper expects
                TArray<uint8> RawData;
                RawData.SetNumUninitialized(Pixels.Num() * 4);
                FMemory::Memcpy(RawData.GetData(), Pixels.GetData(), RawData.Num());
                for (int32 AlphaIndex = 3; AlphaIndex < RawData.Num(); AlphaIndex += 4)
                {
                    RawData[AlphaIndex] = 255;
                }

                if (!ImageWrapper->SetRaw(RawData.GetData(), RawData.Num(), Width, Height, ERGBFormat::BGRA, 8))
                {
                    return false;
                }
                // PNG ignores the quality argument (0 = default compression); JPG uses it.
                return SaveCompressed(
                    ImageWrapper->GetCompressed(Format == EImageExportFormat::PNG ? 0 : Quality), FilePath);
            }

            case EImageExportFormat::BMP:
            {
                // BMP: no compression, fastest export
                TArray<FColor> Opaque = Pixels;
                for (FColor& Pixel : Opaque)
                {
                    Pixel.A = 255;
                }
                return FFileHelper::CreateBitmap(*FilePath, Width, Height, Opaque.GetData());
            }

            case EImageExportFormat::EXR:
            {
                SCOPE_CYCLE_COUNTER(STAT_ExportEncode);

                IImageWrapperModule& ImageWrapperModule =
                    FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
                TSharedPtr<IImageWrapper> ImageWrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::EXR);
                if (!ImageWrapper.IsValid())
                {
                    return false;
                }

                // Convert FColor (8-bit) to float RGBAF
                TArray<float> FloatData;
                FloatData.SetNumUninitialized(Pixels.Num() * 4);
                float* FloatPtr = FloatData.GetData();
                for (FColor C : Pixels)
                {
                    C.A = 255;
                    const FLinearColor LC = C.ReinterpretAsLinear();
                    *FloatPtr++ = LC.R;
                    *FloatPtr++ = LC.G;
                    *FloatPtr++ = LC.B;
                    *FloatPtr++ = LC.A;
                }

                if (!ImageWrapper->SetRaw(FloatData.GetData(), FloatData.Num() * sizeof(float), Width, Height, ERGBFormat::RGBAF, 32))
                {
                    return false;
                }
                return SaveCompressed(ImageWrapper->GetCompressed(0), FilePath);
            }
        }
        return false;
    }

    bool EncodeAndSaveHdr(const TArray<FLinearColor>& Pixels, int32 Width, int32 Height, const FString& FilePath)
    {
        SCOPE_CYCLE_COUNTER(STAT_ExportEncode);

        IImageWrapperModule& ImageWrapperModule =
            FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
        TSharedPtr<IImageWrapper> ImageWrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::EXR);
        if (!ImageWrapper.IsValid())
        {
            return false;
        }

        // Convert FLinearColor to float RGBAF
        TArray<float> FloatData;
        FloatData.SetNumUninitialized(Pixels.Num() * 4);
        float* FloatPtr = FloatData.GetData();
        for (const FLinearColor& LC : Pixels)
        {
            *FloatPtr++ = LC.R;
            *FloatPtr++ = LC.G;
            *FloatPtr++ = LC.B;
            *FloatPtr++ = LC.A;
        }

        if (!ImageWrapper->SetRaw(FloatData.GetData(), FloatData.Num() * sizeof(float), Width, Height, ERGBFormat::RGBAF, 32))
        {
            return false;
        }
        return SaveCompressed(ImageWrapper->GetCompressed(0), FilePath);
    }
}

// ============================================================================
// Per-file write lanes
// ============================================================================
//
// Every write to one file runs on that file's LANE, in submission order, one at a time.
// Without it, two writes of one path were independent thread-pool tasks: the later call
// could be written first, or fail on the earlier one's handle, and the file kept the OLDER
// content (measured on instance_map.json, 2026-09-24; test
// RealisticSensors.Sink.FileSink.SamePathWritesLandInSubmissionOrder). Different files still
// write in parallel.
//
// A path present in GWriteLanes is OWNED: either a drainer on the export pool (below) is
// running its queue, or a synchronous write is in progress on the caller's thread. A submission to an owned
// path queues; a submission to a free path takes ownership.

namespace
{
    /** One queued write. Run does it. Abandon gives it up without running it — the pool was
     *  destroyed before the lane's drainer started — and settles what Run would have settled:
     *  an async write's pending count, a synchronous hand-off's promise. */
    struct FWriteLaneJob
    {
        TUniqueFunction<void()> Run;
        TUniqueFunction<void()> Abandon;
    };

    FCriticalSection GWriteLaneLock;
    TMap<FString, TArray<FWriteLaneJob>> GWriteLanes;

    /** Lane key: the absolute, normalized path. FString map keys compare case-insensitively,
     *  which is the file system's rule on the platforms this plugin records on. */
    FString WriteLaneKey(const FString& FilePath)
    {
        return FPaths::ConvertRelativePathToFull(FilePath);
    }

    /** Run the lane's jobs in order until it is empty, then release the path. */
    void DrainWriteLane(const FString& Key)
    {
        for (;;)
        {
            FWriteLaneJob Job;
            {
                FScopeLock Guard(&GWriteLaneLock);
                TArray<FWriteLaneJob>& Queue = GWriteLanes.FindChecked(Key);
                if (Queue.Num() == 0)
                {
                    GWriteLanes.Remove(Key);
                    return;
                }
                Job = MoveTemp(Queue[0]);
                Queue.RemoveAt(0);
            }
            Job.Run();
        }
    }

    /** Release a lane whose drainer will never run: the path is free again, and every job
     *  queued on it is abandoned (not run). Without this the lane stayed owned and its jobs
     *  stayed pending for the rest of the process — every later flush timed out, and at the
     *  cap every later submission waited and was skipped.
     *  Test: RealisticSensors.Export.Pool.AbandonedLanesAreReleased. */
    void AbandonWriteLane(const FString& Key)
    {
        TArray<FWriteLaneJob> Jobs;
        {
            FScopeLock Guard(&GWriteLaneLock);
            GWriteLanes.RemoveAndCopyValue(Key, Jobs);
        }
        for (FWriteLaneJob& Job : Jobs)
        {
            Job.Abandon();
        }
    }
}

// ============================================================================
// The export pool
// ============================================================================
//
// Lane drainers run on a thread pool this plugin OWNS (RS ADR-0041), not on the engine's
// GThreadPool. That pool is not one thing: the editor makes it a concurrency-limited wrapper
// over its large pool, a packaged game a bare FQueuedLowLevelThreadPool (LaunchEngineLoop.cpp,
// "Init FQueuedThreadPool's"), and everything else in the process queues on it too — so how
// fast files reached disk depended on the build and on what else was running. A pool of RS's
// own has a thread count RS chooses (rs.Export.Threads) and nothing else's work in it.
//
// Created by the first queued export, destroyed at module shutdown (ShutdownExportPool).
// With no pool to hand a lane to — a platform without threads, or after the shutdown — the
// lane is drained on the submitting thread before the submission returns, so nothing is ever
// queued to a pool that will not run it.

static TAutoConsoleVariable<int32> CVarRsExportThreads(
    TEXT("rs.Export.Threads"),
    0,
    TEXT("Threads in the pool that encodes and writes RealisticSensors files (one file's writes stay in order on any count).\n")
    TEXT("0 = the default: half the logical cores, at least 4, at most 32. READ ONCE, when the first queued export creates the pool,\n")
    TEXT("which a map that records at BeginPlay does before a script can run: set it at STARTUP —\n")
    TEXT("in an ini ([ConsoleVariables] rs.Export.Threads=N in the project's DefaultEngine.ini) or on the command line\n")
    TEXT("(-ini:Engine:[ConsoleVariables]:rs.Export.Threads=N).\n")
    TEXT("A later change is ignored until the process restarts, and says so."),
    ECVF_Default);

namespace
{
    // Ref: RS ADR-0041 "What is measured" (2026-10-05). Half the logical cores, at least 4, at
    // most 32. In that measurement more threads were never worse in either build: the editor
    // build kept gaining to 32 on its heaviest session, the packaged build was flat from 4 up.
    // And the flush bounds around the plugin (5 s at session end, per Manual capture, before a
    // folder is cleared) were sized when this work ran on the engine's wide pool.
    int32 DefaultExportThreads()
    {
        return FMath::Clamp(FPlatformMisc::NumberOfCoresIncludingHyperthreads() / 2, 4, 32);
    }
    constexpr int32 MaxExportThreads = 64;

    // NOTE: the encoders (PNG, EXR) have run on the engine's pool threads until now — task
    // workers in a game, 1 MB pool threads in the editor. FQueuedThreadPool's own default
    // (32 KB) is not known to be enough for them; 1 MB is what they have had. Not measured.
    constexpr uint32 ExportThreadStackSize = 1024 * 1024;

    // All guarded by GExportPoolLock.
    FCriticalSection GExportPoolLock;
    FQueuedThreadPool* GExportPool = nullptr;
    bool bExportPoolShutDown = false;       // module shutdown: lanes drain inline until StartupExportPool
    bool bExportPoolCreateFailed = false;   // lanes drain inline until RetryExportPool (each session)
    bool bExportThreadsCallbackSet = false;

    int32 RequestedExportThreads()
    {
        const int32 Requested = CVarRsExportThreads.GetValueOnAnyThread();
        return FMath::Clamp(Requested > 0 ? Requested : DefaultExportThreads(), 1, MaxExportThreads);
    }

    /** One lane's drainer, as pool work. */
    class FDrainWriteLaneWork final : public IQueuedWork
    {
    public:
        explicit FDrainWriteLaneWork(const FString& InKey) : Key(InKey) {}

        virtual void DoThreadedWork() override
        {
            DrainWriteLane(Key);
            delete this;
        }

        // The pool is being destroyed with this lane never started (the destroy's flush ran
        // out of time): its writes are lost, counted as skipped, and the lane is released.
        virtual void Abandon() override
        {
            AbandonWriteLane(Key);
            delete this;
        }

    private:
        FString Key;
    };

    /** The pool, created on first use; null when lanes must drain inline. GExportPoolLock held. */
    FQueuedThreadPool* FindOrCreateExportPoolLocked()
    {
        if (GExportPool || bExportPoolShutDown || bExportPoolCreateFailed)
        {
            return GExportPool;
        }
        if (!FPlatformProcess::SupportsMultithreading())
        {
            return nullptr;   // as Async(EAsyncExecution::ThreadPool) did: run on the caller
        }

        const int32 NumThreads = RequestedExportThreads();
        FQueuedThreadPool* Pool = FQueuedThreadPool::Allocate();
        // Slightly below normal: an export never preempts the game or render thread.
        if (!Pool->Create(NumThreads, ExportThreadStackSize, TPri_SlightlyBelowNormal, TEXT("RsExportPool")))
        {
            delete Pool;
            // Not retried per export (one Error per file); retried, and reported again, when the
            // next capture session begins (RetryExportPool).
            bExportPoolCreateFailed = true;
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SensorExportUtils: could not create the export pool (%d threads); until the next "
                     "recording session tries again, every queued export is written on the thread that "
                     "submits it"), NumThreads);
            return nullptr;
        }
        GExportPool = Pool;
        UE_LOG(LogRealisticSensors, Log,
            TEXT("SensorExportUtils: export pool created with %d thread(s) (rs.Export.Threads=%d; 0 = the default, %d)"),
            NumThreads, CVarRsExportThreads.GetValueOnAnyThread(), DefaultExportThreads());

        // The count is fixed for the life of the pool; a late change must not look applied.
        if (!bExportThreadsCallbackSet)
        {
            bExportThreadsCallbackSet = true;
            CVarRsExportThreads.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateLambda(
                [](IConsoleVariable* Var)
                {
                    const int32 Running = FSensorExportUtils::GetExportThreadCount();
                    if (Running > 0)
                    {
                        UE_LOG(LogRealisticSensors, Warning,
                            TEXT("SensorExportUtils: rs.Export.Threads set to %d AFTER the export pool was created "
                                 "with %d thread(s): ignored. Set it before the first queued export."),
                            Var->GetInt(), Running);
                    }
                }));
        }
        return GExportPool;
    }

    /** Hand a lane that has just become owned-with-work to a drainer. Not under GWriteLaneLock. */
    void StartWriteLaneDrainer(const FString& Key)
    {
        {
            FScopeLock Guard(&GExportPoolLock);
            if (FQueuedThreadPool* Pool = FindOrCreateExportPoolLocked())
            {
                Pool->AddQueuedWork(new FDrainWriteLaneWork(Key));
                return;
            }
        }
        DrainWriteLane(Key);
    }
}

int32 FSensorExportUtils::GetExportThreadCount()
{
    FScopeLock Guard(&GExportPoolLock);
    return GExportPool ? GExportPool->GetNumThreads() : 0;
}

void FSensorExportUtils::StartupExportPool()
{
    FScopeLock Guard(&GExportPoolLock);
    bExportPoolShutDown = false;
    bExportPoolCreateFailed = false;
}

void FSensorExportUtils::RetryExportPool()
{
    FScopeLock Guard(&GExportPoolLock);
    bExportPoolCreateFailed = false;
}

void FSensorExportUtils::DestroyExportPool(bool bAllowRecreate, float FlushSeconds)
{
    // What is queued is written first, as far as the bound allows. A lane whose drainer has
    // not started when the pool is destroyed is abandoned: released, its writes counted as
    // skipped (AbandonWriteLane). Lanes already draining finish — Destroy waits for them.
    if (!FlushPendingExports(FlushSeconds))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorExportUtils: the export pool is going down with %d export(s) still pending; "
                 "those not already being written are LOST"), GetPendingCount());
    }

    FQueuedThreadPool* Pool = nullptr;
    {
        FScopeLock Guard(&GExportPoolLock);
        Pool = GExportPool;
        GExportPool = nullptr;
        bExportPoolShutDown = !bAllowRecreate;
    }
    // Outside the lock: Destroy waits for the threads' current jobs, and a job may submit.
    if (Pool)
    {
        Pool->Destroy();
        delete Pool;
    }
}

void FSensorExportUtils::ShutdownExportPool()
{
    DestroyExportPool(/*bAllowRecreate*/ false, 5.0f);
}

bool FSensorExportUtils::Submit(const FString& FilePath, TUniqueFunction<bool()>&& Write,
                                bool bSynchronous, const TCHAR* What)
{
    const FString Key = WriteLaneKey(FilePath);

    if (!bSynchronous)
    {
        // Check queue capacity (backpressure)
        if (!TryIncrementPending(FilePath))
        {
            return false;
        }

        // Ensure directory exists on game thread before async dispatch
        EnsureDirectoryExists(FilePath);

        FWriteLaneJob Job;
        Job.Abandon = [FilePath]() { FSensorExportUtils::AbandonPending(FilePath); };
        Job.Run = [Write = MoveTemp(Write), FilePath, What]() mutable
        {
            SCOPE_CYCLE_COUNTER(STAT_ExportWrite);

            if (Write())
            {
                UE_LOG(LogRealisticSensors, Verbose, TEXT("SensorExportUtils: Exported %s%s"), What, *FilePath);
            }
            else
            {
                UE_LOG(LogRealisticSensors, Warning, TEXT("SensorExportUtils: Failed to export %s%s"), What, *FilePath);
            }

            FSensorExportUtils::DecrementPending();
        };

        bool bStartDrainer = false;
        {
            FScopeLock Guard(&GWriteLaneLock);
            if (TArray<FWriteLaneJob>* Queue = GWriteLanes.Find(Key))
            {
                Queue->Add(MoveTemp(Job));
            }
            else
            {
                GWriteLanes.Add(Key).Add(MoveTemp(Job));
                bStartDrainer = true;
            }
        }
        if (bStartDrainer)
        {
            StartWriteLaneDrainer(Key);
        }
        return true;
    }

    // Synchronous: the write has happened when this returns, AFTER every write to the same
    // file submitted before it. Not counted against MaxPendingExports — it is never queued
    // for later, so it cannot pile up.
    EnsureDirectoryExists(FilePath);

    // Queued behind earlier writes, the write is handed to the lane; whichever side CLAIMS it
    // first runs it — the drainer in order, or the caller once the wait below runs out.
    struct FSyncHandOff
    {
        TUniqueFunction<bool()> Write;
        std::atomic<bool> bClaimed{false};
        TPromise<bool> Done;
    };
    TSharedPtr<FSyncHandOff, ESPMode::ThreadSafe> HandOff;
    TFuture<bool> Queued;
    {
        FScopeLock Guard(&GWriteLaneLock);
        if (TArray<FWriteLaneJob>* Queue = GWriteLanes.Find(Key))
        {
            // Earlier writes are pending: run behind them on the lane (the drainer's thread)
            // and wait.
            HandOff = MakeShared<FSyncHandOff, ESPMode::ThreadSafe>();
            HandOff->Write = MoveTemp(Write);
            Queued = HandOff->Done.GetFuture();
            FWriteLaneJob Job;
            Job.Run = [HandOff]()
            {
                if (!HandOff->bClaimed.exchange(true))
                {
                    HandOff->Done.SetValue(HandOff->Write());
                }
            };
            // Abandoned with its lane: not written. The waiting caller is told so (its emitter
            // reports it); a claimed promise is the claimant's to set.
            Job.Abandon = [HandOff]()
            {
                if (!HandOff->bClaimed.exchange(true))
                {
                    HandOff->Done.SetValue(false);
                }
            };
            Queue->Add(MoveTemp(Job));
        }
        else
        {
            // Free: take the lane, so async writes submitted meanwhile queue behind this one.
            GWriteLanes.Add(Key);
        }
    }

    bool bSuccess = false;
    if (HandOff.IsValid())
    {
        if (Queued.WaitFor(FTimespan::FromSeconds(SynchronousWaitSeconds)))
        {
            bSuccess = Queued.Get();
        }
        else if (!HandOff->bClaimed.exchange(true))
        {
            // The writes ahead of it are stuck (a huge encode, a stalled disk). The caller needs
            // this file NOW; write it here. The older writes still queued land AFTER it and
            // overwrite it — the ordering this lane exists for is lost for this file, so say so.
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SensorExportUtils: a synchronous write of %s waited %.0f s behind earlier writes "
                     "of the same file; writing it now, out of order — the earlier content still "
                     "queued will overwrite it"),
                *FilePath, SynchronousWaitSeconds);
            SCOPE_CYCLE_COUNTER(STAT_ExportWrite);
            bSuccess = HandOff->Write();
            // The claimant keeps the promise: the drainer will skip this claimed job, and a
            // TPromise dropped unset asserts in its destructor (UE 5.8 Future.h: check(State->
            // IsComplete())) — fatal, on whichever thread releases the last reference.
            HandOff->Done.SetValue(bSuccess);
        }
        else
        {
            bSuccess = Queued.Get();   // the drainer claimed it just as the wait ran out
        }
    }
    else
    {
        SCOPE_CYCLE_COUNTER(STAT_ExportWrite);
        bSuccess = Write();

        bool bStartDrainer = false;
        {
            FScopeLock Guard(&GWriteLaneLock);
            TArray<FWriteLaneJob>& Queue = GWriteLanes.FindChecked(Key);
            if (Queue.Num() == 0)
            {
                GWriteLanes.Remove(Key);
            }
            else
            {
                bStartDrainer = true;
            }
        }
        if (bStartDrainer)
        {
            StartWriteLaneDrainer(Key);
        }
    }

    // A synchronous write's failure is REPORTED by its emitter (it has the Emit result and
    // owns the retry policy); logging it here too would double every error.
    UE_LOG(LogRealisticSensors, Verbose, TEXT("SensorExportUtils: %s %s%s (synchronous)"),
        bSuccess ? TEXT("Exported") : TEXT("Failed to export"), What, *FilePath);
    return bSuccess;
}

// ============================================================================
// Writers
// ============================================================================

bool FSensorExportUtils::WriteImage(
    const FSensorPayloadRef& Pixels,
    int32 Width,
    int32 Height,
    const FString& FilePath,
    EImageExportFormat Format,
    int32 Quality,
    bool bSynchronous)
{
    // Validate input
    if (Pixels->GetKind() != ESensorRecordKind::LdrImage || Pixels->Num() == 0 || Width <= 0 || Height <= 0)
    {
        return false;
    }

    return Submit(FilePath,
        [Pixels, Width, Height, FilePath, Format, Quality]()
        {
            return EncodeAndSaveLdr(Pixels->GetLdr(), Width, Height, FilePath, Format, Quality);
        },
        bSynchronous, TEXT(""));
}

bool FSensorExportUtils::WriteImageHDR(
    const FSensorPayloadRef& Pixels,
    int32 Width,
    int32 Height,
    const FString& FilePath,
    bool bSynchronous)
{
    // Validate input
    if (Pixels->GetKind() != ESensorRecordKind::HdrImage || Pixels->Num() == 0 || Width <= 0 || Height <= 0)
    {
        return false;
    }

    return Submit(FilePath,
        [Pixels, Width, Height, FilePath]()
        {
            return EncodeAndSaveHdr(Pixels->GetHdr(), Width, Height, FilePath);
        },
        bSynchronous, TEXT("HDR "));
}

bool FSensorExportUtils::WriteString(const FSensorPayloadRef& Text, const FString& FilePath, bool bSynchronous)
{
    // Validate input. NOTE: a DEFERRED payload's text does not exist yet and must not be
    // produced here, on the submitting (game) thread: the write job is its first reader — it
    // produces the text on the export pool — and judges an empty result there.
    // Test: RealisticSensors.Sink.DeferredPayloadIsProducedOnceByItsFirstReader.
    if (Text->GetKind() != ESensorRecordKind::Text || (!Text->IsDeferred() && Text->Num() == 0))
    {
        return false;
    }

    return Submit(FilePath,
        [Text, FilePath]()
        {
            // NOTE: ForceUTF8WithoutBOM, never the default AutoDetect: AutoDetect writes UTF-16LE with a BOM
            // as soon as one character is above 0x7F (FileHelper.cpp, FCString::IsPureAnsi), and UE's JSON
            // writer leaves such characters as they are, so one context value like "café" (ADR-0047) made
            // that one TrackedActors frame UTF-16 among UTF-8 ones, which Python's text readers fail on. An
            // ASCII text's bytes are the same either way (one byte per character below 0x80).
            // Test: RealisticSensors.Context.Frame.WrittenAsUtf8.
            const FString& Content = Text->GetText();
            return !Content.IsEmpty()
                && FFileHelper::SaveStringToFile(Content, *FilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        },
        bSynchronous, TEXT(""));
}

bool FSensorExportUtils::WriteBinary(const FSensorPayloadRef& Bytes, const FString& FilePath, bool bSynchronous,
    bool bAllowEmpty)
{
    // Validate input (a deferred payload: in the job, as WriteString).
    if (Bytes->GetKind() != ESensorRecordKind::Binary || (!Bytes->IsDeferred() && Bytes->Num() == 0 && !bAllowEmpty))
    {
        return false;
    }

    return Submit(FilePath,
        [Bytes, FilePath, bAllowEmpty]()
        {
            const TArray<uint8>& Data = Bytes->GetBinary();
            return (Data.Num() > 0 || bAllowEmpty) && FFileHelper::SaveArrayToFile(Data, *FilePath);
        },
        bSynchronous, TEXT("binary "));
}


