// USensorController::bSynchronousCapture — a controller that exports each frame in the tick
// that captured it (RS ADR-0035 amendment 2026-10-01).
//
// PURPOSE
// A camera frame is exported a few ticks after its capture (async GPU readback). Under a host
// that steps the world, the frames of the last steps therefore stay in flight until the world
// steps again (measured: 22 steps, 20 exported frames). With bSynchronousCapture the controller
// hands its sensors FSensorTimingInfo::bSynchronous, the request the world subsystem's Manual
// recording mode makes: the capture flushes its readbacks and exports under the flushed rule.
//
//   Controller.SynchronousCapture.TimingCarriesFlag   the flag reaches the sensors' timing info,
//                                                     on a tick and on CaptureNow; false by default
//   Controller.SynchronousCapture.ExportsInCapturingTick
//                                                     N controller ticks -> N exported frames and
//                                                     nothing pending; without the flag, N pending
//
// WHAT THE SECOND TEST DOES NOT PROVE: there is no GPU under -nullrhi. The camera's queue is a
// fake, and FlushManagedReadbacks cannot land a fake — UTestCameraSensor::bSynchronousFlushLands
// stands in for it. The test proves the flag reaches the camera's capture and that the capture
// then exports in the same call; that a REAL flush lands a real readback is the world Manual
// mode's existing live evidence (ADR-0035 Verification), not this file's.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Controller.SynchronousCapture; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    UTestCameraSensor* GroupCamera(RealisticSensorsTests::FControllerFixture& Fx)
    {
        UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
        S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->bSynchronousFlushLands = true;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }

    /** One controller tick at a NEW world instant: the tick does not capture an instant its session
     *  already captured (RealisticSensors.Controller.Cadence.TickNeverRecapturesAnInstant). */
    void TickAdvancing(RealisticSensorsTests::FControllerFixture& Fx)
    {
        Fx.World->TimeSeconds += 0.016;
        Fx.Controller->TickComponent(0.016f, LEVELTICK_All, nullptr);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerSynchronousTimingTest,
    "RealisticSensors.Controller.SynchronousCapture.TimingCarriesFlag", TestFlags)

bool FRSControllerSynchronousTimingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TestFalse(TEXT("bSynchronousCapture is off by default"), Fx.Controller->bSynchronousCapture);
    UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    S->GetCommonSettings().bExportConfigMetadata = false;
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
    Fx.Controller->StartCapturing();

    Fx.Controller->CaptureNow();
    TickAdvancing(Fx);
    if (!TestEqual(TEXT("precondition: CaptureNow and a tick each captured"), S->ObservedTimings.Num(), 2)) { return false; }
    TestFalse(TEXT("default: CaptureNow is not synchronous"), S->ObservedTimings[0].bSynchronous);
    TestFalse(TEXT("default: a tick's capture is not synchronous"), S->ObservedTimings[1].bSynchronous);

    Fx.Controller->bSynchronousCapture = true;
    Fx.Controller->CaptureNow();
    TickAdvancing(Fx);
    if (!TestEqual(TEXT("precondition: two more captures"), S->ObservedTimings.Num(), 4)) { return false; }
    TestTrue(TEXT("bSynchronousCapture: CaptureNow is synchronous"), S->ObservedTimings[2].bSynchronous);
    TestTrue(TEXT("bSynchronousCapture: a tick's capture is synchronous"), S->ObservedTimings[3].bSynchronous);

    Fx.Controller->StopCapturing();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerSynchronousExportsTest,
    "RealisticSensors.Controller.SynchronousCapture.ExportsInCapturingTick", TestFlags)

bool FRSControllerSynchronousExportsTest::RunTest(const FString& Parameters)
{
    constexpr int32 N = 5;

    // Without the flag: every frame is still in flight after its tick.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestCameraSensor* S = GroupCamera(Fx);
        Fx.Controller->StartCapturing();
        if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
        for (int32 i = 0; i < N; ++i) { TickAdvancing(Fx); }
        TestEqual(TEXT("default: N ticks captured N frames"), S->CapturedSynchronous.Num(), N);
        TestEqual(TEXT("default: none exported in its tick"), S->Exported.Num(), 0);
        TestEqual(TEXT("default: all N still pending"), S->FakeQueue.Entries.Num(), N);
        for (FReadbackEntrySnapshot& E : S->FakeQueue.Entries) { E.bComplete = true; }
        Fx.Controller->StopCapturing();
    }

    // With it: the frame of tick i is exported before tick i returns.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        Fx.Controller->bSynchronousCapture = true;
        UTestCameraSensor* S = GroupCamera(Fx);
        Fx.Controller->StartCapturing();
        if (!S->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
        for (int32 i = 0; i < N; ++i)
        {
            TickAdvancing(Fx);
            TestEqual(FString::Printf(TEXT("synchronous: tick %d exported its own frame"), i), S->Exported.Num(), i + 1);
            TestEqual(FString::Printf(TEXT("synchronous: nothing pending after tick %d"), i), S->FakeQueue.Entries.Num(), 0);
        }
        for (int32 i = 0; i < S->Exported.Num(); ++i)
        {
            TestEqual(FString::Printf(TEXT("synchronous: exported in order (%d)"), i), S->Exported[i], (int64)i);
        }
        TestFalse(TEXT("synchronous: no frame was lost"), S->GetRendezvous().LostAnything());
        Fx.Controller->StopCapturing();
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
