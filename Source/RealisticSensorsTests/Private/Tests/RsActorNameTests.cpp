// The actor-name audit, the RS_Name stamp and the level mark (FRsActorNames, RS ADR-0024: the
// per-level utility), and what the world recorder says about a marked level at a session start.
//
// PURPOSE
// An actor's name in every output is its RS_Name tag, else its FName — never its label. A
// hand-built level therefore exports as `StaticMeshActor_4` unless each actor carries its label as
// a saved RS_Name tag. FRsActorNames says which actors do not (the audit), stamps them in the
// editor (the plan), lets a level declare that it is named that way (the mark), and the recorder
// checks a marked level at every session start. One rules code behind the console commands, the
// Blueprint / Python functions and that check.
//
//   ActorNames.FlagsAloneAndTogether      untagged, refused, multi, shared, stale: each alone and
//                                         in combination; a duplicate is stale + shared, its
//                                         original shared only; a duplicate nothing exports, and
//                                         its original, are shared_with_unexported, not `shared`
//   ActorNames.ExportNameIsTheExportRule  a row's export_name is NameForLookup, fixture by
//                                         fixture, case included — and the audit logs nothing
//   ActorNames.WantedIsTheSanitizedLabel  `Main Camera` -> `Main_Camera`, `CON` -> `_CON`,
//                                         `Tree.` -> `Tree_`, `a/b` -> `a_b`; stale is judged
//                                         against the sanitized label; `stale` can be allowed
//   ActorNames.BlockedNeverStamped        a value that would name two actors is never written:
//                                         labels that sanitize alike, labels differing by case, an
//                                         out-of-scope actor's RS_Name, an out-of-scope actor's
//                                         FName, a chain that needs the second pass; nor a value
//                                         the tag reader would trim
//   ActorNames.TheActorThatHasTheNameKeepsIt
//                                         an actor that is already the one exported under its
//                                         label is stamped; a newcomer that wants the name is
//                                         blocked — whichever was spawned first
//   ActorNames.Restamp                    without it only untagged actors are stamped; with it a
//                                         duplicate takes its own label, two actors swap names, a
//                                         multi-tagged one is rebuilt to one tag
//   ActorNames.StampRebuilds              either separator, a malformed tag, two tags: exactly one
//                                         `RS_Name:<value>` afterwards, the other tags and their
//                                         order untouched, the package dirtied and reported
//   ActorNames.Unnameable                 a child actor and a transient actor: said, never
//                                         stamped, never stale — and not a problem by itself; the
//                                         child actor's advice says a tag set in the editor world
//                                         is not in the play world, then Set RS Name in the play
//                                         world before the plugin takes it in (the parent's
//                                         BeginPlay usually, not once the plugin holds its name),
//                                         in one parenthesis; and untagged, it is named in the
//                                         play world or not at all: the verdict is clean
//   ActorNames.TrackerAndActorUnderOneName
//                                         a name is a level-wide address: a property tracker
//                                         named like an actor is shared_with_unexported (Q-A), is
//                                         not stamped into that, and Set RS Name refuses it — no
//                                         output collides, so no clash Error is logged and
//                                         the marked level's Warning says why it matters
//   ActorNames.SpawnedRowsAreListedNotPlanned
//                                         in a game world an audit that is asked for lists a
//                                         spawned actor whose name reaches an output (its
//                                         problems count), no other spawned actor whatever the
//                                         scope, and plans nothing
//   ActorNames.Json                       the fields are there, the counts equal the rows, a
//                                         refused audit echoes the scope it was asked
//   ActorNames.AuditActorsAcrossWorlds    the audit over an explicit list — a level made of two
//                                         worlds, as the command line loads one: names are
//                                         compared across both, the mark is the top world's only
//   ActorNames.NotLoadedIsNeverClean      an editor world with a sublevel that is not loaded: the
//                                         audit counts it, the verdict is `incomplete` (or
//                                         `problems`), Check says so, a Tag is refused; a
//                                         sublevel the engine dropped at load because its file is
//                                         missing is named, and refuses a Tag too; a game world
//                                         is not counted
//   ActorNames.JudgeActorIsTheAuditsRule  one actor judged alone says what its audit row says:
//                                         placed or created at runtime, untagged, refused, multi —
//                                         and not whether it is exported (the audit's scope,
//                                         asked beside it)
//   ActorNames.ThermalStencilAllocationIsTheExportName
//                                         sensor_config.json stencil_allocations[].actor_name is
//                                         the export name (RS_Name, else the internal name)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.ActorNames; Quit"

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
#include "Misc/ScopeExit.h"
#include "Utilities/RsActorNameLibrary.h"
#include "Utilities/RsActorNames.h"
#include "Utilities/RsActorNamesCommandlet.h"
#include "RsActorNameTestsShared.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    /** Give an actor a label SetActorLabel would not keep as written (it trims): straight into
     *  the property, as a label that reached the level some other way. */
    void SetRawLabel(AActor* Actor, const TCHAR* Label)
    {
        const FStrProperty* Property = FindFProperty<FStrProperty>(AActor::StaticClass(), TEXT("ActorLabel"));
        check(Property);
        Property->SetPropertyValue_InContainer(Actor, FString(Label));
    }
}

// ----------------------------------------------------------------------------
// The problems, alone and together
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesFlagsTest,
    "RealisticSensors.ActorNames.FlagsAloneAndTogether", TestFlags)

bool FRSActorNamesFlagsTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    AActor* Clean     = SpawnActor(Lv.World, TEXT("F_Clean"),     TEXT("Lamp"),    { TEXT("RS_Name:Lamp") });
    AActor* Untagged  = SpawnActor(Lv.World, TEXT("F_Untagged"),  TEXT("Bare"),    { TEXT("RS_Track") });
    AActor* Unsafe    = SpawnActor(Lv.World, TEXT("F_Unsafe"),    TEXT("Truck"),   { TEXT("RS_Name=Truck 1") });
    AActor* Malformed = SpawnActor(Lv.World, TEXT("F_Malformed"), TEXT("Mal"),     { TEXT("RS_Name") });
    AActor* Multi     = SpawnActor(Lv.World, TEXT("F_Multi"),     TEXT("First"),   { TEXT("RS_Name=First"), TEXT("RS_Name:Second") });
    AActor* MultiStale = SpawnActor(Lv.World, TEXT("F_MultiStale"), TEXT("Other"), { TEXT("RS_Name=Earlier"), TEXT("RS_Name=Other") });
    AActor* Stale     = SpawnActor(Lv.World, TEXT("F_Stale"),     TEXT("NewName"), { TEXT("RS_Name:OldName") });
    // The duplicate-in-the-editor case: the copy keeps the original's RS_Name and gets a new label.
    // Both EXPORTED (RS_Track): `shared` is a name two or more exported actors carry.
    AActor* Original  = SpawnActor(Lv.World, TEXT("F_Original"),  TEXT("Crate"),   { TEXT("RS_Track"), TEXT("RS_Name:Crate") });
    AActor* Duplicate = SpawnActor(Lv.World, TEXT("F_Duplicate"), TEXT("Crate2"),  { TEXT("RS_Track"), TEXT("RS_Name:Crate") });
    // An untagged actor whose FName is another actor's RS_Name; names compare without case.
    AActor* ByFName   = SpawnActor(Lv.World, TEXT("Pallet"),      TEXT("Stack"),   { TEXT("RS_Track") });
    AActor* ByTag     = SpawnActor(Lv.World, TEXT("F_ByTag"),     TEXT("pallet"),  { TEXT("RS_Track"), TEXT("RS_Name=pallet") });
    // The same duplicate where NOTHING exports either (owner's decision 2026-10-14): one output at most
    // carries the name — not `shared`, its own kind.
    AActor* QuietOriginal  = SpawnActor(Lv.World, TEXT("F_QuietOriginal"),  TEXT("Bench"),  { TEXT("RS_Name:Bench") });
    AActor* QuietDuplicate = SpawnActor(Lv.World, TEXT("F_QuietDuplicate"), TEXT("Bench"),  { TEXT("RS_Name:Bench") });
    AActor* RefusedMulti = SpawnActor(Lv.World, TEXT("F_RefusedMulti"), TEXT("Good"), { TEXT("RS_Name=bad name"), TEXT("RS_Name=Good") });

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    TestEqual(TEXT("the audit ran"), Audit.Error, FString());
    TestTrue(TEXT("an editor build: the rows carry labels"), Audit.bLabels);

    TestEqual(TEXT("a tag that is the label: no problem"), ProblemsOf(Audit, Clean), FString(TEXT("")));
    TestEqual(TEXT("no RS_Name tag: untagged"), ProblemsOf(Audit, Untagged), FString(TEXT("untagged")));
    TestEqual(TEXT("an unsafe value: refused"), ProblemsOf(Audit, Unsafe), FString(TEXT("refused")));
    TestEqual(TEXT("a tag that does not parse: refused"), ProblemsOf(Audit, Malformed), FString(TEXT("refused")));
    TestEqual(TEXT("two tags, the first the label: multi"), ProblemsOf(Audit, Multi), FString(TEXT("multi")));
    TestEqual(TEXT("two tags, the first not the label: multi + stale"), ProblemsOf(Audit, MultiStale), FString(TEXT("multi,stale")));
    TestEqual(TEXT("a valid name that is not the label: stale"), ProblemsOf(Audit, Stale), FString(TEXT("stale")));
    TestEqual(TEXT("the original of a duplicate: shared only"), ProblemsOf(Audit, Original), FString(TEXT("shared")));
    TestEqual(TEXT("the duplicate: shared + stale"), ProblemsOf(Audit, Duplicate), FString(TEXT("shared,stale")));
    TestEqual(TEXT("an untagged actor whose FName is another's RS_Name: untagged + shared"), ProblemsOf(Audit, ByFName), FString(TEXT("untagged,shared")));
    TestEqual(TEXT("...and the other, without case: shared"), ProblemsOf(Audit, ByTag), FString(TEXT("shared")));
    TestEqual(TEXT("an unsafe value before a safe one: refused + multi"), ProblemsOf(Audit, RefusedMulti), FString(TEXT("refused,multi")));
    for (const AActor* Quiet : { QuietOriginal, QuietDuplicate })
    {
        const FRsActorNameRow* QuietRow = RowOf(Audit, Quiet);
        TestTrue(FString::Printf(TEXT("a duplicate nothing exports, and its original: not `shared`, shared_with_unexported (problems: %s)"), *ProblemsOf(Audit, Quiet)),
            QuietRow && !QuietRow->bShared && QuietRow->bSharedWithUnexported && ProblemsOf(Audit, Quiet).IsEmpty());
    }

    // Who it is shared with, by path.
    const FRsActorNameRow* Dup = RowOf(Audit, Duplicate);
    TestTrue(TEXT("the duplicate names its original"),
        Dup && Dup->SharedWithCount == 1 && Dup->SharedWith.Num() == 1 && Dup->SharedWith[0] == Original->GetPathName());
    const FRsActorNameRow* Orig = RowOf(Audit, Original);
    TestTrue(TEXT("...and the original its duplicate"),
        Orig && Orig->SharedWithCount == 1 && Orig->SharedWith.Num() == 1 && Orig->SharedWith[0] == Duplicate->GetPathName());

    // What each tag says, in tag order.
    const FRsActorNameRow* MultiRow = RowOf(Audit, Multi);
    TestTrue(TEXT("rs_names: every RS_Name tag's value, in tag order"),
        MultiRow && MultiRow->RsNames == TArray<FString>({ TEXT("First"), TEXT("Second") }));

    TestEqual(TEXT("the verdict"), FString(Audit.GetVerdict()), FString(TEXT("problems")));
    return true;
}

// ----------------------------------------------------------------------------
// export_name is the export rule, and the audit is silent
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesExportNameTest,
    "RealisticSensors.ActorNames.ExportNameIsTheExportRule", TestFlags)

bool FRSActorNamesExportNameTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    struct FCase
    {
        const TCHAR* What;
        TArray<const TCHAR*> Tags;
        /** What the actor MUST be exported as, written out here: null = its FName. */
        const TCHAR* Name;
    };
    const TArray<FCase> Cases = {
        { TEXT("no tag"),               { TEXT("RS_Track"), TEXT("RS_Seg=7") },              nullptr },
        { TEXT("valid, ':'"),           { TEXT("RS_Name:Drone") },                           TEXT("Drone") },
        { TEXT("valid, mixed case"),    { TEXT("RS_Name:dRoVeR") },                          TEXT("dRoVeR") },
        { TEXT("valid, '=', key case"), { TEXT("rs_name= Kite ") },                          TEXT("Kite") },
        { TEXT("empty then valid"),     { TEXT("RS_Name="), TEXT("RS_Name=Second") },        TEXT("Second") },
        { TEXT("unsafe"),               { TEXT("RS_Name=Truck 1") },                         nullptr },
        { TEXT("unsafe then valid"),    { TEXT("RS_Name=a/b"), TEXT("RS_Name=Good") },       nullptr },
        { TEXT("malformed only"),       { TEXT("RS_Name"), TEXT("RS_Name =X") },             nullptr },
        { TEXT("malformed then valid"), { TEXT("RS_NameX"), TEXT("RS_Name=Late") },          TEXT("Late") },
        { TEXT("two valid"),            { TEXT("RS_Name=First"), TEXT("RS_Name:Other") },    TEXT("First") },
    };
    TArray<AActor*> Actors;
    for (int32 i = 0; i < Cases.Num(); ++i)
    {
        AActor* A = SpawnActor(Lv.World, *FString::Printf(TEXT("ExportCase_%d"), i), nullptr);
        for (const TCHAR* Tag : Cases[i].Tags) { A->Tags.Add(FName(Tag)); }
        Actors.Add(A);
    }

    // The audit first, with nothing declared as expected: it logs nothing about a name and leaves
    // the resolver its once-per-actor report (below).
    FRsActorNameAudit Audit;
    {
        FLineCapture Quiet({ TEXT("RS_Name"), TEXT("ActorNames") });
        Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true);
        FRsActorNames::AuditWorld(Lv.World, TEXT("all"), /*bRestamp*/ false);
        TestEqual(FString::Printf(TEXT("the audit logs nothing (got: %s)"), *FString::Join(Quiet.Lines, TEXT(" | "))), Quiet.Lines.Num(), 0);
    }

    // Then the resolver: two unsafe actors (an Error each), one malformed (a Warning).
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 2);
    AddExpectedMessagePlain(TEXT("carries a malformed RS_Name tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 0; i < Cases.Num(); ++i)
    {
        const FCase& C = Cases[i];
        const FRsActorNameRow* Row = RowOf(Audit, Actors[i]);
        if (!TestNotNull(*FString::Printf(TEXT("[%s] has a row"), C.What), Row)) { continue; }
        const FString Expected = C.Name ? FString(C.Name) : Actors[i]->GetName();
        TestEqualSensitive(*FString::Printf(TEXT("[%s] export_name is what the fixture says"), C.What), Row->ExportName, Expected);
        TestEqualSensitive(*FString::Printf(TEXT("[%s] export_name is NameForLookup"), C.What), Row->ExportName,
            FRsNameRegistry::NameForLookup(Actors[i]));
        TestEqualSensitive(*FString::Printf(TEXT("[%s] name is the FName"), C.What), Row->Name, Actors[i]->GetName());
        TestEqual(FString::Printf(TEXT("[%s] one rs_names entry per RS_Name tag"), C.What), Row->RsNames.Num(),
            FSensorExportUtils::ReadRsNameTags(Actors[i], ERsNameTagRead::AllTags).TagCount);
    }
    return true;
}

// ----------------------------------------------------------------------------
// The value a stamp writes is the label, path-sanitized
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesWantedTest,
    "RealisticSensors.ActorNames.WantedIsTheSanitizedLabel", TestFlags)

bool FRSActorNamesWantedTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    struct FCase { const TCHAR* Name; const TCHAR* Label; const TCHAR* Wanted; };
    const TArray<FCase> Cases = {
        { TEXT("W_Space"),  TEXT("Main Camera"), TEXT("Main_Camera") },
        { TEXT("W_Device"), TEXT("CON"),         TEXT("_CON") },
        { TEXT("W_Dot"),    TEXT("Tree."),       TEXT("Tree_") },
        { TEXT("W_Slash"),  TEXT("a/b"),         TEXT("a_b") },
        { TEXT("W_Plain"),  TEXT("Gate"),        TEXT("Gate") },
    };
    TArray<AActor*> Actors;
    for (const FCase& C : Cases) { Actors.Add(SpawnActor(Lv.World, C.Name, C.Label)); }
    // Stale is judged against the SANITIZED label: a tag that is the label's sanitized form is
    // the name the level declares, though it is not the label's text.
    AActor* Held  = SpawnActor(Lv.World, TEXT("W_Held"),  TEXT("Side Camera"), { TEXT("RS_Name:Side_Camera") });
    AActor* Moved = SpawnActor(Lv.World, TEXT("W_Moved"), TEXT("Top Camera"),  { TEXT("RS_Name:Top") });
    // ...case-sensitively: every name comparison ignores case, the label does not.
    AActor* Cased = SpawnActor(Lv.World, TEXT("W_Cased"), TEXT("Winch"),       { TEXT("RS_Name:winch") });

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    for (int32 i = 0; i < Cases.Num(); ++i)
    {
        const FRsActorNameRow* Row = RowOf(Audit, Actors[i]);
        if (!TestNotNull(*FString::Printf(TEXT("[%s] has a row"), Cases[i].Label), Row)) { continue; }
        TestEqualSensitive(*FString::Printf(TEXT("[%s] label"), Cases[i].Label), Row->Label, FString(Cases[i].Label));
        TestEqualSensitive(*FString::Printf(TEXT("[%s] wanted"), Cases[i].Label), Row->Wanted, FString(Cases[i].Wanted));
        TestEqualSensitive(*FString::Printf(TEXT("[%s] plan"), Cases[i].Label), PlanOf(Audit, Actors[i]), FString::Printf(TEXT("stamp:%s"), Cases[i].Wanted));
    }
    TestEqual(TEXT("a tag that is the sanitized label: not stale"), ProblemsOf(Audit, Held), FString(TEXT("")));
    TestEqual(TEXT("a tag that is not: stale"), ProblemsOf(Audit, Moved), FString(TEXT("stale")));
    TestEqual(TEXT("a tag that differs from the label by case: stale"), ProblemsOf(Audit, Cased), FString(TEXT("stale")));

    // Stamped: the tag is the sanitized label, and that is the name every output uses.
    const FRsActorNameTagResult Tagged = FRsActorNames::TagWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    TestEqual(TEXT("the Tag was applied"), Tagged.Refusal, FString());
    TestEqual(TEXT("...to the untagged actors only"), Tagged.NumTagged, Cases.Num());
    for (int32 i = 0; i < Cases.Num(); ++i)
    {
        TestEqualSensitive(*FString::Printf(TEXT("[%s] tag"), Cases[i].Label), TagsOf(Actors[i]), FString::Printf(TEXT("RS_Name:%s"), Cases[i].Wanted));
        TestEqualSensitive(*FString::Printf(TEXT("[%s] exported as"), Cases[i].Label), FRsNameRegistry::NameForLookup(Actors[i]), FString(Cases[i].Wanted));
    }

    // What is left is two stale names: a problem, unless the caller allows it.
    const FRsActorNameAudit Strict = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false, /*bAllowStale*/ false);
    TestEqual(TEXT("only stale is left"), Strict.NumStale == 2 && Strict.NumUntagged + Strict.NumRefused + Strict.NumMulti + Strict.NumShared == 0, true);
    TestEqual(TEXT("stale is a problem"), FString(Strict.GetVerdict()), FString(TEXT("problems")));
    const FRsActorNameAudit Lenient = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false, /*bAllowStale*/ true);
    TestEqual(TEXT("...unless the caller allows it"), FString(Lenient.GetVerdict()), FString(TEXT("clean")));
    TestEqual(TEXT("...and it is still counted"), Lenient.NumStale, 2);
    return true;
}

// ----------------------------------------------------------------------------
// A value that would name two actors is never written
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesBlockedTest,
    "RealisticSensors.ActorNames.BlockedNeverStamped", TestFlags)

bool FRSActorNamesBlockedTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    // Labels that sanitize alike; labels that differ only by case.
    AActor* SpaceA = SpawnActor(Lv.World, TEXT("B_SpaceA"), TEXT("Tr ee"));
    AActor* SpaceB = SpawnActor(Lv.World, TEXT("B_SpaceB"), TEXT("Tr_ee"));
    AActor* CaseA  = SpawnActor(Lv.World, TEXT("B_CaseA"),  TEXT("Rock"));
    AActor* CaseB  = SpawnActor(Lv.World, TEXT("B_CaseB"),  TEXT("rock"));
    // A value an OUT-OF-SCOPE actor already holds — by its RS_Name, and by its FName. (The scope
    // below is class:Actor; these two are StaticMeshActors.)
    SpawnActor<AStaticMeshActor>(Lv.World, TEXT("B_OutTagged"), TEXT("OutTagged"), { TEXT("RS_Name:Barn") });
    SpawnActor<AStaticMeshActor>(Lv.World, TEXT("Shed_1"), TEXT("OutUntagged"));
    AActor* WantsTag   = SpawnActor(Lv.World, TEXT("B_WantsTag"),   TEXT("Barn"));
    AActor* WantsFName = SpawnActor(Lv.World, TEXT("B_WantsFName"), TEXT("Shed_1"));
    // The chain: A is blocked by B, and only then is C blocked — by the name A keeps.
    AActor* ChainA = SpawnActor(Lv.World, TEXT("Tree_1"),   TEXT("Oak"));
    AActor* ChainB = SpawnActor(Lv.World, TEXT("B_ChainB"), TEXT("Oak"), { TEXT("RS_Name:Oak") });
    AActor* ChainC = SpawnActor(Lv.World, TEXT("B_ChainC"), TEXT("Tree_1"));
    // A label that is a safe folder name and that the tag reader would trim: written as one
    // name, read back as another. (A label that got there past SetActorLabel, which trims.)
    AActor* Trimmed = SpawnActor(Lv.World, TEXT("B_Trimmed"), nullptr);
    SetRawLabel(Trimmed, NameEndingInWhitespace);
    if (!TestTrue(TEXT("precondition: that label is a safe folder name the tag reader would trim"),
            FSensorExportUtils::IsSafePathName(NameEndingInWhitespace) && !FRsActorNames::ReadsBackAsWritten(NameEndingInWhitespace)
            && FRsActorNames::ReadsBackAsWritten(TEXT("Gate"))))
    {
        return false;
    }
    // And one nothing stands in the way of.
    AActor* Free   = SpawnActor(Lv.World, TEXT("B_Free"),   TEXT("Free"));

    const TArray<AActor*> Blocked = { SpaceA, SpaceB, CaseA, CaseB, WantsTag, WantsFName, ChainA, ChainC, Trimmed };
    const TArray<const TCHAR*> Why = {
        TEXT("labels that sanitize alike (first)"), TEXT("labels that sanitize alike (second)"),
        TEXT("labels differing by case (first)"), TEXT("labels differing by case (second)"),
        TEXT("the value is an out-of-scope actor's RS_Name"), TEXT("the value is an out-of-scope untagged actor's FName"),
        TEXT("the chain's first: blocked by a tagged actor"), TEXT("the chain's second: blocked by the name the first keeps"),
        TEXT("the value would not read back as written") };

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    TestTrue(TEXT("an editor level: a plan is computed"), Audit.bPlanned);
    for (int32 i = 0; i < Blocked.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("%s: blocked"), Why[i]), PlanOf(Audit, Blocked[i]), FString(TEXT("blocked")));
        const FRsActorNameRow* Row = RowOf(Audit, Blocked[i]);
        TestTrue(FString::Printf(TEXT("%s: and it says why"), Why[i]), Row && !Row->BlockedReason.IsEmpty() && Row->StampValue.IsEmpty());
    }
    TestEqual(TEXT("the tagged actor of the chain is not touched"), PlanOf(Audit, ChainB), FString(TEXT("none")));
    TestEqual(TEXT("an actor nothing stands in the way of is stamped"), PlanOf(Audit, Free), FString(TEXT("stamp:Free")));
    TestEqual(TEXT("the counts"), Audit.NumBlocked == Blocked.Num() && Audit.NumStamp == 1, true);
    const FRsActorNameRow* ChainCRow = RowOf(Audit, ChainC);
    TestTrue(FString::Printf(TEXT("the chain's second names the first as the holder (it says: %s)"), ChainCRow ? *ChainCRow->BlockedReason : TEXT("")),
        ChainCRow && ChainCRow->BlockedReason.Contains(ChainA->GetPathName()));
    const FRsActorNameRow* TrimmedRow = RowOf(Audit, Trimmed);
    TestTrue(FString::Printf(TEXT("the trimmed one says it is whitespace (it says: %s)"), TrimmedRow ? *TrimmedRow->BlockedReason : TEXT("")),
        TrimmedRow && TrimmedRow->BlockedReason.Contains(TEXT("whitespace")));

    // Applied: none of the blocked is written.
    const FRsActorNameTagResult Tagged = FRsActorNames::TagWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    TestEqual(TEXT("one actor tagged"), Tagged.NumTagged, 1);
    for (int32 i = 0; i < Blocked.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("%s: no tag was written"), Why[i]), TagsOf(Blocked[i]), FString(TEXT("")));
    }
    TestEqualSensitive(TEXT("the free one carries its label"), TagsOf(Free), FString(TEXT("RS_Name:Free")));
    return true;
}

// ----------------------------------------------------------------------------
// The actor that already has the name keeps it
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesIncumbentTest,
    "RealisticSensors.ActorNames.TheActorThatHasTheNameKeepsIt", TestFlags)

bool FRSActorNamesIncumbentTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    // A multi-tagged actor that IS the one exported under its label, and a newcomer that wants
    // that label too. The first was spawned first here...
    AActor* YardHolder   = SpawnActor(Lv.World, TEXT("I_YardHolder"),   TEXT("Yard"), { TEXT("RS_Name=Yard"), TEXT("RS_Name=Yard2") });
    AActor* YardNewcomer = SpawnActor(Lv.World, TEXT("I_YardNewcomer"), TEXT("Yard"));
    // ...and second here.
    AActor* DockNewcomer = SpawnActor(Lv.World, TEXT("I_DockNewcomer"), TEXT("Dock"));
    AActor* DockHolder   = SpawnActor(Lv.World, TEXT("I_DockHolder"),   TEXT("Dock"), { TEXT("RS_Name=Dock"), TEXT("RS_Name=Dock2") });
    // The same for an untagged actor that holds the name by its FName.
    AActor* PierHolder   = SpawnActor(Lv.World, TEXT("Pier"),           TEXT("Pier"));
    AActor* PierNewcomer = SpawnActor(Lv.World, TEXT("I_PierNewcomer"), TEXT("pier"));

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true);
    TestEqualSensitive(TEXT("the holder, spawned first: stamped"), PlanOf(Audit, YardHolder), FString(TEXT("stamp:Yard")));
    TestEqual(TEXT("...its newcomer: blocked"), PlanOf(Audit, YardNewcomer), FString(TEXT("blocked")));
    TestEqualSensitive(TEXT("the holder, spawned second: stamped"), PlanOf(Audit, DockHolder), FString(TEXT("stamp:Dock")));
    TestEqual(TEXT("...its newcomer: blocked"), PlanOf(Audit, DockNewcomer), FString(TEXT("blocked")));
    TestEqualSensitive(TEXT("the holder by its FName: stamped"), PlanOf(Audit, PierHolder), FString(TEXT("stamp:Pier")));
    TestEqual(TEXT("...its newcomer, in another case: blocked"), PlanOf(Audit, PierNewcomer), FString(TEXT("blocked")));
    const FRsActorNameRow* Newcomer = RowOf(Audit, DockNewcomer);
    TestTrue(FString::Printf(TEXT("the newcomer is blocked against the holder (it says: %s)"), Newcomer ? *Newcomer->BlockedReason : TEXT("")),
        Newcomer && Newcomer->BlockedReason.Contains(DockHolder->GetPathName()));

    FRsActorNames::TagWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true);
    TestEqualSensitive(TEXT("applied: the multi-tagged holder carries ONE tag"), TagsOf(YardHolder), FString(TEXT("RS_Name:Yard")));
    TestEqualSensitive(TEXT("applied: so does the other"), TagsOf(DockHolder), FString(TEXT("RS_Name:Dock")));
    TestEqualSensitive(TEXT("applied: the FName holder carries its label"), TagsOf(PierHolder), FString(TEXT("RS_Name:Pier")));
    for (const AActor* A : { YardNewcomer, DockNewcomer, PierNewcomer })
    {
        TestEqual(FString::Printf(TEXT("applied: newcomer '%s' is not written"), *A->GetName()), TagsOf(A), FString(TEXT("")));
    }
    return true;
}

// ----------------------------------------------------------------------------
// restamp
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesRestampTest,
    "RealisticSensors.ActorNames.Restamp", TestFlags)

bool FRSActorNamesRestampTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    AActor* Untagged  = SpawnActor(Lv.World, TEXT("R_Untagged"),  TEXT("Uno"));
    AActor* Stale     = SpawnActor(Lv.World, TEXT("R_Stale"),     TEXT("Sierra"), { TEXT("RS_Name:Old") });
    AActor* Multi     = SpawnActor(Lv.World, TEXT("R_Multi"),     TEXT("Mike"),   { TEXT("RS_Name=Mike"), TEXT("RS_Name=Mike2") });
    AActor* Refused   = SpawnActor(Lv.World, TEXT("R_Refused"),   TEXT("Romeo"),  { TEXT("RS_Name=bad name") });
    AActor* Original  = SpawnActor(Lv.World, TEXT("R_Original"),  TEXT("Crate"),  { TEXT("RS_Name:Crate") });
    AActor* Duplicate = SpawnActor(Lv.World, TEXT("R_Duplicate"), TEXT("Crate2"), { TEXT("RS_Name:Crate") });
    // Two actors that swap names: each wants the name the other carries now.
    AActor* SwapA     = SpawnActor(Lv.World, TEXT("R_SwapA"),     TEXT("Xray"),   { TEXT("RS_Name:Yankee") });
    AActor* SwapB     = SpawnActor(Lv.World, TEXT("R_SwapB"),     TEXT("Yankee"), { TEXT("RS_Name:Xray") });
    const TArray<AActor*> Named = { Stale, Multi, Refused, Original, Duplicate, SwapA, SwapB };

    // WITHOUT restamp: only the actor that was never named.
    const FRsActorNameAudit Plain = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    TestEqualSensitive(TEXT("without restamp: the untagged actor is stamped"), PlanOf(Plain, Untagged), FString(TEXT("stamp:Uno")));
    for (const AActor* A : Named)
    {
        TestEqual(FString::Printf(TEXT("without restamp: '%s' is left alone"), *A->GetName()), PlanOf(Plain, A), FString(TEXT("none")));
    }
    TArray<FString> Before;
    for (const AActor* A : Named) { Before.Add(TagsOf(A)); }
    const FRsActorNameTagResult First = FRsActorNames::TagWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    TestEqual(TEXT("without restamp: one actor tagged"), First.NumTagged, 1);
    TestEqualSensitive(TEXT("...the untagged one"), TagsOf(Untagged), FString(TEXT("RS_Name:Uno")));
    for (int32 i = 0; i < Named.Num(); ++i)
    {
        TestEqualSensitive(*FString::Printf(TEXT("without restamp: '%s' keeps its tags"), *Named[i]->GetName()), TagsOf(Named[i]), Before[i]);
    }

    // WITH restamp: stale, multi and refused are rewritten too.
    const FRsActorNameAudit Plan = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true);
    TestEqualSensitive(TEXT("restamp: stale"), PlanOf(Plan, Stale), FString(TEXT("stamp:Sierra")));
    TestEqualSensitive(TEXT("restamp: multi"), PlanOf(Plan, Multi), FString(TEXT("stamp:Mike")));
    TestEqualSensitive(TEXT("restamp: refused"), PlanOf(Plan, Refused), FString(TEXT("stamp:Romeo")));
    TestEqualSensitive(TEXT("restamp: the duplicate takes its own label"), PlanOf(Plan, Duplicate), FString(TEXT("stamp:Crate2")));
    TestEqual(TEXT("restamp: its original is not touched"), PlanOf(Plan, Original), FString(TEXT("none")));
    TestEqualSensitive(TEXT("restamp: a swap, one half"), PlanOf(Plan, SwapA), FString(TEXT("stamp:Xray")));
    TestEqualSensitive(TEXT("restamp: a swap, the other"), PlanOf(Plan, SwapB), FString(TEXT("stamp:Yankee")));
    TestEqual(TEXT("restamp: an actor that is clean is not touched"), PlanOf(Plan, Untagged), FString(TEXT("none")));

    const FRsActorNameTagResult Second = FRsActorNames::TagWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true);
    TestEqual(TEXT("restamp: six actors tagged"), Second.NumTagged, 6);
    TestEqualSensitive(TEXT("stale -> its label"), TagsOf(Stale), FString(TEXT("RS_Name:Sierra")));
    TestEqualSensitive(TEXT("multi -> ONE tag"), TagsOf(Multi), FString(TEXT("RS_Name:Mike")));
    TestEqualSensitive(TEXT("refused -> its label"), TagsOf(Refused), FString(TEXT("RS_Name:Romeo")));
    TestEqualSensitive(TEXT("the duplicate -> its own label"), TagsOf(Duplicate), FString(TEXT("RS_Name:Crate2")));
    TestEqualSensitive(TEXT("the original as it was"), TagsOf(Original), FString(TEXT("RS_Name:Crate")));
    TestEqualSensitive(TEXT("the swap, one half"), TagsOf(SwapA), FString(TEXT("RS_Name:Xray")));
    TestEqualSensitive(TEXT("the swap, the other"), TagsOf(SwapB), FString(TEXT("RS_Name:Yankee")));

    const FRsActorNameAudit After = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true);
    TestEqual(TEXT("afterwards the duplicate is clean"), ProblemsOf(After, Duplicate), FString(TEXT("")));
    TestEqual(TEXT("...and its original"), ProblemsOf(After, Original), FString(TEXT("")));
    TestEqual(TEXT("...and the whole scope"), FString(After.GetVerdict()), FString(TEXT("clean")));
    TestEqual(TEXT("...with nothing left to do"), After.NumStamp + After.NumBlocked, 0);
    return true;
}

// ----------------------------------------------------------------------------
// The stamp rebuilds
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesStampTest,
    "RealisticSensors.ActorNames.StampRebuilds", TestFlags)

bool FRSActorNamesStampTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    AActor* Equals    = SpawnActor(Lv.World, TEXT("S_Equals"),    TEXT("Alpha"),   { TEXT("Keep1"), TEXT("RS_Name=Old"), TEXT("Keep2") });
    AActor* Colon     = SpawnActor(Lv.World, TEXT("S_Colon"),     TEXT("Bravo"),   { TEXT("RS_Name:Older"), TEXT("KeepB") });
    AActor* Malformed = SpawnActor(Lv.World, TEXT("S_Malformed"), TEXT("Charlie"), { TEXT("KeepC"), TEXT("RS_Name"), TEXT("RS_Seg=7") });
    AActor* Two       = SpawnActor(Lv.World, TEXT("S_Two"),       TEXT("Delta"),   { TEXT("rs_name=One"), TEXT("KeepD"), TEXT("RS_Name:Two"), TEXT("RS_Name=") });
    AActor* None      = SpawnActor(Lv.World, TEXT("S_None"),      TEXT("Echo"),    { TEXT("KeepE") });

    UPackage* Package = Lv.World->GetPackage();
    Package->SetDirtyFlag(false);
    const FRsActorNameTagResult Tagged = FRsActorNames::TagWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true);
    TestEqual(TEXT("the Tag was applied"), Tagged.Refusal, FString());
    TestEqual(TEXT("five actors tagged"), Tagged.NumTagged, 5);

    // Exactly one RS_Name tag each; every other tag where it was, in its order.
    TestEqualSensitive(TEXT("'=' replaced"), TagsOf(Equals), FString(TEXT("Keep1|Keep2|RS_Name:Alpha")));
    TestEqualSensitive(TEXT("':' replaced"), TagsOf(Colon), FString(TEXT("KeepB|RS_Name:Bravo")));
    TestEqualSensitive(TEXT("a malformed one replaced"), TagsOf(Malformed), FString(TEXT("KeepC|RS_Seg=7|RS_Name:Charlie")));
    TestEqualSensitive(TEXT("two, and an empty one, replaced by one"), TagsOf(Two), FString(TEXT("KeepD|RS_Name:Delta")));
    TestEqualSensitive(TEXT("none: added"), TagsOf(None), FString(TEXT("KeepE|RS_Name:Echo")));
    for (const AActor* A : { Equals, Colon, Malformed, Two, None })
    {
        const FRsNameTags Read = FSensorExportUtils::ReadRsNameTags(A, ERsNameTagRead::AllTags);
        TestTrue(FString::Printf(TEXT("'%s': one tag carries the key, and it is valid"), *A->GetName()),
            Read.TagCount == 1 && Read.Status == ERsNameTagStatus::Valid);
    }

    // Modify() before the write is what makes the next save keep the tag: the package is dirty,
    // and it is the one the result names.
    TestTrue(TEXT("the actors' package is dirty"), Package->IsDirty());
    TestTrue(FString::Printf(TEXT("packages_touched names it (got: %s)"), *FString::Join(Tagged.PackagesTouched, TEXT(", "))),
        Tagged.PackagesTouched.Contains(Package->GetName()));
    return true;
}

// ----------------------------------------------------------------------------
// Actors no saved tag can name
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesUnnameableTest,
    "RealisticSensors.ActorNames.Unnameable", TestFlags)

bool FRSActorNamesUnnameableTest::RunTest(const FString& Parameters)
{
    auto MakeChild = [](UWorld* World, const TCHAR* HostName, const TCHAR* HostLabel, std::initializer_list<const TCHAR*> HostTags) -> AActor*
    {
        ATestChildActorHost* Host = SpawnActor<ATestChildActorHost>(World, HostName, HostLabel, HostTags);
        Host->Payload->SetChildActorClass(AActor::StaticClass());
        if (!Host->Payload->GetChildActor()) { Host->Payload->CreateChildActor(); }
        return Host->Payload->GetChildActor();
    };

    // A child actor named by its class's defaults — a valid RS_Name that is not its label — and
    // nothing else wrong in the level: CLEAN. No saved tag can name it, and that is not a problem.
    {
        FEditorLevel Lv;
        AActor* Child = MakeChild(Lv.World, TEXT("U_NamedHost"), TEXT("Rig"), { TEXT("RS_Track"), TEXT("RS_Name:Rig") });
        if (!TestNotNull(TEXT("the host has its child actor"), Child)) { return false; }
        Child->Tags.Add(FName(TEXT("RS_Track")));
        Child->Tags.Add(FName(TEXT("RS_Name:Payload")));

        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), /*bRestamp*/ true);
        const FRsActorNameRow* Row = RowOf(Audit, Child);
        TestTrue(FString::Printf(TEXT("a child actor is said to be unnameable, and why (it says: %s)"), Row ? *Row->UnnameableReason : TEXT("")),
            Row && Row->bUnnameable && Row->UnnameableReason.Contains(TEXT("child actor")));
        TestEqual(TEXT("...its label is not its name, and stale is not judged on it"), ProblemsOf(Audit, Child), FString(TEXT("")));
        TestTrue(TEXT("...so the row carries no problem"), Row && !Row->HasProblem(/*bAllowStale*/ false));
        TestEqual(TEXT("...it is counted as information"), Audit.NumUnnameable, 1);
        TestEqual(TEXT("...it is never planned"), PlanOf(Audit, Child), FString(TEXT("none")));
        TestEqual(TEXT("a level whose only oddity is a validly named child actor is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
    }

    // Unnameable AND untagged: a problem, through `untagged` — and never stamped.
    FEditorLevel Lv;
    AActor* Child = MakeChild(Lv.World, TEXT("U_Host"), TEXT("Rig"), { TEXT("RS_Track") });
    if (!TestNotNull(TEXT("the host has its child actor"), Child)) { return false; }
    AActor* Host = Child->GetParentActor();
    Child->Tags.Add(FName(TEXT("RS_Track")));

    FActorSpawnParameters TransientParams;
    TransientParams.Name = FName(TEXT("U_Transient"));
    TransientParams.ObjectFlags = RF_Transient;
    AActor* Transient = Lv.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, TransientParams);
    Transient->Tags.Add(FName(TEXT("RS_Track")));

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), /*bRestamp*/ true);
    const FRsActorNameRow* ChildRow = RowOf(Audit, Child);
    const FRsActorNameRow* TransientRow = RowOf(Audit, Transient);
    TestEqual(TEXT("an untagged child actor: untagged"), ProblemsOf(Audit, Child), FString(TEXT("untagged")));
    TestTrue(FString::Printf(TEXT("...and unnameable, with why (it says: %s)"), ChildRow ? *ChildRow->UnnameableReason : TEXT("")),
        ChildRow && ChildRow->bUnnameable && ChildRow->UnnameableReason.Contains(TEXT("child actor")));
    // The advice, in this order: in a level duplicated for play-in-editor the child is created
    // again and a placed parent's Construction Script does not run again, so a tag set in the
    // EDITOR world (by hand or by that script) is not in the play world — nothing is claimed of a
    // packaged build (a consuming project found the Construction Script's tag absent from a saved
    // level; no packaged build was run); Set RS Name in the PLAY world BEFORE
    // the plugin takes the child in — the parent's BeginPlay usually does, but not once the plugin
    // holds its name (a recording that writes it, a segmentation sensor that registered it, which
    // hold names with no session running too), and Set RS Name says why; and a SAVED name, which
    // passes the check before a render too: a tag in the parent Blueprint's Child Actor Template
    // (one name per parent class: a parent placed once; ChildActorTemplateTagNamesTheChild runs
    // its spawn half) or a name in the child CLASS's defaults (one name per child class).
    // NOTE: "name it with Set RS Name" by itself is what the text said first, and what a reader
    // followed into a Construction Script, where the name does not reach the play world; "its
    // parent's BeginPlay reaches the child" alone is what it said next, and a recording started
    // first refuses it there; "unless a recording is already running" was next, and a
    // segmentation sensor holds names with no recording.
    if (ChildRow)
    {
        const FString& Why = ChildRow->UnnameableReason;
        TArray<int32> At;
        for (const TCHAR* Needle : {
                 TEXT("in a level duplicated for play-in-editor - what a Movie Render Queue render plays - the child is created again from its template"),
                 TEXT("a placed parent's Construction Script does not run again"),
                 TEXT("so a tag set on it in the editor world, by hand or by that script, is not in the play world"),
                 TEXT("name it in the play world with Set RS Name before the plugin takes it in"),
                 TEXT("its parent's BeginPlay usually does, but not once the plugin holds its name"),
                 TEXT("a recording that writes it or a segmentation sensor that registered it does, and Set RS Name says why when it refuses"),
                 TEXT("or give it a saved name, which passes the check before a render too"),
                 TEXT("a tag in its parent Blueprint's Child Actor Template, one name per parent class, which suits a parent placed once"),
                 TEXT("or a name in the child class's defaults, one name per child class") })
        {
            At.Add(Why.Find(Needle, ESearchCase::CaseSensitive));
        }
        bool bInOrder = !At.Contains(INDEX_NONE);
        for (int32 i = 1; i < At.Num(); ++i) { bInOrder &= At[i - 1] < At[i]; }
        TestTrue(FString::Printf(TEXT("...the advice says where a tag does not reach, then where and when to name it, then limits a class-default name (it says: %s)"), *Why),
            bInOrder);
        TestFalse(TEXT("...and no longer says Set RS Name without saying WHERE"), Why.Contains(TEXT("(name it with Set RS Name")));
        TestFalse(TEXT("...nor that the parent's BeginPlay reaches the child without its condition"), Why.Contains(TEXT("reaches the child of a placed parent")));
        TestFalse(TEXT("...nor that a Construction Script never runs again when a level plays (it does in an uncooked game loaded from disk)"),
            Why.Contains(TEXT("does not run again when the level plays")));
        TestFalse(TEXT("...and does not offer the class defaults first"), Why.Contains(TEXT("name it in the child class's defaults")));
        TestFalse(TEXT("...nor the incomplete condition \"unless a recording is already running\""), Why.Contains(TEXT("unless a recording")));
        // A packaged build is NOT established (a consuming project found, in a saved level, the
        // child without the tag its placed parent's Construction Script gave it): the reason claims
        // nothing about it.
        TestFalse(TEXT("...and claims nothing about a cooked build"), Why.Contains(TEXT("cooked"), ESearchCase::IgnoreCase));
        // The opening says why a hand-set tag does not last — and nothing of saving: the child is
        // saved with its level, and created again from its template at each Construction Script run.
        TestTrue(TEXT("...and opens with when the child is created again, and that a hand-set tag does not last"),
            Why.StartsWith(TEXT("a child actor: its parent's component creates it again from its template whenever the parent's "
                                "Construction Script runs and when the level is duplicated for play-in-editor, so a tag set on it "
                                "by hand does not last ("), ESearchCase::CaseSensitive));
        TestFalse(TEXT("...and does not say a tag on it is not saved"), Why.Contains(TEXT("is not saved")));
        // ONE parenthesis: the session-start Warning and render_api print the reason inside
        // brackets of their own.
        int32 Opens = 0;
        for (const TCHAR C : Why) { Opens += (C == TEXT('(')) ? 1 : 0; }
        TestEqual(TEXT("...in one parenthesis"), Opens, 1);
    }
    TestEqual(TEXT("...never planned"), PlanOf(Audit, Child), FString(TEXT("none")));
    TestEqual(TEXT("an untagged transient actor: untagged"), ProblemsOf(Audit, Transient), FString(TEXT("untagged")));
    TestTrue(TEXT("...and unnameable, with why"), TransientRow && TransientRow->bUnnameable && TransientRow->UnnameableReason.Contains(TEXT("transient")));
    TestEqual(TEXT("...never planned"), PlanOf(Audit, Transient), FString(TEXT("none")));
    TestEqualSensitive(TEXT("its host is an actor of the level: stamped"), PlanOf(Audit, Host), FString(TEXT("stamp:Rig")));
    // Both are unnameable and only untagged: named in the play world or not at all, not a problem of
    // the level (owner's decision 2026-10-14; .PlayWorldOnly).
    // Only the CHILD actor: a transient actor never reaches a play world, and is a problem as before.
    TestTrue(TEXT("...the child is named in the play world or not at all; the transient one is not"),
        ChildRow && ChildRow->IsPlayWorldOnly() && TransientRow && !TransientRow->IsPlayWorldOnly());
    const FRsActorNameRow* HostRow = RowOf(Audit, Host);
    TestTrue(TEXT("...so the child is not a problem; the transient actor and the untagged HOST are"),
        ChildRow && !ChildRow->HasProblem(false) && TransientRow && TransientRow->HasProblem(false) && HostRow && HostRow->HasProblem(false));
    TestEqual(TEXT("the verdict: problems, through the host and the transient actor"), FString(Audit.GetVerdict()), FString(TEXT("problems")));

    FRsActorNames::TagWorld(Lv.World, TEXT("exported"), /*bRestamp*/ true);
    TestEqualSensitive(TEXT("applied: the child actor carries no RS_Name"), TagsOf(Child), FString(TEXT("RS_Track")));
    TestEqualSensitive(TEXT("applied: nor the transient one"), TagsOf(Transient), FString(TEXT("RS_Track")));
    TestEqualSensitive(TEXT("applied: the host does"), TagsOf(Host), FString(TEXT("RS_Track|RS_Name:Rig")));
    return true;
}

// ----------------------------------------------------------------------------
// In a game world: spawned actors are listed, and nothing is planned
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSpawnedTest,
    "RealisticSensors.ActorNames.SpawnedRowsAreListedNotPlanned", TestFlags)

bool FRSActorNamesSpawnedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    AActor* Placed = SpawnActor(Lv.World, TEXT("G_Placed"), TEXT("Twin"), { TEXT("RS_Track"), TEXT("RS_Name:Twin") });
    AActor* PlacedBare = SpawnActor(Lv.World, TEXT("G_PlacedBare"), TEXT("Bare"), { TEXT("RS_Track") });
    // What the engine does as a world initializes: a TRANSIENT plain actor, there before the
    // level is initialized for play (the Chaos debug-draw actor is one). It reads as a level's
    // own to the engine's mark, and no level saved it.
    FActorSpawnParameters EngineLike;
    EngineLike.Name = FName(TEXT("G_EngineSpawned"));
    EngineLike.ObjectFlags = RF_Transient;
    AActor* EngineSpawned = Lv.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, EngineLike);
    Lv.InitializeForPlay();
    AActor* Spawned = SpawnActor(Lv.World, TEXT("G_Spawned"), TEXT("Late"), { TEXT("RS_Track"), TEXT("RS_Name:Twin") });
    AActor* SpawnedBare = SpawnActor(Lv.World, TEXT("G_SpawnedBare"), TEXT("LateBare"), { TEXT("RS_Track") });
    // Named, uniquely, and its label is something else: on a placed actor that is `stale`.
    AActor* SpawnedNamed = SpawnActor(Lv.World, TEXT("G_SpawnedNamed"), TEXT("LateNamed"), { TEXT("RS_Track"), TEXT("RS_Name:Drone") });

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), /*bRestamp*/ true);
    TestTrue(TEXT("a game world, and it says so"), Audit.bGameWorld);
    TestEqual(TEXT("the rows: two placed, three spawned"), Audit.Rows.Num(), 5);
    TestTrue(FString::Printf(TEXT("the spawned actors of the world are counted (%d)"), Audit.ActorsSpawned), Audit.ActorsSpawned >= 3);
    for (const AActor* A : { Placed, PlacedBare })
    {
        const FRsActorNameRow* Row = RowOf(Audit, A);
        TestTrue(FString::Printf(TEXT("placed '%s' is a row, not marked spawned"), *A->GetName()), Row && !Row->bSpawned);
    }
    for (const AActor* A : { Spawned, SpawnedBare, SpawnedNamed })
    {
        const FRsActorNameRow* Row = RowOf(Audit, A);
        if (!TestNotNull(*FString::Printf(TEXT("spawned '%s' is a row"), *A->GetName()), Row)) { continue; }
        TestTrue(FString::Printf(TEXT("spawned '%s' is marked spawned"), *A->GetName()), Row->bSpawned);
        TestTrue(FString::Printf(TEXT("spawned '%s' is not `unnameable` and not `stale`"), *A->GetName()), !Row->bUnnameable && !Row->bStale);
    }
    // Its problems are real: they count toward the verdict.
    TestEqual(TEXT("an untagged spawned actor: untagged"), ProblemsOf(Audit, SpawnedBare), FString(TEXT("untagged")));
    TestEqual(TEXT("a spawned actor under a placed actor's name: shared"), ProblemsOf(Audit, Spawned), FString(TEXT("shared")));
    TestEqual(TEXT("...and the placed one, with it"), ProblemsOf(Audit, Placed), FString(TEXT("shared")));
    TestEqual(TEXT("a spawned actor with a name of its own: no problem"), ProblemsOf(Audit, SpawnedNamed), FString(TEXT("")));
    const FRsActorNameRow* PlacedRow = RowOf(Audit, Placed);
    TestTrue(TEXT("the placed one names the spawned one by path"),
        PlacedRow && PlacedRow->SharedWith.Num() == 1 && PlacedRow->SharedWith[0] == Spawned->GetPathName());
    TestEqual(TEXT("the verdict"), FString(Audit.GetVerdict()), FString(TEXT("problems")));

    // A spawned actor whose name reaches NO output is not a row, whatever the scope: the game
    // mode, the player controller, the HUD are such actors, and nobody's to name.
    AActor* SpawnedScenery = SpawnActor(Lv.World, TEXT("G_SpawnedScenery"), TEXT("LateScenery"));
    const FRsActorNameAudit ByClass = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), /*bRestamp*/ false);
    TestNull(TEXT("a spawned actor nothing exports is not a row of a class scope"), RowOf(ByClass, SpawnedScenery));
    TestTrue(TEXT("precondition: the engine's mark reads the transient actor as the level's own"), EngineSpawned->IsNetStartupActor());
    TestNull(TEXT("...nor is a transient actor the engine spawned as the world initialized"), RowOf(ByClass, EngineSpawned));
    TestTrue(TEXT("...the exported spawned ones and the placed ones are"),
        RowOf(ByClass, SpawnedBare) && RowOf(ByClass, Spawned) && RowOf(ByClass, Placed));
    TArray<FString> ClassRows;
    for (const FRsActorNameRow& Row : ByClass.Rows) { ClassRows.Add(Row.Name); }
    TestEqual(FString::Printf(TEXT("...the class scope: two placed, three exported spawned (got: %s)"), *FString::Join(ClassRows, TEXT(", "))),
        ByClass.Rows.Num(), 5);
    TestTrue(FString::Printf(TEXT("...and it is still counted as spawned (%d)"), ByClass.ActorsSpawned), ByClass.ActorsSpawned >= 5);

    // Nothing is planned in a game world: a Tag is refused there, so a plan could not be applied.
    TestFalse(TEXT("no plan is computed"), Audit.bPlanned);
    for (const AActor* A : { Placed, PlacedBare, Spawned, SpawnedBare, SpawnedNamed })
    {
        TestEqual(FString::Printf(TEXT("'%s': no plan"), *A->GetName()), PlanOf(Audit, A), FString(TEXT("none")));
    }
    TestEqual(TEXT("the plan counts"), Audit.NumStamp + Audit.NumBlocked, 0);
    return true;
}

// ----------------------------------------------------------------------------
// One actor judged alone: the audit's rules
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesJudgeActorTest,
    "RealisticSensors.ActorNames.JudgeActorIsTheAuditsRule", TestFlags)

bool FRSActorNamesJudgeActorTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    AActor* Placed     = SpawnActor(Lv.World, TEXT("J_Placed"),     TEXT("Placed"),     { TEXT("RS_Track"), TEXT("RS_Name:Gate") });
    AActor* PlacedBare = SpawnActor(Lv.World, TEXT("J_PlacedBare"), TEXT("PlacedBare"), { TEXT("RS_Track") });
    Lv.InitializeForPlay();
    AActor* Named   = SpawnActor(Lv.World, TEXT("J_Named"),   TEXT("Named"),   { TEXT("RS_Track"), TEXT("RS_Name:Scout") });
    AActor* Bare    = SpawnActor(Lv.World, TEXT("J_Bare"),    TEXT("Bare"),    { TEXT("RS_Track") });
    AActor* Unsafe  = SpawnActor(Lv.World, TEXT("J_Unsafe"),  TEXT("Unsafe"),  { TEXT("RS_Track"), TEXT("RS_Name=bad name") });
    AActor* Empty   = SpawnActor(Lv.World, TEXT("J_Empty"),   TEXT("Empty"),   { TEXT("RS_Track"), TEXT("RS_Name") });
    AActor* Multi   = SpawnActor(Lv.World, TEXT("J_Multi"),   TEXT("Multi"),   { TEXT("RS_Track"), TEXT("RS_Name=First"), TEXT("RS_Name:Second") });
    AActor* Both    = SpawnActor(Lv.World, TEXT("J_Both"),    TEXT("Both"),    { TEXT("RS_Track"), TEXT("RS_Name=bad name"), TEXT("RS_Name=Good") });
    AActor* Scenery = SpawnActor(Lv.World, TEXT("J_Scenery"), TEXT("Scenery"));

    // Row by row: the standing says what the audit's row says. Neither logs.
    FLineCapture Quiet({ TEXT("RS_Name"), TEXT("ActorNames") });
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), /*bRestamp*/ false);
    for (const AActor* A : { Placed, PlacedBare, Named, Bare, Unsafe, Empty, Multi, Both })
    {
        const FRsActorNameRow* Row = RowOf(Audit, A);
        if (!TestNotNull(*FString::Printf(TEXT("'%s' is a row of the exported scope"), *A->GetName()), Row)) { continue; }
        const FRsActorNameStanding S = FRsActorNames::JudgeActor(A);
        TestTrue(FString::Printf(TEXT("'%s': in the audit's scope, as its row is"), *A->GetName()), FRsNameRegistry::MightAnyWrite(A, FRsWorldSensors()));
        TestTrue(FString::Printf(TEXT("'%s': created at runtime, as its row says"), *A->GetName()), S.bSpawned == Row->bSpawned);
        TestTrue(FString::Printf(TEXT("'%s': untagged / refused / multi, as its row says"), *A->GetName()),
            S.bUntagged == Row->bUntagged && S.bRefused == Row->bRefused && S.bMulti == Row->bMulti);
        TestEqualSensitive(*FString::Printf(TEXT("'%s': the export name of its row"), *A->GetName()), S.ExportName, Row->ExportName);
    }
    TestEqual(FString::Printf(TEXT("neither logs (got: %s)"), *FString::Join(Quiet.Lines, TEXT(" | "))), Quiet.Lines.Num(), 0);

    // Which of a session's two lists the standing sends a held actor to: not named by one usable
    // tag (IsUnnamed), then created at runtime or not.
    TestTrue(TEXT("a placed untagged actor: unnamed, and not created at runtime"),
        FRsActorNames::JudgeActor(PlacedBare).IsUnnamed() && !FRsActorNames::JudgeActor(PlacedBare).bSpawned);
    TestFalse(TEXT("a placed named one is not unnamed"), FRsActorNames::JudgeActor(Placed).IsUnnamed());
    TestFalse(TEXT("nor one created at runtime with a usable name"), FRsActorNames::JudgeActor(Named).IsUnnamed());
    TestTrue(TEXT("untagged, an unsafe tag, a tag with no value, two tags: each is unnamed"),
        FRsActorNames::JudgeActor(Bare).IsUnnamed() && FRsActorNames::JudgeActor(Unsafe).IsUnnamed()
        && FRsActorNames::JudgeActor(Empty).IsUnnamed() && FRsActorNames::JudgeActor(Multi).IsUnnamed());

    // What a marked level's Warning calls `created at runtime`: that, AND in the audit's scope.
    TestFalse(TEXT("a placed untagged actor is the level's: the Tag's to fix"), IsUnnamedSpawnedExport(PlacedBare));
    TestFalse(TEXT("a placed named one"), IsUnnamedSpawnedExport(Placed));
    TestFalse(TEXT("created at runtime with a usable name"), IsUnnamedSpawnedExport(Named));
    TestTrue(TEXT("created at runtime, untagged"), IsUnnamedSpawnedExport(Bare));
    TestTrue(TEXT("created at runtime, an unsafe tag"), IsUnnamedSpawnedExport(Unsafe));
    TestTrue(TEXT("created at runtime, a tag with no value"), IsUnnamedSpawnedExport(Empty));
    TestTrue(TEXT("created at runtime, two tags"), IsUnnamedSpawnedExport(Multi));
    TestEqualSensitive(TEXT("...its problems as an audit names them"), FRsActorNames::JudgeActor(Multi).ProblemsText(), FString(TEXT("multi")));
    TestEqualSensitive(TEXT("...a tag with no value is a refused one"), FRsActorNames::JudgeActor(Empty).ProblemsText(), FString(TEXT("refused")));
    TestEqualSensitive(TEXT("...and joined when there are two"), FRsActorNames::JudgeActor(Both).ProblemsText(), FString(TEXT("refused, multi")));

    // Out of the mark's scope: created at runtime and untagged, and its name reaches no output.
    // NOTE: the standing does not say whether an actor is exported — that is the audit's scope
    // (FRsNameRegistry::MightAnyWrite), asked beside it. A session does not ask it of an actor it holds.
    const FRsActorNameStanding Out = FRsActorNames::JudgeActor(Scenery);
    TestNull(TEXT("precondition: an actor nothing exports is no row"), RowOf(Audit, Scenery));
    TestTrue(TEXT("...its standing is of its own tags and making: created at runtime, untagged"), Out.bSpawned && Out.bUntagged && Out.IsUnnamed());
    TestTrue(TEXT("...and the audit's scope is what leaves it out"), !FRsNameRegistry::MightAnyWrite(Scenery, FRsWorldSensors()) && !IsUnnamedSpawnedExport(Scenery));

    // Outside a game world nothing is "created at runtime"; and no actor is nothing.
    FEditorLevel Editor;
    AActor* EditorBare = SpawnActor(Editor.World, TEXT("J_EditorBare"), TEXT("EditorBare"), { TEXT("RS_Track") });
    const FRsActorNameStanding InEditor = FRsActorNames::JudgeActor(EditorBare);
    TestTrue(TEXT("an editor level's untagged exported actor: not created at runtime"),
        FRsNameRegistry::MightAnyWrite(EditorBare, FRsWorldSensors()) && InEditor.bUntagged && !InEditor.bSpawned && !IsUnnamedSpawnedExport(EditorBare));
    const FRsActorNameStanding Nobody = FRsActorNames::JudgeActor(nullptr);
    TestTrue(TEXT("no actor: nothing set"), Nobody.ExportName.IsEmpty() && !Nobody.bSpawned && !Nobody.bUntagged && !Nobody.bRefused && !Nobody.bMulti && !Nobody.IsUnnamed());
    return true;
}

// ----------------------------------------------------------------------------
// The JSON
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesJsonTest,
    "RealisticSensors.ActorNames.Json", TestFlags)

bool FRSActorNamesJsonTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    SpawnActor(Lv.World, TEXT("J_Clean"),     TEXT("Lamp"),    { TEXT("RS_Name:Lamp") });
    SpawnActor(Lv.World, TEXT("J_Untagged"),  TEXT("Bare"));
    SpawnActor(Lv.World, TEXT("J_Untagged2"), TEXT("Bare2"));
    SpawnActor(Lv.World, TEXT("J_Unsafe"),    TEXT("Truck"),   { TEXT("RS_Name=Truck 1") });
    SpawnActor(Lv.World, TEXT("J_Multi"),     TEXT("First"),   { TEXT("RS_Name=First"), TEXT("RS_Name:Second") });
    SpawnActor(Lv.World, TEXT("J_Stale"),     TEXT("NewName"), { TEXT("RS_Name:OldName") });
    // `shared`: two EXPORTED actors under one name. `shared_with_unexported`: two that nothing exports.
    SpawnActor(Lv.World, TEXT("J_Original"),  TEXT("Crate"),   { TEXT("RS_Track"), TEXT("RS_Name:Crate") });
    SpawnActor(Lv.World, TEXT("J_Duplicate"), TEXT("Crate2"),  { TEXT("RS_Track"), TEXT("RS_Name:Crate") });
    SpawnActor(Lv.World, TEXT("J_QuietA"),    TEXT("Bench"),   { TEXT("RS_Name:Bench") });
    SpawnActor(Lv.World, TEXT("J_QuietB"),    TEXT("Bench"),   { TEXT("RS_Name:Bench") });
    SpawnActor(Lv.World, TEXT("J_BlockedA"),  TEXT("Rock"));
    SpawnActor(Lv.World, TEXT("J_BlockedB"),  TEXT("rock"));
    FActorSpawnParameters TransientParams;
    TransientParams.Name = FName(TEXT("J_Transient"));
    TransientParams.ObjectFlags = RF_Transient;
    Lv.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, TransientParams);

    const TSharedPtr<FJsonObject> Root = ParseJson(URsActorNameLibrary::AuditActorNames(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true));
    if (!TestTrue(TEXT("AuditActorNames replies JSON"), Root.IsValid())) { return false; }

    for (const TCHAR* Field : { TEXT("verdict"), TEXT("error"), TEXT("scope"), TEXT("scope_source"), TEXT("level_mark"), TEXT("restamp"),
                                TEXT("stale_allowed"), TEXT("labels"), TEXT("planned"), TEXT("game_world"), TEXT("actors_in_world"),
                                TEXT("actors_spawned"), TEXT("actors_in_scope"), TEXT("not_loaded"), TEXT("not_loaded_sublevels"),
                                TEXT("not_loaded_actors"), TEXT("dropped_sublevels"), TEXT("levels"), TEXT("judged_at_end"), TEXT("counts"),
                                TEXT("plan_counts"), TEXT("rows") })
    {
        TestTrue(FString::Printf(TEXT("field `%s`"), Field), Root->HasField(Field));
    }
    TestEqual(TEXT("verdict"), Root->GetStringField(TEXT("verdict")), FString(TEXT("problems")));
    // The maps whose files hold what was compared: here the one level, which has no file.
    const TArray<TSharedPtr<FJsonValue>>* LevelsField = nullptr;
    TestTrue(TEXT("levels: the persistent level's package, and no file for a level never saved"),
        Root->TryGetArrayField(TEXT("levels"), LevelsField) && LevelsField->Num() == 1
        && (*LevelsField)[0]->AsObject()->GetStringField(TEXT("package")) == Lv.World->GetPackage()->GetName()
        && (*LevelsField)[0]->AsObject()->GetStringField(TEXT("file")).IsEmpty());
    TestEqualSensitive(TEXT("scope"), Root->GetStringField(TEXT("scope")), FString(TEXT("class:Actor")));
    TestEqual(TEXT("scope_source"), Root->GetStringField(TEXT("scope_source")), FString(TEXT("argument")));
    TestTrue(TEXT("restamp, labels, planned, not a game world"),
        Root->GetBoolField(TEXT("restamp")) && Root->GetBoolField(TEXT("labels")) && Root->GetBoolField(TEXT("planned"))
        && !Root->GetBoolField(TEXT("game_world")));

    const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
    const TSharedPtr<FJsonObject>* Counts = nullptr;
    const TSharedPtr<FJsonObject>* Plans = nullptr;
    if (!TestTrue(TEXT("rows, counts and plan_counts have their shapes"),
            Root->TryGetArrayField(TEXT("rows"), Rows) && Root->TryGetObjectField(TEXT("counts"), Counts)
            && Root->TryGetObjectField(TEXT("plan_counts"), Plans)))
    {
        return false;
    }
    TestEqual(TEXT("actors_in_scope is the row count"), static_cast<int32>(Root->GetNumberField(TEXT("actors_in_scope"))), Rows->Num());
    TestEqual(TEXT("the thirteen fixtures are the rows"), Rows->Num(), 13);

    // Count the rows by hand: every `counts` entry is the number of rows that carry it.
    TMap<FString, int32> ByProblem;
    TMap<FString, int32> ByPlan;
    for (const TSharedPtr<FJsonValue>& V : *Rows)
    {
        const TSharedPtr<FJsonObject> Row = V->AsObject();
        if (!TestTrue(TEXT("a row is an object"), Row.IsValid())) { continue; }
        for (const TCHAR* Field : { TEXT("path"), TEXT("name"), TEXT("class"), TEXT("export_name"), TEXT("rs_names"), TEXT("spawned"),
                                    TEXT("label"), TEXT("wanted"), TEXT("problems"), TEXT("unnameable"), TEXT("unnameable_reason"),
                                    TEXT("play_world_only"), TEXT("play_time_only_route"), TEXT("shared_with_unexported"),
                                    TEXT("shared_with"), TEXT("shared_with_count"), TEXT("plan"), TEXT("stamp_value"), TEXT("blocked_reason") })
        {
            TestTrue(FString::Printf(TEXT("row field `%s` (row %s)"), Field, *Row->GetStringField(TEXT("name"))), Row->HasField(Field));
        }
        for (const TSharedPtr<FJsonValue>& P : Row->GetArrayField(TEXT("problems"))) { ++ByProblem.FindOrAdd(P->AsString()); }
        if (Row->GetBoolField(TEXT("unnameable"))) { ++ByProblem.FindOrAdd(TEXT("unnameable")); }
        if (Row->GetBoolField(TEXT("shared_with_unexported"))) { ++ByProblem.FindOrAdd(TEXT("shared_with_unexported")); }
        ++ByPlan.FindOrAdd(Row->GetStringField(TEXT("plan")));
        TestEqualSensitive(*FString::Printf(TEXT("class (row %s)"), *Row->GetStringField(TEXT("name"))), Row->GetStringField(TEXT("class")), FString(TEXT("Actor")));
        TestFalse(FString::Printf(TEXT("not spawned: an editor level (row %s)"), *Row->GetStringField(TEXT("name"))), Row->GetBoolField(TEXT("spawned")));
    }
    for (const TCHAR* Problem : { TEXT("untagged"), TEXT("refused"), TEXT("multi"), TEXT("shared"), TEXT("unnameable"), TEXT("stale"),
                                  TEXT("shared_with_unexported") })
    {
        TestEqual(FString::Printf(TEXT("counts.%s equals the rows that carry it"), Problem),
            static_cast<int32>((*Counts)->GetNumberField(Problem)), ByProblem.FindRef(Problem));
        TestTrue(FString::Printf(TEXT("...and the fixtures have at least one %s"), Problem), ByProblem.FindRef(Problem) > 0);
    }
    for (const TCHAR* Plan : { TEXT("stamp"), TEXT("blocked"), TEXT("none") })
    {
        TestEqual(FString::Printf(TEXT("plan_counts.%s equals the rows planned so"), Plan),
            static_cast<int32>((*Plans)->GetNumberField(Plan)), ByPlan.FindRef(Plan));
        TestTrue(FString::Printf(TEXT("...and the fixtures have at least one %s"), Plan), ByPlan.FindRef(Plan) > 0);
    }

    // TagActorNames: the same audit, and what was done. Scope class: — no mark.
    const int32 Planned = ByPlan.FindRef(TEXT("stamp"));
    const TSharedPtr<FJsonObject> Tagged = ParseJson(URsActorNameLibrary::TagActorNames(Lv.World, TEXT("class:Actor"), /*bRestamp*/ true));
    if (!TestTrue(TEXT("TagActorNames replies JSON"), Tagged.IsValid())) { return false; }
    for (const TCHAR* Field : { TEXT("verdict"), TEXT("rows"), TEXT("counts"), TEXT("refused"), TEXT("tagged"), TEXT("mark_written"), TEXT("packages_touched") })
    {
        TestTrue(FString::Printf(TEXT("TagActorNames field `%s`"), Field), Tagged->HasField(Field));
    }
    TestEqual(TEXT("not refused"), Tagged->GetStringField(TEXT("refused")), FString());
    TestEqual(TEXT("tagged is the plan's stamp count"), static_cast<int32>(Tagged->GetNumberField(TEXT("tagged"))), Planned);
    TestFalse(TEXT("a class scope writes no mark, and says so"), Tagged->GetBoolField(TEXT("mark_written")));
    const TArray<TSharedPtr<FJsonValue>>& Packages = Tagged->GetArrayField(TEXT("packages_touched"));
    TestTrue(TEXT("packages_touched names the level's package"),
        Packages.Num() == 1 && Packages[0]->AsString() == Lv.World->GetPackage()->GetName());

    // A refused audit echoes the scope it was ASKED: it does not claim to have audited one.
    for (const TCHAR* Asked : { TEXT("everything"), TEXT("class:NoSuchClass") })
    {
        const TSharedPtr<FJsonObject> Refused = ParseJson(URsActorNameLibrary::AuditActorNames(Lv.World, Asked, false));
        TestTrue(FString::Printf(TEXT("'%s': refused, with an error"), Asked),
            Refused.IsValid() && Refused->GetStringField(TEXT("verdict")) == TEXT("refused") && !Refused->GetStringField(TEXT("error")).IsEmpty());
        if (Refused.IsValid()) { TestEqualSensitive(*FString::Printf(TEXT("'%s': scope is what was asked"), Asked), Refused->GetStringField(TEXT("scope")), FString(Asked)); }
    }
    // A world that is not there is a refused audit, in JSON too — of no scope.
    const TSharedPtr<FJsonObject> NoWorld = ParseJson(URsActorNameLibrary::AuditActorNames(nullptr, TEXT(""), false));
    TestTrue(TEXT("no world: refused, with an error, of no scope"),
        NoWorld.IsValid() && NoWorld->GetStringField(TEXT("verdict")) == TEXT("refused") && !NoWorld->GetStringField(TEXT("error")).IsEmpty()
        && NoWorld->GetStringField(TEXT("scope")).IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------
// A property tracker and an actor under one name
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesTrackerAndActorTest,
    "RealisticSensors.ActorNames.TrackerAndActorUnderOneName", TestFlags)

bool FRSActorNamesTrackerAndActorTest::RunTest(const FString& Parameters)
{
    // An RS_Name is a level-wide ADDRESS as well as an export name: find_sensor host_name,
    // find_actors rs_name, spawnable wiring and a thermal level's key are class-blind. A property
    // tracker named like an actor collides in no OUTPUT (its name is a key of `properties`): a
    // Warning, never `shared` (owner's decision 2026-10-19, Q-A) — `shared_with_unexported` — and
    // still one address with it, so the tagger does not stamp it into that and Set RS Name refuses it.
    {
        FEditorLevel Lv;
        AActor* Truck = SpawnActor(Lv.World, TEXT("T_Truck"), TEXT("Truck"), { TEXT("RS_Track"), TEXT("RS_Name:Truck") });
        APropertyTrackerActor* TruckTracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("T_TruckTracker"), TEXT("Truck"), { TEXT("RS_Name:Truck") });
        // An untagged tracker whose label is a tagged actor's name: a stamp would make the two one address.
        AActor* Crane = SpawnActor(Lv.World, TEXT("T_Crane"), TEXT("Crane"), { TEXT("RS_Track"), TEXT("RS_Name:Crane") });
        APropertyTrackerActor* CraneTracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("T_CraneTracker"), TEXT("Crane"));
        APropertyTrackerActor* Meter = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("T_Meter"), TEXT("Meter"), { TEXT("RS_Name:Meter") });

        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), /*bRestamp*/ false);
        TestEqual(TEXT("an actor and a tracker named like it: the actor is not `shared`"), ProblemsOf(Audit, Truck), FString(TEXT("")));
        TestEqual(TEXT("...nor the tracker"), ProblemsOf(Audit, TruckTracker), FString(TEXT("")));
        const FRsActorNameRow* TruckRow = RowOf(Audit, Truck);
        const FRsActorNameRow* TruckTrackerRow = RowOf(Audit, TruckTracker);
        TestTrue(TEXT("...each is shared_with_unexported"), TruckRow && TruckRow->bSharedWithUnexported && TruckTrackerRow && TruckTrackerRow->bSharedWithUnexported);
        TestTrue(TEXT("...each with the other"), TruckRow && TruckRow->SharedWith.Num() == 1 && TruckRow->SharedWith[0] == TruckTracker->GetPathName());
        TestEqual(TEXT("a tracker whose label is an actor's name is NOT stamped into that"), PlanOf(Audit, CraneTracker), FString(TEXT("blocked")));
        const FRsActorNameRow* CraneRow = RowOf(Audit, CraneTracker);
        TestTrue(FString::Printf(TEXT("...and is told whose name it is (it says: %s)"), CraneRow ? *CraneRow->BlockedReason : TEXT("")),
            CraneRow && CraneRow->BlockedReason.Contains(Crane->GetPathName()));

        // Set RS Name: a tracker does not take an actor's name, nor an actor a tracker's.
        AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 2);
        FString Error;
        TestFalse(TEXT("a tracker does not take the name of an actor"), SetName(CraneTracker, TEXT("crane"), Error));
        TestTrue(FString::Printf(TEXT("...and is told whose it is (it says: %s)"), *Error), Error.Contains(Crane->GetPathName()));
        TestEqual(TEXT("...its tags untouched"), TagsOf(CraneTracker), FString(TEXT("")));
        AActor* Gauge = SpawnActor(Lv.World, TEXT("T_Gauge"), TEXT("Gauge"));
        TestFalse(TEXT("an actor does not take the name of a tracker"), SetName(Gauge, TEXT("Meter"), Error));
        TestTrue(FString::Printf(TEXT("...and is told whose it is (it says: %s)"), *Error), Error.Contains(Meter->GetPathName()));
        TestTrue(FString::Printf(TEXT("a tracker takes a name nobody has (error: %s)"), *Error), SetName(CraneTracker, TEXT("CraneMeter"), Error));
    }

    // The RECORDER's report is about what collides in an output: a tracker and an actor under one
    // name do not, and it says nothing. A marked level's session-start Warning says the pair —
    // and why it matters, since no Error does.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* PlacedTruck = SpawnActor(Lv.World, TEXT("T_PlacedTruck"), TEXT("Truck"), { TEXT("RS_Track"), TEXT("RS_Name:Truck") });
    APropertyTrackerActor* PlacedTracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("T_PlacedTracker"), TEXT("Truck"), { TEXT("RS_Name:Truck") });
    WS->RegisterPropertyTracker(PlacedTracker);
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Errors({ SharedNameText });
    FLineCapture Warnings({ MarkedLevelText, NotAuditedText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_TrackerAndActor")));
    TestEqual(FString::Printf(TEXT("the recorder reports no shared name: no output collides (got: %s)"), *FString::Join(Errors.Lines, TEXT(" | "))), Errors.Lines.Num(), 0);
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("...and reports none"), CountOf(Report, TEXT("shared_count")), 0);
    TestEqual(TEXT("...but the pair as a tracker beside an actor (Q-A: a Warning)"),
        Report->GetObjectField(TEXT("warnings"))->GetArrayField(TEXT("tracker_and_actor")).Num(), 1);
    TestTrue(TEXT("precondition: it holds the tracker, as a tracker"), HeldUnderAnother(WS, PlacedTracker, TEXT("Other")));
    if (TestEqual(TEXT("ONE Warning about the marked level"), Warnings.Lines.Num(), 1))
    {
        const FString& W = Warnings.Lines[0];
        for (const FString& Needle : { FString(TEXT("2 placed actor(s) of 2 in scope")),
                                       FString::Printf(TEXT("shared 2: 'Truck' (with '%s'), 'Truck' (with '%s')"), *PlacedTracker->GetPathName(), *PlacedTruck->GetPathName()),
                                       FString(TEXT("an actor listed here is not carried by the shared-name Error, because its own output does not collide with that of the actor it is listed with")),
                                       FString(TEXT("a by-name lookup (find_sensor host_name, find_actors rs_name) cannot tell the two apart")),
                                       FString(TEXT("Give one of the two another name")) })
        {
            TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), *Needle, *Quoted(W)), W.Contains(Needle, ESearchCase::CaseSensitive));
        }
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_TrackerAndActor"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesThermalAllocationNameTest,
    "RealisticSensors.ActorNames.ThermalStencilAllocationIsTheExportName", TestFlags)

bool FRSActorNamesThermalAllocationNameTest::RunTest(const FString& Parameters)
{
    // sensor_config.json `stencil_allocations[].actor_name` names an actor in an output: by the
    // export rule (its usable RS_Name, else its internal name), like every other output — not by
    // its internal name always (RS ADR-0024).
    FGameLevel Lv;
    Lv.InitializeForPlay();
    AActor* Host = SpawnActor(Lv.World, TEXT("TA_Host"), TEXT("Host"));
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Host);
    Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    const FString Dir = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
        TEXT("RealisticSensorsTests"), TEXT("ActorNamesThermalAllocation"));
    Sensor->GetCommonSettings().OutputPath = Dir;   // absolute: nothing lands in the recordings root
    Host->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    // A thermal sensor is handed private numbers only while it is started: one of the world's label readers (RS
    // ADR-0051). Its start allocates for the two actors below too; the rescans redo it.
    ISensorInterface* Lifecycle = Sensor;
    ON_SCOPE_EXIT
    {
        if (Lifecycle->IsInitialized()) { Lifecycle->ShutdownSensor(); }
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    };
    if (!TestTrue(TEXT("precondition: a Stencil-mode sensor with a thermal tag prefix"),
            Sensor->Config.SourceMode == EThermalSourceMode::Stencil && !Sensor->Config.ThermalTagPrefix.IsEmpty()))
    {
        return false;
    }
    AStaticMeshActor* Named = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("TA_Pipe"), TEXT("Pipe"),
        { TEXT("RS_Thermal=45.0"), TEXT("RS_Name:HotPipe") });
    AStaticMeshActor* Bare = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("TA_Bare"), TEXT("Bare"), { TEXT("RS_Thermal=30.0") });
    Lifecycle->InitializeSensor();
    Sensor->RescanActor(Named);
    Sensor->RescanActor(Bare);

    FSensorMetadataBuilder Builder;
    // Through the camera base, where it is public (as RealisticSensors.LandscapeGrass reads it).
    static_cast<const UCameraSensorBase*>(Sensor)->PopulateConfigMetadata(Builder);
    TSharedPtr<FJsonObject> Root;
    const TArray<TSharedPtr<FJsonValue>>* Allocations = nullptr;
    if (!TestTrue(TEXT("sensor_config carries stencil_allocations"),
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root) && Root.IsValid()
            && Root->TryGetArrayField(TEXT("stencil_allocations"), Allocations)))
    {
        return false;
    }
    TArray<FString> Names;
    for (const TSharedPtr<FJsonValue>& V : *Allocations) { Names.Add(V->AsObject()->GetStringField(TEXT("actor_name"))); }
    Names.Sort();
    TestEqualSensitive(TEXT("an allocation names its actor by the export rule: the RS_Name, else the internal name"),
        FString::Join(Names, TEXT("|")), FString(TEXT("HotPipe|TA_Bare")));

    // A rename through the mutation path (set_actor_tags, Set RS Name: NotifyActorMutated) re-does
    // the allocation, so the config follows the new name.
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!TestNotNull(TEXT("USensorWorldSubsystem"), WS)) { return false; }
    WS->JoinWorldSensors(TScriptInterface<ISensorInterface>(Sensor));
    Named->Tags = { FName(TEXT("RS_Thermal=45.0")), FName(TEXT("RS_Name:ColdPipe")) };
    WS->NotifyActorMutated(Named);
    FSensorMetadataBuilder After;
    static_cast<const UCameraSensorBase*>(Sensor)->PopulateConfigMetadata(After);
    Names.Reset();
    if (TestTrue(TEXT("sensor_config still carries stencil_allocations"),
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(After.ToJSON()), Root) && Root.IsValid()
            && Root->TryGetArrayField(TEXT("stencil_allocations"), Allocations)))
    {
        for (const TSharedPtr<FJsonValue>& V : *Allocations) { Names.Add(V->AsObject()->GetStringField(TEXT("actor_name"))); }
        Names.Sort();
        TestEqualSensitive(TEXT("after the rename the allocation carries the new name"), FString::Join(Names, TEXT("|")),
            FString(TEXT("ColdPipe|TA_Bare")));
    }
    return true;
}

// ----------------------------------------------------------------------------
// A level made of several worlds, and a level that is not all loaded
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesAuditActorsAcrossWorldsTest,
    "RealisticSensors.ActorNames.AuditActorsAcrossWorlds", TestFlags)

bool FRSActorNamesAuditActorsAcrossWorldsTest::RunTest(const FString& Parameters)
{
    // The command line loads a level's sublevels each as its OWN world and hands the rules the
    // union. Two transient worlds stand for the top map and one sublevel.
    FEditorLevel Top;
    FEditorLevel Sub;
    // One internal name in both worlds, different labels: untagged they export under one FName.
    AActor* TopDoor = SpawnActor(Top.World, TEXT("X_Door"), TEXT("North Door"), { TEXT("RS_Track") });
    AActor* SubDoor = SpawnActor(Sub.World, TEXT("X_Door"), TEXT("South Door"), { TEXT("RS_Track") });
    // One internal name in both worlds, EQUAL labels: a stamp would name two actors.
    AActor* TopGate = SpawnActor(Top.World, TEXT("X_Gate"), TEXT("Gate"), { TEXT("RS_Track") });
    AActor* SubGate = SpawnActor(Sub.World, TEXT("X_Gate"), TEXT("Gate"), { TEXT("RS_Track") });
    SpawnActor(Sub.World, TEXT("X_Lamp"), TEXT("Lamp"), { TEXT("RS_Track") });

    TArray<AActor*> Union;
    FRsActorNames::CollectWorldActors(Top.World, Union);
    FRsActorNames::CollectWorldActors(Sub.World, Union);

    // The rows tell the two worlds' actors apart by path, and the comparison is across both.
    const FRsActorNameAudit Audit = FRsActorNames::AuditActors(Top.World, Union, FString(), /*bRestamp*/ false);
    TestEqual(TEXT("five rows: both worlds' exported actors"), Audit.Rows.Num(), 5);
    TestTrue(TEXT("the two X_Door rows have different paths"),
        RowOf(Audit, TopDoor) && RowOf(Audit, SubDoor) && RowOf(Audit, TopDoor)->Path != RowOf(Audit, SubDoor)->Path);
    TestEqual(TEXT("untagged, one FName in two worlds: shared across the worlds"), ProblemsOf(Audit, TopDoor), FString(TEXT("untagged,shared")));
    TestEqualSensitive(TEXT("different labels: each would be stamped"), PlanOf(Audit, TopDoor) + TEXT(" / ") + PlanOf(Audit, SubDoor),
        FString(TEXT("stamp:North_Door / stamp:South_Door")));
    TestEqual(TEXT("equal labels in two worlds: blocked against each other"), PlanOf(Audit, TopGate) + TEXT(" / ") + PlanOf(Audit, SubGate),
        FString(TEXT("blocked / blocked")));
    TestTrue(TEXT("...and the reason names the other world's actor"),
        RowOf(Audit, TopGate) && RowOf(Audit, TopGate)->BlockedReason.Contains(SubGate->GetPathName()));
    // An audit of the top world ALONE sees neither the shared name nor the block: this is what
    // the union is for.
    const FRsActorNameAudit TopOnly = FRsActorNames::AuditWorld(Top.World, FString(), false);
    TestEqualSensitive(TEXT("the top world alone: no sharing, nothing blocked"),
        ProblemsOf(TopOnly, TopDoor) + TEXT(" / ") + PlanOf(TopOnly, TopGate), FString(TEXT("untagged / stamp:Gate")));

    // The mark is read from the TOP world given — whichever world that is.
    Top.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    const FRsActorNameAudit Marked = FRsActorNames::AuditActors(Top.World, Union, FString(), false);
    TestTrue(TEXT("the scope comes from the top world's mark"), Marked.ScopeSource == ERsActorNameScopeSource::LevelMark);
    const FRsActorNameAudit AsSub = FRsActorNames::AuditActors(Sub.World, Union, FString(), false);
    TestTrue(TEXT("with the other world as the top: no mark, the default"), AsSub.ScopeSource == ERsActorNameScopeSource::Default && AsSub.LevelMark.IsEmpty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesNotLoadedTest,
    "RealisticSensors.ActorNames.NotLoadedIsNeverClean", TestFlags)

bool FRSActorNamesNotLoadedTest::RunTest(const FString& Parameters)
{
    struct FConsoleOutput : public FOutputDevice
    {
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override { Lines.Add(V); }
        FString All() const { return FString::Join(Lines, TEXT(" / ")); }
        TArray<FString> Lines;
    };
    /** A streaming sublevel the world lists and has not loaded: no level behind it. */
    auto AddUnloadedSublevel = [](UWorld* World)
    {
        ULevelStreamingDynamic* Streaming = NewObject<ULevelStreamingDynamic>(World);
        Streaming->SetWorldAssetByPackageName(FName(TEXT("/Game/_RsActorNamesNoSuchSublevel")));
        Streaming->SetShouldBeLoaded(false);
        World->AddStreamingLevel(Streaming);
        return Streaming;
    };

    FEditorLevel Lv;
    AActor* Lamp = SpawnActor(Lv.World, TEXT("N_Lamp"), TEXT("Lamp"), { TEXT("RS_Track"), TEXT("RS_Name:Lamp") });
    AActor* Bare = SpawnActor(Lv.World, TEXT("N_Bare"), TEXT("Bare"));   // out of scope: not exported

    FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestTrue(TEXT("precondition: all loaded, the level is clean"), Audit.NumNotLoaded() == 0 && Audit.IsClean());

    ULevelStreaming* Streaming = AddUnloadedSublevel(Lv.World);
    Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestEqual(TEXT("one sublevel is not loaded"), Audit.NotLoadedSublevels, 1);
    TestEqual(TEXT("...no actor of a partitioned level (this is not one)"), Audit.NotLoadedActors, 0);
    TestFalse(TEXT("so the level is not clean"), Audit.IsClean());
    TestEqual(TEXT("...though no row carries a problem: incomplete"), FString(Audit.GetVerdict()), FString(TEXT("incomplete")));
    const TSharedPtr<FJsonObject> Json = ParseJson(Audit.ToJson());
    TestTrue(TEXT("the JSON says so"),
        Json.IsValid() && Json->GetStringField(TEXT("verdict")) == TEXT("incomplete")
        && static_cast<int32>(Json->GetNumberField(TEXT("not_loaded"))) == 1
        && static_cast<int32>(Json->GetNumberField(TEXT("not_loaded_sublevels"))) == 1
        && static_cast<int32>(Json->GetNumberField(TEXT("not_loaded_actors"))) == 0);

    // Check prints the count, and its last line is not `clean`.
    FConsoleOutput Check;
    IConsoleManager::Get().ProcessUserConsoleInput(TEXT("rs.ActorNames.Check"), Check, Lv.World);
    TestTrue(FString::Printf(TEXT("Check says what is not loaded and where the complete check is (it says: %s)"), *Check.All()),
        Check.All().Contains(TEXT("NOT LOADED: 1 streaming sublevel(s) and 0 actor(s)")) && Check.All().Contains(TEXT("-run=RsActorNames")));
    TestEqualSensitive(TEXT("Check ends with the verdict"), Check.Lines.Num() ? Check.Lines.Last() : FString(), FString(TEXT("[ActorNames] incomplete")));

    // A Tag is refused: nothing stamped, no mark.
    Bare->Tags.Add(FName(TEXT("RS_Track")));   // now exported and untagged: a Tag would stamp it
    Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestEqual(TEXT("a row with a problem: the verdict is problems, the count still said"), FString(Audit.GetVerdict()), FString(TEXT("problems")));
    TestEqual(TEXT("...the count"), Audit.NumNotLoaded(), 1);
    const FRsActorNameTagResult Tag = FRsActorNames::TagWorld(Lv.World, FString(), false);
    TestTrue(FString::Printf(TEXT("a Tag is refused, and it says what to do (it says: %s)"), *Tag.Refusal),
        Tag.Refusal.Contains(TEXT("1 streaming sublevel(s)")) && Tag.Refusal.Contains(TEXT("not loaded"))
        && Tag.Refusal.Contains(TEXT("Load all of the level")) && Tag.Refusal.Contains(TEXT("tag_actor_names.py"))
        && Tag.Refusal.Contains(TEXT("data layers")) && !Tag.Refusal.Contains(TEXT("not on disk")));
    TestEqualSensitive(TEXT("...nothing is stamped"), TagsOf(Bare), FString(TEXT("RS_Track")));
    TestTrue(TEXT("...no mark, nothing to save"), !Tag.bMarkWritten && Tag.PackagesTouched.Num() == 0 && MarkTagsOf(Lv.World).IsEmpty());
    TestEqual(TEXT("...and the result still carries the audit, with the count"), Tag.Audit.NumNotLoaded(), 1);

    // With the sublevel gone from the world the same Tag goes through.
    Lv.World->RemoveStreamingLevel(Streaming);
    Streaming->MarkAsGarbage();   // removed for good, as the editor's "remove sublevel" leaves it
    const FRsActorNameTagResult Tagged = FRsActorNames::TagWorld(Lv.World, FString(), false);
    TestTrue(FString::Printf(TEXT("all loaded: the Tag is applied (it says: %s)"), *Tagged.Refusal), Tagged.Refusal.IsEmpty() && Tagged.NumTagged == 1);
    TestEqualSensitive(TEXT("...the clean actor untouched"), TagsOf(Lamp), FString(TEXT("RS_Track|RS_Name:Lamp")));


    // A sublevel the level LISTS and the engine DROPPED when it loaded the level, because its
    // map file is not on disk: the streaming object is still there, outered to the world, and in
    // no list. Named, never clean, and a Tag — which a save follows — is refused for it alone.
    ULevelStreamingDynamic* Dropped = NewObject<ULevelStreamingDynamic>(Lv.World);
    Dropped->SetWorldAssetByPackageName(FName(TEXT("/Game/_RsActorNamesDroppedSublevel")));
    // ...and one that is in no list either but whose map IS on disk: not a dropped one.
    ULevelStreamingDynamic* Unlisted = NewObject<ULevelStreamingDynamic>(Lv.World);
    Unlisted->SetWorldAssetByPackageName(FName(TEXT("/Engine/Maps/Entry")));
    Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestEqualSensitive(TEXT("the dropped sublevel is named, and only it"), FString::Join(Audit.DroppedSublevels, TEXT(",")), FString(TEXT("/Game/_RsActorNamesDroppedSublevel")));
    TestTrue(TEXT("...it is not a sublevel waiting to load, and the level is not clean"),
        Audit.NotLoadedSublevels == 0 && Audit.NumNotLoaded() == 1 && !Audit.IsClean());
    FConsoleOutput Missing;
    IConsoleManager::Get().ProcessUserConsoleInput(TEXT("rs.ActorNames.Check"), Missing, Lv.World);
    TestTrue(FString::Printf(TEXT("Check names the missing sublevel (it says: %s)"), *Missing.All()),
        Missing.All().Contains(TEXT("MISSING: the level lists 1 streaming sublevel(s) whose map file was not on disk when the level was opened (/Game/_RsActorNamesDroppedSublevel)")));
    // ...and it is NOT told that "0 sublevels and 0 actors are not loaded": nothing is.
    TestFalse(FString::Printf(TEXT("a dropped sublevel alone prints no NOT LOADED line (it says: %s)"), *Missing.All()), Missing.All().Contains(TEXT("NOT LOADED")));
    const FRsActorNameTagResult MissingTag = FRsActorNames::TagWorld(Lv.World, FString(), false);
    TestTrue(FString::Printf(TEXT("a Tag is refused for it, and says a save would lose it (it says: %s)"), *MissingTag.Refusal),
        MissingTag.Refusal.Contains(TEXT("/Game/_RsActorNamesDroppedSublevel")) && MissingTag.Refusal.Contains(TEXT("was not on disk when the level was opened"))
        && MissingTag.Refusal.Contains(TEXT("a save now would write the level without them")) && !MissingTag.Refusal.Contains(TEXT("Load all")));
    TestTrue(TEXT("...nothing is stamped, nothing to save"), MissingTag.NumTagged == 0 && MissingTag.PackagesTouched.Num() == 0);

    // An EDITOR session does not get to look that late: its map load ends with a garbage
    // collection, and the dropped object — which nothing references — goes with it. So the world
    // is looked at as it is initialized, and what was found then is remembered.
    FRsActorNames::NoteDroppedSublevels(Lv.World);
    Dropped->MarkAsGarbage();
    Unlisted->MarkAsGarbage();
    Audit = FRsActorNames::AuditWorld(Lv.World, FString(), false);
    TestEqualSensitive(TEXT("the object is gone, the dropped sublevel is still named"), FString::Join(Audit.DroppedSublevels, TEXT(",")), FString(TEXT("/Game/_RsActorNamesDroppedSublevel")));
    TestTrue(TEXT("...and a Tag is still refused"), !FRsActorNames::TagWorld(Lv.World, FString(), false).Refusal.IsEmpty());
    // A level that was never looked at when it had the object knows nothing: this is the limit
    // the hook exists for.
    FEditorLevel Other;
    TestEqual(TEXT("another world remembers nothing"), FRsActorNames::AuditWorld(Other.World, FString(), false).DroppedSublevels.Num(), 0);

    // The FILE COMES BACK (a sync restores it) while the level is open. The open world still
    // lacks the sublevel, and a save would still write the level without it: remembered until
    // the world lists the sublevel again, not until the file exists.
    const FString MountDir = FPaths::ConvertRelativePathToFull(
        FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("ActorNamesMount"))) + TEXT("/");
    IFileManager::Get().MakeDirectory(*MountDir, /*Tree*/ true);
    FPackageName::RegisterMountPoint(TEXT("/RsActorNamesTestMount/"), MountDir);
    {
        FEditorLevel Restored;
        // NOTE: unmounted and deleted BEFORE Restored's teardown (declared after it, so it runs first, also on an early
        // return). With the cleanup after that teardown, a GPU run logged "LogAssetRegistry: Error: Package is
        // unloadable: .../ActorNamesMount/Restored.umap" (this stand-in map file) between the level's CleanupWorld and
        // the teardown's garbage collection (FreeDestroyedTestWorlds), and the Error failed the test (seen in the testbed).
        ON_SCOPE_EXIT
        {
            FPackageName::UnRegisterMountPoint(TEXT("/RsActorNamesTestMount/"), MountDir);
            IFileManager::Get().DeleteDirectory(*MountDir, /*RequireExists*/ false, /*Tree*/ true);
        };
        ULevelStreamingDynamic* Gone = NewObject<ULevelStreamingDynamic>(Restored.World);
        Gone->SetWorldAssetByPackageName(FName(TEXT("/RsActorNamesTestMount/Restored")));
        FRsActorNames::NoteDroppedSublevels(Restored.World);
        Gone->MarkAsGarbage();
        TestEqualSensitive(TEXT("precondition: dropped, remembered, the file missing"),
            FString::Join(FRsActorNames::AuditWorld(Restored.World, FString(), false).DroppedSublevels, TEXT(",")), FString(TEXT("/RsActorNamesTestMount/Restored")));
        FFileHelper::SaveStringToFile(TEXT("a map file, back on disk"), *(MountDir + TEXT("Restored.umap")));
        TestTrue(TEXT("precondition: the file is on disk again"), FPackageName::DoesPackageExist(TEXT("/RsActorNamesTestMount/Restored")));
        TestEqualSensitive(TEXT("the file is back, the open world still lacks the sublevel: still named"),
            FString::Join(FRsActorNames::AuditWorld(Restored.World, FString(), false).DroppedSublevels, TEXT(",")), FString(TEXT("/RsActorNamesTestMount/Restored")));
        TestFalse(TEXT("...and a Tag is still refused"), FRsActorNames::TagWorld(Restored.World, FString(), false).Refusal.IsEmpty());
        // Listed again (the level was fixed in the editor): forgotten.
        ULevelStreamingDynamic* Back = NewObject<ULevelStreamingDynamic>(Restored.World);
        Back->SetWorldAssetByPackageName(FName(TEXT("/RsActorNamesTestMount/Restored")));
        Back->SetShouldBeLoaded(false);
        Restored.World->AddStreamingLevel(Back);
        TestEqual(TEXT("the world lists the sublevel again: no longer a dropped one"),
            FRsActorNames::AuditWorld(Restored.World, FString(), false).DroppedSublevels.Num(), 0);
        Restored.World->RemoveStreamingLevel(Back);
    }

    // A GAME world streams by design: what it has not loaded is not counted.
    FGameLevel Game;
    SpawnActor(Game.World, TEXT("N_Placed"), TEXT("Post"), { TEXT("RS_Track"), TEXT("RS_Name:Post") });
    ULevelStreaming* GameStreaming = AddUnloadedSublevel(Game.World);
    Game.InitializeForPlay();
    const FRsActorNameAudit GameAudit = FRsActorNames::AuditWorld(Game.World, FString(), false);
    TestTrue(TEXT("a game world: not counted, and clean"), GameAudit.NumNotLoaded() == 0 && GameAudit.IsClean());
    Game.World->RemoveStreamingLevel(GameStreaming);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
