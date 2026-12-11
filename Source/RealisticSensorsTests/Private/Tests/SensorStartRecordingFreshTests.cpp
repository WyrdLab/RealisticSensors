// Tests for start_recording(fresh=true): a session starts in an EMPTY folder.
//
// PURPOSE
// Frame files are named by number and numbering restarts per session, so a folder left by an
// earlier run of the same session name holds a file for every number the new session will write.
// A reader that waits for "frame N" by name (rs_client read_frame_after) finds the OLD N before
// the new one lands — identity by number is only identity inside a folder that started empty.
// fresh=true makes the server, which alone applies the path rule, clear that folder first.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.StartRecording.Fresh; Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/PlatformProcess.h"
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
    constexpr EAutomationTestFlags FreshTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* FreshOutputRoot = TEXT("RealisticSensorsTests");

    FString FreshSessionDir(const TCHAR* SessionName)
    {
        return USensorWorldSubsystem::ResolveSessionOutputPath(FreshOutputRoot, SessionName);
    }

    /** A file an EARLIER RS run left in its session folder (marked, as SetupSessionPaths marks every
     *  session folder): a frame this session will also number. */
    FString PlantStaleFrame(const TCHAR* SessionName)
    {
        const FString Dir = FreshSessionDir(SessionName);
        const FString Path = FPaths::Combine(Dir, TEXT("Host"), TEXT("Sensor"), TEXT("raw"), TEXT("000003.exr"));
        FFileHelper::SaveStringToFile(TEXT("stale frame from an earlier run"), *Path);
        FFileHelper::SaveStringToFile(TEXT("m"), *FPaths::Combine(Dir, USensorWorldSubsystem::SessionMarkerFileName));
        return Path;
    }

    TSharedPtr<FJsonObject> StartFresh(USensorApiSubsystem* Api, const FString& SessionName, bool bFresh,
                                       bool bForce, int32& OutCode, FString& OutMsg,
                                       const FString& OutputPath = FreshOutputRoot)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("output_path"), OutputPath);
        P->SetBoolField(TEXT("force"), bForce);
        P->SetBoolField(TEXT("fresh"), bFresh);
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("start_recording"), P, OutCode, OutMsg);
    }

    /** A fresh, forced start on the wire, and what it came back with: "<started>", or "<code> <reason> <field>"
     *  from the error's data. A started session is left running. */
    FString FreshOutcome(USensorApiSubsystem* Api, const FString& SessionName, const FString& OutputPath = FreshOutputRoot)
    {
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("output_path"), OutputPath);
        P->SetBoolField(TEXT("force"), true);
        P->SetBoolField(TEXT("fresh"), true);
        TSharedRef<FJsonObject> Env = MakeShared<FJsonObject>();
        Env->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
        Env->SetNumberField(TEXT("id"), 1);
        Env->SetStringField(TEXT("method"), TEXT("start_recording"));
        Env->SetObjectField(TEXT("params"), P);
        FString Text;
        const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
        FJsonSerializer::Serialize(Env, Writer);
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, Text);
        if (R.Body.IsValid() && R.Body->HasField(TEXT("result"))) { return TEXT("<started>"); }
        return FString::Printf(TEXT("%d %s %s"), R.ErrorCode(), *R.ErrorDataString(TEXT("reason")), *R.ErrorDataString(TEXT("field")));
    }

    bool ClearedFlag(const TSharedPtr<FJsonObject>& Reply)
    {
        bool b = false;
        return Reply.IsValid() && Reply->TryGetBoolField(TEXT("cleared_existing"), b) && b;
    }
}

// fresh=true removes an earlier run's frame; without it the start is refused and the frame survives (the control that makes
// the first half a measurement of the flag, not of an empty folder).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingFreshClearsTest,
    "RealisticSensors.Api.StartRecording.Fresh.ClearsAnEarlierRunsFiles",
    FreshTestFlags)

bool FRSStartRecordingFreshClearsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    int32 Code = 0;
    FString Msg;

    // Control: no fresh → the earlier run's file is still there: the start is refused, as a folder that holds a frame
    // is refused to a start that does not ask for fresh (Recorder.PlainStartRefusesAUsedFolder).
    const TCHAR* Kept = TEXT("FreshControlKept");
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Kept));
    const FString KeptStale = PlantStaleFrame(Kept);
    AddExpectedErrorPlain(TEXT("already holds recorded frames"), EAutomationExpectedErrorFlags::Contains, 1);
    TSharedPtr<FJsonObject> R = StartFresh(Api, Kept, /*bFresh*/ false, /*bForce*/ true, Code, Msg);
    TestEqual(FString::Printf(TEXT("plain start is refused (code %d: %s)"), Code, *Msg), Code, -32602);
    TestTrue(TEXT("plain start leaves an earlier run's frame in place"), FPaths::FileExists(KeptStale));
    TestFalse(TEXT("...and starts nothing"), WS->IsRecording());

    // fresh → the frame is gone before the session starts, the folder exists again, the reply says so.
    const TCHAR* Cleared = TEXT("FreshCleared");
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Cleared));
    const FString Stale = PlantStaleFrame(Cleared);
    R = StartFresh(Api, Cleared, /*bFresh*/ true, /*bForce*/ true, Code, Msg);
    TestTrue(FString::Printf(TEXT("fresh start succeeds (code %d: %s)"), Code, *Msg), R.IsValid() && Code == 0);
    TestFalse(TEXT("fresh start removed the earlier run's frame"), FPaths::FileExists(Stale));
    TestTrue(TEXT("fresh start reports cleared_existing=true"), ClearedFlag(R));
    TestTrue(TEXT("the session folder exists for this session"),
             IFileManager::Get().DirectoryExists(*FreshSessionDir(Cleared)));
    FString OutPath;
    TestTrue(TEXT("the reply's output_path is the folder that was cleared"),
             R.IsValid() && R->TryGetStringField(TEXT("output_path"), OutPath)
                 && FPaths::IsSamePath(OutPath, FreshSessionDir(Cleared)));

    // fresh into the folder the RUNNING session writes to: stopped first, then cleared.
    const FString StaleSame = FPaths::Combine(FreshSessionDir(Cleared), TEXT("left_by_the_running_session.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *StaleSame);
    R = StartFresh(Api, Cleared, /*bFresh*/ true, /*bForce*/ true, Code, Msg);
    TestTrue(FString::Printf(TEXT("fresh restart into the running folder succeeds (code %d: %s)"), Code, *Msg),
             R.IsValid() && Code == 0);
    TestFalse(TEXT("fresh restart into the running folder cleared it"), FPaths::FileExists(StaleSame));
    TestTrue(TEXT("fresh restart into the running folder reports cleared_existing=true"), ClearedFlag(R));
    WS->StopRecording();

    // fresh with nothing there: succeeds, cleared_existing=false.
    const TCHAR* Absent = TEXT("FreshAbsent");
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Absent));
    R = StartFresh(Api, Absent, /*bFresh*/ true, /*bForce*/ true, Code, Msg);
    TestTrue(FString::Printf(TEXT("fresh start into no folder succeeds (code %d: %s)"), Code, *Msg),
             R.IsValid() && Code == 0);
    TestFalse(TEXT("fresh start into no folder reports cleared_existing=false"), ClearedFlag(R));
    TestTrue(TEXT("every session folder is marked when it starts"),
             FPaths::FileExists(FPaths::Combine(FreshSessionDir(Absent), USensorWorldSubsystem::SessionMarkerFileName)));
    WS->StopRecording();

    for (const TCHAR* S : {Kept, Cleared, Absent})
    {
        USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(S));
    }
    return true;
}

// fresh deletes <root>/<session_name>: a name that is not ONE plain folder is refused before anything is
// touched — the running session keeps recording and its folder keeps its files.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingFreshRefusesUnsafeNamesTest,
    "RealisticSensors.Api.StartRecording.Fresh.RefusesANameThatIsNotOneFolder",
    FreshTestFlags)

bool FRSStartRecordingFreshRefusesUnsafeNamesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    int32 Code = 0;
    FString Msg;

    const TCHAR* Running = TEXT("FreshRunning");
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Running));
    TSharedPtr<FJsonObject> R = StartFresh(Api, Running, /*bFresh*/ false, /*bForce*/ true, Code, Msg);
    TestTrue(TEXT("the running session starts"), R.IsValid() && Code == 0);
    const FString Marker = FPaths::Combine(FreshSessionDir(Running), TEXT("marker.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Marker);

    for (const TCHAR* Bad : {TEXT(""), TEXT("."), TEXT(".."), TEXT("..."), TEXT(" "), TEXT("a/b"),
                             TEXT("a\\b"), TEXT("C:"), TEXT("../FreshRunning"), TEXT("Cam."), TEXT("Cam "),
                             TEXT("CON"), TEXT("nul.txt"), TEXT("COM1"), TEXT("LPT9")})
    {
        R = StartFresh(Api, Bad, /*bFresh*/ true, /*bForce*/ true, Code, Msg);
        TestEqual(FString::Printf(TEXT("fresh with session_name '%s' is refused as invalid params"), Bad),
                  Code, -32602);
        TestTrue(FString::Printf(TEXT("after refusing '%s' the running session is still recording"), Bad),
                 WS->IsRecording());
    }
    TestTrue(TEXT("the running session's folder keeps its files"), FPaths::FileExists(Marker));

    // A non-force start is refused BEFORE anything is cleared — even with fresh=true.
    R = StartFresh(Api, Running, /*bFresh*/ true, /*bForce*/ false, Code, Msg);
    TestEqual(TEXT("fresh without force over a running session is a conflict"), Code, -32005);
    TestTrue(TEXT("a refused non-force fresh start cleared nothing"), FPaths::FileExists(Marker));

    TestTrue(TEXT("IsPlainSessionFolderName accepts a plain name"),
             USensorWorldSubsystem::IsPlainSessionFolderName(TEXT("S12_Radiometry_direct")));

    WS->StopRecording();
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Running));
    return true;
}

// fresh deletes only a RECORDING-SESSION folder. output_path is the caller's — absolute, or relative
// with ".." — within the output roots (Saved/ here); a non-empty folder that does not carry the session
// marker is refused and left exactly as it was. (Item-4 review: output_path=".." + session_name="Config"
// would otherwise have deleted the project's Config folder.)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingFreshRefusesUnmarkedFoldersTest,
    "RealisticSensors.Api.StartRecording.Fresh.RefusesAFolderThatIsNotASession",
    FreshTestFlags)

bool FRSStartRecordingFreshRefusesUnmarkedFoldersTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    Api->ApiToken.Reset();   // FreshOutcome posts on the wire

    // A victim OUTSIDE the recordings root, reached with a relative output_path that climbs out.
    const FString VictimRoot = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests_FreshVictim"));
    const FString Victim = FPaths::Combine(VictimRoot, TEXT("Config"));
    IFileManager::Get().DeleteDirectory(*VictimRoot, false, true);
    const FString Precious = FPaths::Combine(Victim, TEXT("DefaultEngine.ini"));
    FFileHelper::SaveStringToFile(TEXT("[precious]"), *Precious);
    const FString Escaping = FString(FreshOutputRoot) + TEXT("/../RealisticSensorsTests_FreshVictim");

    // An output_path that climbs out of RealisticSensorsTests but stays inside Saved/ (the default root) is allowed,
    // and the folder is refused: it is not a session folder.
    TestEqual(TEXT("fresh into an unmarked folder via an output_path that climbs out of its folder is refused: the folder"),
              FreshOutcome(Api, TEXT("Config"), Escaping), FString(TEXT("-32602 fresh_refused fresh")));
    TestTrue(TEXT("the unmarked folder's file is untouched"), FPaths::FileExists(Precious));
    TestFalse(TEXT("no session was started"), WS->IsRecording());

    // One that climbs out of Saved/ is refused before the folder is looked at: it is outside the output roots.
    TestEqual(TEXT("fresh via an output_path that climbs out of the output roots is refused: the path"),
              FreshOutcome(Api, TEXT("Config"), TEXT("../RealisticSensorsTests_FreshVictim")),
              FString(TEXT("-32602 output_path_refused output_path")));

    // The same folder with an absolute output_path (inside Saved/, so allowed): refused for the folder.
    TestEqual(TEXT("fresh into an unmarked folder via an absolute output_path is refused: the folder"),
              FreshOutcome(Api, TEXT("Config"), VictimRoot), FString(TEXT("-32602 fresh_refused fresh")));
    TestTrue(TEXT("still untouched"), FPaths::FileExists(Precious));

    // An EMPTY unmarked folder is refused too (fix round: it used to be reused, and the marker then let a later fresh
    // start delete whatever another program had put in it), and is left in place.
    const TCHAR* EmptyName = TEXT("FreshEmptyUnmarked");
    IFileManager::Get().DeleteDirectory(*FreshSessionDir(EmptyName), false, true);
    IFileManager::Get().MakeDirectory(*FreshSessionDir(EmptyName), true);
    AddExpectedErrorPlain(TEXT("FreshEmptyUnmarked already exists and is not a recording-session folder"),
                          EAutomationExpectedErrorFlags::Contains, 1);
    TestEqual(TEXT("fresh into an empty unmarked folder is refused"), FreshOutcome(Api, EmptyName),
              FString(TEXT("-32602 fresh_refused fresh")));
    TestFalse(TEXT("...no session was started"), WS->IsRecording());
    TestTrue(TEXT("...the folder is still there"), IFileManager::Get().DirectoryExists(*FreshSessionDir(EmptyName)));
    TestFalse(TEXT("...without a marker"),
              FPaths::FileExists(FPaths::Combine(FreshSessionDir(EmptyName), USensorWorldSubsystem::SessionMarkerFileName)));

    IFileManager::Get().DeleteDirectory(*VictimRoot, false, true);
    IFileManager::Get().DeleteDirectory(*FreshSessionDir(EmptyName), false, true);
    return true;
}

#if PLATFORM_WINDOWS
// A recursive delete follows a junction into its TARGET. fresh refuses a session folder that is, or
// holds, a link, and neither the folder nor the target loses a file.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingFreshRefusesLinksTest,
    "RealisticSensors.Api.StartRecording.Fresh.NeverFollowsALink",
    FreshTestFlags)

bool FRSStartRecordingFreshRefusesLinksTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    auto Junction = [this](const FString& Link, const FString& Target)
    {
        const FString Args = FString::Printf(TEXT("/c mklink /J \"%s\" \"%s\""),
            *FPaths::ConvertRelativePathToFull(Link).Replace(TEXT("/"), TEXT("\\")),
            *FPaths::ConvertRelativePathToFull(Target).Replace(TEXT("/"), TEXT("\\")));
        int32 Rc = -1;
        FString Out, Err;
        FPlatformProcess::ExecProcess(TEXT("cmd.exe"), *Args, &Rc, &Out, &Err);
        return Rc == 0 && IFileManager::Get().DirectoryExists(*Link);
    };
    int32 Code = 0;
    FString Msg;
    const FString TargetDir = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests_FreshLinkTarget"));
    IFileManager::Get().DeleteDirectory(*TargetDir, false, true);
    const FString Precious = FPaths::Combine(TargetDir, TEXT("precious.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Precious);

    // (a) a marked session folder holding a junction to the target.
    const TCHAR* Holder = TEXT("FreshHoldsJunction");
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Holder));
    const FString Stale = PlantStaleFrame(Holder);
    const FString Link = FPaths::Combine(FreshSessionDir(Holder), TEXT("Host"), TEXT("Linked"));
    if (!Junction(Link, TargetDir))
    {
        AddError(TEXT("could not create a junction with mklink /J — the link cases were not exercised"));
        return false;
    }
    StartFresh(Api, Holder, true, true, Code, Msg);
    TestEqual(FString::Printf(TEXT("a session folder holding a junction is refused (%s)"), *Msg), Code, -32602);
    TestTrue(TEXT("the junction's target keeps its file"), FPaths::FileExists(Precious));
    TestTrue(TEXT("the session folder keeps its files"), FPaths::FileExists(Stale));

    // (b) the session folder ITSELF is a junction (to a marked folder elsewhere).
    const FString Real = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests_FreshLinkReal"));
    IFileManager::Get().DeleteDirectory(*Real, false, true);
    FFileHelper::SaveStringToFile(TEXT("m"), *FPaths::Combine(Real, USensorWorldSubsystem::SessionMarkerFileName));
    const FString RealFile = FPaths::Combine(Real, TEXT("frame.exr"));
    FFileHelper::SaveStringToFile(TEXT("x"), *RealFile);
    const TCHAR* LinkedSession = TEXT("FreshIsJunction");
    ::RemoveDirectoryW(*FPaths::ConvertRelativePathToFull(FreshSessionDir(LinkedSession)));   // a stale junction
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(LinkedSession));
    if (!Junction(FreshSessionDir(LinkedSession), Real))
    {
        AddError(TEXT("could not create the session-folder junction"));
        return false;
    }
    StartFresh(Api, LinkedSession, true, true, Code, Msg);
    TestEqual(FString::Printf(TEXT("a session folder that IS a junction is refused (%s)"), *Msg), Code, -32602);
    TestTrue(TEXT("the junction's target keeps its file"), FPaths::FileExists(RealFile));

    // Clean up links FIRST, by removing the link itself (RemoveDirectoryW does not follow it).
    ::RemoveDirectoryW(*FPaths::ConvertRelativePathToFull(Link));
    ::RemoveDirectoryW(*FPaths::ConvertRelativePathToFull(FreshSessionDir(LinkedSession)));
    TestTrue(TEXT("cleanup removed only the links"), FPaths::FileExists(Precious) && FPaths::FileExists(RealFile));
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Holder));
    IFileManager::Get().DeleteDirectory(*TargetDir, false, true);
    IFileManager::Get().DeleteDirectory(*Real, false, true);
    return true;
}

// A file held open in the folder: the delete retries, then refuses with -32603 and starts nothing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingFreshRefusesAHeldFolderTest,
    "RealisticSensors.Api.StartRecording.Fresh.RefusesWhenAFileIsHeldOpen",
    FreshTestFlags)

bool FRSStartRecordingFreshRefusesAHeldFolderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    int32 Code = 0;
    FString Msg;
    const TCHAR* Held = TEXT("FreshHeld");
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Held));
    const FString Stale = PlantStaleFrame(Held);
    // No FILE_SHARE_DELETE: the file cannot be deleted while this handle is open.
    const HANDLE H = ::CreateFileW(*FPaths::ConvertRelativePathToFull(Stale), GENERIC_READ, FILE_SHARE_READ,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (H == INVALID_HANDLE_VALUE)
    {
        AddError(TEXT("could not open the held file"));
        return false;
    }
    StartFresh(Api, Held, true, true, Code, Msg);
    ::CloseHandle(H);
    TestEqual(FString::Printf(TEXT("fresh over a held file is refused as an internal error (%s)"), *Msg), Code, -32603);
    TestTrue(TEXT("the held file survives"), FPaths::FileExists(Stale));
    TestFalse(TEXT("no session was started"), WS->IsRecording());

    // Released, the same call succeeds.
    TSharedPtr<FJsonObject> R = StartFresh(Api, Held, true, true, Code, Msg);
    TestTrue(FString::Printf(TEXT("released, fresh succeeds (code %d: %s)"), Code, *Msg), R.IsValid() && Code == 0);
    TestFalse(TEXT("released, the stale frame is gone"), FPaths::FileExists(Stale));
    WS->StopRecording();
    USensorWorldSubsystem::ClearSessionFolder(FreshSessionDir(Held));
    return true;
}
#endif // PLATFORM_WINDOWS

#endif // WITH_DEV_AUTOMATION_TESTS
