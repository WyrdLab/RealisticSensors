// SensorStartRecordingBlueprintTests.cpp — the placed blueprint's own recording asks for a fresh start.
//
// BP_SensorWorldSubsystem is the blueprint a map places to record by itself (its default session name is
// SensorSystem). A start into a session folder that already holds a frame file is refused unless it asks for fresh
// (USensorWorldSubsystem::StartRecordingSession), so the map's own recording asks for fresh: it replaces its folder
// at every start, and the path stays where every reader looks for it. The C++ default of bFresh stays false on
// purpose: a used folder is replaced only when the caller asks. This test reads the saved asset and fails if its call
// of StartRecording stops asking. RS ADR-0054 decisions 2 and 11.
//
//   PlacedBlueprintAsksForFresh   the blueprint loads without an error; it calls USensorWorldSubsystem's
//                                 StartRecording exactly once, wired into the execution (its exec input is linked);
//                                 its bFresh pin's default is true and nothing is linked to it.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.StartRecording.PlacedBlueprintAsksForFresh; Quit"

#include "Misc/AutomationTest.h"
#include "Control/SensorWorldSubsystem.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "K2Node_CallFunction.h"
#include "UObject/Class.h"
#include "Kismet2/BlueprintEditorUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPlacedBlueprintAsksForFreshTest,
    "RealisticSensors.Api.StartRecording.PlacedBlueprintAsksForFresh",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSPlacedBlueprintAsksForFreshTest::RunTest(const FString& Parameters)
{
    const UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr,
        TEXT("/RealisticSensors/Blueprints/BP_SensorWorldSubsystem.BP_SensorWorldSubsystem"));
    if (!TestNotNull(TEXT("the placed blueprint BP_SensorWorldSubsystem loads"), Blueprint))
    {
        return false;
    }
    // Fails when the editor's compile at load found an error (a broken graph would not run the call below at all).
    TestNotEqual(TEXT("...and its compile at load found no error"), static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_Error));

    // The call of USensorWorldSubsystem's StartRecording, by the function the node targets (not by name alone).
    const UFunction* StartRecording = USensorWorldSubsystem::StaticClass()->FindFunctionByName(
        GET_FUNCTION_NAME_CHECKED(USensorWorldSubsystem, StartRecording));
    TArray<UK2Node_CallFunction*> Calls;
    FBlueprintEditorUtils::GetAllNodesOfClass(Blueprint, Calls);
    TArray<const UK2Node_CallFunction*> Starts;
    for (const UK2Node_CallFunction* Call : Calls)
    {
        if (StartRecording && Call->GetTargetFunction() == StartRecording)
        {
            Starts.Add(Call);
        }
    }
    if (!TestEqual(TEXT("the blueprint calls USensorWorldSubsystem::StartRecording exactly once"), Starts.Num(), 1))
    {
        return false;
    }
    // Fails when the node is left in the graph but unhooked from BeginPlay's chain: then it never runs, whatever bFresh says.
    const UEdGraphPin* Exec = Starts[0]->GetExecPin();
    TestTrue(TEXT("...wired into the execution: its exec input is linked"), Exec && Exec->LinkedTo.Num() > 0);

    // A node saved before bFresh existed is given the pin, at the C++ default (false), when the editor loads it: a
    // missing pin here means the function lost its parameter.
    const UEdGraphPin* Fresh = Starts[0]->FindPin(TEXT("bFresh"), EGPD_Input);
    if (!TestNotNull(TEXT("its call of StartRecording has a bFresh pin"), Fresh))
    {
        return false;
    }
    TestEqual(TEXT("...whose default is true: the map's own recording replaces its folder at every start"),
              Fresh->DefaultValue, FString(TEXT("true")));
    TestEqual(TEXT("...and nothing is linked to it (a link would decide instead of the default)"), Fresh->LinkedTo.Num(), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
