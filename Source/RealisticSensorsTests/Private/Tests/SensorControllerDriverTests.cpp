// USensorController on FSensorCaptureDriver (RS ADR-0039 step 3): the session rules a controller
// took from the world recorder when its own copy of the session code was deleted. One test per rule.
//
//   Controller.Driver.FoldersJudgedPerSession      a sensor registered on a Stopped controller has
//                                                  no folder and no refusal; both are settled when
//                                                  the session begins, against the controller's
//                                                  OutputPath of THAT session.
//   Controller.Driver.LeftSensorDoesNotRejoin      a sensor unregistered from a running controller
//                                                  session and registered again is a member the
//                                                  NEXT session takes; the session it left neither
//                                                  captures it nor opens or closes for it.
//   Controller.Driver.LeftMemberMayChangeMode      SetControlMode is refused for a sensor the running
//                                                  session HOLDS, not for a member outside it.
//   Controller.Driver.LeftMemberAloneIsNoCapture   a capture with no member the session could capture
//                                                  (the only one left and registered again) counts no
//                                                  frame and announces nothing.
//   Controller.Driver.StartFromPausedResumes       StartCapturing on a Paused controller resumes:
//                                                  the frame counter and the previous capture time
//                                                  are kept, the sinks are not told a second
//                                                  session started, no sensor has it reopened.
//   Controller.Driver.StopKeepsSensorsInitialized  StopCapturing ends the session (sensors close
//                                                  it, sinks are told) and does NOT shut the
//                                                  sensors down; the next StartCapturing reuses
//                                                  them and its frames start at 0 again.
//   Controller.Driver.MetadataFlushedBeforeCapture stale metadata is written before every capture,
//                                                  not only by the tick.
//   Controller.Driver.CaptureDoesNotInitialize     a capture never initializes a sensor: a member
//                                                  is initialized when the session begins or when
//                                                  it joins; one shut down under the session is
//                                                  skipped, with one Warning.
//   Controller.Driver.CaptureNowNeedsASession      CaptureNow on a Stopped controller (never
//                                                  started, or after a stop) is refused with a
//                                                  Warning: no capture, no frame counted, no
//                                                  OnCaptureComplete. Paused is a session.
//   Controller.Driver.CaptureCompleteAfterCounter  OnCaptureComplete fires once the capture is
//                                                  complete: the frame counter has moved on, and
//                                                  a handler that stops and starts the controller
//                                                  gets a session whose first frame is 0.
//   Controller.Driver.StateChangedPayloads         OnStateChanged at Start, Pause, Resume, Stop
//                                                  (and Start from Paused, Stop from Paused), with
//                                                  bIsCapturing; nothing for a refused or no-op call.
//   Controller.Driver.ActorDestroyedMidSession     the host actor destroyed while its controller
//                                                  captures: each sensor's session closed once,
//                                                  each sensor shut down once, one session end
//                                                  to the sinks.
//   Controller.Driver.RefusalReportedOnlyWhileSessionRuns
//                                                  list_sensors' `refused` names a controller's
//                                                  folder refusal while its session runs and is
//                                                  null once it stopped.
//   Controller.Driver.PendingRescansBeforeCapture  a capture in the tick an actor spawned dispatches
//                                                  its pending rescan first: rescans, then the
//                                                  metadata flush, then the capture.
//   Controller.Driver.StartLineCountsHeldSensors   the "Started capturing" line counts the sensors
//                                                  the session HOLDS, not the members; a session
//                                                  whose every member was refused says so (Warning).
//   Controller.Driver.StartLineNamesEveryMember    the line accounts for every member — held,
//                                                  refused, not initialized, not driven by this
//                                                  controller; no member is the plain Log line, and
//                                                  members that are all another owner's are no Warning.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Controller.Driver; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "../TestSessionSink.h"
#include "../TestControllerListener.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A Group sensor on the fixture's host, registered with its controller; it writes no config. */
    UTestSensor* GroupSensor(RealisticSensorsTests::FControllerFixture& Fx)
    {
        UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
        S->GetCommonSettings().bExportConfigMetadata = false;
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }

    void CaptureAt(RealisticSensorsTests::FControllerFixture& Fx, double WorldSeconds)
    {
        Fx.World->TimeSeconds = WorldSeconds;
        Fx.Controller->CaptureNow();
    }

    /** Every line a controller logs about a session start while in scope, by TEXT whatever its
     *  verbosity (the automation framework hands an expected message on demoted to Verbose).
     *  CanBeUsedOnMultipleThreads: GLog serializes to such a device inside the logging call. */
    struct FStartLineCapture : public FOutputDevice
    {
        FStartLineCapture() { GLog->AddOutputDevice(this); }
        virtual ~FStartLineCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if (FCString::Strstr(V, TEXT("Started capturing")))
            {
                FScopeLock Guard(&Lock);
                Lines.Add(V);
            }
        }
        FCriticalSection Lock;
        TArray<FString> Lines;
    };
}

// ----------------------------------------------------------------------------
// Folders and refusals belong to a session, not to a registration
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverFoldersPerSessionTest,
    "RealisticSensors.Controller.Driver.FoldersJudgedPerSession", TestFlags)

bool FRSControllerDriverFoldersPerSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    auto Host = [&Fx](const TCHAR* Name)
    {
        FActorSpawnParameters P;
        P.Name = FName(Name);
        AActor* A = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        A->Tags.Add(FName(TEXT("RS_Name=PerSessionTwin")));
        return A;
    };
    auto Sensor = [&Fx](AActor* H)
    {
        UTestSensor* S = NewObject<UTestSensor>(H, FName(TEXT("Cam")));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        S->GetCommonSettings().bExportConfigMetadata = false;
        H->AddInstanceComponent(S);
        S->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    };
    const FString RootA = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/ControllerDriver/RootA"));
    const FString RootB = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/ControllerDriver/RootB"));
    Fx.Controller->OutputPath = RootA;

    // Registered on a Stopped controller: nothing is judged yet (the one refusal below is the session's).
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 2);
    UTestSensor* A = Sensor(Host(TEXT("PerSessionHost_A")));
    UTestSensor* B = Sensor(Host(TEXT("PerSessionHost_B")));
    TestTrue(TEXT("Stopped: the second sensor on the folder is not refused yet"), Fx.Controller->FindFolderRefusal(B) == nullptr);
    TestFalse(TEXT("Stopped: the first sensor has no folder under the controller's output yet"),
        A->GetCommonSettings().OutputPath.StartsWith(RootA));

    Fx.Controller->StartCapturing();
    TestTrue(TEXT("session 1: the first sensor's folder is under the session's root"),
        A->GetCommonSettings().OutputPath.StartsWith(RootA));
    TestTrue(TEXT("session 1: the second sensor on the folder is refused"), Fx.Controller->FindFolderRefusal(B) != nullptr);
    TestTrue(TEXT("session 1: ...not the first"), Fx.Controller->FindFolderRefusal(A) == nullptr);
    TestFalse(TEXT("session 1: the refused sensor is not initialized"), B->IsInitialized());
    Fx.Controller->StopCapturing();

    // The next session is judged again, against the output path it starts with.
    Fx.Controller->OutputPath = RootB;
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("session 2: the first sensor's folder moved to the new root"),
        A->GetCommonSettings().OutputPath.StartsWith(RootB));
    TestTrue(TEXT("session 2: the second sensor is refused again"), Fx.Controller->FindFolderRefusal(B) != nullptr);
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A sensor that left a running session does not rejoin it
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverNoRejoinTest,
    "RealisticSensors.Controller.Driver.LeftSensorDoesNotRejoin", TestFlags)

bool FRSControllerDriverNoRejoinTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    Fx.Controller->StartCapturing();
    UTestSensor* S = GroupSensor(Fx);
    TestTrue(TEXT("precondition: it joined the running session"), S->IsInitialized() && Fx.Controller->GetSensorCount() == 1);

    const TScriptInterface<ISensorInterface> If(S);
    Fx.Controller->UnregisterSensor(If);
    TestEqual(TEXT("leaving closed the session for it"), S->SessionEndedCount, 1);
    const int32 SessionStartsBefore = S->SessionStartedCount;
    const FString PathBefore = S->GetCommonSettings().OutputPath;

    // Registered again: a member, for the NEXT session. Said as a Warning each time it registers
    // (twice below: Capturing, then Paused); Capture's own "is NOT captured" Warning does not repeat it.
    AddExpectedMessagePlain(TEXT("left the running recording session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    Fx.Controller->RegisterSensor(If);
    TestEqual(TEXT("it is a member again"), Fx.Controller->GetSensorCount(), 1);
    TestFalse(TEXT("...outside the session it left"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));
    CaptureAt(Fx, 1.0);
    TestEqual(TEXT("...not captured by it"), S->CaptureCount, 0);
    TestEqual(TEXT("...no session opened for it"), S->SessionStartedCount, SessionStartsBefore);
    TestEqual(TEXT("...its folder left alone"), S->GetCommonSettings().OutputPath, PathBefore);

    // Paused is still that session: taken out and registered again while Paused, it is kept out
    // of it again (a member outside the session leaves as a plain removal).
    Fx.Controller->PauseCapturing();
    Fx.Controller->UnregisterSensor(If);
    TestEqual(TEXT("Paused: removing a member outside the session closes nothing"), S->SessionEndedCount, 1);
    Fx.Controller->RegisterSensor(If);
    TestEqual(TEXT("Paused: a member again"), Fx.Controller->GetSensorCount(), 1);
    TestFalse(TEXT("Paused: still outside the session"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));
    TestEqual(TEXT("Paused: no session opened for it"), S->SessionStartedCount, SessionStartsBefore);

    Fx.Controller->StopCapturing();
    TestEqual(TEXT("the stop does not close a session it was not in"), S->SessionEndedCount, 1);

    // The next session takes it as any member — nothing registers it in between.
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("the next session takes it"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));
    TestEqual(TEXT("...and opens for it"), S->SessionStartedCount, SessionStartsBefore + 1);
    CaptureAt(Fx, 2.0);
    TestEqual(TEXT("...and captures it"), S->CaptureCount, 1);
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A member outside the running session is not "being recorded": it may change mode
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverLeftMemberModeTest,
    "RealisticSensors.Controller.Driver.LeftMemberMayChangeMode", TestFlags)

bool FRSControllerDriverLeftMemberModeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    Fx.Controller->StartCapturing();
    UTestSensor* Kept = GroupSensor(Fx);
    UTestSensor* Left = GroupSensor(Fx);
    const TScriptInterface<ISensorInterface> LeftIf(Left);
    Fx.Controller->UnregisterSensor(LeftIf);
    AddExpectedMessagePlain(TEXT("left the running recording session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    Fx.Controller->RegisterSensor(LeftIf);
    TestTrue(TEXT("precondition: one session sensor, one member outside the session"),
        Fx.Controller->GetCaptureDriver().IsSessionSensor(TScriptInterface<ISensorInterface>(Kept))
            && !Fx.Controller->GetCaptureDriver().IsSessionSensor(LeftIf) && Fx.Controller->GetSensorCount() == 2);

    // The session's own sensor is being recorded: refused, once.
    AddExpectedErrorPlain(TEXT("cannot change control mode while"), EAutomationExpectedErrorFlags::Contains, 1);
    Kept->SetControlMode(ESensorControlMode::Manual);
    TestTrue(TEXT("a session sensor's mode change is refused"), Kept->GetCommonSettings().ControlMode == ESensorControlMode::Group);

    // The member the session does not hold is recorded by nothing: the change goes through.
    Left->SetControlMode(ESensorControlMode::Manual);
    TestTrue(TEXT("a member outside the session may change mode"), Left->GetCommonSettings().ControlMode == ESensorControlMode::Manual);
    TestEqual(TEXT("...and leaves the controller's members with it"), Fx.Controller->GetSensorCount(), 1);
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A controller whose only member is outside the session has nothing to capture
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverLeftMemberAloneTest,
    "RealisticSensors.Controller.Driver.LeftMemberAloneIsNoCapture", TestFlags)

bool FRSControllerDriverLeftMemberAloneTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestControllerListener* Listener = NewObject<UTestControllerListener>();
    Listener->Listen(Fx.Controller);
    Fx.Controller->StartCapturing();
    UTestSensor* S = GroupSensor(Fx);
    CaptureAt(Fx, 1.0);
    TestEqual(TEXT("precondition: one capture, one frame"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(1));
    TestEqual(TEXT("precondition: announced once"), Listener->CompletedFrames.Num(), 1);

    // It leaves and registers again: a member, but no part of this session. A capture now has
    // nothing to capture, as with no member at all: no frame is counted, nothing is announced.
    const TScriptInterface<ISensorInterface> If(S);
    Fx.Controller->UnregisterSensor(If);
    AddExpectedMessagePlain(TEXT("left the running recording session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    Fx.Controller->RegisterSensor(If);
    CaptureAt(Fx, 1.5);
    CaptureAt(Fx, 2.0);
    TestEqual(TEXT("no frame is counted for a capture of nothing"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(1));
    TestEqual(TEXT("...and OnCaptureComplete does not fire"), Listener->CompletedFrames.Num(), 1);
    TestEqual(TEXT("...and the member outside the session is not captured"), S->CaptureCount, 1);

    // A sensor that joins the session gives it something to capture again: the next frame is 1.
    UTestSensor* Joined = GroupSensor(Fx);
    CaptureAt(Fx, 2.5);
    TestEqual(TEXT("a joined sensor is captured"), Joined->CaptureCount, 1);
    TestEqual(TEXT("...as the session's next frame"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(2));
    if (TestEqual(TEXT("...announced"), Listener->CompletedFrames.Num(), 2))
    {
        TestEqual(TEXT("...with frame number 1"), Listener->CompletedFrames[1], static_cast<int64>(1));
    }
    TestEqual(TEXT("...still without the member that left"), S->CaptureCount, 1);
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// StartCapturing from Paused resumes the session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverStartFromPausedTest,
    "RealisticSensors.Controller.Driver.StartFromPausedResumes", TestFlags)

bool FRSControllerDriverStartFromPausedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    RealisticSensorsTests::FScopedSessionCountingSink Sink(TEXT("rs_test_ctrl_paused"));
    Fx.Controller->Sinks = { Sink.Name };
    UTestSensor* S = GroupSensor(Fx);

    Fx.Controller->StartCapturing();
    CaptureAt(Fx, 1.0);
    CaptureAt(Fx, 1.5);
    const int32 SessionStartsBefore = S->SessionStartedCount;

    Fx.Controller->PauseCapturing();
    TestTrue(TEXT("precondition: Paused"), Fx.Controller->IsPaused());
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("StartCapturing from Paused: Capturing"), Fx.Controller->IsCapturing());
    TestEqual(TEXT("...the frame counter is kept"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(2));
    TestEqual(TEXT("...the sinks saw ONE session start"), Sink->Started, 1);
    TestEqual(TEXT("...the sensor was not initialized again"), S->InitializeCount, 1);
    TestEqual(TEXT("...and did not have a session opened again"), S->SessionStartedCount, SessionStartsBefore);

    CaptureAt(Fx, 2.5);
    if (TestEqual(TEXT("three captures"), S->ObservedTimings.Num(), 3))
    {
        TestEqual(TEXT("the capture after the resume continues the numbering"), S->ObservedTimings[2].FrameNumber, static_cast<int64>(2));
        TestEqual(TEXT("...and carries the MEASURED interval since the capture before the pause"),
            S->ObservedTimings[2].IntervalNs, 1000000000LL);
    }
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("one session end reached the sinks"), Sink->Ended, 1);
    return true;
}

// ----------------------------------------------------------------------------
// StopCapturing ends the session; it does not shut the sensors down
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverStopKeepsSensorsTest,
    "RealisticSensors.Controller.Driver.StopKeepsSensorsInitialized", TestFlags)

bool FRSControllerDriverStopKeepsSensorsTest::RunTest(const FString& Parameters)
{
    {
        RealisticSensorsTests::FControllerFixture Fx;
        RealisticSensorsTests::FScopedSessionCountingSink Sink(TEXT("rs_test_ctrl_stop"));
        Fx.Controller->Sinks = { Sink.Name };
        UTestSensor* S = GroupSensor(Fx);

        Fx.Controller->StartCapturing();
        CaptureAt(Fx, 1.0);
        CaptureAt(Fx, 1.5);
        Fx.Controller->StopCapturing();
        TestEqual(TEXT("StopCapturing: the sensor closed the session"), S->SessionEndedCount, 1);
        TestEqual(TEXT("...the sinks were told"), Sink->Ended, 1);
        TestEqual(TEXT("...and the sensor was NOT shut down"), S->ShutdownCount, 0);
        TestTrue(TEXT("...it stays initialized"), S->IsInitialized());
        TestEqual(TEXT("...Stopped"), Fx.Controller->GetCaptureState(), ESensorCaptureState::Stopped);

        TestEqual(TEXT("precondition: the first start initialized it and did not need to set its counter"), S->FrameCounterSets.Num(), 0);
        Fx.Controller->StartCapturing();
        TestEqual(TEXT("the next StartCapturing reuses it (no second init)"), S->InitializeCount, 1);
        // Before any capture: the reused sensor's OWN frame counter was put back to 0.
        if (TestEqual(TEXT("...and set its own frame counter once"), S->FrameCounterSets.Num(), 1))
        {
            TestEqual(TEXT("...to 0"), S->FrameCounterSets[0], static_cast<int64>(0));
        }
        TestEqual(TEXT("...the controller's frame counter restarts"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(0));
        CaptureAt(Fx, 3.0);
        if (TestEqual(TEXT("three captures over two sessions"), S->ObservedTimings.Num(), 3))
        {
            TestEqual(TEXT("the new session's first capture is frame 0"), S->ObservedTimings[2].FrameNumber, static_cast<int64>(0));
        }
        Fx.Controller->StopCapturing();
        TestEqual(TEXT("the second session was closed too"), S->SessionEndedCount, 2);
        ISensorInterface* Life = S;
        Life->ShutdownSensor();
    }

    // A camera sensor's own frame counter: a reused sensor's files start at 000000 in the new session.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestCameraSensor* Cam = NewObject<UTestCameraSensor>(Fx.HostActor);
        Cam->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Cam->GetCommonSettings().bExportConfigMetadata = false;
        Cam->GetCommonSettings().bExportFrameMetadata = false;
        Cam->ImageWidth = 16;
        Cam->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(Cam);
        Cam->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Cam));
        Fx.Controller->StartCapturing();
        if (!Cam->IsInitialized()) { AddError(TEXT("the test camera sensor did not initialize")); return false; }
        CaptureAt(Fx, 1.0);
        CaptureAt(Fx, 1.5);
        for (FReadbackEntrySnapshot& E : Cam->FakeQueue.Entries) { E.bComplete = true; }
        TestEqual(TEXT("camera precondition: its own frame counter is at the session's last frame"), Cam->GetOwnFrameCounter(), static_cast<int64>(1));
        Fx.Controller->StopCapturing();
        TestTrue(TEXT("camera: still initialized after StopCapturing"), Cam->IsInitialized());

        Fx.Controller->StartCapturing();
        TestEqual(TEXT("camera: its own frame counter is 0 again after the second StartCapturing, before any capture"),
            Cam->GetOwnFrameCounter(), static_cast<int64>(0));
        CaptureAt(Fx, 3.0);
        for (FReadbackEntrySnapshot& E : Cam->FakeQueue.Entries) { E.bComplete = true; }
        Fx.Controller->StopCapturing();
        const TArray<int64> Expected = { 0, 1, 0 };
        TestTrue(TEXT("camera: frames exported as 0, 1 and then 0 again in the second session"), Cam->Exported == Expected);
        ISensorInterface* Life = Cam;
        Life->ShutdownSensor();
    }
    return true;
}

// ----------------------------------------------------------------------------
// The metadata flush runs before every capture
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverFlushBeforeCaptureTest,
    "RealisticSensors.Controller.Driver.MetadataFlushedBeforeCapture", TestFlags)

bool FRSControllerDriverFlushBeforeCaptureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    Fx.Controller->StartCapturing();

    // No tick in between: CaptureNow can land after an event the tick flush has not seen.
    const int32 FlushesBefore = S->FlushMetadataCount;
    CaptureAt(Fx, 1.0);
    TestEqual(TEXT("precondition: captured"), S->CaptureCount, 1);
    TestEqual(TEXT("the metadata was flushed before the capture"), S->FlushCountAtLastCapture, FlushesBefore + 1);

    // The tick still flushes once whether it captures or not.
    Fx.Controller->PauseCapturing();
    const int32 FlushesPaused = S->FlushMetadataCount;
    Fx.Controller->TickComponent(0.016f, LEVELTICK_All, nullptr);
    TestEqual(TEXT("a Paused tick flushes once"), S->FlushMetadataCount, FlushesPaused + 1);
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A capture never initializes a sensor
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverCaptureDoesNotInitTest,
    "RealisticSensors.Controller.Driver.CaptureDoesNotInitialize", TestFlags)

bool FRSControllerDriverCaptureDoesNotInitTest::RunTest(const FString& Parameters)
{
    // In a session: a member shut down under it is not brought back by the next capture — it is
    // skipped, and named ONCE (a sensor that silently produces no frames is the failure to avoid).
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    Fx.Controller->StartCapturing();
    CaptureAt(Fx, 1.0);
    TestEqual(TEXT("precondition: initialized at session begin and captured"), S->InitializeCount * 10 + S->CaptureCount, 11);

    AddExpectedErrorPlain(TEXT("is NOT captured in this session: it is not initialized"), EAutomationExpectedErrorFlags::Contains, 1);
    ISensorInterface* Life = S;
    Life->ShutdownSensor();
    CaptureAt(Fx, 2.0);
    CaptureAt(Fx, 3.0);
    TestEqual(TEXT("the captures did not initialize it again"), S->InitializeCount, 1);
    TestEqual(TEXT("...and did not capture it"), S->CaptureCount, 1);
    TestEqual(TEXT("...the controller still counted its frames"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(3));
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// CaptureNow needs a session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverCaptureNowNeedsSessionTest,
    "RealisticSensors.Controller.Driver.CaptureNowNeedsASession", TestFlags)

bool FRSControllerDriverCaptureNowNeedsSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    UTestControllerListener* Listener = NewObject<UTestControllerListener>(Fx.HostActor);
    Listener->Listen(Fx.Controller);

    // One Warning per refused call, naming the controller's actor: never started, then after a stop.
    AddExpectedErrorPlain(*FString::Printf(TEXT("SensorController on %s: CaptureNow refused"), *Fx.HostActor->GetName()),
        EAutomationExpectedErrorFlags::Contains, 2);

    // Never started.
    CaptureAt(Fx, 1.0);
    TestEqual(TEXT("never started: the sensor is not initialized"), S->InitializeCount, 0);
    TestEqual(TEXT("never started: ...nor captured"), S->CaptureCount, 0);
    TestEqual(TEXT("never started: no frame counted"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(0));
    TestEqual(TEXT("never started: no OnCaptureComplete"), Listener->CompletedFrames.Num(), 0);

    // A session: CaptureNow captures, Capturing and Paused alike.
    Fx.Controller->StartCapturing();
    CaptureAt(Fx, 2.0);
    Fx.Controller->PauseCapturing();
    CaptureAt(Fx, 3.0);
    TestEqual(TEXT("in a session: captured while Capturing and while Paused"), S->CaptureCount, 2);
    TestEqual(TEXT("in a session: two OnCaptureComplete"), Listener->CompletedFrames.Num(), 2);

    // After a stop: the sensor is still initialized (stop is not shutdown) and is NOT captured.
    Fx.Controller->StopCapturing();
    TestTrue(TEXT("precondition: the sensor is still initialized after the stop"), S->IsInitialized());
    CaptureAt(Fx, 4.0);
    TestEqual(TEXT("after a stop: not captured"), S->CaptureCount, 2);
    TestEqual(TEXT("after a stop: the stopped session's frame count is not moved"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(2));
    TestEqual(TEXT("after a stop: no OnCaptureComplete"), Listener->CompletedFrames.Num(), 2);
    ISensorInterface* Life = S;
    Life->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// OnCaptureComplete fires after the capture is complete
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverCaptureCompleteTest,
    "RealisticSensors.Controller.Driver.CaptureCompleteAfterCounter", TestFlags)

bool FRSControllerDriverCaptureCompleteTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    UTestControllerListener* Listener = NewObject<UTestControllerListener>(Fx.HostActor);
    Listener->Listen(Fx.Controller);
    Fx.Controller->StartCapturing();

    CaptureAt(Fx, 1.0);
    CaptureAt(Fx, 1.5);
    if (TestEqual(TEXT("two broadcasts"), Listener->CompletedFrames.Num(), 2))
    {
        TestEqual(TEXT("the record is the captured frame's (0)"), Listener->CompletedFrames[0], static_cast<int64>(0));
        TestEqual(TEXT("...and the controller's counter has moved on inside the handler (1)"), Listener->CounterInsideHandler[0], static_cast<int64>(1));
        TestEqual(TEXT("second: frame 1"), Listener->CompletedFrames[1], static_cast<int64>(1));
        TestEqual(TEXT("second: counter 2"), Listener->CounterInsideHandler[1], static_cast<int64>(2));
    }

    // A handler that restarts the controller: the session it begins is not touched by the capture
    // that was finishing.
    bool bRestart = true;
    Listener->OnCaptureCompleteCode = [&Fx, &bRestart]()
    {
        if (bRestart)
        {
            bRestart = false;
            Fx.Controller->StopCapturing();
            Fx.Controller->StartCapturing();
        }
    };
    CaptureAt(Fx, 2.0);
    TestTrue(TEXT("the handler restarted the controller"), Fx.Controller->IsCapturing());
    TestEqual(TEXT("the new session has captured nothing yet"), Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(0));
    CaptureAt(Fx, 3.0);
    if (TestEqual(TEXT("four captures"), S->ObservedTimings.Num(), 4))
    {
        TestEqual(TEXT("the new session's first frame is 0"), S->ObservedTimings[3].FrameNumber, static_cast<int64>(0));
        TestEqual(TEXT("...with no interval"), S->ObservedTimings[3].IntervalNs, 0LL);
    }
    Listener->OnCaptureCompleteCode = nullptr;
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// OnStateChanged: when, and with what
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverStateChangedTest,
    "RealisticSensors.Controller.Driver.StateChangedPayloads", TestFlags)

bool FRSControllerDriverStateChangedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    GroupSensor(Fx);
    UTestControllerListener* Listener = NewObject<UTestControllerListener>(Fx.HostActor);
    Listener->Listen(Fx.Controller);
    auto Seen = [Listener]()
    {
        FString Out;
        for (const bool b : Listener->StateChanges) { Out += b ? TEXT("1") : TEXT("0"); }
        return Out;
    };

    // Calls that change nothing broadcast nothing.
    Fx.Controller->StopCapturing();
    Fx.Controller->PauseCapturing();
    Fx.Controller->ResumeCapturing();
    TestEqual(TEXT("Stopped: Stop / Pause / Resume are no-ops"), Seen(), FString(TEXT("")));

    Fx.Controller->StartCapturing();
    TestEqual(TEXT("Start: true"), Seen(), FString(TEXT("1")));
    Fx.Controller->StartCapturing();
    Fx.Controller->ResumeCapturing();
    TestEqual(TEXT("Capturing: Start / Resume are no-ops"), Seen(), FString(TEXT("1")));
    Fx.Controller->PauseCapturing();
    TestEqual(TEXT("Pause: false"), Seen(), FString(TEXT("10")));
    Fx.Controller->PauseCapturing();
    TestEqual(TEXT("Paused: Pause is a no-op"), Seen(), FString(TEXT("10")));
    Fx.Controller->ResumeCapturing();
    TestEqual(TEXT("Resume: true"), Seen(), FString(TEXT("101")));
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("Stop: false"), Seen(), FString(TEXT("1010")));

    Fx.Controller->StartCapturing();
    Fx.Controller->PauseCapturing();
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("Start, Pause, Start from Paused: true, false, true"), Seen(), FString(TEXT("1010101")));
    Fx.Controller->PauseCapturing();
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("Pause, Stop from Paused: false, false"), Seen(), FString(TEXT("101010100")));

    // A refused start changes no state.
    AddExpectedErrorPlain(TEXT("StartCapturing refused - CaptureInterval"), EAutomationExpectedErrorFlags::Contains, 1);
    Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
    Fx.Controller->CaptureInterval = 0.0f;
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("a refused start broadcasts nothing"), Seen(), FString(TEXT("101010100")));
    return true;
}

// ----------------------------------------------------------------------------
// The host actor is destroyed while its controller captures
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverActorDestroyedTest,
    "RealisticSensors.Controller.Driver.ActorDestroyedMidSession", TestFlags)

bool FRSControllerDriverActorDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    RealisticSensorsTests::FScopedSessionCountingSink Sink(TEXT("rs_test_ctrl_destroy"));
    Fx.Controller->Sinks = { Sink.Name };
    UTestSensor* A = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    UTestSensor* B = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    A->GetCommonSettings().bExportConfigMetadata = false;
    B->GetCommonSettings().bExportConfigMetadata = false;

    // The real path: BeginPlay registers the sensors and auto-starts the controller, in whatever
    // order the components begin play; destroying the actor runs every component's EndPlay.
    Fx.HostActor->DispatchBeginPlay();
    if (!TestTrue(TEXT("precondition: the controller auto-started with both sensors in its session"),
            Fx.Controller->IsCapturing() && Fx.Controller->GetSensorCount() == 2 && A->IsInitialized() && B->IsInitialized()))
    {
        return false;
    }
    CaptureAt(Fx, 1.0);
    TestEqual(TEXT("precondition: both captured"), A->CaptureCount + B->CaptureCount, 2);
    TestEqual(TEXT("precondition: one session start reached the sinks"), Sink->Started, 1);

    Fx.HostActor->Destroy();
    TestEqual(TEXT("sensor A: its session was closed exactly once"), A->SessionEndedCount, 1);
    TestEqual(TEXT("sensor B: its session was closed exactly once"), B->SessionEndedCount, 1);
    TestEqual(TEXT("sensor A: shut down exactly once"), A->ShutdownCount, 1);
    TestEqual(TEXT("sensor B: shut down exactly once"), B->ShutdownCount, 1);
    TestEqual(TEXT("the sinks saw one session end"), Sink->Ended, 1);
    return true;
}

// ----------------------------------------------------------------------------
// A controller's folder refusal is reported only while its session runs
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverRefusalReportTest,
    "RealisticSensors.Controller.Driver.RefusalReportedOnlyWhileSessionRuns", TestFlags)

bool FRSControllerDriverRefusalReportTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    auto Twin = [&Fx](const TCHAR* HostName)
    {
        FActorSpawnParameters P;
        P.Name = FName(HostName);
        AActor* H = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        H->Tags.Add(FName(TEXT("RS_Name=ReportTwin")));
        UTestSensor* S = NewObject<UTestSensor>(H, FName(TEXT("Cam")));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().TargetController = Fx.Controller;   // how the reply finds its controller
        H->AddInstanceComponent(S);
        S->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return H;
    };
    /** list_sensors(actor_id): 1 = `refused` is an object, 0 = it is null, -1 = no such reply. */
    auto Refused = [Api](const AActor* Host) -> int32
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("list_sensors"), P, Code, Msg);
        const TArray<TSharedPtr<FJsonValue>>* Sensors = nullptr;
        if (!R.IsValid() || !R->TryGetArrayField(TEXT("sensors"), Sensors) || Sensors->Num() != 1) { return -1; }
        const TSharedPtr<FJsonValue> Field = (*Sensors)[0]->AsObject()->TryGetField(TEXT("refused"));
        return !Field.IsValid() ? -1 : (Field->Type == EJson::Object ? 1 : 0);
    };

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    Twin(TEXT("ReportTwin_A"));
    const AActor* HostB = Twin(TEXT("ReportTwin_B"));
    TestEqual(TEXT("Stopped, before any session: refused is null"), Refused(HostB), 0);
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("Capturing: refused names the refusal"), Refused(HostB), 1);
    Fx.Controller->PauseCapturing();
    TestEqual(TEXT("Paused: still reported (the session runs)"), Refused(HostB), 1);
    Fx.Controller->StopCapturing();
    TestEqual(TEXT("Stopped: refused is null again"), Refused(HostB), 0);
    return true;
}

// ----------------------------------------------------------------------------
// Pending late-spawn rescans are dispatched before a controller capture
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverRescansBeforeCaptureTest,
    "RealisticSensors.Controller.Driver.PendingRescansBeforeCapture", TestFlags)

bool FRSControllerDriverRescansBeforeCaptureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    S->GetCommonSettings().bExportConfigMetadata = false;
    FSensorInterfaceUtils::RegisterSensorWithControllers(S);   // what its BeginPlay does: the world's sensor list AND the controller
    Fx.Controller->StartCapturing();

    // An actor spawns and the controller captures before the next world tick start, where the
    // deferred rescan would otherwise be dispatched.
    const AActor* Late = Fx.World->SpawnActor<AActor>();
    TestFalse(TEXT("precondition: the spawn's rescan is still pending"), S->RescannedActors.Contains(Late));
    CaptureAt(Fx, 1.0);
    TestEqual(TEXT("precondition: captured"), S->CaptureCount, 1);
    TestTrue(TEXT("the capture dispatched the pending rescan"), S->RescannedActors.Contains(Late));
    TestEqual(TEXT("...before the sensor captured"), S->RescansSeenAtLastCapture, S->RescannedActors.Num());
    TestEqual(TEXT("...and before the metadata flush that precedes the capture"), S->RescansSeenAtLastFlush, S->RescannedActors.Num());
    TestTrue(TEXT("...which did run before the capture"), S->FlushCountAtLastCapture > 0);
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// The session-start line counts what the session holds
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverStartLineTest,
    "RealisticSensors.Controller.Driver.StartLineCountsHeldSensors", TestFlags)

bool FRSControllerDriverStartLineTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    // A second controller on its own actor, exporting under the same root: its sensor's folder is
    // the one the first controller's running session holds.
    AActor* OtherActor = Fx.World->SpawnActor<AActor>();
    USensorController* Other = NewObject<USensorController>(OtherActor);
    OtherActor->AddInstanceComponent(Other);
    Other->RegisterComponent();
    const FString Root = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/ControllerDriver/StartLine"));
    Fx.Controller->OutputPath = Root;
    Other->OutputPath = Root;

    auto Twin = [&Fx](const TCHAR* HostName, USensorController* Controller)
    {
        FActorSpawnParameters P;
        P.Name = FName(HostName);
        AActor* H = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        H->Tags.Add(FName(TEXT("RS_Name=StartLineTwin")));
        UTestSensor* S = NewObject<UTestSensor>(H, FName(TEXT("Cam")));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().TargetController = Controller;
        H->AddInstanceComponent(S);
        S->RegisterComponent();
        Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    };
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 2);
    UTestSensor* A = Twin(TEXT("StartLineHost_A"), Fx.Controller);
    UTestSensor* B = Twin(TEXT("StartLineHost_B"), Fx.Controller);   // A's folder, same session: refused
    UTestSensor* C = Twin(TEXT("StartLineHost_C"), Other);           // A's folder, held by the other session: refused

    // Two members, one held.
    {
        FStartLineCapture Log;
        Fx.Controller->StartCapturing();
        TestTrue(TEXT("precondition: the first sensor is held"), A->IsInitialized() && Fx.Controller->FindFolderRefusal(A) == nullptr);
        TestTrue(TEXT("precondition: the second is refused"), Fx.Controller->FindFolderRefusal(B) != nullptr);
        TestEqual(TEXT("one start line"), Log.Lines.Num(), 1);
        if (Log.Lines.Num() == 1)
        {
            TestTrue(FString::Printf(TEXT("it counts the ONE sensor the session holds, of two members: '%s'"), *Log.Lines[0]),
                Log.Lines[0].Contains(TEXT("Started capturing 1 of 2 sensors (1 refused, 0 not initialized, 0 not driven by this controller)")));
        }
    }

    // One member, refused: the session holds nothing, and says that instead.
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    {
        FStartLineCapture Log;
        Other->StartCapturing();
        TestTrue(TEXT("precondition: the other controller's only sensor is refused"), Other->FindFolderRefusal(C) != nullptr);
        TestFalse(TEXT("precondition: ...and not initialized"), C->IsInitialized());
        TestEqual(TEXT("one start line"), Log.Lines.Num(), 1);
        if (Log.Lines.Num() == 1)
        {
            TestTrue(FString::Printf(TEXT("it says the session holds no sensor: '%s'"), *Log.Lines[0]),
                Log.Lines[0].Contains(TEXT("the session holds NO sensor (of 1: 1 refused, 0 not initialized, 0 not driven by this controller): this session records nothing")));
            TestFalse(FString::Printf(TEXT("...and claims no sensor count: '%s'"), *Log.Lines[0]),
                Log.Lines[0].Contains(TEXT("Started capturing 1 ")));
        }
    }
    Other->StopCapturing();
    Fx.Controller->StopCapturing();

    // Every member held: the line is the plain count.
    Fx.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(B));
    {
        FStartLineCapture Log;
        Fx.Controller->StartCapturing();
        TestEqual(TEXT("one start line"), Log.Lines.Num(), 1);
        if (Log.Lines.Num() == 1)
        {
            TestTrue(FString::Printf(TEXT("every member held: '%s'"), *Log.Lines[0]),
                Log.Lines[0].Contains(TEXT("Started capturing 1 sensors,")));
        }
    }
    Fx.Controller->StopCapturing();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerDriverStartLineMembersTest,
    "RealisticSensors.Controller.Driver.StartLineNamesEveryMember", TestFlags)

bool FRSControllerDriverStartLineMembersTest::RunTest(const FString& Parameters)
{
    // One start line each, by TEXT; none of them may be the Warning except where said: an
    // unexpected Warning's text is in the line the test prints.
    auto StartLine = [this](USensorController* Controller, const TCHAR* What) -> FString
    {
        FStartLineCapture Log;
        Controller->StartCapturing();
        TestEqual(FString::Printf(TEXT("%s: one start line"), What), Log.Lines.Num(), 1);
        return Log.Lines.Num() == 1 ? Log.Lines[0] : FString();
    };
    auto Member = [](RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, ESensorControlMode Mode)
    {
        UTestSensor* S = NewObject<UTestSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = false;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    };

    // No member: the plain line, at Log (members may join a running session).
    {
        RealisticSensorsTests::FControllerFixture Fx;
        const FString Line = StartLine(Fx.Controller, TEXT("no member"));
        TestTrue(FString::Printf(TEXT("no member: the plain count: '%s'"), *Line), Line.Contains(TEXT("Started capturing 0 sensors,")));
        TestFalse(FString::Printf(TEXT("no member: not the nothing-recorded line: '%s'"), *Line), Line.Contains(TEXT("holds NO sensor")));
        Fx.Controller->StopCapturing();
    }

    // Members that are all another owner's (World mode: the world recorder drives them): this
    // session holds none, and that is no fault — a Log line that says whose they are, no Warning.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        Member(Fx, TEXT("WorldA"), ESensorControlMode::World);
        Member(Fx, TEXT("WorldB"), ESensorControlMode::World);
        const FString Line = StartLine(Fx.Controller, TEXT("not driven"));
        TestTrue(FString::Printf(TEXT("not driven: every member accounted for: '%s'"), *Line),
            Line.Contains(TEXT("Started capturing 0 of 2 sensors (0 refused, 0 not initialized, 2 not driven by this controller)")));
        TestFalse(FString::Printf(TEXT("not driven: not the nothing-recorded Warning: '%s'"), *Line), Line.Contains(TEXT("holds NO sensor")));
        Fx.Controller->StopCapturing();
    }

    // Mixed: one held, one whose initialization does not take, one another owner's. The three
    // reasons are counted apart, and the parts add up to the members.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* Held = Member(Fx, TEXT("MixedHeld"), ESensorControlMode::Group);
        UTestSensor* Dead = Member(Fx, TEXT("MixedDead"), ESensorControlMode::Group);
        Dead->bInitializeFails = true;
        Member(Fx, TEXT("MixedWorld"), ESensorControlMode::World);
        const FString Line = StartLine(Fx.Controller, TEXT("mixed"));
        TestTrue(TEXT("mixed: precondition, one member held and one not initialized"), Held->IsInitialized() && !Dead->IsInitialized());
        TestTrue(FString::Printf(TEXT("mixed: every member accounted for: '%s'"), *Line),
            Line.Contains(TEXT("Started capturing 1 of 3 sensors (0 refused, 1 not initialized, 1 not driven by this controller)")));
        Fx.Controller->StopCapturing();
    }

    // Its only own sensor does not initialize: nothing is recorded though the session has a sensor
    // to record — the Warning, with no refusal claimed.
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* Dead = Member(Fx, TEXT("OnlyDead"), ESensorControlMode::Group);
        Dead->bInitializeFails = true;
        Member(Fx, TEXT("OnlyWorld"), ESensorControlMode::World);
        const FString Line = StartLine(Fx.Controller, TEXT("nothing held"));
        TestTrue(FString::Printf(TEXT("nothing held: says so, and why: '%s'"), *Line),
            Line.Contains(TEXT("the session holds NO sensor (of 2: 0 refused, 1 not initialized, 1 not driven by this controller): this session records nothing")));
        Fx.Controller->StopCapturing();
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
