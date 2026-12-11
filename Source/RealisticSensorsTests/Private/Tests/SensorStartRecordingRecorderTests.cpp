// SensorStartRecordingRecorderTests.cpp — the world recorder's one start (USensorWorldSubsystem::StartRecordingSession),
// driven through its C++ door with no RPC: every folder decision of a start is made there, for the RPC, a C++ caller
// and a Blueprint call alike, and a fresh start deletes the session folder first.
//
//   Recorder.FreshDeletesAUsedSessionFolder   a marked folder that holds files is deleted and recorded into; the
//                                             result says so. The Blueprint door's bFresh does the same.
//   Recorder.FreshRefusesAFolderItMayNotDelete a folder without the marker (with files, or empty) and a marked one
//                                             holding a link are refused: nothing deleted, the running session runs on.
//   Recorder.FreshIntoTheRunningFolder        the running session's own folder: that session is stopped, the folder
//                                             deleted, the new session started in it; the takeover Warning is logged
//                                             with bWarnOnTakeOver true (the default) and not with it false.
//   Recorder.RefusalAfterTheStopClearsNothing a fresh start into the running session's folder that cannot delete it
//                                             after the stop (a file held open; Windows): refused, that session
//                                             stopped, the folder and the file there, bClearedExisting false.
//   Recorder.BlueprintDoorLogsAFreshRefusal   the Blueprint door logs ONE Error for a fresh refusal the one start
//                                             leaves unlogged (the RPC only replies it); the C++ door logs none.
//   Recorder.FreshNameRule                    a name that is not one plain folder is refused; an empty name starts in
//                                             a new folder named by the time (nothing to delete, no refusal).
//   Recorder.PlainStartRefusesAUsedFolder     bFresh false (the C++ default) into a session folder that holds a frame
//                                             file: refused, the folder unchanged, a session running elsewhere runs on
//                                             with its frame numbers; with bFresh the folder is replaced; a folder with
//                                             only the marker, or with a sensor_config.json and no frame, is taken.
//   Recorder.PlainRestartIntoTheRunningFolder a plain restart into the running session's own folder once it holds a
//                                             frame: refused, the session runs on.
//   Recorder.UsedFolderRefusedOnEveryDoor     with a session running elsewhere: the Blueprint door refused with exactly
//                                             ONE Error; the RPC: -32602, reason session_folder_in_use, field
//                                             session_name; the running session untouched by either.
//   Recorder.TimeNamedFolderInUse             an empty session name whose time-named folder holds a frame (two starts in
//                                             one second): refused the same way, bFresh or not, and over the RPC; the
//                                             message offers no fresh start (with no name it deletes nothing).
//   TimeNamedFolderRefusedBeforeTheTakeover   over the RPC, an empty session_name whose time-named folder exists without
//                                             the marker is refused BEFORE the running session is stopped (it used to
//                                             be stopped by the handler first, then refused).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.StartRecording; Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include "Windows/WindowsHWrapper.h"
#include "Windows/HideWindowsPlatformTypes.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags RecorderTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* RecorderRoot = TEXT("RealisticSensorsTests");

    FString RecorderDir(const FString& SessionName)
    {
        return USensorWorldSubsystem::ResolveSessionOutputPath(RecorderRoot, SessionName);
    }

    FRSStartRecordingRequest RecorderRequest(const FString& SessionName, bool bFresh)
    {
        FRSStartRecordingRequest R;
        R.Mode = ERSRecordingMode::Manual;
        R.Timestep = 0.1f;
        R.SessionName = SessionName;
        R.OutputPath = RecorderRoot;
        R.bFresh = bFresh;
        return R;
    }

    /** What an earlier RS run leaves in its session folder: the marker and a frame this session will also number. */
    FString PlantStaleFrame(const FString& SessionName)
    {
        const FString Dir = RecorderDir(SessionName);
        const FString Path = FPaths::Combine(Dir, TEXT("Host"), TEXT("Sensor"), TEXT("raw"), TEXT("000003.exr"));
        FFileHelper::SaveStringToFile(TEXT("stale frame from an earlier run"), *Path);
        FFileHelper::SaveStringToFile(TEXT("m"), *FPaths::Combine(Dir, USensorWorldSubsystem::SessionMarkerFileName));
        return Path;
    }

    bool HasMarker(const FString& SessionName)
    {
        return FPaths::FileExists(FPaths::Combine(RecorderDir(SessionName), USensorWorldSubsystem::SessionMarkerFileName));
    }

    /** The session the world records now, by id ("" with none). */
    FString RunningId(const USensorWorldSubsystem* WS)
    {
        return WS->IsRecording() ? WS->GetCurrentSession().SessionId : FString();
    }

    /** The used-folder refusal's text (StartRecordingSession), as its Error line and message carry it. */
    const TCHAR* const InUseText = TEXT("already holds recorded frames");

    /** Every file under Dir, relative to it, sorted and joined by '|'. */
    FString FilesUnder(const FString& Dir)
    {
        TArray<FString> Files;
        IFileManager::Get().FindFilesRecursive(Files, *Dir, TEXT("*"), /*Files*/ true, /*Directories*/ false);
        for (FString& F : Files)
        {
            FPaths::MakePathRelativeTo(F, *(Dir / TEXT("")));
        }
        Files.Sort();
        return FString::Join(Files, TEXT("|"));
    }

    /** A forced Manual start_recording on the wire (session_name as given, no fresh): its reply. */
    RealisticSensorsTests::FRpcReply PostStart(USensorApiSubsystem* Api, const FString& SessionName)
    {
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("output_path"), RecorderRoot);
        P->SetBoolField(TEXT("force"), true);
        TSharedRef<FJsonObject> Env = MakeShared<FJsonObject>();
        Env->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
        Env->SetNumberField(TEXT("id"), 1);
        Env->SetStringField(TEXT("method"), TEXT("start_recording"));
        Env->SetObjectField(TEXT("params"), P);
        FString Text;
        const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
        FJsonSerializer::Serialize(Env, Writer);
        return RealisticSensorsTests::PostRpc(Api, Text);
    }

    /** One Manual capture of the world's running session (its frame-cost file is a frame file of the session folder). */
    bool CaptureOne(UWorld* World, USensorWorldSubsystem* WS, int64& OutFrame)
    {
        TArray<FSensorCaptureReport> Report;
        bool bFlushed = false;
        double FlushMs = 0.0;
        FString Error;
        World->TimeSeconds += 0.5;
        return WS->CaptureManual(OutFrame, Report, bFlushed, FlushMs, Error);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderFreshDeletesTest,
    "RealisticSensors.Api.StartRecording.Recorder.FreshDeletesAUsedSessionFolder",
    RecorderTestFlags)

bool FRSRecorderFreshDeletesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    const TCHAR* Name = TEXT("RecorderFreshUsed");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    const FString Stale = PlantStaleFrame(Name);
    const FRSStartRecordingResult R = WS->StartRecordingSession(RecorderRequest(Name, /*bFresh*/ true));
    TestTrue(FString::Printf(TEXT("a fresh start into a used session folder starts (%s)"), *R.Message), R.bStarted);
    TestEqual(TEXT("...with no refusal"), R.Refusal, ERSStartRefusal::None);
    TestTrue(TEXT("...the result says the folder was deleted"), R.bClearedExisting);
    TestFalse(TEXT("...no session was stopped: none ran"), R.Stopped.IsSet());
    TestFalse(TEXT("...the earlier run's frame is gone"), FPaths::FileExists(Stale));
    TestTrue(TEXT("...the folder is marked for this session"), HasMarker(Name));
    TestTrue(TEXT("...and the session records into it"),
             WS->IsRecording() && FPaths::IsSamePath(WS->GetCurrentSession().OutputPath, RecorderDir(Name)));
    WS->StopRecording();

    // The Blueprint door, with bFresh: the same start.
    const FString StaleAgain = PlantStaleFrame(Name);
    TestTrue(TEXT("StartRecording(..., bFresh=true) starts"),
             WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Name, RecorderRoot, ERSLandscapeGrassMode::Engine,
                                ESensorBacklogPolicy::Wait, /*bFresh*/ true));
    TestFalse(TEXT("...and deleted the earlier frame"), FPaths::FileExists(StaleAgain));
    WS->StopRecording();

    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderFreshRefusesTest,
    "RealisticSensors.Api.StartRecording.Recorder.FreshRefusesAFolderItMayNotDelete",
    RecorderTestFlags)

bool FRSRecorderFreshRefusesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    const TCHAR* Running = TEXT("RecorderRefuseRunning");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    if (!TestTrue(TEXT("the running session starts"), WS->StartRecordingSession(RecorderRequest(Running, false)).bStarted))
    {
        return false;
    }
    const FString RunningSession = RunningId(WS);
    auto Untouched = [&](const TCHAR* What, const FRSStartRecordingResult& R)
    {
        TestFalse(FString::Printf(TEXT("%s: no session started"), What), R.bStarted);
        TestFalse(FString::Printf(TEXT("%s: nothing was deleted"), What), R.bClearedExisting);
        TestFalse(FString::Printf(TEXT("%s: no session was stopped"), What), R.Stopped.IsSet());
        TestEqual(FString::Printf(TEXT("%s: the running session runs on"), What), RunningId(WS), RunningSession);
        TestEqual(FString::Printf(TEXT("%s: GetLastStartRefusal is the result's message"), What),
                  WS->GetLastStartRefusal(), R.Message);
    };

    // A folder RS never wrote, holding a file: never deleted (no log line: the RPC replies this refusal).
    const TCHAR* Foreign = TEXT("RecorderForeignFull");
    IFileManager::Get().DeleteDirectory(*RecorderDir(Foreign), false, true);
    const FString Precious = FPaths::Combine(RecorderDir(Foreign), TEXT("precious.txt"));
    FFileHelper::SaveStringToFile(TEXT("not RS's"), *Precious);
    FRSStartRecordingResult R = WS->StartRecordingSession(RecorderRequest(Foreign, /*bFresh*/ true));
    TestEqual(TEXT("a folder without the marker is refused as a fresh clear"), R.Refusal, ERSStartRefusal::FreshClear);
    TestEqual(TEXT("...not a session folder"), R.FolderClear, ERSSessionFolderClear::NotASessionFolder);
    Untouched(TEXT("unmarked folder with a file"), R);
    TestTrue(TEXT("...its file is still there"), FPaths::FileExists(Precious));
    TestFalse(TEXT("...and it got no marker"), HasMarker(Foreign));

    // An EMPTY folder without the marker: not deleted, not marked; one Error.
    const TCHAR* Empty = TEXT("RecorderForeignEmpty");
    IFileManager::Get().DeleteDirectory(*RecorderDir(Empty), false, true);
    IFileManager::Get().MakeDirectory(*RecorderDir(Empty), true);
    AddExpectedErrorPlain(TEXT("RecorderForeignEmpty already exists and is not a recording-session folder"),
                          EAutomationExpectedErrorFlags::Contains, 1);
    R = WS->StartRecordingSession(RecorderRequest(Empty, /*bFresh*/ true));
    TestEqual(TEXT("an empty folder without the marker is refused as a fresh clear"), R.Refusal, ERSStartRefusal::FreshClear);
    TestEqual(TEXT("...not a session folder"), R.FolderClear, ERSSessionFolderClear::NotASessionFolder);
    Untouched(TEXT("empty unmarked folder"), R);
    TestTrue(TEXT("...the folder is still there"), IFileManager::Get().DirectoryExists(*RecorderDir(Empty)));
    TestFalse(TEXT("...without a marker"), HasMarker(Empty));

#if PLATFORM_WINDOWS
    // A marked folder that holds a junction: a recursive delete would follow it into its target. Made as the RPC's
    // test makes it (Api.StartRecording.Fresh.NeverFollowsALink).
    const FString TargetDir = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests_RecorderLinkTarget"));
    IFileManager::Get().DeleteDirectory(*TargetDir, false, true);
    const FString Target = FPaths::Combine(TargetDir, TEXT("precious.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Target);
    const TCHAR* Holder = TEXT("RecorderHoldsJunction");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Holder));
    const FString Stale = PlantStaleFrame(Holder);
    const FString Link = FPaths::Combine(RecorderDir(Holder), TEXT("Host"), TEXT("Linked"));
    const FString Args = FString::Printf(TEXT("/c mklink /J \"%s\" \"%s\""),
        *FPaths::ConvertRelativePathToFull(Link).Replace(TEXT("/"), TEXT("\\")),
        *FPaths::ConvertRelativePathToFull(TargetDir).Replace(TEXT("/"), TEXT("\\")));
    int32 Rc = -1;
    FString Out, Err;
    FPlatformProcess::ExecProcess(TEXT("cmd.exe"), *Args, &Rc, &Out, &Err);
    if (TestTrue(TEXT("a junction was made with mklink /J"), Rc == 0 && IFileManager::Get().DirectoryExists(*Link)))
    {
        R = WS->StartRecordingSession(RecorderRequest(Holder, /*bFresh*/ true));
        TestEqual(TEXT("a session folder holding a junction is refused as a fresh clear"), R.Refusal, ERSStartRefusal::FreshClear);
        TestEqual(TEXT("...it holds a link"), R.FolderClear, ERSSessionFolderClear::ContainsLink);
        Untouched(TEXT("marked folder holding a junction"), R);
        TestTrue(TEXT("...the junction's target keeps its file"), FPaths::FileExists(Target));
        TestTrue(TEXT("...the session folder keeps its files"), FPaths::FileExists(Stale));
    }
    ::RemoveDirectoryW(*FPaths::ConvertRelativePathToFull(Link));   // the link itself, never followed
    TestTrue(TEXT("cleanup removed only the link"), FPaths::FileExists(Target));
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Holder));
    IFileManager::Get().DeleteDirectory(*TargetDir, false, true);
#endif

    WS->StopRecording();
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    IFileManager::Get().DeleteDirectory(*RecorderDir(Foreign), false, true);
    IFileManager::Get().DeleteDirectory(*RecorderDir(Empty), false, true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderFreshRunningFolderTest,
    "RealisticSensors.Api.StartRecording.Recorder.FreshIntoTheRunningFolder",
    RecorderTestFlags)

bool FRSRecorderFreshRunningFolderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    // Two takeovers below: the Warning with bWarnOnTakeOver true, none with it false (counted per takeover).
    AddExpectedMessagePlain(TEXT("Recording already active, stopping first"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);

    const TCHAR* Name = TEXT("RecorderFreshRunning");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    if (!TestTrue(TEXT("the running session starts"), WS->StartRecordingSession(RecorderRequest(Name, false)).bStarted))
    {
        return false;
    }
    const FString OldId = RunningId(WS);
    const FString Left = FPaths::Combine(RecorderDir(Name), TEXT("left_by_the_running_session.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Left);

    FRSStartRecordingRequest Warned = RecorderRequest(Name, /*bFresh*/ true);
    Warned.bWarnOnTakeOver = true;
    FRSStartRecordingResult R;
    {
        RealisticSensorsTests::FTextCapture Warning(TEXT("Recording already active, stopping first"));
        R = WS->StartRecordingSession(Warned);
        TestEqual(TEXT("bWarnOnTakeOver true: the takeover is warned about"), Warning.Num(), 1);
    }
    TestTrue(FString::Printf(TEXT("a fresh start into the running session's folder starts (%s)"), *R.Message), R.bStarted);
    TestTrue(TEXT("...the folder was deleted"), R.bClearedExisting);
    TestFalse(TEXT("...the running session's file is gone"), FPaths::FileExists(Left));
    TestTrue(TEXT("...the running session was stopped and is in the result"), R.Stopped.IsSet());
    if (R.Stopped.IsSet())
    {
        TestEqual(TEXT("...as it was before the stop: its id"), R.Stopped->Before.SessionId, OldId);
        TestTrue(TEXT("...its folder"), FPaths::IsSamePath(R.Stopped->Before.OutputPath, RecorderDir(Name)));
        TestTrue(TEXT("...it ran then"), R.Stopped->Before.bIsActive);
        TestFalse(TEXT("...and after the stop it no longer ran"), R.Stopped->After.bIsActive);
        TestEqual(TEXT("...its output root"), R.Stopped->OutputRoot, FString(RecorderRoot));
        TestEqual(TEXT("...its mode"), R.Stopped->Mode, ERSRecordingMode::Manual);
    }
    TestTrue(TEXT("the new session records in the same folder"),
             WS->IsRecording() && FPaths::IsSamePath(WS->GetCurrentSession().OutputPath, RecorderDir(Name)));
    TestTrue(TEXT("...which is marked"), HasMarker(Name));

    // The same over the new session with bWarnOnTakeOver false (as the RPC sets it): a takeover, no Warning.
    FFileHelper::SaveStringToFile(TEXT("x"), *Left);
    FRSStartRecordingRequest Quiet = RecorderRequest(Name, /*bFresh*/ true);
    Quiet.bWarnOnTakeOver = false;
    {
        RealisticSensorsTests::FTextCapture Warning(TEXT("Recording already active, stopping first"));
        R = WS->StartRecordingSession(Quiet);
        TestEqual(TEXT("bWarnOnTakeOver false: no Warning"), Warning.Num(), 0);
    }
    TestTrue(TEXT("...and it still takes over: a fresh takeover starts"), R.bStarted && R.bClearedExisting && R.Stopped.IsSet());
    TestFalse(TEXT("...and deleted the file"), FPaths::FileExists(Left));
    WS->StopRecording();

    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderFreshNameRuleTest,
    "RealisticSensors.Api.StartRecording.Recorder.FreshNameRule",
    RecorderTestFlags)

bool FRSRecorderFreshNameRuleTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    const TCHAR* Running = TEXT("RecorderNameRunning");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    if (!TestTrue(TEXT("the running session starts"), WS->StartRecordingSession(RecorderRequest(Running, false)).bStarted))
    {
        return false;
    }
    const FString RunningSession = RunningId(WS);
    const FString Kept = FPaths::Combine(RecorderDir(Running), TEXT("kept.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Kept);

    const TCHAR* Bad[] = { TEXT("a/b"), TEXT("a\\b"), TEXT(".."), TEXT("../RecorderNameRunning"), TEXT("Cam."), TEXT("CON") };
    AddExpectedErrorPlain(TEXT("a fresh start deletes the folder its session name names"),
                          EAutomationExpectedErrorFlags::Contains, static_cast<int32>(UE_ARRAY_COUNT(Bad)));
    for (const TCHAR* Name : Bad)
    {
        const FRSStartRecordingResult R = WS->StartRecordingSession(RecorderRequest(Name, /*bFresh*/ true));
        TestEqual(FString::Printf(TEXT("fresh with the name '%s' is refused for the name"), Name), R.Refusal, ERSStartRefusal::SessionName);
        TestFalse(FString::Printf(TEXT("...'%s': nothing deleted"), Name), R.bClearedExisting);
        TestEqual(FString::Printf(TEXT("...'%s': the running session runs on"), Name), RunningId(WS), RunningSession);
    }
    TestTrue(TEXT("the running session's folder keeps its file"), FPaths::FileExists(Kept));
    TestFalse(TEXT("no folder was made for 'a/b'"), IFileManager::Get().DirectoryExists(*RecorderDir(TEXT("a"))));

    // An empty name is a new folder named by the time: nothing to delete, so no refusal (and over the running
    // session: a takeover).
    AddExpectedMessagePlain(TEXT("Recording already active, stopping first"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    const FRSStartRecordingResult R = WS->StartRecordingSession(RecorderRequest(FString(), /*bFresh*/ true));
    TestTrue(FString::Printf(TEXT("fresh with an empty name starts (%s)"), *R.Message), R.bStarted);
    TestFalse(TEXT("...deleting nothing"), R.bClearedExisting);
    TestTrue(TEXT("...it took over the running session"), R.Stopped.IsSet());
    const FRecordingSession New = WS->GetCurrentSession();
    TestEqual(TEXT("...in a folder named by its id (the time)"), FPaths::GetCleanFilename(New.OutputPath), New.SessionId);
    TestTrue(TEXT("...which is marked"), HasMarker(New.SessionId));
    TestTrue(TEXT("the taken-over session's folder keeps its file"), FPaths::FileExists(Kept));
    WS->StopRecording();

    USensorWorldSubsystem::ClearSessionFolder(New.OutputPath);
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderPlainStartTest,
    "RealisticSensors.Api.StartRecording.Recorder.PlainStartRefusesAUsedFolder",
    RecorderTestFlags)

bool FRSRecorderPlainStartTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    // A session running elsewhere, with a frame captured: the refusal must leave it as it is.
    const TCHAR* Running = TEXT("RecorderPlainRunning");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    int64 Frame = -1;
    if (!TestTrue(TEXT("the running session starts"), WS->StartRecordingSession(RecorderRequest(Running, false)).bStarted)
        || !TestTrue(TEXT("...and captures its frame 0"), CaptureOne(Fx.World, WS, Frame) && Frame == 0))
    {
        WS->StopRecording();
        return false;
    }
    const FString RunningSession = RunningId(WS);

    const TCHAR* Name = TEXT("RecorderPlainUsed");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    const FString Stale = PlantStaleFrame(Name);
    FFileHelper::SaveStringToFile(TEXT("{}"), *FPaths::Combine(RecorderDir(Name), TEXT("TrackedActors"), TEXT("000003.json")));
    const FString FilesBefore = FilesUnder(RecorderDir(Name));
    FString StaleBefore;
    FFileHelper::LoadFileToString(StaleBefore, *Stale);

    AddExpectedErrorPlain(InUseText, EAutomationExpectedErrorFlags::Contains, 1);
    FRSStartRecordingResult R = WS->StartRecordingSession(RecorderRequest(Name, /*bFresh*/ false));
    TestFalse(TEXT("a plain start into a session folder that holds a frame file is refused"), R.bStarted);
    TestEqual(TEXT("...as SessionFolderInUse"), R.Refusal, ERSStartRefusal::SessionFolderInUse);
    TestTrue(TEXT("...logged by the start (one Error)"), R.bRefusalLogged);
    TestTrue(FString::Printf(TEXT("...its message names the folder (%s)"), *R.Message),
             R.Message.Contains(FPaths::ConvertRelativePathToFull(RecorderDir(Name))));
    TestTrue(TEXT("...and the three ways out"), R.Message.Contains(TEXT("fresh")) && R.Message.Contains(TEXT("another session name"))
             && R.Message.Contains(TEXT("give no session name")));
    TestEqual(TEXT("...GetLastStartRefusal is the message"), WS->GetLastStartRefusal(), R.Message);
    TestFalse(TEXT("...nothing was deleted"), R.bClearedExisting);
    TestFalse(TEXT("...no session was stopped"), R.Stopped.IsSet());
    TestEqual(TEXT("...the folder's file list is unchanged"), FilesUnder(RecorderDir(Name)), FilesBefore);
    FString StaleAfter;
    FFileHelper::LoadFileToString(StaleAfter, *Stale);
    TestEqual(TEXT("...and the earlier frame's bytes"), StaleAfter, StaleBefore);
    TestEqual(TEXT("the running session runs on"), RunningId(WS), RunningSession);
    TestEqual(TEXT("...with its frame count"), WS->GetCurrentSession().TotalFramesCaptured, int64(1));
    TestTrue(TEXT("...and its next capture is its frame 1"), CaptureOne(Fx.World, WS, Frame) && Frame == 1);

    // The same folder with bFresh: replaced (the running session is taken over, with the takeover's Warning).
    AddExpectedMessagePlain(TEXT("Recording already active, stopping first"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    R = WS->StartRecordingSession(RecorderRequest(Name, /*bFresh*/ true));
    TestTrue(FString::Printf(TEXT("with bFresh the start is taken (%s)"), *R.Message), R.bStarted);
    TestTrue(TEXT("...the folder was deleted"), R.bClearedExisting);
    TestFalse(TEXT("...the earlier frame is gone"), FPaths::FileExists(Stale));
    TestTrue(TEXT("...and the folder is marked again"), HasMarker(Name));
    WS->StopRecording();

    // A marked folder that holds no frame file is no recording: a plain start is taken. Only the marker; then a
    // sensor_config.json (what a sensor writes at its init, before any frame).
    const TCHAR* MarkerOnly = TEXT("RecorderPlainMarkerOnly");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(MarkerOnly));
    FFileHelper::SaveStringToFile(TEXT("m"), *FPaths::Combine(RecorderDir(MarkerOnly), USensorWorldSubsystem::SessionMarkerFileName));
    R = WS->StartRecordingSession(RecorderRequest(MarkerOnly, /*bFresh*/ false));
    TestTrue(FString::Printf(TEXT("a plain start into a folder with only the marker is taken (%s)"), *R.Message), R.bStarted);
    WS->StopRecording();

    const TCHAR* ConfigOnly = TEXT("RecorderPlainConfigOnly");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(ConfigOnly));
    FFileHelper::SaveStringToFile(TEXT("m"), *FPaths::Combine(RecorderDir(ConfigOnly), USensorWorldSubsystem::SessionMarkerFileName));
    const FString Config = FPaths::Combine(RecorderDir(ConfigOnly), TEXT("Host"), TEXT("Sensor"), TEXT("sensor_config.json"));
    FFileHelper::SaveStringToFile(TEXT("{}"), *Config);
    R = WS->StartRecordingSession(RecorderRequest(ConfigOnly, /*bFresh*/ false));
    TestTrue(FString::Printf(TEXT("a plain start into a folder with a sensor_config.json and no frame is taken (%s)"), *R.Message),
             R.bStarted);
    TestTrue(TEXT("...and keeps that file"), FPaths::FileExists(Config));
    WS->StopRecording();

    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(MarkerOnly));
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(ConfigOnly));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderPlainRestartRunningTest,
    "RealisticSensors.Api.StartRecording.Recorder.PlainRestartIntoTheRunningFolder",
    RecorderTestFlags)

bool FRSRecorderPlainRestartRunningTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    const TCHAR* Name = TEXT("RecorderRestartRunning");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    int64 Frame = -1;
    if (!TestTrue(TEXT("the running session starts"), WS->StartRecordingSession(RecorderRequest(Name, false)).bStarted)
        || !TestTrue(TEXT("...and captures its frame 0"), CaptureOne(Fx.World, WS, Frame) && Frame == 0))
    {
        WS->StopRecording();
        return false;
    }
    const FString RunningSession = RunningId(WS);

    AddExpectedErrorPlain(InUseText, EAutomationExpectedErrorFlags::Contains, 1);
    FRSStartRecordingResult R;
    {
        RealisticSensorsTests::FTextCapture NotStopped(TEXT("; the running session was not stopped"));
        R = WS->StartRecordingSession(RecorderRequest(Name, /*bFresh*/ false));
        TestEqual(TEXT("...its Error line says the running session was not stopped"), NotStopped.Num(), 1);
    }
    TestEqual(TEXT("a plain restart into the running session's folder, which holds its frame, is refused"),
              R.Refusal, ERSStartRefusal::SessionFolderInUse);
    TestTrue(TEXT("...logged by the start, nothing stopped"), R.bRefusalLogged && !R.Stopped.IsSet());
    TestEqual(TEXT("...the session runs on"), RunningId(WS), RunningSession);
    TestTrue(TEXT("...and captures its frame 1"), CaptureOne(Fx.World, WS, Frame) && Frame == 1);
    WS->StopRecording();

    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderUsedFolderEveryDoorTest,
    "RealisticSensors.Api.StartRecording.Recorder.UsedFolderRefusedOnEveryDoor",
    RecorderTestFlags)

bool FRSRecorderUsedFolderEveryDoorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }

    const TCHAR* Name = TEXT("RecorderDoorsUsed");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    const FString Stale = PlantStaleFrame(Name);

    // A session running elsewhere, through the C++ door: neither door's refusal may touch it.
    const TCHAR* Running = TEXT("RecorderDoorsRunning");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    int64 Frame = -1;
    if (!TestTrue(TEXT("the running session starts"), WS->StartRecordingSession(RecorderRequest(Running, false)).bStarted)
        || !TestTrue(TEXT("...and captures its frame 0"), CaptureOne(Fx.World, WS, Frame) && Frame == 0))
    {
        WS->StopRecording();
        return false;
    }
    const FString RunningSession = RunningId(WS);

    // The Blueprint door with its default bFresh: false, and exactly ONE Error (the start's own; the door adds none).
    AddExpectedErrorPlain(InUseText, EAutomationExpectedErrorFlags::Contains, 2);   // this door's, then the RPC's
    {
        RealisticSensorsTests::FTextCapture Refused(TEXT("StartRecording refused"));
        TestFalse(TEXT("StartRecording with the default bFresh into a used folder returns false"),
                  WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Name, RecorderRoot));
        TestEqual(TEXT("...with ONE refusal line"), Refused.Num(), 1);
    }
    TestTrue(TEXT("...GetLastStartRefusal says why"), WS->GetLastStartRefusal().Contains(InUseText));
    TestTrue(TEXT("...the earlier frame stays"), FPaths::FileExists(Stale));
    TestEqual(TEXT("...the running session runs on"), RunningId(WS), RunningSession);
    TestEqual(TEXT("...with its frame count"), WS->GetCurrentSession().TotalFramesCaptured, int64(1));

    // The RPC: force=true asks for the takeover, and the refusal comes before it.
    const RealisticSensorsTests::FRpcReply Refused = PostStart(Api, Name);
    TestEqual(TEXT("the RPC refuses a plain start into the used folder: -32602"), Refused.ErrorCode(), -32602);
    TestEqual(TEXT("...reason session_folder_in_use"), Refused.ErrorDataString(TEXT("reason")), FString(TEXT("session_folder_in_use")));
    TestEqual(TEXT("...field session_name"), Refused.ErrorDataString(TEXT("field")), FString(TEXT("session_name")));
    TestTrue(FString::Printf(TEXT("...the message names the folder and fresh (%s)"), *Refused.ErrorMessage()),
             Refused.ErrorMessage().Contains(Name) && Refused.ErrorMessage().Contains(TEXT("fresh=true over the RPC")));
    TestEqual(TEXT("...the running session runs on, not taken over"), RunningId(WS), RunningSession);
    TestTrue(TEXT("...and its next capture is its frame 1"), CaptureOne(Fx.World, WS, Frame) && Frame == 1);
    TestTrue(TEXT("...and the earlier frame stays"), FPaths::FileExists(Stale));
    WS->StopRecording();

    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    return true;
}

// Two starts with no session name in one second name the same folder (the id is the time to the second): the second
// finds it used and is refused like any other used folder; the plugin never picks another one. A fresh start with no
// name deletes nothing (it names a new folder), so bFresh does not change that.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderTimeNamedInUseTest,
    "RealisticSensors.Api.StartRecording.Recorder.TimeNamedFolderInUse",
    RecorderTestFlags)

bool FRSRecorderTimeNamedInUseTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }

    // The folder a start now would be named (YYYYMMDD_HHMMSS, local time), for every second the two starts can land
    // in: a session folder there, holding a frame. (As TimeNamedFolderRefusedBeforeTheTakeover makes them.)
    TArray<FString> TimeFolders;
    const FDateTime Now = FDateTime::Now();
    for (int32 Second = -1; Second <= 10; ++Second)
    {
        const FDateTime T = Now + FTimespan::FromSeconds(Second);
        const FString Id = FString::Printf(TEXT("%04d%02d%02d_%02d%02d%02d"),
            T.GetYear(), T.GetMonth(), T.GetDay(), T.GetHour(), T.GetMinute(), T.GetSecond());
        if (!IFileManager::Get().DirectoryExists(*RecorderDir(Id)))
        {
            PlantStaleFrame(Id);
            TimeFolders.Add(RecorderDir(Id));
        }
    }

    AddExpectedErrorPlain(InUseText, EAutomationExpectedErrorFlags::Contains, 3);   // two C++ starts, one RPC start
    for (const bool bFresh : { false, true })
    {
        const FRSStartRecordingResult R = WS->StartRecordingSession(RecorderRequest(FString(), bFresh));
        TestEqual(FString::Printf(TEXT("bFresh %d: a start with no name whose time-named folder holds a frame is refused"), bFresh),
                  R.Refusal, ERSStartRefusal::SessionFolderInUse);
        // With no name, fresh deletes nothing: the message offers only what helps.
        TestTrue(FString::Printf(TEXT("...the message says why the name came out the same, and what helps (%s)"), *R.Message),
                 R.Message.Contains(TEXT("named by the time for this start")) && R.Message.Contains(TEXT("the time to the second"))
                 && R.Message.Contains(TEXT("Start again a moment later, or give a session name")));
        TestFalse(TEXT("...and does not offer a fresh start"), R.Message.Contains(TEXT("fresh")));
        TestFalse(TEXT("...nothing deleted"), R.bClearedExisting);
    }
    TestFalse(TEXT("nothing records"), WS->IsRecording());

    // The RPC with an empty session_name (allowed without fresh): the same refusal, as session_folder_in_use.
    const RealisticSensorsTests::FRpcReply Refused = PostStart(Api, FString());
    TestEqual(FString::Printf(TEXT("the RPC with no session_name is refused: -32602 (%s)"), *Refused.ErrorMessage()),
              Refused.ErrorCode(), -32602);
    TestEqual(TEXT("...reason session_folder_in_use"), Refused.ErrorDataString(TEXT("reason")), FString(TEXT("session_folder_in_use")));
    TestEqual(TEXT("...field session_name"), Refused.ErrorDataString(TEXT("field")), FString(TEXT("session_name")));
    TestFalse(TEXT("...and nothing records"), WS->IsRecording());

    for (const FString& Dir : TimeFolders)
    {
        USensorWorldSubsystem::ClearSessionFolder(Dir);
    }
    return true;
}

#if PLATFORM_WINDOWS
// The second of the two refusals after the stop: the folder the running session wrote into cannot be deleted after it
// (a file held open, as Api.StartRecording.Fresh.RefusesWhenAFileIsHeldOpen holds one). Nothing was deleted, so the
// result says none was; the session WAS stopped. (The first, the queue not draining, needs a stuck queue: not built.)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderRefusalAfterStopTest,
    "RealisticSensors.Api.StartRecording.Recorder.RefusalAfterTheStopClearsNothing",
    RecorderTestFlags)

bool FRSRecorderRefusalAfterStopTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    const TCHAR* Name = TEXT("RecorderHeldAfterStop");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    if (!TestTrue(TEXT("the running session starts"), WS->StartRecordingSession(RecorderRequest(Name, false)).bStarted))
    {
        return false;
    }
    const FString Held = FPaths::Combine(RecorderDir(Name), TEXT("held.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Held);
    // No FILE_SHARE_DELETE: the file cannot be deleted while this handle is open.
    const HANDLE H = ::CreateFileW(*FPaths::ConvertRelativePathToFull(Held), GENERIC_READ, FILE_SHARE_READ,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (H == INVALID_HANDLE_VALUE)
    {
        AddError(TEXT("could not open the held file"));
        WS->StopRecording();
        return false;
    }
    FRSStartRecordingRequest Request = RecorderRequest(Name, /*bFresh*/ true);
    Request.bWarnOnTakeOver = false;
    const FRSStartRecordingResult R = WS->StartRecordingSession(Request);
    ::CloseHandle(H);
    TestFalse(TEXT("a fresh start that cannot delete the running session's folder after its stop is refused"), R.bStarted);
    TestEqual(TEXT("...as a fresh clear"), R.Refusal, ERSStartRefusal::FreshClear);
    TestEqual(TEXT("...the folder is held"), R.FolderClear, ERSSessionFolderClear::Locked);
    TestFalse(TEXT("...and the result says nothing was cleared"), R.bClearedExisting);
    TestTrue(TEXT("...the session WAS stopped, and is in the result"), R.Stopped.IsSet() && !WS->IsRecording());
    TestTrue(TEXT("...the folder is still there"), IFileManager::Get().DirectoryExists(*RecorderDir(Name)));
    TestTrue(TEXT("...with the held file"), FPaths::FileExists(Held));

    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Name));
    return true;
}
#endif // PLATFORM_WINDOWS

// A Blueprint seldom reads StartRecording's return value: a fresh refusal that the one start leaves unlogged (the RPC
// replies it instead) is logged by the Blueprint door, once. The C++ door the RPC uses logs nothing new.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderBlueprintDoorLogsTest,
    "RealisticSensors.Api.StartRecording.Recorder.BlueprintDoorLogsAFreshRefusal",
    RecorderTestFlags)

bool FRSRecorderBlueprintDoorLogsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS) { return false; }

    const TCHAR* Foreign = TEXT("RecorderBlueprintForeign");
    IFileManager::Get().DeleteDirectory(*RecorderDir(Foreign), false, true);
    const FString Precious = FPaths::Combine(RecorderDir(Foreign), TEXT("precious.txt"));
    FFileHelper::SaveStringToFile(TEXT("not RS's"), *Precious);

    // Exactly one Error for the refusal, from the Blueprint door.
    AddExpectedErrorPlain(TEXT("RecorderBlueprintForeign: not a recording-session folder"),
                          EAutomationExpectedErrorFlags::Contains, 1);
    {
        RealisticSensorsTests::FTextCapture Refused(TEXT("StartRecording refused"));
        TestFalse(TEXT("StartRecording(..., bFresh=true) into an unmarked folder with a file returns false"),
                  WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Foreign, RecorderRoot, ERSLandscapeGrassMode::Engine,
                                     ESensorBacklogPolicy::Wait, /*bFresh*/ true));
        TestEqual(TEXT("...with ONE refusal line"), Refused.Num(), 1);
    }
    TestTrue(FString::Printf(TEXT("...GetLastStartRefusal says why (%s)"), *WS->GetLastStartRefusal()),
             WS->GetLastStartRefusal().Contains(TEXT("not a recording-session folder")));
    TestTrue(TEXT("...its file is untouched"), FPaths::FileExists(Precious));

    // The same request through the C++ door: refused, and nothing logged (the RPC's Error counts stay as they were).
    {
        RealisticSensorsTests::FTextCapture Refused(TEXT("StartRecording refused"));
        const FRSStartRecordingResult R = WS->StartRecordingSession(RecorderRequest(Foreign, /*bFresh*/ true));
        TestEqual(TEXT("the C++ door refuses it as a fresh clear"), R.Refusal, ERSStartRefusal::FreshClear);
        TestFalse(TEXT("...not logged by the start"), R.bRefusalLogged);
        TestEqual(TEXT("...and no refusal line"), Refused.Num(), 0);
    }

    IFileManager::Get().DeleteDirectory(*RecorderDir(Foreign), false, true);
    return true;
}

// Over the RPC the handler used to stop the running session itself and only then call StartRecording, whose refusal of
// the time-named folder then left no session at all. Now the one start refuses before its stop.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSRecorderTimeFolderBeforeTakeoverTest,
    "RealisticSensors.Api.StartRecording.TimeNamedFolderRefusedBeforeTheTakeover",
    RecorderTestFlags)

bool FRSRecorderTimeFolderBeforeTakeoverTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }

    auto Start = [Api](const FString& SessionName, int32& OutCode, FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("output_path"), RecorderRoot);
        P->SetBoolField(TEXT("force"), true);
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("start_recording"), P, OutCode, OutMsg);
    };
    int32 Code = 0;
    FString Msg;

    const TCHAR* Running = TEXT("RecorderTimeRunning");
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    Start(Running, Code, Msg);
    if (!TestTrue(FString::Printf(TEXT("the running session starts (%d %s)"), Code, *Msg), Code == 0 && WS->IsRecording()))
    {
        return false;
    }
    const FString RunningSession = RunningId(WS);

    // The folder a session started now would be named (YYYYMMDD_HHMMSS, local time), for every second the call can
    // land in: there, and without the marker.
    TArray<FString> TimeFolders;
    const FDateTime Now = FDateTime::Now();
    for (int32 Second = -1; Second <= 10; ++Second)
    {
        const FDateTime T = Now + FTimespan::FromSeconds(Second);
        const FString Dir = RecorderDir(FString::Printf(TEXT("%04d%02d%02d_%02d%02d%02d"),
            T.GetYear(), T.GetMonth(), T.GetDay(), T.GetHour(), T.GetMinute(), T.GetSecond()));
        if (!IFileManager::Get().DirectoryExists(*Dir))
        {
            IFileManager::Get().MakeDirectory(*Dir, true);
            TimeFolders.Add(Dir);
        }
    }

    AddExpectedErrorPlain(TEXT("already exists and is not a recording-session folder"),
                          EAutomationExpectedErrorFlags::Contains, 1);
    Start(FString(), Code, Msg);
    TestEqual(FString::Printf(TEXT("a start with no session_name into an unmarked time-named folder is refused (%s)"), *Msg),
              Code, -32602);
    TestTrue(FString::Printf(TEXT("...as StartRecording's refusal (%s)"), *Msg), Msg.StartsWith(TEXT("StartRecording refused:")));
    TestEqual(TEXT("...BEFORE the takeover: the running session runs on"), RunningId(WS), RunningSession);

    WS->StopRecording();
    for (const FString& Dir : TimeFolders)
    {
        IFileManager::Get().DeleteDirectory(*Dir, false, true);
    }
    USensorWorldSubsystem::ClearSessionFolder(RecorderDir(Running));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
