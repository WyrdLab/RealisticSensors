// The world session's actor-name report (FRsNameReport): what the outputs wrote under no usable RS_Name.
// Purpose: RsActorNameTests.cpp.
//
//   Names.Report.* (ported from ActorNames.SessionList.*, whose lists the world's name ledger and
//   its report replaced — what the outputs WROTE, FRsNameReport `unnamed`):
//     .UnmarkedLevelReportsWithoutWarning   NO mark: unnamed actors written at the start and later
//                                         are in the report — and the log says nothing
//     .MarkedLevelReportsWhatItWarns        a marked level: the report has what the start's Warning
//                                         and an arrival's say, each once; one actor written twice
//                                         is one entry
//     .NamedActorIsNotUnnamed               a usable RS_Name, carried or given before the actor is
//                                         read, is not unnamed
//     .PlacedActorIsUnnamedAsPlaced         an untagged PLACED actor written: `spawned` false, no
//                                         reason; a named one and one nothing writes are not there
//     .PlacedRefusedAndMultiAreUnnamed      placed actors with a refused tag and with two tags, with
//                                         those problems; one written after the start is not said
//     .ChildOfPlacedParentIsUnnamedWithItsReason
//                                         the child actor of a placed parent: placed, with the
//                                         audit's child-actor reason — in the report, a reply and
//                                         the report handed off at the world's end
//     .UnnamedListIsCappedCountIsNot        more than 64: 64 entries, unnamed_count of all
//     .RefusedWorldSegmentationSensorWritesNothing
//                                         a World segmentation sensor refused for the session writes
//                                         nothing: its actors are not in the report
//     .WrittenFirstByAnotherOwnerIsOneRow   an actor a Manual sensor writes first, then a world-session
//                                         sensor: one entry
//     .WrittenActorIsUnnamedWhateverItsTagsSay
//                                         an actor an output writes is in the report though the
//                                         audit's `exported` scope does not see it
//     .WorldLabelPrefixOfItsOwn             a world's own label prefix (RS ADR-0051): its actors are
//                                         in the report, placed and created at runtime
//     .SpawnedListIsCappedCountIsNot        more than 64: 64 entries, the count of all — and the
//                                         Warnings' own cap (16) stops neither
//     .KeptAfterStopFromTheNextStart        the report of the last session's begin after the stop,
//                                         untouched by a refused start; the next start reports
//                                         from its own begin
//     .AuditOnlyRowIsUnnamedWhenWritten     an actor the start's Warning names and nothing writes is
//                                         not in the report; written later, it is — with no
//                                         second Warning
//     .RepliesCarryIt                       start_recording, get_recording_status and stop_recording
//                                         carry `actor_names`, before, during and after
//     .SegmentationRegisteredActorIsUnnamed an unnamed labelled actor a segmentation sensor writes:
//                                         at the start, mid-session, and at the next start
//     .SensorHostIsUnnamed                  an unnamed World sensor's host created at runtime
//     .TrackerWrittenAtStartIsUnnamed       an unnamed property tracker written at the start; not
//                                         one excluded from capture
//     .NameRemovedMidSessionIsUnnamed       a tracked actor whose RS_Name is taken away mid-session
//                                         is said at the edit and unnamed from the next capture; one
//                                         renamed to another usable name is not; one named again
//                                         stays unnamed and is `renamed`; a placed one is not said
//     .SegmentationOnlyNameRemovedIsWrittenByTheNextSession
//                                         an actor only a segmentation sensor writes keeps its old
//                                         name in this session's instance map; the next start writes
//                                         its internal name
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Names.Report.UnmarkedLevelReportsWithoutWarning+RealisticSensors.Names.Report.MarkedLevelReportsWhatItWarns+RealisticSensors.Names.Report.NamedActorIsNotUnnamed+RealisticSensors.Names.Report.PlacedActorIsUnnamedAsPlaced+RealisticSensors.Names.Report.PlacedRefusedAndMultiAreUnnamed+RealisticSensors.Names.Report.ChildOfPlacedParentIsUnnamedWithItsReason+RealisticSensors.Names.Report.UnnamedListIsCappedCountIsNot+RealisticSensors.Names.Report.WrittenActorIsUnnamedWhateverItsTagsSay+RealisticSensors.Names.Report.WorldLabelPrefixOfItsOwn+RealisticSensors.Names.Report.RefusedWorldSegmentationSensorWritesNothing+RealisticSensors.Names.Report.WrittenFirstByAnotherOwnerIsOneRow+RealisticSensors.Names.Report.SpawnedListIsCappedCountIsNot+RealisticSensors.Names.Report.KeptAfterStopFromTheNextStart+RealisticSensors.Names.Report.AuditOnlyRowIsUnnamedWhenWritten+RealisticSensors.Names.Report.RepliesCarryIt+RealisticSensors.Names.Report.SegmentationRegisteredActorIsUnnamed+RealisticSensors.Names.Report.SensorHostIsUnnamed+RealisticSensors.Names.Report.TrackerWrittenAtStartIsUnnamed+RealisticSensors.Names.Report.NameRemovedMidSessionIsUnnamed+RealisticSensors.Names.Report.SegmentationOnlyNameRemovedIsWrittenByTheNextSession; Quit"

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
    /** One `unnamed` entry of an actor-name report (FRsNameReport). */
    struct FUnnamedRow
    {
        FString Name;
        FString Actor;
        FString Problems;
        FString Reason;
        bool bSpawned = false;
    };

    /** A report's `unnamed` entries, in its order: those created at runtime when bSpawned, the
     *  others (placed) otherwise. False-free: an entry that does not read is skipped. */
    TArray<FUnnamedRow> UnnamedRowsOf(const TSharedPtr<FJsonObject>& Report, bool bSpawned)
    {
        TArray<FUnnamedRow> Out;
        const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
        if (!Report.IsValid() || !Report->TryGetArrayField(TEXT("unnamed"), Entries)) { return Out; }
        for (const TSharedPtr<FJsonValue>& V : *Entries)
        {
            const TSharedPtr<FJsonObject> E = V->AsObject();
            FUnnamedRow Row;
            if (E.IsValid() && E->TryGetStringField(TEXT("name"), Row.Name) && E->TryGetStringField(TEXT("actor"), Row.Actor)
                && E->TryGetStringField(TEXT("problems"), Row.Problems) && E->TryGetStringField(TEXT("reason"), Row.Reason)
                && E->TryGetBoolField(TEXT("spawned"), Row.bSpawned) && Row.bSpawned == bSpawned)
            {
                Out.Add(MoveTemp(Row));
            }
        }
        return Out;
    }

    /** The session's report (SessionReportOf), its unnamed actors created at runtime / placed. */
    TArray<FUnnamedRow> SpawnedRowsOf(const USensorWorldSubsystem* WS) { return UnnamedRowsOf(SessionReportOf(WS), true); }
    TArray<FUnnamedRow> PlacedRowsOf(const USensorWorldSubsystem* WS) { return UnnamedRowsOf(SessionReportOf(WS), false); }

    /** Rows as "Name(problems)|Name(problems)", in order. */
    FString ListedOf(const TArray<FUnnamedRow>& Rows)
    {
        TArray<FString> Parts;
        for (const FUnnamedRow& Row : Rows) { Parts.Add(FString::Printf(TEXT("%s(%s)"), *Row.Name, *Row.Problems)); }
        return FString::Join(Parts, TEXT("|"));
    }

    TSharedPtr<FUnnamedRow> RowFor(const TArray<FUnnamedRow>& Rows, const AActor* Actor)
    {
        const FString Path = Actor->GetPathName();
        const FUnnamedRow* Row = Rows.FindByPredicate([&Path](const FUnnamedRow& R) { return R.Actor.Equals(Path, ESearchCase::CaseSensitive); });
        return Row ? MakeShared<FUnnamedRow>(*Row) : TSharedPtr<FUnnamedRow>();
    }

    /** The session report's unnamed entry for Actor among those created at runtime / placed; null when none. */
    TSharedPtr<FUnnamedRow> ListedEntryOf(const USensorWorldSubsystem* WS, const AActor* Actor) { return RowFor(SpawnedRowsOf(WS), Actor); }
    TSharedPtr<FUnnamedRow> PlacedEntryOf(const USensorWorldSubsystem* WS, const AActor* Actor) { return RowFor(PlacedRowsOf(WS), Actor); }

    /** A recording reply's `actor_names` unnamed entries: those created at runtime (Out; OutCount their
     *  number) and the placed ones (OutPlaced, OutPlacedCount). False when the reply has no report. */
    bool ReadUnnamedFields(const TSharedPtr<FJsonObject>& Reply, int32& OutCount, TArray<FUnnamedRow>& Out,
        int32* OutPlacedCount = nullptr, TArray<FUnnamedRow>* OutPlaced = nullptr)
    {
        const TSharedPtr<FJsonObject> Report = ActorNamesOf(Reply);
        if (!Report.IsValid() || CountOf(Report, TEXT("unnamed_count")) < 0) { return false; }
        Out = UnnamedRowsOf(Report, /*bSpawned*/ true);
        OutCount = Out.Num();
        TArray<FUnnamedRow> Placed = UnnamedRowsOf(Report, /*bSpawned*/ false);
        if (OutPlacedCount) { *OutPlacedCount = Placed.Num(); }
        if (OutPlaced) { *OutPlaced = MoveTemp(Placed); }
        return true;
    }
}

// ----------------------------------------------------------------------------
// Unnamed actors created at runtime, judged from the world's ledger: on any level, marked or not
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedUnmarkedTest,
    "RealisticSensors.Names.Report.UnmarkedLevelReportsWithoutWarning", TestFlags)

bool FRSNamesReportPortedUnmarkedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // A level that declared NOTHING: no mark. One placed actor, named.
    SpawnActor(Lv.World, TEXT("U_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    // Created at runtime BEFORE the session, exported, and nobody named it.
    AActor* Early = SpawnActor(Lv.World, TEXT("U_Early"), TEXT("Early"), { TEXT("RS_Track") });
    if (!TestTrue(TEXT("precondition: it is what a marked level would be told about"), IsUnnamedSpawnedExport(Early))) { return false; }

    FLineCapture Said({ MarkedLevelText, NotAuditedText, LateUnnamedText, LateCapText });
    FLoudCapture Loud;
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListUnmarked")));
    TestEqual(TEXT("precondition: the session tracks both"), WS->GetTrackedActorCount(), 2);

    // The one that exists as the session starts is in the session's list — though this level's
    // log says nothing of it.
    TestEqual(TEXT("the actor created before the start is counted"), SpawnedRowsOf(WS).Num(), 1);
    if (TestEqual(TEXT("...and listed"), SpawnedRowsOf(WS).Num(), 1))
    {
        const FUnnamedRow Entry = SpawnedRowsOf(WS)[0];
        TestEqualSensitive(TEXT("...by the name it is exported under"), Entry.Name, FString(TEXT("U_Early")));
        TestEqualSensitive(TEXT("...its path"), Entry.Actor, Early->GetPathName());
        TestEqualSensitive(TEXT("...and what is wrong with its tags"), Entry.Problems, FString(TEXT("untagged")));
    }

    // Another arrives later: listed as the session takes it in, one tick after its spawn.
    AActor* Late = SpawnActor(Lv.World, TEXT("U_Late"), TEXT("Late"), { TEXT("RS_Track") });
    TestEqual(TEXT("not listed before the session reads its tags"), SpawnedRowsOf(WS).Num(), 1);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: the session took it in"), WS->GetTrackedActorCount(), 3);
    TestEqual(TEXT("the late arrival is counted too"), SpawnedRowsOf(WS).Num(), 2);
    TestEqualSensitive(TEXT("both are listed, in the order the session met them"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("U_Early(untagged)|U_Late(untagged)")));
    const TSharedPtr<FUnnamedRow> LateEntry = ListedEntryOf(WS, Late);
    TestTrue(TEXT("...the late one by its path"), LateEntry && LateEntry->Name.Equals(TEXT("U_Late"), ESearchCase::CaseSensitive));

    // The LOG of an unmarked level does not change: nothing about either, at any verbosity that
    // a run fails on.
    TestEqual(FString::Printf(TEXT("no Warning about a marked level or an arrival (got: %s)"), *Quoted(FString::Join(Said.Lines, TEXT(" | ")))), Said.Lines.Num(), 0);
    TestEqual(FString::Printf(TEXT("the plugin logs no Warning and no Error at all (got: %s)"), *Quoted(FString::Join(Loud.Lines, TEXT(" | ")))), Loud.Lines.Num(), 0);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListUnmarked"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedMarkedTest,
    "RealisticSensors.Names.Report.MarkedLevelReportsWhatItWarns", TestFlags)

bool FRSNamesReportPortedMarkedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("M_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    // Created at runtime before the session: untagged, a refused tag, two tags — and one named.
    SpawnActor(Lv.World, TEXT("M_Early"), TEXT("Early"), { TEXT("RS_Track") });
    SpawnActor(Lv.World, TEXT("M_Bad"),   TEXT("Bad"),   { TEXT("RS_Track"), TEXT("RS_Name=bad name") });
    SpawnActor(Lv.World, TEXT("M_Multi"), TEXT("Multi"), { TEXT("RS_Track"), TEXT("RS_Name=Multi"), TEXT("RS_Name=Multi2") });
    SpawnActor(Lv.World, TEXT("M_Named"), TEXT("Named"), { TEXT("RS_Track"), TEXT("RS_Name:Scout") });

    // The recorder's own report of the refused name, once (it tracks the actor).
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Start({ MarkedLevelText, NotAuditedText });
    FLineCapture Late({ LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListMarked")));
    TestEqual(TEXT("precondition: every exported one is tracked"), WS->GetTrackedActorCount(), 5);

    // The Warnings are as before: the start's ONE Warning names the three, none one by one.
    TestTrue(FString::Printf(TEXT("the start's Warning names the three (it says: %s)"), *Quoted(FString::Join(Start.Lines, TEXT(" | ")))),
        Start.Lines.Num() == 1
        && Start.Lines[0].Contains(TEXT("created at runtime 3: 'M_Early' (untagged), 'M_Bad' (refused), 'Multi' (multi)"), ESearchCase::CaseSensitive));
    TestEqual(TEXT("...and none of them one by one"), Late.Lines.Num(), 0);
    // ...and the list has exactly what the Warning names, each once, with its name and problem.
    // NOTE: the same three, not the same order: the audit's Warning walks load order, the session
    // list the order the session met them, which is name order (Utilities/RsActorOrder.h).
    TestEqual(TEXT("the three are counted"), SpawnedRowsOf(WS).Num(), 3);
    TestEqualSensitive(TEXT("...and listed, each under the name it is exported under"), ListedOf(SpawnedRowsOf(WS)),
        FString(TEXT("M_Bad(refused)|M_Early(untagged)|Multi(multi)")));

    // A late arrival: ONE Warning as before, and one more entry.
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    AActor* Drone = SpawnActor(Lv.World, TEXT("M_Late"), TEXT("Late"), { TEXT("RS_Track") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("the late arrival gets its ONE Warning"), Late.Lines.Num(), 1);
    TestEqual(TEXT("...and is counted"), SpawnedRowsOf(WS).Num(), 4);
    TestTrue(TEXT("...and listed by its path"), ListedEntryOf(WS, Drone) != nullptr);

    // Once each, however often the session judges the actor again. NotifyActorMutated is a
    // call that DOES reach the list: it judges an actor the session holds again (as after
    // set_actor_tags), and the list's own set is what stops a second entry.
    WS->NotifyActorMutated(Drone);
    TestEqual(TEXT("judged again: not counted twice"), SpawnedRowsOf(WS).Num(), 4);
    TestEqual(TEXT("...and not said twice"), Late.Lines.Num(), 1);

    // An actor the session takes in TWICE — a property tracker (a key of `properties`) that is
    // also tracked (an actor's name, one tick later) — is one entry and one Warning.
    APropertyTrackerActor* Tracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("M_Tracker"), TEXT("Tracker"), { TEXT("RS_Track") });
    TestEqual(TEXT("a property tracker created at runtime is counted as it registers"), SpawnedRowsOf(WS).Num(), 5);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    if (!TestTrue(TEXT("precondition: one tick later it is a tracked actor too"), WS->GetTrackedActorCount() == 7)) { return false; }
    TestEqual(TEXT("...and its second arrival is not counted"), SpawnedRowsOf(WS).Num(), 5);
    TestEqual(TEXT("...or said"), Late.Lines.Num(), 2);
    TestEqualSensitive(TEXT("the list, in the order the session met them"), ListedOf(SpawnedRowsOf(WS)),
        FString(TEXT("M_Bad(refused)|M_Early(untagged)|Multi(multi)|M_Late(untagged)|M_Tracker(untagged)")));
    TestTrue(TEXT("...the tracker by its path"), ListedEntryOf(WS, Tracker) != nullptr);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListMarked"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedNamedTest,
    "RealisticSensors.Names.Report.NamedActorIsNotUnnamed", TestFlags)

bool FRSNamesReportPortedNamedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    // Created at runtime before the session, with a usable name of its own.
    SpawnActor(Lv.World, TEXT("NL_Tagged"), TEXT("Tagged"), { TEXT("RS_Track"), TEXT("RS_Name:Scout") });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListNamed")));
    FString Error;

    // Named with Set RS Name right after Spawn Actor, before the session reads it one tick later.
    AActor* AfterSpawn = SpawnActor(Lv.World, TEXT("NL_AfterSpawn"), TEXT("AfterSpawn"), { TEXT("RS_Track") });
    if (!TestTrue(TEXT("precondition: unnamed as it is, it is what the session would list"), IsUnnamedSpawnedExport(AfterSpawn))) { return false; }
    TestTrue(FString::Printf(TEXT("named right after its spawn (error: %s)"), *Error), SetName(AfterSpawn, TEXT("Rover"), Error));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);

    // Named between a deferred spawn and FinishSpawning — a World sensor's host, whose sensor
    // joins the session as the actor begins play.
    ATestSensorHost* Host = Lv.World->SpawnActorDeferred<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the deferred spawn gave a sensor host"), Host)) { return false; }
    TestTrue(FString::Printf(TEXT("a sensor's host named before FinishSpawning (error: %s)"), *Error), SetName(Host, TEXT("Carrier"), Error));
    Host->FinishSpawning(FTransform::Identity);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);

    TestTrue(TEXT("precondition: the session took all three in, under their names"),
        WS->GetTrackedActorCount() == 2 && Host->Cam->IsInitialized()
        && HeldUnderAnother(WS, AfterSpawn, TEXT("Other")) && !HeldUnderAnother(WS, AfterSpawn, TEXT("Rover"))
        && HeldUnderAnother(WS, Host, TEXT("Other")) && !HeldUnderAnother(WS, Host, TEXT("Carrier")));
    TestEqual(TEXT("none of the named ones is counted"), SpawnedRowsOf(WS).Num(), 0);
    TestEqual(FString::Printf(TEXT("...or listed (got: %s)"), *ListedOf(SpawnedRowsOf(WS))), SpawnedRowsOf(WS).Num(), 0);

    // What makes that silence mean something: the list is being kept — an unnamed one is listed.
    SpawnActor(Lv.World, TEXT("NL_Bare"), TEXT("Bare"), { TEXT("RS_Track") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqualSensitive(TEXT("an unnamed arrival of the same session is listed, and it alone"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("NL_Bare(untagged)")));

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListNamed"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedPlacedTest,
    "RealisticSensors.Names.Report.PlacedActorIsUnnamedAsPlaced", TestFlags)

bool FRSNamesReportPortedPlacedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // A level that declared NOTHING: no mark. Two PLACED tracked actors: one untagged, one named.
    AActor* Placed = SpawnActor(Lv.World, TEXT("PL_Added"), TEXT("Front Gate"), { TEXT("RS_Track") });
    AActor* Named  = SpawnActor(Lv.World, TEXT("PL_Named"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    // Created at runtime: one tracked and untagged (the other list's), one the session never takes in.
    AActor* Spawned = SpawnActor(Lv.World, TEXT("PL_Drone"), TEXT("Drone"), { TEXT("RS_Track") });
    AActor* Scenery = SpawnActor(Lv.World, TEXT("PL_Scenery"), TEXT("Scenery"));

    if (!TestTrue(TEXT("precondition: two placed (one unnamed, one named), two created at runtime, the scenery exported by nothing"),
            !FRsActorNames::IsSpawnedAtRuntime(Placed) && FRsActorNames::JudgeActor(Placed).IsUnnamed()
            && !FRsActorNames::IsSpawnedAtRuntime(Named) && !FRsActorNames::JudgeActor(Named).IsUnnamed()
            && FRsActorNames::IsSpawnedAtRuntime(Spawned) && FRsActorNames::IsSpawnedAtRuntime(Scenery)
            && !FRsNameRegistry::MightAnyWrite(Scenery, FRsWorldSensors())))
    {
        return false;
    }

    FLineCapture Said({ MarkedLevelText, NotAuditedText, LateUnnamedText, LateCapText });
    FLoudCapture Loud;
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListPlaced")));
    TestEqual(TEXT("precondition: the session tracks the three tagged ones"), WS->GetTrackedActorCount(), 3);

    // The placed, untagged actor the session writes is in the session's SECOND list: its name in
    // TrackedActors is an internal one, whoever made the actor.
    TestEqual(TEXT("the placed untagged actor is counted, in the placed list"), PlacedRowsOf(WS).Num(), 1);
    if (TestEqual(TEXT("...and listed there"), PlacedRowsOf(WS).Num(), 1))
    {
        const FUnnamedRow Entry = PlacedRowsOf(WS)[0];
        TestEqualSensitive(TEXT("...by the name it is exported under"), Entry.Name, FString(TEXT("PL_Added")));
        TestEqualSensitive(TEXT("...its path"), Entry.Actor, Placed->GetPathName());
        TestEqualSensitive(TEXT("...and what is wrong with its tags"), Entry.Problems, FString(TEXT("untagged")));
        TestEqualSensitive(TEXT("...with no reason: a saved tag can name it, so rs.ActorNames.Tag fixes it"), Entry.Reason, FString());
    }
    // ...and NOT in the list of actors created at runtime, whose fields keep their meaning.
    TestEqual(TEXT("the list of actors created at runtime counts its one"), SpawnedRowsOf(WS).Num(), 1);
    TestEqualSensitive(TEXT("...the one created at runtime, and not the placed one"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("PL_Drone(untagged)")));
    TestTrue(TEXT("each actor is in ONE list"), ListedEntryOf(WS, Spawned) && !ListedEntryOf(WS, Placed) && PlacedEntryOf(WS, Placed) && !PlacedEntryOf(WS, Spawned));
    // A placed actor that one usable tag names is in neither; nor is one the session does not hold.
    TestTrue(TEXT("a placed actor named by one usable tag is in neither list"), !PlacedEntryOf(WS, Named) && !ListedEntryOf(WS, Named));
    TestTrue(TEXT("an actor the session does not take in is in neither list"), !PlacedEntryOf(WS, Scenery) && !ListedEntryOf(WS, Scenery));

    // The LOG of an unmarked level does not change: no Warning for a placed actor, at any
    // verbosity that a run fails on. (A level whose names were never declared lists every placed
    // actor the session writes: that is what its list is.)
    TestEqual(FString::Printf(TEXT("no Warning about a marked level or an arrival (got: %s)"), *Quoted(FString::Join(Said.Lines, TEXT(" | ")))), Said.Lines.Num(), 0);
    TestEqual(FString::Printf(TEXT("the plugin logs no Warning and no Error at all (got: %s)"), *Quoted(FString::Join(Loud.Lines, TEXT(" | ")))), Loud.Lines.Num(), 0);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListPlaced"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedPlacedProblemsTest,
    "RealisticSensors.Names.Report.PlacedRefusedAndMultiAreUnnamed", TestFlags)

bool FRSNamesReportPortedPlacedProblemsTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // A MARKED level, so that the Warning's side is in play: placed and tracked, one whose tag the
    // plugin refuses and one with two tags; and one placed actor that nothing exports yet.
    SpawnActor(Lv.World, TEXT("PR_Refused"), TEXT("Romeo"), { TEXT("RS_Track"), TEXT("RS_Name=bad name") });
    SpawnActor(Lv.World, TEXT("PR_Multi"),   TEXT("Mike"),  { TEXT("RS_Track"), TEXT("RS_Name=Mike"), TEXT("RS_Name=Mike2") });
    AActor* Quiet = SpawnActor(Lv.World, TEXT("PR_Quiet"), TEXT("Quiet"));
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    // The recorder's own report of the refused name, once (it tracks the actor).
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Start({ MarkedLevelText, NotAuditedText });
    FLineCapture Late({ LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListPlacedProblems")));
    TestEqual(TEXT("precondition: the session tracks the two tagged ones"), WS->GetTrackedActorCount(), 2);
    TestTrue(FString::Printf(TEXT("precondition: the start's ONE Warning names both as placed actors (it says: %s)"), *Quoted(FString::Join(Start.Lines, TEXT(" | ")))),
        Start.Lines.Num() == 1 && Start.Lines[0].Contains(TEXT("refused 1: 'PR_Refused'"), ESearchCase::CaseSensitive)
        && Start.Lines[0].Contains(TEXT("multi 1: 'Mike'"), ESearchCase::CaseSensitive));

    // Both are in the placed list, each with ITS problem and under the name it is exported under:
    // the refused one under its internal name, the multi one under its first tag.
    TestEqual(TEXT("the two are counted, in the placed list"), PlacedRowsOf(WS).Num(), 2);
    TestEqualSensitive(TEXT("...and listed with their problems"), ListedOf(PlacedRowsOf(WS)), FString(TEXT("Mike(multi)|PR_Refused(refused)")));
    TestTrue(TEXT("...with no reason: a saved tag can name each"),
        PlacedRowsOf(WS).Num() == 2 && PlacedRowsOf(WS)[0].Reason.IsEmpty() && PlacedRowsOf(WS)[1].Reason.IsEmpty());
    TestEqual(TEXT("...and neither is in the list of actors created at runtime"), SpawnedRowsOf(WS).Num() + SpawnedRowsOf(WS).Num(), 0);

    // A placed actor the session takes in AFTER its start (it is given RS_Track mid-session, as
    // the set_actor_tags RPC does): listed — and NOT said. The log has no line for a placed actor
    // listed after the start: the list is where it is.
    Quiet->Tags.Add(FName(TEXT("RS_Track")));
    WS->NotifyActorMutated(Quiet);
    if (!TestTrue(TEXT("precondition: the session took it in as a new holder of its name"),
            WS->GetTrackedActorCount() == 3 && HeldUnderAnother(WS, Quiet, TEXT("Other"))))
    {
        return false;
    }
    TestEqual(TEXT("a placed actor taken in mid-session is counted"), PlacedRowsOf(WS).Num(), 3);
    const TSharedPtr<FUnnamedRow> QuietEntry = PlacedEntryOf(WS, Quiet);
    TestTrue(TEXT("...and listed, untagged, under its internal name"),
        QuietEntry && QuietEntry->Name.Equals(TEXT("PR_Quiet"), ESearchCase::CaseSensitive) && QuietEntry->Problems.Equals(TEXT("untagged"), ESearchCase::CaseSensitive));
    TestEqual(FString::Printf(TEXT("...and not said: no Warning for a placed arrival (got: %s)"), *Quoted(FString::Join(Late.Lines, TEXT(" | ")))), Late.Lines.Num(), 0);
    TestEqual(TEXT("...nor is the start's Warning repeated"), Start.Lines.Num(), 1);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListPlacedProblems"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedChildTest,
    "RealisticSensors.Names.Report.ChildOfPlacedParentIsUnnamedWithItsReason", TestFlags)

bool FRSNamesReportPortedChildTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    USensorApiSubsystem* Api = Lv.World->GetSubsystem<USensorApiSubsystem>();
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // The case the list is for. A PLACED, named parent whose component creates a child actor. In
    // the play world that child carries no RS_Name — whatever named it in the editor world (a tag
    // set by hand, the parent's Construction Script) is not here — and it is exported (tracked).
    // It reads as PLACED (the level holds it when it is initialized for play), so the list of
    // actors created at runtime never had it. The fixture of ActorNames.SessionStart.RemedyPerProblem.
    ATestChildActorHost* Host = SpawnActor<ATestChildActorHost>(Lv.World, TEXT("CP_Host"), TEXT("Rig"), { TEXT("RS_Track"), TEXT("RS_Name:Rig") });
    Host->Payload->SetChildActorClass(AActor::StaticClass());
    if (!Host->Payload->GetChildActor()) { Host->Payload->CreateChildActor(); }
    AActor* Child = Host->Payload->GetChildActor();
    if (!TestNotNull(TEXT("the host has its child actor"), Child)) { return false; }
    Child->Tags.Add(FName(TEXT("RS_Track")));
    Lv.InitializeForPlay();
    if (!TestTrue(TEXT("precondition: the child is its parent's child actor, reads as placed, and no usable RS_Name names it"),
            Host->Payload->GetChildActor() == Child && Child->IsChildActor() && !FRsActorNames::IsSpawnedAtRuntime(Child)
            && FRsActorNames::JudgeActor(Child).IsUnnamed()))
    {
        return false;
    }
    // What the audit says of it: the reason the entry must carry.
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), /*bRestamp*/ false);
    const FRsActorNameRow* Row = RowOf(Audit, Child);
    if (!TestTrue(TEXT("precondition: the audit calls it unnameable, with a reason"), Row && Row->bUnnameable && !Row->UnnameableReason.IsEmpty())) { return false; }

    // An UNMARKED level: nothing in the log says any of this.
    FLoudCapture Loud;
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListChild")));
    TestEqual(TEXT("precondition: the session tracks the parent and the child"), WS->GetTrackedActorCount(), 2);

    TestEqual(TEXT("the child actor of a placed parent is counted, in the placed list"), PlacedRowsOf(WS).Num(), 1);
    const TSharedPtr<FUnnamedRow> Entry = PlacedEntryOf(WS, Child);
    if (TestTrue(TEXT("...and in the report, as placed"), Entry.IsValid()))
    {
        TestEqualSensitive(TEXT("...under its internal name"), Entry->Name, Child->GetName());
        TestEqualSensitive(TEXT("...untagged"), Entry->Problems, FString(TEXT("untagged")));
        TestTrue(FString::Printf(TEXT("...with the reason no saved tag can name it: the child-actor reason, which says where to name it (it says: %s)"), *Entry->Reason),
            !Entry->Reason.IsEmpty() && Entry->Reason.StartsWith(TEXT("a child actor"), ESearchCase::CaseSensitive)
            && Entry->Reason.Contains(TEXT("name it in the play world with Set RS Name"), ESearchCase::CaseSensitive));
        TestEqualSensitive(TEXT("...the audit's own reason for that actor"), Entry->Reason, Row->UnnameableReason);
    }
    TestTrue(TEXT("its named parent is in neither list"), !PlacedEntryOf(WS, Host) && !ListedEntryOf(WS, Host));
    TestEqual(TEXT("nothing is in the list of actors created at runtime"), SpawnedRowsOf(WS).Num() + SpawnedRowsOf(WS).Num(), 0);
    TestEqual(FString::Printf(TEXT("the plugin logs no Warning and no Error (got: %s)"), *Quoted(FString::Join(Loud.Lines, TEXT(" | ")))), Loud.Lines.Num(), 0);

    // The reason is on the wire, and in the report handed off when the world ends.
    {
        const TArray<FUnnamedRow> Placed = UnnamedRowsOf(ActorNamesOf(InvokeRpc(Api, TEXT("get_recording_status"))), /*bSpawned*/ false);
        TestTrue(FString::Printf(TEXT("get_recording_status: the placed entry with its reason (got: %s)"), *ListedOf(Placed)),
            Placed.Num() == 1 && Placed[0].Actor.Equals(Child->GetPathName(), ESearchCase::CaseSensitive)
            && Entry && Placed[0].Reason.Equals(Entry->Reason, ESearchCase::CaseSensitive) && !Placed[0].Reason.IsEmpty());
    }
    const FString Reason = Entry ? Entry->Reason : FString();
    WS->StopRecording();
    const int32 EndedBefore = FRsNameReports::GetWorldsEnded();
    static_cast<UWorldSubsystem*>(WS)->OnWorldEndPlay(*Lv.World);
    const TSharedPtr<FJsonObject> Ended = ParseJson(FRsNameReports::EndedSince(EndedBefore));
    const TArray<TSharedPtr<FJsonValue>>* Reports = nullptr;
    const TArray<FUnnamedRow> HandedOff = Ended.IsValid() && Ended->TryGetArrayField(TEXT("reports"), Reports) && Reports->Num() == 1
        ? UnnamedRowsOf((*Reports)[0]->AsObject(), /*bSpawned*/ false) : TArray<FUnnamedRow>();
    TestTrue(FString::Printf(TEXT("the report handed off at the world's end carries the placed entry and its reason (got: %s)"), *ListedOf(HandedOff)),
        HandedOff.Num() == 1 && !Reason.IsEmpty() && HandedOff[0].Reason.Equals(Reason, ESearchCase::CaseSensitive));

    DeleteSession(TEXT("ActorNames_ListChild"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedPlacedCapTest,
    "RealisticSensors.Names.Report.UnnamedListIsCappedCountIsNot", TestFlags)

bool FRSNamesReportPortedPlacedCapTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // An unmarked level that names nothing — what a level built by hand is: more placed, tracked,
    // untagged actors than the report names.
    constexpr int32 Listed = FRsNameReport::MaxListed;
    constexpr int32 Crowd = Listed + 5;
    for (int32 i = 0; i < Crowd; ++i)
    {
        SpawnActor(Lv.World, *FString::Printf(TEXT("PC_Unit%02d"), i), nullptr, { TEXT("RS_Track") });
    }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    // One created at runtime, written after them: counted, and past the cap of the ONE list.
    // NOTE: named to sort after PC_UnitNN: the session meets actors in name order (Utilities/RsActorOrder.h).
    SpawnActor(Lv.World, TEXT("PC_ZDrone"), nullptr, { TEXT("RS_Track") });

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListPlacedCap")));
    TestEqual(TEXT("precondition: the session tracks every one"), WS->GetTrackedActorCount(), Crowd + 1);

    // The count is of ALL of them; the entries stop at the cap, the first written kept.
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("unnamed_count is of every one, placed and created at runtime"), CountOf(Report, TEXT("unnamed_count")), Crowd + 1);
    const TArray<FUnnamedRow> List = PlacedRowsOf(WS);
    if (TestEqual(TEXT("the list stops at the cap"), List.Num(), Listed))
    {
        TestEqualSensitive(TEXT("...the first is the first written"), List[0].Name, FString(TEXT("PC_Unit00")));
        TestEqualSensitive(TEXT("...the last listed is the cap's"), List.Last().Name, FString::Printf(TEXT("PC_Unit%02d"), Listed - 1));
    }
    TestEqual(TEXT("the one created at runtime is counted and not named: past the cap"), SpawnedRowsOf(WS).Num(), 0);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListPlacedCap"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedHeldTest,
    "RealisticSensors.Names.Report.WrittenActorIsUnnamedWhateverItsTagsSay", TestFlags)

bool FRSNamesReportPortedHeldTest::RunTest(const FString& Parameters)
{
    // THE SCOPE RULE. An actor the session TAKES IN is exported by this session: the caller that
    // notes it knows its name is about to reach an output. The lists therefore do not ask the
    // audit's scope (FRsNameRegistry::MightAnyWrite — a reading of the actor's tags and
    // components made for a level BEFORE it plays). Two actors that scope does not see.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    AActor* PlacedPlain = SpawnActor(Lv.World, TEXT("HL_Placed"), TEXT("Placed"));
    // ...and, through a production path, a PLACED tracked actor whose RS_Track and RS_Name are
    // taken off in one tag edit: TrackedActors still writes it, and the audit's scope no longer
    // sees it.
    AActor* PlacedTracked = SpawnActor(Lv.World, TEXT("HL_PlacedTracked"), TEXT("PlacedTracked"), { TEXT("RS_Track"), TEXT("RS_Name:Keeper") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* SpawnedPlain = SpawnActor(Lv.World, TEXT("HL_Spawned"), TEXT("Spawned"));
    if (!TestTrue(TEXT("precondition: one placed, one created at runtime, and the audit's scope calls neither exported"),
            !FRsActorNames::IsSpawnedAtRuntime(PlacedPlain) && FRsActorNames::IsSpawnedAtRuntime(SpawnedPlain)
            && !FRsNameRegistry::MightAnyWrite(PlacedPlain, FRsWorldSensors()) && !FRsNameRegistry::MightAnyWrite(SpawnedPlain, FRsWorldSensors())))
    {
        return false;
    }

    FLoudCapture Loud;
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListHeld")));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    if (!TestTrue(TEXT("precondition: the session holds neither, and lists nothing"),
            !HeldUnderAnother(WS, PlacedPlain, TEXT("Other")) && !HeldUnderAnother(WS, SpawnedPlain, TEXT("Other"))
            && SpawnedRowsOf(WS).Num() + PlacedRowsOf(WS).Num() == 0))
    {
        return false;
    }

    // The session takes each in, as a sensor that registers an actor does.
    WriteAsTracked(WS, SpawnedPlain);
    WriteAsTracked(WS, PlacedPlain);
    if (!TestTrue(TEXT("precondition: the session holds both now, and the audit's scope still calls neither exported"),
            HeldUnderAnother(WS, PlacedPlain, TEXT("Other")) && HeldUnderAnother(WS, SpawnedPlain, TEXT("Other"))
            && !FRsNameRegistry::MightAnyWrite(PlacedPlain, FRsWorldSensors()) && !FRsNameRegistry::MightAnyWrite(SpawnedPlain, FRsWorldSensors())))
    {
        return false;
    }
    TestEqualSensitive(TEXT("held, created at runtime, unnamed: listed, though the audit's scope does not call it exported"),
        ListedOf(SpawnedRowsOf(WS)), FString(TEXT("HL_Spawned(untagged)")));
    TestEqual(TEXT("...and counted"), SpawnedRowsOf(WS).Num(), 1);
    TestEqualSensitive(TEXT("held, placed, unnamed: listed in the placed list, likewise"),
        ListedOf(PlacedRowsOf(WS)), FString(TEXT("HL_Placed(untagged)")));
    TestEqual(TEXT("...and counted"), PlacedRowsOf(WS).Num(), 1);
    TestEqual(FString::Printf(TEXT("an unmarked level: nothing is logged (got: %s)"), *Quoted(FString::Join(Loud.Lines, TEXT(" | ")))), Loud.Lines.Num(), 0);

    // Both tags taken off by a direct edit the recorder is then told of (NotifyActorMutated): the
    // route left for a held actor, which set_actor_tags refuses to rename (S9 of the name registry).
    PlacedTracked->Tags.Remove(FName(TEXT("RS_Track")));
    PlacedTracked->Tags.Remove(FName(TEXT("RS_Name:Keeper")));
    WS->NotifyActorMutated(PlacedTracked);
    int64 Frame = 0; TArray<FSensorCaptureReport> CaptureReport; bool bFlushed = false; double FlushMs = 0.0; FString CaptureError;
    TestTrue(TEXT("a capture ran: TrackedActors writes it under its internal name"), WS->CaptureManual(Frame, CaptureReport, bFlushed, FlushMs, CaptureError));
    if (TestTrue(TEXT("precondition: TrackedActors still writes it, and the audit's scope does not call it exported"),
            WS->GetTrackedActorCount() == 1 && !FRsNameRegistry::MightAnyWrite(PlacedTracked, FRsWorldSensors())))
    {
        TestTrue(TEXT("a placed tracked actor that lost RS_Track and RS_Name in one edit is unnamed, placed"),
            PlacedEntryOf(WS, PlacedTracked) != nullptr && PlacedRowsOf(WS).Num() == 2);
    }

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListHeld"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedSegPrefixTest,
    "RealisticSensors.Names.Report.WorldLabelPrefixOfItsOwn", TestFlags)

bool FRSNamesReportPortedSegPrefixTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // The fixture of Names.Report.SegmentationRegisteredActorIsUnnamed, in a world that labels by a tag prefix of ITS
    // OWN (RS ADR-0051: the prefix is the world's; until then it was a sensor's own, which is now refused unless it is
    // the world's). The audit reads the world's prefix, so it sees an actor labelled only by that prefix, alone and
    // in the `exported` scope.
    FString Why;
    if (!TestTrue(TEXT("precondition: the world labels by Lab_Seg="), WS->SetLabelDefinition(WS->GetLabelPalette(), TEXT("Lab_Seg="), Why)))
    {
        return false;
    }
    AActor* Host = SpawnActor(Lv.World, TEXT("LP_Host"), TEXT("SegHost"), { TEXT("RS_Name:SegHost") });
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Host);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->Config.bAutoTrackInstances = false;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Host->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
    // One PLACED and one created at runtime, each labelled by that prefix only, neither named.
    AStaticMeshActor* Placed = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("LP_Placed"), TEXT("Placed"), { TEXT("Lab_Seg=7") });
    Placed->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    Lv.InitializeForPlay();
    AStaticMeshActor* Early = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("LP_Early"), TEXT("Early"), { TEXT("Lab_Seg=7") });
    Early->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    if (!TestTrue(TEXT("precondition: before a sensor labels them MightAnyWrite, asked of the actor alone, sees both by the world's prefix"),
            FRsNameRegistry::MightAnyWrite(Placed, FRsWorldSensors()) && FRsNameRegistry::MightAnyWrite(Early, FRsWorldSensors())
            && !FRsActorNames::IsSpawnedAtRuntime(Placed) && FRsActorNames::IsSpawnedAtRuntime(Early)))
    {
        return false;
    }
    {
        const FRsActorNameAudit Scope = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestTrue(FString::Printf(TEXT("...while the audit's exported scope, beside that sensor, sees both (error: %s)"), *Scope.Error),
            Scope.Error.IsEmpty() && RowOf(Scope, Placed) && RowOf(Scope, Early));
    }

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListSegPrefix")));
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: the sensor registered both by the world's prefix, and neither is a tracked actor"),
            Registered.Contains(Placed) && Registered.Contains(Early) && WS->GetTrackedActorCount() == 0
            && HeldUnderAnother(WS, Placed, TEXT("Other")) && HeldUnderAnother(WS, Early, TEXT("Other"))))
    {
        return false;
    }
    // Both are in the instance map under their internal names, and each is in its list.
    TestEqualSensitive(TEXT("the one created at runtime is listed"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("LP_Early(untagged)")));
    TestEqualSensitive(TEXT("the placed one is listed, in the placed list"), ListedOf(PlacedRowsOf(WS)), FString(TEXT("LP_Placed(untagged)")));
    // The rule's own test is Names.Report.WrittenActorIsUnnamedWhateverItsTagsSay.
    TestTrue(TEXT("once the world has labelled its mesh, the audit's scope still sees a registered actor"),
        FRsNameRegistry::MightAnyWrite(Placed, FRsWorldSensors()) && FRsNameRegistry::MightAnyWrite(Early, FRsWorldSensors()));

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListSegPrefix"));
    return true;
}

// ----------------------------------------------------------------------------
// Who the world session WRITES: a segmentation sensor of another owner is not it
// ----------------------------------------------------------------------------

namespace
{
    /** A labelled (RS_Seg), untagged, movable mesh actor. */
    AStaticMeshActor* SpawnLabelled(UWorld* World, const TCHAR* Name)
    {
        AStaticMeshActor* A = SpawnActor<AStaticMeshActor>(World, Name, Name, { TEXT("RS_Seg=7") });
        A->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
        return A;
    }

    /** Is Actor in either of the world session's lists? */
    bool InEitherList(const USensorWorldSubsystem* WS, const AActor* Actor)
    {
        return ListedEntryOf(WS, Actor) != nullptr || PlacedEntryOf(WS, Actor) != nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedRefusedSegTest,
    "RealisticSensors.Names.Report.RefusedWorldSegmentationSensorWritesNothing", TestFlags)

bool FRSNamesReportPortedRefusedSegTest::RunTest(const FString& Parameters)
{
    // A World segmentation sensor the world session REFUSED (its folder is taken in this session)
    // is not recorded: its instance map is not this session's output. Initialized by an earlier
    // session, it keeps its registrations — and the session lists none of them, at its start or
    // when the sensor registers another actor mid-session.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    // Two hosts, each with a World sensor named "Seg": a test sensor (registered first, so it keeps
    // the folder) and the segmentation sensor.
    AActor* Holder = SpawnActor(Lv.World, TEXT("RS_HolderHost"), TEXT("Holder"), { TEXT("RS_Name:SegRig") });
    UTestSensor* HolderSensor = NewObject<UTestSensor>(Holder, FName(TEXT("Seg")));
    HolderSensor->GetCommonSettings().ControlMode = ESensorControlMode::World;
    HolderSensor->GetCommonSettings().bExportConfigMetadata = false;
    Holder->AddInstanceComponent(HolderSensor);
    HolderSensor->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(HolderSensor));
    AActor* SegHost = SpawnActor(Lv.World, TEXT("RS_SegHost"), TEXT("SegHost"), { TEXT("RS_Name:SegOther") });
    USemanticSegmentationSensor* Seg = MakeSegSensor(SegHost, ESensorControlMode::World);
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does: the world's sensor list (late-spawn rescans) AND the recorder
    AStaticMeshActor* Placed = SpawnLabelled(Lv.World, TEXT("RS_Placed"));
    Lv.InitializeForPlay();

    // Session 1: both sensors are the session's; the segmentation sensor's actor is listed.
    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("ActorNames_RefusedSeg")));
    if (!TestTrue(TEXT("precondition: session 1 holds the segmentation sensor, which registered the actor, and lists it"),
            WS->GetCaptureDriver().HoldsInRunningSession(Seg) && Seg->IsInitialized() && PlacedEntryOf(WS, Placed) != nullptr))
    {
        return false;
    }
    WS->StopRecording();

    // Session 2: the segmentation sensor's host takes the holder's name, so its folder is taken.
    SegHost->Tags.Remove(FName(TEXT("RS_Name:SegOther")));
    SegHost->Tags.Add(FName(TEXT("RS_Name:SegRig")));
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    // The refused sensor's host is not held, under the name of the host that is: the refusal says
    // so, and the not-held Warning is not said beside it.
    RealisticSensorsTests::FTextCapture NotHeldSaid(RealisticSensorsTests::NotHeldNameText());
    TestTrue(TEXT("session 2 started"), StartManual(WS, TEXT("ActorNames_RefusedSeg")));
    TestEqual(TEXT("no not-held Warning beside the refusal"), NotHeldSaid.Num(), 0);
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: session 2 refused the segmentation sensor, which is still initialized with the actor registered"),
            WS->FindSessionFolderRefusal(Seg) != nullptr && !WS->GetCaptureDriver().HoldsInRunningSession(Seg)
            && Seg->IsInitialized() && Registered.Contains(Placed)))
    {
        return false;
    }
    TestFalse(TEXT("a refused World segmentation sensor's standing registration is not listed"), InEitherList(WS, Placed));
    // Mid-session it registers a new actor (the late-spawn rescan reaches every sensor of the world's list).
    AStaticMeshActor* Late = SpawnLabelled(Lv.World, TEXT("RS_Late"));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    Registered.Reset();
    Seg->GetRegisteredActors(Registered);
    if (TestTrue(TEXT("precondition: the refused sensor registered the late actor"), Registered.Contains(Late)))
    {
        TestFalse(TEXT("...and the session does not list it"), InEitherList(WS, Late));
    }
    TestEqual(TEXT("session 2 lists nothing"), SpawnedRowsOf(WS).Num() + PlacedRowsOf(WS).Num(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_RefusedSeg"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedHeldFirstByAnotherTest,
    "RealisticSensors.Names.Report.WrittenFirstByAnotherOwnerIsOneRow", TestFlags)

bool FRSNamesReportPortedHeldFirstByAnotherTest::RunTest(const FString& Parameters)
{
    // One object, one row of the report, whoever writes it: an actor a Manual sensor writes first
    // (Manual sensors are judged now: its write is in the report of the session it falls in) and the
    // world session's own sensor writes afterwards is ONE unnamed entry, with both writers.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    // One host, two segmentation sensors: a Manual one, and a World one that joins mid-session.
    AActor* Host = SpawnActor(Lv.World, TEXT("HF_Host"), TEXT("Host"), { TEXT("RS_Name:TwoSegHost") });
    USemanticSegmentationSensor* Manual = MakeSegSensor(Host, ESensorControlMode::Manual, TEXT("ManualSeg"));
    Manual->GetCommonSettings().OutputPath = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
        TEXT("RealisticSensorsTests"), TEXT("ActorNames_HeldFirstOut"));
    WS->JoinWorldSensors(TScriptInterface<ISensorInterface>(Manual));
    USemanticSegmentationSensor* World = MakeSegSensor(Host, ESensorControlMode::World, TEXT("WorldSeg"));
    AStaticMeshActor* Placed = SpawnLabelled(Lv.World, TEXT("HF_Placed"));
    Lv.InitializeForPlay();

    TestTrue(TEXT("the world session started"), StartManual(WS, TEXT("ActorNames_HeldFirst")));
    // First the Manual sensor registers the untagged actor: written by it (a Manual write holds
    // nothing, S9), and in the report.
    ISensorInterface* ManualLife = Manual;
    ManualLife->InitializeSensor();
    TArray<AActor*> Registered;
    Manual->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: the Manual sensor registered it; no running session holds its name"),
            Registered.Contains(Placed) && !HeldUnderAnother(WS, Placed, TEXT("Other"))
            && !WS->GetCaptureDriver().HoldsInRunningSession(Manual)))
    {
        return false;
    }
    TestTrue(TEXT("written by a Manual sensor: in the report, as placed"), PlacedEntryOf(WS, Placed).IsValid());

    // Then a sensor OF THE WORLD SESSION registers it: it joins mid-session, is initialized, and
    // registers the same actor — now written by the world session, and already held.
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(World));
    Registered.Reset();
    World->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: the world session holds its own sensor, which registered the actor"),
            WS->GetCaptureDriver().HoldsInRunningSession(World) && World->IsInitialized() && Registered.Contains(Placed)))
    {
        return false;
    }
    const TSharedPtr<FUnnamedRow> Entry = PlacedEntryOf(WS, Placed);
    TestTrue(TEXT("written by the world session now too: still the one entry, as placed"),
        Entry && Entry->Name.Equals(TEXT("HF_Placed"), ESearchCase::CaseSensitive) && Entry->Problems.Equals(TEXT("untagged")));
    TestFalse(TEXT("...and not in the list of actors created at runtime"), ListedEntryOf(WS, Placed) != nullptr);
    // Registered again (a rescan of each sensor): still once.
    World->Rescan();
    Manual->Rescan();
    TestEqual(TEXT("...once, however often it is registered again"), PlacedRowsOf(WS).Num(), 1);

    WS->StopRecording();
    ManualLife->ShutdownSensor();
    DeleteSession(TEXT("ActorNames_HeldFirst"));
    IFileManager::Get().DeleteDirectory(*Manual->GetCommonSettings().OutputPath, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedCapTest,
    "RealisticSensors.Names.Report.SpawnedListIsCappedCountIsNot", TestFlags)

bool FRSNamesReportPortedCapTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // A MARKED level, so that the Warnings' cap (16) is in play too: it must not cap the list.
    SpawnActor(Lv.World, TEXT("LC_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    constexpr int32 Listed = FRsNameReport::MaxListed;
    constexpr int32 Warned = USensorWorldSubsystem::MaxUnnamedSpawnedWarningsLogged;
    constexpr int32 AtStart = 10;
    constexpr int32 Crowd = Listed + 5;
    static_assert(Listed == 64, "the wire form says 64 (Schema/rs_api.schema.json actor_names_report maxItems, render_api, rs_client, the docs): change them together");
    static_assert(Warned < Listed - AtStart, "the fixture needs the Warnings' cap passed before the list's");

    // A spawner that names nothing: some before the session, the rest during it.
    for (int32 i = 0; i < AtStart; ++i)
    {
        SpawnActor(Lv.World, *FString::Printf(TEXT("LC_Unit%02d"), i), nullptr, { TEXT("RS_Track") });
    }
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, Warned);
    AddExpectedMessagePlain(LateCapText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture One({ LateUnnamedText });
    FLineCapture CapLine({ LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListCap")));
    TestEqual(TEXT("the ones there at the start are counted"), SpawnedRowsOf(WS).Num(), AtStart);
    for (int32 i = AtStart; i < Crowd; ++i)
    {
        SpawnActor(Lv.World, *FString::Printf(TEXT("LC_Unit%02d"), i), nullptr, { TEXT("RS_Track") });
    }
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: the session took every one in"), WS->GetTrackedActorCount(), 1 + Crowd);

    // The count is of ALL of them; the entries stop at the cap, the first ones kept.
    TestEqual(TEXT("the count is of every one"), CountOf(SessionReportOf(WS), TEXT("unnamed_count")), Crowd);
    const TArray<FUnnamedRow> List = SpawnedRowsOf(WS);
    if (TestEqual(TEXT("the list stops at its cap"), List.Num(), Listed))
    {
        TestEqualSensitive(TEXT("...the first is the first the session met"), List[0].Name, FString(TEXT("LC_Unit00")));
        TestEqualSensitive(TEXT("...the last listed is the cap's"), List.Last().Name, FString::Printf(TEXT("LC_Unit%02d"), Listed - 1));
    }
    // The Warnings' cap is another, lower one — and passing it stopped neither the count nor the list.
    TestEqual(TEXT("the Warnings stopped at THEIR cap"), One.Lines.Num(), Warned);
    if (TestEqual(TEXT("...with the ONE line after them"), CapLine.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...which says where every one is (it says: %s)"), *Quoted(CapLine.Lines[0])),
            CapLine.Lines[0].Contains(TEXT("actor_names.unnamed_count")) && CapLine.Lines[0].Contains(TEXT("actor_names.unnamed"))
            && CapLine.Lines[0].Contains(TEXT("FRsNameReport")));
    }

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListCap"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedKeptTest,
    "RealisticSensors.Names.Report.KeptAfterStopFromTheNextStart", TestFlags)

bool FRSNamesReportPortedKeptTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    // Two PLACED, tracked, untagged actors: the placed list is kept and reset with the other one.
    AActor* Gate = SpawnActor(Lv.World, TEXT("KL_Gate"), TEXT("Gate"), { TEXT("RS_Track") });
    SpawnActor(Lv.World, TEXT("KL_Door"), TEXT("Door"), { TEXT("RS_Track") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* Early = SpawnActor(Lv.World, TEXT("KL_Early"), TEXT("Early"), { TEXT("RS_Track") });
    const FString BothPlaced = TEXT("KL_Door(untagged)|KL_Gate(untagged)");

    TestEqual(TEXT("before any session: nothing"), SpawnedRowsOf(WS).Num() + PlacedRowsOf(WS).Num(), 0);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListKept")));
    SpawnActor(Lv.World, TEXT("KL_Late"), TEXT("Late"), { TEXT("RS_Track") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    const FString Running = WS->GetCurrentSession().SessionId;
    const FString Both = TEXT("KL_Early(untagged)|KL_Late(untagged)");
    TestEqualSensitive(TEXT("precondition: the session listed both"), ListedOf(SpawnedRowsOf(WS)), Both);
    TestEqualSensitive(TEXT("precondition: and both placed ones, in the placed list"), ListedOf(PlacedRowsOf(WS)), BothPlaced);

    // A REFUSED start leaves the report of the running session untouched — as it leaves its
    // shared names (RealisticSensors.Names.Report.RefusedStartLeavesTheReportUntouched).
    AddExpectedMessagePlain(TEXT("StartRecording refused"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestFalse(TEXT("a start with a zero timestep is refused"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, 0.0f, TEXT("ActorNames_ListKept2"), TEXT("RealisticSensorsTests")));
    TestTrue(TEXT("the running session is untouched"), WS->IsRecording() && WS->GetCurrentSession().SessionId == Running);
    TestTrue(TEXT("...and so is its list"), SpawnedRowsOf(WS).Num() == 2 && ListedOf(SpawnedRowsOf(WS)) == Both);
    TestTrue(TEXT("...and its placed list"), PlacedRowsOf(WS).Num() == 2 && ListedOf(PlacedRowsOf(WS)) == BothPlaced);

    // KEPT after the stop: a caller that asks after stop_recording still gets it.
    WS->StopRecording();
    TestFalse(TEXT("the session stopped"), WS->IsRecording());
    TestEqual(TEXT("the count outlives the session"), SpawnedRowsOf(WS).Num(), 2);
    TestEqualSensitive(TEXT("...and so does the list"), ListedOf(SpawnedRowsOf(WS)), Both);
    TestEqual(TEXT("...and the placed count"), PlacedRowsOf(WS).Num(), 2);
    TestEqualSensitive(TEXT("...and the placed list"), ListedOf(PlacedRowsOf(WS)), BothPlaced);
    // With no session nothing is written: an arrival is the next start's to write.
    SpawnActor(Lv.World, TEXT("KL_Between"), TEXT("Between"), { TEXT("RS_Track") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("with no session running nothing is added"), SpawnedRowsOf(WS).Num(), 2);

    // CLEARED at the next start, and judged afresh: one that was named between the two sessions
    // is gone, one that arrived between them is there.
    FString Error;
    TestTrue(FString::Printf(TEXT("the first is named between two sessions (error: %s)"), *Error), SetName(Early, TEXT("Scout"), Error));
    TestTrue(FString::Printf(TEXT("...and so is one of the placed ones (error: %s)"), *Error), SetName(Gate, TEXT("Gate"), Error));
    TestTrue(TEXT("a second session started"), StartManual(WS, TEXT("ActorNames_ListKept")));
    TestEqual(TEXT("the next session counts again"), SpawnedRowsOf(WS).Num(), 2);
    TestEqualSensitive(TEXT("...its own list: the one still unnamed and the one that arrived between the sessions"),
        ListedOf(SpawnedRowsOf(WS)), FString(TEXT("KL_Late(untagged)|KL_Between(untagged)")));
    // The placed list started over too: the one named since is gone, the other is there ONCE.
    TestEqual(TEXT("the placed list is cleared and judged afresh: its count"), PlacedRowsOf(WS).Num(), 1);
    TestEqualSensitive(TEXT("...and its entries: the one still unnamed, once"), ListedOf(PlacedRowsOf(WS)), FString(TEXT("KL_Door(untagged)")));

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListKept"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedAuditOnlyTest,
    "RealisticSensors.Names.Report.AuditOnlyRowIsUnnamedWhenWritten", TestFlags)

bool FRSNamesReportPortedAuditOnlyTest::RunTest(const FString& Parameters)
{
    // Two sets, not one. The session-start Warning of a marked level names every in-scope actor
    // of the LEVEL; the list is what the SESSION holds. An actor in the first and not the second
    // must not be listed at the start, and must be listed — without a second Warning — if the
    // session takes it in later.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("AO_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    // Created at runtime before the session, untagged, and in the mark's scope only because a
    // segmentation sensor WOULD label it (RS_Seg) — there is none, so the session holds nothing
    // of it when it starts (the fixture of ActorNames.LateArrival.EachActorIsSaidOncePerSession).
    AActor* Labelled = SpawnActor(Lv.World, TEXT("AO_Labelled"), TEXT("Labelled"), { TEXT("RS_Seg=7") });
    Lv.BeginPlay();

    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Start({ MarkedLevelText, NotAuditedText });
    FLineCapture Late({ LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListAuditOnly")));
    if (!TestTrue(FString::Printf(TEXT("precondition: the start's Warning names it, and the session does not hold it (it says: %s)"),
                *Quoted(FString::Join(Start.Lines, TEXT(" | ")))),
            Start.Lines.Num() == 1 && Start.Lines[0].Contains(TEXT("created at runtime 1: 'AO_Labelled' (untagged)"), ESearchCase::CaseSensitive)
            && !HeldUnderAnother(WS, Labelled, TEXT("Other"))))
    {
        return false;
    }
    // Said, and NOT listed: nothing of this session carries its name.
    TestEqual(TEXT("an actor the session does not hold is not counted at the start"), SpawnedRowsOf(WS).Num(), 0);
    TestEqual(FString::Printf(TEXT("...or listed (got: %s)"), *ListedOf(SpawnedRowsOf(WS))), SpawnedRowsOf(WS).Num(), 0);

    // It is given RS_Track mid-session, as the set_actor_tags RPC does: the session takes it in
    // NOW — its name is in TrackedActors from the next capture on.
    Labelled->Tags.Add(FName(TEXT("RS_Track")));
    WS->NotifyActorMutated(Labelled);
    if (!TestTrue(TEXT("precondition: the session took it in as a new holder of its name"),
            WS->GetTrackedActorCount() == 2 && HeldUnderAnother(WS, Labelled, TEXT("Other"))))
    {
        return false;
    }
    TestEqual(TEXT("taken in: it is counted"), SpawnedRowsOf(WS).Num(), 1);
    TestEqualSensitive(TEXT("...and listed"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("AO_Labelled(untagged)")));
    TestTrue(TEXT("...by its path"), ListedEntryOf(WS, Labelled) != nullptr);
    TestEqual(FString::Printf(TEXT("...and NOT said a second time: the start's Warning named it (got: %s)"), *Quoted(FString::Join(Late.Lines, TEXT(" | ")))),
        Late.Lines.Num(), 0);
    TestEqual(TEXT("...nor is the start's Warning repeated"), Start.Lines.Num(), 1);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListAuditOnly"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedRepliesTest,
    "RealisticSensors.Names.Report.RepliesCarryIt", TestFlags)

bool FRSNamesReportPortedRepliesTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    USensorApiSubsystem* Api = Lv.World->GetSubsystem<USensorApiSubsystem>();
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    // PLACED, tracked and untagged: what the placed fields carry in every reply.
    AActor* Gate = SpawnActor(Lv.World, TEXT("RC_Gate"), TEXT("Gate"), { TEXT("RS_Track") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    DeleteSession(TEXT("ActorNames_ListReplies"));

    // Before any session: the report is there, and empty.
    {
        int32 Count = -1, PlacedCount = -1;
        TArray<FUnnamedRow> Wire, Placed;
        TestTrue(TEXT("get_recording_status with no session writes actor_names"), ReadUnnamedFields(InvokeRpc(Api, TEXT("get_recording_status")), Count, Wire, &PlacedCount, &Placed));
        TestTrue(TEXT("...0 and an empty list, twice"), Count == 0 && Wire.Num() == 0 && PlacedCount == 0 && Placed.Num() == 0);
    }

    AActor* Early = SpawnActor(Lv.World, TEXT("RC_Early"), TEXT("Early"), { TEXT("RS_Track") });
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("session_name"), TEXT("ActorNames_ListReplies"));
    P->SetStringField(TEXT("mode"), TEXT("Manual"));
    P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
    const TSharedPtr<FJsonObject> Start = InvokeRpc(Api, TEXT("start_recording"), P);
    if (!TestTrue(TEXT("the session started"), Start.IsValid() && WS->IsRecording())) { return false; }

    // start_recording: what the session holds as it starts.
    {
        int32 Count = -1, PlacedCount = -1;
        TArray<FUnnamedRow> Wire, Placed;
        if (TestTrue(TEXT("start_recording writes the spawned and the placed count and list"), ReadUnnamedFields(Start, Count, Wire, &PlacedCount, &Placed)))
        {
            TestEqual(TEXT("start_recording: the count"), Count, 1);
            TestTrue(FString::Printf(TEXT("start_recording: the entry — name, path, problems (got: %s)"), *ListedOf(Wire)),
                Wire.Num() == 1 && Wire[0].Name.Equals(TEXT("RC_Early"), ESearchCase::CaseSensitive)
                && Wire[0].Actor.Equals(Early->GetPathName(), ESearchCase::CaseSensitive)
                && Wire[0].Problems.Equals(TEXT("untagged"), ESearchCase::CaseSensitive));
            TestEqual(TEXT("start_recording: the placed count"), PlacedCount, 1);
            TestTrue(FString::Printf(TEXT("start_recording: the placed entry — name, path, problems, and an empty reason (got: %s)"), *ListedOf(Placed)),
                Placed.Num() == 1 && Placed[0].Name.Equals(TEXT("RC_Gate"), ESearchCase::CaseSensitive)
                && Placed[0].Actor.Equals(Gate->GetPathName(), ESearchCase::CaseSensitive)
                && Placed[0].Problems.Equals(TEXT("untagged"), ESearchCase::CaseSensitive) && Placed[0].Reason.IsEmpty());
        }
    }

    // get_recording_status: so far — an arrival after the start is in no start_recording reply.
    AActor* Late = SpawnActor(Lv.World, TEXT("RC_Late"), TEXT("Late"), { TEXT("RS_Track"), TEXT("RS_Name=Late"), TEXT("RS_Name=Later") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    {
        int32 Count = -1, PlacedCount = -1;
        TArray<FUnnamedRow> Wire, Placed;
        if (TestTrue(TEXT("get_recording_status writes actor_names"), ReadUnnamedFields(InvokeRpc(Api, TEXT("get_recording_status")), Count, Wire, &PlacedCount, &Placed)))
        {
            TestEqual(TEXT("get_recording_status: the count so far"), Count, 2);
            TestEqualSensitive(TEXT("get_recording_status: both entries"), ListedOf(Wire), FString(TEXT("RC_Early(untagged)|Late(multi)")));
            TestTrue(TEXT("get_recording_status: the late one by its path"), Wire.Num() == 2 && Wire[1].Actor.Equals(Late->GetPathName(), ESearchCase::CaseSensitive));
            TestEqual(TEXT("get_recording_status: the placed count"), PlacedCount, 1);
            TestEqualSensitive(TEXT("get_recording_status: the placed entry"), ListedOf(Placed), FString(TEXT("RC_Gate(untagged)")));
        }
    }

    // stop_recording: the session's final list — the one reply in which it is complete.
    const TSharedPtr<FJsonObject> Stop = InvokeRpc(Api, TEXT("stop_recording"));
    TestFalse(TEXT("the session stopped"), WS->IsRecording());
    {
        int32 Count = -1, PlacedCount = -1;
        TArray<FUnnamedRow> Wire, Placed;
        if (TestTrue(TEXT("stop_recording writes actor_names"), ReadUnnamedFields(Stop, Count, Wire, &PlacedCount, &Placed)))
        {
            TestEqual(TEXT("stop_recording: the final count"), Count, 2);
            TestEqualSensitive(TEXT("stop_recording: both entries"), ListedOf(Wire), FString(TEXT("RC_Early(untagged)|Late(multi)")));
            TestEqual(TEXT("stop_recording: the final placed count"), PlacedCount, 1);
            TestEqualSensitive(TEXT("stop_recording: the placed entry"), ListedOf(Placed), FString(TEXT("RC_Gate(untagged)")));
        }
    }
    // ...and after the stop the status still carries it, as does a stop with nothing to stop.
    for (const TCHAR* Method : { TEXT("get_recording_status"), TEXT("stop_recording") })
    {
        int32 Count = -1, PlacedCount = -1;
        TArray<FUnnamedRow> Wire, Placed;
        const bool bRead = ReadUnnamedFields(InvokeRpc(Api, Method), Count, Wire, &PlacedCount, &Placed);
        TestTrue(FString::Printf(TEXT("%s after the stop still carries the last session's (count %d, %d listed; placed %d, %d listed)"), Method, Count, Wire.Num(), PlacedCount, Placed.Num()),
            bRead && Count == 2 && Wire.Num() == 2 && PlacedCount == 1 && Placed.Num() == 1);
    }

    DeleteSession(TEXT("ActorNames_ListReplies"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedSegTest,
    "RealisticSensors.Names.Report.SegmentationRegisteredActorIsUnnamed", TestFlags)

bool FRSNamesReportPortedSegTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // The fixture of ActorNames.LateArrival.SegmentationRegisteredActor, on an UNMARKED level: a
    // placed, named camera host with a World segmentation sensor. Auto-tracking OFF: the sensor's
    // registration is then the ONE thing that takes a labelled actor in.
    AActor* Host = SpawnActor(Lv.World, TEXT("SG_Host"), TEXT("SegHost"), { TEXT("RS_Name:SegHost") });
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Host);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->Config.bAutoTrackInstances = false;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Host->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does: the world's sensor list (late-spawn rescans) AND the recorder
    Lv.InitializeForPlay();

    // Created at runtime before the session, labelled, no RS_Name: the sensor registers it as the
    // session's start initializes the sensor, and the instance map names it by its internal name.
    AStaticMeshActor* Early = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("SG_Early"), TEXT("Early"), { TEXT("RS_Seg=7") });
    Early->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListSeg")));
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: the sensor registered it as the session started, and it is not a tracked actor"),
            Registered.Contains(Early) && WS->GetTrackedActorCount() == 0 && HeldUnderAnother(WS, Early, TEXT("Other"))))
    {
        return false;
    }
    TestEqualSensitive(TEXT("an actor the sensor registers as the session starts is listed"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("SG_Early(untagged)")));
    TestTrue(TEXT("...by its path"), ListedEntryOf(WS, Early) != nullptr);

    // One created mid-session: registered one tick later, and listed then.
    AStaticMeshActor* Late = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("SG_Late"), TEXT("Late"), { TEXT("RS_Seg=7") });
    Late->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    TestEqual(TEXT("not listed before the sensor reads its tags"), SpawnedRowsOf(WS).Num(), 1);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    Registered.Reset();
    Seg->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: the sensor registered the late one, which is not tracked either"),
            Registered.Contains(Late) && WS->GetTrackedActorCount() == 0))
    {
        return false;
    }
    TestEqual(TEXT("an actor the sensor registers mid-session is counted"), SpawnedRowsOf(WS).Num(), 2);
    TestEqualSensitive(TEXT("...and listed"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("SG_Early(untagged)|SG_Late(untagged)")));
    WS->StopRecording();

    // The NEXT session: the sensor stays initialized and registers nothing again. Its standing
    // registrations are noted by the start itself — and are in the new session's list, which
    // started empty.
    TestTrue(TEXT("a second session started"), StartManual(WS, TEXT("ActorNames_ListSeg")));
    Registered.Reset();
    Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("precondition: the sensor still has both registered"), Registered.Contains(Early) && Registered.Contains(Late));
    TestEqual(TEXT("the standing registrations are counted by the next session"), SpawnedRowsOf(WS).Num(), 2);
    TestTrue(FString::Printf(TEXT("...and listed (got: %s)"), *ListedOf(SpawnedRowsOf(WS))),
        SpawnedRowsOf(WS).Num() == 2 && ListedEntryOf(WS, Early) && ListedEntryOf(WS, Late));

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListSeg"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedHostTest,
    "RealisticSensors.Names.Report.SensorHostIsUnnamed", TestFlags)

bool FRSNamesReportPortedHostTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    // A World sensor's host created at runtime BEFORE the session and never named: its sensor
    // registered with the recorder as the actor began play, and the session's start gives it a
    // folder under the host's internal name.
    ATestSensorHost* Early = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the spawn gave a sensor host"), Early)) { return false; }
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListHost")));
    if (!TestTrue(FString::Printf(TEXT("precondition: its sensor joined the session, under the internal name (its folder: %s)"), *Early->Cam->GetExportBasePath()),
            Early->Cam->IsInitialized() && Early->Cam->GetExportBasePath().EndsWith(Early->GetName() / TEXT("Cam"), ESearchCase::CaseSensitive)
            && WS->GetTrackedActorCount() == 0))
    {
        return false;
    }
    TestEqual(TEXT("a host the session holds as it starts is counted"), SpawnedRowsOf(WS).Num(), 1);
    const TSharedPtr<FUnnamedRow> EarlyEntry = ListedEntryOf(WS, Early);
    TestTrue(TEXT("...and listed under its internal name, untagged"),
        EarlyEntry && EarlyEntry->Name.Equals(Early->GetName(), ESearchCase::CaseSensitive) && EarlyEntry->Problems.Equals(TEXT("untagged"), ESearchCase::CaseSensitive));

    // ...and one created during the session: its sensor joins as the actor begins play, before
    // Spawn Actor returns.
    ATestSensorHost* Late = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the spawn gave a second sensor host"), Late)) { return false; }
    TestTrue(TEXT("precondition: its sensor joined the session as it began play"), Late->Cam->IsInitialized());
    TestEqual(TEXT("a host whose sensor joins mid-session is counted as it joins"), SpawnedRowsOf(WS).Num(), 2);
    const TSharedPtr<FUnnamedRow> LateEntry = ListedEntryOf(WS, Late);
    TestTrue(TEXT("...and listed under its internal name"), LateEntry && LateEntry->Name.Equals(Late->GetName(), ESearchCase::CaseSensitive));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("...once"), SpawnedRowsOf(WS).Num(), 2);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListHost"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedTrackerTest,
    "RealisticSensors.Names.Report.TrackerWrittenAtStartIsUnnamed", TestFlags)

bool FRSNamesReportPortedTrackerTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    // A property tracker created at runtime before the session, never named, and NOT a tracked
    // actor (no RS_Track): its name reaches an output only as a key of TrackedActors `properties`,
    // so the trackers' own holders are the one way the session takes it in.
    APropertyTrackerActor* Tracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("TS_Tracker"), TEXT("Tracker"));
    // ...and one that is excluded from capture: its name is written nowhere, and it is not held.
    APropertyTrackerActor* Excluded = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("TS_Excluded"), TEXT("Excluded"));
    Excluded->bExcludeFromCapture = true;
    if (!TestEqual(TEXT("precondition: both registered as they began play"), WS->GetPropertyTrackerCount(), 2)) { return false; }

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListTracker")));
    if (!TestTrue(TEXT("precondition: the session holds the first as a tracker, tracks no actor, and does not hold the excluded one"),
            WS->GetTrackedActorCount() == 0 && HeldUnderAnother(WS, Tracker, TEXT("Other"))
            && !HeldUnderAnother(WS, Excluded, TEXT("Other"))))
    {
        return false;
    }
    TestEqual(TEXT("a tracker the session holds as it starts is counted"), SpawnedRowsOf(WS).Num(), 1);
    TestEqualSensitive(TEXT("...and listed; one excluded from capture is not"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("TS_Tracker(untagged)")));
    TestTrue(TEXT("...by its path"), ListedEntryOf(WS, Tracker) && !ListedEntryOf(WS, Excluded));

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListTracker"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedNameRemovedTest,
    "RealisticSensors.Names.Report.NameRemovedMidSessionIsUnnamed", TestFlags)

bool FRSNamesReportPortedNameRemovedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // A MARKED level, so that the Warning's side of the rule is in play too.
    AActor* Tower = SpawnActor(Lv.World, TEXT("NR_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    AActor* Gate  = SpawnActor(Lv.World, TEXT("NR_Gate"),  TEXT("Gate"),  { TEXT("RS_Track"), TEXT("RS_Name:Gate") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    // Three tracked actors created at runtime, each NAMED when the session takes it in.
    AActor* Scout   = SpawnActor(Lv.World, TEXT("NR_Scout"),   TEXT("Scout"),   { TEXT("RS_Track"), TEXT("RS_Name:Scout") });
    AActor* Both    = SpawnActor(Lv.World, TEXT("NR_Both"),    TEXT("Both"),    { TEXT("RS_Track"), TEXT("RS_Name:Ranger") });
    AActor* Renamed = SpawnActor(Lv.World, TEXT("NR_Renamed"), TEXT("Renamed"), { TEXT("RS_Track"), TEXT("RS_Name:Alpha") });

    FLineCapture Start({ MarkedLevelText, NotAuditedText });
    FLineCapture Late({ LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListNameRemoved")));
    if (!TestTrue(TEXT("precondition: the session tracks all five under their names, lists nothing and says nothing"),
            WS->GetTrackedActorCount() == 5 && !HeldUnderAnother(WS, Scout, TEXT("Scout"))
            && SpawnedRowsOf(WS).Num() == 0 && PlacedRowsOf(WS).Num() == 0 && Start.Lines.Num() + Late.Lines.Num() == 0))
    {
        return false;
    }
    // The first and the second below are said, once each.
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

    // The report says what the outputs WROTE: TrackedActors writes each actor's name at every
    // capture, so an edit is in the report from the next capture on; the Warning is said AT the edit.
    int64 Frame = 0;
    TArray<FSensorCaptureReport> CaptureReport;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString CaptureError;
    auto Capture = [&]() { return WS->CaptureManual(Frame, CaptureReport, bFlushed, FlushMs, CaptureError) && bFlushed; };

    // (1) Its RS_Name is taken away mid-session by a direct tag edit, then the recorder is told
    // (NotifyActorMutated) — set_actor_tags refuses this on a held actor (S9 of the name registry).
    Scout->Tags.Remove(FName(TEXT("RS_Name:Scout")));
    if (!TestTrue(TEXT("precondition: without the tag it is what a session lists"), IsUnnamedSpawnedExport(Scout))) { return false; }
    WS->NotifyActorMutated(Scout);
    if (TestEqual(TEXT("the level being marked, said in ONE Warning, at the edit"), Late.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...by its path and its internal name (it says: %s)"), *Quoted(Late.Lines[0])),
            Late.Lines[0].Contains(FString::Printf(TEXT("actor '%s' was created at runtime and is exported under 'NR_Scout' (untagged)"), *Scout->GetPathName()), ESearchCase::CaseSensitive));
    }
    // Told again, with nothing changed: once per actor per session.
    WS->NotifyActorMutated(Scout);
    TestEqual(TEXT("told again: not said twice"), Late.Lines.Num(), 1);

    // (2) BOTH tags taken off in one direct edit, the recorder told: its tags no longer say that
    // anything exports it — and the recorder goes on writing it, under its internal name.
    Both->Tags.Remove(FName(TEXT("RS_Name:Ranger")));
    Both->Tags.Remove(FName(TEXT("RS_Track")));
    if (!TestTrue(TEXT("precondition: by its tags alone it is no longer an exported actor"),
            !FRsNameRegistry::MightAnyWrite(Both, FRsWorldSensors()) && !IsUnnamedSpawnedExport(Both)))
    {
        return false;
    }
    WS->NotifyActorMutated(Both);
    TestEqual(TEXT("precondition: the recorder still tracks it"), WS->GetTrackedActorCount(), 5);
    TestEqual(TEXT("...and said"), Late.Lines.Num(), 2);

    // (3) Renamed from one usable name to another by a direct edit, the recorder told (neither RS_Name
    // route renames a held actor): its records change name, and it is still named by one usable tag.
    Renamed->Tags.Remove(FName(TEXT("RS_Name:Alpha")));
    Renamed->Tags.Add(FName(TEXT("RS_Name:Beta")));
    WS->NotifyActorMutated(Renamed);
    TestEqual(TEXT("...not said"), Late.Lines.Num(), 2);

    // What the next capture writes is what the report says: the two under their internal names,
    // the renamed one under its new name.
    if (TestTrue(TEXT("a capture ran and its files are on disk"), Capture()))
    {
        const TArray<FString> Names = TrackedNamesOfFrame0(TEXT("ActorNames_ListNameRemoved"));
        TestTrue(FString::Printf(TEXT("TrackedActors writes the internal names and the new name (got: %s)"), *FString::Join(Names, TEXT(", "))),
            Names == TArray<FString>({ TEXT("Beta"), TEXT("Gate"), TEXT("NR_Both"), TEXT("NR_Scout"), TEXT("Tower") }));
    }
    TestEqualSensitive(TEXT("the two that lost their usable name are unnamed, under the internal names written"),
        ListedOf(SpawnedRowsOf(WS)), FString(TEXT("NR_Both(untagged)|NR_Scout(untagged)")));
    TestTrue(TEXT("...the one renamed from one usable name to another is not"), ListedEntryOf(WS, Renamed) == nullptr);

    // A PLACED tracked actor that loses its name mid-session, by the same path: TrackedActors
    // writes it under its internal name from the next capture on — unnamed, placed, and with no
    // Warning (the log has no line for a placed actor written unnamed after the start).
    TestEqual(TEXT("precondition: no placed actor is unnamed yet"), PlacedRowsOf(WS).Num(), 0);
    Tower->Tags.Remove(FName(TEXT("RS_Name:Tower")));
    WS->NotifyActorMutated(Tower);
    // ...and one given a SECOND tag (`multi`: the first still decides its name).
    Gate->Tags.Add(FName(TEXT("RS_Name:Gate2")));
    WS->NotifyActorMutated(Gate);
    TestTrue(TEXT("a capture ran"), Capture());
    TestEqual(TEXT("the placed ones are not among those created at runtime"), SpawnedRowsOf(WS).Num(), 2);
    const TSharedPtr<FUnnamedRow> TowerEntry = PlacedEntryOf(WS, Tower);
    TestTrue(TEXT("the placed one is unnamed, under the internal name written"),
        TowerEntry && TowerEntry->Name.Equals(TEXT("NR_Tower"), ESearchCase::CaseSensitive)
        && TowerEntry->Problems.Equals(TEXT("untagged"), ESearchCase::CaseSensitive) && TowerEntry->Reason.IsEmpty());
    // The multi-tagged one writes the SAME name (its first tag decides) — a repeat write, no new
    // entry — so NotifyActorMutated marks its entries of this session unnamed at the edit
    // (FRsNameLedger::MarkUnnamedInSession): the report says it, `multi`, as the old list did.
    TestEqualSensitive(TEXT("...and the multi-tagged one, still written as 'Gate', is unnamed too"),
        ListedOf(PlacedRowsOf(WS)), FString(TEXT("Gate(multi)|NR_Tower(untagged)")));
    TestEqual(TEXT("...and nothing said"), Late.Lines.Num(), 2);

    // An actor that GAINS a usable name after it was written unnamed stays unnamed: frames went out
    // under the internal name (the standing is kept per entry, FRsNameLedgerEntry::bUnnamed) — and
    // the report says the object was renamed.
    Scout->Tags.Add(FName(TEXT("RS_Name:ScoutAgain")));
    WS->NotifyActorMutated(Scout);
    TestTrue(TEXT("a capture ran"), Capture());
    const TSharedPtr<FUnnamedRow> ScoutEntry = ListedEntryOf(WS, Scout);
    TestTrue(TEXT("named again: still unnamed, under the name it went out under"),
        ScoutEntry && ScoutEntry->Name.Equals(TEXT("NR_Scout"), ESearchCase::CaseSensitive));
    bool bRenamed = false;
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    for (const TSharedPtr<FJsonValue>& V : Report->GetObjectField(TEXT("warnings"))->GetArrayField(TEXT("renamed")))
    {
        bRenamed |= V->AsObject()->GetStringField(TEXT("actor")) == Scout->GetPathName();
    }
    TestTrue(TEXT("...and the report says it was renamed"), bRenamed);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListNameRemoved"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesReportPortedSegOnlyRemovedTest,
    "RealisticSensors.Names.Report.SegmentationOnlyNameRemovedIsWrittenByTheNextSession", TestFlags)

bool FRSNamesReportPortedSegOnlyRemovedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // The fixture of Names.Report.SegmentationRegisteredActorIsUnnamed: a placed, named
    // host with a World segmentation sensor, auto-tracking OFF — the sensor's registration is the
    // one thing that takes a labelled actor in, and the instance map the one output that names it.
    AActor* Host = SpawnActor(Lv.World, TEXT("SO_Host"), TEXT("SegHost"), { TEXT("RS_Name:SegHost") });
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Host);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->Config.bAutoTrackInstances = false;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Host->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does: the world's sensor list (NotifyActorMutated reaches it) AND the recorder
    Lv.InitializeForPlay();
    // Created at runtime, labelled, and NAMED.
    AStaticMeshActor* Crate = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("SO_Crate"), TEXT("Crate"), { TEXT("RS_Seg=7"), TEXT("RS_Name:Crate") });
    Crate->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ListSegOnly")));
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    if (!TestTrue(TEXT("precondition: the sensor registered it under its name, it is not tracked, and nothing is listed"),
            Registered.Contains(Crate) && WS->GetTrackedActorCount() == 0 && !HeldUnderAnother(WS, Crate, TEXT("Crate"))
            && SpawnedRowsOf(WS).Num() == 0))
    {
        return false;
    }

    // Its RS_Name is taken away mid-session. The instance map read the name when the sensor
    // registered the actor and keeps it for this session: NOTHING of this session writes the
    // internal name, so the session does not list it.
    Crate->Tags.Remove(FName(TEXT("RS_Name:Crate")));
    if (!TestTrue(TEXT("precondition: without the tag it is what a session lists when it takes it in"), IsUnnamedSpawnedExport(Crate))) { return false; }
    WS->NotifyActorMutated(Crate);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    Registered.Reset();
    Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("precondition: the sensor still has it registered"), Registered.Contains(Crate));
    TestEqual(FString::Printf(TEXT("a segmentation-only actor that lost its name mid-session is not listed by THIS session (got: %s)"), *ListedOf(SpawnedRowsOf(WS))),
        SpawnedRowsOf(WS).Num(), 0);
    WS->StopRecording();

    // The NEXT session reads the name again as it starts — its instance map says the internal
    // name — and lists the actor.
    TestTrue(TEXT("a second session started"), StartManual(WS, TEXT("ActorNames_ListSegOnly")));
    TestEqual(TEXT("the next session counts it"), SpawnedRowsOf(WS).Num(), 1);
    TestEqualSensitive(TEXT("...and lists it under its internal name"), ListedOf(SpawnedRowsOf(WS)), FString(TEXT("SO_Crate(untagged)")));

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ListSegOnly"));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
