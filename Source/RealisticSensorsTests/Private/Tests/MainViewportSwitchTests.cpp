// MainViewportSwitchTests.cpp — rs.MainViewport.Render (perf 3b): what the switch writes, and what it leaves alone.
//
//   RealisticSensors.Core.MainViewportSwitch.OnlyUndoesItsOwn
//       FRsMainViewportSwitch::Apply on a transient UGameViewportClient: at the default (render) nothing is written;
//       at 0 the viewport's bDisableWorldRendering is set and remembered; back at 1 it is cleared; a viewport some
//       other code disabled is neither remembered at 0 nor re-enabled at 1; and no viewport at all is a no-op.
//       Whether a sensor's output is unchanged with the main view skipped is the capture A/B's question (testbed
//       .ai/perf), not this test's.
//
//   RealisticSensors.Core.MainViewportSwitch.WarnsOnChangeDuringRecording
//       FRsMainViewportSwitch::NoteSwitchValue: the first value seen is no change; a change while a running session
//       has written its configs logs one Warning (they keep the state at their start); the same value again logs
//       nothing; a change with no such session logs nothing.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp. Substitute the filter
//   RealisticSensors.Core.MainViewportSwitch.

#include "Misc/AutomationTest.h"
#include "Core/MainViewportSwitch.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMainViewportSwitchOnlyUndoesItsOwnTest,
    "RealisticSensors.Core.MainViewportSwitch.OnlyUndoesItsOwn",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSMainViewportSwitchOnlyUndoesItsOwnTest::RunTest(const FString& Parameters)
{
    // NOTE: the engine as outer: UGameViewportClient is declared Within=Engine, and a transient-package outer
    // fails an ensure in StaticAllocateObject (measured: the first fast lane run of this test).
    if (!TestNotNull(TEXT("precondition: an engine to own the viewport"), GEngine))
    {
        return false;
    }
    UGameViewportClient* Viewport = NewObject<UGameViewportClient>(GEngine, NAME_None, RF_Transient);
    FRsMainViewportSwitch::FState State;

    TestFalse(TEXT("default: nothing written"), FRsMainViewportSwitch::Apply(Viewport, true, State));
    TestFalse(TEXT("default: the world renders"), Viewport->bDisableWorldRendering != 0);

    TestTrue(TEXT("0: the flag is written"), FRsMainViewportSwitch::Apply(Viewport, false, State));
    TestTrue(TEXT("0: the world is not rendered"), Viewport->bDisableWorldRendering != 0);
    TestFalse(TEXT("0 again: nothing more to write"), FRsMainViewportSwitch::Apply(Viewport, false, State));

    TestTrue(TEXT("back to 1: RS undoes its own"), FRsMainViewportSwitch::Apply(Viewport, true, State));
    TestFalse(TEXT("back to 1: the world renders again"), Viewport->bDisableWorldRendering != 0);

    // Another system turned the world off: RS neither takes it over at 0 nor turns it back on at 1.
    Viewport->bDisableWorldRendering = true;
    TestFalse(TEXT("someone else's: not taken over at 0"), FRsMainViewportSwitch::Apply(Viewport, false, State));
    TestFalse(TEXT("someone else's: not re-enabled at 1"), FRsMainViewportSwitch::Apply(Viewport, true, State));
    TestTrue(TEXT("someone else's: still off"), Viewport->bDisableWorldRendering != 0);

    FRsMainViewportSwitch::FState Empty;
    TestFalse(TEXT("no viewport: no-op at 0"), FRsMainViewportSwitch::Apply(nullptr, false, Empty));
    TestFalse(TEXT("no viewport: no-op at 1"), FRsMainViewportSwitch::Apply(nullptr, true, Empty));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMainViewportSwitchWarnsOnChangeDuringRecordingTest,
    "RealisticSensors.Core.MainViewportSwitch.WarnsOnChangeDuringRecording",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSMainViewportSwitchWarnsOnChangeDuringRecordingTest::RunTest(const FString& Parameters)
{
    // Exactly once: the one change made while a recording's configs are written.
    AddExpectedMessagePlain(TEXT("rs.MainViewport.Render changed to 0 during a recording"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    FRsMainViewportSwitch::FState State;
    TestFalse(TEXT("first value: not a change"), FRsMainViewportSwitch::NoteSwitchValue(true, true, State));
    TestFalse(TEXT("same value: nothing"), FRsMainViewportSwitch::NoteSwitchValue(true, true, State));
    TestTrue(TEXT("changed during a recording: warned"), FRsMainViewportSwitch::NoteSwitchValue(false, true, State));
    TestFalse(TEXT("same value after the change: once per change"),
        FRsMainViewportSwitch::NoteSwitchValue(false, true, State));
    TestFalse(TEXT("changed with no recording: nothing"), FRsMainViewportSwitch::NoteSwitchValue(true, false, State));
    TestTrue(TEXT("the last value is kept"), State.LastRender.IsSet() && State.LastRender.GetValue());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
