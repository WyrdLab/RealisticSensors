// A held name another live actor carries, which no running session writes for it: the not-held Warning,
// the index behind it and its cost (RSPerf). Purpose: RsActorNameTests.cpp.
//
//   ActorNames.SharedNotHeld.SaidAtStart / .ArrivalUnderANotHeldName / .HeldPairIsUnchanged /
//   .SpawnTakesAHeldName / .DestroyedOtherIsNotReported / .RenamedIntoAHeldName /
//   .NotHeldThatComesToHoldMoves / .IndexCoversEveryActor (its cost: RSPerf.ActorNames.SharedNotHeld.IndexBuildCost)
//                                         a name a running session holds shared with a live actor
//                                         nothing writes it for, on an unmarked level: said at the
//                                         start and at an arrival (the not-held Warning), and in the
//                                         report's warnings.shared_with_unwritten; a written pair is
//                                         the ledger's clash Error; a spawn and a rename into a held
//                                         name; a destroyed one is not said; one that comes to be
//                                         written leaves the Warning; the index's cost on 10,000
//                                         actors, logged
//   ActorNames.SharedNotHeld.FinalWriteWhileDestroyedSaysNothing
//                                         a host whose EndPlay, inside Destroy(), writes its name,
//                                         which a placed actor also carries: the ledger records the
//                                         write with the host already gone, and no not-held Warning
//                                         is said, then or a tick later
//   ActorNames.SharedNotHeld.HeldUnderAnotherNameIsNotSaidAsNotHeld
//                                         an actor held under 'Beta' and retagged 'Alpha' is not
//                                         said as not held; a held actor that then arrives under
//                                         'Alpha' gets ONE collision Error naming it and Alpha, not
//                                         the retagged one; the report's shared entry is those two
//   ActorNames.SharedNotHeld.NotHeldArrivalBesideACollisionIsAWarning
//                                         two written actors under one name (the clash Error at the
//                                         start), then one nothing writes arrives under it: no
//                                         second Error, ONE not-held Warning naming the arrival,
//                                         whose text leaves the collision to the Error and does not
//                                         call the data correct; reported: the two shared,
//                                         shared_with_unwritten 2
//   ActorNames.SharedNotHeld.LatestIsOnTheArrivalsList
//                                         17 holders of one name (one past the 16 listed) and a
//                                         not-held arrival: the Warning's holders' list is cut
//                                         ("and 1 more") with no "(the latest: ...)": the arrival is
//                                         not a holder; the Warning names it in its not-held list
//   ActorNames.SharedNotHeld.IsAWarningNotAnError
//                                         a held name and one carrier nothing writes: the not-held
//                                         line is logged ONCE, at Warning verbosity, read from the
//                                         log itself (not declared expected)
//   ActorNames.SharedNotHeld.WarningsAreCapped
//                                         four more held names than the cap, each beside a carrier
//                                         nothing writes, at the start: 16 not-held Warnings, then
//                                         ONE line; no collision Error; the report counts every one
//   ActorNames.SharedNotHeld.ArrivalsAreCapped
//                                         the same cap on the arrival path: three more held names
//                                         than the cap, nothing said at the start, then a carrier
//                                         nothing writes arrives for each: 16 Warnings and the ONE
//                                         line at the arrivals; the report counts every one
//   ActorNames.SharedNotHeld.StreamedLevel
//                                         a level added to the world during a session (the engine's
//                                         delegate, broadcast with a second world's level): its
//                                         loaded actor under a held name is judged as the level
//                                         arrives, ONE Warning naming both, and indexed; a level
//                                         added to another world says nothing; removed, its actors
//                                         leave the index
//   ActorNames.SharedNotHeld.StreamedLevelSubscriptions
//                                         a streamed level's actors are watched by the index's own
//                                         destroy subscriptions: as the level comes and goes no
//                                         lifecycle dispatch is bound on them (it is bound only at a
//                                         destroy) and the index's set goes back where it was; one of
//                                         its actors destroyed by its own (another) world leaves the
//                                         index and no sensor of this world's list is told; the stop
//                                         unsubscribes them all
//   ActorNames.SharedNotHeld.LevelBackIsNotSaidAgain
//                                         a level added and removed three times in one session: its
//                                         actor under a held name is said ONCE and marked once
//   ActorNames.SharedNotHeld.LevelLoadedBeforeTheSessionLeavesTheIndex
//                                         a level added to the world before the session: the start
//                                         binds no lifecycle dispatch on the level's actors and the
//                                         index watches them itself; one destroyed mid-session
//                                         leaves the index
//   ActorNames.SharedNotHeld.DestroyedActorsLeaveTheIndex
//                                         50 named actors spawned during a session are indexed once
//                                         each; destroyed, they leave it: the index is back to its
//                                         size before them
//   ActorNames.SharedNotHeld.RenamedThenDestroyedLeavesNoMark
//                                         a carrier nothing writes, said at the start (one mark),
//                                         retagged to another name, then destroyed: no mark is left,
//                                         under the old name or any
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.ActorNames.SharedNotHeld; Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestJudgesOwnLogLines.h"
#include "../TestChildActorHost.h"
#include "../TestEndPlayNameWriter.h"
#include "../TestSensor.h"
#include "../TestSensorHost.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/PropertyTrackerActor.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/LogCategories.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Engine/Brush.h"
#include "Engine/DirectionalLight.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/TargetPoint.h"
#include "EngineUtils.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Selection.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Engine/LevelStreamingDynamic.h"
#include "Engine/MapBuildDataRegistry.h"
#include "Misc/PackageName.h"
#include "Utilities/RsActorNameLibrary.h"
#include "Utilities/RsActorNames.h"
#include "Utilities/RsActorNamesCommandlet.h"
#include "RsActorNameTestsShared.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    using RealisticSensorsTests::FRSJudgesOwnLogLinesTest;

    /** A report's `shared` entry for Name (case ignored), or null; OutActors: its actors' paths. */
    TSharedPtr<FJsonObject> SharedOf(const TSharedPtr<FJsonObject>& Report, const TCHAR* Name, TArray<FString>* OutActors = nullptr)
    {
        const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
        if (!Report.IsValid() || !Report->TryGetArrayField(TEXT("shared"), List)) { return nullptr; }
        for (const TSharedPtr<FJsonValue>& V : *List)
        {
            const TSharedPtr<FJsonObject> E = V->AsObject();
            FString EName;
            const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
            if (E.IsValid() && E->TryGetStringField(TEXT("name"), EName) && EName.Equals(Name, ESearchCase::IgnoreCase))
            {
                if (OutActors && E->TryGetArrayField(TEXT("actors"), Actors))
                {
                    for (const TSharedPtr<FJsonValue>& A : *Actors) { OutActors->Add(A->AsObject()->GetStringField(TEXT("actor"))); }
                }
                return E;
            }
        }
        return nullptr;
    }
}

// ----------------------------------------------------------------------------
// A held name another live actor carries, which no running session writes for it (owner's
// decision 2026-10-14): said through the not-held Warning, on any level; the report says it as
// `warnings.shared_with_unwritten`
// ----------------------------------------------------------------------------

namespace
{
    /** The text of the not-held Warning for ONE holder and actors no running session writes it for
     *  (USensorWorldSubsystem::LogNotHeldName), and of no other line. */
    const TCHAR* const NotHeldNameText = TEXT("shares ONE name with");
    /** The one Warning after the capped not-held ones. */
    const TCHAR* const NotHeldCapText = TEXT("Further such names are NOT logged one by one");
    /** The count of one warning kind of a report (its `warning_counts`); -1 when it has none. */
    int32 WarningCountOf(const TSharedPtr<FJsonObject>& Report, const TCHAR* Kind)
    {
        const TSharedPtr<FJsonObject>* Counts = nullptr;
        return Report.IsValid() && Report->TryGetObjectField(TEXT("warning_counts"), Counts) ? CountOf(*Counts, Kind) : -1;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldAtStartTest,
    "RealisticSensors.ActorNames.SharedNotHeld.SaidAtStart", TestFlags)

bool FRSActorNamesSharedNotHeldAtStartTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    USensorApiSubsystem* Api = Lv.World->GetSubsystem<USensorApiSubsystem>();
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // An UNMARKED level. A placed actor nothing exports, carrying a name...
    AActor* Gate = SpawnActor(Lv.World, TEXT("SN_PlacedGate"), TEXT("Gate"), { TEXT("RS_Name:Gate") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    // ...and an actor created at runtime, validly named the same, that the recording tracks.
    AActor* Runner = SpawnActor(Lv.World, TEXT("SN_RunnerGate"), TEXT("Runner"), { TEXT("RS_Track"), TEXT("RS_Name:Gate") });
    if (!TestTrue(TEXT("precondition: the runner is created at runtime, the gate placed"),
            FRsActorNames::IsSpawnedAtRuntime(Runner) && !FRsActorNames::IsSpawnedAtRuntime(Gate))) { return false; }

    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture NotHeld({ NotHeldNameText });
    FLineCapture Collide({ SharedNameText });
    FLoudCapture Loud;
    DeleteSession(TEXT("ActorNames_NotHeldStart"));
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("session_name"), TEXT("ActorNames_NotHeldStart"));
    P->SetStringField(TEXT("mode"), TEXT("Manual"));
    P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
    const TSharedPtr<FJsonObject> Start = InvokeRpc(Api, TEXT("start_recording"), P);
    if (!TestTrue(TEXT("the session started"), Start.IsValid())) { return false; }
    TestEqual(TEXT("precondition: the session tracks the runner"), WS->GetTrackedActorCount(), 1);

    // ONE Error at the start: the written one, the one it does not write, and why it matters.
    if (TestEqual(TEXT("ONE Error for the name"), NotHeld.Lines.Num(), 1))
    {
        const FString& E = NotHeld.Lines[0];
        for (const FString& Needle : { FString(TEXT("the actor whose name the plugin writes as 'Gate'")), Runner->GetPathName(),
                                       FString::Printf(TEXT("with 1 other actor(s) whose name it does not write: '%s'"), *Gate->GetPathName()),
                                       FString(TEXT("the data is correct")), FString(TEXT("cannot tell them apart")),
                                       FString(TEXT("Nothing is refused")) })
        {
            TestTrue(FString::Printf(TEXT("the Error says \"%s\" (it says: %s)"), *Needle, *Quoted(E)), E.Contains(Needle, ESearchCase::CaseSensitive));
        }
    }
    TestEqual(TEXT("...and NOT the Error for outputs that collide"), Collide.Lines.Num(), 0);
    // (The Error above was declared expected, and the framework hands such a line on demoted: what is
    // left here is anything else at Warning or Error.)
    const TArray<FString> Else = Loud.Lines.FilterByPredicate([](const FString& L) { return !L.Contains(NotHeldNameText); });
    TestEqual(FString::Printf(TEXT("the plugin logs nothing else at Warning or Error (got: %s)"), *Quoted(FString::Join(Else, TEXT(" | ")))),
        Else.Num(), 0);

    // The report: the runner written, the gate beside it unwritten — in both replies.
    for (const TCHAR* Method : { TEXT("start_recording"), TEXT("get_recording_status") })
    {
        const TSharedPtr<FJsonObject> Report = ActorNamesOf(FCString::Strcmp(Method, TEXT("start_recording")) == 0 ? Start : InvokeRpc(Api, TEXT("get_recording_status")));
        const TSharedPtr<FJsonObject> Entry = UnwrittenSharersOf(Report, TEXT("Gate"), Runner);
        TestTrue(FString::Printf(TEXT("%s: warnings.shared_with_unwritten has the runner beside the gate"), Method),
            Entry.IsValid() && CountOf(Entry, TEXT("other_count")) == 1 && OthersOf(Entry) == TArray<FString>{ Gate->GetPathName() });
        TestEqual(FString::Printf(TEXT("%s: nothing shared"), Method), CountOf(Report, TEXT("shared_count")), 0);
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldStart"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldArrivalTest,
    "RealisticSensors.ActorNames.SharedNotHeld.ArrivalUnderANotHeldName", TestFlags)

bool FRSActorNamesSharedNotHeldArrivalTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Gate = SpawnActor(Lv.World, TEXT("SA_PlacedGate"), TEXT("Gate"), { TEXT("RS_Name:Gate") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    FLineCapture NotHeld({ NotHeldNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldArrival")));
    TestEqual(TEXT("nothing held under the name: nothing said at the start"), NotHeld.Lines.Num(), 0);
    TestEqual(TEXT("...and nothing in the report"), CountOf(SessionReportOf(WS), TEXT("warning_count")), 0);

    // The held one arrives: a tracked actor is taken in one tick after its spawn.
    AActor* Runner = SpawnActor(Lv.World, TEXT("SA_RunnerGate"), TEXT("Runner"), { TEXT("RS_Track"), TEXT("RS_Name:Gate") });
    TestEqual(TEXT("not judged before its tags are read"), NotHeld.Lines.Num(), 0);
    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: the session took it in"), WS->GetTrackedActorCount(), 1);
    if (TestEqual(TEXT("ONE Error, at its arrival"), NotHeld.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...naming both (it says: %s)"), *Quoted(NotHeld.Lines[0])),
            NotHeld.Lines[0].Contains(Runner->GetPathName()) && NotHeld.Lines[0].Contains(Gate->GetPathName()));
    }
    TestTrue(TEXT("reported: the runner beside the unwritten gate"),
        OthersOf(UnwrittenSharersOf(SessionReportOf(WS), TEXT("Gate"), Runner)) == TArray<FString>{ Gate->GetPathName() });

    // A later tick says nothing more.
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("said once"), NotHeld.Lines.Num(), 1);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldArrival"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldFinalWriteTest,
    "RealisticSensors.ActorNames.SharedNotHeld.FinalWriteWhileDestroyedSaysNothing", TestFlags)

bool FRSActorNamesSharedNotHeldFinalWriteTest::RunTest(const FString& Parameters)
{
    // A host's sensors write its name in their final records, from its EndPlay — inside Destroy(),
    // where IsValid still holds. The ledger has it gone from that write, so it is no holder JOINING:
    // nothing is said beside it about a live actor that carries the name unwritten.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("SF_PlacedGate"), TEXT("Gate"), { TEXT("RS_Name:Gate") });
    AActor* Host = SpawnActor(Lv.World, TEXT("SF_HostGate"), TEXT("Host"), { TEXT("RS_Name:Gate") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    FLineCapture NotHeld({ NotHeldNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldFinalWrite")));
    UTestEndPlayNameWriter* Writer = NewObject<UTestEndPlayNameWriter>(Host);
    Writer->Write = FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, WS->GetCaptureDriver(), *WS);
    Host->AddInstanceComponent(Writer);
    Writer->RegisterComponent();
    if (!TestTrue(TEXT("precondition: the writer has begun play"), Writer->HasBegunPlay())) { return false; }
    const FString HostPath = Host->GetPathName();
    Host->Destroy();   // its EndPlay writes "Gate" under the running session

    const FRsNameLedgerObject* Written = WS->GetNameLedger().GetObjects().FindByPredicate(
        [&HostPath](const FRsNameLedgerObject& O) { return O.Path == HostPath; });
    TestTrue(TEXT("precondition: the final write is recorded, and gone from it"), Written && Written->GoneSeq != MAX_uint64);
    TestEqual(TEXT("nothing said beside an actor being destroyed"), NotHeld.Lines.Num(), 0);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("...nor a tick later"), NotHeld.Lines.Num(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldFinalWrite"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldPairTest,
    "RealisticSensors.ActorNames.SharedNotHeld.HeldPairIsUnchanged", TestFlags)

bool FRSActorNamesSharedNotHeldPairTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    // Two TRACKED actors under one name, and nothing else under it: the Error as it was, once.
    AActor* A = SpawnActor(Lv.World, TEXT("SP_PairA"), TEXT("PairA"), { TEXT("RS_Track"), TEXT("RS_Name:Pair") });
    AActor* B = SpawnActor(Lv.World, TEXT("SP_PairB"), TEXT("PairB"), { TEXT("RS_Track"), TEXT("RS_Name:Pair") });
    Lv.InitializeForPlay();

    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Collide({ SharedNameText });
    FLineCapture NotHeld({ NotHeldNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldPair")));
    if (TestEqual(TEXT("ONE Error: the outputs collide"), Collide.Lines.Num(), 1))
    {
        TestTrue(TEXT("...naming both"), Collide.Lines[0].Contains(A->GetPathName()) && Collide.Lines[0].Contains(B->GetPathName()));
    }
    TestEqual(TEXT("no not-held Warning"), NotHeld.Lines.Num(), 0);
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TArray<FString> Actors;
    TestTrue(TEXT("one shared name: the two, and no unwritten sharer"), CountOf(Report, TEXT("shared_count")) == 1
        && SharedOf(Report, TEXT("Pair"), &Actors).IsValid() && Actors.Num() == 2 && WarningCountOf(Report, TEXT("shared_with_unwritten")) == 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldPair"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldSpawnTest,
    "RealisticSensors.ActorNames.SharedNotHeld.SpawnTakesAHeldName", TestFlags)

bool FRSActorNamesSharedNotHeldSpawnTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Lead = SpawnActor(Lv.World, TEXT("SS_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    FLineCapture NotHeld({ NotHeldNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldSpawn")));
    TestEqual(TEXT("one holder: nothing to say"), NotHeld.Lines.Num(), 0);

    // Spawned mid-session, NOT tracked and hosting nothing, its tags set after Spawn Actor
    // returned: read by the session's spawn handler one tick later.
    AActor* Echo = SpawnActor(Lv.World, TEXT("SS_Echo"), TEXT("Echo"), { TEXT("RS_Name:Lead") });
    TestEqual(TEXT("not judged before its tags are read"), NotHeld.Lines.Num(), 0);
    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: it is not tracked"), WS->GetTrackedActorCount(), 1);
    if (TestEqual(TEXT("ONE Error, for the spawn"), NotHeld.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...the holder and the spawn (it says: %s)"), *Quoted(NotHeld.Lines[0])),
            NotHeld.Lines[0].Contains(Lead->GetPathName()) && NotHeld.Lines[0].Contains(Echo->GetPathName()));
    }
    TestTrue(TEXT("reported: the holder beside the unwritten spawn"),
        OthersOf(UnwrittenSharersOf(SessionReportOf(WS), TEXT("Lead"), Lead)) == TArray<FString>{ Echo->GetPathName() });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("said once"), NotHeld.Lines.Num(), 1);

    // The handlers go with the session — the spawn handler, the level handlers — and so does the index.
    TestTrue(TEXT("precondition: the session's handlers are registered while it runs"), WS->HasSessionNameHandlers() && WS->GetNameIndexEntryCount() > 0);
    WS->StopRecording();
    TestFalse(TEXT("no handler is left registered after the stop"), WS->HasSessionNameHandlers());
    TestEqual(TEXT("...and the index is empty"), WS->GetNameIndexEntryCount(), 0);
    SpawnActor(Lv.World, TEXT("SS_AfterStop"), TEXT("AfterStop"), { TEXT("RS_Name:Lead") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("nothing after the stop"), NotHeld.Lines.Num(), 1);
    DeleteSession(TEXT("ActorNames_NotHeldSpawn"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldDestroyedTest,
    "RealisticSensors.ActorNames.SharedNotHeld.DestroyedOtherIsNotReported", TestFlags)

bool FRSActorNamesSharedNotHeldDestroyedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    // A placed actor nothing exports, in the index from the session's start...
    AActor* Ghost = SpawnActor(Lv.World, TEXT("SD_Ghost"), TEXT("Ghost"), { TEXT("RS_Name:Ghost") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    FLineCapture Said({ NotHeldNameText, SharedNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldDestroyed")));
    // ...destroyed before an actor the session holds arrives under its name.
    TestTrue(TEXT("the ghost is destroyed"), Lv.World->DestroyActor(Ghost));
    SpawnActor(Lv.World, TEXT("SD_Heir"), TEXT("Heir"), { TEXT("RS_Track"), TEXT("RS_Name:Ghost") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: the heir is tracked"), WS->GetTrackedActorCount(), 1);
    TestEqual(FString::Printf(TEXT("nothing is said of the destroyed one (got: %s)"), *Quoted(FString::Join(Said.Lines, TEXT(" | ")))),
        Said.Lines.Num(), 0);
    TestEqual(TEXT("...and nothing in the report"), CountOf(SessionReportOf(WS), TEXT("warning_count")) + CountOf(SessionReportOf(WS), TEXT("shared_count")), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldDestroyed"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldRenamedTest,
    "RealisticSensors.ActorNames.SharedNotHeld.RenamedIntoAHeldName", TestFlags)

bool FRSActorNamesSharedNotHeldRenamedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Lead = SpawnActor(Lv.World, TEXT("SR_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    AActor* Other = SpawnActor(Lv.World, TEXT("SR_Other"), TEXT("Other"), { TEXT("RS_Name:Other") });
    Lv.InitializeForPlay();

    FLineCapture NotHeld({ NotHeldNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldRenamed")));
    TestEqual(TEXT("distinct names: nothing"), NotHeld.Lines.Num(), 0);

    // A tag edit the plugin is told of (set_actor_tags does this) takes the held name.
    Other->Tags = { FName(TEXT("RS_Name:Lead")) };
    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    WS->NotifyActorMutated(Other);
    if (TestEqual(TEXT("ONE Error, at the edit"), NotHeld.Lines.Num(), 1))
    {
        TestTrue(TEXT("...naming both"), NotHeld.Lines[0].Contains(Lead->GetPathName()) && NotHeld.Lines[0].Contains(Other->GetPathName()));
    }
    WS->NotifyActorMutated(Other);
    TestEqual(TEXT("told again: said once"), NotHeld.Lines.Num(), 1);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldRenamed"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldMovesTest,
    "RealisticSensors.ActorNames.SharedNotHeld.NotHeldThatComesToHoldMoves", TestFlags)

bool FRSActorNamesSharedNotHeldMovesTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Lead = SpawnActor(Lv.World, TEXT("SM_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    AActor* Twin = SpawnActor(Lv.World, TEXT("SM_Twin"), TEXT("Twin"), { TEXT("RS_Name:Lead") });
    Lv.InitializeForPlay();

    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture NotHeld({ NotHeldNameText });
    FLineCapture Collide({ SharedNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldMoves")));
    TestTrue(TEXT("precondition: one holder, the twin not written"), NotHeld.Lines.Num() == 1
        && OthersOf(UnwrittenSharersOf(SessionReportOf(WS), TEXT("Lead"), Lead)) == TArray<FString>{ Twin->GetPathName() });

    // The twin is given RS_Track: the session tracks it, and now its records collide.
    Twin->Tags.Add(FName(TEXT("RS_Track")));
    WS->NotifyActorMutated(Twin);
    TestEqual(TEXT("precondition: both tracked"), WS->GetTrackedActorCount(), 2);
    TestEqual(TEXT("the collision is said"), Collide.Lines.Num(), 1);
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TArray<FString> Actors;
    TestTrue(TEXT("...and the twin moved to the written ones: shared, no unwritten sharer left"),
        SharedOf(Report, TEXT("Lead"), &Actors).IsValid() && Actors.Contains(Lead->GetPathName()) && Actors.Contains(Twin->GetPathName())
        && WarningCountOf(Report, TEXT("shared_with_unwritten")) == 0);
    TestEqual(TEXT("no second not-held Warning"), NotHeld.Lines.Num(), 1);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldMoves"));
    return true;
}

namespace
{
    /** IndexBuildCost's body at NumActors actors (one in five tagged) and a NumLevelActors level added
     *  mid-session: the index covers every live actor and the session runs, at any size; the costs
     *  are logged. OutBuildMs: the index build's wall time. */
    bool RunSharedNotHeldIndexCost(FAutomationTestBase& Test, int32 NumActors, int32 NumLevelActors, const TCHAR* LogTag,
                                   double& OutBuildMs)
    {
        // What the session start pays for the index on a big level: ONE walk, per actor a read of its
        // tags and two inserts. NumActors plain actors, one in five tagged; the number is logged.
        FGameLevel Lv;
        USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { Test.AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        WS->Sinks = { FName(RS::FileSinkName) };
        TArray<AActor*> Spawned;
        Spawned.Reserve(NumActors);
        for (int32 i = 0; i < NumActors; ++i)
        {
            FActorSpawnParameters SP;
            SP.Name = FName(*FString::Printf(TEXT("Cost_%05d"), i));
            AActor* A = Lv.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, SP);
            if (i % 5 == 0) { A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:Unit_%05d"), i))); }
            Spawned.Add(A);
        }
        Lv.InitializeForPlay();
        int32 InWorld = 0;
        for (TActorIterator<AActor> It(Lv.World); It; ++It) { ++InWorld; }

        FActorExportNameIndex Index;
        const double T0 = FPlatformTime::Seconds();
        Index.Build(Lv.World);
        const double BuildMs = (FPlatformTime::Seconds() - T0) * 1000.0;
        Test.TestEqual(TEXT("every live actor of the world is indexed"), Index.Num(), InWorld);
        Test.TestTrue(TEXT("precondition: the spawned actors are in the world"), InWorld >= NumActors);

        // What the session spawn handler adds per spawn: one Add (a read of its tags, two inserts); a
        // spawn costs two of these (the handler's, and the judgement's a tick later).
        FActorExportNameIndex Fresh;
        const double T1 = FPlatformTime::Seconds();
        for (AActor* A : Spawned) { Fresh.Add(A); }
        const double AddUs = (FPlatformTime::Seconds() - T1) * 1e6 / NumActors;

        // ...and the whole session start on that level, the index included.
        const double T2 = FPlatformTime::Seconds();
        Test.TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldCost")));
        const double StartMs = (FPlatformTime::Seconds() - T2) * 1000.0;

        // ...and a level of NumLevelActors actors added during the session (the engine's delegate, broadcast:
        // the fixture streams no level), on the game thread: per actor a destroy subscription and the
        // judgement of an arrival.
        FGameLevel Streamed;
        for (int32 i = 0; i < NumLevelActors; ++i)
        {
            FActorSpawnParameters SP;
            SP.Name = FName(*FString::Printf(TEXT("Streamed_%05d"), i));
            AActor* A = Streamed.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, SP);
            if (i % 5 == 0) { A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:Streamed_%05d"), i))); }
        }
        const double T3 = FPlatformTime::Seconds();
        FWorldDelegates::LevelAddedToWorld.Broadcast(Streamed.World->PersistentLevel, Lv.World);
        const double LevelUs = (FPlatformTime::Seconds() - T3) * 1e6 / Streamed.World->PersistentLevel->Actors.Num();
        FWorldDelegates::LevelRemovedFromWorld.Broadcast(Streamed.World->PersistentLevel, Lv.World);
        WS->StopRecording();
        DeleteSession(TEXT("ActorNames_NotHeldCost"));

        UE_LOG(LogRealisticSensors, Display,
            TEXT("[%s] index of %d actors built in %.2f ms; one Add (half of a spawn's index work) %.2f us; "
                 "StartRecording on that level %.2f ms; a level added during the session %.2f us per actor"),
            LogTag, InWorld, BuildMs, AddUs, StartMs, LevelUs);
        OutBuildMs = BuildMs;
        return true;
    }
}

// NOTE: these need two game worlds alive at once — a second world's level is what they index — so
// whatever another plugin logs when a second world is created is logged here too
// (FRSJudgesOwnLogLinesTest).
// The cost runs outside the fast lane, under RSPerf (-ExecCmds="Automation RunTests RSPerf;Quit"):
// RunTests matches its filter anywhere in a path, so a "RealisticSensors" path would run there.
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldCostTest, FRSJudgesOwnLogLinesTest,
    "RSPerf.ActorNames.SharedNotHeld.IndexBuildCost", TestFlags)

bool FRSActorNamesSharedNotHeldCostTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    double BuildMs = 0.0;
    if (!RunSharedNotHeldIndexCost(*this, /*NumActors*/ 10000, /*NumLevelActors*/ 2000,
                                   TEXT("SharedNotHeld.IndexBuildCost"), BuildMs)) { return false; }
    // A generous bound, so the test cannot flake on a loaded machine: it is there to catch a walk
    // that became quadratic, not to time the machine.
    TestTrue(FString::Printf(TEXT("the index of 10,000+ actors builds in under 500 ms (%.2f ms)"), BuildMs), BuildMs < 500.0);
    return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldIndexTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.ActorNames.SharedNotHeld.IndexCoversEveryActor", TestFlags)

bool FRSActorNamesSharedNotHeldIndexTest::RunTest(const FString& Parameters)
{
    // The cost benchmark's behaviour at a fast-lane size (RSPerf.ActorNames.SharedNotHeld.IndexBuildCost).
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    double BuildMs = 0.0;
    return RunSharedNotHeldIndexCost(*this, /*NumActors*/ 100, /*NumLevelActors*/ 20,
                                     TEXT("SharedNotHeld.IndexCoversEveryActor"), BuildMs);
}

// ----------------------------------------------------------------------------
// Fix round 2026-10-14: what the play world can name is left to the end only where the end sees
// it; levels streamed in; destroyed actors leave the index; the not-held Warning's cap
// ----------------------------------------------------------------------------

// NOTE: it needs two game worlds alive at once — a second world's level is what it indexes — so
// whatever another plugin logs when a second world is created is logged here too
// (FRSJudgesOwnLogLinesTest).
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldStreamedTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.ActorNames.SharedNotHeld.StreamedLevel", TestFlags)

bool FRSActorNamesSharedNotHeldStreamedTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    // A level added to the world during a session (a streaming sublevel, a World Partition cell)
    // brings LOADED actors: no spawn is broadcast for them. The session indexes and judges them on
    // FWorldDelegates::LevelAddedToWorld, and drops them on LevelRemovedFromWorld.
    // NOTE: no fixture here streams a level into a game world (UWorld::AddToWorld needs a saved map);
    // the test broadcasts the engine's delegates with the persistent level of a second world, whose
    // actors this world's session has never indexed (the DEBT at HandleLevelAddedForNames).
    FGameLevel Lv;
    FGameLevel Other;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Lead = SpawnActor(Lv.World, TEXT("SL_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    Lv.InitializeForPlay();
    AActor* Loaded = SpawnActor(Other.World, TEXT("SL_Loaded"), TEXT("Loaded"), { TEXT("RS_Name:Lead") });

    FLineCapture NotHeld({ NotHeldNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldStreamed")));
    TestEqual(TEXT("nothing at the start: the level is not in the world"), NotHeld.Lines.Num(), 0);
    const int32 Before = WS->GetNameIndexEntryCount();

    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
    if (TestEqual(TEXT("the level's actor is judged as the level arrives: ONE Warning"), NotHeld.Lines.Num(), 1))
    {
        TestTrue(TEXT("...naming both"), NotHeld.Lines[0].Contains(Lead->GetPathName()) && NotHeld.Lines[0].Contains(Loaded->GetPathName()));
    }
    TestTrue(TEXT("...and indexed"), WS->GetNameIndexEntryCount() > Before);
    // A level added to ANOTHER world: nothing — with an actor not said yet, so that a handler that
    // did not filter by world would say it.
    AActor* Second = SpawnActor(Other.World, TEXT("SL_Second"), TEXT("Second"), { TEXT("RS_Name:Lead") });
    FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Other.World);
    TestEqual(TEXT("a level added to ANOTHER world is not this session's"), NotHeld.Lines.Num(), 1);
    TestFalse(TEXT("...its new actor is not said"), FString::Join(NotHeld.Lines, TEXT(" ")).Contains(Second->GetPathName()));

    FWorldDelegates::LevelRemovedFromWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
    TestEqual(TEXT("the removed level's actors leave the index"), WS->GetNameIndexEntryCount(), Before);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldStreamed"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldBoundedTest,
    "RealisticSensors.ActorNames.SharedNotHeld.DestroyedActorsLeaveTheIndex", TestFlags)

bool FRSActorNamesSharedNotHeldBoundedTest::RunTest(const FString& Parameters)
{
    // The index does not grow with what spawns and is destroyed during a session.
    constexpr int32 N = 50;
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("SB_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldBounded")));
    const int32 Before = WS->GetNameIndexEntryCount();
    TArray<AActor*> Spawned;
    for (int32 i = 0; i < N; ++i)
    {
        Spawned.Add(SpawnActor(Lv.World, *FString::Printf(TEXT("SB_Unit_%02d"), i), nullptr, { *FString::Printf(TEXT("RS_Name:Unit_%02d"), i) }));
    }
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("the spawns are indexed, once each"), WS->GetNameIndexEntryCount(), Before + N);
    for (AActor* A : Spawned) { Lv.World->DestroyActor(A); }
    TestEqual(TEXT("destroyed, they leave it: the size is back where it was"), WS->GetNameIndexEntryCount(), Before);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldBounded"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldCapTest,
    "RealisticSensors.ActorNames.SharedNotHeld.WarningsAreCapped", TestFlags)

bool FRSActorNamesSharedNotHeldCapTest::RunTest(const FString& Parameters)
{
    // The not-held case is a WARNING with its own cap: 16, then one line; the list has every name.
    constexpr int32 Cap = USensorWorldSubsystem::MaxNotHeldNameWarningsLogged;
    constexpr int32 Pairs = Cap + 4;
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    for (int32 i = 0; i < Pairs; ++i)
    {
        const FString Tag = FString::Printf(TEXT("RS_Name:Pair_%02d"), i);
        SpawnActor(Lv.World, *FString::Printf(TEXT("SC_Held_%02d"), i), nullptr, { TEXT("RS_Track"), *Tag });
        SpawnActor(Lv.World, *FString::Printf(TEXT("SC_Free_%02d"), i), nullptr, { *Tag });
    }
    Lv.InitializeForPlay();
    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, Cap);
    AddExpectedMessagePlain(NotHeldCapText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture NotHeld({ NotHeldNameText });
    FLineCapture CapLine({ NotHeldCapText });
    FLineCapture Collide({ SharedNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldCap")));
    TestEqual(TEXT("16 Warnings"), NotHeld.Lines.Num(), Cap);
    TestEqual(TEXT("then ONE line"), CapLine.Lines.Num(), 1);
    TestEqual(TEXT("no collision Error"), Collide.Lines.Num(), 0);
    TestEqual(TEXT("the report counts every one"), WarningCountOf(SessionReportOf(WS), TEXT("shared_with_unwritten")), Pairs);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldCap"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldHeldElsewhereTest,
    "RealisticSensors.ActorNames.SharedNotHeld.HeldUnderAnotherNameIsNotSaidAsNotHeld", TestFlags)

bool FRSActorNamesSharedNotHeldHeldElsewhereTest::RunTest(const FString& Parameters)
{
    // An actor a running session holds under ANOTHER name (a tag edit renamed it: its records keep
    // the held name, S9) is not a "not held" carrier of its new name — neither as it is renamed nor
    // when a held actor arrives under that name later.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Alpha = SpawnActor(Lv.World, TEXT("SH_Alpha"), TEXT("Alpha"), { TEXT("RS_Track"), TEXT("RS_Name:Alpha") });
    AActor* Beta = SpawnActor(Lv.World, TEXT("SH_Beta"), TEXT("Beta"), { TEXT("RS_Track"), TEXT("RS_Name:Beta") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    FLineCapture NotHeld({ NotHeldNameText });
    FLineCapture Collide({ SharedNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldElsewhere")));
    Beta->Tags = { FName(TEXT("RS_Track")), FName(TEXT("RS_Name:Alpha")) };
    WS->NotifyActorMutated(Beta);
    TestEqual(TEXT("renamed while held under 'Beta': not said as not held"), NotHeld.Lines.Num(), 0);
    // A held actor arrives under 'Alpha': the collision with Alpha is said, without Beta as a not-held carrier.
    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    AActor* Gamma = SpawnActor(Lv.World, TEXT("SH_Gamma"), TEXT("Gamma"), { TEXT("RS_Track"), TEXT("RS_Name:Alpha") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    if (TestEqual(TEXT("ONE collision Error for Gamma's arrival"), Collide.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...naming Alpha and Gamma, and not Beta (it says: %s)"), *Quoted(Collide.Lines[0])),
            Collide.Lines[0].Contains(Alpha->GetPathName()) && Collide.Lines[0].Contains(Gamma->GetPathName())
            && !Collide.Lines[0].Contains(Beta->GetPathName()));
    }
    TArray<FString> Actors;
    TestTrue(TEXT("...and the report's shared entry is the two, not Beta"), SharedOf(SessionReportOf(WS), TEXT("Alpha"), &Actors).IsValid()
        && Actors.Num() == 2 && !Actors.Contains(Beta->GetPathName()));
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldElsewhere"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedNotHeldSeverityTest,
    "RealisticSensors.ActorNames.SharedNotHeld.IsAWarningNotAnError", TestFlags)

bool FRSActorNamesSharedNotHeldSeverityTest::RunTest(const FString& Parameters)
{
    // Owner's decision 2026-10-14: a name shared with an actor no running session writes leaves the
    // data correct, so it is a WARNING; two written actors whose outputs collide are the ledger's
    // clash Error. NOT
    // declared as expected here: the framework hands an expected line on demoted, and an Error it
    // did not expect fails the test by itself.
    struct FVerbosityCapture : public FOutputDevice
    {
        FVerbosityCapture() { GLog->AddOutputDevice(this); }
        virtual ~FVerbosityCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName&) override
        {
            if (FCString::Strstr(V, NotHeldNameText)) { FScopeLock Guard(&Lock); Seen.Add(static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask)); }
        }
        FCriticalSection Lock;
        TArray<ELogVerbosity::Type> Seen;
    };
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("SV_Held"), TEXT("Held"), { TEXT("RS_Track"), TEXT("RS_Name:Sev") });
    SpawnActor(Lv.World, TEXT("SV_Free"), TEXT("Free"), { TEXT("RS_Name:Sev") });
    Lv.InitializeForPlay();
    FVerbosityCapture Capture;
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NotHeldSeverity")));
    TestTrue(TEXT("said ONCE, as a Warning"), Capture.Seen.Num() == 1 && Capture.Seen[0] == ELogVerbosity::Warning);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NotHeldSeverity"));
    return true;
}

// NOTE: it needs two game worlds alive at once — a second world's level is what it indexes — so
// whatever another plugin logs when a second world is created is logged here too
// (FRSJudgesOwnLogLinesTest).
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSActorNamesStreamedSubscriptionsTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.ActorNames.SharedNotHeld.StreamedLevelSubscriptions", TestFlags)

bool FRSActorNamesStreamedSubscriptionsTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    // The name index watches a streamed level's actors with a subscription of its OWN: no lifecycle
    // dispatch (OnActorRemoved to every sensor of the world's list) is bound on them, as on no actor
    // before its destroy (ArmActorDestroyDispatch binds it then), and the index's set goes back to where
    // it was when the level leaves.
    FGameLevel Lv;
    FGameLevel Other;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("SS2_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    AActor* SensorHost = SpawnActor(Lv.World, TEXT("SS2_Host"), TEXT("Host"), { TEXT("RS_Name:Host") });
    UTestSensor* Watcher = AddTestSensor(SensorHost, TEXT("Watcher"), ESensorControlMode::Manual);
    WS->JoinWorldSensors(TScriptInterface<ISensorInterface>(Watcher));
    Lv.InitializeForPlay();
    AActor* Loaded = SpawnActor(Other.World, TEXT("SS2_Loaded"), TEXT("Loaded"), { TEXT("RS_Name:Lone") });
    AActor* Gone = SpawnActor(Other.World, TEXT("SS2_Gone"), TEXT("Gone"), { TEXT("RS_Name:Gone") });

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_StreamedSubs")));
    const int32 Own = WS->GetNameIndexDestroySubscriptionCount();
    const int32 Entries = WS->GetNameIndexEntryCount();
    const auto LifecycleBound = [WS](const AActor* A) { return A->OnDestroyed.Contains(WS, FName(TEXT("HandleActorDestroyed"))); };
    FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
    TestFalse(TEXT("added: no lifecycle dispatch is bound on the level's actor"), LifecycleBound(Loaded));
    TestTrue(TEXT("...the index watches the level's actors itself"), WS->GetNameIndexDestroySubscriptionCount() > Own);
    FWorldDelegates::LevelRemovedFromWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
    TestEqual(TEXT("removed: the index's set is back where it was"), WS->GetNameIndexDestroySubscriptionCount(), Own);
    TestFalse(TEXT("...and still no lifecycle dispatch bound on it"), LifecycleBound(Loaded));

    // Added again, and one of its actors destroyed by ITS world (the fixture's level belongs to the other world;
    // a real streamed level's OwningWorld is this one): only the index's own subscription sees it, so the index
    // forgets it, and no sensor of this world's list is told.
    FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
    Watcher->RemovedActors.Reset();
    const int32 WithLevel = WS->GetNameIndexEntryCount();
    TestTrue(TEXT("precondition: the level's actors are indexed"), WithLevel > Entries);
    TestTrue(TEXT("the level's actor is destroyed"), Other.World->DestroyActor(Gone));
    TestFalse(TEXT("no OnActorRemoved to a sensor of the world's list"), Watcher->RemovedActors.Contains(Gone));
    TestEqual(TEXT("...and the index forgot it"), WS->GetNameIndexEntryCount(), WithLevel - 1);
    TestTrue(TEXT("precondition: the other actor is still there"), IsValid(Loaded));
    WS->StopRecording();
    TestEqual(TEXT("the stop unsubscribes everything the index watched"), WS->GetNameIndexDestroySubscriptionCount(), 0);
    DeleteSession(TEXT("ActorNames_StreamedSubs"));
    return true;
}

// NOTE: it needs two game worlds alive at once — a second world's level is what it indexes — so
// whatever another plugin logs when a second world is created is logged here too
// (FRSJudgesOwnLogLinesTest).
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSActorNamesLevelBackTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.ActorNames.SharedNotHeld.LevelBackIsNotSaidAgain", TestFlags)

bool FRSActorNamesLevelBackTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    // A level hidden and shown again within a session: its actor is said once and counted once.
    FGameLevel Lv;
    FGameLevel Other;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("LB_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    Lv.InitializeForPlay();
    AActor* Loaded = SpawnActor(Other.World, TEXT("LB_Loaded"), TEXT("Loaded"), { TEXT("RS_Name:Lead") });
    FLineCapture NotHeld({ NotHeldNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LevelBack")));
    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 0; i < 3; ++i)
    {
        FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
        FWorldDelegates::LevelRemovedFromWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
    }
    TestEqual(TEXT("added and removed three times: said ONCE"), NotHeld.Lines.Num(), 1);
    TestEqual(TEXT("...and marked once"), WS->GetNotHeldSaidMarkCount(), 1);
    TestTrue(TEXT("precondition: the level's actor is still there"), IsValid(Loaded));
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_LevelBack"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesRenamedDestroyedTest,
    "RealisticSensors.ActorNames.SharedNotHeld.RenamedThenDestroyedLeavesNoMark", TestFlags)

bool FRSActorNamesRenamedDestroyedTest::RunTest(const FString& Parameters)
{
    // An actor said under one name, renamed, then destroyed: no mark is left under the OLD name.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("RD_Lead"), TEXT("Lead"), { TEXT("RS_Track"), TEXT("RS_Name:Lead") });
    AActor* Free = SpawnActor(Lv.World, TEXT("RD_Free"), TEXT("Free"), { TEXT("RS_Name:Lead") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_RenamedDestroyed")));
    TestEqual(TEXT("precondition: said, one mark"), WS->GetNotHeldSaidMarkCount(), 1);
    Free->Tags = { FName(TEXT("RS_Name:Elsewhere")) };
    WS->NotifyActorMutated(Free);
    TestTrue(TEXT("the actor is destroyed"), Lv.World->DestroyActor(Free));
    TestEqual(TEXT("no mark is left, under the old name or any"), WS->GetNotHeldSaidMarkCount(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_RenamedDestroyed"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesNotHeldBesideCollisionTest,
    "RealisticSensors.ActorNames.SharedNotHeld.NotHeldArrivalBesideACollisionIsAWarning", TestFlags)

bool FRSActorNamesNotHeldBesideCollisionTest::RunTest(const FString& Parameters)
{
    // Two held actors collide (one Error at the start). A NOT-held actor arriving under that name
    // later is the not-held Warning — not the collision Error said again.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("BC_A"), TEXT("A"), { TEXT("RS_Track"), TEXT("RS_Name:Pair") });
    SpawnActor(Lv.World, TEXT("BC_B"), TEXT("B"), { TEXT("RS_Track"), TEXT("RS_Name:Pair") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Collide({ SharedNameText });
    FLineCapture NotHeld({ TEXT("whose name it does not write") });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_BesideCollision")));
    TestEqual(TEXT("precondition: the collision is said once"), Collide.Lines.Num(), 1);
    AActor* Echo = SpawnActor(Lv.World, TEXT("BC_Echo"), TEXT("Echo"), { TEXT("RS_Name:Pair") });
    AddExpectedMessagePlain(TEXT("whose name it does not write"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("the arrival: no second collision Error"), Collide.Lines.Num(), 1);
    if (TestEqual(TEXT("...ONE not-held Warning"), NotHeld.Lines.Num(), 1))
    {
        const FString& W = NotHeld.Lines[0];
        TestTrue(TEXT("...naming the arrival"), W.Contains(Echo->GetPathName()));
        // With two holders the data under the name is NOT correct: the text leaves that to the
        // collision Error and says what the arrival adds.
        TestTrue(FString::Printf(TEXT("...the holders' collision is the Error's (it says: %s)"), *Quoted(W)),
            W.Contains(TEXT("whose records collide where two of them are written in one namespace"))
            && W.Contains(TEXT("add only to the by-name lookups' ambiguity")));
        TestFalse(FString::Printf(TEXT("...and it does not call the data correct (it says: %s)"), *Quoted(W)), W.Contains(TEXT("the data is correct")));
    }
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TArray<FString> Actors;
    TestTrue(TEXT("reported: the two shared, the arrival unwritten beside them"), SharedOf(Report, TEXT("Pair"), &Actors).IsValid() && Actors.Num() == 2
        && WarningCountOf(Report, TEXT("shared_with_unwritten")) == 2);   // one per written actor, each beside the arrival
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_BesideCollision"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesNotHeldArrivalCapTest,
    "RealisticSensors.ActorNames.SharedNotHeld.ArrivalsAreCapped", TestFlags)

bool FRSActorNamesNotHeldArrivalCapTest::RunTest(const FString& Parameters)
{
    // The not-held Warnings' cap on the ARRIVAL path: 16, then the one line, at the arrival.
    constexpr int32 Cap = USensorWorldSubsystem::MaxNotHeldNameWarningsLogged;
    constexpr int32 Pairs = Cap + 3;
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    for (int32 i = 0; i < Pairs; ++i)
    {
        SpawnActor(Lv.World, *FString::Printf(TEXT("AC_Held_%02d"), i), nullptr, { TEXT("RS_Track"), *FString::Printf(TEXT("RS_Name:Arr_%02d"), i) });
    }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    FLineCapture NotHeld({ NotHeldNameText });
    FLineCapture CapLine({ NotHeldCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ArrivalCap")));
    TestEqual(TEXT("nothing at the start"), NotHeld.Lines.Num(), 0);
    for (int32 i = 0; i < Pairs; ++i)
    {
        SpawnActor(Lv.World, *FString::Printf(TEXT("AC_Free_%02d"), i), nullptr, { *FString::Printf(TEXT("RS_Name:Arr_%02d"), i) });
    }
    AddExpectedMessagePlain(NotHeldNameText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, Cap);
    AddExpectedMessagePlain(NotHeldCapText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("16 Warnings at the arrivals"), NotHeld.Lines.Num(), Cap);
    TestEqual(TEXT("then ONE line, said at the arrival"), CapLine.Lines.Num(), 1);
    TestEqual(TEXT("the report counts every one"), WarningCountOf(SessionReportOf(WS), TEXT("shared_with_unwritten")), Pairs);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ArrivalCap"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLatestListTest,
    "RealisticSensors.ActorNames.SharedNotHeld.LatestIsOnTheArrivalsList", TestFlags)

bool FRSActorNamesLatestListTest::RunTest(const FString& Parameters)
{
    // "(the latest: ...)" goes on the list the arrival is in. Seventeen holders (one past the
    // listed 16) and a NOT-held arrival: the holders' list ends "and 1 more" with no latest; the
    // not-held list names the arrival.
    constexpr int32 Holders = FRsNameReport::MaxActorsListed + 1;
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    for (int32 i = 0; i < Holders; ++i)
    {
        SpawnActor(Lv.World, *FString::Printf(TEXT("LL_Held_%02d"), i), nullptr, { TEXT("RS_Track"), TEXT("RS_Name:Crowd") });
    }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LatestList")));
    FLineCapture NotHeld({ TEXT("whose name it does not write") });
    AActor* Echo = SpawnActor(Lv.World, TEXT("LL_Echo"), TEXT("Echo"), { TEXT("RS_Name:Crowd") });
    AddExpectedMessagePlain(TEXT("whose name it does not write"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    if (TestEqual(TEXT("ONE not-held Warning"), NotHeld.Lines.Num(), 1))
    {
        const FString& W = NotHeld.Lines[0];
        TestTrue(FString::Printf(TEXT("...the holders' list is cut (it says: %s)"), *Quoted(W)), W.Contains(TEXT("and 1 more")));
        TestFalse(FString::Printf(TEXT("...with no '(the latest: ...)' on it: the arrival is not a holder (it says: %s)"), *Quoted(W)),
            W.Contains(TEXT("(the latest:")));
        TestTrue(TEXT("...and the arrival is in the not-held list"), W.Contains(Echo->GetPathName()));
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_LatestList"));
    return true;
}

// NOTE: it needs two game worlds alive at once — a second world's level is what it indexes — so
// whatever another plugin logs when a second world is created is logged here too
// (FRSJudgesOwnLogLinesTest).
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSActorNamesLevelBeforeSessionTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.ActorNames.SharedNotHeld.LevelLoadedBeforeTheSessionLeavesTheIndex", TestFlags)

bool FRSActorNamesLevelBeforeSessionTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    // A level added after the subsystem began and before the session (a World Partition cell, a
    // sublevel): no lifecycle dispatch is bound on its actors (none is, before a destroy). The session's
    // walk indexes them and watches them itself, so one destroyed mid-session leaves the index.
    // NOTE: the fixture adds a second world's persistent level to this world's level list
    // (UWorld::AddLevel) — no fixture streams a level in — and takes it out before teardown. The
    // level's OwningWorld stays the other world, so its DestroyActor is the other world's: only the
    // index's own subscription sees it here.
    FGameLevel Lv;
    FGameLevel Other;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    AActor* Loaded = SpawnActor(Other.World, TEXT("LS_Loaded"), TEXT("Loaded"), { TEXT("RS_Name:LoadedEarly") });
    ULevel* Level = Other.World->PersistentLevel;
    Lv.World->AddLevel(Level);
    bool bInWorld = false;
    for (TActorIterator<AActor> It(Lv.World); It; ++It) { bInWorld |= (*It == Loaded); }
    if (!TestTrue(TEXT("precondition: this world's iterator sees the added level's actor"), bInWorld))
    {
        Lv.World->RemoveLevel(Level);
        return false;
    }
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LevelBefore")));
    TestFalse(TEXT("the start binds no lifecycle dispatch on the added level's actor"),
        Loaded->OnDestroyed.Contains(WS, FName(TEXT("HandleActorDestroyed"))));
    TestTrue(TEXT("the index watches the added level's actors itself"), WS->GetNameIndexDestroySubscriptionCount() > 0);
    const int32 Before = WS->GetNameIndexEntryCount();
    TestTrue(TEXT("the actor is destroyed"), Other.World->DestroyActor(Loaded));
    TestEqual(TEXT("...and leaves the index"), WS->GetNameIndexEntryCount(), Before - 1);
    WS->StopRecording();
    Lv.World->RemoveLevel(Level);
    DeleteSession(TEXT("ActorNames_LevelBefore"));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
