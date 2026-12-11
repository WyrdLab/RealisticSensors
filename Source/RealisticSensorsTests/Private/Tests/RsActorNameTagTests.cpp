// The level mark and the Tag that writes it: Unmark, one undo step, a Tag in a game world, the console
// commands and the command line (-run=RsActorNames). Purpose: RsActorNameTests.cpp.
//
//   ActorNames.LevelMark                  written by a Tag of scope exported ONLY; no other scope
//                                         writes or changes it; rebuilt, not appended; the
//                                         WorldSettings stays "no RS_Name" with no warning; any
//                                         value but `exported` is an unknown mark, said
//   ActorNames.Unmark                     the mark is removed, whatever its value; the package is
//                                         the one to save; refused in a game world
//   ActorNames.TagIsOneUndo               one Tag — its stamps and its mark — is one undo step;
//                                         so is one Unmark; a transaction it could not open is
//                                         not one it closes
//   ActorNames.TagRefusedInAGameWorld     a PIE world's tags are not saved: nothing is written
//   ActorNames.TagNamesTheBuiltDataPackage
//                                         a tag (and an unmark) names the separate built-data
//                                         package of a map it touched: the editor's map save
//                                         writes it with the map
//   ActorNames.Tool.ParseParams           `-run=RsActorNames`: the switches among the engine's
//                                         own; an unknown mode (`tag` is one: the tool reads), an
//                                         unknown scope, `selection`, ANY switch given twice,
//                                         -Restamp / -AllowStale with a mode they do not go with,
//                                         a switch that is nearly one of the tool's: refused,
//                                         -Report still read
//   ActorNames.Tool.ExitCode              0 clean, 1 anything else that was audited, 2 an error,
//                                         no audit or a refused one
//   ActorNames.Tool.ReportJson            the report's fields, and no other
//   ActorNames.Tool.MainWritesTheReportOnRefusal
//                                         arguments that do not parse and a map that is not on
//                                         disk: exit 2, the report written with `error`, the last
//                                         line the verdict
//   ActorNames.Tool.ReportIsWrittenOrTheRunIsRefused
//                                         a clean run whose report cannot be written is exit 2;
//                                         a report left by an earlier run is gone before the new
//                                         one is written
//   ActorNames.ConsoleCommands            rs.ActorNames.Check / .Preview / .Tag / .Unmark: Check
//                                         always ends with a verdict; the listing stops at 40
//                                         rows and says how many more
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.ActorNames.LevelMark+RealisticSensors.ActorNames.Unmark+RealisticSensors.ActorNames.TagIsOneUndo+RealisticSensors.ActorNames.TagRefusedInAGameWorld+RealisticSensors.ActorNames.ConsoleCommands+RealisticSensors.ActorNames.TagNamesTheBuiltDataPackage+RealisticSensors.ActorNames.Tool; Quit"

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
    void ClearMarkTags(const UWorld* World)
    {
        World->GetWorldSettings()->Tags.RemoveAll([](const FName& Tag) { return Tag.ToString().StartsWith(TEXT("RS_")); });
    }
}

// ----------------------------------------------------------------------------
// The level mark
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLevelMarkTest,
    "RealisticSensors.ActorNames.LevelMark", TestFlags)

bool FRSActorNamesLevelMarkTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    AActor* Gate = SpawnActor(Lv.World, TEXT("M_Gate"), TEXT("Gate"), { TEXT("RS_Track") });
    AActor* Post = SpawnActor(Lv.World, TEXT("M_Post"), TEXT("Post"));
    AWorldSettings* Settings = Lv.World->GetWorldSettings();
    FString Mark;
    TestFalse(TEXT("a new level carries no mark"), FRsActorNames::ReadLevelMark(Lv.World, Mark));

    // Only scope `exported` marks. A selection, a class and `all` stamp and mark nothing.
    if (TestNotNull(TEXT("the editor is there to select with"), GEditor))
    {
        GEditor->GetSelectedActors()->Select(Post);
        const FRsActorNameTagResult BySelection = FRsActorNames::TagWorld(Lv.World, TEXT("selection"), false);
        GEditor->GetSelectedActors()->Deselect(Post);
        TestEqualSensitive(TEXT("selection: the actor is stamped"), TagsOf(Post), FString(TEXT("RS_Name:Post")));
        TestFalse(TEXT("selection: the mark is not written"), BySelection.bMarkWritten);
    }
    for (const TCHAR* Scope : { TEXT("class:Actor"), TEXT("all") })
    {
        Gate->Tags.RemoveAll([](const FName& Tag) { return Tag.ToString().StartsWith(TEXT("RS_Name")); });
        const FRsActorNameTagResult NotMarking = FRsActorNames::TagWorld(Lv.World, Scope, false);
        TestTrue(FString::Printf(TEXT("%s: stamps"), Scope), NotMarking.NumTagged == 1 && TagsOf(Gate) == TEXT("RS_Track|RS_Name:Gate"));
        TestFalse(FString::Printf(TEXT("%s: the mark is not written"), Scope), NotMarking.bMarkWritten);
    }
    TestEqual(TEXT("...so the WorldSettings carries no mark"), MarkTagsOf(Lv.World), FString(TEXT("")));

    // Scope exported: ONE tag on the WorldSettings, and its package is one to save.
    Settings->Tags.Add(FName(TEXT("SomethingElse")));
    Lv.World->GetPackage()->SetDirtyFlag(false);
    const FRsActorNameTagResult ByExport = FRsActorNames::TagWorld(Lv.World, TEXT("exported"), false);
    TestTrue(TEXT("exported: the mark is written"), ByExport.bMarkWritten);
    TestEqualSensitive(TEXT("exported: as RS_ActorNames=exported"), MarkTagsOf(Lv.World), FString(TheMark));
    TestTrue(TEXT("exported: the level's package is dirty and named"),
        Lv.World->GetPackage()->IsDirty() && ByExport.PackagesTouched.Contains(Settings->GetPackage()->GetName()));

    // A marked level, and a Tag of any other scope: the mark is as it was. A class no actor has
    // (a typo) is refused, and changes nothing either.
    for (const TCHAR* Scope : { TEXT("class:Actor"), TEXT("all"), TEXT("class:BP_Dron_C") })
    {
        const FRsActorNameTagResult Other = FRsActorNames::TagWorld(Lv.World, Scope, true);
        TestFalse(FString::Printf(TEXT("%s on a marked level: writes no mark"), Scope), Other.bMarkWritten);
        TestEqualSensitive(*FString::Printf(TEXT("%s on a marked level: the mark is as it was"), Scope), MarkTagsOf(Lv.World), FString(TheMark));
    }

    // Read back: it is why a call that names no scope audits `exported`.
    TestTrue(TEXT("the mark reads back"), FRsActorNames::ReadLevelMark(Lv.World, Mark) && Mark == TEXT("exported"));
    const FRsActorNameAudit ByMark = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestTrue(TEXT("...as the scope's source"), ByMark.ScopeSource == ERsActorNameScopeSource::LevelMark && ByMark.Scope.Kind == ERsActorNameScopeKind::Exported);
    // A Tag that changes nothing dirties nothing, and did not write the mark.
    Lv.World->GetPackage()->SetDirtyFlag(false);
    const FRsActorNameTagResult Again = FRsActorNames::TagWorld(Lv.World, FString(), false);
    TestTrue(TEXT("a Tag with nothing to do touches no package"),
        Again.NumTagged == 0 && Again.PackagesTouched.Num() == 0 && !Lv.World->GetPackage()->IsDirty());
    TestFalse(TEXT("...and says it wrote no mark"), Again.bMarkWritten);

    // Rebuilt, not appended: a hand-written one in the other spelling, and an empty one, beside
    // the mark — a Tag leaves exactly the one.
    Settings->Tags.Add(FName(TEXT("rs_actornames:exported")));
    Settings->Tags.Add(FName(TEXT("RS_ActorNames")));
    const FRsActorNameTagResult Rebuilt = FRsActorNames::TagWorld(Lv.World, TEXT("exported"), false);
    TestTrue(TEXT("three tags of the key: the mark is rewritten"), Rebuilt.bMarkWritten);
    TestEqualSensitive(TEXT("...to exactly one"), MarkTagsOf(Lv.World), FString(TheMark));
    TestTrue(TEXT("...and the WorldSettings' other tags are untouched"), Settings->Tags.Contains(FName(TEXT("SomethingElse"))));

    // The mark is NOT an RS_Name tag: the WorldSettings reads as never named, and the resolver
    // has nothing to warn about (a Warning here would fail this test by itself).
    {
        FLineCapture NameLines({ TEXT("malformed RS_Name"), TEXT("not a safe folder name") });
        const FRsNameTags Read = FSensorExportUtils::ReadRsNameTags(Settings, ERsNameTagRead::AllTags);
        TestTrue(TEXT("the marked WorldSettings carries no RS_Name tag"), Read.Status == ERsNameTagStatus::None && Read.TagCount == 0);
        TestEqualSensitive(TEXT("...and is exported under its FName"), FRsNameRegistry::NameForLookup(Settings), Settings->GetName());
        TestEqual(TEXT("...with nothing said"), NameLines.Lines.Num(), 0);
    }

    // Either separator reads.
    ClearMarkTags(Lv.World);
    Settings->Tags.Add(FName(TEXT("RS_ActorNames:exported")));
    TestTrue(TEXT("a ':' mark reads"), FRsActorNames::ReadLevelMark(Lv.World, Mark) && Mark == TEXT("exported")
        && FRsActorNames::AuditWorld(Lv.World, FString(), false).Error.IsEmpty());

    // ONE value. Anything else is a mark this build cannot read: SAID, not guessed — not taken as
    // that scope, not taken as no mark — and a call that names a scope still runs.
    for (const TCHAR* Unknown : { TEXT("RS_ActorNames=everything"), TEXT("RS_ActorNames=selection"), TEXT("RS_ActorNames=all"),
                                  TEXT("RS_ActorNames=class:Actor"), TEXT("RS_ActorNames=") })
    {
        ClearMarkTags(Lv.World);
        Settings->Tags.Add(FName(Unknown));
        const FRsActorNameAudit Refused = FRsActorNames::AuditWorld(Lv.World, FString(), false);
        TestTrue(FString::Printf(TEXT("'%s': refused (error: %s)"), Unknown, *Refused.Error),
            !Refused.Error.IsEmpty() && Refused.Error.Contains(TEXT("RS_ActorNames")) && Refused.Rows.Num() == 0
            && Refused.ScopeSource == ERsActorNameScopeSource::LevelMark);
        const FRsActorNameAudit Named = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestTrue(FString::Printf(TEXT("'%s': a named scope still audits"), Unknown), Named.Error.IsEmpty() && RowOf(Named, Gate));
    }
    return true;
}

// ----------------------------------------------------------------------------
// Unmark
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesUnmarkTest,
    "RealisticSensors.ActorNames.Unmark", TestFlags)

bool FRSActorNamesUnmarkTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    AActor* Gate = SpawnActor(Lv.World, TEXT("K_Gate"), TEXT("Gate"), { TEXT("RS_Track"), TEXT("RS_Name:Gate") });
    AWorldSettings* Settings = Lv.World->GetWorldSettings();
    Settings->Tags.Add(FName(TEXT("SomethingElse")));
    Settings->Tags.Add(FName(TheMark));
    // ...and a mark this build cannot read beside it: Unmark is how that one goes too.
    Settings->Tags.Add(FName(TEXT("RS_ActorNames:class:Actor")));

    Lv.World->GetPackage()->SetDirtyFlag(false);
    const FRsActorNameUnmarkResult Removed = FRsActorNames::UnmarkWorld(Lv.World);
    TestTrue(TEXT("the mark is removed"), Removed.Refusal.IsEmpty() && Removed.bRemoved);
    TestEqual(TEXT("...every tag of the key"), MarkTagsOf(Lv.World), FString(TEXT("")));
    TestTrue(TEXT("...and nothing else of the WorldSettings"), Settings->Tags.Contains(FName(TEXT("SomethingElse"))));
    TestTrue(FString::Printf(TEXT("...and the package to save is dirty and named (got: %s)"), *FString::Join(Removed.PackagesTouched, TEXT(", "))),
        Lv.World->GetPackage()->IsDirty() && Removed.PackagesTouched.Num() == 1 && Removed.PackagesTouched[0] == Settings->GetPackage()->GetName());
    TestEqualSensitive(TEXT("no actor's tags change"), TagsOf(Gate), FString(TEXT("RS_Track|RS_Name:Gate")));
    FString Mark;
    TestFalse(TEXT("the level carries no mark now"), FRsActorNames::ReadLevelMark(Lv.World, Mark));

    // Again: nothing to remove, nothing dirtied, and not an error.
    Lv.World->GetPackage()->SetDirtyFlag(false);
    const FRsActorNameUnmarkResult Nothing = FRsActorNames::UnmarkWorld(Lv.World);
    TestTrue(TEXT("no mark: nothing changes"),
        Nothing.Refusal.IsEmpty() && !Nothing.bRemoved && Nothing.PackagesTouched.Num() == 0 && !Lv.World->GetPackage()->IsDirty());

    // A game world's WorldSettings is not saved: refused.
    FGameLevel Game;
    Game.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Game.InitializeForPlay();
    const FRsActorNameUnmarkResult Refused = FRsActorNames::UnmarkWorld(Game.World);
    TestTrue(FString::Printf(TEXT("a game world: refused (it says: %s)"), *Refused.Refusal),
        Refused.Refusal.Contains(TEXT("game world")) && !Refused.bRemoved);
    TestEqualSensitive(TEXT("...and its mark is as it was"), MarkTagsOf(Game.World), FString(TheMark));

    // A level that lists a sublevel whose file was missing when it was opened: an unmark is
    // followed by a save of the map, which would write the level without the sublevel. Refused.
    {
        FEditorLevel Holed;
        Holed.World->GetWorldSettings()->Tags.Add(FName(TheMark));
        ULevelStreamingDynamic* Dropped = NewObject<ULevelStreamingDynamic>(Holed.World);
        Dropped->SetWorldAssetByPackageName(FName(TEXT("/Game/_RsActorNamesDroppedSublevel")));
        const FRsActorNameUnmarkResult Held = FRsActorNames::UnmarkWorld(Holed.World);
        TestTrue(FString::Printf(TEXT("a dropped sublevel: the unmark is refused (it says: %s)"), *Held.Refusal),
            !Held.bRemoved && Held.PackagesTouched.Num() == 0 && Held.Refusal.Contains(TEXT("/Game/_RsActorNamesDroppedSublevel"))
            && Held.Refusal.Contains(TEXT("a save now would write the level without them")));
        TestEqualSensitive(TEXT("...and the mark is as it was"), MarkTagsOf(Holed.World), FString(TheMark));
        Dropped->MarkAsGarbage();
    }

    // As Blueprint and Python call it (what Content/Python/tag_actor_names.py --unmark runs): JSON.
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    TSharedPtr<FJsonObject> Reply = ParseJson(URsActorNameLibrary::UnmarkLevel(Lv.World));
    TestTrue(TEXT("UnmarkLevel: removed, not refused, and the package to save"),
        Reply.IsValid() && Reply->GetBoolField(TEXT("removed")) && Reply->GetStringField(TEXT("refused")).IsEmpty()
        && Reply->GetArrayField(TEXT("packages_touched")).Num() == 1
        && Reply->GetArrayField(TEXT("packages_touched"))[0]->AsString() == Lv.World->GetPackage()->GetName());
    TestEqual(TEXT("...and the mark is gone"), MarkTagsOf(Lv.World), FString(TEXT("")));
    Reply = ParseJson(URsActorNameLibrary::UnmarkLevel(Game.World));
    TestTrue(TEXT("UnmarkLevel in a game world: refused, in the JSON"),
        Reply.IsValid() && !Reply->GetBoolField(TEXT("removed")) && Reply->GetStringField(TEXT("refused")).Contains(TEXT("game world"))
        && Reply->GetArrayField(TEXT("packages_touched")).Num() == 0);
    return true;
}

// ----------------------------------------------------------------------------
// One Tag is one undo step
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesUndoTest,
    "RealisticSensors.ActorNames.TagIsOneUndo", TestFlags)

bool FRSActorNamesUndoTest::RunTest(const FString& Parameters)
{
    // NOTE: needs the editor's transaction buffer. An editor without one cannot run this test,
    // and says so rather than pass.
    if (!GEditor || !GEditor->Trans || !GEditor->CanTransact())
    {
        AddError(TEXT("this editor has no usable transaction buffer: the undo of a Tag cannot be tested here"));
        return false;
    }
    FEditorLevel Lv;
    AActor* A = SpawnActor(Lv.World, TEXT("Z_A"), TEXT("Alpha"), { TEXT("RS_Track") });
    AActor* B = SpawnActor(Lv.World, TEXT("Z_B"), TEXT("Bravo"), { TEXT("RS_Track"), TEXT("RS_Name:Old") });
    GEditor->ResetTransaction(FText::FromString(TEXT("RealisticSensors.ActorNames.TagIsOneUndo: start")));

    // One Tag: two stamps and the mark. ONE entry in the undo history.
    const int32 Before = GEditor->Trans->GetQueueLength();
    const FRsActorNameTagResult Tagged = FRsActorNames::TagWorld(Lv.World, TEXT("exported"), /*bRestamp*/ true);
    TestTrue(TEXT("precondition: the Tag stamped both and marked the level"),
        Tagged.NumTagged == 2 && Tagged.bMarkWritten && TagsOf(A) == TEXT("RS_Track|RS_Name:Alpha") && TagsOf(B) == TEXT("RS_Track|RS_Name:Bravo")
        && MarkTagsOf(Lv.World) == TheMark);
    if (TestEqual(TEXT("one Tag is ONE undo step"), GEditor->Trans->GetQueueLength() - Before, 1))
    {
        TestTrue(TEXT("the undo ran"), GEditor->UndoTransaction());
        TestEqualSensitive(TEXT("undone: the untagged actor is untagged again"), TagsOf(A), FString(TEXT("RS_Track")));
        TestEqualSensitive(TEXT("undone: the restamped actor carries its old name"), TagsOf(B), FString(TEXT("RS_Track|RS_Name:Old")));
        TestEqual(TEXT("undone: the level is not marked"), MarkTagsOf(Lv.World), FString(TEXT("")));
    }

    // A Tag with nothing to do leaves nothing in the history.
    FRsActorNames::TagWorld(Lv.World, TEXT("exported"), /*bRestamp*/ true);
    const int32 AfterTag = GEditor->Trans->GetQueueLength();
    FRsActorNames::TagWorld(Lv.World, TEXT("exported"), /*bRestamp*/ true);
    TestEqual(TEXT("a Tag that changes nothing is no undo step"), GEditor->Trans->GetQueueLength(), AfterTag);

    // One Unmark is one step too.
    const FRsActorNameUnmarkResult Unmarked = FRsActorNames::UnmarkWorld(Lv.World);
    TestTrue(TEXT("precondition: the mark is removed"), Unmarked.bRemoved && MarkTagsOf(Lv.World).IsEmpty());
    if (TestEqual(TEXT("one Unmark is ONE undo step"), GEditor->Trans->GetQueueLength() - AfterTag, 1))
    {
        TestTrue(TEXT("the undo ran"), GEditor->UndoTransaction());
        TestEqualSensitive(TEXT("undone: the level is marked again"), MarkTagsOf(Lv.World), FString(TheMark));
    }

    // A transaction this call could NOT open is not one it closes. While the editor loads a
    // package it opens no transaction (CanTransact) — and "end transaction" would close whatever
    // is open: here, someone else's.
    GEditor->BeginTransaction(FText::FromString(TEXT("RealisticSensors.ActorNames.TagIsOneUndo: an outer transaction")));
    UE::SetIsEditorLoadingPackage(true);
    const FRsActorNameUnmarkResult DuringLoad = FRsActorNames::UnmarkWorld(Lv.World);
    UE::SetIsEditorLoadingPackage(false);
    TestTrue(TEXT("precondition: the Unmark ran, with a mark to remove"), DuringLoad.bRemoved);
    TestTrue(TEXT("the outer transaction is still open"), GEditor->Trans->IsActive());
    GEditor->EndTransaction();
    TestFalse(TEXT("...and is closed by the one who opened it"), GEditor->Trans->IsActive());

    // The history holds this level's objects: it goes before the level does.
    GEditor->ResetTransaction(FText::FromString(TEXT("RealisticSensors.ActorNames.TagIsOneUndo: end")));
    return true;
}

// ----------------------------------------------------------------------------
// A Tag in a game world
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesTagGameWorldTest,
    "RealisticSensors.ActorNames.TagRefusedInAGameWorld", TestFlags)

bool FRSActorNamesTagGameWorldTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    AActor* Placed = SpawnActor(Lv.World, TEXT("T_Placed"), TEXT("Gate"), { TEXT("RS_Track") });
    Lv.InitializeForPlay();

    const TSharedPtr<FJsonObject> Reply = ParseJson(URsActorNameLibrary::TagActorNames(Lv.World, TEXT("exported"), false));
    if (!TestTrue(TEXT("TagActorNames replies JSON"), Reply.IsValid())) { return false; }
    FString Refused;
    TestTrue(FString::Printf(TEXT("refused, and it says why (it says: %s)"), *Reply->GetStringField(TEXT("refused"))),
        Reply->TryGetStringField(TEXT("refused"), Refused) && Refused.Contains(TEXT("game world")));
    TestEqual(TEXT("nothing tagged"), static_cast<int32>(Reply->GetNumberField(TEXT("tagged"))), 0);
    TestFalse(TEXT("no mark written"), Reply->GetBoolField(TEXT("mark_written")));
    TestEqual(TEXT("no package touched"), Reply->GetArrayField(TEXT("packages_touched")).Num(), 0);
    TestEqualSensitive(TEXT("the actor's tags are as they were"), TagsOf(Placed), FString(TEXT("RS_Track")));
    TestEqual(TEXT("the WorldSettings carries no mark"), MarkTagsOf(Lv.World), FString(TEXT("")));
    // The audit itself still ran: the reply says what is wrong.
    TestEqual(TEXT("the reply carries the audit"), Reply->GetStringField(TEXT("verdict")), FString(TEXT("problems")));
    return true;
}

// ----------------------------------------------------------------------------
// The console commands
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesConsoleTest,
    "RealisticSensors.ActorNames.ConsoleCommands", TestFlags)

bool FRSActorNamesConsoleTest::RunTest(const FString& Parameters)
{
    /** What a command printed, line by line: the device it is run with, not the log. */
    struct FConsoleOutput : public FOutputDevice
    {
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override { Lines.Add(V); }
        int32 Containing(const TCHAR* Needle) const
        {
            int32 N = 0;
            for (const FString& Line : Lines) { N += Line.Contains(Needle) ? 1 : 0; }
            return N;
        }
        FString First() const { return Lines.Num() ? Lines[0] : FString(); }
        FString Last() const { return Lines.Num() ? Lines.Last() : FString(); }
        FString All() const { return FString::Join(Lines, TEXT(" / ")); }
        TArray<FString> Lines;
    };
    auto Run = [](UWorld* World, const TCHAR* Command)
    {
        FConsoleOutput Out;
        IConsoleManager::Get().ProcessUserConsoleInput(Command, Out, World);
        return Out;
    };

    FEditorLevel Lv;
    constexpr int32 Bare = 45;
    TArray<AActor*> Actors;
    for (int32 i = 0; i < Bare; ++i)
    {
        Actors.Add(SpawnActor(Lv.World, *FString::Printf(TEXT("Cmd_%02d"), i), *FString::Printf(TEXT("Post %02d"), i), { TEXT("RS_Track") }));
    }
    AActor* Stale = SpawnActor(Lv.World, TEXT("Cmd_Stale"), TEXT("Winch"), { TEXT("RS_Track"), TEXT("RS_Name:Hoist") });

    // Check: the listing, capped at 40 rows with the rest counted, and ONE final line.
    FConsoleOutput Check = Run(Lv.World, TEXT("rs.ActorNames.Check exported"));
    TestTrue(FString::Printf(TEXT("Check says the counts (it says: %s)"), *Check.First()),
        Check.First().Contains(TEXT("scope exported (the argument)"))
        && Check.First().Contains(FString::Printf(TEXT("untagged %d"), Bare)) && Check.First().Contains(TEXT("stale 1")));
    TestEqual(TEXT("Check lists 40 rows"), Check.Containing(TEXT("exported as")), 40);
    TestEqual(TEXT("...and says how many more"), Check.Containing(TEXT("6 more")), 1);
    TestEqualSensitive(TEXT("Check ends with the verdict"), Check.Last(), FString(TEXT("[ActorNames] problems")));
    TestEqualSensitive(TEXT("Check changed nothing"), TagsOf(Actors[0]), FString(TEXT("RS_Track")));

    // Whatever happens, the LAST line of a Check is a verdict: an unknown scope, a class no actor
    // has, an argument list that does not parse.
    FConsoleOutput Bad = Run(Lv.World, TEXT("rs.ActorNames.Check everything"));
    TestTrue(FString::Printf(TEXT("an unknown scope is refused (it says: %s)"), *Bad.All()),
        Bad.Containing(TEXT("refused: unknown scope 'everything'")) == 1 && Bad.Last() == TEXT("[ActorNames] refused"));
    FConsoleOutput NoClass = Run(Lv.World, TEXT("rs.ActorNames.Check class:BP_Dron_C"));
    TestTrue(FString::Printf(TEXT("a class no actor has is refused (it says: %s)"), *NoClass.All()),
        NoClass.Containing(TEXT("no actor of class 'BP_Dron_C'")) == 1 && NoClass.Last() == TEXT("[ActorNames] refused"));
    FConsoleOutput Two = Run(Lv.World, TEXT("rs.ActorNames.Check all exported"));
    TestTrue(FString::Printf(TEXT("two scopes are refused, and the last line still is a verdict (it says: %s)"), *Two.All()),
        Two.Containing(TEXT("one scope, please")) == 1 && Two.Lines.Num() == 2 && Two.Last() == TEXT("[ActorNames] refused"));

    // Preview: the plan, and nothing changes.
    FConsoleOutput Preview = Run(Lv.World, TEXT("rs.ActorNames.Preview exported restamp"));
    TestTrue(FString::Printf(TEXT("Preview says the plan (it says: %s)"), *Preview.First()),
        Preview.First().Contains(FString::Printf(TEXT("Plan (restamp): stamp %d, blocked 0"), Bare + 1)));
    TestEqual(TEXT("...row by row"), Preview.Containing(TEXT("-> stamp RS_Name:Post_")), 40);
    TestTrue(TEXT("Preview changed nothing"), TagsOf(Actors[0]) == TEXT("RS_Track") && TagsOf(Stale) == TEXT("RS_Track|RS_Name:Hoist") && MarkTagsOf(Lv.World).IsEmpty());

    // Tag of another scope: stamps, and leaves the mark alone.
    FConsoleOutput TagOne = Run(Lv.World, TEXT("rs.ActorNames.Tag class:NoSuchClass"));
    TestTrue(TEXT("Tag of a class no actor has is refused"), TagOne.Lines.Num() == 1 && TagOne.Last().Contains(TEXT("refused: no actor of class")));

    // Tag: stamps, marks, and says that nothing is saved.
    FConsoleOutput Tag = Run(Lv.World, TEXT("rs.ActorNames.Tag"));
    TestTrue(FString::Printf(TEXT("Tag says what it did and that it is not saved (it says: %s)"), *Tag.Last()),
        Tag.Last().Contains(FString::Printf(TEXT("%d actor(s) tagged"), Bare))
        && Tag.Last().Contains(TEXT("the level is now marked RS_ActorNames=exported")) && Tag.Last().Contains(TEXT("NOT SAVED"))
        && Tag.Last().Contains(Lv.World->GetPackage()->GetName()));
    TestEqualSensitive(TEXT("Tag stamped"), TagsOf(Actors[7]), FString(TEXT("RS_Track|RS_Name:Post_07")));
    TestEqualSensitive(TEXT("...not the stale one, without restamp"), TagsOf(Stale), FString(TEXT("RS_Track|RS_Name:Hoist")));
    TestEqualSensitive(TEXT("...and marked the level"), MarkTagsOf(Lv.World), FString(TheMark));
    FConsoleOutput TagAgain = Run(Lv.World, TEXT("rs.ActorNames.Tag"));
    TestTrue(FString::Printf(TEXT("a Tag with nothing to do says so (it says: %s)"), *TagAgain.Last()),
        TagAgain.Last().Contains(TEXT("0 actor(s) tagged")) && TagAgain.Last().Contains(TEXT("carried its mark already"))
        && TagAgain.Last().Contains(TEXT("nothing to save")));

    // The mark is why a Check that names no scope says "the level's mark"; what is left is the stale name.
    FConsoleOutput Marked = Run(Lv.World, TEXT("rs.ActorNames.Check"));
    TestTrue(FString::Printf(TEXT("Check with no scope says the level's mark is why (it says: %s)"), *Marked.First()),
        Marked.First().Contains(TEXT("scope exported (the level's mark)")));
    TestEqualSensitive(TEXT("...and one stale name is a problem"), Marked.Last(), FString(TEXT("[ActorNames] problems")));
    FConsoleOutput Allowed = Run(Lv.World, TEXT("rs.ActorNames.Check allowstale"));
    TestEqualSensitive(TEXT("...unless stale is allowed"), Allowed.Last(), FString(TEXT("[ActorNames] clean")));
    TestEqual(TEXT("...and it is still listed"), Allowed.Containing(TEXT("Cmd_Stale")), 1);

    // Unmark: the mark goes, and the command says which package to save.
    FConsoleOutput Unmark = Run(Lv.World, TEXT("rs.ActorNames.Unmark"));
    TestTrue(FString::Printf(TEXT("Unmark says the mark is removed and what to save (it says: %s)"), *Unmark.All()),
        Unmark.Lines.Num() == 1 && Unmark.Last().Contains(TEXT("mark is removed")) && Unmark.Last().Contains(TEXT("NOT SAVED"))
        && Unmark.Last().Contains(Lv.World->GetPackage()->GetName()));
    TestEqual(TEXT("...and it is"), MarkTagsOf(Lv.World), FString(TEXT("")));
    FConsoleOutput UnmarkAgain = Run(Lv.World, TEXT("rs.ActorNames.Unmark"));
    TestTrue(TEXT("Unmark with no mark says so"), UnmarkAgain.Lines.Num() == 1 && UnmarkAgain.Last().Contains(TEXT("carries no mark")));
    FConsoleOutput Unmarked = Run(Lv.World, TEXT("rs.ActorNames.Check"));
    TestTrue(TEXT("...and a Check that names no scope is back to the default"), Unmarked.First().Contains(TEXT("scope exported (the default)")));

    // In a game world Tag and Unmark are refused, with the reason; Check still runs, and lists a
    // spawned actor as one.
    FGameLevel Game;
    AActor* Placed = SpawnActor(Game.World, TEXT("Cmd_Placed"), TEXT("Gate"), { TEXT("RS_Track"), TEXT("RS_Name:Gate") });
    Game.InitializeForPlay();
    SpawnActor(Game.World, TEXT("Cmd_Spawned"), TEXT("Drone"), { TEXT("RS_Track") });
    FConsoleOutput Refused = Run(Game.World, TEXT("rs.ActorNames.Tag"));
    TestTrue(FString::Printf(TEXT("Tag in a game world is refused (it says: %s)"), *Refused.All()),
        Refused.Lines.Num() == 1 && Refused.Lines[0].Contains(TEXT("refused")) && Refused.Lines[0].Contains(TEXT("game world")));
    FConsoleOutput UnmarkRefused = Run(Game.World, TEXT("rs.ActorNames.Unmark"));
    TestTrue(TEXT("Unmark in a game world is refused"),
        UnmarkRefused.Lines.Num() == 1 && UnmarkRefused.Lines[0].Contains(TEXT("refused")) && UnmarkRefused.Lines[0].Contains(TEXT("game world")));
    TestEqualSensitive(TEXT("...and nothing is written"), TagsOf(Placed), FString(TEXT("RS_Track|RS_Name:Gate")));
    FConsoleOutput GameCheck = Run(Game.World, TEXT("rs.ActorNames.Check"));
    TestTrue(FString::Printf(TEXT("Check in a game world lists the spawned actor as spawned (it says: %s)"), *GameCheck.All()),
        GameCheck.Containing(TEXT("Cmd_Spawned' exported as 'Cmd_Spawned', spawned at runtime: untagged")) == 1);
    TestTrue(TEXT("...and says nothing is planned there"), GameCheck.First().Contains(TEXT("Plan (none:")));
    TestEqualSensitive(TEXT("...and its untagged name is a problem"), GameCheck.Last(), FString(TEXT("[ActorNames] problems")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesBuiltDataTest,
    "RealisticSensors.ActorNames.TagNamesTheBuiltDataPackage", TestFlags)

bool FRSActorNamesBuiltDataTest::RunTest(const FString& Parameters)
{
    // The editor's map save writes a map's separate built-data package with the map, changed or
    // not. Whoever saves what a tag touched has to know which package that is: the tag says.
    FEditorLevel Lv;
    SpawnActor(Lv.World, TEXT("B_Bare"), TEXT("Bare"), { TEXT("RS_Track") });
    FRsActorNameTagResult Tag = FRsActorNames::TagWorld(Lv.World, FString(), false);
    TestTrue(TEXT("a level with no built data: nothing named"), Tag.Refusal.IsEmpty() && Tag.NumTagged == 1 && Tag.BuiltData.Num() == 0);
    TSharedPtr<FJsonObject> Reply = ParseJson(Tag.ToJson());
    TestTrue(TEXT("...and the JSON carries the field, empty"), Reply.IsValid() && Reply->HasField(TEXT("built_data")) && Reply->GetArrayField(TEXT("built_data")).Num() == 0);

    // Built data in a package of its own.
    UPackage* BuiltPackage = CreatePackage(TEXT("/Temp/RsActorNamesTest_BuiltData"));
    Lv.World->PersistentLevel->MapBuildData = NewObject<UMapBuildDataRegistry>(BuiltPackage, TEXT("RsActorNamesTest_BuiltData"));
    AActor* Other = SpawnActor(Lv.World, TEXT("B_Other"), TEXT("Other"), { TEXT("RS_Track") });
    // The audit says it before anything is tagged...
    const FRsActorNameAudit BeforeTag = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestTrue(TEXT("the audit names the map's built-data package"),
        BeforeTag.Levels.Num() == 1 && BeforeTag.Levels[0].BuiltData == TEXT("/Temp/RsActorNamesTest_BuiltData"));
    // ...and the tag says it for the map it touched.
    Tag = FRsActorNames::TagWorld(Lv.World, FString(), false);
    if (TestTrue(TEXT("a touched map with separate built data: it is named"), Tag.NumTagged == 1 && Tag.BuiltData.Num() == 1))
    {
        TestEqualSensitive(TEXT("...the map"), Tag.BuiltData[0].Map, Lv.World->GetPackage()->GetName());
        TestEqualSensitive(TEXT("...and the package its built data is in"), Tag.BuiltData[0].Package, FString(TEXT("/Temp/RsActorNamesTest_BuiltData")));
    }
    Reply = ParseJson(Tag.ToJson());
    TestTrue(TEXT("...in the JSON too"),
        Reply.IsValid() && Reply->GetArrayField(TEXT("built_data")).Num() == 1
        && Reply->GetArrayField(TEXT("built_data"))[0]->AsObject()->GetStringField(TEXT("package")) == TEXT("/Temp/RsActorNamesTest_BuiltData"));
    // A tag that touches nothing names nothing: no map is saved, so no built data is written.
    Tag = FRsActorNames::TagWorld(Lv.World, FString(), false);
    TestTrue(TEXT("nothing touched: nothing named"), Tag.PackagesTouched.Num() == 0 && Tag.BuiltData.Num() == 0);
    // An unmark touches the map: the same package is named.
    const FRsActorNameUnmarkResult Unmark = FRsActorNames::UnmarkWorld(Lv.World);
    TestTrue(TEXT("an unmark names it too"), Unmark.bRemoved && Unmark.BuiltData.Num() == 1 && Unmark.BuiltData[0].Package == TEXT("/Temp/RsActorNamesTest_BuiltData"));
    Lv.World->PersistentLevel->MapBuildData = nullptr;
    (void)Other;
    return true;
}

// ----------------------------------------------------------------------------
// The command line (-run=RsActorNames): what can be tested without a level on disk
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesToolParseTest,
    "RealisticSensors.ActorNames.Tool.ParseParams", TestFlags)

bool FRSActorNamesToolParseTest::RunTest(const FString& Parameters)
{
    FRsActorNamesToolArgs A;
    FString Error;
    // The whole line, as the engine hands it over: the project, -run= and its own switches —
    // which are skipped, not refused.
    TestTrue(FString::Printf(TEXT("a full line parses (it says: %s)"), *Error),
        FRsActorNamesTool::ParseParams(
            TEXT("D:\\P\\P.uproject -run=RsActorNames -Map=/Game/Maps/A -Mode=preview -Scope=class:BP_Thing_C -Restamp "
                 "-Report=\"D:\\out dir\\r.json\" -unattended -nullrhi -nosplash -nosound -NoLiveCoding -stdout "
                 "-FullStdOutLogOutput -AllowStdOutLogVerbosity -log -abslog=D:\\x.log "
                 // Engine switches that merely resemble this tool's are the engine's.
                 "-ReportExportPath=D:\\reports -Mods=A,B -export -restart -Mapping=1 -Reprot=x "
                 "-ini:Engine:[/Script/Engine.Engine]:bSmoothFrameRate=False"), A, Error));
    TestEqualSensitive(TEXT("map"), A.Map, FString(TEXT("/Game/Maps/A")));
    TestTrue(TEXT("mode preview"), A.Mode == ERsActorNamesToolMode::Preview);
    TestEqualSensitive(TEXT("scope, its class as written"), A.Scope, FString(TEXT("class:BP_Thing_C")));
    TestTrue(TEXT("restamp, not allowstale"), A.bRestamp && !A.bAllowStale);
    TestEqualSensitive(TEXT("the report file, quotes off and the space kept"), A.ReportFile, FString(TEXT("D:\\out dir\\r.json")));

    TestTrue(TEXT("a mode in another case, and -AllowStale with check"),
        FRsActorNamesTool::ParseParams(TEXT("-map=/Game/A -mode=CHECK -allowstale"), A, Error)
        && A.Mode == ERsActorNamesToolMode::Check && A.bAllowStale && A.Scope.IsEmpty() && A.ReportFile.IsEmpty());

    struct FRefused { const TCHAR* Params; const TCHAR* Says; };
    const FRefused Refused[] = {
        { TEXT("-Mode=check -Report=R.json"),                                   TEXT("no -Map=") },
        { TEXT("-Map=/Game/A -Report=R.json"),                                  TEXT("no -Mode=") },
        { TEXT("-Map=/Game/A -Mode=fix -Report=R.json"),                        TEXT("unknown mode 'fix'") },
        // This tool reads: the modes that wrote are gone, and it says where tagging is.
        { TEXT("-Map=/Game/A -Mode=tag -Report=R.json"),                        TEXT("tag_actor_names.py") },
        { TEXT("-Map=/Game/A -Mode=unmark -Report=R.json"),                     TEXT("unknown mode 'unmark'") },
        { TEXT("-Map=/Game/A -Mode=check -Scope=everything -Report=R.json"),    TEXT("unknown scope 'everything'") },
        { TEXT("-Map=/Game/A -Mode=check -Scope= -Report=R.json"),              TEXT("unknown scope ''") },
        { TEXT("-Map=/Game/A -Mode=check -Scope=selection -Report=R.json"),     TEXT("nothing is selected on a command line") },
        // ANY of the six given twice.
        { TEXT("-Map=/Game/A -Map=/Game/B -Mode=check -Report=R.json"),         TEXT("-Map is given more than once") },
        { TEXT("-Map=/Game/A -Mode=check -Mode=preview -Report=R.json"),        TEXT("-Mode is given more than once") },
        { TEXT("-Map=/Game/A -Mode=check -Scope=all -Scope=exported -Report=R.json"), TEXT("-Scope is given more than once") },
        { TEXT("-Map=/Game/A -Mode=check -Report=Q.json -Report=R.json"),       TEXT("-Report is given more than once") },
        { TEXT("-Map=/Game/A -Mode=preview -Restamp -restamp -Report=R.json"),  TEXT("-Restamp is given more than once") },
        { TEXT("-Map=/Game/A -Mode=check -AllowStale -AllowStale -Report=R.json"), TEXT("-AllowStale is given more than once") },
        { TEXT("-Map=/Game/A -Mode=check -Restamp -Report=R.json"),             TEXT("-Restamp goes with") },
        { TEXT("-Map=/Game/A -Mode=preview -AllowStale -Report=R.json"),        TEXT("-AllowStale goes with") },
        // A switch ONE edit away from one of this tool's is a typo, not the engine's: a letter
        // dropped, added or changed.
        { TEXT("-Map=/Game/A -Mode=check -Scop=all -Report=R.json"),            TEXT("unknown switch -Scop: did you mean -Scope?") },
        { TEXT("-Maps=/Game/A -Map=/Game/A -Mode=check -Report=R.json"),        TEXT("unknown switch -Maps: did you mean -Map?") },
        { TEXT("-Map=/Game/A -Mode=preview -Restmp -Report=R.json"),            TEXT("unknown switch -Restmp: did you mean -Restamp?") },
        { TEXT("-Map=/Game/A -Mode=check -AllowStal -Report=R.json"),           TEXT("unknown switch -AllowStal: did you mean -AllowStale?") },
        { TEXT("-Map=/Game/A -Mod=check -Report=R.json"),                       TEXT("unknown switch -Mod: did you mean -Mode?") },
        { TEXT("-Map=/Game/A -Mode=check -Report=R.json -Repord=S.json"),       TEXT("unknown switch -Repord: did you mean -Report?") },
        { TEXT("-Map=/Game/A -Mode=check -Report=R.json -Scopes=all"),          TEXT("unknown switch -Scopes: did you mean -Scope?") },
    };
    for (const FRefused& Case : Refused)
    {
        Error.Reset();
        const bool bParsed = FRsActorNamesTool::ParseParams(Case.Params, A, Error);
        TestTrue(FString::Printf(TEXT("refused: %s (it says: %s)"), Case.Params, *Error), !bParsed && Error.Contains(Case.Says));
        // A refused run still writes its report: the file's name has to survive the refusal.
        TestEqualSensitive(FString::Printf(TEXT("...and -Report is still read: %s"), Case.Params), A.ReportFile, FString(TEXT("R.json")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesToolExitCodeTest,
    "RealisticSensors.ActorNames.Tool.ExitCode", TestFlags)

bool FRSActorNamesToolExitCodeTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    AActor* Lamp = SpawnActor(Lv.World, TEXT("E_Lamp"), TEXT("Lamp"), { TEXT("RS_Track"), TEXT("RS_Name:Lamp") });
    const FRsActorNameAudit Clean = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    Lamp->SetActorLabel(TEXT("Lantern"), /*bMarkDirty*/ false);
    const FRsActorNameAudit Stale = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    const FRsActorNameAudit StaleAllowed = FRsActorNames::AuditWorld(Lv.World, FString(), false, /*bAllowStale*/ true);
    const FRsActorNameAudit Refused = FRsActorNames::AuditWorld(Lv.World, TEXT("class:NoSuchClass"), false);
    FRsActorNameAudit Incomplete = Clean;
    Incomplete.NotLoadedSublevels = 1;
    if (!TestTrue(TEXT("precondition: the four audits are what they are called"),
            Clean.IsClean() && !Stale.IsClean() && StaleAllowed.IsClean() && !Refused.Error.IsEmpty()))
    {
        return false;
    }

    auto With = [](const FRsActorNameAudit& Audit, const TCHAR* Error = TEXT(""))
    {
        FRsActorNamesToolRun Run;
        Run.Audit = Audit;
        Run.bHasAudit = true;
        Run.Error = Error;
        return Run;
    };
    TestEqual(TEXT("a clean audit: 0"), With(Clean).GetExitCode(), 0);
    TestEqual(TEXT("...and its verdict"), FString(With(Clean).GetVerdict()), FString(TEXT("clean")));
    TestEqual(TEXT("an audit with a problem: 1"), With(Stale).GetExitCode(), 1);
    TestEqual(TEXT("stale, allowed: 0"), With(StaleAllowed).GetExitCode(), 0);
    TestEqual(TEXT("part of the level not loaded: 1, never 0"), With(Incomplete).GetExitCode(), 1);
    TestEqual(TEXT("a refused audit: 2"), With(Refused).GetExitCode(), 2);
    TestEqual(TEXT("an error (a part of the level that did not load) beside a clean audit: 2"), With(Clean, TEXT("did not load")).GetExitCode(), 2);
    TestEqual(TEXT("...and its verdict is not the audit's"), FString(With(Clean, TEXT("did not load")).GetVerdict()), FString(TEXT("refused")));
    TestEqual(TEXT("no audit at all: 2"), FRsActorNamesToolRun().GetExitCode(), 2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesToolReportTest,
    "RealisticSensors.ActorNames.Tool.ReportJson", TestFlags)

bool FRSActorNamesToolReportTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    SpawnActor(Lv.World, TEXT("R_Bare"), TEXT("Bare"), { TEXT("RS_Track") });
    const FRsActorNameAudit Problems = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    if (!TestFalse(TEXT("precondition: the level has a problem"), Problems.IsClean())) { return false; }

    FRsActorNamesToolRun Run;
    Run.Map = TEXT("/Game/Maps/A");
    Run.Mode = TEXT("check");
    FRsActorNamesToolLevel Level;
    Level.Package = TEXT("/Game/Maps/A");
    Level.bPartitioned = true;
    Level.bExternalActors = true;
    Level.ActorPackagesLoaded = 7;
    Level.Actors = 9;
    Run.Levels.Add(Level);
    Run.Audit = Problems;
    Run.bHasAudit = true;

    TSharedPtr<FJsonObject> Root = ParseJson(Run.ToJson());
    if (!TestTrue(TEXT("the report is JSON"), Root.IsValid())) { return false; }
    // Exactly these: the tool reads, so the report says nothing about tagging or saving.
    for (const TCHAR* Field : { TEXT("map"), TEXT("mode"), TEXT("exit_code"), TEXT("error"), TEXT("levels"), TEXT("audit") })
    {
        TestTrue(FString::Printf(TEXT("the report has `%s`"), Field), Root->HasField(Field));
    }
    TestEqual(TEXT("...and no other field"), Root->Values.Num(), 6);
    TestEqualSensitive(TEXT("map and mode as given"), Root->GetStringField(TEXT("map")) + TEXT(" ") + Root->GetStringField(TEXT("mode")), FString(TEXT("/Game/Maps/A check")));
    TestEqual(TEXT("exit_code is the audit's"), static_cast<int32>(Root->GetNumberField(TEXT("exit_code"))), 1);
    TestEqual(TEXT("error is empty"), Root->GetStringField(TEXT("error")), FString());
    const TArray<TSharedPtr<FJsonValue>>& Levels = Root->GetArrayField(TEXT("levels"));
    if (TestEqual(TEXT("one level"), Levels.Num(), 1))
    {
        const TSharedPtr<FJsonObject> L = Levels[0]->AsObject();
        TestTrue(TEXT("a level: its package, how it stores actors, what was loaded for it"),
            L.IsValid() && L->GetStringField(TEXT("package")) == TEXT("/Game/Maps/A") && L->GetBoolField(TEXT("partitioned"))
            && L->GetBoolField(TEXT("external_actors")) && static_cast<int32>(L->GetNumberField(TEXT("actor_packages_loaded"))) == 7
            && static_cast<int32>(L->GetNumberField(TEXT("actors"))) == 9);
    }
    const TSharedPtr<FJsonObject>* AuditObj = nullptr;
    if (TestTrue(TEXT("audit is the audit"), Root->TryGetObjectField(TEXT("audit"), AuditObj)))
    {
        // The one JSON the Blueprint / Python functions return, whole.
        TestTrue(TEXT("the embedded audit has its verdict, its rows and its counts"),
            (*AuditObj)->GetStringField(TEXT("verdict")) == TEXT("problems") && (*AuditObj)->HasField(TEXT("rows"))
            && (*AuditObj)->HasField(TEXT("counts")) && (*AuditObj)->HasField(TEXT("not_loaded")));
    }

    // A run that could not start: no audit, the error, exit 2 — and the other fields still there.
    FRsActorNamesToolRun Failed;
    Failed.Map = TEXT("/Game/Maps/Gone");
    Failed.Mode = TEXT("check");
    Failed.Error = TEXT("/Game/Maps/Gone: no such map on disk");
    Root = ParseJson(Failed.ToJson());
    TestTrue(TEXT("a failed run's report: the error, exit 2, no audit"),
        Root.IsValid() && Root->GetStringField(TEXT("error")).Contains(TEXT("no such map")) && static_cast<int32>(Root->GetNumberField(TEXT("exit_code"))) == 2
        && !Root->HasField(TEXT("audit")) && Root->GetArrayField(TEXT("levels")).Num() == 0);

    // A refused AUDIT is why the exit code is 2 as well: `error` says it at the top.
    FRsActorNamesToolRun RefusedRun;
    RefusedRun.Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("class:NoSuchClass"), false);
    RefusedRun.bHasAudit = true;
    Root = ParseJson(RefusedRun.ToJson());
    TestTrue(TEXT("a refused audit: exit 2 and its reason in `error`"),
        Root.IsValid() && static_cast<int32>(Root->GetNumberField(TEXT("exit_code"))) == 2 && Root->GetStringField(TEXT("error")).Contains(TEXT("NoSuchClass")));
    return true;
}

namespace
{
    struct FToolOutput : public FOutputDevice
    {
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override { Lines.Add(V); }
        FString All() const { return FString::Join(Lines, TEXT(" / ")); }
        FString Last() const { return Lines.Num() ? Lines.Last() : FString(); }
        TArray<FString> Lines;
    };

    FString ToolReportFile()
    {
        return FPaths::ConvertRelativePathToFull(
            FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("ActorNamesTool"), TEXT("report.json")));
    }

    TSharedPtr<FJsonObject> ReadToolReport()
    {
        FString Json;
        return FFileHelper::LoadFileToString(Json, *ToolReportFile()) ? ParseJson(Json) : TSharedPtr<FJsonObject>();
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesToolMainTest,
    "RealisticSensors.ActorNames.Tool.MainWritesTheReportOnRefusal", TestFlags)

bool FRSActorNamesToolMainTest::RunTest(const FString& Parameters)
{
    const FString ReportFile = ToolReportFile();

    // Arguments that do not parse: nothing is loaded, exit 2, and the report is there.
    IFileManager::Get().Delete(*ReportFile);
    FToolOutput BadMode;
    const int32 BadModeExit = FRsActorNamesTool::Main(
        FString::Printf(TEXT("-run=RsActorNames -Map=/Game/Maps/A -Mode=fix \"-Report=%s\""), *ReportFile), BadMode);
    TestEqual(TEXT("an unknown mode: exit 2"), BadModeExit, 2);
    TSharedPtr<FJsonObject> Root = ReadToolReport();
    TestTrue(TEXT("...its report is written, with the error, the map and the mode as given"),
        Root.IsValid() && Root->GetStringField(TEXT("error")).Contains(TEXT("unknown mode 'fix'"))
        && static_cast<int32>(Root->GetNumberField(TEXT("exit_code"))) == 2
        && Root->GetStringField(TEXT("map")) == TEXT("/Game/Maps/A") && Root->GetStringField(TEXT("mode")) == TEXT("fix"));
    TestEqualSensitive(FString::Printf(TEXT("...and the last line is the verdict (it says: %s)"), *BadMode.All()),
        BadMode.Last(), FString(TEXT("[ActorNames] /Game/Maps/A: refused (exit 2)")));

    // A map that is not on disk: asked before anything is loaded.
    IFileManager::Get().Delete(*ReportFile);
    FToolOutput NoMap;
    const int32 NoMapExit = FRsActorNamesTool::Main(
        FString::Printf(TEXT("-run=RsActorNames -Map=/Game/_RsActorNamesNoSuchMap -Mode=check \"-Report=%s\""), *ReportFile), NoMap);
    TestEqual(TEXT("a map that is not on disk: exit 2"), NoMapExit, 2);
    Root = ReadToolReport();
    TestTrue(FString::Printf(TEXT("...its report is written, with the error (the tool says: %s)"), *NoMap.All()),
        Root.IsValid() && Root->GetStringField(TEXT("error")).Contains(TEXT("/Game/_RsActorNamesNoSuchMap: no such map on disk"))
        && static_cast<int32>(Root->GetNumberField(TEXT("exit_code"))) == 2 && !Root->HasField(TEXT("audit")));
    IFileManager::Get().DeleteDirectory(*FPaths::GetPath(ReportFile), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesToolReportFileTest,
    "RealisticSensors.ActorNames.Tool.ReportIsWrittenOrTheRunIsRefused", TestFlags)

bool FRSActorNamesToolReportFileTest::RunTest(const FString& Parameters)
{
    const FString ReportFile = ToolReportFile();

    // A run that is otherwise EXIT 0: a clean audit, no error.
    FEditorLevel Lv;
    SpawnActor(Lv.World, TEXT("F_Lamp"), TEXT("Lamp"), { TEXT("RS_Track"), TEXT("RS_Name:Lamp") });
    FRsActorNamesToolRun CleanRun;
    CleanRun.Map = TEXT("/Game/Maps/Clean");
    CleanRun.Mode = TEXT("check");
    CleanRun.Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    CleanRun.bHasAudit = true;
    if (!TestEqual(TEXT("precondition: the run is exit 0"), CleanRun.GetExitCode(), 0)) { return false; }

    FToolOutput NoReport;
    TestEqual(TEXT("no report asked for: the run's exit code"), FRsActorNamesTool::Finish(CleanRun, FString(), NoReport), 0);
    TestEqualSensitive(TEXT("...and the last line is the verdict"), NoReport.Last(), FString(TEXT("[ActorNames] /Game/Maps/Clean: clean (exit 0)")));

    IFileManager::Get().Delete(*ReportFile);
    FToolOutput Written;
    TestEqual(TEXT("a report that is written: the run's exit code"), FRsActorNamesTool::Finish(CleanRun, ReportFile, Written), 0);
    const TSharedPtr<FJsonObject> Root = ReadToolReport();
    TestTrue(TEXT("...and the file says the same"), Root.IsValid() && static_cast<int32>(Root->GetNumberField(TEXT("exit_code"))) == 0);

    // The SAME clean run, with a report that cannot be written: exit 2 — whatever waits for the
    // file would otherwise read its absence as a run that never happened.
    FToolOutput Unwritable;
    const int32 UnwritableExit = FRsActorNamesTool::Finish(CleanRun, TEXT("Q:\\no\\such\\drive\\<bad>.json"), Unwritable);
    TestEqual(FString::Printf(TEXT("a clean run whose report cannot be written: exit 2 (it says: %s)"), *Unwritable.All()), UnwritableExit, 2);
    TestTrue(TEXT("...said, and the last line says refused, not clean"),
        Unwritable.All().Contains(TEXT("could not write the report")) && Unwritable.Last() == TEXT("[ActorNames] /Game/Maps/Clean: refused (exit 2)"));

    // A report LEFT by an earlier run is gone before the new run does anything: if the process
    // died, the old exit code must not be what its caller finds.
    FFileHelper::SaveStringToFile(TEXT("{ \"exit_code\": 0, \"left_by\": \"an earlier run\" }"), *ReportFile);
    FToolOutput Stale;
    const int32 StaleExit = FRsActorNamesTool::Main(
        FString::Printf(TEXT("-run=RsActorNames -Map=/Game/Maps/A -Mode=fix \"-Report=%s\""), *ReportFile), Stale);
    FString Now;
    FFileHelper::LoadFileToString(Now, *ReportFile);
    TestTrue(FString::Printf(TEXT("the earlier run's report is replaced by this run's (exit %d; the file says: %s)"), StaleExit, *Now.Left(120)),
        StaleExit == 2 && !Now.Contains(TEXT("an earlier run")) && Now.Contains(TEXT("unknown mode 'fix'")));

    // ...but NEVER by force: a read-only file at the report's path was made so by someone. It is
    // left exactly as it is, and the run is refused.
    FFileHelper::SaveStringToFile(TEXT("{ \"kept_by\": \"its owner\" }"), *ReportFile);
    FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*ReportFile, true);
    FToolOutput ReadOnly;
    const int32 ReadOnlyExit = FRsActorNamesTool::Main(
        FString::Printf(TEXT("-run=RsActorNames -Map=/Game/_RsActorNamesNoSuchMap -Mode=check \"-Report=%s\""), *ReportFile), ReadOnly);
    FFileHelper::LoadFileToString(Now, *ReportFile);
    TestTrue(FString::Printf(TEXT("a read-only file at the report's path: exit 2, said, the file untouched (exit %d; it says: %s; the file says: %s)"),
            ReadOnlyExit, *ReadOnly.All(), *Now.Left(80)),
        ReadOnlyExit == 2 && ReadOnly.All().Contains(TEXT("exists and is read-only")) && Now.Contains(TEXT("its owner"))
        && FPlatformFileManager::Get().GetPlatformFile().IsReadOnly(*ReportFile));
    FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*ReportFile, false);
    IFileManager::Get().DeleteDirectory(*FPaths::GetPath(ReportFile), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
