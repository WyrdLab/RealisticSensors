// The actor-name audit's scope: which actors it judges and where the scope comes from, what only the play
// world can name, names shared with unexported actors, the exported scope. Purpose: RsActorNameTests.cpp.
//
//   ActorNames.Scopes                     exported (one fixture per reason, and two that are
//                                         none; a reason only a play-time sensor writes is a row,
//                                         play_time_only_route, not a problem), all (what the
//                                         Outliner lists), class:, selection; an unknown scope and
//                                         a class no actor has are refused
//   ActorNames.ScopeSource                the argument, else the level's mark, else the default
//   ActorNames.PlayWorldOnly.KindIsNotAProblem
//                                         an unnameable CHILD row whose only problems are untagged /
//                                         refused / multi is its own kind: not a problem, the
//                                         verdict clean and the command line's exit 0, listed by
//                                         the console with its line; beside a nameable untagged
//                                         actor, or shared, it is still problems / exit 1
//   ActorNames.PlayWorldOnly.NotInAGameWorld
//                                         in a game world (PIE, a packaged build) an untagged
//                                         unnameable child is a problem as any actor is, not of the
//                                         play world's kind: the verdict problems
//   ActorNames.PlayWorldOnly.GroupOrManualSensorDoesNotKeepItAProblem /
//   .ManualSegmentationSensorDoesNotKeepItAProblem / .ThermalStencilAllocationDoesNotKeepItAProblem /
//   .CustomSegmentationPrefixDoesNotKeepItAProblem / .AnyLabellingRouteDoesNotKeepItAProblem
//                                         every output is judged at the end of the render (S6): an
//                                         unnameable child whose only problems are its tags' is left
//                                         to a recording whatever sensors the level holds — a Group
//                                         or Manual sensor it hosts, a Group or Manual segmentation
//                                         sensor that labels it by any route, a Stencil thermal
//                                         sensor that writes it; the JSON has no unjudged_output
//   ActorNames.SharedWithUnexported.IsNotAProblem
//                                         a name a tracked actor shares only with an actor nothing
//                                         exports: not `shared`, its own kind (the row, the count,
//                                         the JSON, a console Warning), clean, exit 0 — in scope
//                                         `all` the other row too; a second EXPORTED actor under it:
//                                         `shared`, problems, exit 1
//   ActorNames.SharedWithUnexported.DoesNotKeepAChildFromTheEnd
//                                         such a share leaves a child play_world_only; an exported
//                                         sharer keeps it a problem
//   ActorNames.SharedWithUnexported.MarkedLevelWarningSaysIt
//                                         a marked level's session-start Warning still says a tracker
//                                         and an actor nothing exports under one name
//   ActorNames.SharedWithUnexported.WorldRoutesCountAsExported
//                                         the per-name count asks the world's sensors and counts what
//                                         a writer of the level WILL write (Q-B): a segmentation
//                                         sensor's own prefix, a thermal stencil count; a thermal level
//                                         keyed by the name (whoever owns the temperature), a mesh with
//                                         the default thermal tag only a play-time sensor writes, a
//                                         name-only marker, an excluded tracker, and a captured tracker
//                                         beside an actor (Q-A) do not — two captured trackers do
//   ActorNames.SharedWithUnexported.PerNameRuleInEveryScope
//                                         scope all / class: two thermal-level duplicates are
//                                         shared_with_unexported, two tracked ones `shared`
//   ActorNames.ChildActorTemplateTagNamesTheChild
//                                         a tag on a child-actor component's Child Actor Template
//                                         reaches the child it spawns, in a game world: the child
//                                         carries it, Get RS Name / JudgeActor / the audit read it
//   ActorNames.ExportedScope.ThermalTagAndMeshAlone
//                                         a mesh with the default thermal tag, no thermal sensor in
//                                         the world: a row, untagged, play_time_only_route, exit 0,
//                                         the Tag stamps it
//   ActorNames.ExportedScope.ThermalTagWithoutMesh
//                                         the thermal tag with no mesh: not in scope, with or without
//                                         a Stencil-mode sensor
//   ActorNames.ExportedScope.CustomThermalPrefixOfAStencilSensor
//                                         a mesh with `My_Thermal=`: in scope beside a Stencil-mode
//                                         sensor of that prefix (World or Manual), a problem; one that
//                                         writes no sensor_config.json, a row but not a problem; not
//                                         without it, not beside a Material-mode one
//   ActorNames.ExportedScope.CustomSegmentationPrefixOfASensor
//                                         `Lab_Seg=`: in scope beside a segmentation sensor of that
//                                         prefix, any mode; instance output off, a row but not a
//                                         problem; not without it
//   ActorNames.ExportedScope.ThermalTagOnAMeshChildIsPlayWorldOnly
//                                         a child with the default thermal tag on a mesh is a row
//                                         left to a recording, with no thermal sensor in the world
//                                         and beside a Stencil-mode one; with no mesh too
//   ActorNames.ExportedScope.RowsAndPerNameCountAgree
//                                         route by route: a row of the scope is what a writer MIGHT
//                                         write, the per-name count what one WILL write in the same
//                                         namespace; a thermal level keyed by the name is neither
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.ActorNames.Scopes+RealisticSensors.ActorNames.ScopeSource+RealisticSensors.ActorNames.PlayWorldOnly+RealisticSensors.ActorNames.SharedWithUnexported+RealisticSensors.ActorNames.ChildActorTemplateTagNamesTheChild+RealisticSensors.ActorNames.ExportedScope; Quit"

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

// ----------------------------------------------------------------------------
// Scopes
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesScopesTest,
    "RealisticSensors.ActorNames.Scopes", TestFlags)

bool FRSActorNamesScopesTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;

    // One fixture per reason a name reaches an output...
    AActor* SensorHost = SpawnActor(Lv.World, TEXT("X_SensorHost"), TEXT("SensorHost"));
    UTestSensor* Sensor = NewObject<UTestSensor>(SensorHost, TEXT("Cam"));
    SensorHost->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    AActor* Tracked = SpawnActor(Lv.World, TEXT("X_Tracked"), TEXT("Tracked"), { TEXT("rs_track") });
    APropertyTrackerActor* Tracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("X_Tracker"), TEXT("Tracker"));
    AActor* SegActorTag = SpawnActor(Lv.World, TEXT("X_SegActorTag"), TEXT("SegActorTag"), { TEXT("RS_Seg:Car") });
    AStaticMeshActor* SegComponentTag = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("X_SegComponentTag"), TEXT("SegComponentTag"));
    SegComponentTag->GetStaticMeshComponent()->ComponentTags.Add(FName(TEXT("RS_Seg=Car")));
    AStaticMeshActor* Stenciled = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("X_Stenciled"), TEXT("Stenciled"));
    Stenciled->GetStaticMeshComponent()->SetRenderCustomDepth(true);
    Stenciled->GetStaticMeshComponent()->SetCustomDepthStencilValue(5);
    // ...and three that are none of them: no reason at all, a stencil with custom depth off, and a stencil typed by
    // hand with custom depth on (labels come only from tags, RS ADR-0051 decision 3).
    AActor* Plain = SpawnActor(Lv.World, TEXT("X_Plain"), TEXT("Plain"), { TEXT("RS_Thermal=40") });
    AStaticMeshActor* StencilOff = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("X_StencilOff"), TEXT("StencilOff"));
    StencilOff->GetStaticMeshComponent()->SetCustomDepthStencilValue(5);

    const TArray<AActor*> Exported = { SensorHost, Tracked, Tracker, SegActorTag, SegComponentTag };
    const TArray<const TCHAR*> Reason = { TEXT("it hosts a sensor"), TEXT("it carries RS_Track"), TEXT("it is a property tracker"),
        TEXT("it carries an RS_Seg tag"), TEXT("a mesh of it carries an RS_Seg tag") };

    // exported: what a writer MIGHT write (owner's decision 2026-10-19, Q-B). The first three a writer
    // WILL write whatever the level holds; the two a segmentation sensor labels only a play-time
    // sensor writes here (the level holds none): rows, `play_time_only_route`, not problems.
    const FRsActorNameAudit ByExport = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    for (int32 i = 0; i < Exported.Num(); ++i)
    {
        const FRsActorNameRow* Row = RowOf(ByExport, Exported[i]);
        TestNotNull(*FString::Printf(TEXT("exported: in scope because %s"), Reason[i]), Row);
        TestTrue(FString::Printf(TEXT("MightAnyWrite, the actor alone: %s"), Reason[i]), FRsNameRegistry::MightAnyWrite(Exported[i], FRsWorldSensors()));
        const bool bPlayTimeOnly = i >= 3;
        TestTrue(FString::Printf(TEXT("exported: %s: play_time_only_route %d, a problem %d"), Reason[i], bPlayTimeOnly ? 1 : 0, bPlayTimeOnly ? 0 : 1),
            Row && Row->bPlayTimeOnlyRoute == bPlayTimeOnly && Row->HasProblem(false) == !bPlayTimeOnly);
    }
    TestNull(TEXT("exported: an actor whose name reaches no output is not in scope"), RowOf(ByExport, Plain));
    TestNull(TEXT("exported: a stencil with custom depth off labels nothing"), RowOf(ByExport, StencilOff));
    TestNull(TEXT("exported: a stencil typed by hand with custom depth on labels nothing"), RowOf(ByExport, Stenciled));
    TestEqual(TEXT("exported: exactly the five"), ByExport.Rows.Num(), Exported.Num());
    TestTrue(TEXT("exported: the source is said"), ByExport.ScopeSource == ERsActorNameScopeSource::Argument);
    TestEqualSensitive(TEXT("exported: the scope is said"), ByExport.Scope.ToString(), FString(TEXT("exported")));
    // The recorder's own test for the tag is the one the scope asks.
    TestTrue(TEXT("the recorder's track test agrees"), USensorWorldSubsystem::IsTrackTagged(Tracked) && !USensorWorldSubsystem::IsTrackTagged(Plain));

    // all: what the Outliner lists. Not the WorldSettings, not the builder brush, not an actor
    // the Outliner is told not to list.
    AActor* Unlisted = SpawnActor(Lv.World, TEXT("X_Unlisted"), TEXT("Unlisted"));
    const FBoolProperty* Listed = FindFProperty<FBoolProperty>(AActor::StaticClass(), TEXT("bListedInSceneOutliner"));
    if (!TestNotNull(TEXT("the Outliner's listing flag is there to set"), Listed)) { return false; }
    Listed->SetPropertyValue_InContainer(Unlisted, false);
    const FRsActorNameAudit ByAll = FRsActorNames::AuditWorld(Lv.World, TEXT("ALL"), false);
    for (const AActor* A : { static_cast<AActor*>(SensorHost), Tracked, static_cast<AActor*>(Tracker), SegActorTag,
                             static_cast<AActor*>(SegComponentTag), static_cast<AActor*>(Stenciled), Plain, static_cast<AActor*>(StencilOff) })
    {
        TestNotNull(*FString::Printf(TEXT("all: '%s' is a row"), *A->GetName()), RowOf(ByAll, A));
    }
    TestEqual(TEXT("all: the eight the Outliner lists, and no other"), ByAll.Rows.Num(), 8);
    TestNull(TEXT("all: not the WorldSettings"), RowOf(ByAll, Lv.World->GetWorldSettings()));
    if (const ABrush* Brush = Lv.World->GetDefaultBrush())
    {
        TestNull(TEXT("all: not the builder brush"), RowOf(ByAll, Brush));
    }
    TestNull(TEXT("all: not an actor the Outliner does not list"), RowOf(ByAll, Unlisted));
    TestTrue(TEXT("all: fewer rows than the world has actors"), ByAll.Rows.Num() < ByAll.ActorsInWorld);
    TestEqualSensitive(TEXT("all: the keyword is matched without case and written in its own"), ByAll.Scope.ToString(), FString(TEXT("all")));

    // class:<ClassName> — the class's own name, exactly: not a subclass, not another case.
    const FRsActorNameAudit ByClass = FRsActorNames::AuditWorld(Lv.World, TEXT("class:StaticMeshActor"), false);
    TestEqual(TEXT("class: the three StaticMeshActors"), ByClass.Rows.Num(), 3);
    TestTrue(TEXT("class: ...these"), RowOf(ByClass, SegComponentTag) && RowOf(ByClass, Stenciled) && RowOf(ByClass, StencilOff));
    const FRsActorNameAudit ByBase = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), false);
    TestTrue(TEXT("class: `Actor` is the plain actors, not every subclass"),
        RowOf(ByBase, Plain) && RowOf(ByBase, Tracked) && !RowOf(ByBase, Stenciled) && !RowOf(ByBase, Tracker));
    TestEqualSensitive(TEXT("class: the scope is written with the class as given"), ByClass.Scope.ToString(), FString(TEXT("class:StaticMeshActor")));
    // A class no actor of the world has — a typo, another case — is refused: not "nothing to do".
    for (const TCHAR* NoSuch : { TEXT("class:staticmeshactor"), TEXT("class:BP_Dron_C") })
    {
        const FRsActorNameAudit Refused = FRsActorNames::AuditWorld(Lv.World, NoSuch, false);
        TestTrue(FString::Printf(TEXT("'%s' is refused (error: %s)"), NoSuch, *Refused.Error),
            Refused.Error.Contains(TEXT("no actor of class")) && Refused.Rows.Num() == 0);
        TestEqual(FString::Printf(TEXT("'%s': the verdict"), NoSuch), FString(Refused.GetVerdict()), FString(TEXT("refused")));
    }

    // selection
    if (TestNotNull(TEXT("the editor is there to select with"), GEditor))
    {
        USelection* Selected = GEditor->GetSelectedActors();
        Selected->Select(Plain);
        Selected->Select(Tracked);
        const FRsActorNameAudit BySelection = FRsActorNames::AuditWorld(Lv.World, TEXT("selection"), false);
        Selected->Deselect(Plain);
        Selected->Deselect(Tracked);
        TestEqual(TEXT("selection: the two selected actors"), BySelection.Rows.Num(), 2);
        TestTrue(TEXT("selection: ...these"), RowOf(BySelection, Plain) && RowOf(BySelection, Tracked));
        const FRsActorNameAudit ByNoSelection = FRsActorNames::AuditWorld(Lv.World, TEXT("selection"), false);
        TestEqual(TEXT("selection: nothing selected, nothing in scope"), ByNoSelection.Rows.Num(), 0);
    }

    // An unknown scope is refused, not guessed.
    for (const TCHAR* Bad : { TEXT("everything"), TEXT("class:"), TEXT("exported all") })
    {
        const FRsActorNameAudit Refused = FRsActorNames::AuditWorld(Lv.World, Bad, false);
        TestTrue(FString::Printf(TEXT("'%s' is refused (error: %s)"), Bad, *Refused.Error),
            !Refused.Error.IsEmpty() && Refused.Error.Contains(Bad) && Refused.Rows.Num() == 0);
        TestEqual(FString::Printf(TEXT("'%s': the verdict"), Bad), FString(Refused.GetVerdict()), FString(TEXT("refused")));
        const FRsActorNameTagResult NotTagged = FRsActorNames::TagWorld(Lv.World, Bad, false);
        TestTrue(FString::Printf(TEXT("'%s': a Tag is refused too"), Bad), !NotTagged.Refusal.IsEmpty() && NotTagged.NumTagged == 0 && !NotTagged.bMarkWritten);
    }
    TestEqual(TEXT("...and nothing was marked"), MarkTagsOf(Lv.World), FString(TEXT("")));
    return true;
}

// ----------------------------------------------------------------------------
// Where the scope comes from
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesScopeSourceTest,
    "RealisticSensors.ActorNames.ScopeSource", TestFlags)

bool FRSActorNamesScopeSourceTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    AActor* Tracked = SpawnActor(Lv.World, TEXT("Q_Tracked"), TEXT("Tracked"), { TEXT("RS_Track") });
    AActor* Plain   = SpawnActor(Lv.World, TEXT("Q_Plain"),   TEXT("Plain"));

    // No argument, no mark: exported, by default.
    const FRsActorNameAudit ByDefault = FRsActorNames::AuditWorld(Lv.World, TEXT(""), false);
    TestTrue(TEXT("default: exported, and it says so"),
        ByDefault.ScopeSource == ERsActorNameScopeSource::Default && ByDefault.Scope.Kind == ERsActorNameScopeKind::Exported && ByDefault.LevelMark.IsEmpty());
    TestTrue(TEXT("default: the exported actor only"), RowOf(ByDefault, Tracked) && !RowOf(ByDefault, Plain));

    // A marked level: the same scope, and the result says the LEVEL declared it.
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    const FRsActorNameAudit ByMark = FRsActorNames::AuditWorld(Lv.World, TEXT("  "), false);
    TestTrue(TEXT("mark: exported, and it says the level's mark is why"),
        ByMark.ScopeSource == ERsActorNameScopeSource::LevelMark && ByMark.Scope.Kind == ERsActorNameScopeKind::Exported
        && ByMark.LevelMark == TEXT("exported"));
    TestTrue(TEXT("mark: the exported actor only"), RowOf(ByMark, Tracked) && !RowOf(ByMark, Plain));

    // The argument wins over the mark.
    const FRsActorNameAudit ByArgument = FRsActorNames::AuditWorld(Lv.World, TEXT("class:Actor"), false);
    TestTrue(TEXT("argument: over the mark, and it says so"),
        ByArgument.ScopeSource == ERsActorNameScopeSource::Argument && ByArgument.Scope.Kind == ERsActorNameScopeKind::Class
        && ByArgument.LevelMark == TEXT("exported"));
    TestTrue(TEXT("argument: both plain actors"), RowOf(ByArgument, Tracked) && RowOf(ByArgument, Plain));
    return true;
}

// ----------------------------------------------------------------------------
// An actor no saved tag can name, untagged / refused / multi: named in the play world or not at
// all (owner's decision 2026-10-14) — not a problem of the level, for every check of it
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesPlayWorldOnlyTest,
    "RealisticSensors.ActorNames.PlayWorldOnly.KindIsNotAProblem", TestFlags)

bool FRSActorNamesPlayWorldOnlyTest::RunTest(const FString& Parameters)
{
    auto MakeChild = [](UWorld* World, const TCHAR* HostName, std::initializer_list<const TCHAR*> ChildTags) -> AActor*
    {
        ATestChildActorHost* Host = SpawnActor<ATestChildActorHost>(World, HostName, HostName, { TEXT("RS_Track") });
        Host->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:%s"), HostName)));
        Host->Payload->SetChildActorClass(AActor::StaticClass());
        if (!Host->Payload->GetChildActor()) { Host->Payload->CreateChildActor(); }
        AActor* Child = Host->Payload->GetChildActor();
        if (Child)
        {
            Child->Tags.Add(FName(TEXT("RS_Track")));
            for (const TCHAR* Tag : ChildTags) { Child->Tags.Add(FName(Tag)); }
        }
        return Child;
    };
    auto ExitOf = [](const FRsActorNameAudit& Audit)
    {
        FRsActorNamesToolRun Run;
        Run.Audit = Audit;
        Run.bHasAudit = true;
        return Run.GetExitCode();
    };

    // Untagged, refused and multi children, and nothing else wrong: clean, exit 0 — each row its own kind.
    {
        FEditorLevel Lv;
        AActor* Untagged = MakeChild(Lv.World, TEXT("PW_HostA"), {});
        AActor* Refused = MakeChild(Lv.World, TEXT("PW_HostB"), { TEXT("RS_Name:bad name") });
        AActor* Multi = MakeChild(Lv.World, TEXT("PW_HostC"), { TEXT("RS_Name:PayC"), TEXT("RS_Name:PayC2") });
        if (!TestTrue(TEXT("the hosts have their children"), Untagged && Refused && Multi)) { return false; }
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), /*bRestamp*/ false);
        for (const AActor* Child : { Untagged, Refused, Multi })
        {
            const FRsActorNameRow* Row = RowOf(Audit, Child);
            TestTrue(FString::Printf(TEXT("%s (%s): unnameable, named in the play world or not at all, not a problem"), *Child->GetName(), *ProblemsOf(Audit, Child)),
                Row && Row->bUnnameable && Row->IsPlayWorldOnly() && !Row->HasProblem(/*bAllowStale*/ false));
        }
        TestEqual(TEXT("counted as their own kind"), Audit.NumPlayWorldOnly, 3);
        TestEqual(TEXT("the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
        TestTrue(TEXT("...IsClean"), Audit.IsClean());
        TestEqual(TEXT("the command line exits 0"), ExitOf(Audit), 0);
        // The JSON says it per row and in the counts.
        const TSharedPtr<FJsonObject> Json = ParseJson(Audit.ToJson());
        const TSharedPtr<FJsonObject>* Counts = nullptr;
        double PlayWorldOnly = -1.0;
        TestTrue(TEXT("the JSON counts them"), Json.IsValid() && Json->TryGetObjectField(TEXT("counts"), Counts)
            && (*Counts)->TryGetNumberField(TEXT("play_world_only"), PlayWorldOnly) && PlayWorldOnly == 3.0);
        // The console: listed, with the kind's line, ending clean.
        struct FCapture : public FOutputDevice
        {
            TArray<FString> Lines;
            virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override { Lines.Add(V); }
        } Out;
        FRsActorNames::PrintAudit(Audit, Out);
        const FString All = FString::Join(Out.Lines, TEXT("\n"));
        TestTrue(FString::Printf(TEXT("the console says the kind (it says: %s)"), *Quoted(All)),
            All.Contains(TEXT("3 actor(s) that no saved tag can name are named in the play world or not at all; a recording judges them")));
        TestTrue(FString::Printf(TEXT("...and lists each row with it (it says: %s)"), *Quoted(All)),
            All.Contains(Untagged->GetPathName()) && All.Contains(Refused->GetPathName()) && All.Contains(Multi->GetPathName())
            && All.Contains(TEXT("named in the play world or not at all; a recording judges it, not this check")));
    }

    // Beside a NAMEABLE untagged actor: problems, exit 1 (the child stays its own kind).
    {
        FEditorLevel Lv;
        AActor* Child = MakeChild(Lv.World, TEXT("PW_HostD"), {});
        AActor* Crate = SpawnActor(Lv.World, TEXT("PW_Crate"), TEXT("Crate"), { TEXT("RS_Track") });
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestTrue(TEXT("a nameable untagged actor is a problem"), RowOf(Audit, Crate) && RowOf(Audit, Crate)->HasProblem(false));
        TestTrue(TEXT("...the child is still its own kind"), RowOf(Audit, Child) && RowOf(Audit, Child)->IsPlayWorldOnly());
        TestEqual(TEXT("problems"), FString(Audit.GetVerdict()), FString(TEXT("problems")));
        TestEqual(TEXT("exit 1"), ExitOf(Audit), 1);
    }

    // SHARED, unnameable or not: problems, exit 1 — no recording's list judges a shared name.
    // The child is MULTI as well (two tags, the first decides: 'Twin'), so that only `shared` keeps
    // it out of the play world's kind.
    {
        FEditorLevel Lv;
        AActor* Child = MakeChild(Lv.World, TEXT("PW_HostE"), { TEXT("RS_Name:Twin"), TEXT("RS_Name:Twin2") });
        SpawnActor(Lv.World, TEXT("PW_Twin"), TEXT("Twin"), { TEXT("RS_Track"), TEXT("RS_Name:Twin") });
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Child);
        TestTrue(TEXT("precondition: the child is multi and shared"), Row && Row->bMulti && Row->bShared);
        TestTrue(TEXT("a shared unnameable row is a problem, not of the play world's kind"), Row && !Row->IsPlayWorldOnly() && Row->HasProblem(false));
        TestEqual(TEXT("exit 1"), ExitOf(Audit), 1);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Fix round 2026-10-14: what the play world can name is left to the end only where the end sees
// it; levels streamed in; destroyed actors leave the index; the not-held Warning's cap
// ----------------------------------------------------------------------------

namespace
{
    AActor* MakeChildOf(UWorld* World, const TCHAR* HostName, std::initializer_list<const TCHAR*> ChildTags)
    {
        ATestChildActorHost* Host = SpawnActor<ATestChildActorHost>(World, HostName, HostName, { TEXT("RS_Track") });
        Host->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:%s"), HostName)));
        Host->Payload->SetChildActorClass(AActor::StaticClass());
        if (!Host->Payload->GetChildActor()) { Host->Payload->CreateChildActor(); }
        AActor* Child = Host->Payload->GetChildActor();
        if (Child) { for (const TCHAR* Tag : ChildTags) { Child->Tags.Add(FName(Tag)); } }
        return Child;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesPlayWorldOnlyJudgedTest,
    "RealisticSensors.ActorNames.PlayWorldOnly.GroupOrManualSensorDoesNotKeepItAProblem", TestFlags)

bool FRSActorNamesPlayWorldOnlyJudgedTest::RunTest(const FString& Parameters)
{
    // Every output is judged at the end of the render (owner, 2026-10-15 (b); S6): an untagged
    // unnameable child is left to it whatever sensors the level holds — a Group or Manual sensor it
    // hosts, or a Group-mode segmentation sensor that labels it, included. Nothing is deferred by
    // which outputs a world recording judges any more.
    FEditorLevel Lv;
    AActor* GroupCam = MakeChildOf(Lv.World, TEXT("PJ_HostGroup"), {});
    AActor* ManualCam = MakeChildOf(Lv.World, TEXT("PJ_HostManual"), {});
    AActor* WorldCam = MakeChildOf(Lv.World, TEXT("PJ_HostWorld"), {});
    AActor* Labelled = MakeChildOf(Lv.World, TEXT("PJ_HostSeg"), { TEXT("RS_Seg=7") });
    if (!TestTrue(TEXT("the hosts have their children"), GroupCam && ManualCam && WorldCam && Labelled)) { return false; }
    AddTestSensor(GroupCam, TEXT("Cam"), ESensorControlMode::Group);
    AddTestSensor(ManualCam, TEXT("Cam"), ESensorControlMode::Manual);
    AddTestSensor(WorldCam, TEXT("Cam"), ESensorControlMode::World);

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    const FRsActorNameRow* Group = RowOf(Audit, GroupCam);
    const FRsActorNameRow* Manual = RowOf(Audit, ManualCam);
    const FRsActorNameRow* World = RowOf(Audit, WorldCam);
    const FRsActorNameRow* Seg = RowOf(Audit, Labelled);
    if (!TestTrue(TEXT("precondition: four untagged unnameable child rows"), Group && Manual && World && Seg
            && Group->bUntagged && Group->bUnnameable && Seg->bUntagged && Seg->bUnnameable)) { return false; }
    TestTrue(TEXT("a Group-mode camera host is named in the play world or not at all"), Group->IsPlayWorldOnly() && !Group->HasProblem(false));
    TestTrue(TEXT("...so is a Manual one"), Manual->IsPlayWorldOnly() && !Manual->HasProblem(false));
    TestTrue(TEXT("...and a World-mode one"), World->IsPlayWorldOnly() && !World->HasProblem(false));
    TestTrue(TEXT("a segmentation-labelled child: left to a recording"), Seg->IsPlayWorldOnly() && !Seg->HasProblem(false));
    TestEqual(TEXT("the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
    // The JSON carries the kind for render_api, and no longer a reason it is not one.
    const TSharedPtr<FJsonObject> Json = ParseJson(Audit.ToJson());
    const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
    bool bWireSaysIt = false;
    bool bNoUnjudged = true;
    if (Json.IsValid() && Json->TryGetArrayField(TEXT("rows"), Rows))
    {
        for (const TSharedPtr<FJsonValue>& R : *Rows)
        {
            const TSharedPtr<FJsonObject> O = R->AsObject();
            bWireSaysIt |= O->GetStringField(TEXT("path")) == GroupCam->GetPathName() && O->GetBoolField(TEXT("play_world_only"));
            bNoUnjudged &= !O->HasField(TEXT("unjudged_output"));
        }
    }
    TestTrue(TEXT("the audit JSON carries play_world_only"), bWireSaysIt);
    TestTrue(TEXT("...and no row carries unjudged_output"), bNoUnjudged);

    // A Group-mode segmentation sensor anywhere in the world does not change it.
    AActor* SegRig = SpawnActor(Lv.World, TEXT("PJ_SegRig"), TEXT("SegRig"), { TEXT("RS_Name:SegRig") });
    MakeSegSensor(SegRig, ESensorControlMode::Group);
    const FRsActorNameAudit WithGroupSeg = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    const FRsActorNameRow* SegAgain = RowOf(WithGroupSeg, Labelled);
    TestTrue(TEXT("...beside a Group-mode segmentation sensor it is still left to a recording"),
        SegAgain && SegAgain->IsPlayWorldOnly() && !SegAgain->HasProblem(false));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesPlayWorldOnlyGameWorldTest,
    "RealisticSensors.ActorNames.PlayWorldOnly.NotInAGameWorld", TestFlags)

bool FRSActorNamesPlayWorldOnlyGameWorldTest::RunTest(const FString& Parameters)
{
    // In a GAME world (PIE, a packaged build) the play world is the one audited: an unnamed child
    // is its problem, as for any actor (owner's decision 2026-10-14).
    FGameLevel Lv;
    AActor* Child = MakeChildOf(Lv.World, TEXT("PG_Host"), { TEXT("RS_Track") });
    if (!TestNotNull(TEXT("the host has its child"), Child)) { return false; }
    Lv.InitializeForPlay();
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    const FRsActorNameRow* Row = RowOf(Audit, Child);
    TestTrue(TEXT("precondition: a game world, an untagged unnameable child row"), Audit.bGameWorld && Row && Row->bUntagged && Row->bUnnameable);
    TestTrue(TEXT("it is a problem there, not of the play world's kind"), Row && !Row->IsPlayWorldOnly() && Row->HasProblem(false));
    TestEqual(TEXT("the verdict is problems"), FString(Audit.GetVerdict()), FString(TEXT("problems")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesPlayWorldOnlyManualSegTest,
    "RealisticSensors.ActorNames.PlayWorldOnly.ManualSegmentationSensorDoesNotKeepItAProblem", TestFlags)

bool FRSActorNamesPlayWorldOnlyManualSegTest::RunTest(const FString& Parameters)
{
    // A segmentation-labelled child next to a MANUAL segmentation sensor that writes instance maps:
    // the sensor WILL write it, and the end of the render judges that write (S6) — the child is
    // named in the play world or not at all, not a problem of the level.
    FEditorLevel Lv;
    AActor* Labelled = MakeChildOf(Lv.World, TEXT("PM_HostSeg"), { TEXT("RS_Seg=7") });
    if (!TestNotNull(TEXT("the host has its child"), Labelled)) { return false; }
    AActor* SegRig = SpawnActor(Lv.World, TEXT("PM_SegRig"), TEXT("SegRig"), { TEXT("RS_Name:SegRig") });
    MakeSegSensor(SegRig, ESensorControlMode::Manual);
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    const FRsActorNameRow* Row = RowOf(Audit, Labelled);
    TestTrue(TEXT("precondition: the level's sensor WILL write it"), Row && !Row->bPlayTimeOnlyRoute);
    TestTrue(TEXT("left to a recording, not a problem"), Row && Row->bUntagged && Row->IsPlayWorldOnly() && !Row->HasProblem(false));
    return true;
}

// ----------------------------------------------------------------------------
// Nor a thermal sensor's stencil_allocations, nor a Group / Manual segmentation sensor's own tag
// prefix: every output is judged at the end of the render (S6)
// ----------------------------------------------------------------------------

namespace
{
    /** A child actor of a placed parent whose class has a MESH (AStaticMeshActor): what a Stencil-mode
     *  thermal sensor allocates a stencil for, when it carries the sensor's thermal tag. */
    AActor* MakeMeshChildOf(UWorld* World, const TCHAR* HostName, std::initializer_list<const TCHAR*> ChildTags)
    {
        ATestChildActorHost* Host = SpawnActor<ATestChildActorHost>(World, HostName, HostName, { TEXT("RS_Track") });
        Host->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:%s"), HostName)));
        Host->Payload->SetChildActorClass(AStaticMeshActor::StaticClass());
        if (!Host->Payload->GetChildActor()) { Host->Payload->CreateChildActor(); }
        AActor* Child = Host->Payload->GetChildActor();
        if (Child) { for (const TCHAR* Tag : ChildTags) { Child->Tags.Add(FName(Tag)); } }
        return Child;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesPlayWorldOnlyStencilTest,
    "RealisticSensors.ActorNames.PlayWorldOnly.ThermalStencilAllocationDoesNotKeepItAProblem", TestFlags)

bool FRSActorNamesPlayWorldOnlyStencilTest::RunTest(const FString& Parameters)
{
    // A thermal sensor in Stencil mode writes the export name of every actor it allocates a stencil
    // for in its sensor_config.json `stencil_allocations[].actor_name`. The end of the render judges
    // that write (S6), so a child it allocates for — or one only the class default sensor, added at
    // play, would allocate for — is named in the play world or not at all, whatever thermal sensor
    // the level holds. What the level's sensor holds decides only whether the write is WILL or MIGHT.
    FEditorLevel Lv;
    AActor* Hot = MakeMeshChildOf(Lv.World, TEXT("PT_HostHot"), { TEXT("RS_Thermal=45.0") });
    // The same tag on a child with NO mesh: nothing to allocate for.
    AActor* Bare = MakeChildOf(Lv.World, TEXT("PT_HostBare"), { TEXT("RS_Track"), TEXT("RS_Thermal=45.0") });
    // A tag of a prefix of its own: only a sensor of the world with that prefix allocates for it.
    AActor* Own = MakeMeshChildOf(Lv.World, TEXT("PT_HostOwn"), { TEXT("RS_Track"), TEXT("My_Thermal=45.0") });
    if (!TestTrue(TEXT("the hosts have their children"), Hot && Bare && Own)) { return false; }
    auto LeftToARecording = [](const FRsActorNameRow* Row)
    {
        return Row && Row->bUntagged && Row->bUnnameable && Row->IsPlayWorldOnly() && !Row->HasProblem(false);
    };

    // No thermal sensor in the world: the default tag on a mesh is a play-time route only.
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Hot);
        TestTrue(TEXT("with no thermal sensor the default tag on a mesh: a row, left to a recording"), LeftToARecording(Row));
        TestTrue(TEXT("...a play-time route only"), Row && Row->bPlayTimeOnlyRoute);
        TestTrue(TEXT("...a tag of its own prefix, with no sensor of that prefix: left to a recording"), LeftToARecording(RowOf(Audit, Own)));
        TestTrue(TEXT("...and the default tag with no mesh: left to a recording"), LeftToARecording(RowOf(Audit, Bare)));
        TestEqual(TEXT("...the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
    }

    // A WORLD thermal sensor in Stencil mode WILL write it: still left to a recording.
    UThermalSensor* Thermal = MakeThermalRig(Lv.World, TEXT("PT_ThermalRig"), ESensorControlMode::World, EThermalSourceMode::Stencil);
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Hot);
        TestTrue(TEXT("beside a Stencil-mode World thermal sensor: written by it, left to a recording"),
            LeftToARecording(Row) && Row && !Row->bPlayTimeOnlyRoute);
        TestEqual(TEXT("...the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
        // The console line says the kind, and no output that keeps it out.
        struct FCapture : public FOutputDevice
        {
            TArray<FString> Lines;
            virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override { Lines.Add(V); }
        } Out;
        FRsActorNames::PrintAudit(Audit, Out);
        const FString All = FString::Join(Out.Lines, TEXT("\n"));
        TestTrue(FString::Printf(TEXT("...and its console line says it (it says: %s)"), *Quoted(All)),
            All.Contains(Hot->GetPathName()) && All.Contains(TEXT("named in the play world or not at all"))
            && !All.Contains(TEXT("not left to a recording")));
    }

    // A sensor of the child's OWN prefix, any control mode, writing its config or not: left to a recording.
    Thermal->Config.ThermalTagPrefix = TEXT("My_Thermal=");
    for (const ESensorControlMode Mode : { ESensorControlMode::World, ESensorControlMode::Manual })
    {
        for (const bool bConfig : { true, false })
        {
            Thermal->GetCommonSettings().ControlMode = Mode;
            Thermal->GetCommonSettings().bExportConfigMetadata = bConfig;
            const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
            TestTrue(FString::Printf(TEXT("beside a Stencil-mode %s sensor of its own prefix, config %d: left to a recording"),
                    Mode == ESensorControlMode::World ? TEXT("World") : TEXT("Manual"), bConfig ? 1 : 0),
                LeftToARecording(RowOf(Audit, Own)));
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesPlayWorldOnlyPrefixTest,
    "RealisticSensors.ActorNames.PlayWorldOnly.CustomSegmentationPrefixDoesNotKeepItAProblem", TestFlags)

bool FRSActorNamesPlayWorldOnlyPrefixTest::RunTest(const FString& Parameters)
{
    // A segmentation sensor labels by its WORLD's label tag prefix (RS ADR-0051): a child tagged with that prefix is
    // written into its instance map, whatever the sensor's mode. The end of the render judges that write (S6): the
    // child is left to a recording with the default prefix and with a world prefix of the level's own, beside a Group,
    // Manual or World sensor.
    FEditorLevel Lv;
    AActor* Labelled = MakeChildOf(Lv.World, TEXT("PP_HostSeg"), { TEXT("RS_Track"), TEXT("Lab_Seg=7") });
    if (!TestNotNull(TEXT("the host has its child"), Labelled)) { return false; }
    AActor* SegRig = SpawnActor(Lv.World, TEXT("PP_SegRig"), TEXT("SegRig"), { TEXT("RS_Name:PP_SegRig") });
    USemanticSegmentationSensor* Seg = MakeSegSensor(SegRig, ESensorControlMode::Group);
    auto Judge = [this, &Lv, Labelled](const TCHAR* When)
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Labelled);
        TestTrue(FString::Printf(TEXT("%s: an untagged unnameable child row, left to a recording"), When),
            Row && Row->bUntagged && Row->bUnnameable && Row->IsPlayWorldOnly() && !Row->HasProblem(false));
    };
    Judge(TEXT("a Group segmentation sensor, the default prefix"));
    const FScopedWorldLabelPrefix LabPrefix(TEXT("Lab_Seg="));
    Judge(TEXT("a Group segmentation sensor, the world's prefix `Lab_Seg=`"));
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Judge(TEXT("a Manual one"));
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Judge(TEXT("a World one"));
    return true;
}

// ----------------------------------------------------------------------------
// A name an exported actor shares only with actors nothing exports: one output carries it, so the
// data is correct; a by-name lookup is ambiguous. Warned, not a problem (C1)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedWithUnexportedTest,
    "RealisticSensors.ActorNames.SharedWithUnexported.IsNotAProblem", TestFlags)

bool FRSActorNamesSharedWithUnexportedTest::RunTest(const FString& Parameters)
{
    auto ExitOf = [](const FRsActorNameAudit& Audit)
    {
        FRsActorNamesToolRun Run;
        Run.Audit = Audit;
        Run.bHasAudit = true;
        return Run.GetExitCode();
    };
    FEditorLevel Lv;
    AActor* Tracked = SpawnActor(Lv.World, TEXT("SU_Cylinder"), TEXT("SU_Lone"), { TEXT("RS_Track"), TEXT("RS_Name:SU_Lone") });
    // A marker carrying the tracked actor's name: nothing exports it.
    AActor* Marker = SpawnActor(Lv.World, TEXT("SU_Marker"), TEXT("SU_Lone"), { TEXT("RS_Name:SU_Lone") });
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        if (!TestTrue(TEXT("precondition: the tracked actor is a row, the marker is not in scope"), Row && !RowOf(Audit, Marker))) { return false; }
        TestTrue(FString::Printf(TEXT("a name shared only with an actor nothing exports is not `shared` (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            !Row->bShared && !Row->HasProblem(false));
        TestTrue(TEXT("...it says whom it shares with"), Row->SharedWithCount == 1 && Row->SharedWith.Num() == 1 && Row->SharedWith[0] == Marker->GetPathName());
        TestEqual(TEXT("...the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
        TestEqual(TEXT("...the command line exits 0"), ExitOf(Audit), 0);
        TestEqual(TEXT("...counted as no `shared` row"), Audit.NumShared, 0);
        // Its own kind: the row's fact, the count, the JSON and the console.
        TestTrue(TEXT("...it is its own kind: shared_with_unexported"), Row->bSharedWithUnexported);
        TestEqual(TEXT("...counted as such"), Audit.NumSharedWithUnexported, 1);
        const TSharedPtr<FJsonObject> Json = ParseJson(Audit.ToJson());
        const TSharedPtr<FJsonObject>* Counts = nullptr;
        double Count = -1.0;
        TestTrue(TEXT("the JSON counts it"), Json.IsValid() && Json->TryGetObjectField(TEXT("counts"), Counts)
            && (*Counts)->TryGetNumberField(TEXT("shared_with_unexported"), Count) && Count == 1.0);
        const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
        bool bWireSaysIt = false;
        if (Json.IsValid() && Json->TryGetArrayField(TEXT("rows"), Rows))
        {
            for (const TSharedPtr<FJsonValue>& R : *Rows)
            {
                const TSharedPtr<FJsonObject> O = R->AsObject();
                TArray<FString> Problems;
                O->TryGetStringArrayField(TEXT("problems"), Problems);
                bWireSaysIt |= O->GetStringField(TEXT("path")) == Tracked->GetPathName() && O->GetBoolField(TEXT("shared_with_unexported"))
                    && !Problems.Contains(TEXT("shared"));
            }
        }
        TestTrue(TEXT("...and its row says shared_with_unexported, with no `shared` problem"), bWireSaysIt);
        struct FCapture : public FOutputDevice
        {
            TArray<TPair<ELogVerbosity::Type, FString>> Lines;
            virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName&) override { Lines.Emplace(Verbosity, V); }
        } Out;
        FRsActorNames::PrintAudit(Audit, Out);
        bool bWarned = false, bListed = false;
        FString All;
        for (const TPair<ELogVerbosity::Type, FString>& Line : Out.Lines)
        {
            All += Line.Value + TEXT("\n");
            bWarned |= Line.Key == ELogVerbosity::Warning
                && Line.Value.Contains(TEXT("1 actor(s) share their name with no clash"))
                && Line.Value.Contains(TEXT("written in ONE namespace by writers that clash"))
                && Line.Value.Contains(TEXT("the data is correct")) && Line.Value.Contains(TEXT("cannot tell them apart"));
            bListed |= Line.Value.Contains(Tracked->GetPathName()) && Line.Value.Contains(Marker->GetPathName())
                && Line.Value.Contains(TEXT("no two under it are written in one namespace by writers that clash"));
        }
        TestTrue(FString::Printf(TEXT("the console warns of the kind (it says: %s)"), *Quoted(All)), bWarned);
        TestTrue(FString::Printf(TEXT("...and lists the row with whom it shares (it says: %s)"), *Quoted(All)), bListed);
    }
    // Scope all: the marker's own row says the same — one actor under the name is exported.
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("all"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Marker);
        TestTrue(FString::Printf(TEXT("scope all: the marker is not `shared` either (problems: %s)"), *ProblemsOf(Audit, Marker)),
            Row && !Row->bShared && !Row->HasProblem(false) && Row->bSharedWithUnexported);
    }
    // A SECOND exported actor under the name: two outputs carry it — `shared`, a problem, exit 1, as before.
    AActor* Second = SpawnActor(Lv.World, TEXT("SU_Second"), TEXT("SU_Lone"), { TEXT("RS_Track"), TEXT("RS_Name:SU_Lone") });
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(TEXT("a name two exported actors share is `shared`, a problem"), Row && Row->bShared && Row->HasProblem(false));
        TestTrue(TEXT("...for both of them"), RowOf(Audit, Second) && RowOf(Audit, Second)->bShared);
        TestTrue(TEXT("...and not the other kind"), Row && !Row->bSharedWithUnexported && Audit.NumSharedWithUnexported == 0);
        TestTrue(TEXT("...and it says all it shares with, the marker too"), Row && Row->SharedWithCount == 2);
        TestEqual(TEXT("...the verdict is problems"), FString(Audit.GetVerdict()), FString(TEXT("problems")));
        TestEqual(TEXT("...the command line exits 1"), ExitOf(Audit), 1);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedWithUnexportedDeferralTest,
    "RealisticSensors.ActorNames.SharedWithUnexported.DoesNotKeepAChildFromTheEnd", TestFlags)

bool FRSActorNamesSharedWithUnexportedDeferralTest::RunTest(const FString& Parameters)
{
    // A child named in the play world or not at all whose name an actor nothing exports carries too:
    // still left to the end of the render. A second EXPORTED actor under it: a problem (C1).
    FEditorLevel Lv;
    AActor* Child = MakeChildOf(Lv.World, TEXT("SD_Host"), { TEXT("RS_Track") });
    if (!TestNotNull(TEXT("the host has its child"), Child)) { return false; }
    const FString ChildName = FRsNameRegistry::NameForLookup(Child);
    AActor* Marker = SpawnActor(Lv.World, TEXT("SD_Marker"), TEXT("SD_Marker"), { *FString::Printf(TEXT("RS_Name:%s"), *ChildName) });
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Child);
        if (!TestTrue(TEXT("precondition: an untagged unnameable child that shares its name with the marker"),
                Row && Row->bUntagged && Row->bUnnameable && Row->SharedWithCount == 1 && Row->SharedWith[0] == Marker->GetPathName())) { return false; }
        TestTrue(FString::Printf(TEXT("a share with an actor nothing exports does not keep it from the play world's kind (problems: %s)"), *ProblemsOf(Audit, Child)),
            Row->IsPlayWorldOnly() && !Row->HasProblem(false) && Row->bSharedWithUnexported);
        TestEqual(TEXT("...the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
    }
    SpawnActor(Lv.World, TEXT("SD_Twin"), TEXT("SD_Twin"), { TEXT("RS_Track"), *FString::Printf(TEXT("RS_Name:%s"), *ChildName) });
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Child);
        TestTrue(TEXT("a share with an EXPORTED actor does: `shared`, a problem"), Row && Row->bShared && !Row->IsPlayWorldOnly() && Row->HasProblem(false));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedWithUnexportedMarkedTest,
    "RealisticSensors.ActorNames.SharedWithUnexported.MarkedLevelWarningSaysIt", TestFlags)

bool FRSActorNamesSharedWithUnexportedMarkedTest::RunTest(const FString& Parameters)
{
    // A marked level's session-start Warning says a pair the live lines do not carry: a
    // property tracker and an actor nothing exports under one name (the report judges trackers among
    // trackers). It reads the row's fact whichever kind of share it is.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    APropertyTrackerActor* Tracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("SM_LampTracker"), TEXT("SM_Lamp"), { TEXT("RS_Name:SM_Lamp") });
    WS->RegisterPropertyTracker(Tracker);
    AActor* Post = SpawnActor(Lv.World, TEXT("SM_LampPost"), TEXT("SM_LampPost"), { TEXT("RS_Name:SM_Lamp") });
    Lv.World->GetWorldSettings()->Tags.Add(FName(TheMark));
    Lv.InitializeForPlay();
    AddExpectedMessagePlain(MarkedLevelText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture Warnings({ MarkedLevelText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_SharedUnexported")));
    if (TestEqual(TEXT("ONE Warning about the marked level"), Warnings.Lines.Num(), 1))
    {
        const FString Needle = FString::Printf(TEXT("shared 1: 'SM_Lamp' (with '%s')"), *Post->GetPathName());
        TestTrue(FString::Printf(TEXT("the Warning says \"%s\" (it says: %s)"), *Needle, *Quoted(Warnings.Lines[0])),
            Warnings.Lines[0].Contains(Needle, ESearchCase::CaseSensitive));
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_SharedUnexported"));
    return true;
}

// ----------------------------------------------------------------------------
// Fix round on C1 / C2: what "reaches an output" means for the per-name count, and every route by
// which a Group / Manual segmentation sensor can come to register a child
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedWorldRoutesTest,
    "RealisticSensors.ActorNames.SharedWithUnexported.WorldRoutesCountAsExported", TestFlags)

bool FRSActorNamesSharedWorldRoutesTest::RunTest(const FString& Parameters)
{
    // The per-name count asks the WORLD's sensors, not the actor alone, and counts only what a writer
    // of the level WILL write (owner's decision 2026-10-19, Q-B), in one namespace (Q-C), writers
    // that clash (Q-A): an actor a segmentation sensor labels by its world's prefix and one a
    // Stencil-mode thermal sensor writes in stencil_allocations are written, so a pair under one
    // name is `shared`. Not counted (S8, Q-A, Q-B): an actor whose name only keys a thermal level (no
    // output's data carries it), one only a play-time route reaches, a name-only marker, a property
    // tracker beside an actor, and a tracker excluded from capture.
    // (a) A WORLD segmentation sensor in a world labelling by `Lab_Seg=`: both actors are in outputs.
    {
        FEditorLevel Lv;
        const FScopedWorldLabelPrefix LabPrefix(TEXT("Lab_Seg="));
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_SegA"), TEXT("WR_Seg"), { TEXT("RS_Track"), TEXT("RS_Name:WR_Seg") });
        SpawnActor(Lv.World, TEXT("WR_SegB"), TEXT("WR_Seg"), { TEXT("Lab_Seg=7"), TEXT("RS_Name:WR_Seg") });
        AActor* SegRig = SpawnActor(Lv.World, TEXT("WR_SegRig"), TEXT("WR_SegRig"), { TEXT("RS_Name:WR_SegRig") });
        MakeSegSensor(SegRig, ESensorControlMode::World);
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(a) a pair one of which a segmentation sensor labels by its world's prefix is `shared` (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            Row && Row->bShared && !Row->bSharedWithUnexported && Row->HasProblem(false));
    }
    // (b) Two thermal-bound actors under one name: one thermal level key — but no output's data
    // carries the second one's name, so the pair is not `shared` (S8).
    {
        FEditorLevel Lv;
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_HotA"), TEXT("WR_Hot"), { TEXT("RS_Track"), TEXT("RS_Name:WR_Hot"), TEXT("RS_Thermal=temp=40") });
        SpawnActor(Lv.World, TEXT("WR_HotB"), TEXT("WR_Hot"), { TEXT("RS_Name:WR_Hot"), TEXT("RS_Thermal=temp=40") });
        MakeThermalRig(Lv.World, TEXT("WR_MatRig"), ESensorControlMode::World, EThermalSourceMode::Material);
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(b) a sharer that only keys a thermal level: shared_with_unexported (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            Row && !Row->bShared && Row->bSharedWithUnexported);
    }
    // (c) A Stencil-mode thermal sensor writes the second actor in its stencil_allocations — by a
    // prefix only that sensor knows, so the WORLD route decides it (the default thermal tag on a
    // mesh counts by itself: g2). Without the rig the pair is shared_with_unexported.
    {
        FEditorLevel Lv;
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_PipeA"), TEXT("WR_Pipe"), { TEXT("RS_Track"), TEXT("RS_Name:WR_Pipe") });
        SpawnActor<AStaticMeshActor>(Lv.World, TEXT("WR_PipeB"), TEXT("WR_Pipe"), { TEXT("RS_Name:WR_Pipe"), TEXT("My_Thermal=45.0") });
        {
            const FRsActorNameAudit Without = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
            const FRsActorNameRow* Row = RowOf(Without, Tracked);
            TestTrue(FString::Printf(TEXT("(c) precondition: without the rig, shared_with_unexported (problems: %s)"), *ProblemsOf(Without, Tracked)),
                Row && !Row->bShared && Row->bSharedWithUnexported);
        }
        MakeThermalRig(Lv.World, TEXT("WR_StencilRig"), ESensorControlMode::World, EThermalSourceMode::Stencil)->Config.ThermalTagPrefix = TEXT("My_Thermal=");
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(c) a pair one of which a thermal sensor allocates a stencil for is `shared` (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            Row && Row->bShared && !Row->bSharedWithUnexported);
    }
    // (d) A marker carrying only an RS_Name, beside all of those sensors: still nothing exports it.
    {
        FEditorLevel Lv;
        const FScopedWorldLabelPrefix LabPrefix(TEXT("Lab_Seg="));
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_LoneA"), TEXT("WR_Lone"), { TEXT("RS_Track"), TEXT("RS_Name:WR_Lone") });
        SpawnActor(Lv.World, TEXT("WR_LoneMarker"), TEXT("WR_Lone"), { TEXT("RS_Name:WR_Lone") });
        AActor* SegRig = SpawnActor(Lv.World, TEXT("WR_LoneSegRig"), TEXT("WR_LoneSegRig"), { TEXT("RS_Name:WR_LoneSegRig") });
        MakeSegSensor(SegRig, ESensorControlMode::Group);
        MakeThermalRig(Lv.World, TEXT("WR_LoneMatRig"), ESensorControlMode::World, EThermalSourceMode::Material);
        MakeThermalRig(Lv.World, TEXT("WR_LoneStencilRig"), ESensorControlMode::World, EThermalSourceMode::Stencil);
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(d) a name-only marker is still shared_with_unexported (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            Row && !Row->bShared && Row->bSharedWithUnexported);
    }
    // (f) Thermal-tagged beside a Material-mode sensor: whether a level is keyed by the name is the
    // thermal sensor's own rule (UThermalSensor::ActorHasThermalBinding + ActorOverrideLevelOwnsTemperature).
    // Whichever it is — something else
    // owns the temperature (a source tag with a temperature, a data texture that LOADS) or the level is
    // still the name's (a texture that does not load, a pattern tag with too few fields, an empty path, a
    // `,Sun` source, a component tag with no temperature, a source tag on a directional light) — a
    // thermal level key is no write: never `shared` (S8). bLevelKeyed says which, for the record.
    static const TCHAR* const LoadingTexture = TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture");
    if (!TestNotNull(TEXT("precondition: the engine's default texture loads"), LoadObject<UTexture>(nullptr, LoadingTexture))) { return false; }
    struct FOwnerCase { FString Tag; bool bLevelKeyed; bool bDirectionalLight; };
    const TArray<FOwnerCase> OwnerCases = {
        { TEXT("RS_ThermalSource=40"), false, false },
        { FString::Printf(TEXT("RS_ThermalTex=%s"), LoadingTexture), false, false },
        { TEXT("RS_ThermalTex=/Game/NoSuch/T_Hot"), true, false },
        { FString::Printf(TEXT("RS_ThermalTexPattern=%s"), LoadingTexture), true, false },
        { TEXT("RS_ThermalTex="), true, false },
        { TEXT("RS_ThermalSource=40,0,Sun"), true, false },
        { TEXT("RS_ThermalDynamic=,fast"), true, false },
        { TEXT("RS_ThermalSource=40"), true, true },
    };
    for (const FOwnerCase& Case : OwnerCases)
    {
        FEditorLevel Lv;
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_OwnedA"), TEXT("WR_Owned"), { TEXT("RS_Track"), TEXT("RS_Name:WR_Owned") });
        AActor* Other = Case.bDirectionalLight
            ? static_cast<AActor*>(SpawnActor<ADirectionalLight>(Lv.World, TEXT("WR_OwnedB"), TEXT("WR_Owned")))
            : SpawnActor(Lv.World, TEXT("WR_OwnedB"), TEXT("WR_Owned"));
        for (const TCHAR* Tag : { TEXT("RS_Name:WR_Owned"), TEXT("RS_Thermal=temp=40"), *Case.Tag }) { Other->Tags.Add(FName(Tag)); }
        MakeThermalRig(Lv.World, TEXT("WR_OwnedRig"), ESensorControlMode::World, EThermalSourceMode::Material);
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(f) '%s'%s: %s, shared_with_unexported (problems: %s)"), *Case.Tag, Case.bDirectionalLight ? TEXT(" on a directional light") : TEXT(""),
                Case.bLevelKeyed ? TEXT("the level is the name's") : TEXT("something else owns the temperature"),
                *ProblemsOf(Audit, Tracked)),
            Row && !Row->bShared && Row->bSharedWithUnexported);
    }
    // (g) An EMPTY ThermalTagPrefix: no stencil. The second actor has NO mesh: a mesh and the
    // default thermal tag put an actor in the scope by themselves, whatever the sensors' prefixes
    // (g2). AllocatesStencilFor's empty-prefix guard is redundant with FSensorExportUtils::ParseRsTag,
    // which refuses an empty key: this pins the outcome, and no removal of the guard alone turns it red.
    {
        FEditorLevel Lv;
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_NoPrefixA"), TEXT("WR_NoPrefix"), { TEXT("RS_Track"), TEXT("RS_Name:WR_NoPrefix") });
        SpawnActor(Lv.World, TEXT("WR_NoPrefixB"), TEXT("WR_NoPrefix"), { TEXT("RS_Name:WR_NoPrefix"), TEXT("RS_Thermal=45.0") });
        MakeThermalRig(Lv.World, TEXT("WR_NoPrefixStencil"), ESensorControlMode::World, EThermalSourceMode::Stencil)->Config.ThermalTagPrefix.Empty();
        MakeThermalRig(Lv.World, TEXT("WR_NoPrefixMaterial"), ESensorControlMode::World, EThermalSourceMode::Material)->Config.ThermalTagPrefix.Empty();
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(g) thermal sensors with no ThermalTagPrefix key nothing (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            Row && !Row->bShared && Row->bSharedWithUnexported);
    }
    // (g2) ...and a MESH with the default thermal tag beside those sensors: in the scope by its tag and
    // its mesh alone (owner's decision 2026-10-14, the exported scope's actor-alone thermal route), but
    // no sensor of the level WILL write it (Q-B: a play-time route only), so the pair is not `shared`.
    {
        FEditorLevel Lv;
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_NoPrefixMeshA"), TEXT("WR_NoPrefixMesh"), { TEXT("RS_Track"), TEXT("RS_Name:WR_NoPrefixMesh") });
        SpawnActor<AStaticMeshActor>(Lv.World, TEXT("WR_NoPrefixMeshB"), TEXT("WR_NoPrefixMesh"), { TEXT("RS_Name:WR_NoPrefixMesh"), TEXT("RS_Thermal=45.0") });
        MakeThermalRig(Lv.World, TEXT("WR_NoPrefixMeshStencil"), ESensorControlMode::World, EThermalSourceMode::Stencil)->Config.ThermalTagPrefix.Empty();
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(g2) a mesh with the default thermal tag, which only a play-time sensor writes: shared_with_unexported (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            Row && !Row->bShared && Row->bSharedWithUnexported);
    }
    // (e) A property tracker EXCLUDED from capture writes no `properties` key: it reaches no output.
    {
        FEditorLevel Lv;
        AActor* Tracked = SpawnActor(Lv.World, TEXT("WR_GaugeA"), TEXT("WR_Gauge"), { TEXT("RS_Track"), TEXT("RS_Name:WR_Gauge") });
        APropertyTrackerActor* Excluded = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("WR_GaugeTracker"), TEXT("WR_Gauge"), { TEXT("RS_Name:WR_Gauge") });
        Excluded->bExcludeFromCapture = true;
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Tracked);
        TestTrue(FString::Printf(TEXT("(e) beside a tracker excluded from capture: shared_with_unexported (problems: %s)"), *ProblemsOf(Audit, Tracked)),
            Row && !Row->bShared && Row->bSharedWithUnexported);
        // ...and one that is captured: a tracker and an actor are a Warning, never `shared` (Q-A) —
        // trackers clash with trackers.
        Excluded->bExcludeFromCapture = false;
        const FRsActorNameAudit Captured = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* CapturedRow = RowOf(Captured, Tracked);
        TestTrue(TEXT("(e) beside a captured tracker: shared_with_unexported"), CapturedRow && !CapturedRow->bShared && CapturedRow->bSharedWithUnexported);
        // ...and a second captured tracker under the name: the two trackers are `shared`, the actor is not.
        APropertyTrackerActor* Second = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("WR_GaugeTracker2"), TEXT("WR_Gauge"), { TEXT("RS_Name:WR_Gauge") });
        const FRsActorNameAudit Two = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestTrue(TEXT("(e) two captured trackers under one name: both `shared`"),
            RowOf(Two, Excluded) && RowOf(Two, Excluded)->bShared && RowOf(Two, Second) && RowOf(Two, Second)->bShared);
        TestTrue(TEXT("(e) ...the actor beside them: shared_with_unexported"),
            RowOf(Two, Tracked) && !RowOf(Two, Tracked)->bShared && RowOf(Two, Tracked)->bSharedWithUnexported);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSharedScopeAllTest,
    "RealisticSensors.ActorNames.SharedWithUnexported.PerNameRuleInEveryScope", TestFlags)

bool FRSActorNamesSharedScopeAllTest::RunTest(const FString& Parameters)
{
    // Scope `all` and `class:` keep the per-name rule: two thermal-bound duplicates that nothing
    // writes share one thermal level, but no output's data carries their name — both rows are
    // shared_with_unexported (S8); two duplicates TrackedActors writes are `shared` (F2).
    FEditorLevel Lv;
    AActor* First = SpawnActor(Lv.World, TEXT("PS_BlockA"), TEXT("PS_Block"), { TEXT("RS_Name:PS_Block"), TEXT("RS_Thermal=temp=40") });
    AActor* Second = SpawnActor(Lv.World, TEXT("PS_BlockB"), TEXT("PS_Block"), { TEXT("RS_Name:PS_Block"), TEXT("RS_Thermal=temp=40") });
    AActor* TrackedA = SpawnActor(Lv.World, TEXT("PS_CrateA"), TEXT("PS_Crate"), { TEXT("RS_Track"), TEXT("RS_Name:PS_Crate") });
    AActor* TrackedB = SpawnActor(Lv.World, TEXT("PS_CrateB"), TEXT("PS_Crate"), { TEXT("RS_Track"), TEXT("RS_Name:PS_Crate") });
    MakeThermalRig(Lv.World, TEXT("PS_MatRig"), ESensorControlMode::World, EThermalSourceMode::Material);
    for (const TCHAR* Scope : { TEXT("all"), TEXT("class:Actor") })
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, Scope, false);
        for (const AActor* Actor : { First, Second })
        {
            const FRsActorNameRow* Row = RowOf(Audit, Actor);
            TestTrue(FString::Printf(TEXT("scope %s: a thermal-bound duplicate is shared_with_unexported (problems: %s)"), Scope, *ProblemsOf(Audit, Actor)),
                Row && !Row->bShared && Row->bSharedWithUnexported);
        }
        for (const AActor* Actor : { TrackedA, TrackedB })
        {
            const FRsActorNameRow* Row = RowOf(Audit, Actor);
            TestTrue(FString::Printf(TEXT("scope %s: a tracked duplicate is `shared` (problems: %s)"), Scope, *ProblemsOf(Audit, Actor)),
                Row && Row->bShared && !Row->bSharedWithUnexported);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesPlayWorldOnlyAnyLabelTest,
    "RealisticSensors.ActorNames.PlayWorldOnly.AnyLabellingRouteDoesNotKeepItAProblem", TestFlags)

bool FRSActorNamesPlayWorldOnlyAnyLabelTest::RunTest(const FString& Parameters)
{
    // A segmentation sensor registers every actor a tag of the world's label prefix labels (RS ADR-0051:
    // labels come only from tags). So beside a Group or Manual segmentation sensor such a child is
    // written into that sensor's instance map — and the end of the render judges that write (S6): left
    // to a recording, by the default prefix and by a world prefix of the level's own.
    // NOTE: a third case, a Stencil-mode thermal sensor giving the child's mesh custom depth, was deleted
    // with its route: a thermal override labels nothing (Names.Predict.EachWriter pins that it predicts
    // no segmentation write).
    auto LeftToARecording = [this](const FRsActorNameAudit& Audit, const AActor* Child, const TCHAR* What)
    {
        const FRsActorNameRow* Row = RowOf(Audit, Child);
        TestTrue(FString::Printf(TEXT("%s: left to a recording (problems: %s)"), What, *ProblemsOf(Audit, Child)),
            Row && Row->bUntagged && Row->IsPlayWorldOnly() && !Row->HasProblem(false));
    };
    // (1) RS_Seg= (the world's prefix) beside a Group sensor.
    {
        FEditorLevel Lv;
        AActor* Child = MakeChildOf(Lv.World, TEXT("AL_HostDefault"), { TEXT("RS_Track"), TEXT("RS_Seg=7") });
        AActor* SegRig = SpawnActor(Lv.World, TEXT("AL_SegRig1"), TEXT("AL_SegRig1"), { TEXT("RS_Name:AL_SegRig1") });
        MakeSegSensor(SegRig, ESensorControlMode::Group);
        LeftToARecording(FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false), Child,
            TEXT("(1) an RS_Seg= child beside a Group sensor"));
    }
    // (2) Labelled by a world prefix of the level's own, beside a Group sensor and a World one.
    {
        FEditorLevel Lv;
        const FScopedWorldLabelPrefix LabPrefix(TEXT("Lab_Seg="));
        AActor* Child = MakeChildOf(Lv.World, TEXT("AL_HostOther"), { TEXT("RS_Track"), TEXT("Lab_Seg=7") });
        AActor* GroupRig = SpawnActor(Lv.World, TEXT("AL_SegRig2"), TEXT("AL_SegRig2"), { TEXT("RS_Name:AL_SegRig2") });
        MakeSegSensor(GroupRig, ESensorControlMode::Group);
        AActor* WorldRig = SpawnActor(Lv.World, TEXT("AL_SegRig3"), TEXT("AL_SegRig3"), { TEXT("RS_Name:AL_SegRig3") });
        MakeSegSensor(WorldRig, ESensorControlMode::World);
        LeftToARecording(FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false), Child,
            TEXT("(2) a child the world's own prefix labels, beside a Group sensor"));
    }
    return true;
}

// ----------------------------------------------------------------------------
// The exported scope widened (owner's decision 2026-10-14): a mesh with the DEFAULT thermal tag, by
// the actor alone; a Stencil-mode thermal sensor's own prefix and a segmentation sensor's own prefix,
// by the audited world's sensors. The row scope and the per-name count ask ONE test.
// ----------------------------------------------------------------------------

namespace
{
    int32 ExitCodeOf(const FRsActorNameAudit& Audit)
    {
        FRsActorNamesToolRun Run;
        Run.Audit = Audit;
        Run.bHasAudit = true;
        return Run.GetExitCode();
    }

    bool WorldHasAThermalSensor(const UWorld* World)
    {
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            if (It->FindComponentByClass<UThermalSensor>()) { return true; }
        }
        return false;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesChildActorTemplateTagTest,
    "RealisticSensors.ActorNames.ChildActorTemplateTagNamesTheChild", TestFlags)

bool FRSActorNamesChildActorTemplateTagTest::RunTest(const FString& Parameters)
{
    // A tag on a child-actor component's Child Actor Template reaches the child it spawns: the spawn
    // takes the template (UChildActorComponent::CreateChildActor, `Params.Template =
    // ChildActorTemplate`), in the editor world and in the play world alike — so a tag saved in a
    // PARENT Blueprint's Child Actor Template names its child, which no tag saved in the level can.
    // Ref: Engine/Source/Runtime/Engine/Private/Components/ChildActorComponent.cpp (binary 5.8.3):
    // the spawn ~822-825; a placed instance takes its archetype's template ~196, ~239, ~260, ~284;
    // the template is duplicated for PIE ~122-124. Classes/Components/ChildActorComponent.h ~131-133:
    // ChildActorTemplate is VisibleDefaultsOnly + ShowInnerProperties (edited in the Blueprint).
    // NOTE: here the template is put on a component INSTANCE by reflection — what the archetype
    // lines do for a placed instance of a Blueprint — because the property is private and the
    // public setter (SetChildActorClass with a template) builds a template only on a TEMPLATE
    // component, and on an unregistered instance ignores it. The Blueprint and its archetype path
    // are not run here. A game world: the play world's spawn.
    FGameLevel Lv;
    Lv.InitializeForPlay();
    AActor* Host = SpawnActor(Lv.World, TEXT("CT_Host"), TEXT("CT_Host"), { TEXT("RS_Track"), TEXT("RS_Name:CT_Host") });
    UChildActorComponent* Cac = NewObject<UChildActorComponent>(Host, TEXT("Payload"));
    // A child class other than the host's: the component refuses a child of its owner's own class
    // (LogChildActorComponent: "Found cycle in child actor component").
    AActor* Template = NewObject<ATargetPoint>(GetTransientPackage(), ATargetPoint::StaticClass(), NAME_None, RF_ArchetypeObject | RF_Public);
    Template->Tags.Add(FName(TEXT("RS_Track")));
    Template->Tags.Add(FName(TEXT("RS_Name=TplName")));
    FObjectProperty* TemplateProperty = FindFProperty<FObjectProperty>(UChildActorComponent::StaticClass(), TEXT("ChildActorTemplate"));
    if (!TestNotNull(TEXT("the component's ChildActorTemplate property is there to set"), TemplateProperty)) { return false; }
    TemplateProperty->SetObjectPropertyValue_InContainer(Cac, Template);
    Cac->SetChildActorClass(ATargetPoint::StaticClass());
    if (!TestTrue(TEXT("precondition: the component holds the template, with the tag"),
            Cac->GetChildActorTemplate() == Template && Cac->GetChildActorTemplate()->Tags.Contains(FName(TEXT("RS_Name=TplName"))))) { return false; }
    Cac->SetupAttachment(Host->GetRootComponent());
    Host->AddInstanceComponent(Cac);
    Cac->RegisterComponent();
    if (!Cac->GetChildActor()) { Cac->CreateChildActor(); }
    AActor* Child = Cac->GetChildActor();
    if (!TestNotNull(TEXT("the component spawned its child"), Child)) { return false; }
    TestTrue(TEXT("...a child actor"), Child->IsChildActor() && Child->GetParentActor() == Host);
    TestTrue(FString::Printf(TEXT("the child carries the template's tag (tags: %s)"), *TagsOf(Child)),
        Child->Tags.Contains(FName(TEXT("RS_Name=TplName"))));
    bool bHasRsName = false;
    TestEqualSensitive(TEXT("Get RS Name reads the template's name"), FRsActorNames::GetRsName(Child, bHasRsName), FString(TEXT("TplName")));
    TestTrue(TEXT("...from a usable RS_Name tag"), bHasRsName);
    const FRsActorNameStanding Standing = FRsActorNames::JudgeActor(Child);
    TestTrue(FString::Printf(TEXT("JudgeActor: exported as TplName, named by one usable tag (problems: %s)"), *Standing.ProblemsText()),
        Standing.ExportName == TEXT("TplName") && !Standing.IsUnnamed());
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    const FRsActorNameRow* Row = RowOf(Audit, Child);
    TestTrue(FString::Printf(TEXT("the audit's row: export name TplName, not untagged (problems: %s)"), *ProblemsOf(Audit, Child)),
        Row && Row->ExportName == TEXT("TplName") && !Row->bUntagged && !Row->HasProblem(false));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesExportedThermalAloneTest,
    "RealisticSensors.ActorNames.ExportedScope.ThermalTagAndMeshAlone", TestFlags)

bool FRSActorNamesExportedThermalAloneTest::RunTest(const FString& Parameters)
{
    // A thermal sensor in Stencil mode — the class default — writes every actor that carries its
    // thermal tag and has a mesh in sensor_config.json `stencil_allocations[].actor_name`. Sensors
    // are often spawned or attached at play, so the actor ALONE decides the scope: the DEFAULT prefix
    // and a mesh put it in the exported scope with no thermal sensor in the world, and the tagger
    // stamps it. But no writer of the level WILL write it (owner's decision 2026-10-19, Q-B): the row
    // is `play_time_only_route`, not a problem — the command line exits 0, the end of the render
    // judges what a play-time sensor writes.
    FEditorLevel Lv;
    AStaticMeshActor* Pipe = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("EA_Pipe"), TEXT("EA_HotPipe"), { TEXT("RS_Thermal=temp=40") });
    // The other separator and another case: the thermal sensor's own tag reader takes both.
    AStaticMeshActor* Vent = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("EA_Vent"), TEXT("EA_Vent"), { TEXT("rs_thermal:45.0") });
    if (!TestFalse(TEXT("precondition: the world holds no thermal sensor"), WorldHasAThermalSensor(Lv.World))) { return false; }
    if (!TestEqualSensitive(TEXT("precondition: the prefix is the thermal config's default"), FThermalConfig().ThermalTagPrefix, FString(TEXT("RS_Thermal="))))
    {
        return false;
    }

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), /*bRestamp*/ false);
    for (const AActor* A : { static_cast<AActor*>(Pipe), static_cast<AActor*>(Vent) })
    {
        TestEqual(FString::Printf(TEXT("'%s': a mesh with the default thermal tag is a row, untagged"), *A->GetName()),
            ProblemsOf(Audit, A), FString(TEXT("untagged")));
        TestTrue(FString::Printf(TEXT("'%s': ...and in MightAnyWrite of the actor alone, the actor-alone half of the scope"), *A->GetName()),
            FRsNameRegistry::MightAnyWrite(A, FRsWorldSensors()));
        const FRsActorNameRow* Row = RowOf(Audit, A);
        TestTrue(FString::Printf(TEXT("'%s': ...a play-time route only, not a problem"), *A->GetName()),
            Row && Row->bPlayTimeOnlyRoute && !Row->HasProblem(false));
    }
    TestEqual(TEXT("the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
    TestEqual(TEXT("-Mode=check exits 0"), ExitCodeOf(Audit), 0);
    TestEqualSensitive(TEXT("rs.ActorNames.Tag's plan stamps its label"), PlanOf(Audit, Pipe), FString(TEXT("stamp:EA_HotPipe")));

    const FRsActorNameTagResult Tagged = FRsActorNames::TagWorld(Lv.World, TEXT("exported"), /*bRestamp*/ false);
    TestTrue(FString::Printf(TEXT("the Tag is applied (refusal: %s)"), *Tagged.Refusal), Tagged.Refusal.IsEmpty() && Tagged.NumTagged == 2);
    TestEqualSensitive(TEXT("...and the pipe carries its name"), TagsOf(Pipe), FString(TEXT("RS_Thermal=temp=40|RS_Name:EA_HotPipe")));
    const FRsActorNameAudit After = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    TestEqual(TEXT("after the Tag: clean"), FString(After.GetVerdict()), FString(TEXT("clean")));
    TestEqual(TEXT("...exit 0"), ExitCodeOf(After), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesExportedThermalNoMeshTest,
    "RealisticSensors.ActorNames.ExportedScope.ThermalTagWithoutMesh", TestFlags)

bool FRSActorNamesExportedThermalNoMeshTest::RunTest(const FString& Parameters)
{
    // The thermal tag on an actor with NO mesh: a Stencil-mode sensor allocates nothing for it
    // (UThermalSensor::ApplyThermalOverrideToActor), so its name reaches no stencil_allocations —
    // with no thermal sensor, and beside a Stencil-mode one.
    FEditorLevel Lv;
    AActor* Bare = SpawnActor(Lv.World, TEXT("EB_Bare"), TEXT("EB_Bare"), { TEXT("RS_Thermal=temp=40") });
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestNull(TEXT("no mesh, no thermal sensor: not in scope"), RowOf(Audit, Bare));
        TestFalse(TEXT("...nor in MightAnyWrite of the actor alone"), FRsNameRegistry::MightAnyWrite(Bare, FRsWorldSensors()));
        TestEqual(TEXT("...the verdict is clean"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
    }
    MakeThermalRig(Lv.World, TEXT("EB_StencilRig"), ESensorControlMode::World, EThermalSourceMode::Stencil);
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestNull(TEXT("no mesh, beside a Stencil-mode thermal sensor: not in scope"), RowOf(Audit, Bare));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesExportedCustomThermalPrefixTest,
    "RealisticSensors.ActorNames.ExportedScope.CustomThermalPrefixOfAStencilSensor", TestFlags)

bool FRSActorNamesExportedCustomThermalPrefixTest::RunTest(const FString& Parameters)
{
    // A thermal sensor with a ThermalTagPrefix of its own allocates for the actors that carry THAT
    // prefix: the actor alone cannot know it, so the audited world's sensors are asked — a
    // Stencil-mode one, of any control mode.
    FEditorLevel Lv;
    AStaticMeshActor* Pipe = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("EC_Pipe"), TEXT("EC_Pipe"), { TEXT("My_Thermal=45.0") });
    // A control row, so that a negative below cannot pass on an audit that was refused or empty.
    AActor* Control = SpawnActor(Lv.World, TEXT("EC_Control"), TEXT("EC_Control"), { TEXT("RS_Track"), TEXT("RS_Name:EC_Control") });
    auto Ran = [this, Control](const FRsActorNameAudit& Audit, const TCHAR* When)
    {
        return TestTrue(FString::Printf(TEXT("%s: the audit ran (error: %s) and has its control row"), When, *Audit.Error),
            Audit.Error.IsEmpty() && RowOf(Audit, Control) != nullptr);
    };
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        Ran(Audit, TEXT("no thermal sensor"));
        TestNull(TEXT("no thermal sensor labels by `My_Thermal=`: not in scope"), RowOf(Audit, Pipe));
    }
    UThermalSensor* Thermal = MakeThermalRig(Lv.World, TEXT("EC_Rig"), ESensorControlMode::World, EThermalSourceMode::Stencil);
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        Ran(Audit, TEXT("the default prefix"));
        TestNull(TEXT("a Stencil-mode sensor with the DEFAULT prefix: not in scope"), RowOf(Audit, Pipe));
    }
    Thermal->Config.ThermalTagPrefix = TEXT("My_Thermal=");
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestEqual(TEXT("a Stencil-mode sensor with the prefix `My_Thermal=`: a row, untagged"), ProblemsOf(Audit, Pipe), FString(TEXT("untagged")));
        TestEqual(TEXT("...-Mode=check exits 1"), ExitCodeOf(Audit), 1);
        TestFalse(TEXT("...MightAnyWrite, asked of the actor alone, does not see it"), FRsNameRegistry::MightAnyWrite(Pipe, FRsWorldSensors()));
    }
    Thermal->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestNotNull(TEXT("...a Manual one the same"), RowOf(Audit, Pipe));
        TestEqual(TEXT("...-Mode=check exits 1"), ExitCodeOf(Audit), 1);
    }
    // A sensor that writes no sensor_config.json writes no stencil_allocations (Q-B): still in the
    // scope (it MIGHT, once its settings change at play), not a problem.
    Thermal->GetCommonSettings().bExportConfigMetadata = false;
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Pipe);
        TestTrue(TEXT("...one that writes no sensor_config.json: a row, play_time_only_route, not a problem"),
            Row && Row->bUntagged && Row->bPlayTimeOnlyRoute && !Row->HasProblem(false));
        TestEqual(TEXT("...-Mode=check exits 0"), ExitCodeOf(Audit), 0);
    }
    Thermal->GetCommonSettings().bExportConfigMetadata = true;
    Thermal->Config.SourceMode = EThermalSourceMode::Material;
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        Ran(Audit, TEXT("Material mode"));
        TestNull(TEXT("a MATERIAL-mode sensor with that prefix allocates no stencil: not in scope"), RowOf(Audit, Pipe));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesExportedCustomSegPrefixTest,
    "RealisticSensors.ActorNames.ExportedScope.CustomSegmentationPrefixOfASensor", TestFlags)

bool FRSActorNamesExportedCustomSegPrefixTest::RunTest(const FString& Parameters)
{
    // A world with a label tag prefix of its own (RS ADR-0051: one per world, which every segmentation sensor labels
    // by): the actors that carry THAT prefix are labelled, whatever the sensors' modes, and asked of the actor alone.
    FEditorLevel Lv;
    AActor* Lab = SpawnActor(Lv.World, TEXT("ED_Lab"), TEXT("ED_Lab"), { TEXT("Lab_Seg=7") });
    // A control row, so that a negative below cannot pass on an audit that was refused or empty.
    AActor* Control = SpawnActor(Lv.World, TEXT("ED_Control"), TEXT("ED_Control"), { TEXT("RS_Track"), TEXT("RS_Name:ED_Control") });
    auto Ran = [this, Control](const FRsActorNameAudit& Audit, const TCHAR* When)
    {
        return TestTrue(FString::Printf(TEXT("%s: the audit ran (error: %s) and has its control row"), When, *Audit.Error),
            Audit.Error.IsEmpty() && RowOf(Audit, Control) != nullptr);
    };
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        Ran(Audit, TEXT("no segmentation sensor"));
        TestNull(TEXT("no segmentation sensor: not in scope"), RowOf(Audit, Lab));
    }
    AActor* SegRig = SpawnActor(Lv.World, TEXT("ED_SegRig"), TEXT("ED_SegRig"), { TEXT("RS_Name:ED_SegRig") });
    USemanticSegmentationSensor* Seg = MakeSegSensor(SegRig, ESensorControlMode::World);
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        Ran(Audit, TEXT("the default prefix"));
        TestNull(TEXT("a segmentation sensor in a world of the DEFAULT prefix: not in scope"), RowOf(Audit, Lab));
    }
    const FScopedWorldLabelPrefix LabPrefix(TEXT("Lab_Seg="));
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestEqual(TEXT("a World segmentation sensor in a world of the prefix `Lab_Seg=`: a row, untagged"), ProblemsOf(Audit, Lab), FString(TEXT("untagged")));
        TestEqual(TEXT("...-Mode=check exits 1"), ExitCodeOf(Audit), 1);
        TestTrue(TEXT("...MightAnyWrite, asked of the actor alone, sees it: the prefix is the world's"), FRsNameRegistry::MightAnyWrite(Lab, FRsWorldSensors()));
    }
    for (const ESensorControlMode Mode : { ESensorControlMode::Group, ESensorControlMode::Manual })
    {
        Seg->GetCommonSettings().ControlMode = Mode;
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        TestNotNull(FString::Printf(TEXT("...a %s one the same"), Mode == ESensorControlMode::Group ? TEXT("Group") : TEXT("Manual")), RowOf(Audit, Lab));
    }
    // A sensor that writes no instance map (bEnableInstanceOutput off, the class default) labels it
    // and writes nothing (Q-B): still in the scope, not a problem.
    Seg->Config.bEnableInstanceOutput = false;
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Lab);
        TestTrue(TEXT("...one with instance output off: a row, play_time_only_route, not a problem"),
            Row && Row->bUntagged && Row->bPlayTimeOnlyRoute && !Row->HasProblem(false));
        TestEqual(TEXT("...-Mode=check exits 0"), ExitCodeOf(Audit), 0);
    }
    // Without the sensor: still in scope, asked of the actor alone (the prefix is the world's: a sensor added at play
    // labels it), a play-time route only.
    Lv.World->DestroyActor(SegRig);
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        Ran(Audit, TEXT("the sensor gone"));
        const FRsActorNameRow* Row = RowOf(Audit, Lab);
        TestTrue(TEXT("the sensor gone: a row, play_time_only_route, not a problem"),
            Row && Row->bPlayTimeOnlyRoute && !Row->HasProblem(false));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesExportedThermalChildDeferralTest,
    "RealisticSensors.ActorNames.ExportedScope.ThermalTagOnAMeshChildIsPlayWorldOnly", TestFlags)

bool FRSActorNamesExportedThermalChildDeferralTest::RunTest(const FString& Parameters)
{
    // A child actor that the default thermal tag on its mesh puts in the scope (no RS_Track, no
    // sensor) is a row — the tagger names what a play-time sensor would write — and, like every
    // unnameable child, it is left to the end of the render (S6): with no thermal sensor in the
    // audited world (a play-time route only), and beside a Stencil-mode sensor that writes it. The
    // same tag on a child with no mesh is left to a recording too.
    FEditorLevel Lv;
    AActor* Child = MakeMeshChildOf(Lv.World, TEXT("EE_HostHot"), { TEXT("RS_Thermal=45.0") });
    AActor* Bare = MakeChildOf(Lv.World, TEXT("EE_HostBare"), { TEXT("RS_Track"), TEXT("RS_Thermal=45.0") });
    if (!TestTrue(TEXT("the hosts have their children"), Child && Bare)) { return false; }
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Child);
        TestTrue(FString::Printf(TEXT("a row, untagged and unnameable (problems: %s)"), *ProblemsOf(Audit, Child)),
            Row && Row->bUntagged && Row->bUnnameable);
        TestTrue(TEXT("...with no thermal sensor: a play-time route only, left to a recording"),
            Row && Row->bPlayTimeOnlyRoute && Row->IsPlayWorldOnly() && !Row->HasProblem(false));
        TestEqual(TEXT("...exit 0"), ExitCodeOf(Audit), 0);
        const FRsActorNameRow* BareRow = RowOf(Audit, Bare);
        TestTrue(TEXT("the default tag on a child with no mesh: left to a recording"), BareRow && BareRow->IsPlayWorldOnly());
    }
    MakeThermalRig(Lv.World, TEXT("EE_StencilRig"), ESensorControlMode::World, EThermalSourceMode::Stencil);
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = RowOf(Audit, Child);
        TestTrue(TEXT("beside a Stencil-mode sensor that writes it: left to a recording"),
            Row && !Row->bPlayTimeOnlyRoute && Row->IsPlayWorldOnly() && !Row->HasProblem(false));
        TestEqual(TEXT("...exit 0"), ExitCodeOf(Audit), 0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesExportedScopeAgreesWithCountTest,
    "RealisticSensors.ActorNames.ExportedScope.RowsAndPerNameCountAgree", TestFlags)

bool FRSActorNamesExportedScopeAgreesWithCountTest::RunTest(const FString& Parameters)
{
    // The row scope and the per-name count of a shared name ask the SAME writers (owner's decision
    // 2026-10-19, Q-B): an actor X is a row of the `exported` scope when a writer MIGHT write it
    // (FRsNameRegistry::MightAnyWrite), and counts towards a name it shares with a tracked actor
    // (the tracked actor's row is then `shared`, else `shared_with_unexported`) when a writer of the
    // level WILL write it in the tracked actor's namespace — the world session's (Q-C). Route by
    // route.
    // `Lab...Prefix`: the world's label tag prefix is `Lab_Seg=` (RS ADR-0051: one per world, every sensor's).
    enum class ESensors : uint8 { None, StencilMyPrefix, SegWorldLabPrefix, SegGroupLabPrefix, SegDefaultPrefix };
    struct FCase { const TCHAR* What; bool bMesh; const TCHAR* Tag; ESensors Sensors; bool bRow; bool bCounted; };
    const TArray<FCase> Cases = {
        { TEXT("a mesh with the default thermal tag, no sensor (a play-time route only)"), true, TEXT("RS_Thermal=45.0"), ESensors::None, true, false },
        { TEXT("the default thermal tag without a mesh, no sensor"), false, TEXT("RS_Thermal=45.0"), ESensors::None, false, false },
        { TEXT("a mesh with `My_Thermal=`, a World Stencil sensor of that prefix"), true, TEXT("My_Thermal=45.0"), ESensors::StencilMyPrefix, true, true },
        { TEXT("a mesh with `My_Thermal=`, no sensor"), true, TEXT("My_Thermal=45.0"), ESensors::None, false, false },
        { TEXT("`Lab_Seg=`, a World segmentation sensor in a world of that prefix"), false, TEXT("Lab_Seg=7"), ESensors::SegWorldLabPrefix, true, true },
        // A Group sensor writes under its controller's root — never the world session's — and with no
        // controller in the level it is not driven at all: a row only a play-time route reaches (a
        // controller can arrive at play), not counted with the tracked actor, not a problem.
        { TEXT("`Lab_Seg=`, a Group segmentation sensor in a world of that prefix"), false, TEXT("Lab_Seg=7"), ESensors::SegGroupLabPrefix, true, false },
        { TEXT("`Lab_Seg=`, a segmentation sensor in a world of the default prefix"), false, TEXT("Lab_Seg=7"), ESensors::SegDefaultPrefix, false, false },
        { TEXT("`Lab_Seg=`, no sensor"), false, TEXT("Lab_Seg=7"), ESensors::None, false, false },
    };
    for (const FCase& Case : Cases)
    {
        FEditorLevel Lv;
        const bool bLabPrefix = Case.Sensors == ESensors::SegWorldLabPrefix || Case.Sensors == ESensors::SegGroupLabPrefix;
        const FScopedWorldLabelPrefix WorldPrefix(bLabPrefix ? TEXT("Lab_Seg=") : *GetDefault<USensorWorldSubsystem>()->LabelTagPrefix);
        AActor* Tracked = SpawnActor(Lv.World, TEXT("AG_Tracked"), TEXT("AG_Tracked"), { TEXT("RS_Track"), TEXT("RS_Name:AG_Name") });
        AActor* X = Case.bMesh ? static_cast<AActor*>(SpawnActor<AStaticMeshActor>(Lv.World, TEXT("AG_X"), TEXT("AG_X")))
                               : SpawnActor(Lv.World, TEXT("AG_X"), TEXT("AG_X"));
        X->Tags.Add(FName(TEXT("RS_Name:AG_Name")));
        X->Tags.Add(FName(Case.Tag));
        switch (Case.Sensors)
        {
        case ESensors::StencilMyPrefix:
            MakeThermalRig(Lv.World, TEXT("AG_Rig"), ESensorControlMode::World, EThermalSourceMode::Stencil)->Config.ThermalTagPrefix = TEXT("My_Thermal=");
            break;
        case ESensors::SegWorldLabPrefix:
        case ESensors::SegGroupLabPrefix:
        case ESensors::SegDefaultPrefix:
        {
            AActor* SegRig = SpawnActor(Lv.World, TEXT("AG_Rig"), TEXT("AG_Rig"), { TEXT("RS_Name:AG_Rig") });
            MakeSegSensor(SegRig, Case.Sensors == ESensors::SegGroupLabPrefix ? ESensorControlMode::Group : ESensorControlMode::World);
            break;
        }
        default:
            break;
        }
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* TrackedRow = RowOf(Audit, Tracked);
        if (!TestNotNull(FString::Printf(TEXT("%s: precondition: the tracked actor is a row"), Case.What), TrackedRow)) { continue; }
        const bool bRow = RowOf(Audit, X) != nullptr;
        TestEqual(FString::Printf(TEXT("%s: in the exported scope"), Case.What), bRow, Case.bRow);
        TArray<AActor*> LevelActors;
        FRsActorNames::CollectWorldActors(Lv.World, LevelActors);
        TestEqual(FString::Printf(TEXT("%s: ...as MightAnyWrite with the level's sensors says"), Case.What),
            FRsNameRegistry::MightAnyWrite(X, FRsWorldSensors::Gather(LevelActors)), bRow);
        TestEqual(FString::Printf(TEXT("%s: counted by the per-name count (shared %d, shared_with_unexported %d)"), Case.What,
            TrackedRow->bShared ? 1 : 0, TrackedRow->bSharedWithUnexported ? 1 : 0), TrackedRow->bShared, Case.bCounted);
        TestTrue(FString::Printf(TEXT("%s: ...and never counted when it is not a row"), Case.What), bRow || !TrackedRow->bShared);
        if (Case.Sensors == ESensors::SegGroupLabPrefix)
        {
            const FRsActorNameRow* XRow = RowOf(Audit, X);
            TestTrue(TEXT("...the undriven Group sensor's row: play_time_only_route, not a problem"),
                XRow && XRow->bPlayTimeOnlyRoute && !XRow->HasProblem(false));
        }
    }

    // A Material-mode thermal sensor keys a thermal LEVEL by the name of an actor that carries its
    // tag: no output's data carries the name, so it is neither a row nor counted (S8) — the
    // tracked actor's row is shared_with_unexported.
    {
        FEditorLevel Lv;
        AActor* Tracked = SpawnActor(Lv.World, TEXT("AG_LvTracked"), TEXT("AG_LvTracked"), { TEXT("RS_Track"), TEXT("RS_Name:AG_Level") });
        AActor* Keyed = SpawnActor(Lv.World, TEXT("AG_LvKeyed"), TEXT("AG_LvKeyed"), { TEXT("RS_Name:AG_Level"), TEXT("RS_Thermal=temp=40") });
        MakeThermalRig(Lv.World, TEXT("AG_LvRig"), ESensorControlMode::World, EThermalSourceMode::Material);
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* TrackedRow = RowOf(Audit, Tracked);
        TestTrue(TEXT("a thermal level keyed by the name: not counted, and not a row"),
            TrackedRow && !TrackedRow->bShared && TrackedRow->bSharedWithUnexported && !RowOf(Audit, Keyed));
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
