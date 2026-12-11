// FSensorCaptureDriver's owner seam (RS ADR-0039 decision 3).
//
// PURPOSE
// The driver asks its owner two things: which sensors it drives, and what is extra around a capture
// and a stop. Every session behaviour is covered through the world recorder
// (RealisticSensors.WorldSubsystem.*, .Export.*, .CaptureTime.*); what had no test is the seam itself:
//   CaptureDriver.HooksAroundEachCapture       one capture calls BeforeSensorsCapture, then each driven
//                                              member's PerformCapture followed AT ONCE by its
//                                              AfterSensorCaptured (last registered first; the next
//                                              member has not captured yet), then AfterSensorsCapture,
//                                              and only then moves the frame number; the cost handed to
//                                              the hook is the measured span of that member's capture;
//                                              what the before-hook writes into the timing record
//                                              reaches the members; a member the owner does not drive
//                                              is neither captured nor reported.
//   CaptureDriver.SessionActiveInsideStopHook  EndSession closes the session in every session sensor,
//                                              tells the sinks, and only then calls BeforeSessionStops,
//                                              with the session still reading as active; it is inactive
//                                              when EndSession returns (the owner's own teardown runs in
//                                              the hook).
//   CaptureDriver.SessionMembershipIsRecorded  who closes a session is the set the driver RECORDED when
//                                              it took each sensor in, not the sensor's mode at the end:
//                                              a member whose mode was written to an undriven one
//                                              mid-session is still closed at session end, and a member
//                                              the session never took in is not closed when it leaves.
//   CaptureDriver.CaptureFollowsRecordedSession the same recorded set decides who is CAPTURED: a
//                                              member whose mode was written to a driven one
//                                              mid-session is not captured, and a session sensor shut
//                                              down under the session is skipped — each named in ONE
//                                              Warning per session; a session sensor whose mode was
//                                              written to an undriven one is still captured.
//   CaptureDriver.UninitializedSensorThatLeftDoesNotRejoin
//                                              ...and not its initialized state: a session sensor whose
//                                              InitializeSensor failed (never initialized, so never
//                                              shut down) that unregisters and registers again is kept
//                                              out of that session too, and taken by the next.
//   CaptureDriver.ShutDownSensorThatLeftDoesNotRejoin
//                                              "left the session" is the RECORDED set too: a session
//                                              sensor that shut down BEFORE it unregistered (which
//                                              left the session) and registers again is kept out
//                                              of that session, and taken by the next. Both owners.
//   CaptureDriver.UsedFolder.OlderFramesWarnOnce
//                                              a session that starts at frame 0 in folders that already hold
//                                              frame files of an earlier recording (two sensors' folders and
//                                              the owner's own frame folder) says ONE Warning naming how many
//                                              and the first; folders holding only non-frame files
//                                              (sensor_config.json) say nothing.
//   CaptureDriver.UsedFolder.WhatIsAFrameFile
//                                              HoldsFrameFiles, which also decides the world recorder's
//                                              used-folder refusal: a six-digit file name is a frame, at any
//                                              depth; five digits, digits and a letter, and a FOLDER named
//                                              by six digits are not.
//
// And one world-recorder reply that rides the same capture path:
//   WorldSubsystem.CaptureManual.NestedCaptureRefused
//                                              a `capture` asked for from inside a capture is refused
//                                              with an error; it does not answer with the number of
//                                              the frame before the capture under way.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CaptureDriver; Quit"

#include "Misc/AutomationTest.h"
#include "../TestSensor.h"
#include "../TestSessionSink.h"
#include "../TestWorldHelpers.h"
#include "Control/SensorCaptureDriver.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorSink.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** An owner that drives every sensor but NotDriven, and writes down what the driver calls. */
    struct FRecordingDriverOwner : ISensorCaptureDriverOwner
    {
        const FSensorCaptureDriver* Driver = nullptr;
        const UObject* NotDriven = nullptr;
        /** Every test sensor of the fixture: an event records the captures the OTHERS have made so far. */
        TArray<const UTestSensor*> AllSensors;
        TArray<FString> Events;
        /** Sensor object -> the CostMs its AfterSensorCaptured was last given. */
        TMap<const UObject*, double> LastCostMs;
        /** The session's sink, when a test gave it one: the stop event records its session-end count. */
        const RealisticSensorsTests::FSessionCountingSink* Sink = nullptr;
        /** The owner's own frame folders, below the session root (GetOwnFrameFolders). */
        TArray<FString> OwnFrameFolders;

        virtual bool DrivesSensor(ISensorInterface& Sensor) const override
        {
            return Cast<UObject>(&Sensor) != NotDriven;
        }
        virtual FString GetCaptureDriverLogName() const override { return TEXT("CaptureDriverTest"); }
        virtual const TCHAR* GetCapturePoint() const override { return TEXT("test"); }
        virtual ERsNameOwner GetNameOwner() const override { return ERsNameOwner::Controller; }
        virtual void GetOwnFrameFolders(const FString& InSessionRoot, TArray<FString>& OutFolders) const override
        {
            for (const FString& Folder : OwnFrameFolders) { OutFolders.Add(InSessionRoot / Folder); }
        }
        virtual void BeforeSensorsCapture(FSensorTimingInfo& Timing) override
        {
            Events.Add(FString::Printf(TEXT("before frame=%lld counter=%lld"), Timing.FrameNumber, Driver->GetFrameNumber()));
            Timing.bSynchronous = true;   // the driver was given false: the members must see this write
        }
        virtual void AfterSensorCaptured(ISensorInterface& Sensor, UObject* SensorObject, bool bCaptured, double CostMs) override
        {
            const UTestSensor* Test = Cast<UTestSensor>(SensorObject);
            int32 OthersCaptures = 0;
            for (const UTestSensor* Other : AllSensors)
            {
                OthersCaptures += (Other != Test) ? Other->CaptureCount : 0;
            }
            LastCostMs.Add(SensorObject, CostMs);
            Events.Add(FString::Printf(TEXT("sensor %s captured=%d captures=%d others=%d"),
                *GetNameSafe(SensorObject), bCaptured ? 1 : 0, Test ? Test->CaptureCount : -1, OthersCaptures));
        }
        virtual void AfterSensorsCapture(const FSensorTimingInfo& Timing) override
        {
            Events.Add(FString::Printf(TEXT("after frame=%lld counter=%lld"), Timing.FrameNumber, Driver->GetFrameNumber()));
        }
        virtual void BeforeSessionStops() override
        {
            int32 Ended = 0;
            for (const UTestSensor* Sensor : AllSensors)
            {
                Ended += Sensor->SessionEndedCount;
            }
            Events.Add(FString::Printf(TEXT("stops active=%d sensors_ended=%d sinks_ended=%d"),
                Driver->IsSessionActive() ? 1 : 0, Ended, Sink ? Sink->Ended : -1));
        }
    };

    FString DriverTestRoot(const TCHAR* Name)
    {
        return FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), Name);
    }

    /** The used-folder Warning's text (FSensorCaptureDriver::BeginSession). */
    const TCHAR* const OlderFramesText = TEXT("already hold frames of an earlier recording");

    /** Two sensors of one owner, each with its folder, and the owner's own frame folder "Tracked". */
    struct FUsedFolderRig
    {
        RealisticSensorsTests::FControllerFixture Fx;
        FSensorCaptureDriver Driver;
        FRecordingDriverOwner Owner;
        UTestSensor* First = nullptr;
        UTestSensor* Second = nullptr;
        FString Root;
        TArray<FName> Sinks = { FName(RS::FileSinkName) };

        explicit FUsedFolderRig(const TCHAR* Name)
        {
            if (!Fx.World) { return; }
            First = Fx.SpawnSensorOnHost(ESensorControlMode::World);
            Second = Fx.SpawnSensorOnHost(ESensorControlMode::World);
            Owner.Driver = &Driver;
            Owner.AllSensors = { First, Second };
            Owner.OwnFrameFolders = { TEXT("Tracked") };
            Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(First));
            Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(Second));
            Root = DriverTestRoot(Name);
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
        }
        ~FUsedFolderRig()
        {
            if (Driver.IsSessionActive()) { Driver.EndSession(Owner, Sinks, Fx.HostActor); }
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
        }
        /** One session, begun and ended; the used-folder lines it said. */
        int32 Session()
        {
            RealisticSensorsTests::FTextCapture Older(OlderFramesText);
            Driver.BeginSession(Owner, Root, TEXT("used-folder"), Fx.World->GetTimeSeconds(), Sinks, Fx.HostActor);
            Driver.EndSession(Owner, Sinks, Fx.HostActor);
            return Older.Num();
        }
        static void Write(const FString& File) { FFileHelper::SaveStringToFile(TEXT("x"), *File); }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverHooksAroundEachCaptureTest,
    "RealisticSensors.CaptureDriver.HooksAroundEachCapture", TestFlags)

bool FRSCaptureDriverHooksAroundEachCaptureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("no world")); return false; }

    // Three sensors on one actor; their component names differ, so their session folders do too.
    UTestSensor* First = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    UTestSensor* Second = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    UTestSensor* Other = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    // First's capture has a known minimum wall cost; the others return at once.
    constexpr float SleepSeconds = 0.05f;
    First->CaptureSleepSeconds = SleepSeconds;

    FSensorCaptureDriver Driver;
    FRecordingDriverOwner Owner;
    Owner.Driver = &Driver;
    Owner.NotDriven = Other;
    Owner.AllSensors = { First, Second, Other };

    TestTrue(TEXT("first added"), Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(First)));
    TestTrue(TEXT("second added"), Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(Second)));
    TestTrue(TEXT("the undriven one is a member too"), Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(Other)));
    TestFalse(TEXT("a member is not added twice"), Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(First)));

    const FString Root = DriverTestRoot(TEXT("CaptureDriverHooks"));
    IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    const TArray<FName> Sinks = { FName(RS::FileSinkName) };
    const int32 Initialized = Driver.BeginSession(Owner, Root, TEXT("driver-test"), Fx.World->GetTimeSeconds(),
        Sinks, Fx.HostActor);
    TestEqual(TEXT("the two driven members were initialized"), Initialized, 2);
    TestFalse(TEXT("the undriven member was not initialized"), Other->IsInitialized());
    TestEqual(TEXT("no hook runs at session start"), Owner.Events.Num(), 0);

    const double FirstCaptureSeconds = Fx.World->GetTimeSeconds();
    Driver.Capture(Owner, FirstCaptureSeconds, /*bSynchronous*/ false);

    // `others` is what tells interleaved from batched: when Second's hook runs, First has not captured.
    const TArray<FString> Expected = {
        TEXT("before frame=0 counter=0"),
        FString::Printf(TEXT("sensor %s captured=1 captures=1 others=0"), *Second->GetName()),   // last registered first
        FString::Printf(TEXT("sensor %s captured=1 captures=1 others=1"), *First->GetName()),
        TEXT("after frame=0 counter=0"),
    };
    TestEqual(TEXT("hook calls of one capture, in order"), FString::Join(Owner.Events, TEXT(" | ")), FString::Join(Expected, TEXT(" | ")));
    TestEqual(TEXT("the frame number moved on after the last hook"), Driver.GetFrameNumber(), static_cast<int64>(1));
    TestEqual(TEXT("the undriven member was not captured"), Other->CaptureCount, 0);
    TestTrue(TEXT("the before-hook's write into the timing record reached the members"),
        First->LastObservedTimingInfo.bSynchronous && Second->LastObservedTimingInfo.bSynchronous);

    // The cost is the measured span of THAT member's PerformCapture: First slept SleepSeconds inside
    // it. Half the sleep is the bound (a sleep may return a timer tick early), and Second, which did
    // not sleep, must have cost less than First — so a constant, or the two swapped, fails.
    const double FirstCostMs = Owner.LastCostMs.FindRef(First);
    const double SecondCostMs = Owner.LastCostMs.FindRef(Second);
    const double BoundMs = 0.5 * SleepSeconds * 1000.0;
    TestTrue(FString::Printf(TEXT("the sleeping member's cost (%.2f ms) covers its capture (>= %.0f ms)"), FirstCostMs, BoundMs),
        FirstCostMs >= BoundMs);
    TestTrue(FString::Printf(TEXT("the other member's cost (%.2f ms) is its own (>= 0, below the sleeping member's %.2f ms)"), SecondCostMs, FirstCostMs),
        SecondCostMs >= 0.0 && SecondCostMs < FirstCostMs);

    Owner.Events.Reset();
    Fx.World->TimeSeconds += 0.1;
    Driver.Capture(Owner, Fx.World->GetTimeSeconds(), /*bSynchronous*/ false);
    TestEqual(TEXT("second capture: four hook calls"), Owner.Events.Num(), 4);
    if (Owner.Events.Num() == 4)
    {
        TestEqual(TEXT("second capture: before sees frame 1"), Owner.Events[0], FString(TEXT("before frame=1 counter=1")));
        TestEqual(TEXT("second capture: after sees frame 1"), Owner.Events[3], FString(TEXT("after frame=1 counter=1")));
    }
    TestEqual(TEXT("second capture: the interval is the measured world advance"),
        First->LastObservedTimingInfo.IntervalNs,
        FSensorTimingInfo::WorldSecondsToNs(Fx.World->GetTimeSeconds()) - FSensorTimingInfo::WorldSecondsToNs(FirstCaptureSeconds));
    TestTrue(TEXT("second capture: the interval is not zero"), First->LastObservedTimingInfo.IntervalNs > 0);

    Driver.EndSession(Owner, Sinks, Fx.HostActor);
    IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverSessionActiveInsideStopHookTest,
    "RealisticSensors.CaptureDriver.SessionActiveInsideStopHook", TestFlags)

bool FRSCaptureDriverSessionActiveInsideStopHookTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("no world")); return false; }

    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    FSensorCaptureDriver Driver;
    FRecordingDriverOwner Owner;
    Owner.Driver = &Driver;
    Owner.AllSensors = { Sensor };
    Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(Sensor));

    const FString Root = DriverTestRoot(TEXT("CaptureDriverStop"));
    IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    RealisticSensorsTests::FScopedSessionCountingSink CountingSink(TEXT("rs_test_driver_stop"));
    Owner.Sink = &CountingSink.Sink.Get();
    const TArray<FName> Sinks = { FName(RS::FileSinkName), CountingSink.Name };
    TestFalse(TEXT("no session before BeginSession"), Driver.IsSessionActive());
    Driver.BeginSession(Owner, Root, TEXT("driver-stop"), Fx.World->GetTimeSeconds(), Sinks, Fx.HostActor);
    TestTrue(TEXT("active after BeginSession"), Driver.IsSessionActive());
    Driver.Capture(Owner, Fx.World->GetTimeSeconds(), false);

    Owner.Events.Reset();
    TestTrue(TEXT("EndSession: exports flushed"), Driver.EndSession(Owner, Sinks, Fx.HostActor));
    TestEqual(TEXT("EndSession called the stop hook once, after the sensor closed the session and the sinks were told it ended, with the session still active"),
        FString::Join(Owner.Events, TEXT(" | ")), FString(TEXT("stops active=1 sensors_ended=1 sinks_ended=1")));
    TestEqual(TEXT("the sinks were told once"), CountingSink->Ended, 1);
    TestEqual(TEXT("EndSession closed the session in the sensor exactly once"), Sensor->SessionEndedCount, 1);
    TestFalse(TEXT("inactive once EndSession returned"), Driver.IsSessionActive());
    TestEqual(TEXT("the stopped session keeps its frame count"), Driver.GetFrameNumber(), static_cast<int64>(1));
    TestEqual(TEXT("the stopped session keeps its root"), Driver.GetSessionRoot(), Root);
    TestTrue(TEXT("the sensor stays initialized (stop is not shutdown)"), Sensor->IsInitialized());

    IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverSessionMembershipTest,
    "RealisticSensors.CaptureDriver.SessionMembershipIsRecorded", TestFlags)

bool FRSCaptureDriverSessionMembershipTest::RunTest(const FString& Parameters)
{
    // The driver alone: a member its owner does not drive (a World sensor registered with a controller, which
    // the world recorder drives) is not in the session, so leaving it closes nothing — its real
    // driver closes it, once.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        if (!Fx.World) { AddError(TEXT("no world")); return false; }
        UTestSensor* Driven = Fx.SpawnSensorOnHost(ESensorControlMode::World);
        UTestSensor* Other = Fx.SpawnSensorOnHost(ESensorControlMode::World);
        Driven->GetCommonSettings().bExportConfigMetadata = false;
        Other->GetCommonSettings().bExportConfigMetadata = false;
        Other->InitializeSensor();   // initialized by whoever does drive it

        FSensorCaptureDriver Driver;
        FRecordingDriverOwner Owner;
        Owner.Driver = &Driver;
        Owner.NotDriven = Other;
        Owner.AllSensors = { Driven, Other };
        Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(Driven));
        Driver.AddSensor(Owner, TScriptInterface<ISensorInterface>(Other));

        const FString Root = DriverTestRoot(TEXT("CaptureDriverMembership"));
        const TArray<FName> Sinks = { FName(RS::FileSinkName) };
        Driver.BeginSession(Owner, Root, TEXT("driver-membership"), Fx.World->GetTimeSeconds(), Sinks, Fx.HostActor);
        TestEqual(TEXT("the session was opened for the driven member only"),
            Driven->SessionStartedCount * 10 + Other->SessionStartedCount, 10);

        Driver.RemoveSensor(Owner, TScriptInterface<ISensorInterface>(Other));
        TestEqual(TEXT("a member the session never took in is not closed when it leaves"), Other->SessionEndedCount, 0);
        Driver.RemoveSensor(Owner, TScriptInterface<ISensorInterface>(Driven));
        TestEqual(TEXT("a session member is closed when it leaves"), Driven->SessionEndedCount, 1);
        Driver.EndSession(Owner, Sinks, Fx.HostActor);
        TestEqual(TEXT("...and not a second time at session end"), Driven->SessionEndedCount, 1);
        Other->ShutdownSensor();
        IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    }

    // Through the world recorder: a mode written directly mid-session (no unregister) does not take
    // the sensor out of the session it was recorded into — the stop still closes it.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::World);
        S->GetCommonSettings().bExportConfigMetadata = false;
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("CaptureDriverMembershipWorld"), TEXT("RealisticSensorsTests")))
        {
            AddError(TEXT("the session did not start"));
            return false;
        }
        TestTrue(TEXT("precondition: the session initialized it"), S->IsInitialized());
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;   // a direct write, not SetControlMode
        WS->StopRecording();
        TestEqual(TEXT("world: the stop closed the session for a sensor whose mode was written mid-session"), S->SessionEndedCount, 1);
        S->ShutdownSensor();
        IFileManager::Get().DeleteDirectory(*DriverTestRoot(TEXT("CaptureDriverMembershipWorld")), /*RequireExists*/ false, /*Tree*/ true);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverCaptureFollowsSessionTest,
    "RealisticSensors.CaptureDriver.CaptureFollowsRecordedSession", TestFlags)

bool FRSCaptureDriverCaptureFollowsSessionTest::RunTest(const FString& Parameters)
{
    // Through a controller. Late: a member it does not drive when the session begins (World
    // is the world recorder's), initialized by someone else, whose mode is then written to Group.
    // Down: a session sensor shut down directly. Neither is captured; each is named once, however
    // many captures follow, and again in the next session.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* Kept = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
        UTestSensor* Late = Fx.SpawnSensorOnHost(ESensorControlMode::World);
        UTestSensor* Down = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
        for (UTestSensor* S : { Kept, Late, Down })
        {
            S->GetCommonSettings().bExportConfigMetadata = false;
            Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        }
        Fx.Controller->StartCapturing();
        TestFalse(TEXT("precondition: the undriven member was not initialized by the session"), Late->IsInitialized());
        Late->InitializeSensor();

        // Two sessions below, one Warning per sensor in each.
        AddExpectedErrorPlain(*FString::Printf(TEXT("'%s' is NOT captured in this session: the running session did not take it in"), *Late->GetSensorName()),
            EAutomationExpectedErrorFlags::Contains, 1);
        AddExpectedErrorPlain(*FString::Printf(TEXT("'%s' is NOT captured in this session: it is not initialized"), *Down->GetSensorName()),
            EAutomationExpectedErrorFlags::Contains, 2);

        Late->GetCommonSettings().ControlMode = ESensorControlMode::Group;   // a direct write, not SetControlMode
        Down->ShutdownSensor();
        for (int32 i = 0; i < 3; ++i)
        {
            Fx.World->TimeSeconds += 0.5;
            Fx.Controller->CaptureNow();
        }
        TestEqual(TEXT("the session's own sensor was captured every time"), Kept->CaptureCount, 3);
        TestEqual(TEXT("a member whose mode was written to a driven one mid-session is not captured"), Late->CaptureCount, 0);
        TestEqual(TEXT("a session sensor shut down mid-session is not captured"), Down->CaptureCount, 0);
        TestEqual(TEXT("...nor initialized again"), Down->InitializeCount, 1);
        Fx.Controller->StopCapturing();
        TestEqual(TEXT("the member the session never took in was not closed by it"), Late->SessionEndedCount, 0);

        // The next session takes the now-driven member in; the shut-down one is initialized again
        // by the session begin. Shut it down once more: it is named again, in THIS session.
        Fx.Controller->StartCapturing();
        Down->ShutdownSensor();
        Fx.World->TimeSeconds += 0.5;
        Fx.Controller->CaptureNow();
        TestEqual(TEXT("next session: the member written to Group is captured"), Late->CaptureCount, 1);
        Fx.Controller->StopCapturing();
        Kept->ShutdownSensor();
        Late->ShutdownSensor();
    }

    // Through the world recorder: a session sensor whose mode was written to an undriven one is
    // still captured (and closed: SessionMembershipIsRecorded) — the session took it in.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::World);
        S->GetCommonSettings().bExportConfigMetadata = false;
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("CaptureDriverFollowsSession"), TEXT("RealisticSensorsTests")))
        {
            AddError(TEXT("the session did not start"));
            return false;
        }
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        int64 Frame = -1;
        TArray<FSensorCaptureReport> Report;
        bool bFlushed = false;
        double FlushMs = 0.0;
        FString Error;
        TestTrue(TEXT("world: the capture succeeded"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
        TestEqual(TEXT("world: a session sensor is captured whatever its mode says by now"), S->CaptureCount, 1);
        WS->StopRecording();
        S->ShutdownSensor();
        IFileManager::Get().DeleteDirectory(*DriverTestRoot(TEXT("CaptureDriverFollowsSession")), /*RequireExists*/ false, /*Tree*/ true);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverUninitLeftTest,
    "RealisticSensors.CaptureDriver.UninitializedSensorThatLeftDoesNotRejoin", TestFlags)

bool FRSCaptureDriverUninitLeftTest::RunTest(const FString& Parameters)
{
    // "Left the session" is the RECORDED fact (FSensorCaptureDriver::LeaveSession's NOTE): a
    // shutdown now leaves while the sensor is initialized, so this is the case that decides it —
    // a sensor the session took in that never initialized.
    AddExpectedMessagePlain(TEXT("left the running recording session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Kept = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
    S->bInitializeFails = true;
    for (UTestSensor* Each : { Kept, S })
    {
        Each->GetCommonSettings().bExportConfigMetadata = false;
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Each));
    }
    const TScriptInterface<ISensorInterface> If(S);
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("precondition: the session took it in, and it did not initialize"),
        Fx.Controller->GetCaptureDriver().HoldsInRunningSession(S) && !S->IsInitialized());

    Fx.Controller->UnregisterSensor(If);
    S->bInitializeFails = false;   // a join would now initialize it
    Fx.Controller->RegisterSensor(If);
    TestFalse(TEXT("it does not rejoin the session it left"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));
    TestEqual(TEXT("...and is not initialized into it"), S->InitializeCount, 0);
    Fx.Controller->StopCapturing();

    Fx.Controller->StartCapturing();
    TestTrue(TEXT("the next session takes it"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));
    Fx.Controller->StopCapturing();
    Kept->ShutdownSensor();
    S->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverShutDownLeftTest,
    "RealisticSensors.CaptureDriver.ShutDownSensorThatLeftDoesNotRejoin", TestFlags)

bool FRSCaptureDriverShutDownLeftTest::RunTest(const FString& Parameters)
{
    // Once per owner below.
    AddExpectedMessagePlain(TEXT("left the running recording session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

    // Through a controller. Kept stays in the session, so every capture is a real one.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* Kept = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
        UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
        for (UTestSensor* Each : { Kept, S })
        {
            Each->GetCommonSettings().bExportConfigMetadata = false;
            Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Each));
        }
        const TScriptInterface<ISensorInterface> If(S);
        Fx.Controller->StartCapturing();
        TestTrue(TEXT("controller, precondition: the session took it in"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));

        // The sensor shuts down (which leaves the session), THEN unregisters, then registers again.
        S->ShutdownSensor();
        Fx.Controller->UnregisterSensor(If);
        Fx.Controller->RegisterSensor(If);
        TestFalse(TEXT("controller: it does not rejoin the session it left"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));
        TestEqual(TEXT("controller: ...is not initialized into it"), S->InitializeCount, 1);
        TestEqual(TEXT("controller: ...has no session opened in it"), S->SessionStartedCount, 1);
        Fx.World->TimeSeconds += 0.5;
        Fx.Controller->CaptureNow();
        TestEqual(TEXT("controller: the session's own sensor is captured"), Kept->CaptureCount, 1);
        TestEqual(TEXT("controller: the one that left is not"), S->CaptureCount, 0);
        Fx.Controller->StopCapturing();

        Fx.Controller->StartCapturing();
        TestTrue(TEXT("controller: the next session takes it"), Fx.Controller->GetCaptureDriver().IsSessionSensor(If));
        Fx.World->TimeSeconds += 0.5;
        Fx.Controller->CaptureNow();
        TestEqual(TEXT("controller: ...and captures it"), S->CaptureCount, 1);
        Fx.Controller->StopCapturing();
        Kept->ShutdownSensor();
        S->ShutdownSensor();
    }

    // Through the world recorder.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::World);
        S->GetCommonSettings().bExportConfigMetadata = false;
        const TScriptInterface<ISensorInterface> If(S);
        WS->RegisterSensor(If);
        auto Capture = [&]()
        {
            int64 Frame = -1;
            TArray<FSensorCaptureReport> Report;
            bool bFlushed = false;
            double FlushMs = 0.0;
            FString Error;
            Fx.World->TimeSeconds += 0.5;
            return WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error);
        };
        if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("CaptureDriverShutDownLeftA"), TEXT("RealisticSensorsTests")))
        {
            AddError(TEXT("the session did not start"));
            return false;
        }
        TestTrue(TEXT("world, precondition: the session took it in"), WS->GetCaptureDriver().IsSessionSensor(If));

        S->ShutdownSensor();
        WS->UnregisterSensor(If);
        WS->RegisterSensor(If);
        TestFalse(TEXT("world: it does not rejoin the session it left"), WS->GetCaptureDriver().IsSessionSensor(If));
        TestEqual(TEXT("world: ...is not initialized into it"), S->InitializeCount, 1);
        TestTrue(TEXT("world: the capture succeeds"), Capture());
        TestEqual(TEXT("world: ...without the one that left"), S->CaptureCount, 0);
        WS->StopRecording();

        if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("CaptureDriverShutDownLeftB"), TEXT("RealisticSensorsTests")))
        {
            AddError(TEXT("the second session did not start"));
            return false;
        }
        TestTrue(TEXT("world: the next session takes it"), WS->GetCaptureDriver().IsSessionSensor(If));
        TestTrue(TEXT("world: its capture succeeds"), Capture());
        TestEqual(TEXT("world: ...and captures it"), S->CaptureCount, 1);
        WS->StopRecording();
        S->ShutdownSensor();
        for (const TCHAR* Session : { TEXT("CaptureDriverShutDownLeftA"), TEXT("CaptureDriverShutDownLeftB") })
        {
            IFileManager::Get().DeleteDirectory(*DriverTestRoot(Session), /*RequireExists*/ false, /*Tree*/ true);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSWorldCaptureManualNestedRefusedTest,
    "RealisticSensors.WorldSubsystem.CaptureManual.NestedCaptureRefused", TestFlags)

bool FRSWorldCaptureManualNestedRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    S->GetCommonSettings().bExportConfigMetadata = false;
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
    if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("CaptureManualNested"), TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("the session did not start"));
        return false;
    }

    // A capture asked for while one is under way (here from inside a sensor's capture).
    bool bNestedRan = false;
    bool bNestedOk = true;
    int64 NestedFrame = -1;
    FString NestedError;
    S->OnCapture = [&]()
    {
        TArray<FSensorCaptureReport> Report;
        bool bFlushed = false;
        double FlushMs = 0.0;
        bNestedRan = true;
        bNestedOk = WS->CaptureManual(NestedFrame, Report, bFlushed, FlushMs, NestedError);
    };

    int64 Frame = -1;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString Error;
    const bool bOk = WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error);
    S->OnCapture = nullptr;

    TestTrue(TEXT("the outer capture succeeded"), bOk && Error.IsEmpty());
    TestEqual(TEXT("...as frame 0"), Frame, static_cast<int64>(0));
    TestTrue(TEXT("precondition: the nested capture was asked for"), bNestedRan);
    TestFalse(TEXT("the nested capture is refused"), bNestedOk);
    TestTrue(TEXT("...with an error that says why"), NestedError.Contains(TEXT("already in progress")));
    TestEqual(TEXT("...and one frame was captured, not two"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(1));
    TestEqual(TEXT("...the sensor once"), S->CaptureCount, 1);

    WS->StopRecording();
    S->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*DriverTestRoot(TEXT("CaptureManualNested")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverUsedFolderWarnsTest,
    "RealisticSensors.CaptureDriver.UsedFolder.OlderFramesWarnOnce", TestFlags)

bool FRSCaptureDriverUsedFolderWarnsTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("this recording starts at frame 0 in 3 folder(s) that already hold frames of an earlier "
        "recording"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FUsedFolderRig Rig(TEXT("CaptureDriverUsedFolder"));
    if (!Rig.First || !Rig.Second) { AddError(TEXT("rig setup failed")); return false; }

    TestEqual(TEXT("a first recording into new folders says nothing"), Rig.Session(), 0);
    const FString FirstFolder = Rig.First->GetCommonSettings().OutputPath;
    const FString SecondFolder = Rig.Second->GetCommonSettings().OutputPath;
    if (!TestTrue(TEXT("precondition: two folders"), !FirstFolder.IsEmpty() && FirstFolder != SecondFolder)) { return false; }

    // What a recording leaves that is no frame: a config, a table.
    FUsedFolderRig::Write(FirstFolder / TEXT("sensor_config.json"));
    FUsedFolderRig::Write(SecondFolder / TEXT("imu_data.csv"));
    TestEqual(TEXT("folders that hold no frame file say nothing"), Rig.Session(), 0);

    // Frames of an earlier recording, below each folder as a sensor writes them, and in the owner's own folder.
    FUsedFolderRig::Write(FirstFolder / TEXT("rgb") / TEXT("000000.png"));
    FUsedFolderRig::Write(SecondFolder / TEXT("metadata") / TEXT("000003.json"));
    FUsedFolderRig::Write(Rig.Root / TEXT("Tracked") / TEXT("000000.json"));
    TestEqual(TEXT("a recording from frame 0 into folders that hold frames says ONE Warning, for all three"), Rig.Session(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureDriverWhatIsAFrameFileTest,
    "RealisticSensors.CaptureDriver.UsedFolder.WhatIsAFrameFile", TestFlags)

bool FRSCaptureDriverWhatIsAFrameFileTest::RunTest(const FString& Parameters)
{
    const FString Root = DriverTestRoot(TEXT("CaptureDriverWhatIsAFrameFile"));
    IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    // One folder per case, each holding only what its case names.
    auto Case = [&Root](const TCHAR* Name, const TCHAR* File)
    {
        const FString Dir = Root / Name;
        if (File) { FFileHelper::SaveStringToFile(TEXT("x"), *(Dir / File)); }
        else { IFileManager::Get().MakeDirectory(*Dir, /*Tree*/ true); }
        return Dir;
    };
    TestFalse(TEXT("five digits is no frame file"), FSensorCaptureDriver::HoldsFrameFiles(Case(TEXT("Five"), TEXT("00000.png"))));
    TestTrue(TEXT("six digits is a frame file"), FSensorCaptureDriver::HoldsFrameFiles(Case(TEXT("Six"), TEXT("000000.png"))));
    TestFalse(TEXT("digits and a letter is no frame file"), FSensorCaptureDriver::HoldsFrameFiles(Case(TEXT("Letter"), TEXT("000000a.png"))));
    Case(TEXT("DigitFolder/000000"), nullptr);
    TestFalse(TEXT("a FOLDER named by six digits, empty, is no frame file"), FSensorCaptureDriver::HoldsFrameFiles(Root / TEXT("DigitFolder")));
    TestTrue(TEXT("a six-digit file two folders deep is a frame file"),
             FSensorCaptureDriver::HoldsFrameFiles(Case(TEXT("Deep"), TEXT("Host/Sensor/000003.exr"))));
    TestFalse(TEXT("an absent folder holds nothing"), FSensorCaptureDriver::HoldsFrameFiles(Root / TEXT("Absent")));
    IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
