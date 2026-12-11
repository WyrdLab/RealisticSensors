// What the world recorder says about actor names at a session start, and about an unnamed actor that
// arrives during the session. Purpose: RsActorNameTests.cpp.
//
//   ActorNames.SessionStart.SpawnedSharedRowsAreNotTheWarningsToSay
//                                         a spawned actor and a spawned captured tracker under one
//                                         name: shared_with_unexported (Q-A), said by nobody but
//                                         the audit — the marked
//                                         level's Warning skips spawned rows; twins: the Error; names
//                                         that differ only in case: one name
//   ActorNames.SessionStart.UntaggedPlacedActorWarnsOnce
//                                         a marked level with an untagged and a stale placed
//                                         actor: ONE Warning per session start, naming both, the
//                                         label as it is and what it is as a name
//   ActorNames.SessionStart.CleanIsQuiet  a marked level whose actors hold to it: nothing
//   ActorNames.SessionStart.NoMarkIsQuiet no mark: nothing is audited, nothing said — at the
//                                         start or of an unnamed actor created later
//   ActorNames.SessionStart.SpawnedUnnamedActorIsSaid
//                                         a marked level: the exported actors created at runtime
//                                         that are untagged, refused or multi are a kind of their
//                                         own, with Set RS Name as the remedy and never the Tag;
//                                         a name two of them share stays the shared-name Error's
//   ActorNames.SessionStart.UnknownMarkSaysSo
//                                         a mark this build cannot read: one Warning, no audit —
//                                         and nothing of an unnamed actor created later
//   ActorNames.SessionStart.RemedyPerProblem
//                                         refused, multi and a crowd of stale names: each kind
//                                         with ITS remedy, the first three named and "N more"; an
//                                         actor no saved tag can name by its reason
//   ActorNames.SessionStart.SharedNameIsSaidOnce
//                                         a shared name the live lines carry — two written actors
//                                         (the ledger's clash Error), or (2026-10-14) a held one and
//                                         one nothing writes (the not-held Warning) — is not
//                                         repeated by the Warning
//   ActorNames.SessionStart.SharedNameIsSaidAgainNextSession
//                                         the clash Error is once per name for the world's life: the
//                                         next session's Warning names the pair the first one's
//                                         Error said
//   ActorNames.SessionStart.SegmentationActorIsUntagged
//                                         an untagged movable RS_Seg actor a segmentation sensor
//                                         registered is still `untagged` (the sensor adds no tag)
//   ActorNames.LateArrival.UnnamedSpawnedActorWarnsOnce
//                                         a marked level, a session running: an untagged actor
//                                         created at runtime gets ONE Warning when the session
//                                         takes it in (a tracked actor one tick after its spawn, a
//                                         sensor's host as it begins play), with the remedy; never
//                                         twice in a session; nothing with no session
//   ActorNames.LateArrival.UnnamedFinalWriteWarns
//                                         a marked level, a session running: an untagged actor
//                                         created at runtime whose first write is its final record,
//                                         from its EndPlay inside Destroy(), gets ONE arrival
//                                         Warning; nothing is said before that write
//   ActorNames.LateArrival.NamedBeforeItIsReadIsQuiet
//                                         named with Set RS Name right after its spawn, before
//                                         FinishSpawning, or before a sensor is attached to it:
//                                         nothing is said
//   ActorNames.LateArrival.EachActorIsSaidOncePerSession
//                                         one actor the session takes in TWICE — named in the
//                                         start's Warning and given RS_Track afterwards; a
//                                         property tracker that is also tracked — is said once
//   ActorNames.LateArrival.SegmentationRegisteredActor
//                                         an untagged labelled actor created at runtime that a
//                                         segmentation sensor registers mid-session is said
//   ActorNames.LateArrival.WarningsAreCapped
//                                         16 Warnings in a session, then ONE line; the next
//                                         session counts again
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.ActorNames.SessionStart+RealisticSensors.ActorNames.LateArrival; Quit"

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
    /** The remedy for an actor created at runtime, in either Warning. */
    const TCHAR* const SpawnedRemedyText =
        TEXT("name it with Set RS Name before the plugin writes it under the name it has: before it begins play (in the "
             "Blueprint that creates it; a child actor: from its parent), before a sensor is attached to it, or between "
             "two sessions - Set RS Name says why when it refuses");
}

// ----------------------------------------------------------------------------
// The recorder says so at a session start
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionWarnsTest,
    "RealisticSensors.ActorNames.SessionStart.UntaggedPlacedActorWarnsOnce", TestFlags)

bool FRSActorNamesSessionWarnsTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // The level as it was saved: marked, one actor that holds to it, one added since (no tag),
    // one renamed since (its tag is its old label), one whose name reaches no output.
    SpawnActor(Lv.World, TEXT("N_Held"),    TEXT("Tower"),      { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    SpawnActor(Lv.World, TEXT("N_Added"),   TEXT("Front Gate"), { TEXT("RS_Track") });
    SpawnActor(Lv.World, TEXT("N_Renamed"), TEXT("Crane2"),     { TEXT("RS_Track"), TEXT("RS_Name:Crane") });
    SpawnActor(Lv.World, TEXT("N_Scenery"), TEXT("Rock"));
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();

    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_Warns")));
    if (TestEqual(TEXT("ONE Warning"), Warnings.Lines.Num(), 1))
    {
        const FString& W = Warnings.Lines[0];
        // The label as it IS, and what it is as a name where the two differ.
        for (const TCHAR* Needle : { TEXT("RS_ActorNames=exported"), TEXT("2 placed actor(s) of 3 in scope"),
                                     TEXT("untagged 1: 'N_Added' (label 'Front Gate', as a name 'Front_Gate')"),
                                     TEXT("stale 1: 'Crane' (label 'Crane2')"),
                                     TEXT("Untagged: run rs.ActorNames.Tag in the editor and save the level"),
                                     TEXT("rs.ActorNames.Tag exported restamp") })
        {
            TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), Needle, *Quoted(W)), W.Contains(Needle, ESearchCase::CaseSensitive));
        }
        TestFalse(TEXT("...and nothing about the actor that holds to it"), W.Contains(TEXT("Tower")));
        TestFalse(TEXT("...or about one out of scope"), W.Contains(TEXT("N_Scenery")));
        TestFalse(TEXT("...or a remedy for a kind that is not there"), W.Contains(TEXT("Shared:")) || W.Contains(TEXT("no saved tag can name")));
    }
    // Reported, not refused: the session runs and tracks all three.
    TestTrue(TEXT("the session records"), WS->IsRecording() && WS->GetTrackedActorCount() == 3);
    WS->StopRecording();

    // Per session start: the next one says it again.
    TestTrue(TEXT("a second session started"), StartManual(WS, TEXT("ActorNames_Warns")));
    TestEqual(TEXT("one more Warning"), Warnings.Lines.Num(), 2);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_Warns"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionCleanTest,
    "RealisticSensors.ActorNames.SessionStart.CleanIsQuiet", TestFlags)

bool FRSActorNamesSessionCleanTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("C_Tower"), TEXT("Tower"),      { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    SpawnActor(Lv.World, TEXT("C_Gate"),  TEXT("Front Gate"), { TEXT("RS_Track"), TEXT("RS_Name:Front_Gate") });
    // Out of the mark's scope: untagged, and nobody's business.
    SpawnActor(Lv.World, TEXT("C_Scenery"), TEXT("Rock"));
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();

    FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_Clean")));
    TestEqual(FString::Printf(TEXT("nothing is said (got: %s)"), *FString::Join(Warnings.Lines, TEXT(" | "))), Warnings.Lines.Num(), 0);
    // The precondition that makes the silence mean something: the audit ran, over two rows.
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestTrue(TEXT("the mark is why an audit of the two exported actors ran, and it is clean"),
        Audit.ScopeSource == ERsActorNameScopeSource::LevelMark && Audit.Rows.Num() == 2 && Audit.IsClean());
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_Clean"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionNoMarkTest,
    "RealisticSensors.ActorNames.SessionStart.NoMarkIsQuiet", TestFlags)

bool FRSActorNamesSessionNoMarkTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // An untagged exported actor in a level that declared nothing.
    AActor* Added = SpawnActor(Lv.World, TEXT("O_Added"), TEXT("Front Gate"), { TEXT("RS_Track") });
    Lv.InitializeForPlay();
    // ...and one created at runtime before the session starts, untagged and exported too.
    AActor* Early = SpawnActor(Lv.World, TEXT("O_Early"), TEXT("Early"), { TEXT("RS_Track") });

    FLineCapture Warnings({ MarkedLevelText, NotAuditedText, LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_NoMark")));
    TestEqual(FString::Printf(TEXT("nothing is said (got: %s)"), *FString::Join(Warnings.Lines, TEXT(" | "))), Warnings.Lines.Num(), 0);
    // ...though an audit asked for would list it.
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestEqual(TEXT("an audit that is asked for lists the actor"), ProblemsOf(Audit, Added), FString(TEXT("untagged")));

    // Nor later: an untagged actor created at runtime that the running session takes in. With
    // the mark this is one Warning (ActorNames.LateArrival.UnnamedSpawnedActorWarnsOnce).
    AActor* Late = SpawnActor(Lv.World, TEXT("O_Late"), TEXT("Late"), { TEXT("RS_Track") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: the session took all three in"), WS->GetTrackedActorCount(), 3);
    TestTrue(TEXT("precondition: the two created at runtime are what a marked level would be told about"),
        IsUnnamedSpawnedExport(Early) && IsUnnamedSpawnedExport(Late));
    TestEqual(FString::Printf(TEXT("nothing is said of a late arrival either (got: %s)"), *FString::Join(Warnings.Lines, TEXT(" | "))), Warnings.Lines.Num(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_NoMark"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionSpawnedTest,
    "RealisticSensors.ActorNames.SessionStart.SpawnedUnnamedActorIsSaid", TestFlags)

bool FRSActorNamesSessionSpawnedTest::RunTest(const FString& Parameters)
{
    // Two session starts of the first level and one of the second: three Warnings in all.
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);

    // Only actors created at runtime are wrong: a kind of their own, their own remedy, no Tag.
    {
        FGameLevel Lv;
        USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        WS->Sinks = { FName(RS::FileSinkName) };

        SpawnActor(Lv.World, TEXT("P_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
        Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
        Lv.InitializeForPlay();
        // Created at runtime and exported: untagged, a refused tag, two tags, a good name, and a
        // fourth unnamed one (past the three that are named). And one nothing exports.
        AActor* Drone = SpawnActor(Lv.World, TEXT("P_Drone"), TEXT("Drone"), { TEXT("RS_Track") });
        SpawnActor(Lv.World, TEXT("P_Bad"),   TEXT("Bad"),   { TEXT("RS_Track"), TEXT("RS_Name=bad name") });
        SpawnActor(Lv.World, TEXT("P_Multi"), TEXT("Multi"), { TEXT("RS_Track"), TEXT("RS_Name=Multi"), TEXT("RS_Name=Multi2") });
        SpawnActor(Lv.World, TEXT("P_Named"), TEXT("Named"), { TEXT("RS_Track"), TEXT("RS_Name:Scout") });
        SpawnActor(Lv.World, TEXT("P_Fifth"), TEXT("Fifth"), { TEXT("RS_Track") });
        SpawnActor(Lv.World, TEXT("P_Scenery"), TEXT("Scenery"));

        // The recorder's own report of the refused name, once (it tracks the actor).
        AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 1);
        FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
        FLineCapture Late({ LateUnnamedText, LateCapText });
        TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_Spawned")));
        TestTrue(TEXT("every exported one is tracked all the same"), WS->GetTrackedActorCount() == 6);
        if (TestEqual(TEXT("ONE Warning"), Warnings.Lines.Num(), 1))
        {
            const FString& W = Warnings.Lines[0];
            for (const FString& Needle : { FString(TEXT("RS_ActorNames=exported")),
                                           FString(TEXT("and 4 of 5 actor(s) created at runtime in scope are not named by one usable RS_Name tag")),
                                           // The first three by name, each with what is wrong; the rest counted.
                                           FString(TEXT("created at runtime 4: 'P_Drone' (untagged), 'P_Bad' (refused), 'Multi' (multi) and 1 more")),
                                           FString::Printf(TEXT("Created at runtime: %s."), SpawnedRemedyText) })
            {
                TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), *Needle, *Quoted(W)), W.Contains(Needle, ESearchCase::CaseSensitive));
            }
            // No level saved these actors: the Tag stamps nothing on them, and is not offered.
            TestFalse(FString::Printf(TEXT("...and never the Tag (it says: %s)"), *Quoted(W)), W.Contains(TEXT("rs.ActorNames.Tag")));
            TestFalse(TEXT("...nothing about placed actors: none is wrong"), W.Contains(TEXT("placed actor(s)")));
            TestFalse(TEXT("...or about the one with a name of its own, or the one past the third"),
                W.Contains(TEXT("Scout")) || W.Contains(TEXT("P_Named")) || W.Contains(TEXT("P_Fifth")));
            TestFalse(TEXT("...or about one nothing exports"), W.Contains(TEXT("P_Scenery")));
        }
        TestEqual(TEXT("they were said at the start: not one by one as well"), Late.Lines.Num(), 0);
        // The audit the Warning is made from carries them as spawned rows: what a Check lists.
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
        const FRsActorNameRow* Row = RowOf(Audit, Drone);
        TestTrue(TEXT("the audit lists it, spawned and untagged"), Row && Row->bSpawned && Row->bUntagged);
        WS->StopRecording();

        // Per session start: the next one says it again.
        TestTrue(TEXT("a second session started"), StartManual(WS, TEXT("ActorNames_Spawned")));
        TestEqual(TEXT("one more Warning"), Warnings.Lines.Num(), 2);
        WS->StopRecording();
        DeleteSession(TEXT("ActorNames_Spawned"));
    }

    // Beside a placed actor that drifted: one Warning, each with its own count, kind and remedy.
    // And a name a runtime-created actor SHARES is not this Warning's to say: it is the name ledger's
    // clash Error's where two outputs collide, and (since 2026-10-14) the not-held Warning's where the
    // other actor is one no running session writes.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("Q_Added"), TEXT("Gate"), { TEXT("RS_Track") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    SpawnActor(Lv.World, TEXT("Q_Drone"), TEXT("Drone"), { TEXT("RS_Track") });
    // Created at runtime, validly named, and its name is also that of an actor NOTHING exports:
    // the running session writes one of the two. Until 2026-10-14 nothing at the session start said
    // that name. Now the not-held Warning says it, as a name shared with an actor nothing writes;
    // this Warning adds nothing about it.
    AActor* Lone = SpawnActor(Lv.World, TEXT("Q_Lone"), TEXT("Lone"), { TEXT("RS_Track"), TEXT("RS_Name:Lone") });
    AActor* LoneScenery = SpawnActor(Lv.World, TEXT("Q_LoneScenery"), TEXT("LoneScenery"), { TEXT("RS_Name:Lone") });

    AddExpectedMessagePlain(TEXT("shares ONE name with"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Errors({ SharedNameText });
    FLineCapture NotHeldErrors({ TEXT("shares ONE name with") });
    FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_SpawnedMixed")));
    const FRsActorNameAudit Mixed = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    // The audit agrees (owner's decision 2026-10-14): nothing exports the scenery, so the name is not
    // `shared` — a problem — but shared_with_unexported, its own kind.
    const FRsActorNameRow* LoneRow = RowOf(Mixed, Lone);
    TestTrue(TEXT("precondition: the audit calls the runtime-created actor shared_with_unexported, not `shared`, and no outputs collide"),
        LoneRow && LoneRow->bSharedWithUnexported && ProblemsOf(Mixed, Lone).IsEmpty() && Errors.Lines.Num() == 0);
    const TSharedPtr<FJsonObject> LoneEntry = UnwrittenSharersOf(SessionReportOf(WS), TEXT("Lone"), Lone);
    TestTrue(TEXT("the recorder says the name once: Lone written, the scenery not"),
        NotHeldErrors.Lines.Num() == 1 && LoneEntry && OthersOf(LoneEntry) == TArray<FString>{ LoneScenery->GetPathName() });
    if (TestEqual(TEXT("ONE Warning"), Warnings.Lines.Num(), 1))
    {
        const FString& W = Warnings.Lines[0];
        for (const FString& Needle : { FString(TEXT("1 placed actor(s) of 1 in scope do not hold to that, and 1 of 2 actor(s) created at runtime in scope "
                                                    "are not named by one usable RS_Name tag")),
                                       FString(TEXT("untagged 1: 'Q_Added' (label 'Gate')")),
                                       FString(TEXT("created at runtime 1: 'Q_Drone' (untagged)")),
                                       FString(TEXT("Untagged: run rs.ActorNames.Tag in the editor and save the level.")),
                                       FString::Printf(TEXT("Created at runtime: %s."), SpawnedRemedyText) })
        {
            TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), *Needle, *Quoted(W)), W.Contains(Needle, ESearchCase::CaseSensitive));
        }
        // The runtime-created one is its own kind's, not the placed kind's too.
        TestFalse(FString::Printf(TEXT("...the actor created at runtime is not counted as a placed `untagged` (it says: %s)"), *Quoted(W)),
            W.Contains(TEXT("untagged 2")) || W.Contains(TEXT("2 placed actor(s)")));
        // ...and its shared name is not listed as a placed actor's would be.
        TestFalse(FString::Printf(TEXT("...and a runtime-created actor's shared name is not listed (it says: %s)"), *Quoted(W)),
            W.Contains(TEXT("Lone")) || W.Contains(TEXT("shared 1")) || W.Contains(TEXT("Shared:")));
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_SpawnedMixed"));
    return true;
}

// ----------------------------------------------------------------------------
// ...and of an unnamed actor created at runtime that arrives during the session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLateArrivalTest,
    "RealisticSensors.ActorNames.LateArrival.UnnamedSpawnedActorWarnsOnce", TestFlags)

bool FRSActorNamesLateArrivalTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("L_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    FLineCapture Start({ MarkedLevelText, NotAuditedText });
    FLineCapture Late({ LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_Late")));
    TestEqual(TEXT("precondition: a marked level whose actors hold to it says nothing at the start"), Start.Lines.Num() + Late.Lines.Num(), 0);

    // What a Blueprint's Spawn Actor does mid-session: an exported actor nobody named.
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    AActor* Drone = SpawnActor(Lv.World, TEXT("L_Drone"), TEXT("Drone"), { TEXT("RS_Track") });
    // Its tags are read ONE TICK after it spawns: a name set in between would be honoured.
    TestEqual(TEXT("not judged before the session reads its tags"), Late.Lines.Num(), 0);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("the late arrival is tracked"), WS->GetTrackedActorCount(), 2);
    if (TestEqual(TEXT("ONE Warning, at its arrival"), Late.Lines.Num(), 1))
    {
        const FString& W = Late.Lines[0];
        for (const FString& Needle : { FString::Printf(TEXT("actor '%s' was created at runtime and is exported under 'L_Drone' (untagged)"), *Drone->GetPathName()),
                                       FString(TEXT("This level carries the mark RS_ActorNames=exported")),
                                       FString(SpawnedRemedyText) })
        {
            TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), *Needle, *Quoted(W)), W.Contains(Needle, ESearchCase::CaseSensitive));
        }
        TestFalse(FString::Printf(TEXT("...and never the Tag (it says: %s)"), *Quoted(W)), W.Contains(TEXT("rs.ActorNames.Tag")));
        TestFalse(TEXT("...and nothing about how the level's other actors are named: that was not looked at"), W.Contains(TEXT("named by their labels")));
    }

    // Once per actor per session, however often the session meets it again.
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    WriteAsTracked(WS, Drone);
    WS->NotifyActorMutated(Drone);
    TestEqual(TEXT("the same actor is not said twice"), Late.Lines.Num(), 1);

    // Not said: one that arrives with a usable name, and one whose name reaches no output.
    SpawnActor(Lv.World, TEXT("L_Scout"), TEXT("Scout"), { TEXT("RS_Track"), TEXT("RS_Name:Scout") });
    SpawnActor(Lv.World, TEXT("L_Scenery"), TEXT("Scenery"));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: the named one is tracked"), WS->GetTrackedActorCount(), 3);
    TestEqual(FString::Printf(TEXT("a named arrival and one nothing exports are not said (got: %s)"), *Quoted(FString::Join(Late.Lines, TEXT(" | ")))), Late.Lines.Num(), 1);

    // A World sensor's host that was not named before it began play: its sensor joins the session
    // in its own BeginPlay, before Spawn Actor returns — the folder is under the internal name
    // from that moment, and that is when it is said.
    ATestSensorHost* Host = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the spawn gave a sensor host"), Host)) { return false; }
    TestTrue(TEXT("precondition: its sensor joined the session as it began play"), Host->Cam->IsInitialized());
    if (TestEqual(TEXT("a sensor's host is said as it joins, not a tick later"), Late.Lines.Num(), 2))
    {
        TestTrue(FString::Printf(TEXT("...by its path and its internal name (it says: %s)"), *Quoted(Late.Lines[1])),
            Late.Lines[1].Contains(FString::Printf(TEXT("actor '%s' was created at runtime and is exported under '%s' (untagged)"), *Host->GetPathName(), *Host->GetName()), ESearchCase::CaseSensitive));
    }
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("...and once"), Late.Lines.Num(), 2);
    WS->StopRecording();

    // No session: an arrival is nobody's to judge (the next start's audit names it).
    AActor* Between = SpawnActor(Lv.World, TEXT("L_Between"), TEXT("Between"), { TEXT("RS_Track") });
    WriteAsTracked(WS, Between);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("with no session running nothing is said"), Late.Lines.Num(), 2);

    // The remedy's last moment, for the host that was said: BETWEEN two sessions it can be named
    // (during the session it could not: its sensor had its folder).
    FString Error;
    TestTrue(FString::Printf(TEXT("the sensor's host is named between two sessions (error: %s)"), *Error), SetName(Host, TEXT("Rover"), Error));

    // The next session: the others are there at its start, so its ONE Warning names them — and
    // their noting by the session is not an arrival.
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestTrue(TEXT("a second session started"), StartManual(WS, TEXT("ActorNames_Late")));
    TestTrue(FString::Printf(TEXT("...the host's folder is its new name (it is: %s)"), *Host->Cam->GetExportBasePath()),
        Host->Cam->GetExportBasePath().EndsWith(TEXT("Rover/Cam"), ESearchCase::CaseSensitive));
    if (TestEqual(TEXT("the start's Warning"), Start.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...names the two still unnamed as created at runtime, and not the host (it says: %s)"), *Quoted(Start.Lines[0])),
            Start.Lines[0].Contains(TEXT("2 of 4 actor(s) created at runtime in scope"), ESearchCase::CaseSensitive)
            && Start.Lines[0].Contains(TEXT("created at runtime 2: 'L_Drone' (untagged), 'L_Between' (untagged)"), ESearchCase::CaseSensitive)
            && !Start.Lines[0].Contains(TEXT("Rover")));
    }
    WriteAsTracked(WS, Drone);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("...and none of them is said again one by one"), Late.Lines.Num(), 2);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_Late"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLateArrivalNamedTest,
    "RealisticSensors.ActorNames.LateArrival.NamedBeforeItIsReadIsQuiet", TestFlags)

bool FRSActorNamesLateArrivalNamedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("N_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    FLineCapture Said({ MarkedLevelText, NotAuditedText, LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LateNamed")));
    FString Error;

    // Right after Spawn Actor: the actor has begun play, and the session has not read it yet.
    AActor* AfterSpawn = SpawnActor(Lv.World, TEXT("N_AfterSpawn"), TEXT("AfterSpawn"), { TEXT("RS_Track") });
    if (!TestTrue(TEXT("precondition: unnamed as it is, it is what the session would say"), IsUnnamedSpawnedExport(AfterSpawn))) { return false; }
    TestTrue(FString::Printf(TEXT("named right after its spawn (error: %s)"), *Error), SetName(AfterSpawn, TEXT("Scout"), Error));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);

    // Between a deferred spawn and FinishSpawning — with Make Unique, as a spawner of many would.
    AActor* Deferred = Lv.World->SpawnActorDeferred<AActor>(AActor::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the deferred spawn gave an actor"), Deferred)) { return false; }
    Deferred->Tags.Add(FName(TEXT("RS_Track")));
    const FSetResult Numbered = SetNameFull(Deferred, TEXT("Scout"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("named before FinishSpawning, numbered (got: '%s', error: %s)"), *Numbered.Assigned, *Numbered.Error),
        Numbered.bSuccess && Numbered.Assigned.Equals(TEXT("Scout_2"), ESearchCase::CaseSensitive));
    Deferred->FinishSpawning(FTransform::Identity);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);

    // A World sensor's host, named before it begins play: its sensor's folder is the name.
    ATestSensorHost* Host = Lv.World->SpawnActorDeferred<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the deferred spawn gave a sensor host"), Host)) { return false; }
    TestTrue(FString::Printf(TEXT("a sensor's host named before FinishSpawning (error: %s)"), *Error), SetName(Host, TEXT("Rover"), Error));
    Host->FinishSpawning(FTransform::Identity);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);

    // An actor that is playing and hosts no sensor yet — what the attach_sensor RPC is handed:
    // named first, a World sensor attached afterwards. Its folder is the name.
    AActor* Bench = SpawnActor(Lv.World, TEXT("N_Bench"), TEXT("Bench"));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestTrue(FString::Printf(TEXT("an actor with no sensor yet is named while it plays (error: %s)"), *Error), SetName(Bench, TEXT("Bench"), Error));
    UTestSensor* Attached = NewObject<UTestSensor>(Bench, FName(TEXT("Cam")));
    Attached->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Attached->GetCommonSettings().bExportConfigMetadata = false;
    Bench->AddInstanceComponent(Attached);
    Attached->RegisterComponent();   // its BeginPlay registers it with the world recorder, whose session runs
    TestTrue(FString::Printf(TEXT("precondition: the attached sensor joined the session, under the name (its folder: %s)"), *Attached->GetExportBasePath()),
        Attached->IsInitialized() && Attached->GetExportBasePath().EndsWith(TEXT("Bench/Cam"), ESearchCase::CaseSensitive)
        && HeldUnderAnother(WS, Bench, TEXT("Other")) && !HeldUnderAnother(WS, Bench, TEXT("Bench")));

    TestTrue(TEXT("precondition: the session took the first three in, under their names"),
        WS->GetTrackedActorCount() == 3 && Host->Cam->IsInitialized()
        && !HeldUnderAnother(WS, AfterSpawn, TEXT("Scout")) && !HeldUnderAnother(WS, Deferred, TEXT("Scout_2"))
        && !HeldUnderAnother(WS, Host, TEXT("Rover")) && HeldUnderAnother(WS, Host, TEXT("Other")));
    TestEqual(FString::Printf(TEXT("nothing is said (got: %s)"), *Quoted(FString::Join(Said.Lines, TEXT(" | ")))), Said.Lines.Num(), 0);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_LateNamed"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLateArrivalOnceTest,
    "RealisticSensors.ActorNames.LateArrival.EachActorIsSaidOncePerSession", TestFlags)

bool FRSActorNamesLateArrivalOnceTest::RunTest(const FString& Parameters)
{
    // The ledger records an actor per name, writer and namespace, so one actor can be written for the
    // first time by more than one writer in a session. "Each actor is said once" is then the said-set's doing alone.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("E_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    // Created at runtime before the session, untagged, and in the mark's scope only because a
    // segmentation sensor WOULD label it (RS_Seg) — there is none, so nothing writes it when the
    // session starts.
    AActor* Labelled = SpawnActor(Lv.World, TEXT("E_Labelled"), TEXT("Labelled"), { TEXT("RS_Seg=7") });
    Lv.BeginPlay();

    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Start({ MarkedLevelText, NotAuditedText });
    FLineCapture Late({ LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LateOnce")));
    if (!TestTrue(FString::Printf(TEXT("precondition: the start's Warning names it, and no running session holds it (it says: %s)"),
                *Quoted(FString::Join(Start.Lines, TEXT(" | ")))),
            Start.Lines.Num() == 1 && Start.Lines[0].Contains(TEXT("created at runtime 1: 'E_Labelled' (untagged)"), ESearchCase::CaseSensitive)
            && !HeldUnderAnother(WS, Labelled, TEXT("Other"))))
    {
        return false;
    }
    // It is given RS_Track mid-session, as the set_actor_tags RPC does: the session takes it in
    // NOW, a holder that was not there at the start.
    Labelled->Tags.Add(FName(TEXT("RS_Track")));
    WS->NotifyActorMutated(Labelled);
    if (!TestTrue(TEXT("precondition: the session took it in as a new holder of its name"),
            WS->GetTrackedActorCount() == 2 && HeldUnderAnother(WS, Labelled, TEXT("Other"))))
    {
        return false;
    }
    TestEqual(FString::Printf(TEXT("an actor the start's Warning named is not said again at its arrival (got: %s)"), *Quoted(FString::Join(Late.Lines, TEXT(" | ")))),
        Late.Lines.Num(), 0);

    // A property tracker created at runtime, unnamed: it registers itself as it begins play, so
    // it is said then — and it is ALSO tracked, which the session learns one tick later, under
    // the actors' names: a second arrival of the same actor.
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    APropertyTrackerActor* Tracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("E_Tracker"), TEXT("Tracker"), { TEXT("RS_Track") });
    if (TestEqual(TEXT("a property tracker created at runtime is said as it registers"), Late.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...by its path and its internal name (it says: %s)"), *Quoted(Late.Lines[0])),
            Late.Lines[0].Contains(FString::Printf(TEXT("actor '%s' was created at runtime and is exported under 'E_Tracker' (untagged)"), *Tracker->GetPathName()), ESearchCase::CaseSensitive));
    }
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    if (!TestTrue(TEXT("precondition: one tick later it is a tracked actor too"), WS->GetTrackedActorCount() == 3)) { return false; }
    TestEqual(FString::Printf(TEXT("...and its second arrival, as a tracked actor, is not said (got: %s)"), *Quoted(FString::Join(Late.Lines, TEXT(" | ")))),
        Late.Lines.Num(), 1);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_LateOnce"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLateArrivalSegTest,
    "RealisticSensors.ActorNames.LateArrival.SegmentationRegisteredActor", TestFlags)

bool FRSActorNamesLateArrivalSegTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // A marked level whose camera host holds to it (the fixture of
    // ActorNames.SessionStart.SegmentationActorIsUntagged, without its crate).
    AActor* Host = SpawnActor(Lv.World, TEXT("G_Host"), TEXT("SegHost"), { TEXT("RS_Name:SegHost") });
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Host);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->Config.bEnableInstanceOutput = true;
    // Auto-tracking OFF: the sensor's registration is then the ONE thing that takes the actor in.
    Seg->Config.bAutoTrackInstances = false;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Host->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does: the world's sensor list (late-spawn rescans) AND the recorder
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();

    FLineCapture Said({ MarkedLevelText, NotAuditedText, LateUnnamedText, LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LateSeg")));
    TestEqual(TEXT("precondition: nothing is said at the start"), Said.Lines.Num(), 0);

    // A labelled movable actor created mid-session, with no RS_Name: the sensor registers it one
    // tick later, and its instance map names it by its internal name.
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AStaticMeshActor* Crate = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("G_Crate"), TEXT("Crate"), { TEXT("RS_Seg=7") });
    Crate->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    TestEqual(TEXT("not judged before the sensor reads its tags"), Said.Lines.Num(), 0);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    // Not a tracked actor, not a sensor's host: the registration is what took it in.
    if (!TestTrue(TEXT("precondition: the segmentation sensor registered it, and it is not in the session's tracked actors"),
            Registered.Contains(Crate) && WS->GetTrackedActorCount() == 0 && HeldUnderAnother(WS, Crate, TEXT("Other"))))
    {
        return false;
    }
    if (TestEqual(TEXT("ONE Warning, at its registration"), Said.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...by its path and its internal name (it says: %s)"), *Quoted(Said.Lines[0])),
            Said.Lines[0].Contains(FString::Printf(TEXT("actor '%s' was created at runtime and is exported under 'G_Crate' (untagged)"), *Crate->GetPathName()), ESearchCase::CaseSensitive));
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_LateSeg"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLateArrivalCapTest,
    "RealisticSensors.ActorNames.LateArrival.WarningsAreCapped", TestFlags)

bool FRSActorNamesLateArrivalCapTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("C_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    constexpr int32 Cap = USensorWorldSubsystem::MaxUnnamedSpawnedWarningsLogged;
    constexpr int32 Crowd = Cap + 3;
    // The capped Warnings of the first session, and one more in the second.
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, Cap + 1);
    AddExpectedMessagePlain(LateCapText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture One({ LateUnnamedText });
    FLineCapture CapLine({ LateCapText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LateCap")));

    // A spawner that names nothing.
    for (int32 i = 0; i < Crowd; ++i)
    {
        SpawnActor(Lv.World, *FString::Printf(TEXT("C_Unit%02d"), i), nullptr, { TEXT("RS_Track") });
    }
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("precondition: the session took every one in"), WS->GetTrackedActorCount(), 1 + Crowd);
    TestEqual(TEXT("the cap's worth of Warnings, one per actor"), One.Lines.Num(), Cap);
    if (TestEqual(TEXT("then ONE line saying further ones are not logged one by one"), CapLine.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...with where every one is listed (it says: %s)"), *Quoted(CapLine.Lines[0])),
            CapLine.Lines[0].Contains(FString::Printf(TEXT("than the %d Warnings above say"), Cap)) && CapLine.Lines[0].Contains(TEXT("rs.ActorNames.Check")));
    }
    const FString PastTheCap = FString::Printf(TEXT("'C_Unit%02d'"), Cap);
    TestTrue(TEXT("...the first is named, the one past the cap is not"),
        One.Lines.ContainsByPredicate([](const FString& L) { return L.Contains(TEXT("'C_Unit00'")); })
        && !One.Lines.ContainsByPredicate([&PastTheCap](const FString& L) { return L.Contains(PastTheCap); }));
    WS->StopRecording();

    // The count is the session's: the next start names the crowd in its ONE Warning, and a new
    // arrival is said again.
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Start({ MarkedLevelText });
    TestTrue(TEXT("a second session started"), StartManual(WS, TEXT("ActorNames_LateCap")));
    if (TestEqual(TEXT("the start's Warning"), Start.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...counts the crowd, three by name (it says: %s)"), *Quoted(Start.Lines[0])),
            Start.Lines[0].Contains(FString::Printf(TEXT("created at runtime %d: 'C_Unit00' (untagged), 'C_Unit01' (untagged), 'C_Unit02' (untagged) and %d more"), Crowd, Crowd - 3), ESearchCase::CaseSensitive));
    }
    TestEqual(TEXT("...and says none of them one by one"), One.Lines.Num(), Cap);
    SpawnActor(Lv.World, TEXT("C_Newcomer"), nullptr, { TEXT("RS_Track") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestTrue(FString::Printf(TEXT("a new session counts again: its first arrival is said (%d lines)"), One.Lines.Num()),
        One.Lines.Num() == Cap + 1 && One.Lines.Last().Contains(TEXT("'C_Newcomer'")));
    TestEqual(TEXT("...with no second cap line"), CapLine.Lines.Num(), 1);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_LateCap"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionUnknownMarkTest,
    "RealisticSensors.ActorNames.SessionStart.UnknownMarkSaysSo", TestFlags)

bool FRSActorNamesSessionUnknownMarkTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    SpawnActor(Lv.World, TEXT("K_Added"), TEXT("Front Gate"), { TEXT("RS_Track") });
    // What an older Tag of a class scope could leave: a mark that names a scope, not THE mark.
    Lv.World->GetWorldSettings()->Tags.Add(FName(TEXT("RS_ActorNames=class:Actor")));
    Lv.InitializeForPlay();

    AddExpectedMessagePlain(NotAuditedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_UnknownMark")));
    if (TestEqual(TEXT("ONE Warning"), Warnings.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...that the mark is not the one mark (it says: %s)"), *Quoted(Warnings.Lines[0])),
            Warnings.Lines[0].Contains(NotAuditedText) && Warnings.Lines[0].Contains(TEXT("RS_ActorNames=class:Actor"))
            && Warnings.Lines[0].Contains(TEXT("rs.ActorNames.Unmark")));
    }

    // A level whose mark is not the one mark declared nothing this build can check: an unnamed
    // actor created at runtime that the session takes in later is not said either.
    FLineCapture Late({ LateUnnamedText, LateCapText });
    AActor* Arrival = SpawnActor(Lv.World, TEXT("K_Late"), TEXT("Late"), { TEXT("RS_Track") });
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestTrue(TEXT("precondition: the session took it in, and with the one mark it would be said"),
        WS->GetTrackedActorCount() == 2 && IsUnnamedSpawnedExport(Arrival));
    TestEqual(FString::Printf(TEXT("nothing is said of a late arrival (got: %s)"), *Quoted(FString::Join(Late.Lines, TEXT(" | ")))), Late.Lines.Num(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_UnknownMark"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionRemedyTest,
    "RealisticSensors.ActorNames.SessionStart.RemedyPerProblem", TestFlags)

bool FRSActorNamesSessionRemedyTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // No untagged actor: a refused name, a multi-tagged one, five stale ones, and an untagged
    // child actor — which no Tag can stamp.
    SpawnActor(Lv.World, TEXT("Y_Refused"), TEXT("Romeo"), { TEXT("RS_Track"), TEXT("RS_Name=bad name") });
    SpawnActor(Lv.World, TEXT("Y_Multi"),   TEXT("Mike"),  { TEXT("RS_Track"), TEXT("RS_Name=Mike"), TEXT("RS_Name=Mike2") });
    for (int32 i = 0; i < 5; ++i)
    {
        const FString Tag = FString::Printf(TEXT("RS_Name:Old%d"), i);
        SpawnActor(Lv.World, *FString::Printf(TEXT("Y_Stale%d"), i), *FString::Printf(TEXT("New%d"), i), { TEXT("RS_Track"), *Tag });
    }
    ATestChildActorHost* Host = SpawnActor<ATestChildActorHost>(Lv.World, TEXT("Y_Host"), TEXT("Rig"), { TEXT("RS_Track"), TEXT("RS_Name:Rig") });
    Host->Payload->SetChildActorClass(AActor::StaticClass());
    if (!Host->Payload->GetChildActor()) { Host->Payload->CreateChildActor(); }
    AActor* Child = Host->Payload->GetChildActor();
    if (!TestNotNull(TEXT("the host has its child actor"), Child)) { return false; }
    Child->Tags.Add(FName(TEXT("RS_Track")));
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    if (!TestTrue(TEXT("precondition: the child actor is one the level holds"), Child->IsNetStartupActor())) { return false; }

    // The recorder's own report of the refused name, once (it tracks the actor).
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_Remedy")));
    if (TestEqual(TEXT("ONE Warning"), Warnings.Lines.Num(), 1))
    {
        const FString& W = Warnings.Lines[0];
        for (const TCHAR* Needle : { TEXT("8 placed actor(s) of 9 in scope"),
                                     TEXT("refused 1: 'Y_Refused' (label 'Romeo')"),
                                     TEXT("multi 1: 'Mike' (label 'Mike')"),
                                     // The first three by name, the rest counted.
                                     TEXT("stale 5: 'Old0' (label 'New0'), 'Old1' (label 'New1'), 'Old2' (label 'New2') and 2 more"),
                                     TEXT("no saved tag can name 1: "), TEXT("[a child actor"),
                                     // Each kind's own remedy.
                                     TEXT("Stale, refused, multi: rs.ActorNames.Tag exported restamp rewrites the tag from the label"),
                                     TEXT("An actor no saved tag can name: its reason says how to name it") })
        {
            TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), Needle, *Quoted(W)), W.Contains(Needle, ESearchCase::CaseSensitive));
        }
        TestFalse(TEXT("...and not the stale names past the third"), W.Contains(TEXT("'Old3'")) || W.Contains(TEXT("'Old4'")));
        // Nothing is untagged that a Tag could stamp: its remedy is not offered.
        TestFalse(FString::Printf(TEXT("...and no remedy for a kind that is not there (it says: %s)"), *Quoted(W)),
            W.Contains(TEXT("Untagged: run")) || W.Contains(TEXT("Shared:")));
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_Remedy"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionSharedTest,
    "RealisticSensors.ActorNames.SessionStart.SharedNameIsSaidOnce", TestFlags)

bool FRSActorNamesSessionSharedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // Two TRACKED actors under one name: the ledger's clash Error says it.
    SpawnActor(Lv.World, TEXT("H_TwinA"), TEXT("Twin"), { TEXT("RS_Track"), TEXT("RS_Name:Twin") });
    SpawnActor(Lv.World, TEXT("H_TwinB"), TEXT("Twin"), { TEXT("RS_Track"), TEXT("RS_Name:Twin") });
    // A tracked actor, and one nothing writes under the same name that the audit has a row for (it
    // hosts a Manual sensor that never captures: in the `exported` scope). Before 2026-10-14 only this
    // Warning said that pair — both rows. Now the not-held Warning and the report say it, as a name
    // shared with an actor nothing writes, and this Warning does not say it again. (The audit calls
    // the pair shared_with_unexported: the Manual sensor writes its host's name in its own folder,
    // another namespace than the world session's TrackedActors — owner's decision 2026-10-19, Q-C.)
    AActor* Solo = SpawnActor(Lv.World, TEXT("H_Solo"), TEXT("Solo"), { TEXT("RS_Track"), TEXT("RS_Name:Solo") });
    AActor* Scenery = SpawnActor(Lv.World, TEXT("H_Scenery"), TEXT("Solo"), { TEXT("RS_Name:Solo") });
    UTestSensor* Manual = NewObject<UTestSensor>(Scenery, FName(TEXT("Cam")));
    Manual->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Manual->GetCommonSettings().bExportConfigMetadata = false;
    Scenery->AddInstanceComponent(Manual);
    Manual->RegisterComponent();
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), /*bRestamp*/ false);
        if (!TestTrue(TEXT("precondition: the audit has a shared_with_unexported row for both of the pair"),
                RowOf(Audit, Solo) && RowOf(Audit, Solo)->bSharedWithUnexported
                && RowOf(Audit, Scenery) && RowOf(Audit, Scenery)->bSharedWithUnexported)) { return false; }
    }

    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("shares ONE name with"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Errors({ SharedNameText, TEXT("shares ONE name with") });
    FLineCapture Warnings({ MarkedLevelText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_Shared")));
    if (TestEqual(TEXT("two lines: the collision Error, and the Warning for the name shared with an actor not held"), Errors.Lines.Num(), 2))
    {
        const FString Both = FString::Join(Errors.Lines, TEXT(" | "));
        TestTrue(FString::Printf(TEXT("...'Twin' and 'Solo' with both of its actors (got: %s)"), *Quoted(Both)),
            Both.Contains(TEXT("'Twin'")) && Both.Contains(TEXT("'Solo'")) && Both.Contains(Solo->GetPathName()) && Both.Contains(Scenery->GetPathName()));
    }
    // The report: the twins shared (one namespace, the session root); Solo beside an actor nothing wrote.
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("the twins' name is shared"), CountOf(Report, TEXT("shared_count")), 1);
    TestTrue(TEXT("...and Solo's is shared with the unwritten scenery"),
        OthersOf(UnwrittenSharersOf(Report, TEXT("Solo"), Solo)) == TArray<FString>{ Scenery->GetPathName() });
    // Said once: the marked level's Warning has nothing left to say.
    TestEqual(FString::Printf(TEXT("no Warning about the marked level (got: %s)"), *Quoted(FString::Join(Warnings.Lines, TEXT(" | ")))),
        Warnings.Lines.Num(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_Shared"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionSharedNextSessionTest,
    "RealisticSensors.ActorNames.SessionStart.SharedNameIsSaidAgainNextSession", TestFlags)

bool FRSActorNamesSessionSharedNextSessionTest::RunTest(const FString& Parameters)
{
    // The ledger's clash Error is once per name for the world's life (FRsNameLedger::Note); a marked
    // level's session-start Warning leaves a shared name to it only when it was logged in THIS session
    // (FRsNameLedger::IsClashSaidSince, from the session's GetSessionBeganSeq). So the second session,
    // which logs no Error, names the pair in its Warning.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    SpawnActor(Lv.World, TEXT("H2_TwinA"), TEXT("Twin"), { TEXT("RS_Track"), TEXT("RS_Name:Twin") });
    SpawnActor(Lv.World, TEXT("H2_TwinB"), TEXT("Twin"), { TEXT("RS_Track"), TEXT("RS_Name:Twin") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();

    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Errors({ SharedNameText });
    FLineCapture Warnings({ MarkedLevelText });
    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("ActorNames_SharedNext")));
    TestEqual(TEXT("session 1: the clash Error"), Errors.Lines.Num(), 1);
    TestEqual(FString::Printf(TEXT("...and no Warning about the marked level: the Error said it (got: %s)"),
        *Quoted(FString::Join(Warnings.Lines, TEXT(" | ")))), Warnings.Lines.Num(), 0);
    WS->StopRecording();

    TestTrue(TEXT("session 2 started"), StartManual(WS, TEXT("ActorNames_SharedNext")));
    TestEqual(TEXT("session 2: no second Error"), Errors.Lines.Num(), 1);
    if (TestEqual(TEXT("...so the marked level's Warning says the pair"), Warnings.Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("...under 'Twin' (got: %s)"), *Quoted(Warnings.Lines[0])), Warnings.Lines[0].Contains(TEXT("'Twin'")));
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_SharedNext"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionSegmentationTest,
    "RealisticSensors.ActorNames.SessionStart.SegmentationActorIsUntagged", TestFlags)

bool FRSActorNamesSessionSegmentationTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };

    // A marked level. The camera's host holds to it. A movable RS_Seg actor was added since the
    // level was tagged: it carries no RS_Name.
    AActor* Host = SpawnActor(Lv.World, TEXT("E_Host"), TEXT("SegHost"), { TEXT("RS_Name:SegHost") });
    AStaticMeshActor* Crate = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("E_Crate"), TEXT("Crate"), { TEXT("RS_Seg=7") });
    Crate->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Host);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->Config.bEnableInstanceOutput = true;   // bAutoTrackInstances is on by default
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Host->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();

    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
    // The session start initializes the sensor, which registers the crate — BEFORE the audit.
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_Seg")));
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("precondition: the segmentation sensor registered the crate, and auto-tracked it"),
        Registered.Contains(Crate) && Crate->Tags.Contains(FName(TEXT("RS_Track"))));

    // The sensor added no RS_Name: the actor is what it was, untagged — and is said to be.
    TestEqualSensitive(TEXT("the crate's tags: RS_Track added, no RS_Name"), TagsOf(Crate), FString(TEXT("RS_Seg=7|RS_Track")));
    if (TestEqual(TEXT("ONE Warning"), Warnings.Lines.Num(), 1))
    {
        const FString& W = Warnings.Lines[0];
        for (const TCHAR* Needle : { TEXT("1 placed actor(s) of 2 in scope"), TEXT("untagged 1: 'E_Crate' (label 'Crate')") })
        {
            TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), Needle, *Quoted(W)), W.Contains(Needle, ESearchCase::CaseSensitive));
        }
    }
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestEqual(TEXT("the audit row says untagged"), ProblemsOf(Audit, Crate), FString(TEXT("untagged")));
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_Seg"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLateArrivalFinalWriteTest,
    "RealisticSensors.ActorNames.LateArrival.UnnamedFinalWriteWarns", TestFlags)

bool FRSActorNamesLateArrivalFinalWriteTest::RunTest(const FString& Parameters)
{
    // An unnamed actor created at runtime whose FIRST write is its final record, from its EndPlay
    // inside Destroy(): the name is in the data, so its arrival is still said — only the not-held
    // judgement skips an actor being destroyed.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    FLineCapture Late({ LateUnnamedText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_LateFinalWrite")));
    AActor* Host = SpawnActor(Lv.World, TEXT("LF_Host"), TEXT("Host"), {});
    UTestEndPlayNameWriter* Writer = NewObject<UTestEndPlayNameWriter>(Host);
    Writer->Write = FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, WS->GetCaptureDriver(), *WS);
    Host->AddInstanceComponent(Writer);
    Writer->RegisterComponent();
    if (!TestTrue(TEXT("precondition: the writer has begun play"), Writer->HasBegunPlay())) { return false; }
    TestEqual(TEXT("precondition: nothing said before its write"), Late.Lines.Num(), 0);
    AddExpectedMessagePlain(LateUnnamedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
    Host->Destroy();   // its EndPlay writes its untagged name under the running session

    TestEqual(TEXT("ONE arrival Warning for the unnamed final write"), Late.Lines.Num(), 1);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_LateFinalWrite"));
    return true;
}

// ----------------------------------------------------------------------------
// Fix round on C1 / C2: what "reaches an output" means for the per-name count, and every route by
// which a Group / Manual segmentation sensor can come to register a child
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSessionStartSpawnedSharedTest,
    "RealisticSensors.ActorNames.SessionStart.SpawnedSharedRowsAreNotTheWarningsToSay", TestFlags)

bool FRSActorNamesSessionStartSpawnedSharedTest::RunTest(const FString& Parameters)
{
    // A marked level: the session-start Warning says nothing of a shared row created at runtime
    // (SensorWorldSubsystem's spawned-row skip). The guard: a tracked actor and a captured property
    // tracker, both created at runtime, under one name — the audit calls them shared_with_unexported
    // (Q-A: a tracker and an actor are a Warning, never `shared`), which that Warning says for a
    // placed row, and the live lines say nothing (trackers clash with trackers only, Q-A), so only the
    // skip keeps them out of the Warning. Beside it, two tracked twins (the ledger's clash Error says them) and a tracked actor
    // and an actor nothing exports whose names differ only in case: one name, compared without case
    // — shared_with_unexported, and the not-held Warning says it.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    AActor* TwinA = SpawnActor(Lv.World, TEXT("SS_TwinA"), TEXT("SS_Twin"), { TEXT("RS_Track"), TEXT("RS_Name:SS_Twin") });
    AActor* TwinB = SpawnActor(Lv.World, TEXT("SS_TwinB"), TEXT("SS_Twin"), { TEXT("RS_Track"), TEXT("RS_Name:SS_Twin") });
    AActor* Upper = SpawnActor(Lv.World, TEXT("SS_Case"), TEXT("SS_Case"), { TEXT("RS_Track"), TEXT("RS_Name:SS_Case") });
    AActor* Lower = SpawnActor(Lv.World, TEXT("SS_CaseMarker"), TEXT("ss_case"), { TEXT("RS_Name:ss_case") });
    AActor* Truck = SpawnActor(Lv.World, TEXT("SS_Truck"), TEXT("SS_Truck"), { TEXT("RS_Track"), TEXT("RS_Name:SS_Truck") });
    APropertyTrackerActor* TruckTracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("SS_TruckTracker"), TEXT("SS_Truck"), { TEXT("RS_Name:SS_Truck") });
    WS->RegisterPropertyTracker(TruckTracker);

    AddExpectedErrorPlain(SharedNameText, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("shares ONE name with"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Errors({ SharedNameText });
    FLineCapture NotHeld({ TEXT("shares ONE name with") });
    FLineCapture Warnings({ MarkedLevelText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_SpawnedShared")));
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    for (const AActor* Twin : { TwinA, TwinB })
    {
        const FRsActorNameRow* Row = RowOf(Audit, Twin);
        TestTrue(FString::Printf(TEXT("a spawned twin is a `shared` row (problems: %s)"), *ProblemsOf(Audit, Twin)),
            Row && Row->bSpawned && Row->bShared && Row->HasProblem(false));
    }
    for (const AActor* Pair : { Truck, static_cast<AActor*>(TruckTracker) })
    {
        const FRsActorNameRow* Row = RowOf(Audit, Pair);
        TestTrue(FString::Printf(TEXT("a spawned actor and a spawned captured tracker under one name are shared_with_unexported rows (problems: %s)"), *ProblemsOf(Audit, Pair)),
            Row && Row->bSpawned && !Row->bShared && Row->bSharedWithUnexported);
    }
    const FRsActorNameRow* UpperRow = RowOf(Audit, Upper);
    TestTrue(FString::Printf(TEXT("names that differ only in case are one name: shared_with_unexported (problems: %s)"), *ProblemsOf(Audit, Upper)),
        UpperRow && !UpperRow->bShared && UpperRow->bSharedWithUnexported && UpperRow->SharedWith.Num() == 1
        && UpperRow->SharedWith[0] == Lower->GetPathName());
    TestEqual(FString::Printf(TEXT("the shared-name Error says the twins, once — not the actor and its tracker (got: %s)"), *FString::Join(Errors.Lines, TEXT(" | "))), Errors.Lines.Num(), 1);
    TestTrue(TEXT("...naming their name"), Errors.Lines.Num() == 1 && Errors.Lines[0].Contains(TEXT("SS_Twin")));
    TestEqual(FString::Printf(TEXT("the not-held Warning says the case pair, once (got: %s)"), *FString::Join(NotHeld.Lines, TEXT(" | "))), NotHeld.Lines.Num(), 1);
    TestEqual(FString::Printf(TEXT("the marked level's Warning says none of them, the actor and its tracker included (got: %s)"), *FString::Join(Warnings.Lines, TEXT(" | "))), Warnings.Lines.Num(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_SpawnedShared"));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
