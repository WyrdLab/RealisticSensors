// The capture ORDER of UCameraSensorBase::PerformCapture.
//
// PURPOSE
// The base makes room in its readback queues before a capture enqueues; when a queue is full
// that EXPORTS older frames, and an export may restore its frame's capture-time state (thermal's
// put frame K's environment back into its live members, until its frames moved to the frame worker). A
// sensor that snapshotted its state for frame N BEFORE that — thermal did, in a PerformCapture
// override ahead of Super — then renders N's passes with K's environment. The base now runs
// room-making, THEN PrepareCapture (the snapshot), THEN CapturePasses. This test fills a fake
// queue so the room-making export happens, and asserts frame N rendered with N's state.
//
// CameraSensor.BaseReadbackSlotUnlessClassOptsOut: an initialized camera sensor always has its
// base readback slot ("image", required) — there is no setting that removes it; the one way
// out is the sensor CLASS (EnqueuesBaseReadback). A user-editable bUseAsyncReadback used to
// remove it: the sensor then captured every tick and exported nothing, with no log line.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CameraSensor" \
//     -testexit="Automation Test Queue Empty" -ReportOutputPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "../TestNullRhiReadback.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorPrepareAfterRoomTest,
    "RealisticSensors.CameraSensor.PrepareCaptureAfterRoomMaking", TestFlags)

bool FRSCameraSensorPrepareAfterRoomTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    S->InitializeSensor();
    if (!S->IsInitialized())
    {
        AddError(TEXT("the test camera sensor did not initialize under this RHI"));
        return false;
    }

    // A full queue of landed frames 0..Capacity-1: the capture of frame Capacity must first
    // export them (room-making), each export restoring its own frame's state. No capture made them, so
    // each gets the capture-time settings a capture would have recorded (a frame without is not exported).
    const int64 N = FReadbackRendezvous::QueueCapacity;
    for (int64 F = 0; F < N; ++F)
    {
        S->FakeQueue.Add(F, /*bLanded*/ true);
        S->GetFramePipelineForTest().RecordFrame(F);
    }

    FSensorTimingInfo Timing;
    Timing.FrameNumber = N;
    S->PerformCapture(Timing);

    TestTrue(TEXT("room-making exported the older frames first"), S->Gathered.Num() > 0 && S->Gathered[0] == 0);
    TestEqual(TEXT("frame N's passes rendered with frame N's state, not an exported frame's"),
              S->RenderedWithEnvironment.FindRef(N), N);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorBaseReadbackSlotTest,
    "RealisticSensors.CameraSensor.BaseReadbackSlotUnlessClassOptsOut", TestFlags)

bool FRSCameraSensorBaseReadbackSlotTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    auto Make = [&Fx](const TCHAR* Name, bool bReadsOwnPasses)
    {
        UTestPlainCameraSensor* S = NewObject<UTestPlainCameraSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->bReadsOwnPasses = bReadsOwnPasses;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    };

    UTestPlainCameraSensor* Plain = Make(TEXT("PlainCam"), false);
    TestEqual(TEXT("before init: no slot (no queue yet)"), Plain->ReadbackSlots().Num(), 0);
    Plain->InitializeSensor();
    if (!Plain->IsInitialized()) { AddError(TEXT("the plain camera sensor did not initialize")); return false; }
    const TArray<FReadbackQueueSlot> Slots = Plain->ReadbackSlots();
    if (TestEqual(TEXT("an initialized camera sensor has exactly its base readback slot"), Slots.Num(), 1))
    {
        TestNotNull(TEXT("...backed by a queue"), Slots[0].Queue);
        TestEqual(TEXT("...named 'image'"), Slots[0].Name, FString(TEXT("image")));
        TestTrue(TEXT("...and required"), Slots[0].bRequired);
    }
    TestTrue(TEXT("IsAsyncReadbackEnabled: the base queue is up"), Plain->IsAsyncReadbackEnabled());

    // It survives a resize (the queue is rebuilt, never dropped).
    TestTrue(TEXT("SetResolution outside a session is accepted"), Plain->SetResolution(32, 8));
    TestEqual(TEXT("after SetResolution: still one slot"), Plain->ReadbackSlots().Num(), 1);

    // The one way out: the sensor class reads its own passes.
    UTestPlainCameraSensor* Own = Make(TEXT("OwnPassesCam"), true);
    Own->InitializeSensor();
    if (!Own->IsInitialized()) { AddError(TEXT("the opt-out camera sensor did not initialize")); return false; }
    TestEqual(TEXT("a class that reads its own passes lists no base slot"), Own->ReadbackSlots().Num(), 0);

    // And no reflected property can take the slot away from a class that did not opt out.
    TestNull(TEXT("UCameraSensorBase has no bUseAsyncReadback property"),
        UCameraSensorBase::StaticClass()->FindPropertyByName(TEXT("bUseAsyncReadback")));

    Plain->ShutdownSensor();
    Own->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorRefusedReadbackTest,
    "RealisticSensors.CameraSensor.RefusedReadbackIsANamedDrop", TestFlags)

bool FRSCameraSensorRefusedReadbackTest::RunTest(const FString& Parameters)
{
    // A real camera sensor's base readback, refused at enqueue (no render-target resource), goes through
    // EnqueueSlotReadback to its rendezvous: each frame is a drop refused at enqueue, none unaccounted. The test
    // releases the render target's resource after InitializeSensor, so the enqueue is refused on any RHI: under NullRHI
    // it has none anyway, and on a GPU the release makes it so (the scene capture then skips the target too).
    constexpr int32 Frames = 5;
    // One "No render target resource" per refused enqueue, and the session's one LOST DATA line.
    RealisticSensorsTests::ExpectReadbackRefusals(*this, /*LostDataLines*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    UTestPlainCameraSensor* S = NewObject<UTestPlainCameraSensor>(Fx.HostActor, FName(TEXT("RefusedCam")));
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    S->InitializeSensor();
    if (!S->IsInitialized()) { AddError(TEXT("the plain camera sensor did not initialize")); return false; }
    S->DropRenderTargetResource();
    if (!TestNotNull(TEXT("precondition: the sensor has a render target"), S->GetRenderTarget())) { return false; }
    TestNull(TEXT("precondition: its resource is gone, so every enqueue is refused"),
        S->GetRenderTarget()->GameThread_GetRenderTargetResource());
    S->OnRecordingSessionStarted();
    int64 PreviousNs = INDEX_NONE;
    for (int32 Frame = 0; Frame < Frames; ++Frame)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
        PreviousNs = Timing.CaptureEndNs;
        S->PerformCapture(Timing);
    }
    S->OnRecordingSessionEnded();
    const FReadbackRendezvous::FStats& St = S->GetRendezvous().GetStats();
    TestEqual(TEXT("every capture counted"), St.FramesCaptured, (int64)Frames);
    TestEqual(TEXT("nothing exported (nothing was read back)"), St.FramesExported, (int64)0);
    TestEqual(TEXT("each frame a drop (incomplete)"), St.FramesDroppedIncomplete, (int64)Frames);
    TestEqual(TEXT("...refused at enqueue"), St.FramesRefusedAtEnqueue, (int64)Frames);
    TestEqual(TEXT("none UNACCOUNTED"), S->GetRendezvous().FramesUnaccounted(), (int64)0);
    S->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
