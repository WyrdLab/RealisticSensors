// CameraSensorFirstFrameShadersTests.cpp — the engine's shaders are complete before a recording's first frame, for
// the sensors that cut the camera on every render (segmentation, thermal): RS ADR-0053.
//
// PURPOSE
// The editor builds a material's shaders the first time something draws with it, and until they arrive draws the
// mesh with the engine's default material (opaque, no cut-outs, no wind). A segmentation or thermal sensor's first
// frame was that first use: unlabelled cut-out meshes were drawn solid and hid labelled ones behind them, and the
// picture looked like data. The sensor now asks the engine for every missing shader of the world at its start (the
// early ask, no wait), and at a recording's first frame repeats "ask, wait" until an ask finds nothing (at most
// RS::FirstFrameShaders::MaxRounds); with the world's switch bWaitForShadersAtRecordingStart off it asks once and
// warns when jobs remain to be built after the ask.
//
// UNDER -nullrhi (the fast lane): the rounds with fake engine calls, and where a sensor makes them.
//   FirstFrameShaders.Rounds.NothingMissing         one ask, no wait, no line
//   FirstFrameShaders.Rounds.WorkOnce               ask, wait, ask; a line before the wait and one after the rounds
//   FirstFrameShaders.Rounds.WorkOnEveryAsk         four rounds of ask and wait, then the Warning, naming what the
//                                                   last ask found incomplete
//   FirstFrameShaders.Rounds.WaitsForEarlierWork    work an earlier ask left outstanding is waited for, although
//                                                   this ask added none
//   FirstFrameShaders.Rounds.MapBeingBuiltIsWork    the ask's own walk found shader maps being built, the manager
//                                                   shows nothing: waited for; the line after the rounds gives the count
//   FirstFrameShaders.Rounds.MapNothingBuildsIsNoWork  every ask finds a map nothing builds: no wait, no extra round;
//                                                   one Warning names it
//   FirstFrameShaders.Rounds.MixOfMapsBeingBuiltAndNot  one round for the maps being built; the one Warning for the
//                                                   map nothing builds, from the last ask
//   FirstFrameShaders.Rounds.WaitOffWithWork        one ask that leaves jobs to build: no wait, the Warning naming
//                                                   the frame
//   FirstFrameShaders.Rounds.WaitOffWarnsOfMapsBeingBuiltByName  the ask's walk found maps being built, no job
//                                                   counted: the Warning, naming eight materials and counting the rest
//   FirstFrameShaders.Rounds.WaitOffMapNothingBuildsIsNotStillBeingBuilt  wait off, a map nothing builds: not the
//                                                   "still being built" Warning, its own
//   FirstFrameShaders.WalkTakesWhatTheWorldDraws    the materials the ask's walk looks at: this world's registered,
//                                                   rendered primitives' only, each once; an instance resolves to its
//                                                   parent's map (that part with a real RHI only)
//   FirstFrameShaders.Rounds.WaitOffNothing         one ask; the line that says the wait is off, and no other
//   FirstFrameShaders.Rounds.WaitOffWarnsOfEarlierWorkStillToBuild  jobs still to build after the ask, none of them
//                                                   added by it (an earlier ask's): the Warning
//   FirstFrameShaders.Rounds.WaitOffQuietWhenNothingRemainsToBuild  shader maps built and not yet applied (has jobs,
//                                                   0 remaining): no Warning
//   FirstFrameShaders.EarlyAskOnlyForASensorThatCuts  one ask at init for a sensor that cuts, none for one that does not
//   FirstFrameShaders.OncePerRecording              the rounds at each recording's first capture, never at a later one
//   FirstFrameShaders.AgainForASensorThatJoinsARunningRecording  an initialized sensor that joins a running recording
//                                                   (no first-capture flush): the rounds at its first capture, once
//   FirstFrameShaders.NeverForASensorThatDoesNotCut no call at init or at any capture
//   FirstFrameShaders.SensorReadsTheWorldSwitch     the world's bWaitForShadersAtRecordingStart decides: off, an ask
//                                                   and no wait at the first capture; on, the wait
//
// RENDERED, a real GPU (under -nullrhi each says NOT RUN and passes):
//   FirstFrameShaders.CutOutPlateShowsTheLabelBehindIt
//       THE SCENE (the host and its segmentation sensor at the origin looking along +X, 128 x 128, FOV 90, one draw):
//       Target, class 10: the engine's cube scaled (1, 2, 2), centre 600 cm out: its face at 550 cm, 2 m square.
//       CutOut, UNLABELLED: the engine's cube flattened to a 2 cm thick, 50 cm square plate, centre 300 cm out, with a
//       material made at run time: masked, opacity mask a constant 0, so every pixel of it is cut out. Drawn with its
//       own shaders it is invisible; drawn with the default material it is an opaque plate in front of Target. Both
//       are in the world before the sensor is initialized. By the geometry the plate covers 64 +- 5.3 px around the
//       image centre, Target 64 +- 11.6 px.
//       Frame 0, the sensor's first capture: Target's class at four control pixels beside the plate, and at the 4 x 4
//       pixels behind it. Seen red (0 of 16) with the rounds' body disabled, 2026-11-24.
//   FirstFrameShaders.DynamicInstancePlateShowsTheLabelBehindIt
//   FirstFrameShaders.ConstantInstancePlateShowsTheLabelBehindIt
//       The same, with the plate carrying an INSTANCE of the run-time material (a dynamic one; a constant one without
//       static parameters), so the material itself is on no primitive: the engine's own ask skips such an instance
//       (its IsComplete() looks at no parent; RS ADR-0053, decision 9). Seen red on 2026-11-24, 0 of 16 each, with the
//       ask the engine's call alone (RS 555c3730); green with the ask's own walk.
//   FirstFrameShaders.WaitOffWarnsAndTheFirstFrameIsNotData
//       The same scene with the world's bWaitForShadersAtRecordingStart false: the Warning is logged, and frame 0's
//       16 pixels behind the plate are NOT Target's class (the plate drawn with the default material).
//
// HOW TO RUN the rendered tests — a REAL RHI only, a fresh process each (they were only ever run that way: a shader
// built by an earlier test of the same process may already be there). From WSL, against the testbed (<testbed> its
// checkout):
//   "/mnt/c/Program Files/Epic Games/UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" \
//     '<testbed>\RealisticSensorsTestbed.uproject' \
//     -unattended -RenderOffScreen -NoSplash -NoLiveCoding -NoTextureStreaming \
//     '-ExecCmds=Automation RunTests RealisticSensors.CameraSensor.FirstFrameShaders.CutOutPlateShowsTheLabelBehindIt;Quit' \
//     '-TestExit=Automation Test Queue Empty' -log=first_frame_shaders.log
// and the same with ...FirstFrameShaders.WaitOffWarnsAndTheFirstFrameIsNotData,
// ...FirstFrameShaders.DynamicInstancePlateShowsTheLabelBehindIt and ...ConstantInstancePlateShowsTheLabelBehindIt.

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "../TestSinkFakes.h"
#include "CameraSensors/FirstFrameShaders.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorOutput.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/App.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FFakeShaderEngine;
    using RealisticSensorsTests::FTextCapture;

    /** Text in every line the step logs, and in no other line of RS's. */
    const TCHAR* const AnyStepLine = TEXT("this recording's first frame");
    const TCHAR* const BeforeWaitLine = TEXT("the game thread now waits for the engine to build shaders");
    const TCHAR* const AfterRoundsLine = TEXT("shaders built before this recording's first frame");
    const TCHAR* const RanOutWarning = TEXT("the engine still found shaders to build after 4 rounds");
    const TCHAR* const WaitOffWarning = TEXT("with the wait switched off");
    const TCHAR* const SwitchOffLine = TEXT("is switched off (bWaitForShadersAtRecordingStart=False");

    /** Runs the step at frame 0 on Engine's fakes, counting the step's lines. */
    struct FRun
    {
        RS::FirstFrameShaders::FOutcome Outcome;
        int32 Lines = 0;
        int32 BeforeWait = 0;
        int32 AfterRounds = 0;
        int32 SwitchOff = 0;
        /** Lines holding RunStep's ExtraText. */
        int32 Extra = 0;
    };

    FRun RunStep(FFakeShaderEngine& Engine, bool bWait, const TCHAR* ExtraText = TEXT("(no extra text asked for)"))
    {
        FTextCapture All(AnyStepLine);
        FTextCapture Before(BeforeWaitLine);
        FTextCapture After(AfterRoundsLine);
        FTextCapture Off(SwitchOffLine);
        FTextCapture ExtraLines(ExtraText);
        FRun Run;
        Run.Outcome = RS::FirstFrameShaders::RunAtRecordingStart(TEXT("FakeSensor"), 0, bWait, /*bInRecording*/ true,
            Engine.Make());
        Run.Lines = All.Num();
        Run.BeforeWait = Before.Num();
        Run.AfterRounds = After.Num();
        Run.SwitchOff = Off.Num();
        Run.Extra = ExtraLines.Num();
        return Run;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersNothingMissingTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.NothingMissing", TestFlags)

bool FRSFirstFrameShadersNothingMissingTest::RunTest(const FString& Parameters)
{
    FFakeShaderEngine Engine;
    const FRun Run = RunStep(Engine, /*bWait*/ true);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("no line at all"), Run.Lines, 0);
    TestEqual(TEXT("with the wait on, no line about the switch"), Run.SwitchOff, 0);
    TestFalse(TEXT("not run out"), Run.Outcome.bRanOut);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWorkOnceTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WorkOnce", TestFlags)

bool FRSFirstFrameShadersWorkOnceTest::RunTest(const FString& Parameters)
{
    FFakeShaderEngine Engine;
    Engine.AskFindsWork = { true };
    const FRun Run = RunStep(Engine, /*bWait*/ true);
    TestEqual(TEXT("ask, wait, ask"), Engine.Calls, FString(TEXT("ask wait ask")));
    TestEqual(TEXT("one line before the wait"), Run.BeforeWait, 1);
    TestEqual(TEXT("one line after the rounds"), Run.AfterRounds, 1);
    TestEqual(TEXT("those two lines and no other"), Run.Lines, 2);
    TestEqual(TEXT("with the wait on, no line about the switch"), Run.SwitchOff, 0);
    TestFalse(TEXT("not run out"), Run.Outcome.bRanOut);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWorkOnEveryAskTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WorkOnEveryAsk", TestFlags)

bool FRSFirstFrameShadersWorkOnEveryAskTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(RanOutWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FFakeShaderEngine Engine;
    Engine.AskFindsWork.Init(true, 10);
    Engine.AskFindsBuilding.Init(1, 10);
    const FRun Run = RunStep(Engine, /*bWait*/ true,
        TEXT("the last ask found 1 material shader map(s) being built (materials: M_Fake_3_0)"));
    TestEqual(TEXT("four rounds of ask and wait, no fifth ask"), Engine.Calls,
        FString(TEXT("ask wait ask wait ask wait ask wait")));
    TestEqual(TEXT("one line before the first wait only"), Run.BeforeWait, 1);
    TestEqual(TEXT("one line after the rounds"), Run.AfterRounds, 1);
    TestEqual(TEXT("those two lines and the Warning"), Run.Lines, 3);
    TestEqual(TEXT("the Warning names the material the last ask found incomplete"), Run.Extra, 1);
    TestTrue(TEXT("run out"), Run.Outcome.bRanOut);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersMapBeingBuiltIsWorkTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.MapBeingBuiltIsWork", TestFlags)

bool FRSFirstFrameShadersMapBeingBuiltIsWorkTest::RunTest(const FString& Parameters)
{
    // The ask's own walk finds two shader maps being built (a material instance's parent, say) and the manager shows
    // nothing yet: that is work, waited for.
    FFakeShaderEngine Engine;
    Engine.AskFindsBuilding = { 2 };
    const FRun Run = RunStep(Engine, /*bWait*/ true, TEXT("2 material shader map(s) being built found by the first ask"));
    TestEqual(TEXT("ask, wait, ask"), Engine.Calls, FString(TEXT("ask wait ask")));
    TestEqual(TEXT("the two Log lines"), Run.Lines, 2);
    TestEqual(TEXT("the line after the rounds gives the first ask's count"), Run.Extra, 1);
    TestEqual(TEXT("the outcome holds the first ask's count"), Run.Outcome.FirstAskMapsBuilding, 2);
    TestFalse(TEXT("not run out"), Run.Outcome.bRanOut);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersMapNothingBuildsIsNoWorkTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.MapNothingBuildsIsNoWork", TestFlags)

bool FRSFirstFrameShadersMapNothingBuildsIsNoWorkTest::RunTest(const FString& Parameters)
{
    // Every ask finds one map nothing is building (a material that does not compile): no wait completes it, so it is
    // no work: no wait, no extra round, no ran-out Warning; one Warning names it.
    AddExpectedMessagePlain(TEXT("1 material shader map(s) have missing shaders and nothing is building them "
        "(materials: M_Broken_0_0)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FFakeShaderEngine Engine;
    Engine.AskFindsNotBuilding.Init(1, 10);
    const FRun Run = RunStep(Engine, /*bWait*/ true);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("its Warning and no other line"), Run.Lines, 1);
    TestTrue(TEXT("warned of the map nothing builds"), Run.Outcome.bWarnedNotBuilding);
    TestFalse(TEXT("not run out"), Run.Outcome.bRanOut);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersMixOfBothKindsTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.MixOfMapsBeingBuiltAndNot", TestFlags)

bool FRSFirstFrameShadersMixOfBothKindsTest::RunTest(const FString& Parameters)
{
    // The first ask finds two maps being built and one nothing builds; the second only the one nothing builds: one
    // round for the two, then the one Warning for the other, named from the last ask.
    AddExpectedMessagePlain(TEXT("1 material shader map(s) have missing shaders and nothing is building them "
        "(materials: M_Broken_1_0)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FFakeShaderEngine Engine;
    Engine.AskFindsBuilding = { 2 };
    Engine.AskFindsNotBuilding = { 1, 1 };
    const FRun Run = RunStep(Engine, /*bWait*/ true, TEXT("2 material shader map(s) being built found by the first ask"));
    TestEqual(TEXT("ask, wait, ask: the map nothing builds adds no round"), Engine.Calls, FString(TEXT("ask wait ask")));
    TestEqual(TEXT("the two Log lines and the one Warning"), Run.Lines, 3);
    TestEqual(TEXT("the line after the rounds counts the maps being built only"), Run.Extra, 1);
    TestTrue(TEXT("warned of the map nothing builds"), Run.Outcome.bWarnedNotBuilding);
    TestFalse(TEXT("not run out"), Run.Outcome.bRanOut);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitsForEarlierWorkTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WaitsForEarlierWork", TestFlags)

bool FRSFirstFrameShadersWaitsForEarlierWorkTest::RunTest(const FString& Parameters)
{
    // The early ask's jobs still compiling (or compiled and not applied) when the first frame comes: this ask adds
    // nothing, and frame 0 must still not be drawn before they land.
    FFakeShaderEngine Engine;
    Engine.Jobs = 3;
    Engine.bHasJobs = true;
    const FRun Run = RunStep(Engine, /*bWait*/ true);
    TestEqual(TEXT("ask, wait, ask"), Engine.Calls, FString(TEXT("ask wait ask")));
    TestEqual(TEXT("the two Log lines"), Run.Lines, 2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitOffWithWorkTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WaitOffWithWork", TestFlags)

bool FRSFirstFrameShadersWaitOffWithWorkTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("this recording's first frame (frame 0) was captured, with the wait switched off"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FFakeShaderEngine Engine;
    Engine.AskFindsWork = { true, true };
    const FRun Run = RunStep(Engine, /*bWait*/ false);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("the switch's line and the Warning, no other line"), Run.Lines, 2);
    TestEqual(TEXT("the line that says the wait is off"), Run.SwitchOff, 1);
    TestTrue(TEXT("warned"), Run.Outcome.bWarnedWaitOff);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitOffNamesMapsBeingBuiltTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WaitOffWarnsOfMapsBeingBuiltByName", TestFlags)

bool FRSFirstFrameShadersWaitOffNamesMapsBeingBuiltTest::RunTest(const FString& Parameters)
{
    // The ask's walk finds ten maps being built and no job is counted yet: still to be built when the frame is drawn,
    // so warned of, naming eight of them and counting the rest.
    AddExpectedMessagePlain(TEXT("the ask found 10 material shader map(s) being built (materials: M_Fake_0_0, M_Fake_0_1, "
        "M_Fake_0_2, M_Fake_0_3, M_Fake_0_4, M_Fake_0_5, M_Fake_0_6, M_Fake_0_7 and 2 more)"),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FFakeShaderEngine Engine;
    Engine.AskFindsBuilding = { 10 };
    const FRun Run = RunStep(Engine, /*bWait*/ false);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("the switch's line and the Warning, no other line"), Run.Lines, 2);
    TestTrue(TEXT("warned"), Run.Outcome.bWarnedWaitOff);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitOffNotBuildingTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WaitOffMapNothingBuildsIsNotStillBeingBuilt", TestFlags)

bool FRSFirstFrameShadersWaitOffNotBuildingTest::RunTest(const FString& Parameters)
{
    // With the wait off, a map nothing is building does not make the "still being built" Warning: its own Warning
    // says what is true.
    AddExpectedMessagePlain(TEXT("1 material shader map(s) have missing shaders and nothing is building them "
        "(materials: M_Broken_0_0)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FFakeShaderEngine Engine;
    Engine.AskFindsNotBuilding = { 1 };
    const FRun Run = RunStep(Engine, /*bWait*/ false);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("the switch's line and the one Warning, no other line"), Run.Lines, 2);
    TestFalse(TEXT("no \"still being built\" Warning"), Run.Outcome.bWarnedWaitOff);
    TestTrue(TEXT("warned of the map nothing builds"), Run.Outcome.bWarnedNotBuilding);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitOffNothingTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WaitOffNothing", TestFlags)

bool FRSFirstFrameShadersWaitOffNothingTest::RunTest(const FString& Parameters)
{
    FFakeShaderEngine Engine;
    const FRun Run = RunStep(Engine, /*bWait*/ false);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("the switch's line and no other, although nothing is to build"), Run.Lines, 1);
    TestEqual(TEXT("the line that says the wait is off"), Run.SwitchOff, 1);
    TestFalse(TEXT("not warned"), Run.Outcome.bWarnedWaitOff);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitOffWarnsOfEarlierWorkTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WaitOffWarnsOfEarlierWorkStillToBuild", TestFlags)

bool FRSFirstFrameShadersWaitOffWarnsOfEarlierWorkTest::RunTest(const FString& Parameters)
{
    // An earlier ask's jobs still to build at the first frame, and none added by this ask: warned of. The rendered
    // wait-off test drew frame 0 wrong in exactly this state (the condition's NOTE in FirstFrameShaders.cpp).
    AddExpectedMessagePlain(WaitOffWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FFakeShaderEngine Engine;
    Engine.Jobs = 3;
    Engine.bHasJobs = true;
    const FRun Run = RunStep(Engine, /*bWait*/ false);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("the switch's line and the Warning, no other line"), Run.Lines, 2);
    TestTrue(TEXT("warned"), Run.Outcome.bWarnedWaitOff);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitOffQuietOnBuiltWorkTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.Rounds.WaitOffQuietWhenNothingRemainsToBuild", TestFlags)

bool FRSFirstFrameShadersWaitOffQuietOnBuiltWorkTest::RunTest(const FString& Parameters)
{
    // Shader maps built and waiting to be applied (has jobs, 0 remaining): not warned of. On a large scene that state
    // stood at frame 0 of recordings whose frame 0 was right (the condition's NOTE in FirstFrameShaders.cpp).
    FFakeShaderEngine Engine;
    Engine.bHasJobs = true;
    const FRun Run = RunStep(Engine, /*bWait*/ false);
    TestEqual(TEXT("one ask, no wait"), Engine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("the switch's line and no other"), Run.Lines, 1);
    TestFalse(TEXT("not warned"), Run.Outcome.bWarnedWaitOff);
    return true;
}

namespace
{
    UTestShaderStepCameraSensor* AddShaderStepSensor(RealisticSensorsTests::FControllerFixture& Fx, ESensorControlMode Mode,
        bool bCuts, const TArray<bool>& AskFindsWork)
    {
        UTestShaderStepCameraSensor* S = NewObject<UTestShaderStepCameraSensor>(Fx.HostActor);
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->bSynchronousFlushLands = true;
        S->bCuts = bCuts;
        S->ShaderEngine.AskFindsWork = AskFindsWork;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    /** A Manual recording in a session folder of its own (Session, emptied first: a folder that held an earlier
     *  recording's frames is a Warning at the start).
     *  @return Whether it started. */
    bool StartRecording(FAutomationTestBase& Test, USensorWorldSubsystem* WS, const TCHAR* Session)
    {
        IFileManager::Get().DeleteDirectory(*(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests") / Session),
            /*RequireExists*/ false, /*Tree*/ true);
        return Test.TestTrue(FString::Printf(TEXT("recording %s starts"), Session),
            WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Session, TEXT("RealisticSensorsTests")));
    }

    bool CaptureManual(FAutomationTestBase& Test, USensorWorldSubsystem* WS, const TCHAR* What)
    {
        int64 Frame = INDEX_NONE;
        TArray<FSensorCaptureReport> Report;
        bool bFlushed = false;
        double FlushMs = 0.0;
        FString Error;
        return Test.TestTrue(FString::Printf(TEXT("%s: the capture ran"), What),
            WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersEarlyAskTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.EarlyAskOnlyForASensorThatCuts", TestFlags)

bool FRSFirstFrameShadersEarlyAskTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    // Every ask finds work: the early ask must still not wait.
    TArray<bool> Always;
    Always.Init(true, 10);
    UTestShaderStepCameraSensor* Cuts = AddShaderStepSensor(Fx, ESensorControlMode::Manual, /*bCuts*/ true, Always);
    UTestShaderStepCameraSensor* NoCut = AddShaderStepSensor(Fx, ESensorControlMode::Manual, /*bCuts*/ false, Always);
    Cuts->InitializeSensor();
    NoCut->InitializeSensor();
    if (!TestTrue(TEXT("precondition: both started"), Cuts->IsInitialized() && NoCut->IsInitialized()))
    {
        return false;
    }
    TestEqual(TEXT("a sensor that cuts: one ask at init, no wait"), Cuts->ShaderEngine.Calls, FString(TEXT("ask")));
    TestEqual(TEXT("a sensor that does not cut: no call at init"), NoCut->ShaderEngine.Calls, FString());
    Cuts->ShutdownSensor();
    NoCut->ShutdownSensor();
    return true;
}

namespace
{
    /** Two Manual recordings of one sensor that cuts, each numbered from 0. The rounds run at each recording's first
     *  capture and at no later one. */
    void TwoRecordings(FAutomationTestBase& Test, const TCHAR* SessionPrefix)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(Test, Fx.World);
        if (!WS)
        {
            return;
        }
        Test.TestTrue(TEXT("the wait is on by default"), WS->bWaitForShadersAtRecordingStart);
        // Asks: 0 the early ask (nothing); 1, 2 the first recording's rounds (work, then nothing); 3, 4 the second's.
        UTestShaderStepCameraSensor* S = AddShaderStepSensor(Fx, ESensorControlMode::World, /*bCuts*/ true,
            { false, true, false, true, false });
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));

        if (!StartRecording(Test, WS, *FString::Printf(TEXT("%s_1"), SessionPrefix)))
        {
            return;
        }
        Test.TestEqual(TEXT("the start: the early ask only"), S->ShaderEngine.Calls, FString(TEXT("ask")));
        CaptureManual(Test, WS, TEXT("first recording, frame 0"));
        Test.TestEqual(TEXT("first recording's first frame: ask, wait, ask"), S->ShaderEngine.Calls,
            FString(TEXT("ask ask wait ask")));
        CaptureManual(Test, WS, TEXT("first recording, frame 1"));
        CaptureManual(Test, WS, TEXT("first recording, frame 2"));
        Test.TestEqual(TEXT("first recording's later frames: no call"), S->ShaderEngine.Calls,
            FString(TEXT("ask ask wait ask")));
        WS->StopRecording();

        if (!StartRecording(Test, WS, *FString::Printf(TEXT("%s_2"), SessionPrefix)))
        {
            return;
        }
        Test.TestEqual(TEXT("precondition: the sensor was not started again (no second early ask)"), S->ShaderEngine.Asks, 3);
        CaptureManual(Test, WS, TEXT("second recording, its first frame"));
        CaptureManual(Test, WS, TEXT("second recording, its second frame"));
        Test.TestEqual(TEXT("second recording's first frame: the rounds again, then nothing"), S->ShaderEngine.Calls,
            FString(TEXT("ask ask wait ask ask wait ask")));
        WS->StopRecording();
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersOncePerRecordingTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.OncePerRecording", TestFlags)

bool FRSFirstFrameShadersOncePerRecordingTest::RunTest(const FString& Parameters)
{
    TwoRecordings(*this, TEXT("FirstFrameShaders_OncePerRecording"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersJoinsRunningRecordingTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.AgainForASensorThatJoinsARunningRecording", TestFlags)

bool FRSFirstFrameShadersJoinsRunningRecordingTest::RunTest(const FString& Parameters)
{
    // A sensor already initialized that joins a running recording (FSensorCaptureDriver::AddSensor opens the session on
    // it and sets no frame counter) has the rounds' flag set and bFirstCapture clear: its first capture of that recording
    // makes the rounds without the first-capture flush (RS ADR-0053; the NOTE at the rounds' call in
    // UCameraSensorBase::PerformCapture). The one path where the two flags differ.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS)
    {
        return false;
    }
    // Asks: 0 the early ask (nothing); 1, 2 the first recording's rounds (work, then nothing); 3, 4 the join's.
    UTestShaderStepCameraSensor* S = AddShaderStepSensor(Fx, ESensorControlMode::World, /*bCuts*/ true,
        { false, true, false, true, false });
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
    if (!StartRecording(*this, WS, TEXT("FirstFrameShaders_JoinsRunning_1")))
    {
        return false;
    }
    CaptureManual(*this, WS, TEXT("first recording, frame 0"));
    WS->StopRecording();
    TestEqual(TEXT("precondition: the first recording's first frame made the rounds"), S->ShaderEngine.Calls,
        FString(TEXT("ask ask wait ask")));

    // Out of the recorder between recordings (it stays initialized: its first capture is behind it), then back in while
    // the next recording runs.
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(S));
    if (!StartRecording(*this, WS, TEXT("FirstFrameShaders_JoinsRunning_2")))
    {
        return false;
    }
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
    if (!TestTrue(TEXT("precondition: the sensor joined the running recording, still initialized"),
            S->IsInitialized() && WS->GetCaptureDriver().HoldsInRunningSession(S)))
    {
        WS->StopRecording();
        return false;
    }
    TestEqual(TEXT("precondition: the sensor was not started again (no second early ask)"), S->ShaderEngine.Asks, 3);
    S->CapturedTimings.Empty();   // keyed by frame number: the first recording's frame 0 is there
    CaptureManual(*this, WS, TEXT("the join's first frame"));
    CaptureManual(*this, WS, TEXT("the join's second frame"));
    WS->StopRecording();
    TestEqual(TEXT("precondition: the sensor was captured twice after it joined"), S->CapturedTimings.Num(), 2);
    TestEqual(TEXT("the join's first frame: the rounds again, once; its second frame: nothing"), S->ShaderEngine.Calls,
        FString(TEXT("ask ask wait ask ask wait ask")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersNeverWithoutCutTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.NeverForASensorThatDoesNotCut", TestFlags)

bool FRSFirstFrameShadersNeverWithoutCutTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS)
    {
        return false;
    }
    TArray<bool> Always;
    Always.Init(true, 10);
    UTestShaderStepCameraSensor* S = AddShaderStepSensor(Fx, ESensorControlMode::World, /*bCuts*/ false, Always);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
    if (!StartRecording(*this, WS, TEXT("FirstFrameShaders_NeverWithoutCut")))
    {
        return false;
    }
    CaptureManual(*this, WS, TEXT("frame 0"));
    CaptureManual(*this, WS, TEXT("frame 1"));
    WS->StopRecording();
    TestTrue(TEXT("precondition: the sensor was recorded"), S->CapturedTimings.Num() == 2);
    TestEqual(TEXT("no ask and no wait, at init or at any capture"), S->ShaderEngine.Calls, FString());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersReadsWorldSwitchTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.SensorReadsTheWorldSwitch", TestFlags)

bool FRSFirstFrameShadersReadsWorldSwitchTest::RunTest(const FString& Parameters)
{
    // The wait-off recording's ask leaves jobs to build: its Warning, once.
    AddExpectedMessagePlain(WaitOffWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    for (const bool bWait : { false, true })
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
        if (!WS)
        {
            return false;
        }
        WS->bWaitForShadersAtRecordingStart = bWait;   // this test world's subsystem only
        // Asks: 0 the early ask (nothing); 1 the first frame's (work); after it, nothing.
        UTestShaderStepCameraSensor* S = AddShaderStepSensor(Fx, ESensorControlMode::World, /*bCuts*/ true, { false, true });
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        if (!StartRecording(*this, WS, bWait ? TEXT("FirstFrameShaders_SwitchOn") : TEXT("FirstFrameShaders_SwitchOff")))
        {
            return false;
        }
        CaptureManual(*this, WS, TEXT("frame 0"));
        WS->StopRecording();
        if (bWait)
        {
            TestEqual(TEXT("the world's switch on, work at the first frame: the wait"), S->ShaderEngine.Calls,
                FString(TEXT("ask ask wait ask")));
        }
        else
        {
            TestEqual(TEXT("the world's switch off, work at the first frame: an ask and no wait"), S->ShaderEngine.Calls,
                FString(TEXT("ask ask")));
        }
    }
    return true;
}

// ============================================================================
// Rendered: a real GPU
// ============================================================================

namespace
{
    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 Res = 128;
    constexpr uint8 TargetClass = 10;

    /** Target's face beside the plate: left, right, above, below (2 px or more inside both edges by the geometry). */
    const FIntPoint BesidePixels[] = { FIntPoint(55, 64), FIntPoint(73, 64), FIntPoint(64, 55), FIntPoint(64, 73) };
    /** The 4 x 4 pixels at the centre: behind the plate (3 px or more inside its edges by the geometry). */
    constexpr int32 BehindMin = 62;
    constexpr int32 BehindMax = 65;
    constexpr int32 BehindCount = (BehindMax - BehindMin + 1) * (BehindMax - BehindMin + 1);

    AStaticMeshActor* SpawnBox(UWorld* World, UStaticMesh* Mesh, const TCHAR* Name, const FVector& Center,
        const FVector& Scale, const TCHAR* Tag)
    {
        FActorSpawnParameters Params;
        Params.Name = FName(Name);
        AStaticMeshActor* A = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, Params);
        if (!A)
        {
            return nullptr;
        }
        UStaticMeshComponent* SMC = A->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        SMC->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        A->SetActorLocation(Center);
        A->SetActorScale3D(Scale);
        if (Tag)
        {
            A->Tags.Add(FName(Tag));
        }
        return A;
    }

    /** A new masked material, opacity mask a constant 0: every pixel cut out. Made at run time, so no shader of it
     *  exists in this process until something asks for one. */
    UMaterial* MakeCutOutMaterial()
    {
        UMaterial* M = NewObject<UMaterial>(GetTransientPackage(),
            MakeUniqueObjectName(GetTransientPackage(), UMaterial::StaticClass(), TEXT("M_RsFirstFrameCutOut")), RF_Transient);
        M->BlendMode = BLEND_Masked;
        UMaterialExpressionConstant* Zero = NewObject<UMaterialExpressionConstant>(M);
        Zero->R = 0.0f;
        M->GetExpressionCollection().AddExpression(Zero);
        M->GetEditorOnlyData()->OpacityMask.Expression = Zero;
        M->PostEditChange();
        return M;
    }

    /** What the cut-out plate carries: the run-time material itself, or an instance of it (the parent then on no
     *  primitive at all). */
    enum class EPlateMaterial : uint8
    {
        Material,
        /** A dynamic instance (UMaterialInstanceDynamic). */
        DynamicInstance,
        /** A constant instance without static parameters (UMaterialInstanceConstant, no static permutation). */
        ConstantInstance,
    };

    /** Frame 0 of a new segmentation sensor in front of the cut-out plate and the labelled cube.
     *  @return The class image of frame 0 (empty after an Error when the scene or the frame was not made). */
    TArray<FColor> CaptureFrameZero(FAutomationTestBase& Test, RealisticSensorsTests::FControllerFixture& Fx,
        FRecordingSink& Sink, const FName& SinkName, const TCHAR* Folder, EPlateMaterial PlateMaterial = EPlateMaterial::Material)
    {
        UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
        if (!Test.TestNotNull(TEXT("the engine's cube loads"), Cube))
        {
            return {};
        }
        UMaterial* CutOut = MakeCutOutMaterial();
        const FString TargetTag = FString::Printf(TEXT("RS_Seg=%d"), TargetClass);
        AStaticMeshActor* Target = SpawnBox(Fx.World, Cube, TEXT("FirstFrameTarget"), FVector(600, 0, 0), FVector(1, 2, 2), *TargetTag);
        AStaticMeshActor* Plate = SpawnBox(Fx.World, Cube, TEXT("FirstFrameCutOutPlate"), FVector(300, 0, 0), FVector(0.02, 0.5, 0.5), nullptr);
        if (!Test.TestTrue(TEXT("the scene spawned"), Target && Plate))
        {
            return {};
        }
        UMaterialInterface* OnPlate = CutOut;
        if (PlateMaterial == EPlateMaterial::DynamicInstance)
        {
            OnPlate = UMaterialInstanceDynamic::Create(CutOut, GetTransientPackage());
        }
        else if (PlateMaterial == EPlateMaterial::ConstantInstance)
        {
            UMaterialInstanceConstant* Constant = NewObject<UMaterialInstanceConstant>(GetTransientPackage(),
                MakeUniqueObjectName(GetTransientPackage(), UMaterialInstanceConstant::StaticClass(),
                    TEXT("MI_RsFirstFrameCutOut")), RF_Transient);
            Constant->SetParentEditorOnly(CutOut);
            Constant->PostEditChange();
            Test.TestFalse(TEXT("precondition: the constant instance has no static permutation of its own"),
                static_cast<bool>(Constant->bHasStaticPermutationResource));
            OnPlate = Constant;
        }
        if (!Test.TestNotNull(TEXT("the plate's material was made"), OnPlate))
        {
            return {};
        }
        Plate->GetStaticMeshComponent()->SetMaterial(0, OnPlate);
        Test.TestTrue(TEXT("precondition: the plate's material is masked"), OnPlate->IsMasked());

        USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor, TEXT("FirstFrameSeg"));
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { SinkName };
        Common.OutputPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / Folder);
        IFileManager::Get().DeleteDirectory(*Common.OutputPath, /*RequireExists*/ false, /*Tree*/ true);
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = false;
        Seg->bEnableVisualizationRT = false;
        Seg->ImageWidth = Res;
        Seg->ImageHeight = Res;
        Seg->FOVAngle = 90.0f;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();   // protected on the segmentation sensor
        if (!Test.TestTrue(TEXT("precondition: the sensor started"), Seg->IsInitialized()))
        {
            return {};
        }

        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE);
        Timing.bSynchronous = true;
        Seg->PerformCapture(Timing);
        Seg->GetFramePipelineForTest().FlushFrameWorker();

        TArray<FColor> Class;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame() && R.FrameNumber == 0 && R.GetKind() == ESensorRecordKind::LdrImage && R.Channel == TEXT("raw"))
            {
                Class = R.Payload->GetLdr();
                break;
            }
        }
        static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
        if (!Test.TestEqual(TEXT("frame 0 delivered its class image, 128 x 128"), Class.Num(), Res * Res))
        {
            return {};
        }
        return Class;
    }

    /** Target's class at the four control pixels beside the plate (each a test assertion).
     *  @return The 4 x 4 pixels behind the plate that carry Target's class. */
    int32 CheckBesideAndCountBehind(FAutomationTestBase& Test, const TArray<FColor>& Class, FColor& OutFirstOther)
    {
        const FColor Want(TargetClass, TargetClass, TargetClass, 255);
        for (const FIntPoint& P : BesidePixels)
        {
            Test.TestEqual(FString::Printf(TEXT("control: Target's class beside the plate at (%d, %d)"), P.X, P.Y),
                Class[P.Y * Res + P.X], Want);
        }
        int32 Labelled = 0;
        OutFirstOther = FColor(0, 0, 0, 0);
        for (int32 Y = BehindMin; Y <= BehindMax; ++Y)
        {
            for (int32 X = BehindMin; X <= BehindMax; ++X)
            {
                const FColor& Got = Class[Y * Res + X];
                if (Got == Want)
                {
                    ++Labelled;
                }
                else if (OutFirstOther.A == 0)
                {
                    OutFirstOther = Got;
                }
            }
        }
        Test.AddInfo(FString::Printf(TEXT("behind the plate: %d of %d pixels carry Target's class (first other value %s)"),
            Labelled, BehindCount, *OutFirstOther.ToString()));
        return Labelled;
    }

    /** Under NullRHI nothing renders: say so and pass.
     *  @return Whether the test can run here. */
    bool CanRender(FAutomationTestBase& Test)
    {
        if (FApp::CanEverRender())
        {
            return true;
        }
        // The "NOT RUN" text is what tools/lanes/cpp_verdict.py (SELF_NOT_RUN_MARK) lists as checked nothing.
        Test.AddWarning(TEXT("NOT RUN: under NullRHI nothing renders, so this test checked nothing. It runs with a real "
            "RHI only: -RenderOffScreen (command at the top of CameraSensorFirstFrameShadersTests.cpp)"));
        return false;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWalkTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.WalkTakesWhatTheWorldDraws", TestFlags)

bool FRSFirstFrameShadersWalkTest::RunTest(const FString& Parameters)
{
    // Which materials the ask's own walk looks at (RS::FirstFrameShaders::MaterialsTheWalkTakes; RS ADR-0053, decision
    // 9). Under any RHI. Each case is left out by ONE condition of the walk alone (read: a component's GetWorld falls
    // back to its owner's, and ShouldRender does not ask whether it is registered): another world's by the world
    // filter, an unregistered one by IsRegistered, a hidden one by ShouldRender.
    UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
    UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (!TestNotNull(TEXT("the engine's basic shape material loads"), Base)
        || !TestNotNull(TEXT("the engine's cube loads"), Cube))
    {
        return false;
    }
    RealisticSensorsTests::FControllerFixture Fx;
    RealisticSensorsTests::FControllerFixture Other;
    // Materials no other primitive of either world can carry: dynamic instances, the parent on no primitive.
    UMaterialInstanceDynamic* Shared = UMaterialInstanceDynamic::Create(Base, GetTransientPackage());
    UMaterialInstanceDynamic* InOtherWorld = UMaterialInstanceDynamic::Create(Base, GetTransientPackage());
    UMaterialInstanceDynamic* OnUnregistered = UMaterialInstanceDynamic::Create(Base, GetTransientPackage());
    UMaterialInstanceDynamic* OnHidden = UMaterialInstanceDynamic::Create(Base, GetTransientPackage());

    AStaticMeshActor* SharedA = SpawnBox(Fx.World, Cube, TEXT("WalkSharedA"), FVector(300, 0, 0), FVector(1), nullptr);
    AStaticMeshActor* SharedB = SpawnBox(Fx.World, Cube, TEXT("WalkSharedB"), FVector(300, 200, 0), FVector(1), nullptr);
    AStaticMeshActor* Elsewhere = SpawnBox(Other.World, Cube, TEXT("WalkOtherWorld"), FVector(300, 0, 0), FVector(1),
        nullptr);
    AStaticMeshActor* HiddenActor = SpawnBox(Fx.World, Cube, TEXT("WalkHidden"), FVector(300, -200, 0), FVector(1),
        nullptr);
    if (!TestTrue(TEXT("the boxes spawned"), SharedA && SharedB && Elsewhere && HiddenActor))
    {
        return false;
    }
    SharedA->GetStaticMeshComponent()->SetMaterial(0, Shared);
    SharedB->GetStaticMeshComponent()->SetMaterial(0, Shared);
    Elsewhere->GetStaticMeshComponent()->SetMaterial(0, InOtherWorld);
    HiddenActor->GetStaticMeshComponent()->SetMaterial(0, OnHidden);
    HiddenActor->SetActorHiddenInGame(true);
    UStaticMeshComponent* Loose = NewObject<UStaticMeshComponent>(Fx.HostActor, TEXT("WalkUnregistered"));
    Loose->SetMobility(EComponentMobility::Movable);
    Loose->SetStaticMesh(Cube);
    Loose->SetMaterial(0, OnUnregistered);
    TestFalse(TEXT("precondition: that component is not registered"), Loose->IsRegistered());
    TestTrue(TEXT("precondition: its world is the walked one (the owner's)"), Loose->GetWorld() == Fx.World);

    const TArray<UMaterialInterface*> Got = RS::FirstFrameShaders::MaterialsTheWalkTakes(*Fx.World);
    auto CountOf = [&Got](const UMaterialInterface* M)
    {
        return Got.FilterByPredicate([M](const UMaterialInterface* X) { return X == M; }).Num();
    };
    TestEqual(TEXT("a material two primitives carry is taken once"), CountOf(Shared), 1);
    TestEqual(TEXT("the instance is taken as the primitive holds it, not its parent"), CountOf(Base), 0);
    TestEqual(TEXT("a primitive of another world is left out"), CountOf(InOtherWorld), 0);
    TestEqual(TEXT("an unregistered primitive is left out"), CountOf(OnUnregistered), 0);
    TestEqual(TEXT("a primitive that does not render (its actor hidden) is left out"), CountOf(OnHidden), 0);
    TestTrue(TEXT("the other world's walk takes its own"),
        RS::FirstFrameShaders::MaterialsTheWalkTakes(*Other.World).Contains(InOtherWorld));

    // The map a draw of the instance takes is its parent's. Under -nullrhi no material has a resource, so this part
    // checks nothing there: said, not hidden.
    if (FApp::CanEverRender())
    {
        FMaterialResource* OfInstance = RS::FirstFrameShaders::MapADrawTakes(*Shared, *Fx.World);
        TestNotNull(TEXT("the instance resolves to a map"), OfInstance);
        TestTrue(TEXT("the dynamic instance's map is its parent's"),
            OfInstance == RS::FirstFrameShaders::MapADrawTakes(*Base, *Fx.World));
    }
    else
    {
        AddInfo(TEXT("the map an instance resolves to is not checked under NullRHI (no material has a resource); the "
            "real-RHI run checks it"));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersCutOutPlateTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.CutOutPlateShowsTheLabelBehindIt", TestFlags)

bool FRSFirstFrameShadersCutOutPlateTest::RunTest(const FString& Parameters)
{
    if (!CanRender(*this))
    {
        return true;
    }
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS || !TestTrue(TEXT("precondition: the wait is on (the default)"), WS->bWaitForShadersAtRecordingStart))
    {
        return false;
    }
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_first_frame_shaders_wait"));
    const TArray<FColor> Class = CaptureFrameZero(*this, Fx, *Fake, Fake.Name, TEXT("FirstFrameShaders_CutOutPlate"));
    if (Class.IsEmpty())
    {
        return false;
    }
    FColor FirstOther;
    const int32 Labelled = CheckBesideAndCountBehind(*this, Class, FirstOther);
    TestEqual(FString::Printf(TEXT("frame 0: Target's class behind the cut-out plate (%d of %d pixels; first other value "
        "%s: the plate drawn opaque, with the default material)"), Labelled, BehindCount, *FirstOther.ToString()),
        Labelled, BehindCount);
    return true;
}

namespace
{
    /** The wait on (the default); frame 0 with the plate carrying PlateMaterial: Target's class behind the plate. */
    bool LabelBehindThePlate(FAutomationTestBase& Test, EPlateMaterial PlateMaterial, const TCHAR* SinkName,
        const TCHAR* Folder)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(Test, Fx.World);
        if (!WS || !Test.TestTrue(TEXT("precondition: the wait is on (the default)"), WS->bWaitForShadersAtRecordingStart))
        {
            return false;
        }
        TScopedSink<FRecordingSink> Fake(SinkName);
        const TArray<FColor> Class = CaptureFrameZero(Test, Fx, *Fake, Fake.Name, Folder, PlateMaterial);
        if (Class.IsEmpty())
        {
            return false;
        }
        FColor FirstOther;
        const int32 Labelled = CheckBesideAndCountBehind(Test, Class, FirstOther);
        Test.TestEqual(FString::Printf(TEXT("frame 0: Target's class behind the cut-out plate (%d of %d pixels; first "
            "other value %s: the plate drawn opaque, with the default material)"), Labelled, BehindCount,
            *FirstOther.ToString()), Labelled, BehindCount);
        return true;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersDynamicInstancePlateTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.DynamicInstancePlateShowsTheLabelBehindIt", TestFlags)

bool FRSFirstFrameShadersDynamicInstancePlateTest::RunTest(const FString& Parameters)
{
    if (!CanRender(*this))
    {
        return true;
    }
    return LabelBehindThePlate(*this, EPlateMaterial::DynamicInstance, TEXT("rs_test_first_frame_shaders_dynamic"),
        TEXT("FirstFrameShaders_DynamicInstancePlate"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersConstantInstancePlateTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.ConstantInstancePlateShowsTheLabelBehindIt", TestFlags)

bool FRSFirstFrameShadersConstantInstancePlateTest::RunTest(const FString& Parameters)
{
    if (!CanRender(*this))
    {
        return true;
    }
    return LabelBehindThePlate(*this, EPlateMaterial::ConstantInstance, TEXT("rs_test_first_frame_shaders_constant"),
        TEXT("FirstFrameShaders_ConstantInstancePlate"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFirstFrameShadersWaitOffTest,
    "RealisticSensors.CameraSensor.FirstFrameShaders.WaitOffWarnsAndTheFirstFrameIsNotData", TestFlags)

bool FRSFirstFrameShadersWaitOffTest::RunTest(const FString& Parameters)
{
    if (!CanRender(*this))
    {
        return true;
    }
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS)
    {
        return false;
    }
    WS->bWaitForShadersAtRecordingStart = false;   // this test world's subsystem only
    AddExpectedMessagePlain(WaitOffWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_first_frame_shaders_wait_off"));
    const TArray<FColor> Class = CaptureFrameZero(*this, Fx, *Fake, Fake.Name, TEXT("FirstFrameShaders_WaitOff"));
    if (Class.IsEmpty())
    {
        return false;
    }
    FColor FirstOther;
    const int32 Labelled = CheckBesideAndCountBehind(*this, Class, FirstOther);
    TestEqual(FString::Printf(TEXT("frame 0, wait off: NOT Target's class behind the plate, which is drawn with the "
        "default material (%d of %d pixels carry it)"), Labelled, BehindCount), Labelled, 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
