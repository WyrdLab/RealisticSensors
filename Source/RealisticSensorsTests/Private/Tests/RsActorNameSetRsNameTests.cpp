// Set RS Name, Get RS Name and their Blueprint / Python functions (URsActorNameLibrary).
// Purpose: RsActorNameTests.cpp.
//
//   ActorNames.SetRsName.HeldRefusalSaysWhereToName
//                                         the refusal for a held actor: a child actor of a placed
//                                         parent is told the play world and BeginPlay with its
//                                         condition, never a construction script; an actor created
//                                         at runtime its construction script; a plain placed actor
//                                         the saved tag; an unnameable placed one its reason
//   ActorNames.SetRsName.MakeUnique       a taken name with Make Unique: `_2`, then `_3`; a
//                                         number that is itself taken is passed over; names
//                                         compare without case; the same call again changes
//                                         nothing; off, it is refused as before; AssignedName on
//                                         success and on refusal; the recorder's refusal is
//                                         judged against the name given
//   ActorNames.SetRsName.MakeUniqueKeepsItsNumber
//                                         an actor that already carries a numbered form of the
//                                         name keeps it when a lower number has become free (a
//                                         held actor is not renamed by the same call made again);
//                                         not from an internal name, `_1`, a leading zero or a
//                                         number another actor shares; and not when the name is
//                                         free
//   ActorNames.GetRsName                  the name every output uses and whether an RS_Name gave
//                                         it: tagged, untagged, a refused tag, two tags (the
//                                         first, and TRUE — `multi` is the audit's to say), null
//   ActorNames.Library.BlueprintSignatures
//                                         Set RS Name, Get RS Name, Get Worlds Started / Ended and
//                                         Get Ended World Actor Names as Blueprint and Python see
//                                         them: the parameters
//                                         by name and direction, and a call through the reflected
//                                         function
//   ActorNames.SetRsName.Refusals         null, a class default object, unsafe, empty, whitespace
//                                         the reader trims, taken (ignoring case, by a tag or by
//                                         an FName), held under another name or another case
//   ActorNames.SetRsName.TakenNameIsRefusedInEitherSpelling
//                                         a copy that already carries `RS_Name:Unit` beside its
//                                         original is refused like one that carries `RS_Name=Unit`
//   ActorNames.SetRsName.ReadByTheSessionBeforeItBeganPlay
//                                         an actor the plugin has read is refused though it has
//                                         not begun play: a placed actor a running session
//                                         discovered, a deferred spawn held while a session
//                                         starts (and, with the engine's spawn notification not
//                                         delayed, one held across a tick)
//   ActorNames.SetRsName.StampsAndRebuilds
//                                         one RS_Name tag, the other tags in order, the package
//                                         dirtied; a name that is already exactly so changes and
//                                         dirties nothing
//   ActorNames.SetRsName.SetAfterSpawnIsTheSessionsName
//                                         an actor that hosts no sensor, named right after it is
//                                         spawned: the recorder is told at once, and that name is
//                                         the one TrackedActors writes
//   ActorNames.SetRsName.SensorHostIsNamedBeforeItBeginsPlay
//                                         a World sensor's host spawned while a session records:
//                                         named before FinishSpawning, its folder is the new
//                                         name; named after an ordinary spawn, refused and the
//                                         folder stays; a controller's host mid-session, refused
//                                         (its controller's session holds it, and the refusal
//                                         says so, and as which writer)
//   ActorNames.SetRsName.SensorHostBetweenSessionsAndRespelled
//                                         a World sensor's host renamed between two sessions: the
//                                         second session's folder is the new name; its own name
//                                         in the other tag spelling, mid-session: accepted, one
//                                         tag; a Manual initialized sensor's host: renamed (no
//                                         session holds it, so its name is not locked)
//   ActorNames.SetRsName.ThermalLevelDoesNotFollowARename
//                                         a thermal level is keyed by the name and stays under
//                                         the old key when the tag changes: so the rename of an
//                                         actor that has one is refused
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.ActorNames.SetRsName+RealisticSensors.ActorNames.GetRsName+RealisticSensors.ActorNames.Library; Quit"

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
    /** The text of the Log line a numbered name is given with (FRsActorNames::SetRsName). */
    const TCHAR* const MakeUniqueGaveText = TEXT("Make Unique gave");

    /** A reflected function's parameters as "Actor,Name,>bSuccess,=ReturnValue": `>` an output
     *  pin, `=` the return value. What a Blueprint node's pins and a Python call are made from. */
    FString ParamsOf(const UFunction* Function)
    {
        TArray<FString> Params;
        for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
        {
            const bool bReturn = It->HasAnyPropertyFlags(CPF_ReturnParm);
            const bool bOutput = !bReturn && It->HasAnyPropertyFlags(CPF_OutParm) && !It->HasAnyPropertyFlags(CPF_ReferenceParm);
            Params.Add((bReturn ? TEXT("=") : bOutput ? TEXT(">") : TEXT("")) + It->GetName());
        }
        return FString::Join(Params, TEXT(","));
    }

    /** A reflected function's parameter block, constructed and destroyed as the engine's callers do. */
    struct FParamBlock
    {
        explicit FParamBlock(UFunction* InFunction) : Function(InFunction)
        {
            Memory.SetNumZeroed(Function->ParmsSize);
            for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It) { It->InitializeValue_InContainer(Memory.GetData()); }
        }
        ~FParamBlock()
        {
            for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It) { It->DestroyValue_InContainer(Memory.GetData()); }
        }
        template <typename PropertyType>
        const PropertyType* Find(const TCHAR* Name) const { return FindFProperty<PropertyType>(Function, Name); }
        void SetObject(const TCHAR* Name, UObject* Value) { Find<FObjectPropertyBase>(Name)->SetObjectPropertyValue_InContainer(Memory.GetData(), Value); }
        void SetString(const TCHAR* Name, const FString& Value) { Find<FStrProperty>(Name)->SetPropertyValue_InContainer(Memory.GetData(), Value); }
        void SetBool(const TCHAR* Name, bool bValue) { Find<FBoolProperty>(Name)->SetPropertyValue_InContainer(Memory.GetData(), bValue); }
        FString GetString(const TCHAR* Name) const { return Find<FStrProperty>(Name)->GetPropertyValue_InContainer(Memory.GetData()); }
        bool GetBool(const TCHAR* Name) const { return Find<FBoolProperty>(Name)->GetPropertyValue_InContainer(Memory.GetData()); }

        UFunction* Function;
        TArray<uint8> Memory;
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSetChildRefusalTest,
    "RealisticSensors.ActorNames.SetRsName.HeldRefusalSaysWhereToName", TestFlags)

bool FRSActorNamesSetChildRefusalTest::RunTest(const FString& Parameters)
{
    // Set RS Name refused for an actor the recorder already holds: the advice must be one the
    // caller CAN follow. A construction script names an actor created at runtime before the plugin
    // reads it; it does not name the child actor of a PLACED parent in the play world (a placed
    // parent's Construction Script does not run again in a level duplicated for play-in-editor). A
    // placed actor is named by a saved tag — unless no saved tag can name it: then its reason.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    ATestChildActorHost* Host = SpawnActor<ATestChildActorHost>(Lv.World, TEXT("HR_Host"), TEXT("Rig"), { TEXT("RS_Track"), TEXT("RS_Name:HRig") });
    Host->Payload->SetChildActorClass(AActor::StaticClass());
    if (!Host->Payload->GetChildActor()) { Host->Payload->CreateChildActor(); }
    AActor* Child = Host->Payload->GetChildActor();
    if (!TestNotNull(TEXT("the host has its child actor"), Child)) { return false; }
    Child->Tags.Add(FName(TEXT("RS_Track")));
    // Two more placed, tracked actors: a plain one, and one no saved tag can name — an editor
    // preview actor, the one unnameable kind (not a child actor) this fixture can build.
    AActor* PlacedPlain = SpawnActor(Lv.World, TEXT("HR_Plain"), TEXT("Plain"), { TEXT("RS_Track") });
    AActor* PlacedPreview = SpawnActor(Lv.World, TEXT("HR_Preview"), TEXT("Preview"), { TEXT("RS_Track") });
    PlacedPreview->bIsEditorPreviewActor = true;
    Lv.InitializeForPlay();
    AActor* Spawned = SpawnActor(Lv.World, TEXT("HR_Spawned"), TEXT("Spawned"), { TEXT("RS_Track") });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_HeldRefusal")));
    if (!TestTrue(TEXT("precondition: the session holds the child (placed) and the actor created at runtime"),
            !FRsActorNames::IsSpawnedAtRuntime(Child) && Child->IsChildActor() && FRsActorNames::IsSpawnedAtRuntime(Spawned)
            && HeldUnderAnother(WS, Child, TEXT("Other")) && HeldUnderAnother(WS, Spawned, TEXT("Other"))))
    {
        return false;
    }
    FString PreviewReason;
    if (!TestTrue(TEXT("precondition: the two more are placed and held, and only the preview one is unnameable"),
            !FRsActorNames::IsSpawnedAtRuntime(PlacedPlain) && !FRsActorNames::IsSpawnedAtRuntime(PlacedPreview)
            && HeldUnderAnother(WS, PlacedPlain, TEXT("Other")) && HeldUnderAnother(WS, PlacedPreview, TEXT("Other"))
            && !FRsActorNames::FindUnnameableReason(PlacedPlain, PreviewReason)
            && FRsActorNames::FindUnnameableReason(PlacedPreview, PreviewReason) && !PreviewReason.IsEmpty()))
    {
        return false;
    }
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 4);
    FString PlainError, PreviewError;
    TestFalse(TEXT("the held plain placed actor's rename is refused"), SetName(PlacedPlain, TEXT("Gate"), PlainError));
    TestFalse(TEXT("the held unnameable placed actor's rename is refused"), SetName(PlacedPreview, TEXT("Ghost"), PreviewError));
    TestTrue(FString::Printf(TEXT("a plain placed actor is told the saved tag (it says: %s)"), *PlainError),
        PlainError.Contains(TEXT("rs.ActorNames.Tag")) && !PlainError.Contains(TEXT("construction script"), ESearchCase::IgnoreCase));
    TestTrue(FString::Printf(TEXT("a placed actor no tag saved in this level can name is told so with its reason, then WHEN Set RS Name can name it, not the Tag (it says: %s)"), *PreviewError),
        PreviewError.Contains(FString::Printf(TEXT("No tag saved in THIS level can name this placed actor (%s). With Set RS Name, name it before the plugin takes it in"), *PreviewReason), ESearchCase::CaseSensitive)
        && !PreviewError.Contains(TEXT("rs.ActorNames.Tag")));
    FString ChildError, SpawnedError;
    TestFalse(TEXT("the held child actor's rename is refused"), SetName(Child, TEXT("Payload"), ChildError));
    TestFalse(TEXT("the held actor created at runtime's rename is refused"), SetName(Spawned, TEXT("Drone"), SpawnedError));
    TestTrue(FString::Printf(TEXT("the child's refusal names the play world, before the plugin takes it in, the parent's BeginPlay with its condition, the parent's Child Actor Template and the class defaults (it says: %s)"), *ChildError),
        ChildError.Contains(TEXT("in the play world")) && ChildError.Contains(TEXT("before the plugin takes it in"))
        && ChildError.Contains(TEXT("BeginPlay")) && ChildError.Contains(TEXT("usually does, but not once the plugin holds its name"))
        && ChildError.Contains(TEXT("a segmentation sensor that registered it")) && !ChildError.Contains(TEXT("unless a recording"))
        && ChildError.Contains(TEXT("parent Blueprint's Child Actor Template")) && ChildError.Contains(TEXT("class's defaults")));
    TestFalse(FString::Printf(TEXT("...and does not recommend a construction script (it says: %s)"), *ChildError),
        ChildError.Contains(TEXT("construction script"), ESearchCase::IgnoreCase));
    TestTrue(FString::Printf(TEXT("the refusal for an actor created at runtime still names its construction script (it says: %s)"), *SpawnedError),
        SpawnedError.Contains(TEXT("construction script")) && SpawnedError.Contains(TEXT("FinishSpawning")));
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_HeldRefusal"));
    return true;
}

// ----------------------------------------------------------------------------
// Set RS Name
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSetRefusalsTest,
    "RealisticSensors.ActorNames.SetRsName.Refusals", TestFlags)

bool FRSActorNamesSetRefusalsTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    AActor* Subject = SpawnActor(Lv.World, TEXT("V_Subject"), TEXT("Subject"), { TEXT("Keep"), TEXT("RS_Name=Alpha"), TEXT("RS_Track") });
    SpawnActor(Lv.World, TEXT("V_Tagged"), TEXT("Tagged"), { TEXT("RS_Name=Crane") });
    SpawnActor(Lv.World, TEXT("Hoist_1"), TEXT("Untagged"));
    const FString Before = TagsOf(Subject);
    if (!TestTrue(TEXT("precondition: the subject has begun play, as a spawned actor of a running game has"), Subject->HasActorBegunPlay())) { return false; }
    if (!TestTrue(TEXT("precondition: a safe folder name the tag reader would trim"),
            FSensorExportUtils::IsSafePathName(NameEndingInWhitespace) && !FRsActorNames::ReadsBackAsWritten(NameEndingInWhitespace)))
    {
        return false;
    }

    // Every refusal below is one Error.
    constexpr int32 ExpectedRefusals = 10;
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, ExpectedRefusals);
    int32 Refusals = 0;
    FLineCapture Errors({ SetRefusedText });
    auto Refused = [&](const TCHAR* What, AActor* Actor, const TCHAR* Name, const TCHAR* Needle)
    {
        ++Refusals;
        FString Error;
        TestFalse(FString::Printf(TEXT("%s: refused"), What), SetName(Actor, Name, Error));
        TestTrue(FString::Printf(TEXT("%s: and it says why (it says: %s)"), What, *Error), !Error.IsEmpty() && Error.Contains(Needle));
        TestEqual(FString::Printf(TEXT("%s: one Error"), What), Errors.Lines.Num(), Refusals);
        TestEqualSensitive(*FString::Printf(TEXT("%s: the tags are untouched"), What), TagsOf(Subject), Before);
    };

    Refused(TEXT("no actor"), nullptr, TEXT("Fine"), TEXT("no actor"));
    // A class default object: a tag there would be every instance's.
    AActor* ClassDefault = AStaticMeshActor::StaticClass()->GetDefaultObject<AActor>();
    Refused(TEXT("a class default object"), ClassDefault, TEXT("Fine"), TEXT("class default object"));
    TestEqual(TEXT("...and the class default's tags are untouched"), TagsOf(ClassDefault), FString(TEXT("")));
    Refused(TEXT("an unsafe name"), Subject, TEXT("Truck 1"), TEXT("not a safe folder name"));
    Refused(TEXT("a device name"), Subject, TEXT("con"), TEXT("not a safe folder name"));
    Refused(TEXT("an empty name"), Subject, TEXT(""), TEXT("not a safe folder name"));
    Refused(TEXT("a name that ends with whitespace the reader trims"), Subject, NameEndingInWhitespace, TEXT("whitespace"));
    Refused(TEXT("a name another actor carries, in another case"), Subject, TEXT("crane"), TEXT("V_Tagged"));
    Refused(TEXT("a name an untagged actor is exported under by its FName, in another case"), Subject, TEXT("hoist_1"), TEXT("Hoist_1"));

    // Held by a running session: its records are being written under the name it was read as.
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_SetRefusals")));
    Refused(TEXT("an actor the session exports under another name"), Subject, TEXT("Beta"), TEXT("under 'Alpha'"));
    // ...compared exactly: another case is another name in the files.
    Refused(TEXT("the same name in another case"), Subject, TEXT("alpha"), TEXT("under 'Alpha'"));
    // Its own name, exactly, is no change of name: the tag is rewritten in the one spelling.
    FString Error;
    TestTrue(FString::Printf(TEXT("the name it is held under is not another name (error: %s)"), *Error), SetName(Subject, TEXT("Alpha"), Error) && Error.IsEmpty());
    TestEqualSensitive(TEXT("...and the tag is the one spelling"), TagsOf(Subject), FString(TEXT("Keep|RS_Track|RS_Name:Alpha")));
    TestEqual(TEXT("no further Error"), Errors.Lines.Num(), ExpectedRefusals);
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_SetRefusals"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesMakeUniqueTest,
    "RealisticSensors.ActorNames.SetRsName.MakeUnique", TestFlags)

bool FRSActorNamesMakeUniqueTest::RunTest(const FString& Parameters)
{
    // Two refusals in the editor level, one in the game.
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 3);
    {
        FEditorLevel Lv;
        AActor* First = SpawnActor(Lv.World, TEXT("M_First"), TEXT("First"), { TEXT("RS_Name:Drone") });
        AActor* A = SpawnActor(Lv.World, TEXT("M_A"), TEXT("A"));
        AActor* B = SpawnActor(Lv.World, TEXT("M_B"), TEXT("B"));
        AActor* C = SpawnActor(Lv.World, TEXT("M_C"), TEXT("C"));
        AActor* D = SpawnActor(Lv.World, TEXT("M_D"), TEXT("D"));
        AActor* E = SpawnActor(Lv.World, TEXT("M_E"), TEXT("E"));

        FLineCapture Refusals({ SetRefusedText });
        FLineCapture Gave({ MakeUniqueGaveText });

        // OFF: a taken name is refused, as it always was — and no name is handed back.
        FSetResult R = SetNameFull(A, TEXT("Drone"), /*bMakeUnique*/ false);
        TestFalse(TEXT("off: a taken name is refused"), R.bSuccess);
        TestTrue(FString::Printf(TEXT("...because it is another actor's (it says: %s)"), *R.Error),
            R.Error.Contains(TEXT("is already the name actor")) && R.Error.Contains(First->GetPathName()));
        TestEqualSensitive(TEXT("...AssignedName is empty on a refusal"), R.Assigned, FString());
        TestEqual(TEXT("...the tags untouched"), TagsOf(A), FString(TEXT("")));
        TestEqual(TEXT("...one Error"), Refusals.Lines.Num(), 1);

        // ON: the first free numbered name. No `_1`: the holder of the bare name is the first.
        R = SetNameFull(A, TEXT("Drone"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("on: a taken name is given a number (error: %s)"), *R.Error), R.bSuccess && R.Error.IsEmpty());
        TestEqualSensitive(TEXT("...the first is _2"), R.Assigned, FString(TEXT("Drone_2")));
        TestEqualSensitive(TEXT("...written as the one tag"), TagsOf(A), FString(TEXT("RS_Name:Drone_2")));
        TestEqualSensitive(TEXT("...and it is the name every output uses"), FRsNameRegistry::NameForLookup(A), FString(TEXT("Drone_2")));
        if (TestEqual(TEXT("...one Log line"), Gave.Lines.Num(), 1))
        {
            TestTrue(FString::Printf(TEXT("...saying what was asked, who has it and what was given (it says: %s)"), *Gave.Lines[0]),
                Gave.Lines[0].Contains(TEXT("'Drone' was asked for actor 'M_A'")) && Gave.Lines[0].Contains(First->GetPathName())
                && Gave.Lines[0].Contains(TEXT("gave 'Drone_2'")));
        }

        // The same call again: the same name, nothing changed, nothing dirtied, nothing said.
        Lv.World->GetPackage()->SetDirtyFlag(false);
        R = SetNameFull(A, TEXT("Drone"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("again: the same name (got '%s', error: %s)"), *R.Assigned, *R.Error),
            R.bSuccess && R.Error.IsEmpty() && R.Assigned.Equals(TEXT("Drone_2"), ESearchCase::CaseSensitive));
        TestEqualSensitive(TEXT("...the tags as they were"), TagsOf(A), FString(TEXT("RS_Name:Drone_2")));
        TestFalse(TEXT("...the package is not dirtied"), Lv.World->GetPackage()->IsDirty());
        TestEqual(TEXT("...and no second Log line"), Gave.Lines.Num(), 1);

        // The next actor: _3.
        R = SetNameFull(B, TEXT("Drone"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("the next asker gets _3 (got '%s', error: %s)"), *R.Assigned, *R.Error),
            R.bSuccess && R.Assigned.Equals(TEXT("Drone_3"), ESearchCase::CaseSensitive));

        // A number that is itself taken is passed over — by a tag, or by an untagged actor's
        // internal name, which is its export name.
        SpawnActor(Lv.World, TEXT("M_ByTag"), TEXT("ByTag"), { TEXT("RS_Name=Drone_4") });
        SpawnActor(Lv.World, TEXT("Drone_5"), TEXT("ByFName"));
        R = SetNameFull(C, TEXT("Drone"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("_4 (a tag) and _5 (an internal name) are taken: _6 (got '%s', error: %s)"), *R.Assigned, *R.Error),
            R.bSuccess && R.Assigned.Equals(TEXT("Drone_6"), ESearchCase::CaseSensitive));

        // Names compare without case: `drone` is taken by `Drone`, `drone_2` by `Drone_2`, ...
        // The name given is the asked spelling plus the number.
        R = SetNameFull(D, TEXT("drone"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("another case of a taken name is taken, number by number (got '%s', error: %s)"), *R.Assigned, *R.Error),
            R.bSuccess && R.Assigned.Equals(TEXT("drone_7"), ESearchCase::CaseSensitive));
        TestEqualSensitive(TEXT("...written as asked, numbered"), TagsOf(D), FString(TEXT("RS_Name:drone_7")));
        TestEqual(TEXT("four numbered names so far: four Log lines"), Gave.Lines.Num(), 4);

        // ON, and the name is free: the name itself, no number, no Log line.
        R = SetNameFull(E, TEXT("Falcon"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("on, a free name: the name as asked (got '%s', error: %s)"), *R.Assigned, *R.Error),
            R.bSuccess && R.Error.IsEmpty() && R.Assigned.Equals(TEXT("Falcon"), ESearchCase::CaseSensitive));
        // ...and OFF hands the name back too.
        R = SetNameFull(E, TEXT("Hawk"), /*bMakeUnique*/ false);
        TestTrue(FString::Printf(TEXT("off, a free name: AssignedName is the name (got '%s')"), *R.Assigned),
            R.bSuccess && R.Assigned.Equals(TEXT("Hawk"), ESearchCase::CaseSensitive));
        // The actor itself never counts: the holder of the bare name asking for it keeps it.
        Lv.World->GetPackage()->SetDirtyFlag(false);
        R = SetNameFull(First, TEXT("Drone"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("the holder of the name asking for it keeps it, unnumbered (got '%s')"), *R.Assigned),
            R.bSuccess && R.Assigned.Equals(TEXT("Drone"), ESearchCase::CaseSensitive) && !Lv.World->GetPackage()->IsDirty());
        TestEqual(TEXT("...none of those is a numbered name: no further Log line"), Gave.Lines.Num(), 4);

        // Every other refusal is unchanged by the switch: an unsafe name is not made safe.
        R = SetNameFull(E, TEXT("bad name"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("on: an unsafe name is still refused (it says: %s)"), *R.Error),
            !R.bSuccess && R.Error.Contains(TEXT("not a safe folder name")) && R.Assigned.IsEmpty());
        TestEqualSensitive(TEXT("...the tags untouched"), TagsOf(E), FString(TEXT("RS_Name:Hawk")));
        TestEqual(TEXT("two refusals in all"), Refusals.Lines.Num(), 2);
    }

    // In a game: "the plugin already writes this actor's records under another name" is judged
    // against the name that would be GIVEN, not the one that was asked.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    SpawnActor(Lv.World, TEXT("MG_Unit"), TEXT("Unit"), { TEXT("RS_Track"), TEXT("RS_Name:Unit") });
    SpawnActor(Lv.World, TEXT("MG_Rig"),  TEXT("Rig"),  { TEXT("RS_Track"), TEXT("RS_Name:Rig") });
    AActor* Subject = SpawnActor(Lv.World, TEXT("MG_Subject"), TEXT("Subject"), { TEXT("RS_Track"), TEXT("RS_Name:Unit_2") });
    SpawnActor(Lv.World, TEXT("MG_Probe"), TEXT("Probe"), { TEXT("RS_Track"), TEXT("RS_Name:Probe") });
    // Untagged: exported, and held by the session, under its internal name.
    AActor* ByFName = SpawnActor(Lv.World, TEXT("Probe_2"), TEXT("ByFName"), { TEXT("RS_Track") });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_MakeUnique")));
    if (!TestTrue(TEXT("precondition: the session holds the subject under 'Unit_2'"),
            HeldUnderAnother(WS, Subject, TEXT("Other")) && !HeldUnderAnother(WS, Subject, TEXT("Unit_2"))))
    {
        return false;
    }
    // Asked `Unit` (taken): it would be given `Unit_2`, the name its records are under. No rename.
    FSetResult R = SetNameFull(Subject, TEXT("Unit"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("the numbered name is the one it is held under: not a rename (got '%s', error: %s)"), *R.Assigned, *R.Error),
        R.bSuccess && R.Error.IsEmpty() && R.Assigned.Equals(TEXT("Unit_2"), ESearchCase::CaseSensitive));
    // Asked `Rig` (taken): it would be given `Rig_2`, and its records are under `Unit_2`.
    R = SetNameFull(Subject, TEXT("Rig"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("a numbered name that would be a rename of a held actor: refused (it says: %s)"), *R.Error),
        !R.bSuccess && R.Error.Contains(TEXT("under 'Unit_2'")) && R.Assigned.IsEmpty());
    TestEqualSensitive(TEXT("...the tags untouched"), TagsOf(Subject), FString(TEXT("RS_Track|RS_Name:Unit_2")));

    // The number found by COUNTING (not one the actor's tag already carried): an untagged actor
    // the session holds under its internal name `Probe_2` asks for the taken `Probe`. It would
    // be given `Probe_2` — the name its records are under: no rename, so it is not refused, and
    // the tag is written. Judged against the name that was ASKED it would be refused.
    {
        FLineCapture Gave({ MakeUniqueGaveText });
        R = SetNameFull(ByFName, TEXT("Probe"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("the counted name is the one it is held under: given, not refused (got '%s', error: %s)"), *R.Assigned, *R.Error),
            R.bSuccess && R.Error.IsEmpty() && R.Assigned.Equals(TEXT("Probe_2"), ESearchCase::CaseSensitive));
        TestEqualSensitive(TEXT("...and the tag is written"), TagsOf(ByFName), FString(TEXT("RS_Track|RS_Name:Probe_2")));
        TestTrue(TEXT("...the session holds it under that name still"), !HeldUnderAnother(WS, ByFName, TEXT("Probe_2")));
        TestEqual(TEXT("...its name did not change: no Log line says a name was given"), Gave.Lines.Num(), 0);
    }
    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_MakeUnique"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesMakeUniqueKeepsTest,
    "RealisticSensors.ActorNames.SetRsName.MakeUniqueKeepsItsNumber", TestFlags)

bool FRSActorNamesMakeUniqueKeepsTest::RunTest(const FString& Parameters)
{
    {
        // Three units of one spawner, numbered by Make Unique, all tracked by a running session.
        FGameLevel Lv;
        USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        WS->Sinks = { FName(RS::FileSinkName) };
        Lv.InitializeForPlay();
        Lv.BeginPlay();
        AActor* A = SpawnActor(Lv.World, TEXT("KU_A"), TEXT("A"), { TEXT("RS_Track") });
        AActor* B = SpawnActor(Lv.World, TEXT("KU_B"), TEXT("B"), { TEXT("RS_Track") });
        AActor* C = SpawnActor(Lv.World, TEXT("KU_C"), TEXT("C"), { TEXT("RS_Track") });
        FSetResult R = SetNameFull(A, TEXT("Unit"), /*bMakeUnique*/ true);
        TestTrue(TEXT("the first is Unit"), R.bSuccess && R.Assigned.Equals(TEXT("Unit"), ESearchCase::CaseSensitive));
        R = SetNameFull(B, TEXT("Unit"), /*bMakeUnique*/ true);
        TestTrue(TEXT("the second is Unit_2"), R.bSuccess && R.Assigned.Equals(TEXT("Unit_2"), ESearchCase::CaseSensitive));
        R = SetNameFull(C, TEXT("Unit"), /*bMakeUnique*/ true);
        TestTrue(TEXT("the third is Unit_3"), R.bSuccess && R.Assigned.Equals(TEXT("Unit_3"), ESearchCase::CaseSensitive));
        TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_KeepsNumber")));
        if (!TestTrue(TEXT("precondition: the session holds the third under 'Unit_3'"),
                WS->GetTrackedActorCount() == 3 && HeldUnderAnother(WS, C, TEXT("Other")) && !HeldUnderAnother(WS, C, TEXT("Unit_3"))))
        {
            return false;
        }

        // The second is destroyed: `Unit_2` is free again.
        B->Destroy();
        bool bHas = false;
        if (!TestTrue(TEXT("precondition: the second is gone, the first still has the bare name"),
                !IsValid(B) && FRsActorNames::GetRsName(A, bHas).Equals(TEXT("Unit"), ESearchCase::CaseSensitive)))
        {
            return false;
        }
        // The same call again on the third. Taking the freed `Unit_2` would rename an actor whose
        // records are being written (refused): it keeps the number it was given.
        FLineCapture Refusals({ SetRefusedText });
        FLineCapture Gave({ MakeUniqueGaveText });
        R = SetNameFull(C, TEXT("Unit"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("the same call again, a lower number free: the same name (got '%s', error: %s)"), *R.Assigned, *Quoted(R.Error)),
            R.bSuccess && R.Error.IsEmpty() && R.Assigned.Equals(TEXT("Unit_3"), ESearchCase::CaseSensitive));
        TestEqualSensitive(TEXT("...its tags as they were"), TagsOf(C), FString(TEXT("RS_Track|RS_Name:Unit_3")));
        TestEqual(TEXT("...no refusal, and nothing given"), Refusals.Lines.Num() + Gave.Lines.Num(), 0);
        // In another case of the name asked: it is the same name, and the actor keeps its own spelling.
        R = SetNameFull(C, TEXT("unit"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("asked in another case: its own name, as it spells it (got '%s', error: %s)"), *R.Assigned, *Quoted(R.Error)),
            R.bSuccess && R.Assigned.Equals(TEXT("Unit_3"), ESearchCase::CaseSensitive));
        // A NEW unit takes the freed number: the first free one, as ever.
        AActor* D = SpawnActor(Lv.World, TEXT("KU_D"), TEXT("D"), { TEXT("RS_Track") });
        R = SetNameFull(D, TEXT("Unit"), /*bMakeUnique*/ true);
        TestTrue(FString::Printf(TEXT("a new actor gets the freed number (got '%s', error: %s)"), *R.Assigned, *Quoted(R.Error)),
            R.bSuccess && R.Assigned.Equals(TEXT("Unit_2"), ESearchCase::CaseSensitive));
        WS->StopRecording();
        DeleteSession(TEXT("ActorNames_KeepsNumber"));
    }

    // What the rule is NOT. An editor level: nothing holds an actor, so every answer is the rule's.
    FEditorLevel Lv;
    SpawnActor(Lv.World, TEXT("KE_Crate"), TEXT("Crate"), { TEXT("RS_Name:Crate") });
    SpawnActor(Lv.World, TEXT("KE_Bolt"),  TEXT("Bolt"),  { TEXT("RS_Name:Bolt") });
    SpawnActor(Lv.World, TEXT("KE_Nut"),   TEXT("Nut"),   { TEXT("RS_Name:Nut") });
    SpawnActor(Lv.World, TEXT("KE_Gear"),  TEXT("Gear"),  { TEXT("RS_Name:Gear") });
    SpawnActor(Lv.World, TEXT("KE_Axle"),  TEXT("Axle"),  { TEXT("RS_Name:Axle") });

    // Kept: a numbered form in the other tag spelling, and one with more than one digit.
    AActor* Kept = SpawnActor(Lv.World, TEXT("KE_Kept"), TEXT("Kept"), { TEXT("RS_Name=Crate_12") });
    FSetResult R = SetNameFull(Kept, TEXT("Crate"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("a numbered form it carries, lower numbers free: kept (got '%s')"), *R.Assigned),
        R.bSuccess && R.Assigned.Equals(TEXT("Crate_12"), ESearchCase::CaseSensitive));
    TestEqualSensitive(TEXT("...its tag in the one spelling"), TagsOf(Kept), FString(TEXT("RS_Name:Crate_12")));

    // NOT kept: an INTERNAL name that reads like a numbered form was never given.
    AActor* ByFName = SpawnActor(Lv.World, TEXT("Crate_7"), TEXT("ByFName"));
    R = SetNameFull(ByFName, TEXT("Crate"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("an internal name `Crate_7` is not a given number: the first free (got '%s')"), *R.Assigned),
        R.bSuccess && R.Assigned.Equals(TEXT("Crate_2"), ESearchCase::CaseSensitive));
    // NOT kept: a leading zero, and `_1` — forms this function never gives.
    AActor* Zero = SpawnActor(Lv.World, TEXT("KE_Zero"), TEXT("Zero"), { TEXT("RS_Name:Bolt_02") });
    R = SetNameFull(Zero, TEXT("Bolt"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("`Bolt_02` is not a number that is given: the first free (got '%s')"), *R.Assigned),
        R.bSuccess && R.Assigned.Equals(TEXT("Bolt_2"), ESearchCase::CaseSensitive));
    AActor* One = SpawnActor(Lv.World, TEXT("KE_One"), TEXT("One"), { TEXT("RS_Name:Nut_1") });
    R = SetNameFull(One, TEXT("Nut"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("`Nut_1` is not a number that is given: the first free (got '%s')"), *R.Assigned),
        R.bSuccess && R.Assigned.Equals(TEXT("Nut_2"), ESearchCase::CaseSensitive));
    // NOT kept: a suffix that is not a number.
    AActor* Word = SpawnActor(Lv.World, TEXT("KE_Word"), TEXT("Word"), { TEXT("RS_Name:Axle_3b") });
    R = SetNameFull(Word, TEXT("Axle"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("`Axle_3b` is not a numbered form: the first free (got '%s')"), *R.Assigned),
        R.bSuccess && R.Assigned.Equals(TEXT("Axle_2"), ESearchCase::CaseSensitive));
    // NOT kept: a number another actor has too — the two would stay one name.
    AActor* TwinA = SpawnActor(Lv.World, TEXT("KE_TwinA"), TEXT("TwinA"), { TEXT("RS_Name:Gear_3") });
    SpawnActor(Lv.World, TEXT("KE_TwinB"), TEXT("TwinB"), { TEXT("RS_Name:Gear_3") });
    R = SetNameFull(TwinA, TEXT("Gear"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("a number it shares with another actor is not kept: the first free (got '%s')"), *R.Assigned),
        R.bSuccess && R.Assigned.Equals(TEXT("Gear_2"), ESearchCase::CaseSensitive));

    // NOT when the name asked is FREE: the switch does nothing there, numbered form or not.
    AActor* Drone = SpawnActor(Lv.World, TEXT("KE_Drone"), TEXT("Drone"), { TEXT("RS_Name:Drone_3") });
    R = SetNameFull(Drone, TEXT("Drone"), /*bMakeUnique*/ true);
    TestTrue(FString::Printf(TEXT("named `Drone_3`, asking for a free `Drone`: it gets `Drone` (got '%s', error: %s)"), *R.Assigned, *R.Error),
        R.bSuccess && R.Error.IsEmpty() && R.Assigned.Equals(TEXT("Drone"), ESearchCase::CaseSensitive));
    TestEqualSensitive(TEXT("...written"), TagsOf(Drone), FString(TEXT("RS_Name:Drone")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesGetRsNameTest,
    "RealisticSensors.ActorNames.GetRsName", TestFlags)

bool FRSActorNamesGetRsNameTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    AActor* Tagged    = SpawnActor(Lv.World, TEXT("R_Tagged"),    TEXT("Tagged"),    { TEXT("RS_Track"), TEXT("rs_name= Rover ") });
    AActor* Bare      = SpawnActor(Lv.World, TEXT("R_Bare"),      TEXT("Bare"),      { TEXT("RS_Track") });
    AActor* Unsafe    = SpawnActor(Lv.World, TEXT("R_Unsafe"),    TEXT("Unsafe"),    { TEXT("RS_Name=Truck 1") });
    AActor* Malformed = SpawnActor(Lv.World, TEXT("R_Malformed"), TEXT("Malformed"), { TEXT("RS_Name") });
    AActor* Two       = SpawnActor(Lv.World, TEXT("R_Two"),       TEXT("Two"),       { TEXT("RS_Name=First"), TEXT("RS_Name:Other") });
    AActor* Mu        = SpawnActor(Lv.World, TEXT("R_Mu"),        TEXT("Mu"),        { TEXT("RS_Name:MuFirst"), TEXT("RS_Name:MuSecond") });

    struct FCase { const TCHAR* What; AActor* Actor; const TCHAR* Name; bool bHasRsName; };
    const TArray<FCase> Cases = {
        { TEXT("a usable tag"),                 Tagged,    TEXT("Rover"),       true },
        { TEXT("no tag"),                       Bare,      TEXT("R_Bare"),      false },
        { TEXT("a tag the plugin refuses"),     Unsafe,    TEXT("R_Unsafe"),    false },
        { TEXT("a tag with no value"),          Malformed, TEXT("R_Malformed"), false },
        { TEXT("two tags: the first decides"),  Two,       TEXT("First"),       true },
        // TRUE for several tags: the name does come from an RS_Name tag — the first. That the
        // actor is not named by ONE tag is the audit's to say (`multi`), not this node's.
        { TEXT("two usable tags"),              Mu,        TEXT("MuFirst"),     true },
    };
    {
        const FRsActorNameStanding Standing = FRsActorNames::JudgeActor(Mu);
        TestTrue(TEXT("[two usable tags] precondition: the audit's rule calls it `multi`, under the first tag's name"),
            Standing.bMulti && !Standing.bUntagged && !Standing.bRefused && Standing.ExportName.Equals(TEXT("MuFirst"), ESearchCase::CaseSensitive));
    }
    // The node reads; it logs nothing — not the resolver's once-per-actor report either.
    {
        FLineCapture Quiet({ TEXT("RS_Name"), TEXT("ActorNames") });
        for (const FCase& C : Cases)
        {
            bool bHas = !C.bHasRsName;
            const FString Name = URsActorNameLibrary::GetRsName(C.Actor, bHas);
            TestEqualSensitive(*FString::Printf(TEXT("[%s] the name"), C.What), Name, FString(C.Name));
            TestTrue(FString::Printf(TEXT("[%s] whether an RS_Name gave it"), C.What), bHas == C.bHasRsName);
        }
        bool bHas = true;
        TestEqualSensitive(TEXT("no actor: an empty name"), URsActorNameLibrary::GetRsName(nullptr, bHas), FString());
        TestFalse(TEXT("...and no RS_Name"), bHas);
        TestEqual(FString::Printf(TEXT("it logs nothing (got: %s)"), *FString::Join(Quiet.Lines, TEXT(" | "))), Quiet.Lines.Num(), 0);
    }

    // It IS the name every output uses: the resolver's, fixture by fixture (which reports the
    // refused tag and the malformed one, once each).
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("carries a malformed RS_Name tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    for (const FCase& C : Cases)
    {
        bool bHas = false;
        TestEqualSensitive(*FString::Printf(TEXT("[%s] it is NameForLookup"), C.What), URsActorNameLibrary::GetRsName(C.Actor, bHas),
            FRsNameRegistry::NameForLookup(C.Actor));
    }

    // After Set RS Name it is the new name — and a name built from a parent's does not depend on
    // the order actors are created in.
    FString Error;
    TestTrue(FString::Printf(TEXT("named (error: %s)"), *Error), SetName(Bare, TEXT("Carrier"), Error));
    bool bHas = false;
    const FString Parent = URsActorNameLibrary::GetRsName(Bare, bHas);
    TestTrue(FString::Printf(TEXT("after Set RS Name: the new name, from an RS_Name (got '%s')"), *Parent), bHas && Parent.Equals(TEXT("Carrier"), ESearchCase::CaseSensitive));
    TestTrue(FString::Printf(TEXT("a child named from it (error: %s)"), *Error), SetName(Unsafe, *(Parent + TEXT("_Camera")), Error));
    TestEqualSensitive(TEXT("...is exported under the parent's name plus its suffix"), URsActorNameLibrary::GetRsName(Unsafe, bHas), FString(TEXT("Carrier_Camera")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesLibrarySignaturesTest,
    "RealisticSensors.ActorNames.Library.BlueprintSignatures", TestFlags)

bool FRSActorNamesLibrarySignaturesTest::RunTest(const FString& Parameters)
{
    // The node's pins and the Python call are made from the reflected function: its parameters,
    // by name, in order, inputs before outputs.
    UFunction* Set = URsActorNameLibrary::StaticClass()->FindFunctionByName(TEXT("SetRsName"));
    UFunction* Get = URsActorNameLibrary::StaticClass()->FindFunctionByName(TEXT("GetRsName"));
    if (!TestNotNull(TEXT("SetRsName is a reflected function"), Set) || !TestNotNull(TEXT("GetRsName is a reflected function"), Get)) { return false; }

    TestTrue(TEXT("Set RS Name: callable from Blueprint and script without an instance, and not pure"),
        Set->HasAllFunctionFlags(FUNC_Static | FUNC_BlueprintCallable) && !Set->HasAnyFunctionFlags(FUNC_BlueprintPure));
    // Make Unique is LAST so that it can carry a default: a script that passes two arguments
    // gets it off.
    TestEqualSensitive(TEXT("Set RS Name: its parameters"), ParamsOf(Set), FString(TEXT("Actor,Name,>bSuccess,>AssignedName,>Error,bMakeUnique")));
    TestEqualSensitive(TEXT("Set RS Name: Make Unique is off by default"), Set->GetMetaData(TEXT("CPP_Default_bMakeUnique")), FString(TEXT("false")));
    TestEqualSensitive(TEXT("Set RS Name: the node's title"), Set->GetMetaData(TEXT("DisplayName")), FString(TEXT("Set RS Name")));
    TestTrue(TEXT("Get RS Name: a pure node"), Get->HasAllFunctionFlags(FUNC_Static | FUNC_BlueprintCallable | FUNC_BlueprintPure));
    TestEqualSensitive(TEXT("Get RS Name: its parameters"), ParamsOf(Get), FString(TEXT("Actor,>bHasRsName,=ReturnValue")));
    TestEqualSensitive(TEXT("Get RS Name: the node's title"), Get->GetMetaData(TEXT("DisplayName")), FString(TEXT("Get RS Name")));

    // The ended worlds' reports: static and without a world pin — their caller has no world left.
    UFunction* Started = URsActorNameLibrary::StaticClass()->FindFunctionByName(TEXT("GetWorldsStarted"));
    UFunction* EndedCount = URsActorNameLibrary::StaticClass()->FindFunctionByName(TEXT("GetWorldsEnded"));
    UFunction* Ended = URsActorNameLibrary::StaticClass()->FindFunctionByName(TEXT("GetEndedWorldActorNames"));
    if (!TestNotNull(TEXT("GetWorldsStarted is a reflected function"), Started) || !TestNotNull(TEXT("GetWorldsEnded is a reflected function"), EndedCount)
        || !TestNotNull(TEXT("GetEndedWorldActorNames is a reflected function"), Ended)) { return false; }
    for (const UFunction* F : { Started, EndedCount, Ended })
    {
        TestTrue(FString::Printf(TEXT("%s: callable from Blueprint and script without an instance, and not pure"), *F->GetName()),
            F->HasAllFunctionFlags(FUNC_Static | FUNC_BlueprintCallable) && !F->HasAnyFunctionFlags(FUNC_BlueprintPure));
        TestFalse(FString::Printf(TEXT("%s: no world context"), *F->GetName()), F->HasMetaData(TEXT("WorldContext")));
    }
    TestEqualSensitive(TEXT("Get Worlds Started: no parameter but its result"), ParamsOf(Started), FString(TEXT("=ReturnValue")));
    TestEqualSensitive(TEXT("Get Worlds Ended: no parameter but its result"), ParamsOf(EndedCount), FString(TEXT("=ReturnValue")));
    TestEqualSensitive(TEXT("Get Ended World Actor Names: Since, and its result"), ParamsOf(Ended), FString(TEXT("Since,=ReturnValue")));
    {
        FParamBlock Call(EndedCount);
        URsActorNameLibrary::StaticClass()->GetDefaultObject()->ProcessEvent(EndedCount, Call.Memory.GetData());
        TestEqual(TEXT("Get Worlds Ended through reflection: the process's count"),
            Call.Find<FIntProperty>(TEXT("ReturnValue"))->GetPropertyValue_InContainer(Call.Memory.GetData()), FRsNameReports::GetWorldsEnded());
    }
    {
        FParamBlock Call(Ended);
        const int32 Since = FRsNameReports::GetWorldsEnded();
        Call.Find<FIntProperty>(TEXT("Since"))->SetPropertyValue_InContainer(Call.Memory.GetData(), Since);
        URsActorNameLibrary::StaticClass()->GetDefaultObject()->ProcessEvent(Ended, Call.Memory.GetData());
        const FString Json = Call.GetString(TEXT("ReturnValue"));
        const TSharedPtr<FJsonObject> Root = ParseJson(Json);
        TestEqualSensitive(TEXT("Get Ended World Actor Names through reflection: the hand-off's JSON"), Json, FRsNameReports::EndedSince(Since));
        if (TestTrue(FString::Printf(TEXT("...which parses (it is: %s)"), *Json.Left(200)), Root.IsValid()))
        {
            for (const TCHAR* Field : { TEXT("worlds_started"), TEXT("worlds_ended"), TEXT("since"), TEXT("dropped"), TEXT("reports") })
            {
                TestTrue(FString::Printf(TEXT("...and has `%s`"), Field), Root->HasField(Field));
            }
            TestEqual(TEXT("...and no other field"), Root->Values.Num(), 5);
        }
    }

    // ...and a call THROUGH it, as a Blueprint graph and the Python binding make one.
    FEditorLevel Lv;
    SpawnActor(Lv.World, TEXT("S_Holder"), TEXT("Holder"), { TEXT("RS_Name:Probe") });
    AActor* Subject = SpawnActor(Lv.World, TEXT("S_Subject"), TEXT("Subject"));
    UObject* Library = URsActorNameLibrary::StaticClass()->GetDefaultObject();
    {
        FParamBlock Call(Set);
        Call.SetObject(TEXT("Actor"), Subject);
        Call.SetString(TEXT("Name"), TEXT("Probe"));
        Call.SetBool(TEXT("bMakeUnique"), true);
        Call.SetString(TEXT("Error"), TEXT("<untouched>"));
        Library->ProcessEvent(Set, Call.Memory.GetData());
        TestTrue(FString::Printf(TEXT("Set RS Name through reflection: success, the numbered name, no error (got '%s', error: %s)"),
                *Call.GetString(TEXT("AssignedName")), *Call.GetString(TEXT("Error"))),
            Call.GetBool(TEXT("bSuccess")) && Call.GetString(TEXT("AssignedName")).Equals(TEXT("Probe_2"), ESearchCase::CaseSensitive)
            && Call.GetString(TEXT("Error")).IsEmpty());
    }
    TestEqualSensitive(TEXT("...and the actor carries it"), TagsOf(Subject), FString(TEXT("RS_Name:Probe_2")));
    {
        // The same call with Make Unique left as a caller that does not pass it leaves it: off.
        AActor* Other = SpawnActor(Lv.World, TEXT("S_Other"), TEXT("Other"));
        AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
        FParamBlock Call(Set);
        Call.SetObject(TEXT("Actor"), Other);
        Call.SetString(TEXT("Name"), TEXT("Probe"));
        Library->ProcessEvent(Set, Call.Memory.GetData());
        TestTrue(FString::Printf(TEXT("Set RS Name through reflection, Make Unique not given: refused, no name (it says: %s)"), *Call.GetString(TEXT("Error"))),
            !Call.GetBool(TEXT("bSuccess")) && Call.GetString(TEXT("AssignedName")).IsEmpty() && Call.GetString(TEXT("Error")).Contains(TEXT("is already the name actor")));
    }
    {
        FParamBlock Call(Get);
        Call.SetObject(TEXT("Actor"), Subject);
        Library->ProcessEvent(Get, Call.Memory.GetData());
        TestTrue(FString::Printf(TEXT("Get RS Name through reflection: the name, from an RS_Name (got '%s')"), *Call.GetString(TEXT("ReturnValue"))),
            Call.GetBool(TEXT("bHasRsName")) && Call.GetString(TEXT("ReturnValue")).Equals(TEXT("Probe_2"), ESearchCase::CaseSensitive));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSetStampsTest,
    "RealisticSensors.ActorNames.SetRsName.StampsAndRebuilds", TestFlags)

bool FRSActorNamesSetStampsTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    AActor* Many = SpawnActor(Lv.World, TEXT("Z_Many"), TEXT("Many"),
        { TEXT("Keep1"), TEXT("RS_Name=Old"), TEXT("RS_Seg=7"), TEXT("rs_name:Older"), TEXT("RS_Name"), TEXT("Keep2") });
    AActor* Bare = SpawnActor(Lv.World, TEXT("Z_Bare"), TEXT("Bare"));

    Lv.World->GetPackage()->SetDirtyFlag(false);
    FString Error = TEXT("<untouched>");
    TestTrue(TEXT("it succeeds"), SetName(Many, TEXT("Fresh"), Error));
    TestEqual(TEXT("...with no error"), Error, FString());
    TestEqualSensitive(TEXT("every RS_Name tag replaced by one; the rest in order"), TagsOf(Many), FString(TEXT("Keep1|RS_Seg=7|Keep2|RS_Name:Fresh")));
    TestEqualSensitive(TEXT("it is the name every output uses"), FRsNameRegistry::NameForLookup(Many), FString(TEXT("Fresh")));
    TestTrue(TEXT("in an editor level the package is dirty: the next save keeps the tag"), Lv.World->GetPackage()->IsDirty());

    TestTrue(TEXT("an untagged actor"), SetName(Bare, TEXT("Named"), Error));
    TestEqualSensitive(TEXT("...gets its tag"), TagsOf(Bare), FString(TEXT("RS_Name:Named")));
    // Again, and to another name: still one tag. A change of case is a change.
    TestTrue(TEXT("renamed"), SetName(Bare, TEXT("Renamed"), Error));
    TestEqualSensitive(TEXT("...one tag, the new one"), TagsOf(Bare), FString(TEXT("RS_Name:Renamed")));
    TestTrue(TEXT("renamed by case"), SetName(Bare, TEXT("renamed"), Error));
    TestEqualSensitive(TEXT("...one tag, in the new case"), TagsOf(Bare), FString(TEXT("RS_Name:renamed")));

    // Already exactly so: nothing changes and nothing is dirtied.
    Lv.World->GetPackage()->SetDirtyFlag(false);
    TestTrue(TEXT("the name it already carries, exactly: success"), SetName(Bare, TEXT("renamed"), Error) && Error.IsEmpty());
    TestEqualSensitive(TEXT("...its tags as they were"), TagsOf(Bare), FString(TEXT("RS_Name:renamed")));
    TestFalse(TEXT("...and the package is not dirtied"), Lv.World->GetPackage()->IsDirty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSetAfterSpawnTest,
    "RealisticSensors.ActorNames.SetRsName.SetAfterSpawnIsTheSessionsName", TestFlags)

bool FRSActorNamesSetAfterSpawnTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    AActor* First = SpawnActor(Lv.World, TEXT("Y_First"), TEXT("First"), { TEXT("RS_Track"), TEXT("RS_Name=Unit") });
    FLineCapture Shared({ SharedNameText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_AfterSpawn")));
    TestEqual(TEXT("precondition: one tracked actor"), WS->GetTrackedActorCount(), 1);

    // What a spawner does: a copy of a Blueprint whose class defaults carry RS_Name=Unit, renamed
    // right after the spawn. It hosts no sensor, and the recorder has not read its tags yet.
    AActor* Second = SpawnActor(Lv.World, TEXT("Y_Second"), TEXT("Second"), { TEXT("RS_Track"), TEXT("RS_Name=Unit") });
    if (!TestTrue(TEXT("precondition: it has begun play, and is not tracked yet"), Second->HasActorBegunPlay() && WS->GetTrackedActorCount() == 1)) { return false; }
    FString Error;
    TestTrue(FString::Printf(TEXT("named right after its spawn (error: %s)"), *Error), SetName(Second, TEXT("Unit2"), Error));
    // The recorder is told AT ONCE, as after set_actor_tags: it tracks the actor, under the new name.
    TestEqual(TEXT("the recorder was told: it tracks the actor now, not a tick later"), WS->GetTrackedActorCount(), 2);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);

    TestEqual(TEXT("both are tracked, once each"), WS->GetTrackedActorCount(), 2);
    TestEqual(FString::Printf(TEXT("the shared-name report saw the new name: nothing shared (got: %s)"), *FString::Join(Shared.Lines, TEXT(" | "))),
        Shared.Lines.Num(), 0);
    TestEqual(TEXT("...and nothing reported shared"), CountOf(SessionReportOf(WS), TEXT("shared_count")), 0);

    int64 Frame = 0;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString CaptureError;
    if (TestTrue(TEXT("a capture ran and its files are on disk"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, CaptureError) && bFlushed))
    {
        const TArray<FString> Names = TrackedNamesOfFrame0(TEXT("ActorNames_AfterSpawn"));
        TestTrue(FString::Printf(TEXT("TrackedActors writes the new name (got: %s)"), *FString::Join(Names, TEXT(", "))),
            Names == TArray<FString>({ TEXT("Unit"), TEXT("Unit2") }));
    }

    // From here its records are under that name: another one is refused.
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    TestFalse(TEXT("now the name is in the files: a new one is refused"), SetName(Second, TEXT("Unit3"), Error));
    TestEqualSensitive(TEXT("...and the actor keeps it"), FRsNameRegistry::NameForLookup(Second), FString(TEXT("Unit2")));
    TestEqualSensitive(TEXT("the first is untouched"), FRsNameRegistry::NameForLookup(First), FString(TEXT("Unit")));

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_AfterSpawn"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSensorHostTest,
    "RealisticSensors.ActorNames.SetRsName.SensorHostIsNamedBeforeItBeginsPlay", TestFlags)

bool FRSActorNamesSensorHostTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_SensorHost")));
    FString Error;

    // DEFERRED: the actor exists and has not begun play — its sensor has not registered. Named
    // here, the name is the one its sensor's folder gets.
    ATestSensorHost* Deferred = Lv.World->SpawnActorDeferred<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the deferred spawn gave an actor"), Deferred)) { return false; }
    TestTrue(TEXT("precondition: not begun play, sensor not initialized"), !Deferred->HasActorBegunPlay() && !Deferred->Cam->IsInitialized());
    TestTrue(FString::Printf(TEXT("named before FinishSpawning (error: %s)"), *Error), SetName(Deferred, TEXT("Rover"), Error));
    Deferred->FinishSpawning(FTransform::Identity);
    TestTrue(TEXT("its sensor joined the running session as it began play"), Deferred->HasActorBegunPlay() && Deferred->Cam->IsInitialized());
    TestTrue(FString::Printf(TEXT("...into the folder of the NEW name (it is: %s)"), *Deferred->Cam->GetExportBasePath()),
        Deferred->Cam->GetExportBasePath().EndsWith(TEXT("Rover/Cam"), ESearchCase::CaseSensitive));

    // An ORDINARY spawn: the sensor registered, and got its folder, in its own BeginPlay — before
    // SpawnActor returned. Too late for a new name: refused, nothing changes.
    ATestSensorHost* Ordinary = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the ordinary spawn gave an actor"), Ordinary)) { return false; }
    if (!TestTrue(TEXT("precondition: its sensor is initialized by the time SpawnActor returns"), Ordinary->HasActorBegunPlay() && Ordinary->Cam->IsInitialized())) { return false; }
    const FString OrdinaryFolder = Ordinary->Cam->GetExportBasePath();
    TestTrue(FString::Printf(TEXT("precondition: its folder is under its FName (it is: %s)"), *OrdinaryFolder),
        OrdinaryFolder.EndsWith(Ordinary->GetName() / TEXT("Cam"), ESearchCase::CaseSensitive));
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 2);
    TestFalse(TEXT("named after an ordinary spawn: refused"), SetName(Ordinary, TEXT("Rover2"), Error));
    // (A running session has written a World sensor's host from the moment the sensor joined: the
    // name is locked.)
    TestTrue(FString::Printf(TEXT("...and it says why and what to do (it says: %s)"), *Error),
        Error.Contains(FString::Printf(TEXT("already writes actor '%s''s records under '%s'"), *Ordinary->GetName(), *Ordinary->GetName()))
        && Error.Contains(TEXT("before the plugin reads it")));
    TestEqual(TEXT("...its tags untouched"), TagsOf(Ordinary), FString(TEXT("")));
    TestEqualSensitive(TEXT("...its folder as it was"), Ordinary->Cam->GetExportBasePath(), OrdinaryFolder);

    // A CONTROLLER's host, its controller capturing: its controller's session has written the host
    // (the ledger of names), so its name is locked as the world recorder's host's is.
    AActor* Rig = SpawnActor(Lv.World, TEXT("W_Rig"), TEXT("Rig"));
    USensorController* Controller = NewObject<USensorController>(Rig);
    Controller->OutputPath = FString(TEXT("RealisticSensorsTests")) / TEXT("ActorNames_SensorHostCtrl");
    Controller->Sinks = { FName(RS::FileSinkName) };
    Controller->bAutoStart = false;   // started below, once its sensor is there
    Rig->AddInstanceComponent(Controller);
    Controller->RegisterComponent();
    UTestSensor* Cam = NewObject<UTestSensor>(Rig, FName(TEXT("Cam")));
    Cam->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Cam->GetCommonSettings().bExportConfigMetadata = false;
    Rig->AddInstanceComponent(Cam);
    Cam->RegisterComponent();   // its BeginPlay registers it with the controller on its actor
    Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the controller's sensor is initialized, and a running session holds its host"),
            Cam->IsInitialized() && WS->GetNameLedger().IsHeldByRunningSession(Rig)))
    {
        return false;
    }
    const FString RigFolder = Cam->GetExportBasePath();
    TestFalse(TEXT("a controller's host mid-session: refused"), SetName(Rig, TEXT("Rig2"), Error));
    TestTrue(FString::Printf(TEXT("...because its controller's session holds the name, and it says who and as which writer (it says: %s)"), *Error),
        Error.Contains(FString::Printf(TEXT("SensorController on %s"), *Rig->GetName()))
        && Error.Contains(TEXT("sensor_host")));
    TestEqual(TEXT("...its tags untouched"), TagsOf(Rig), FString(TEXT("")));
    TestEqualSensitive(TEXT("...its folder as it was"), Cam->GetExportBasePath(), RigFolder);
    Controller->StopCapturing();

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_SensorHost"));
    DeleteSession(TEXT("ActorNames_SensorHostCtrl"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSetTakenSpellingTest,
    "RealisticSensors.ActorNames.SetRsName.TakenNameIsRefusedInEitherSpelling", TestFlags)

bool FRSActorNamesSetTakenSpellingTest::RunTest(const FString& Parameters)
{
    FEditorLevel Lv;
    // An actor and two copies of it, each carrying the original's name — one in the written
    // spelling, one in the other.
    AActor* Original   = SpawnActor(Lv.World, TEXT("D_Original"),   TEXT("Unit"), { TEXT("RS_Name:Unit") });
    AActor* CopyColon  = SpawnActor(Lv.World, TEXT("D_CopyColon"),  TEXT("Unit"), { TEXT("RS_Name:Unit") });
    AActor* CopyEquals = SpawnActor(Lv.World, TEXT("D_CopyEquals"), TEXT("Unit"), { TEXT("RS_Name=Unit") });

    // "Is the name unique?" does not depend on how the actor's own tag is spelled: both copies
    // are told the name is taken.
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 2);
    FString Error;
    TestFalse(TEXT("a copy that carries `RS_Name:Unit` already: refused"), SetName(CopyColon, TEXT("Unit"), Error));
    TestTrue(FString::Printf(TEXT("...because the name is another actor's (it says: %s)"), *Error), Error.Contains(TEXT("is already the name actor")));
    TestFalse(TEXT("a copy that carries `RS_Name=Unit`: refused"), SetName(CopyEquals, TEXT("Unit"), Error));
    TestTrue(FString::Printf(TEXT("...for the same reason (it says: %s)"), *Error), Error.Contains(TEXT("is already the name actor")));
    TestEqualSensitive(TEXT("the tags are untouched"), TagsOf(CopyColon) + TEXT(" / ") + TagsOf(CopyEquals), FString(TEXT("RS_Name:Unit / RS_Name=Unit")));

    // Given a name of its own, a copy takes it; the original then carries a name nobody shares,
    // and setting it again is the no-op it should be.
    TestTrue(TEXT("a copy takes a name of its own"), SetName(CopyColon, TEXT("Unit2"), Error) && SetName(CopyEquals, TEXT("Unit3"), Error));
    Lv.World->GetPackage()->SetDirtyFlag(false);
    TestTrue(TEXT("the name the original already carries, and nobody shares: success"), SetName(Original, TEXT("Unit"), Error) && Error.IsEmpty());
    TestFalse(TEXT("...and nothing is dirtied"), Lv.World->GetPackage()->IsDirty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSetReadBeforePlayTest,
    "RealisticSensors.ActorNames.SetRsName.ReadByTheSessionBeforeItBeganPlay", TestFlags)

bool FRSActorNamesSetReadBeforePlayTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 3);
    FString Error;

    // (a) A session that started before a placed actor's turn to begin play — what a recorder
    // placed in the level does from its own BeginPlay: the session has DISCOVERED the actor, and
    // its records are under the name it has.
    AActor* Placed = SpawnActor(Lv.World, TEXT("A_Placed"), TEXT("Placed"), { TEXT("RS_Track"), TEXT("RS_Name:Alpha") });
    Lv.InitializeForPlay();
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("ActorNames_ReadBeforePlay")));
    if (!TestTrue(TEXT("precondition: the actor has NOT begun play, and the session tracks it"),
            !Placed->HasActorBegunPlay() && !Placed->IsActorBeginningPlay() && WS->GetTrackedActorCount() == 1))
    {
        return false;
    }
    TestFalse(TEXT("a placed actor a running session already discovered: refused"), SetName(Placed, TEXT("Beta"), Error));
    TestTrue(FString::Printf(TEXT("...because its records are under its name (it says: %s)"), *Error), Error.Contains(TEXT("under 'Alpha'")));
    TestEqualSensitive(TEXT("...its tags untouched"), TagsOf(Placed), FString(TEXT("RS_Track|RS_Name:Alpha")));

    WS->StopRecording();
    Lv.BeginPlay();

    // (b) A deferred spawn HELD while a session starts: the actor is in the level, the session's
    // discovery walks the level, and FinishSpawning has not run.
    AActor* HeldOverStart = Lv.World->SpawnActorDeferred<AActor>(AActor::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the deferred spawn gave an actor"), HeldOverStart)) { return false; }
    HeldOverStart->Tags.Add(FName(TEXT("RS_Track")));
    TestTrue(TEXT("a session started"), StartManual(WS, TEXT("ActorNames_ReadBeforePlay")));
    if (!TestTrue(TEXT("precondition: it has not begun play, and the session discovered it"),
            !HeldOverStart->HasActorBegunPlay() && WS->GetTrackedActorCount() == 2))
    {
        return false;
    }
    TestFalse(TEXT("a deferred spawn the session discovered: refused"), SetName(HeldOverStart, TEXT("Late"), Error));
    TestTrue(FString::Printf(TEXT("...because its records are under its name (it says: %s)"), *Error),
        Error.Contains(FString::Printf(TEXT("under '%s'"), *HeldOverStart->GetName())));
    TestEqualSensitive(TEXT("...its tags untouched"), TagsOf(HeldOverStart), FString(TEXT("RS_Track")));
    HeldOverStart->FinishSpawning(FTransform::Identity);

    // (c) A deferred spawn held across a TICK. At the engine's default the recorder is not told
    // of the actor before FinishSpawning (UWorld::OnActorSpawned waits for it), so the tick has
    // read nothing: the name is still free to set.
    IConsoleVariable* DelaySpawned = IConsoleManager::Get().FindConsoleVariable(TEXT("s.DelayOnActorSpawnedUntilFinishedSpawning"));
    if (!TestTrue(TEXT("precondition: the engine has the variable, at its default"), DelaySpawned && DelaySpawned->GetBool())) { return false; }
    AActor* HeldOverTick = Lv.World->SpawnActorDeferred<AActor>(AActor::StaticClass(), FTransform::Identity);
    HeldOverTick->Tags.Add(FName(TEXT("RS_Track")));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestEqual(TEXT("default: a deferred spawn held across a tick is not tracked by it"), WS->GetTrackedActorCount(), 2);
    TestTrue(FString::Printf(TEXT("...so it can still be named (error: %s)"), *Error), SetName(HeldOverTick, TEXT("Tick1"), Error));
    HeldOverTick->FinishSpawning(FTransform::Identity);
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    TestTrue(TEXT("...and is tracked, once it finished spawning, under that name"),
        WS->GetTrackedActorCount() == 3 && HeldUnderAnother(WS, HeldOverTick, TEXT("Other")) && !HeldUnderAnother(WS, HeldOverTick, TEXT("Tick1")));

    // ...and with the variable OFF (the engine's behaviour before UE 5.6) the recorder is told at
    // the spawn, reads the actor at the next tick, and the name is the session's from then.
    DelaySpawned->Set(false, ECVF_SetByCode);
    AActor* HeldOverTickOld = Lv.World->SpawnActorDeferred<AActor>(AActor::StaticClass(), FTransform::Identity);
    HeldOverTickOld->Tags.Add(FName(TEXT("RS_Track")));
    RealisticSensorsTests::TickWorld(Lv.World, 0.1f);
    const bool bTrackedByTheTick = WS->GetTrackedActorCount() == 4 && !HeldOverTickOld->HasActorBegunPlay();
    const bool bRefused = !SetName(HeldOverTickOld, TEXT("Tick2"), Error);
    DelaySpawned->Set(true, ECVF_SetByCode);
    TestTrue(TEXT("precondition: with the variable off, the tick tracked an actor that has not begun play"), bTrackedByTheTick);
    TestTrue(FString::Printf(TEXT("...and it is refused (it says: %s)"), *Error),
        bRefused && Error.Contains(FString::Printf(TEXT("under '%s'"), *HeldOverTickOld->GetName())));
    TestEqualSensitive(TEXT("...its tags untouched"), TagsOf(HeldOverTickOld), FString(TEXT("RS_Track")));
    HeldOverTickOld->FinishSpawning(FTransform::Identity);

    WS->StopRecording();
    DeleteSession(TEXT("ActorNames_ReadBeforePlay"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesSensorHostBetweenTest,
    "RealisticSensors.ActorNames.SetRsName.SensorHostBetweenSessionsAndRespelled", TestFlags)

bool FRSActorNamesSensorHostBetweenTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    FString Error;

    // A host of a World sensor, recorded once under its FName.
    ATestSensorHost* Host = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the host spawned"), Host)) { return false; }
    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("ActorNames_Between1")));
    TestTrue(FString::Printf(TEXT("precondition: session 1 records it under its FName (%s)"), *Host->Cam->GetExportBasePath()),
        Host->Cam->IsInitialized() && Host->Cam->GetExportBasePath().EndsWith(Host->GetName() / TEXT("Cam"), ESearchCase::CaseSensitive));
    WS->StopRecording();

    // BETWEEN sessions the sensor stays initialized, and its folder is given again at the next
    // start, from the name the host has then: the rename is safe, and it is the remedy the
    // shared-name Error gives.
    if (!TestTrue(TEXT("precondition: the sensor is still initialized, and no session runs"), Host->Cam->IsInitialized() && !WS->IsRecording())) { return false; }
    TestTrue(FString::Printf(TEXT("renamed between two sessions (error: %s)"), *Error), SetName(Host, TEXT("Rover"), Error));
    TestTrue(TEXT("session 2 started"), StartManual(WS, TEXT("ActorNames_Between2")));
    TestTrue(FString::Printf(TEXT("session 2's folder is the NEW name (it is: %s)"), *Host->Cam->GetExportBasePath()),
        Host->Cam->GetExportBasePath().EndsWith(TEXT("ActorNames_Between2/Rover/Cam"), ESearchCase::CaseSensitive));
    WS->StopRecording();

    // Its OWN name in the other tag spelling, while a session records it: a respelling, not a
    // rename — accepted, and the tag is the one spelling.
    Host->Tags.Empty();
    Host->Tags.Add(FName(TEXT("RS_Name=Rover")));
    TestTrue(TEXT("session 3 started"), StartManual(WS, TEXT("ActorNames_Between3")));
    const FString Folder3 = Host->Cam->GetExportBasePath();
    TestTrue(FString::Printf(TEXT("its own name, respelled, mid-session (error: %s)"), *Error), SetName(Host, TEXT("Rover"), Error));
    TestEqualSensitive(TEXT("...leaves ONE tag, in the written spelling"), TagsOf(Host), FString(TEXT("RS_Name:Rover")));
    TestEqualSensitive(TEXT("...and the folder where it was"), Host->Cam->GetExportBasePath(), Folder3);
    // A real rename there is still refused.
    TestFalse(TEXT("another name mid-session: refused"), SetName(Host, TEXT("Rover2"), Error));
    TestEqualSensitive(TEXT("...its tags untouched"), TagsOf(Host), FString(TEXT("RS_Name:Rover")));
    WS->StopRecording();

    // A MANUAL sensor that is initialized: no session holds it, so its host's name is not locked
    // (S9 of the name registry) — each of its records reads the name its host has then.
    AActor* Bench = SpawnActor(Lv.World, TEXT("W_Bench"), TEXT("Bench"));
    UTestSensor* Probe = NewObject<UTestSensor>(Bench, FName(TEXT("Probe")));
    Probe->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Probe->GetCommonSettings().bExportConfigMetadata = false;
    Probe->GetCommonSettings().OutputPath = FString(TEXT("RealisticSensorsTests")) / TEXT("ActorNames_BetweenManual");
    Bench->AddInstanceComponent(Probe);
    Probe->RegisterComponent();
    ISensorInterface* ProbeLife = Probe;
    TestTrue(TEXT("a Manual sensor that is not initialized: its host can be named"), SetName(Bench, TEXT("Bench1"), Error));
    ProbeLife->InitializeSensor();
    if (!TestTrue(TEXT("precondition: the Manual sensor is initialized"), Probe->IsInitialized())) { return false; }
    TestTrue(FString::Printf(TEXT("a Manual initialized sensor's host: renamed (error: %s)"), *Error), SetName(Bench, TEXT("Bench2"), Error));
    TestEqualSensitive(TEXT("...and its tag says the new name"), TagsOf(Bench), FString(TEXT("RS_Name:Bench2")));
    ProbeLife->ShutdownSensor();

    for (const TCHAR* Session : { TEXT("ActorNames_Between1"), TEXT("ActorNames_Between2"), TEXT("ActorNames_Between3"), TEXT("ActorNames_BetweenManual") })
    {
        DeleteSession(Session);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorNamesThermalRenameTest,
    "RealisticSensors.ActorNames.SetRsName.ThermalLevelDoesNotFollowARename", TestFlags)

bool FRSActorNamesThermalRenameTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    UThermalWorldSubsystem* Thermal = Lv.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Thermal) { AddError(TEXT("UThermalWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();

    // A thermal sensor in Material mode, and an actor a tag gives its own level.
    AActor* Host = SpawnActor(Lv.World, TEXT("L_Host"), TEXT("Host"));
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Host);
    Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Host->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("the thermal sensor has no ThermalPassMaterial: the binding path cannot run, so this test proves nothing"));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    AStaticMeshActor* Kiln = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("L_Kiln"), TEXT("Kiln"),
        { TEXT("RS_Thermal=eps=0.5,alpha=0.6"), TEXT("RS_Name:Kiln") });
    Sensor->RescanActor(Kiln);

    FThermalLevelKey OldKey;
    OldKey.Scope = EThermalLevelScope::ActorOverride;
    OldKey.Name = FName(TEXT("Kiln"));
    FThermalLevelKey NewKey = OldKey;
    NewKey.Name = FName(TEXT("Furnace"));
    if (!TestTrue(TEXT("precondition: the actor has a thermal level under its name, and none under the new one"),
            Thermal->GetLevel(OldKey) != nullptr && Thermal->GetLevel(NewKey) == nullptr && Kiln->HasActorBegunPlay()))
    {
        return false;
    }
    // Declared state on it: a pin. It is what a rename must not strand.
    Thermal->PinLevel(OldKey, 90.0f);
    const FString Before = TagsOf(Kiln);

    // Set RS Name: refused, because of that level.
    AddExpectedErrorPlain(SetRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    FString Error;
    TestFalse(TEXT("an actor that has a thermal level under its name: the rename is refused"), SetName(Kiln, TEXT("Furnace"), Error));
    TestTrue(FString::Printf(TEXT("...and it says why (it says: %s)"), *Error), Error.Contains(TEXT("thermal level")) && Error.Contains(TEXT("'Kiln'")));
    TestEqualSensitive(TEXT("...its tags untouched"), TagsOf(Kiln), Before);
    TestTrue(TEXT("...and no level was made under the new name"), Thermal->GetLevel(NewKey) == nullptr);
    // A change of case is the same thermal key (keys are FNames): not this refusal's business.
    TestTrue(FString::Printf(TEXT("a change of case is the same key: allowed (error: %s)"), *Error), SetName(Kiln, TEXT("kiln"), Error));
    TestTrue(TEXT("...the level is where it was, still pinned"),
        Thermal->GetLevel(OldKey) != nullptr && Thermal->GetLevel(OldKey)->bPinned);

    // WHY it is refused — the fact, pinned: retag the actor the way the set_actor_tags RPC does
    // (rewrite the tags, then the sensor's RescanActor, which NotifyActorMutated dispatches). The
    // level does NOT follow: a NEW level starts under the new key, without the pin, and the old
    // one stays registered, pinned, under a name no actor has.
    Kiln->Tags.RemoveAll([](const FName& Tag) { return Tag.ToString().StartsWith(TEXT("RS_Name")); });
    Kiln->Tags.Add(FName(TEXT("RS_Name:Furnace")));
    Sensor->RescanActor(Kiln);
    const FThermalLevel* NewLevel = Thermal->GetLevel(NewKey);
    const FThermalLevel* OldLevel = Thermal->GetLevel(OldKey);
    TestTrue(TEXT("after a retag: a new level under the new key, not pinned"), NewLevel && !NewLevel->bPinned);
    TestTrue(TEXT("after a retag: the old level is still registered under the old key, still pinned"),
        OldLevel && OldLevel->bPinned && FMath::IsNearlyEqual(OldLevel->PinnedT_C, 90.0f));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
