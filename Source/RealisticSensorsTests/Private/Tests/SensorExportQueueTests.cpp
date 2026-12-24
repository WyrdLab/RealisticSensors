// The export queue's backpressure: the game thread WAITS for a full queue, and a file the queue
// still refuses is COUNTED where a reader sees it (RS ADR-0041).
//
// PURPOSE
// FSensorExportUtils caps its queue at MaxPendingExports. A file submitted to a full queue was
// not written; that showed only as a Warning line in the engine log, while every sensor's
// session_stats said nothing was lost. Now the game thread waits for a slot (bounded by
// ExportWaitSeconds), the wait is counted as a cost, and a file is refused only when the bound
// runs out or the submitter is another thread. These tests hold the queue full with lane jobs
// that block on an event the test owns, and read the counts where a client reads them.
//
//   Export.Queue.GameThreadWaitsForSlot   queue full, a slot frees within the bound: the file IS
//                                         written, one wait is counted with its time (reply and
//                                         session_stats), nothing is skipped
//   Export.Queue.SkippedFileIsCounted     queue full past the bound: `exports_skipped` 1 in
//                                         get_recording_status (while recording) and in the
//                                         stop_recording reply, `files_skipped` 1 in the sensor's
//                                         session_stats, an Error for the file and ONE Error at
//                                         session end naming the session and the count
//   Export.Queue.NonCameraSkippedFileIsCounted  the same for a LiDAR (a USensorBase sensor, no
//                                         readback queues): its refused point file is
//                                         `files_skipped` 1 in ITS session_stats, with the wait
//   Export.Queue.OffGameThreadNeverWaits  a submitter on another thread does not wait: the skip
//                                         is immediate, a Warning, and counted
//   Export.Queue.NoWaitWhileExiting       nor does the game thread while the engine is exiting
//   Export.Queue.WaitGivesUpUntilTheQueueMoves
//                                         once one wait ran out its bound, later submissions skip
//                                         at once; the first export that completes re-arms the wait
//   Export.Queue.StalledSkipsAreNotAFlood  while the queue is stalled the first skipped file is an
//                                         Error and later ones at most one line per interval,
//                                         with a running count; every file is still counted
//   Export.Queue.DVSEventFilesAreQueued   the DVS event writers (binary, CSV, EVT2) are queued
//                                         exports: pending until written (a flush waits for them),
//                                         on their file's lane, with the bytes they always wrote
//   Export.Queue.DVSEventFileSkipIsCounted  refused by a full queue they are counted, not dropped
//                                         in silence
//   Export.Queue.CleanSessionReportsZero  the same fields, always written, 0 for a session that
//                                         lost nothing — stop_recording, get_recording_status
//                                         (recording or not), start_recording's previous_session
//   Export.Pool.WritesRunOnTheExportPool  a queued write runs on a thread of the plugin's own
//                                         pool, not on the engine's
//   Export.Pool.ThreadCountFromCVar       rs.Export.Threads is the pool's size when the pool is
//                                         created; a change after that is ignored with a Warning
//   Export.Pool.AbandonedLanesAreReleased a pool destroyed with lanes it never started: their
//                                         writes are counted as skipped, their pending count and
//                                         their paths are released (a later flush and write work)
//   Export.Pool.ShutdownThenInline        after ShutdownExportPool a queued export is written on
//                                         the submitting thread; StartupExportPool re-arms the pool
//
// There is no renderer under -nullrhi: UTestCameraSensor's readback queue is a fake, and with
// bEmitOnExport each exported frame emits one queued text record through the file sink.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Export.Queue; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestExportAccess.h"
#include "../TestCameraSensor.h"
#include "../TestFrameWorkerOwner.h"
#include "Api/SensorApiSubsystem.h"
#include "Async/Async.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "HAL/ThreadManager.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

/** FSensorExportUtils' automation fence (its friend): queue a lane job that blocks, or one that
 *  reports where it ran; start the export pool over. */
struct FRSExportQueueTestAccess
{
    /** Queue Job as the write of Path. True when queued. */
    static bool SubmitJob(const FString& Path, TUniqueFunction<bool()>&& Job)
    {
        return FSensorExportUtils::Submit(Path, MoveTemp(Job), /*bSynchronous*/ false, TEXT(""));
    }

    /** Flush (up to FlushSeconds), destroy the export pool and let the next queued export
     *  create it again — with rs.Export.Threads as it is then. */
    static void RecreateExportPool(float FlushSeconds = 5.0f)
    {
        FSensorExportUtils::DestroyExportPool(/*bAllowRecreate*/ true, FlushSeconds);
    }

    /** WaitForSlot's un-signalled re-check interval. */
    static double& SlotRecheckSeconds() { return FSensorExportUtils::SlotRecheckSeconds; }

    /** The least time between two stalled-queue skip Errors. */
    static double& StalledSkipLogSeconds() { return FSensorExportUtils::StalledSkipLogSeconds; }

    /** Replace "is the engine exiting?"; returns what was there. */
    static bool (*SwapExitRequested(bool (*Fn)()))()
    {
        bool (*Old)() = FSensorExportUtils::ExitRequestedFn;
        FSensorExportUtils::ExitRequestedFn = Fn;
        return Old;
    }

    /** UDVSSensor's three event files: each emits the data record a frame's delivery emits for it
     *  (UDVSSensor::MakeEventFileRecord, through the camera base's emit with a frame's settings) with the batch's
     *  timing, to the sensor's sinks and folder as they are now (the settings a capture would copy:
     *  MakeFrameSettings), and returns the file the FILE sink queued for it, relative to the sensor's
     *  export folder — the frame's output_files entry — or none. */
    static FSensorTimingInfo BatchTiming(const FDVSEventBatch& Batch)
    {
        FSensorTimingInfo Timing;
        Timing.FrameNumber = Batch.FrameNumber;
        Timing.CaptureStartNs = Batch.CaptureStartNs;
        Timing.CaptureEndNs = Batch.CaptureEndNs;
        return Timing;
    }
    static FString DvsEventFile(UDVSSensor* Dvs, EDVSOutputType Type, const TCHAR* Subfolder, const FDVSEventBatch& Batch)
    {
        const FSensorFrameRecord Record = UDVSSensor::MakeEventFileRecord(Type, Subfolder,
            MakeShared<const FDVSEventBatch, ESPMode::ThreadSafe>(Batch));
        const FSensorFrameSettings Settings = Dvs->MakeFrameSettings();
        return FSensorOutput::EmitFrameData(Settings.Identity, Settings.Target, BatchTiming(Batch), Record.Channel,
            Record.Extension, Record.Payload, Record.DataEncoding);
    }
    static FString DvsBinary(UDVSSensor* Dvs, const FDVSEventBatch& Batch) { return DvsEventFile(Dvs, EDVSOutputType::EventsBinary, TEXT("events"), Batch); }
    static FString DvsCsv(UDVSSensor* Dvs, const FDVSEventBatch& Batch) { return DvsEventFile(Dvs, EDVSOutputType::EventsCSV, TEXT("events_csv"), Batch); }
    static FString DvsEvt2(UDVSSensor* Dvs, const FDVSEventBatch& Batch) { return DvsEventFile(Dvs, EDVSOutputType::EventsEVT2, TEXT("events_evt2"), Batch); }

    /** Queue a write of Path that waits for Release before it writes. True when queued. */
    static bool SubmitBlocked(const FString& Path, FEvent* Release)
    {
        return FSensorExportUtils::Submit(Path,
            [Release, Path]() { Release->Wait(); return FFileHelper::SaveStringToFile(TEXT("blocked"), *Path); },
            /*bSynchronous*/ false, TEXT(""));
    }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr float Step = 0.1f;
    const TCHAR* OutputRoot = TEXT("RealisticSensorsTests");

    FString SessionDir(const TCHAR* SessionName)
    {
        return FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), SessionName);
    }

    /**
     * Holds the export queue FULL until released, and puts every static it moved back.
     * Hold() sets MaxPendingExports to the number of blocked jobs it queues, each on its own
     * file under Dir and its own release event, so the next asynchronous submission finds no
     * slot; WaitSeconds is how long the game thread then waits for one (ExportWaitSeconds).
     */
    struct FFullQueue
    {
        const int32 SavedMaxPending = FSensorExportUtils::MaxPendingExports;
        const double SavedWaitSeconds = FSensorExportUtils::ExportWaitSeconds;
        const double SavedRecheckSeconds = FRSExportQueueTestAccess::SlotRecheckSeconds();
        TArray<FEvent*> Releases;
        FString Dir;
        bool bReleased = false;

        explicit FFullQueue(const FString& InDir) : Dir(InDir)
        {
            IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        }

        bool Hold(int32 Jobs, double WaitSeconds)
        {
            FSensorExportUtils::FlushPendingExports(10.0f);
            FSensorExportUtils::MaxPendingExports = Jobs;
            FSensorExportUtils::ExportWaitSeconds = WaitSeconds;
            bool bQueued = true;
            for (int32 i = 0; i < Jobs; ++i)
            {
                Releases.Add(FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ true));
                bQueued &= FRSExportQueueTestAccess::SubmitBlocked(Dir / FString::Printf(TEXT("blocked_%d.txt"), i), Releases.Last());
            }
            return bQueued && FSensorExportUtils::GetPendingCount() == Jobs;
        }

        /** Let blocked job Index write, and wait until it has completed. */
        bool ReleaseOne(int32 Index)
        {
            const int64 Completed = FSensorExportUtils::GetQueueStats().TotalExportsCompleted;
            Releases[Index]->Trigger();
            const double GiveUp = FPlatformTime::Seconds() + 10.0;
            while (FSensorExportUtils::GetQueueStats().TotalExportsCompleted == Completed && FPlatformTime::Seconds() < GiveUp)
            {
                FPlatformProcess::Sleep(0.001f);
            }
            return FSensorExportUtils::GetQueueStats().TotalExportsCompleted > Completed;
        }

        void ReleaseAll()
        {
            if (!bReleased)
            {
                bReleased = true;
                for (FEvent* Release : Releases) { Release->Trigger(); }
                FSensorExportUtils::FlushPendingExports(10.0f);
                FSensorExportUtils::MaxPendingExports = SavedMaxPending;
                FSensorExportUtils::ExportWaitSeconds = SavedWaitSeconds;
                FRSExportQueueTestAccess::SlotRecheckSeconds() = SavedRecheckSeconds;
            }
        }

        ~FFullQueue()
        {
            ReleaseAll();
            for (FEvent* Release : Releases) { FPlatformProcess::ReturnSynchEventToPool(Release); }
            IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        }
    };

    /**
     * rs.Export.Threads = N for the pool the next queued export creates, and everything put
     * back on the way out: the pool destroyed again (so the next export re-reads the variable),
     * and the variable's value AND its set-by priority as found — a test that left it at
     * SetByCode would make every later, lower-priority setting of it (an ini) a silent no-op.
     */
    struct FScopedExportThreads
    {
        IConsoleVariable* const Threads = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.Export.Threads"));
        const int32 SavedValue = Threads ? Threads->GetInt() : 0;
        const EConsoleVariableFlags SavedSetBy =
            Threads ? static_cast<EConsoleVariableFlags>(Threads->GetFlags() & ECVF_SetByMask) : ECVF_SetByConstructor;

        explicit FScopedExportThreads(int32 Count)
        {
            FRSExportQueueTestAccess::RecreateExportPool();   // no pool: setting the variable is silent
            if (Threads) { Threads->Set(Count, ECVF_SetByCode); }
        }

        void Restore()
        {
            if (bRestored) { return; }
            bRestored = true;
            FRSExportQueueTestAccess::RecreateExportPool();
            if (Threads)
            {
                Threads->Unset(ECVF_SetByCode);   // pops it where the build keeps cvar history
                if (Threads->GetInt() != SavedValue)
                {
                    Threads->Set(SavedValue, ECVF_SetByCode);
                }
                Threads->ClearFlags(ECVF_SetByMask);
                Threads->SetFlags(SavedSetBy);
            }
        }

        ~FScopedExportThreads() { Restore(); }

        bool bRestored = false;

        bool IsRestored() const
        {
            return Threads && Threads->GetInt() == SavedValue
                && static_cast<EConsoleVariableFlags>(Threads->GetFlags() & ECVF_SetByMask) == SavedSetBy;
        }
    };

    /** A World camera whose every capture exports in its tick and emits one queued text file. */
    UTestCameraSensor* EmittingCamera(RealisticSensorsTests::FControllerFixture& Fx, USensorWorldSubsystem* WS)
    {
        UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->bSynchronousFlushLands = true;
        S->bEmitOnExport = true;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }

    TSharedPtr<FJsonObject> StartViaRpc(USensorApiSubsystem* Api, const TCHAR* SessionName, bool bForce,
                                        int32& OutCode, FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("mode"), TEXT("EveryFrame"));
        P->SetStringField(TEXT("output_path"), OutputRoot);
        P->SetBoolField(TEXT("force"), bForce);
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("start_recording"), P, OutCode, OutMsg);
    }

    TSharedPtr<FJsonObject> Call(USensorApiSubsystem* Api, const TCHAR* Method)
    {
        int32 Code = 0;
        FString Msg;
        return Api->InvokeMethod(Method, MakeShared<FJsonObject>(), Code, Msg);
    }

    TSharedPtr<FJsonObject> ReadJsonFile(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        if (!FFileHelper::LoadFileToString(Text, *Path))
        {
            return nullptr;
        }
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
        return FJsonSerializer::Deserialize(Reader, Root) ? Root : nullptr;
    }

    /** An integer field that must be PRESENT: -999 when the object or the field is missing. */
    int64 Num(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Field)
    {
        double V = -999.0;
        return (Obj.IsValid() && Obj->TryGetNumberField(Field, V)) ? static_cast<int64>(V) : -999;
    }

    /** A number field that must be PRESENT: -999 when the object or the field is missing. */
    double Real(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Field)
    {
        double V = -999.0;
        return (Obj.IsValid() && Obj->TryGetNumberField(Field, V)) ? V : -999.0;
    }

    TSharedPtr<FJsonObject> SessionStats(const FString& SensorDir)
    {
        const TSharedPtr<FJsonObject> Config = ReadJsonFile(SensorDir / TEXT("sensor_config.json"));
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        return (Config.IsValid() && Config->TryGetObjectField(TEXT("session_stats"), Stats)) ? *Stats : nullptr;
    }
}

// ----------------------------------------------------------------------------
// A refused file is counted for the session and for the sensor, and the session says so
// ----------------------------------------------------------------------------
//
// Three captures; the queue is held full during the second for LONGER than the game thread
// waits (50 ms here), so that frame's file is refused.
// Red against the code before ADR-0041: no reply carried the count, session_stats had no
// files_skipped (it said captured 3 / exported 3 / dropped 0) and nothing was logged at
// session end.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueSkipCountedTest,
    "RealisticSensors.Export.Queue.SkippedFileIsCounted",
    TestFlags)

bool FRSExportQueueSkipCountedTest::RunTest(const FString& Parameters)
{
    const TCHAR* Session = TEXT("ExportQueueSkip");
    IFileManager::Get().DeleteDirectory(*SessionDir(Session), /*RequireExists*/ false, /*Tree*/ true);

    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    WS->bSynchronousCapture = true;      // each frame exports in the tick that captured it
    WS->bExportActorMetadata = false;    // the sensor's file is the only queued one per frame
    UTestCameraSensor* Camera = EmittingCamera(Fx, WS);

    FFullQueue Full(FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueSkip_blocked")));

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid() || !Camera->IsInitialized())
    {
        AddError(FString::Printf(TEXT("the session did not start with an initialized camera: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString SensorDir = Camera->GetExportBasePath();

    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // frame 0: room in the queue
    TestEqual(TEXT("precondition: frame 0 was exported in its tick"), Camera->Exported.Num(), 1);
    TestEqual(TEXT("recording, nothing refused yet: exports_skipped is 0"),
        Num(Call(Api, TEXT("get_recording_status")), TEXT("exports_skipped")), (int64)0);

    if (!TestTrue(TEXT("precondition: the queue is held full"), Full.Hold(1, /*WaitSeconds*/ 0.05))) { WS->StopRecording(); return false; }
    // On the game thread the file is given up only after the wait: an Error, naming the file.
    AddExpectedErrorPlain(TEXT("Export skipped - queue full (1 pending) after the game thread waited"),
        EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // frame 1: waited, then refused
    TestEqual(TEXT("precondition: frame 1 was handed to export"), Camera->Exported.Num(), 2);
    TestEqual(TEXT("while recording: get_recording_status exports_skipped counts the refused file"),
        Num(Call(Api, TEXT("get_recording_status")), TEXT("exports_skipped")), (int64)1);

    Full.ReleaseAll();
    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // frame 2: room again

    // ONE Error at session end, naming the session and the count. (The expectation is also the
    // check that it was logged: a test with no other failure fails on an expected message that
    // did not occur exactly this many times.)
    AddExpectedErrorPlain(FString::Printf(TEXT("session '%s' LOST 1 file(s)"), Session),
        EAutomationExpectedErrorFlags::Contains, 1);
    // The sensor's own session line is a Warning once it lost a file.
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    const TSharedPtr<FJsonObject> Stop = Call(Api, TEXT("stop_recording"));
    TestEqual(TEXT("stop_recording: frames_captured"), Num(Stop, TEXT("frames_captured")), (int64)3);
    TestEqual(TEXT("stop_recording: exports_skipped"), Num(Stop, TEXT("exports_skipped")), (int64)1);
    TestEqual(TEXT("stop_recording: the wait that ran out is a wait"), Num(Stop, TEXT("export_waits")), (int64)1);
    TestTrue(TEXT("stop_recording: it lasted the bound (about 50 ms)"), Real(Stop, TEXT("export_wait_ms")) >= 45.0);

    const TSharedPtr<FJsonObject> Stats = SessionStats(SensorDir);
    bool bFinal = false;
    TestTrue(TEXT("the sensor's final session_stats were written"),
        Stats.IsValid() && Stats->TryGetBoolField(TEXT("final"), bFinal) && bFinal);
    TestEqual(TEXT("session_stats: frames_exported counts frames HANDED to export"), Num(Stats, TEXT("frames_exported")), (int64)3);
    TestEqual(TEXT("session_stats: files_skipped names the file the queue refused"), Num(Stats, TEXT("files_skipped")), (int64)1);
    TestEqual(TEXT("session_stats: export_waits"), Num(Stats, TEXT("export_waits")), (int64)1);
    TestTrue(TEXT("session_stats: export_wait_ms"), Real(Stats, TEXT("export_wait_ms")) >= 45.0);

    TestTrue(TEXT("frame 0's file is on disk"), IFileManager::Get().FileExists(*(SensorDir / TEXT("data/000000.txt"))));
    TestFalse(TEXT("frame 1's file is NOT on disk (the refused one)"), IFileManager::Get().FileExists(*(SensorDir / TEXT("data/000001.txt"))));
    TestTrue(TEXT("frame 2's file is on disk"), IFileManager::Get().FileExists(*(SensorDir / TEXT("data/000002.txt"))));

    TestEqual(TEXT("not recording: get_recording_status exports_skipped is 0"),
        Num(Call(Api, TEXT("get_recording_status")), TEXT("exports_skipped")), (int64)0);
    return true;
}

// ----------------------------------------------------------------------------
// A refused file of a sensor without readback queues is counted for that sensor
// ----------------------------------------------------------------------------
//
// A LiDAR writing one point file a frame, in a world session of three captures. A frame's file is
// submitted when the frame is delivered, at the start of the next capture; the queue is held full
// while the second frame is, for longer than the game thread waits. The LiDAR had no
// session_stats: the file was in the session's exports_skipped and nowhere else.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueNonCameraSkipCountedTest,
    "RealisticSensors.Export.Queue.NonCameraSkippedFileIsCounted",
    TestFlags)

bool FRSExportQueueNonCameraSkipCountedTest::RunTest(const FString& Parameters)
{
    const TCHAR* Session = TEXT("ExportQueueNonCameraSkip");
    IFileManager::Get().DeleteDirectory(*SessionDir(Session), /*RequireExists*/ false, /*Tree*/ true);

    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    WS->bExportActorMetadata = false;    // the LiDAR's point file is the only queued file per frame

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
    Lidar->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Lidar->GetCommonSettings().bExportFrameMetadata = false;
    Lidar->Outputs.Reset();
    Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("csv"), ELiDAROutputType::PointCloudCSV));
    Lidar->bShowScanPreview = false;
    Lidar->ScanConfig.PointsPerSecond = 1000;        // nothing to hit: every frame is its CSV header
    Fx.HostActor->AddInstanceComponent(Lidar);
    Lidar->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Lidar));

    FFullQueue Full(FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueNonCameraSkip_blocked")));

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid() || !Lidar->IsInitialized())
    {
        AddError(FString::Printf(TEXT("the session did not start with an initialized LiDAR: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString SensorDir = Lidar->GetExportBasePath();

    auto Computed = [Lidar]()
    {
        return FRSFrameWorkerTestAccess::WaitUntilAllFinished(*Lidar->GetFramePipelineForTest().GetFrameWorkerForTest(), 10.0);
    };
    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // captures frame 0
    bool bComputed = Computed();
    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // delivers frame 0: room in the queue; captures frame 1
    bComputed &= Computed();
    if (!TestTrue(TEXT("precondition: each frame was computed before the next capture"), bComputed)
        || !TestTrue(TEXT("precondition: the queue is held full"), Full.Hold(1, /*WaitSeconds*/ 0.05))) { WS->StopRecording(); return false; }
    AddExpectedErrorPlain(TEXT("Export skipped - queue full (1 pending) after the game thread waited"),
        EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // delivers frame 1: waited, then refused; captures frame 2
    Full.ReleaseAll();                                                   // the session's end delivers frame 2: room again

    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedErrorPlain(FString::Printf(TEXT("session '%s' LOST 1 file(s)"), Session),
        EAutomationExpectedErrorFlags::Contains, 1);
    const TSharedPtr<FJsonObject> Stop = Call(Api, TEXT("stop_recording"));
    TestEqual(TEXT("stop_recording: exports_skipped"), Num(Stop, TEXT("exports_skipped")), (int64)1);

    const TSharedPtr<FJsonObject> Stats = SessionStats(SensorDir);
    bool bFinal = false;
    TestTrue(TEXT("the LiDAR's final session_stats were written"),
        Stats.IsValid() && Stats->TryGetBoolField(TEXT("final"), bFinal) && bFinal);
    TestEqual(TEXT("session_stats: frames_captured"), Num(Stats, TEXT("frames_captured")), (int64)3);
    TestEqual(TEXT("session_stats: frames_exported counts frames HANDED to export"), Num(Stats, TEXT("frames_exported")), (int64)3);
    TestEqual(TEXT("session_stats: files_skipped names the file the queue refused"), Num(Stats, TEXT("files_skipped")), (int64)1);
    TestEqual(TEXT("session_stats: export_waits"), Num(Stats, TEXT("export_waits")), (int64)1);
    TestTrue(TEXT("session_stats: export_wait_ms"), Real(Stats, TEXT("export_wait_ms")) >= 45.0);

    TestTrue(TEXT("frame 0's file is on disk"), IFileManager::Get().FileExists(*(SensorDir / TEXT("csv/000000.csv"))));
    TestFalse(TEXT("frame 1's file is NOT on disk (the refused one)"), IFileManager::Get().FileExists(*(SensorDir / TEXT("csv/000001.csv"))));
    TestTrue(TEXT("frame 2's file is on disk"), IFileManager::Get().FileExists(*(SensorDir / TEXT("csv/000002.csv"))));
    return true;
}

// ----------------------------------------------------------------------------
// The fields are always written: 0 for a session that lost nothing
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueCleanSessionTest,
    "RealisticSensors.Export.Queue.CleanSessionReportsZero",
    TestFlags)

bool FRSExportQueueCleanSessionTest::RunTest(const FString& Parameters)
{
    const TCHAR* SessionA = TEXT("ExportQueueCleanA");
    const TCHAR* SessionB = TEXT("ExportQueueCleanB");
    IFileManager::Get().DeleteDirectory(*SessionDir(SessionA), /*RequireExists*/ false, /*Tree*/ true);
    IFileManager::Get().DeleteDirectory(*SessionDir(SessionB), /*RequireExists*/ false, /*Tree*/ true);

    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    WS->bSynchronousCapture = true;
    UTestCameraSensor* Camera = EmittingCamera(Fx, WS);

    TestEqual(TEXT("no session yet: get_recording_status writes exports_skipped 0"),
        Num(Call(Api, TEXT("get_recording_status")), TEXT("exports_skipped")), (int64)0);

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, SessionA, /*bForce*/ false, Code, Msg).IsValid() || !Camera->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session A did not start with an initialized camera: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString DirA = Camera->GetExportBasePath();
    for (int32 i = 0; i < 3; ++i) { RealisticSensorsTests::TickWorld(Fx.World, Step); }
    TestEqual(TEXT("recording: get_recording_status writes exports_skipped 0"),
        Num(Call(Api, TEXT("get_recording_status")), TEXT("exports_skipped")), (int64)0);
    TestEqual(TEXT("recording: get_recording_status writes export_waits 0"),
        Num(Call(Api, TEXT("get_recording_status")), TEXT("export_waits")), (int64)0);
    TestEqual(TEXT("recording: get_recording_status writes export_wait_ms 0"),
        Real(Call(Api, TEXT("get_recording_status")), TEXT("export_wait_ms")), 0.0);

    // A takeover stops session A: its count rides previous_session.
    const TSharedPtr<FJsonObject> StartB = StartViaRpc(Api, SessionB, /*bForce*/ true, Code, Msg);
    const TSharedPtr<FJsonObject>* Previous = nullptr;
    if (!StartB.IsValid() || !StartB->TryGetObjectField(TEXT("previous_session"), Previous))
    {
        AddError(FString::Printf(TEXT("session B did not take over with a previous_session: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    TestEqual(TEXT("start_recording previous_session writes exports_skipped 0"), Num(*Previous, TEXT("exports_skipped")), (int64)0);
    TestEqual(TEXT("start_recording previous_session writes export_waits 0"), Num(*Previous, TEXT("export_waits")), (int64)0);
    TestEqual(TEXT("start_recording previous_session writes export_wait_ms 0"), Real(*Previous, TEXT("export_wait_ms")), 0.0);
    TestEqual(TEXT("A's final session_stats write files_skipped 0"), Num(SessionStats(DirA), TEXT("files_skipped")), (int64)0);
    TestEqual(TEXT("A's final session_stats write export_waits 0"), Num(SessionStats(DirA), TEXT("export_waits")), (int64)0);
    TestEqual(TEXT("A's final session_stats write export_wait_ms 0"), Real(SessionStats(DirA), TEXT("export_wait_ms")), 0.0);

    const FString DirB = Camera->GetExportBasePath();
    RealisticSensorsTests::TickWorld(Fx.World, Step);
    const TSharedPtr<FJsonObject> Stop = Call(Api, TEXT("stop_recording"));
    TestEqual(TEXT("stop_recording writes exports_skipped 0"), Num(Stop, TEXT("exports_skipped")), (int64)0);
    TestEqual(TEXT("stop_recording writes export_waits 0"), Num(Stop, TEXT("export_waits")), (int64)0);
    TestEqual(TEXT("stop_recording writes export_wait_ms 0"), Real(Stop, TEXT("export_wait_ms")), 0.0);
    TestEqual(TEXT("B's final session_stats write files_skipped 0"), Num(SessionStats(DirB), TEXT("files_skipped")), (int64)0);
    return true;
}

// ----------------------------------------------------------------------------
// Queue full on the game thread, a slot frees within the bound: the file is written
// ----------------------------------------------------------------------------
//
// The queue is held full; a helper thread frees it once it SEES the game thread waiting (the
// wait is counted as it begins), so the order is fixed, not timed. The submission that found
// the queue full returns queued, its file lands, the wait is counted with its time, and nothing
// is skipped — so nothing is logged above Log.
// The wake-up must be the completing export's SIGNAL: the wait's own re-check of the queue is
// set to a minute and its bound to 5 s, so a build whose completion does not signal wakes only
// at the bound and fails the timing check (it would still write the file).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueWaitTest,
    "RealisticSensors.Export.Queue.GameThreadWaitsForSlot",
    TestFlags)

bool FRSExportQueueWaitTest::RunTest(const FString& Parameters)
{
    const TCHAR* Session = TEXT("ExportQueueWait");
    IFileManager::Get().DeleteDirectory(*SessionDir(Session), /*RequireExists*/ false, /*Tree*/ true);

    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    WS->bSynchronousCapture = true;
    WS->bExportActorMetadata = false;
    UTestCameraSensor* Camera = EmittingCamera(Fx, WS);

    FFullQueue Full(FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueWait_blocked")));

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid() || !Camera->IsInitialized())
    {
        AddError(FString::Printf(TEXT("the session did not start with an initialized camera: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString SensorDir = Camera->GetExportBasePath();
    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // frame 0: room in the queue

    // Bound 5 s, un-signalled re-check 60 s: only the completing export's signal ends the wait early.
    if (!TestTrue(TEXT("precondition: the queue is held full"), Full.Hold(1, /*WaitSeconds*/ 5.0))) { WS->StopRecording(); return false; }
    FRSExportQueueTestAccess::SlotRecheckSeconds() = 60.0;
    const int64 WaitsBefore = FSensorExportUtils::GetQueueStats().TotalExportWaits;
    FEvent* Release = Full.Releases[0];
    TFuture<bool> Releaser = Async(EAsyncExecution::Thread, [Release, WaitsBefore]()
    {
        // Free the slot once the game thread is waiting for it (or give up after 10 s, so a
        // build that never waits fails this test instead of hanging it).
        const double GiveUp = FPlatformTime::Seconds() + 10.0;
        bool bSawWait = false;
        while (!(bSawWait = FSensorExportUtils::GetQueueStats().TotalExportWaits > WaitsBefore)
               && FPlatformTime::Seconds() < GiveUp)
        {
            FPlatformProcess::Sleep(0.001f);
        }
        Release->Trigger();
        return bSawWait;
    });

    const double TickStart = FPlatformTime::Seconds();
    RealisticSensorsTests::TickWorld(Fx.World, Step);                    // frame 1: waits, then queued
    const double TickSeconds = FPlatformTime::Seconds() - TickStart;
    TestTrue(TEXT("the slot was freed while the game thread was waiting for it"), Releaser.Get());
    TestTrue(FString::Printf(TEXT("the wait ended on the completing export's signal, not at the 5 s bound (tick took %.3f s)"), TickSeconds),
        TickSeconds < 2.5);
    Full.ReleaseAll();

    const TSharedPtr<FJsonObject> Stop = Call(Api, TEXT("stop_recording"));
    TestEqual(TEXT("stop_recording: nothing skipped"), Num(Stop, TEXT("exports_skipped")), (int64)0);
    TestEqual(TEXT("stop_recording: one wait"), Num(Stop, TEXT("export_waits")), (int64)1);
    TestTrue(TEXT("stop_recording: the wait took time"), Real(Stop, TEXT("export_wait_ms")) > 0.0);

    const TSharedPtr<FJsonObject> Stats = SessionStats(SensorDir);
    TestEqual(TEXT("session_stats: files_skipped"), Num(Stats, TEXT("files_skipped")), (int64)0);
    TestEqual(TEXT("session_stats: export_waits"), Num(Stats, TEXT("export_waits")), (int64)1);
    TestTrue(TEXT("session_stats: export_wait_ms"), Real(Stats, TEXT("export_wait_ms")) > 0.0);

    FString OnDisk;
    FFileHelper::LoadFileToString(OnDisk, *(SensorDir / TEXT("data/000001.txt")));
    TestEqual(TEXT("the file that found the queue full IS on disk"), OnDisk, FString(TEXT("frame 1")));
    return true;
}

// ----------------------------------------------------------------------------
// A submitter that is not the game thread never waits
// ----------------------------------------------------------------------------
//
// An export job that submits another export holds a pool thread; if it waited for the pool to
// free a slot it could stall the pool. Off the game thread a full queue is an immediate skip
// (a Warning), counted in the process totals and in that thread's account.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueOffThreadTest,
    "RealisticSensors.Export.Queue.OffGameThreadNeverWaits",
    TestFlags)

bool FRSExportQueueOffThreadTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueOffThread"));
    FFullQueue Full(Dir);
    // A bound a wrongly waiting thread could not be mistaken for.
    if (!TestTrue(TEXT("precondition: the queue is held full"), Full.Hold(1, /*WaitSeconds*/ 5.0))) { return false; }

    const FExportQueueStats Before = FSensorExportUtils::GetQueueStats();
    AddExpectedMessagePlain(TEXT("Export skipped - queue full (1 pending): "), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    struct FOutcome
    {
        bool bQueued = true;
        double Seconds = 0.0;
        FExportAccount Account;
    };
    const FString Path = Dir / TEXT("off_thread.txt");
    const FOutcome Outcome = Async(EAsyncExecution::Thread, [Path]()
    {
        FOutcome Out;
        FScopedExportAccount Scope(Out.Account);
        const double Start = FPlatformTime::Seconds();
        Out.bQueued = FRSFileWriterTestAccess::QueueText(FString(TEXT("never written")), Path);
        Out.Seconds = FPlatformTime::Seconds() - Start;
        return Out;
    }).Get();

    const FExportQueueStats After = FSensorExportUtils::GetQueueStats();
    TestFalse(TEXT("the submission was refused"), Outcome.bQueued);
    TestTrue(FString::Printf(TEXT("at once, not after the 5 s bound (%.3f s)"), Outcome.Seconds), Outcome.Seconds < 1.0);
    TestEqual(TEXT("process totals: one more skipped"), After.TotalExportsSkipped - Before.TotalExportsSkipped, (int64)1);
    TestEqual(TEXT("process totals: no wait"), After.TotalExportWaits - Before.TotalExportWaits, (int64)0);
    TestEqual(TEXT("that thread's account: one skipped"), Outcome.Account.FilesSkipped, (int64)1);
    TestEqual(TEXT("that thread's account: no wait"), Outcome.Account.Waits, (int64)0);

    Full.ReleaseAll();
    TestFalse(TEXT("the refused file was never written"), IFileManager::Get().FileExists(*Path));
    return true;
}

// ----------------------------------------------------------------------------
// The game thread does not wait while the engine is exiting
// ----------------------------------------------------------------------------
//
// A shutdown that still has files to submit must not park for the bound on each. The engine's
// own flag cannot be raised without exiting the process, so the test swaps the question.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueExitingTest,
    "RealisticSensors.Export.Queue.NoWaitWhileExiting",
    TestFlags)

bool FRSExportQueueExitingTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueExiting"));
    FFullQueue Full(Dir);
    if (!TestTrue(TEXT("precondition: the queue is held full"), Full.Hold(1, /*WaitSeconds*/ 5.0))) { return false; }

    AddExpectedMessagePlain(TEXT("not waited for (the engine is exiting)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    const FExportQueueStats Before = FSensorExportUtils::GetQueueStats();
    bool (*const RealQuestion)() = FRSExportQueueTestAccess::SwapExitRequested([] { return true; });
    const double Start = FPlatformTime::Seconds();
    const bool bQueued = FRSFileWriterTestAccess::QueueText(FString(TEXT("never written")), Dir / TEXT("exiting.txt"));
    const double Seconds = FPlatformTime::Seconds() - Start;
    FRSExportQueueTestAccess::SwapExitRequested(RealQuestion);
    const FExportQueueStats After = FSensorExportUtils::GetQueueStats();

    TestFalse(TEXT("the submission was refused"), bQueued);
    TestTrue(FString::Printf(TEXT("at once, not after the 5 s bound (%.3f s)"), Seconds), Seconds < 1.0);
    TestEqual(TEXT("counted as skipped"), After.TotalExportsSkipped - Before.TotalExportsSkipped, (int64)1);
    TestEqual(TEXT("no wait began"), After.TotalExportWaits - Before.TotalExportWaits, (int64)0);
    return true;
}

// ----------------------------------------------------------------------------
// One wait that runs out is the last, until the queue moves
// ----------------------------------------------------------------------------
//
// A stalled disk: nothing completes. The first submission waits its whole bound (50 ms here)
// and is skipped; the next must NOT wait the bound again — at 5 s a file that turns one
// 17-file frame into 85 s of frozen game thread. It is skipped at once. When an export does
// complete, the wait is worth it again: the next submission that finds the queue full waits.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueBreakerTest,
    "RealisticSensors.Export.Queue.WaitGivesUpUntilTheQueueMoves",
    TestFlags)

bool FRSExportQueueBreakerTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueBreaker"));
    FFullQueue Full(Dir);
    if (!TestTrue(TEXT("precondition: the queue is held full by two jobs"), Full.Hold(2, /*WaitSeconds*/ 0.05))) { return false; }

    AddExpectedErrorPlain(TEXT("after the game thread waited"), EAutomationExpectedErrorFlags::Contains, 2);
    // Two files are skipped unwaited (2 and 3), microseconds apart: the first is the Error, the
    // second is inside the log interval (RealisticSensors.Export.Queue.StalledSkipsAreNotAFlood).
    AddExpectedErrorPlain(TEXT("no export has completed since a wait for the queue ran out"),
        EAutomationExpectedErrorFlags::Contains, 1);
    const FExportQueueStats Before = FSensorExportUtils::GetQueueStats();
    auto Waits = [&Before]() { return FSensorExportUtils::GetQueueStats().TotalExportWaits - Before.TotalExportWaits; };
    auto Skipped = [&Before]() { return FSensorExportUtils::GetQueueStats().TotalExportsSkipped - Before.TotalExportsSkipped; };
    auto Submit = [&Dir](const TCHAR* Name) { return FRSFileWriterTestAccess::QueueText(FString(TEXT("x")), Dir / Name); };

    TestFalse(TEXT("1: refused"), Submit(TEXT("one.txt")));
    TestEqual(TEXT("1: after a wait"), Waits(), (int64)1);

    TestFalse(TEXT("2: refused"), Submit(TEXT("two.txt")));
    TestFalse(TEXT("3: refused"), Submit(TEXT("three.txt")));
    TestEqual(TEXT("2, 3: with no further wait"), Waits(), (int64)1);
    TestEqual(TEXT("1-3: each counted as skipped"), Skipped(), (int64)3);

    // The queue moves: one of the two blocked jobs completes. Held full again at one.
    if (!TestTrue(TEXT("precondition: an export completed"), Full.ReleaseOne(0))) { return false; }
    FSensorExportUtils::MaxPendingExports = 1;
    TestEqual(TEXT("precondition: the queue is full again"), FSensorExportUtils::GetPendingCount(), 1);
    TestFalse(TEXT("4: refused (the queue is still full)"), Submit(TEXT("four.txt")));
    TestEqual(TEXT("4: but it waited for it again"), Waits(), (int64)2);
    TestEqual(TEXT("4: counted as skipped"), Skipped(), (int64)4);
    return true;
}

// ----------------------------------------------------------------------------
// A stalled queue does not log every file it skips
// ----------------------------------------------------------------------------
//
// While the queue is stalled every submission is skipped at once, each with its own Error: a
// thermal sensor alone submits 17 files a frame, so the log filled at capture rate with lines
// that said the same thing. The first skipped file of a stall is the Error; after it at most
// one line per StalledSkipLogSeconds, carrying a running count. Every file is still counted.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueStalledLogTest,
    "RealisticSensors.Export.Queue.StalledSkipsAreNotAFlood",
    TestFlags)

bool FRSExportQueueStalledLogTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueStalledLog"));
    FFullQueue Full(Dir);
    const double SavedLogSeconds = FRSExportQueueTestAccess::StalledSkipLogSeconds();
    ON_SCOPE_EXIT { FRSExportQueueTestAccess::StalledSkipLogSeconds() = SavedLogSeconds; };
    FRSExportQueueTestAccess::StalledSkipLogSeconds() = 3600.0;      // nothing below takes an hour
    if (!TestTrue(TEXT("precondition: the queue is held full"), Full.Hold(1, /*WaitSeconds*/ 0.05))) { return false; }

    const FExportQueueStats Before = FSensorExportUtils::GetQueueStats();
    auto Skipped = [&Before]() { return FSensorExportUtils::GetQueueStats().TotalExportsSkipped - Before.TotalExportsSkipped; };
    auto Submit = [&Dir](int32 Index) { return FRSFileWriterTestAccess::QueueText(FString(TEXT("x")), Dir / FString::Printf(TEXT("file_%d.txt"), Index)); };

    // The file whose wait runs out (its own Error), then six more: ONE Error for the stall — the
    // first unwaited file's — not six. (An Error line that matches no expectation fails the test,
    // so a line for any of the other five would; each expectation below is one exact line.)
    AddExpectedErrorPlain(TEXT("after the game thread waited"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("file_1.txt (2 file(s) skipped since the queue stalled, 0 of them not logged"),
        EAutomationExpectedErrorFlags::Contains, 1);
    for (int32 i = 0; i < 7; ++i)
    {
        TestFalse(FString::Printf(TEXT("file %d is refused"), i), Submit(i));
    }
    TestEqual(TEXT("all seven are counted as skipped"), Skipped(), (int64)7);

    // The interval has passed (set to none): the next skipped file is logged, with the count of
    // everything the stall has cost so far and how much of it had no line of its own.
    FRSExportQueueTestAccess::StalledSkipLogSeconds() = 0.0;
    AddExpectedErrorPlain(TEXT("file_7.txt (8 file(s) skipped since the queue stalled, 5 of them not logged"),
        EAutomationExpectedErrorFlags::Contains, 1);
    TestFalse(TEXT("file 7 is refused"), Submit(7));
    TestEqual(TEXT("eight are counted"), Skipped(), (int64)8);
    return true;
}

// ----------------------------------------------------------------------------
// The DVS event writers are queued exports
// ----------------------------------------------------------------------------
//
// They used to run as bare engine thread-pool tasks: not pending (a flush, and so a
// stop_recording reply, did not wait for them), not on their file's lane. Here the binary
// file's lane is held by a blocked write: the event file is pending behind it, a flush times
// out on it, and once released it lands AFTER the blocked write — the lane's order. Each of
// the three formats holds the bytes it always held.

namespace
{
    FDVSEventBatch TestEventBatch()
    {
        FDVSEventBatch Batch;
        Batch.FrameNumber = 7;
        Batch.CaptureStartNs = 1000000000;
        Batch.CaptureEndNs = 1100000000;
        Batch.ImageWidth = 64;
        Batch.ImageHeight = 48;
        Batch.Events.Add(FDVSEvent(3, 4, 1000000500, DVSPolarity::Positive));
        Batch.Events.Add(FDVSEvent(63, 47, 1050000000, DVSPolarity::Negative));
        Batch.Events.Add(FDVSEvent(0, 0, 1099999999, DVSPolarity::Positive));
        return Batch;
    }

    /** The DVS2 file of a batch, built from the format: "DVS2", frame, window, size, count, 13 bytes an event. */
    TArray<uint8> ExpectedDvs2(const FDVSEventBatch& Batch)
    {
        TArray<uint8> Bytes;
        auto Put = [&Bytes](const void* Data, int32 Num) { Bytes.Append(static_cast<const uint8*>(Data), Num); };
        Put("DVS2", 4);
        const int32 Count = Batch.Num();
        Put(&Batch.FrameNumber, 8); Put(&Batch.CaptureStartNs, 8); Put(&Batch.CaptureEndNs, 8);
        Put(&Batch.ImageWidth, 4); Put(&Batch.ImageHeight, 4); Put(&Count, 4);
        for (const FDVSEvent& E : Batch.Events)
        {
            Put(&E.X, 2); Put(&E.Y, 2); Put(&E.TimestampNs, 8); Put(&E.Polarity, 1);
        }
        return Bytes;
    }

    UDVSSensor* EventWriterSensor(RealisticSensorsTests::FControllerFixture& Fx, const FString& Dir)
    {
        UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
        Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Dvs->GetCommonSettings().OutputPath = Dir;   // absolute: the sensor's export folder as given
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        return Dvs;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueDvsQueuedTest,
    "RealisticSensors.Export.Queue.DVSEventFilesAreQueued",
    TestFlags)

bool FRSExportQueueDvsQueuedTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueDvs"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    FSensorExportUtils::FlushPendingExports(10.0f);

    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = EventWriterSensor(Fx, Dir);
    const FDVSEventBatch Batch = TestEventBatch();

    // Hold the binary file's lane with a write that blocks.
    const FString BinaryPath = FSensorExportUtils::BuildExportFilePath(Dir, TEXT("events"), Batch.FrameNumber, TEXT("dvs"));
    FEvent* Release = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ true);
    ON_SCOPE_EXIT
    {
        Release->Trigger();
        FSensorExportUtils::FlushPendingExports(10.0f);
        FPlatformProcess::ReturnSynchEventToPool(Release);
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    };
    if (!TestTrue(TEXT("precondition: the binary file's lane is held"), FRSExportQueueTestAccess::SubmitBlocked(BinaryPath, Release))) { return false; }

    const FString Binary = FRSExportQueueTestAccess::DvsBinary(Dvs, Batch);
    const FString Csv = FRSExportQueueTestAccess::DvsCsv(Dvs, Batch);
    const FString Evt2 = FRSExportQueueTestAccess::DvsEvt2(Dvs, Batch);
    TestEqual(TEXT("the binary writer's record was queued by the file sink, as the entry a frame's manifest lists"),
        Binary, FString::Printf(TEXT("events/%06lld.dvs"), Batch.FrameNumber));
    TestEqual(TEXT("...which is the file whose lane is held"), Dir / Binary, BinaryPath);
    TestFalse(TEXT("the CSV writer queued its file"), Csv.IsEmpty());
    TestFalse(TEXT("the EVT2 writer queued its file"), Evt2.IsEmpty());

    // Pending: the blocked write and the event file behind it on the same lane (the other two
    // files have lanes of their own and may already be written).
    TestTrue(FString::Printf(TEXT("the event file is a pending export (%d pending)"), FSensorExportUtils::GetPendingCount()),
        FSensorExportUtils::GetPendingCount() >= 2);
    AddExpectedMessagePlain(TEXT("FlushPendingExports timeout"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestFalse(TEXT("a flush WAITS for it: it times out while the lane is held"), FSensorExportUtils::FlushPendingExports(0.2f));
    TestFalse(TEXT("and the event file is not written ahead of the write queued before it"), IFileManager::Get().FileExists(*BinaryPath));

    Release->Trigger();
    TestTrue(TEXT("released, the flush drains"), FSensorExportUtils::FlushPendingExports(10.0f));

    TArray<uint8> OnDisk;
    FFileHelper::LoadFileToArray(OnDisk, *(Dir / Binary));
    TestTrue(FString::Printf(TEXT("the binary file is the DVS2 bytes, written after the blocked write (%d bytes)"), OnDisk.Num()),
        OnDisk == ExpectedDvs2(Batch));

    FString CsvText;
    FFileHelper::LoadFileToString(CsvText, *(Dir / Csv));
    TestEqual(TEXT("the CSV file's text"), CsvText,
        FString(TEXT("x,y,t,p\n3,4,1000000500,1\n63,47,1050000000,0\n0,0,1099999999,1\n")));

    OnDisk.Reset();
    FFileHelper::LoadFileToArray(OnDisk, *(Dir / Evt2));
    TestTrue(FString::Printf(TEXT("the EVT2 file is the encoder's bytes (%d bytes)"), OnDisk.Num()),
        OnDisk.Num() > 0 && OnDisk == UDVSSensor::EncodeEventsToEvt2(Batch.Events));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportQueueDvsSkipTest,
    "RealisticSensors.Export.Queue.DVSEventFileSkipIsCounted",
    TestFlags)

bool FRSExportQueueDvsSkipTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportQueueDvsSkip"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = EventWriterSensor(Fx, Dir);
    const FDVSEventBatch Batch = TestEventBatch();

    FFullQueue Full(Dir / TEXT("blocked"));
    if (!TestTrue(TEXT("precondition: the queue is held full"), Full.Hold(1, /*WaitSeconds*/ 0.05))) { return false; }

    // The first waits its bound; the queue has not moved, so the other two are refused at once:
    // one Error for the first of them, the second inside the stall's log interval (both counted).
    AddExpectedErrorPlain(TEXT("after the game thread waited"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("no export has completed since a wait for the queue ran out"),
        EAutomationExpectedErrorFlags::Contains, 1);
    const FExportQueueStats Before = FSensorExportUtils::GetQueueStats();
    FExportAccount Account;
    FString Binary, Csv, Evt2;
    {
        FScopedExportAccount Scope(Account);   // as the sensor's capture opens one
        Binary = FRSExportQueueTestAccess::DvsBinary(Dvs, Batch);
        Csv = FRSExportQueueTestAccess::DvsCsv(Dvs, Batch);
        Evt2 = FRSExportQueueTestAccess::DvsEvt2(Dvs, Batch);
    }
    const FExportQueueStats After = FSensorExportUtils::GetQueueStats();

    TestTrue(TEXT("a refused event file returns no path (the frame's manifest does not list it)"),
        Binary.IsEmpty() && Csv.IsEmpty() && Evt2.IsEmpty());
    TestEqual(TEXT("each is counted in the process totals (a session's exports_skipped)"),
        After.TotalExportsSkipped - Before.TotalExportsSkipped, (int64)3);
    TestEqual(TEXT("and in the submitter's account (the sensor's files_skipped)"), Account.FilesSkipped, (int64)3);
    TestEqual(TEXT("one wait"), Account.Waits, (int64)1);

    Full.ReleaseAll();
    TestFalse(TEXT("no event file was written"),
        IFileManager::Get().FileExists(*FSensorExportUtils::BuildExportFilePath(Dir, TEXT("events"), Batch.FrameNumber, TEXT("dvs"))));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// Queued writes run on the plugin's own pool
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportPoolThreadTest,
    "RealisticSensors.Export.Pool.WritesRunOnTheExportPool",
    TestFlags)

bool FRSExportPoolThreadTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportPoolThread"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);

    // Shared, not stack references: the job runs on another thread.
    TSharedRef<FString, ESPMode::ThreadSafe> RanOn = MakeShared<FString, ESPMode::ThreadSafe>();
    const FString Path = Dir / TEXT("where.txt");
    TestTrue(TEXT("the write was queued"), FRSExportQueueTestAccess::SubmitJob(Path, [RanOn, Path]()
    {
        *RanOn = FThreadManager::GetThreadName(FPlatformTLS::GetCurrentThreadId());
        return FFileHelper::SaveStringToFile(TEXT("x"), *Path);
    }));
    TestTrue(TEXT("the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));

    TestTrue(FString::Printf(TEXT("the write ran on an export pool thread (ran on '%s')"), **RanOn),
        RanOn->StartsWith(TEXT("RsExportPool")));
    TestTrue(TEXT("the pool exists and has threads"), FSensorExportUtils::GetExportThreadCount() > 0);

    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// rs.Export.Threads sizes the pool when it is created, and only then
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportPoolThreadCountTest,
    "RealisticSensors.Export.Pool.ThreadCountFromCVar",
    TestFlags)

bool FRSExportPoolThreadCountTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportPoolCount"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    auto QueueOne = [&Dir](const TCHAR* Name)
    {
        return FRSFileWriterTestAccess::QueueText(FString(TEXT("x")), Dir / Name)
            && FSensorExportUtils::FlushPendingExports(10.0f);
    };

    {
        // No pool: the variable is set before the first queued export, as its help says.
        FScopedExportThreads Three(3);
        if (!Three.Threads) { AddError(TEXT("rs.Export.Threads is not registered")); return false; }
        TestEqual(TEXT("no pool until an export is queued"), FSensorExportUtils::GetExportThreadCount(), 0);
        TestTrue(TEXT("an export was queued and written"), QueueOne(TEXT("a.txt")));
        TestEqual(TEXT("the pool was created with rs.Export.Threads threads"), FSensorExportUtils::GetExportThreadCount(), 3);

        // A change after that does not resize the pool, and says so.
        AddExpectedMessagePlain(TEXT("AFTER the export pool was created"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
        Three.Threads->Set(5, ECVF_SetByCode);
        TestTrue(TEXT("an export was queued and written"), QueueOne(TEXT("b.txt")));
        TestEqual(TEXT("a later change is ignored"), FSensorExportUtils::GetExportThreadCount(), 3);

        Three.Restore();
        TestTrue(TEXT("the variable is back as found: its value and its set-by priority"), Three.IsRestored());
    }

    TestTrue(TEXT("an export was queued and written"), QueueOne(TEXT("c.txt")));
    TestTrue(TEXT("the pool is back"), FSensorExportUtils::GetExportThreadCount() > 0);

    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// A pool destroyed with lanes it never started releases them
// ----------------------------------------------------------------------------
//
// One pool thread, held by a blocked write of file A. Files B and C are queued: their lanes
// are pool work the thread has not reached. The pool is destroyed with a flush that cannot
// drain. B and C are abandoned — and must be RELEASED: counted as skipped, no longer pending,
// their paths free. They used to stay owned and pending for the rest of the process, so every
// later flush ran to its timeout and, at the cap, every later submission waited and skipped.
// A helper thread lets A go once it sees the two abandoned writes counted.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportPoolAbandonTest,
    "RealisticSensors.Export.Pool.AbandonedLanesAreReleased",
    TestFlags)

bool FRSExportPoolAbandonTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportPoolAbandon"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    const FString PathA = Dir / TEXT("a.txt"), PathB = Dir / TEXT("b.txt"), PathC = Dir / TEXT("c.txt");

    FScopedExportThreads OneThread(1);
    if (!OneThread.Threads) { AddError(TEXT("rs.Export.Threads is not registered")); return false; }

    FEvent* Started = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ true);
    FEvent* Release = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ true);
    ON_SCOPE_EXIT
    {
        Release->Trigger();
        FSensorExportUtils::FlushPendingExports(10.0f);
        FPlatformProcess::ReturnSynchEventToPool(Started);
        FPlatformProcess::ReturnSynchEventToPool(Release);
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    };

    TestTrue(TEXT("A was queued"), FRSExportQueueTestAccess::SubmitJob(PathA, [Started, Release, PathA]()
    {
        Started->Trigger();
        Release->Wait();
        return FFileHelper::SaveStringToFile(TEXT("a"), *PathA);
    }));
    if (!TestTrue(TEXT("precondition: the pool's one thread is writing A"), Started->Wait(FTimespan::FromSeconds(10.0)))) { return false; }
    TestEqual(TEXT("precondition: one pool thread"), FSensorExportUtils::GetExportThreadCount(), 1);
    TestTrue(TEXT("B was queued"), FRSFileWriterTestAccess::QueueText(FString(TEXT("b, first")), PathB));
    TestTrue(TEXT("C was queued"), FRSFileWriterTestAccess::QueueText(FString(TEXT("c")), PathC));
    TestEqual(TEXT("precondition: three pending"), FSensorExportUtils::GetPendingCount(), 3);

    const FExportQueueStats Before = FSensorExportUtils::GetQueueStats();
    TFuture<bool> Releaser = Async(EAsyncExecution::Thread, [Release, Before]()
    {
        const double GiveUp = FPlatformTime::Seconds() + 10.0;
        bool bSawAbandon = false;
        while (!(bSawAbandon = FSensorExportUtils::GetQueueStats().TotalExportsSkipped >= Before.TotalExportsSkipped + 2)
               && FPlatformTime::Seconds() < GiveUp)
        {
            FPlatformProcess::Sleep(0.001f);
        }
        Release->Trigger();
        return bSawAbandon;
    });

    AddExpectedMessagePlain(TEXT("FlushPendingExports timeout"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("going down with 3 export(s) still pending"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("the export pool was destroyed before it was written"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    FRSExportQueueTestAccess::RecreateExportPool(/*FlushSeconds*/ 0.1f);   // returns once A's thread has finished

    TestTrue(TEXT("B and C were abandoned while A was still being written"), Releaser.Get());
    const FExportQueueStats After = FSensorExportUtils::GetQueueStats();
    TestEqual(TEXT("the abandoned writes are counted as skipped"), After.TotalExportsSkipped - Before.TotalExportsSkipped, (int64)2);
    TestEqual(TEXT("nothing is left pending"), FSensorExportUtils::GetPendingCount(), 0);
    TestTrue(TEXT("A, already being written, was written"), IFileManager::Get().FileExists(*PathA));
    TestFalse(TEXT("B was not written"), IFileManager::Get().FileExists(*PathB));
    TestFalse(TEXT("C was not written"), IFileManager::Get().FileExists(*PathC));

    const double Start = FPlatformTime::Seconds();
    TestTrue(TEXT("a later flush returns at once"), FSensorExportUtils::FlushPendingExports(5.0f) && FPlatformTime::Seconds() - Start < 1.0);
    TestTrue(TEXT("B's path is free: a later write of it is queued"), FRSFileWriterTestAccess::QueueText(FString(TEXT("b, again")), PathB));
    TestTrue(TEXT("and drains"), FSensorExportUtils::FlushPendingExports(10.0f));
    FString OnDisk;
    FFileHelper::LoadFileToString(OnDisk, *PathB);
    TestEqual(TEXT("and lands"), OnDisk, FString(TEXT("b, again")));
    return true;
}

// ----------------------------------------------------------------------------
// After the module's shutdown a queued export is written by its submitter
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportPoolShutdownTest,
    "RealisticSensors.Export.Pool.ShutdownThenInline",
    TestFlags)

bool FRSExportPoolShutdownTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), TEXT("ExportPoolShutdown"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    ON_SCOPE_EXIT
    {
        FSensorExportUtils::StartupExportPool();   // whatever happens, later tests get their pool
        FSensorExportUtils::FlushPendingExports(10.0f);
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    };

    TestTrue(TEXT("precondition: an export was queued"), FRSFileWriterTestAccess::QueueText(FString(TEXT("before")), Dir / TEXT("before.txt")));
    TestTrue(TEXT("precondition: the pool exists"), FSensorExportUtils::GetExportThreadCount() > 0);

    FSensorExportUtils::ShutdownExportPool();
    TestEqual(TEXT("shutdown: the pool is gone"), FSensorExportUtils::GetExportThreadCount(), 0);
    TestEqual(TEXT("shutdown flushed first: nothing pending"), FSensorExportUtils::GetPendingCount(), 0);
    TestTrue(TEXT("shutdown flushed first: the queued file is on disk"), IFileManager::Get().FileExists(*(Dir / TEXT("before.txt"))));

    // Queued after the shutdown: no pool is created for it; it is written here, before the call returns.
    const uint32 ThisThread = FPlatformTLS::GetCurrentThreadId();
    uint32 RanOn = 0;
    const FString Path = Dir / TEXT("after.txt");
    TestTrue(TEXT("after shutdown: the submission is accepted"), FRSExportQueueTestAccess::SubmitJob(Path, [&RanOn, Path]()
    {
        RanOn = FPlatformTLS::GetCurrentThreadId();
        return FFileHelper::SaveStringToFile(TEXT("after"), *Path);
    }));
    TestEqual(TEXT("after shutdown: it ran on the submitting thread"), RanOn, ThisThread);
    TestEqual(TEXT("after shutdown: no pool was created"), FSensorExportUtils::GetExportThreadCount(), 0);
    TestEqual(TEXT("after shutdown: nothing pending when the call returns"), FSensorExportUtils::GetPendingCount(), 0);
    TestTrue(TEXT("after shutdown: the file is on disk when the call returns"), IFileManager::Get().FileExists(*Path));

    // Module startup re-arms the pool.
    FSensorExportUtils::StartupExportPool();
    TestTrue(TEXT("startup: an export was queued and written"),
        FRSFileWriterTestAccess::QueueText(FString(TEXT("again")), Dir / TEXT("again.txt")) && FSensorExportUtils::FlushPendingExports(10.0f));
    TestTrue(TEXT("startup: the pool is back"), FSensorExportUtils::GetExportThreadCount() > 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
