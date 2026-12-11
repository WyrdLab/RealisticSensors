// SensorStartRecordingFolderTests.cpp — which folder start_recording may make a session folder (testbed
// 2.3; 1.5 review F11 (a), (b), (d), (e)).
//
// The session marker (.rs_session) is what lets a later start_recording(fresh=true) delete a folder. Before
// 2.3 a plain start wrote it into ANY folder, so two calls deleted a tree that RS never wrote:
//   1. start_recording{output_path: <parent>, session_name: <victim>} planted the marker,
//   2. start_recording{same, fresh: true, force: true} deleted <parent>/<victim>.
// Now: session_name is one plain folder name on EVERY start (not only fresh); a folder that existed before
// the start gets no marker unless it already is a session folder (the start is refused) — empty or not, since
// another program can fill an empty one before a later fresh start deletes it (fix round); and a FrameCosts/
// child no longer counts as a marker.
#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags FolderTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* FolderTestRoot = TEXT("RealisticSensorsTests");

    FString FolderSessionDir(const FString& SessionName)
    {
        return USensorWorldSubsystem::ResolveSessionOutputPath(FolderTestRoot, SessionName);
    }

    TSharedPtr<FJsonObject> Start(USensorApiSubsystem* Api, const FString& SessionName, bool bFresh, int32& OutCode,
                                  FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("output_path"), FolderTestRoot);
        P->SetBoolField(TEXT("force"), true);
        P->SetBoolField(TEXT("fresh"), bFresh);
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("start_recording"), P, OutCode, OutMsg);
    }

    /** A folder RS never wrote: one file, no marker. */
    FString PlantForeignFolder(const FString& SessionName)
    {
        const FString Dir = FolderSessionDir(SessionName);
        IFileManager::Get().DeleteDirectory(*Dir, false, true);
        const FString Precious = FPaths::Combine(Dir, TEXT("precious.txt"));
        FFileHelper::SaveStringToFile(TEXT("not RS's"), *Precious);
        return Precious;
    }

    bool HasMarker(const FString& SessionName)
    {
        return FPaths::FileExists(FPaths::Combine(FolderSessionDir(SessionName), USensorWorldSubsystem::SessionMarkerFileName));
    }
}

// (a) session_name is one plain folder on every start: a plain start used it raw.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingSessionNameEveryStartTest,
    "RealisticSensors.Api.StartRecording.SessionNameCheckedEveryStart",
    FolderTestFlags)

bool FRSStartRecordingSessionNameEveryStartTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    int32 Code = 0;
    FString Msg;

    const TCHAR* Running = TEXT("NameCheckRunning");
    USensorWorldSubsystem::ClearSessionFolder(FolderSessionDir(Running));
    Start(Api, Running, /*bFresh*/ false, Code, Msg);
    if (!TestTrue(FString::Printf(TEXT("the running session starts (%d %s)"), Code, *Msg), Code == 0 && WS->IsRecording()))
    {
        return false;
    }
    const FString RunningDir = WS->GetCurrentSession().OutputPath;

    for (const TCHAR* Bad : { TEXT("a/b"), TEXT("a\\b"), TEXT("."), TEXT(".."), TEXT("../NameCheckEscaped"), TEXT("C:"),
                              TEXT("Cam."), TEXT("Cam "), TEXT("CON"), TEXT("nul.txt") })
    {
        Start(Api, Bad, /*bFresh*/ false, Code, Msg);
        TestEqual(FString::Printf(TEXT("a plain start with session_name '%s' is refused as invalid params (%s)"), Bad, *Msg),
                  Code, -32602);
        TestTrue(FString::Printf(TEXT("...the message names session_name ('%s')"), *Msg), Msg.Contains(TEXT("session_name")));
        TestTrue(FString::Printf(TEXT("after refusing '%s' the running session still records into its folder"), Bad),
                 WS->IsRecording() && WS->GetCurrentSession().OutputPath == RunningDir);
    }
    TestFalse(TEXT("no folder was made for 'a/b'"), IFileManager::Get().DirectoryExists(*FolderSessionDir(TEXT("a"))));
    TestFalse(TEXT("no folder was made for '../NameCheckEscaped'"),
              IFileManager::Get().DirectoryExists(*FSensorInterfaceUtils::ResolveOutputPath(TEXT("NameCheckEscaped"))));

    // An empty session_name is still the server's to name (a timestamp): not refused without fresh.
    Start(Api, FString(), /*bFresh*/ false, Code, Msg);
    TestEqual(FString::Printf(TEXT("an empty session_name starts a generated session (%s)"), *Msg), Code, 0);
    const FString Generated = WS->IsRecording() ? WS->GetCurrentSession().OutputPath : FString();
    WS->StopRecording();
    if (!Generated.IsEmpty()) { USensorWorldSubsystem::ClearSessionFolder(Generated); }
    USensorWorldSubsystem::ClearSessionFolder(FolderSessionDir(Running));
    return true;
}

// (b) no marker into a folder RS did not make: a folder that exists without one is refused, empty or not, by the
// RPC and by a Blueprint / C++ StartRecording alike; an absent one and a session folder are taken.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingForeignFolderTest,
    "RealisticSensors.Api.StartRecording.ForeignFolderNotMarked",
    FolderTestFlags)

bool FRSStartRecordingForeignFolderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    int32 Code = 0;
    FString Msg;

    const TCHAR* Running = TEXT("ForeignRunning");
    USensorWorldSubsystem::ClearSessionFolder(FolderSessionDir(Running));
    Start(Api, Running, false, Code, Msg);
    if (!TestTrue(FString::Printf(TEXT("the running session starts (%d %s)"), Code, *Msg), Code == 0 && WS->IsRecording()))
    {
        return false;
    }
    const FString RunningDir = WS->GetCurrentSession().OutputPath;

    const TCHAR* Foreign = TEXT("ForeignFolder");
    const FString Precious = PlantForeignFolder(Foreign);
    // One Error per refusal: the RPC's, then StartRecording's.
    AddExpectedErrorPlain(TEXT("ForeignFolder already exists and is not a recording-session folder"),
                          EAutomationExpectedErrorFlags::Contains, 2);
    Start(Api, Foreign, /*bFresh*/ false, Code, Msg);
    TestEqual(FString::Printf(TEXT("a plain start into a non-empty folder without a marker is refused (%s)"), *Msg), Code, -32602);
    TestFalse(TEXT("...no marker was written into it"), HasMarker(Foreign));
    TestTrue(TEXT("...its file is untouched"), FPaths::FileExists(Precious));
    TestTrue(TEXT("...and the running session still records into its folder"),
             WS->IsRecording() && WS->GetCurrentSession().OutputPath == RunningDir);

    // The same refusal for a Blueprint / C++ caller of StartRecording (not confined to the output roots, but
    // never handed a marker it may not write).
    WS->StopRecording();
    TestFalse(TEXT("StartRecording into the foreign folder returns false"),
              WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Foreign, FolderTestRoot));
    TestTrue(FString::Printf(TEXT("...with its reason ('%s')"), *WS->GetLastStartRefusal()),
             WS->GetLastStartRefusal().Contains(USensorWorldSubsystem::SessionMarkerFileName));
    TestFalse(TEXT("...no marker"), HasMarker(Foreign));
    TestFalse(TEXT("...no session"), WS->IsRecording());

    // An EMPTY folder RS did not make is refused too (fix round): marked, it could be filled by another program and
    // then deleted by a fresh start. One Error per refusal: the RPC's, then StartRecording's.
    const TCHAR* Empty = TEXT("ForeignEmpty");
    IFileManager::Get().DeleteDirectory(*FolderSessionDir(Empty), false, true);
    IFileManager::Get().MakeDirectory(*FolderSessionDir(Empty), true);
    AddExpectedErrorPlain(TEXT("ForeignEmpty already exists and is not a recording-session folder"),
                          EAutomationExpectedErrorFlags::Contains, 2);
    Start(Api, Empty, false, Code, Msg);
    TestEqual(FString::Printf(TEXT("a plain start into an empty folder without a marker is refused (%s)"), *Msg), Code, -32602);
    TestTrue(FString::Printf(TEXT("...the message says to remove the folder or pick another name (%s)"), *Msg),
             Msg.Contains(TEXT("remove")) && Msg.Contains(TEXT("another")));
    TestFalse(TEXT("...and writes no marker"), HasMarker(Empty));
    TestFalse(TEXT("StartRecording into the empty foreign folder returns false"),
              WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Empty, FolderTestRoot));
    TestFalse(TEXT("...no marker"), HasMarker(Empty));

    // A folder RS creates in this start is marked; a session folder (marked) is taken as before, its files kept
    // (fresh is what clears).
    const TCHAR* Made = TEXT("ForeignAbsent");
    IFileManager::Get().DeleteDirectory(*FolderSessionDir(Made), false, true);
    Start(Api, Made, false, Code, Msg);
    TestEqual(FString::Printf(TEXT("a plain start into an absent folder succeeds (%s)"), *Msg), Code, 0);
    TestTrue(TEXT("...and marks it"), HasMarker(Made));
    Start(Api, Made, false, Code, Msg);
    TestEqual(FString::Printf(TEXT("a plain start into a session folder succeeds (%s)"), *Msg), Code, 0);
    WS->StopRecording();

    for (const TCHAR* S : { Running, Foreign, Empty, Made })
    {
        IFileManager::Get().DeleteDirectory(*FolderSessionDir(S), false, true);
    }
    return true;
}

// (e) the two-call delete chain F11 found: both calls are refused and the folder keeps its file.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingDeleteChainTest,
    "RealisticSensors.Api.StartRecording.TwoCallDeleteChainRefused",
    FolderTestFlags)

bool FRSStartRecordingDeleteChainTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    int32 Code = 0;
    FString Msg;

    const TCHAR* Victim = TEXT("DeleteChainVictim");
    const FString Precious = PlantForeignFolder(Victim);
    AddExpectedErrorPlain(TEXT("DeleteChainVictim already exists and is not a recording-session folder"),
                          EAutomationExpectedErrorFlags::Contains, 1);

    Start(Api, Victim, /*bFresh*/ false, Code, Msg);
    TestEqual(FString::Printf(TEXT("call 1 (plain start into the victim) is refused (%s)"), *Msg), Code, -32602);
    TestFalse(TEXT("call 1 planted no marker"), HasMarker(Victim));
    WS->StopRecording();

    Start(Api, Victim, /*bFresh*/ true, Code, Msg);
    TestEqual(FString::Printf(TEXT("call 2 (fresh + force) is refused (%s)"), *Msg), Code, -32602);
    TestTrue(TEXT("the victim's file survives both calls"), FPaths::FileExists(Precious));
    TestFalse(TEXT("no session was started"), WS->IsRecording());

    IFileManager::Get().DeleteDirectory(*FolderSessionDir(Victim), false, true);
    return true;
}

// (d) the legacy FrameCosts/ rung is gone: a folder holding only FrameCosts/ is not a session folder, so fresh
// does not delete it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSStartRecordingFrameCostsNotAMarkerTest,
    "RealisticSensors.Api.StartRecording.FrameCostsAloneIsNotASession",
    FolderTestFlags)

bool FRSStartRecordingFrameCostsNotAMarkerTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    int32 Code = 0;
    FString Msg;

    const TCHAR* Legacy = TEXT("FrameCostsOnly");
    const FString Dir = FolderSessionDir(Legacy);
    IFileManager::Get().DeleteDirectory(*Dir, false, true);
    const FString Cost = FPaths::Combine(Dir, TEXT("FrameCosts"), TEXT("000000.json"));
    FFileHelper::SaveStringToFile(TEXT("{}"), *Cost);

    TestFalse(TEXT("a folder holding only FrameCosts/ is not a session folder"), USensorWorldSubsystem::IsSessionFolder(Dir));
    Start(Api, Legacy, /*bFresh*/ true, Code, Msg);
    TestEqual(FString::Printf(TEXT("fresh refuses it (%s)"), *Msg), Code, -32602);
    TestTrue(TEXT("...and its file is still there"), FPaths::FileExists(Cost));
    TestFalse(TEXT("no session was started"), WS->IsRecording());

    IFileManager::Get().DeleteDirectory(*Dir, false, true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
