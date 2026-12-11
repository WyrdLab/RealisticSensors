// USensorWorldSubsystem::bSynchronousCapture — a World session whose EveryFrame / FixedTimestep
// captures export each frame in the tick that captured it (RS ADR-0035 amendment 2026-10-01).
//
// PURPOSE
// The world-level twin of USensorController::bSynchronousCapture (see
// SensorControllerSynchronousCaptureTests.cpp). Only a Manual session's captures were
// synchronous; under a host that steps the world an EveryFrame / FixedTimestep session's last
// frames stayed in flight until the world stepped again. With the flag the world subsystem
// hands its sensors FSensorTimingInfo::bSynchronous in those modes too.
//
//   WorldSubsystem.SynchronousCapture.TimingCarriesFlag   off by default; with it, an EveryFrame
//                                                         and a FixedTimestep tick capture carry
//                                                         the request; Manual always does
//   WorldSubsystem.SynchronousCapture.ExportsInCapturingTick
//                                                         N world ticks -> N exported frames and
//                                                         nothing pending; without the flag, N pending
//
// WHAT THE SECOND TEST DOES NOT PROVE: the same as the controller's — there is no GPU under
// -nullrhi, UTestCameraSensor::bSynchronousFlushLands stands in for FlushManagedReadbacks landing
// a real readback. Nor does either test (or the option) wait for files: an automatic capture
// hands the frame to the sinks and does not flush the export queue (the property's NOTE).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.WorldSubsystem.SynchronousCapture; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "Control/SensorWorldSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr float Step = 0.1f;

    // NOTE: every start in this file asks for fresh: each reuses a fixed session name, and a start that does not ask
    // for fresh is refused for a folder that holds the last start's frames (USensorWorldSubsystem::StartRecordingSession).
    UTestCameraSensor* WorldCamera(RealisticSensorsTests::FControllerFixture& Fx, USensorWorldSubsystem* WS)
    {
        UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->bSynchronousFlushLands = true;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSWorldSynchronousTimingTest,
    "RealisticSensors.WorldSubsystem.SynchronousCapture.TimingCarriesFlag", TestFlags)

bool FRSWorldSynchronousTimingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    TestFalse(TEXT("bSynchronousCapture is off by default"), WS->bSynchronousCapture);
    UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    S->GetCommonSettings().bExportConfigMetadata = false;
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));

    const ERSRecordingMode Modes[] = { ERSRecordingMode::EveryFrame, ERSRecordingMode::FixedTimestep };
    for (const ERSRecordingMode Mode : Modes)
    {
        const FString ModeName = UEnum::GetValueAsString(Mode);
        S->ObservedTimings.Reset();
        WS->bSynchronousCapture = false;
        if (!TestTrue(FString::Printf(TEXT("%s: session starts"), *ModeName),
            WS->StartRecording(Mode, Step, TEXT("WorldSyncTiming"), TEXT("RealisticSensorsTests"),
            ERSLandscapeGrassMode::Engine, ESensorBacklogPolicy::Wait, /*bFresh*/ true))) { return false; }
        RealisticSensorsTests::TickWorld(Fx.World, Step);
        if (!TestEqual(FString::Printf(TEXT("%s: precondition: the tick captured"), *ModeName), S->ObservedTimings.Num(), 1)) { return false; }
        TestFalse(FString::Printf(TEXT("%s: default: a tick's capture is not synchronous"), *ModeName), S->ObservedTimings[0].bSynchronous);

        WS->bSynchronousCapture = true;   // read per capture: it may be set mid-session
        RealisticSensorsTests::TickWorld(Fx.World, Step);
        if (!TestEqual(FString::Printf(TEXT("%s: precondition: a second capture"), *ModeName), S->ObservedTimings.Num(), 2)) { return false; }
        TestTrue(FString::Printf(TEXT("%s: bSynchronousCapture: a tick's capture is synchronous"), *ModeName), S->ObservedTimings[1].bSynchronous);
        WS->StopRecording();
    }

    // Manual stays synchronous whatever the flag says.
    WS->bSynchronousCapture = false;
    S->ObservedTimings.Reset();
    if (!TestTrue(TEXT("Manual: session starts"),
        WS->StartRecording(ERSRecordingMode::Manual, Step, TEXT("WorldSyncTiming"), TEXT("RealisticSensorsTests"),
            ERSLandscapeGrassMode::Engine, ESensorBacklogPolicy::Wait, /*bFresh*/ true))) { return false; }
    int64 Frame = INDEX_NONE; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString Error;
    TestTrue(TEXT("Manual: capture succeeds"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    if (TestEqual(TEXT("Manual: one capture"), S->ObservedTimings.Num(), 1))
    {
        TestTrue(TEXT("Manual: synchronous without the flag"), S->ObservedTimings[0].bSynchronous);
    }
    WS->StopRecording();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSWorldSynchronousExportsTest,
    "RealisticSensors.WorldSubsystem.SynchronousCapture.ExportsInCapturingTick", TestFlags)

bool FRSWorldSynchronousExportsTest::RunTest(const FString& Parameters)
{
    constexpr int32 N = 5;
    const ERSRecordingMode Modes[] = { ERSRecordingMode::EveryFrame, ERSRecordingMode::FixedTimestep };
    for (const ERSRecordingMode Mode : Modes)
    {
        const FString ModeName = UEnum::GetValueAsString(Mode);

        // Without the flag: every frame is still in flight after its tick.
        {
            RealisticSensorsTests::FControllerFixture Fx;
            USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
            if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
            UTestCameraSensor* S = WorldCamera(Fx, WS);
            if (!TestTrue(FString::Printf(TEXT("%s: default: session starts"), *ModeName),
                WS->StartRecording(Mode, Step, TEXT("WorldSyncExports"), TEXT("RealisticSensorsTests"),
            ERSLandscapeGrassMode::Engine, ESensorBacklogPolicy::Wait, /*bFresh*/ true))) { return false; }
            if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
            for (int32 i = 0; i < N; ++i) { RealisticSensorsTests::TickWorld(Fx.World, Step); }
            TestEqual(FString::Printf(TEXT("%s: default: N ticks captured N frames"), *ModeName), S->CapturedSynchronous.Num(), N);
            TestEqual(FString::Printf(TEXT("%s: default: none exported in its tick"), *ModeName), S->Exported.Num(), 0);
            TestEqual(FString::Printf(TEXT("%s: default: all N still pending"), *ModeName), S->FakeQueue.Entries.Num(), N);
            for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }
            WS->StopRecording();
        }

        // With it: the frame of tick i is exported before tick i returns.
        {
            RealisticSensorsTests::FControllerFixture Fx;
            USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
            if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
            WS->bSynchronousCapture = true;
            UTestCameraSensor* S = WorldCamera(Fx, WS);
            if (!TestTrue(FString::Printf(TEXT("%s: synchronous: session starts"), *ModeName),
                WS->StartRecording(Mode, Step, TEXT("WorldSyncExports"), TEXT("RealisticSensorsTests"),
            ERSLandscapeGrassMode::Engine, ESensorBacklogPolicy::Wait, /*bFresh*/ true))) { return false; }
            if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
            for (int32 i = 0; i < N; ++i)
            {
                RealisticSensorsTests::TickWorld(Fx.World, Step);
                TestEqual(FString::Printf(TEXT("%s: synchronous: tick %d exported its own frame"), *ModeName, i), S->Exported.Num(), i + 1);
                TestEqual(FString::Printf(TEXT("%s: synchronous: nothing pending after tick %d"), *ModeName, i), S->FakeQueue.Entries.Num(), 0);
            }
            for (int32 i = 0; i < S->Exported.Num(); ++i)
            {
                TestEqual(FString::Printf(TEXT("%s: synchronous: exported in order (%d)"), *ModeName, i), S->Exported[i], (int64)i);
            }
            TestFalse(FString::Printf(TEXT("%s: synchronous: no frame was lost"), *ModeName), S->GetRendezvous().LostAnything());
            WS->StopRecording();
        }
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
