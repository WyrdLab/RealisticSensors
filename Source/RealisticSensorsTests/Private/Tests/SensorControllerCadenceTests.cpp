// USensorController's tick cadence — the world recorder's, through FSensorCaptureCadence
// (RS ADR-0039 decision 2).
//
//   Controller.Cadence.FixedIntervalCarriesRemainder  a nominal 30 Hz FixedInterval at 100 Hz world
//                                                     ticks captures 30 frames per world second:
//                                                     the remainder past the interval is carried,
//                                                     not dropped (dropping it gave 25).
//   Controller.Cadence.TickNeverRecapturesAnInstant   a tick at a world instant this controller
//                                                     session already captured captures nothing
//                                                     (EveryFrame, PostPhysics, FixedInterval);
//                                                     CaptureNow is explicit and still does.
//   Controller.Cadence.PausedSpanIsNotOwed            world time that passes while the controller
//                                                     is Paused is neither owed nor counted as
//                                                     skipped intervals after ResumeCapturing.
//   Controller.Cadence.LongTickCountsSkips            a tick that advances the world by several
//                                                     intervals captures once, carries one and
//                                                     counts the rest (GetIntervalsSkipped);
//                                                     StartCapturing resets the count.
//   Controller.Cadence.FollowsWorldTimeNotTickDelta   the rate is set by the world-time advance
//                                                     between ticks, whatever DeltaTime the
//                                                     component tick is handed.
//   Controller.Cadence.InvalidIntervalRefused         FixedInterval with a CaptureInterval that is
//                                                     not finite or below MinFixedTimestep: an
//                                                     Error and no start (Paused stays Paused);
//                                                     written mid-session, one Error per capture
//                                                     session and no tick capture.
//   Controller.Cadence.ManualSpanIsNotOwed            world time that passes under the Manual
//                                                     policy is neither owed nor skipped when the
//                                                     policy is switched to FixedInterval.
//   Controller.Cadence.SetCaptureRateStaysStartable   SetCaptureRate clamps to [0.1, 1/MinFixedTimestep]
//                                                     Hz with a Warning, so a rate it set is never
//                                                     one StartCapturing refuses (attach_controller
//                                                     sets its rate through it).
//   Controller.Cadence.ShortenedIntervalCountsNoSkip   a CaptureInterval shortened mid-session
//                                                     (SetCaptureRate) captures on the next tick
//                                                     and counts nothing as skipped: what had
//                                                     accumulated against the old interval is at
//                                                     most one new interval, not many.
//   Controller.Cadence.ChangedIntervalOwesAtMostOneStep the same rule the other ways round: an
//                                                     interval GROWN mid-session keeps what was
//                                                     owed (at most one of the new, longer step)
//                                                     and counts no skip; one changed across a
//                                                     Manual span behaves as one changed in place.
//
// A controller captures inside its component tick, AFTER the engine advanced world time, and its
// cadence reads that clock — so a test tick moves UWorld::TimeSeconds first (Tick below).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Controller.Cadence; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/SensorWorldSubsystem.h"   // MinFixedTimestep

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    UTestSensor* GroupSensor(RealisticSensorsTests::FControllerFixture& Fx)
    {
        UTestSensor* S = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
        S->GetCommonSettings().bExportConfigMetadata = false;
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }

    /** One controller tick: the engine advanced the world clock by WorldDt, then ticked the component with TickDt. */
    void Tick(RealisticSensorsTests::FControllerFixture& Fx, double WorldDt, float TickDt)
    {
        Fx.World->TimeSeconds += WorldDt;
        Fx.Controller->TickComponent(TickDt, LEVELTICK_All, nullptr);
    }
}

// ----------------------------------------------------------------------------
// 30 Hz asked at 100 Hz ticks is 30 Hz, not 25
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceCarriesRemainderTest,
    "RealisticSensors.Controller.Cadence.FixedIntervalCarriesRemainder", TestFlags)

bool FRSControllerCadenceCarriesRemainderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
    Fx.Controller->SetCaptureRate(30.0f);
    Fx.Controller->StartCapturing();

    // One world second in 100 ticks of 10 ms. The interval (33.3 ms) is not a whole number of
    // ticks: a cadence that drops the remainder at each capture captures every 4th tick (25).
    for (int32 i = 0; i < 100; ++i) { Tick(Fx, 0.01, 0.01f); }
    TestTrue(FString::Printf(TEXT("30 Hz at 100 Hz ticks: 30 +/- 1 captures in one world second (got %d)"), S->CaptureCount),
        S->CaptureCount >= 29 && S->CaptureCount <= 31);
    TestEqual(TEXT("the controller's frame counter agrees"),
        Fx.Controller->GetCurrentFrameNumber(), static_cast<int64>(S->CaptureCount));
    TestEqual(TEXT("ticks shorter than the interval skip nothing"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));

    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// The tick does not capture one world instant twice
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceNoRecaptureTest,
    "RealisticSensors.Controller.Cadence.TickNeverRecapturesAnInstant", TestFlags)

bool FRSControllerCadenceNoRecaptureTest::RunTest(const FString& Parameters)
{
    for (const ESensorTickPolicy Policy : { ESensorTickPolicy::EveryFrame, ESensorTickPolicy::PostPhysics })
    {
        const TCHAR* Name = Policy == ESensorTickPolicy::EveryFrame ? TEXT("EveryFrame") : TEXT("PostPhysics");
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* S = GroupSensor(Fx);
        Fx.Controller->TickPolicy = Policy;
        Fx.Controller->StartCapturing();

        Tick(Fx, 0.01, 0.01f);
        TestEqual(FString::Printf(TEXT("%s: an advancing tick captures"), Name), S->CaptureCount, 1);
        // The world is paused: the engine still ticks the component, with a real delta.
        for (int32 i = 0; i < 5; ++i) { Tick(Fx, 0.0, 0.01f); }
        TestEqual(FString::Printf(TEXT("%s: paused ticks do not capture that instant again"), Name), S->CaptureCount, 1);
        Tick(Fx, 0.01, 0.01f);
        TestEqual(FString::Printf(TEXT("%s: the next new instant captures"), Name), S->CaptureCount, 2);

        // CaptureNow is explicit: unconditional. The tick then finds its instant captured.
        Fx.Controller->CaptureNow();
        TestEqual(FString::Printf(TEXT("%s: CaptureNow captures an instant already captured"), Name), S->CaptureCount, 3);
        Fx.World->TimeSeconds += 0.01;
        Fx.Controller->CaptureNow();
        Fx.Controller->TickComponent(0.01f, LEVELTICK_All, nullptr);
        TestEqual(FString::Printf(TEXT("%s: a tick at the instant CaptureNow captured adds nothing"), Name), S->CaptureCount, 4);
        Fx.Controller->StopCapturing();
    }

    // FixedInterval: a step still owed waits for the world to move.
    {
        constexpr float Step = 0.125f;   // dyadic: every multiple is exact in float
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* S = GroupSensor(Fx);
        Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
        Fx.Controller->CaptureInterval = Step;
        Fx.Controller->StartCapturing();

        Tick(Fx, 2.0 * Step, 2.0f * Step);   // two steps in one tick: one captured, one owed
        TestEqual(TEXT("FixedInterval: a two-step tick captures once"), S->CaptureCount, 1);
        for (int32 i = 0; i < 5; ++i) { Tick(Fx, 0.0, Step); }
        TestEqual(TEXT("FixedInterval: the owed step is not taken at the captured instant"), S->CaptureCount, 1);
        Tick(Fx, 0.25 * Step, 0.25f * Step);
        TestEqual(TEXT("FixedInterval: ...it is taken when the world moves"), S->CaptureCount, 2);
        Fx.Controller->StopCapturing();
    }
    return true;
}

// ----------------------------------------------------------------------------
// A paused controller owes nothing for the time it was paused
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadencePausedSpanTest,
    "RealisticSensors.Controller.Cadence.PausedSpanIsNotOwed", TestFlags)

bool FRSControllerCadencePausedSpanTest::RunTest(const FString& Parameters)
{
    constexpr float Step = 0.125f;
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
    Fx.Controller->CaptureInterval = Step;
    Fx.Controller->StartCapturing();

    Tick(Fx, Step, Step);
    Tick(Fx, 0.5 * Step, 0.5f * Step);
    TestEqual(TEXT("one and a half intervals: one capture, half an interval accumulated"), S->CaptureCount, 1);

    Fx.Controller->PauseCapturing();
    for (int32 i = 0; i < 10; ++i) { Tick(Fx, Step, Step); }   // the world runs on; the controller does not capture
    TestEqual(TEXT("paused: no capture"), S->CaptureCount, 1);
    Fx.Controller->ResumeCapturing();

    Tick(Fx, 0.25 * Step, 0.25f * Step);
    TestEqual(TEXT("resumed, a quarter interval later: the ten paused intervals are not owed"), S->CaptureCount, 1);
    Tick(Fx, 0.25 * Step, 0.25f * Step);
    TestEqual(TEXT("...the half interval from before the pause is kept"), S->CaptureCount, 2);
    TestEqual(TEXT("...and the paused span is not counted as skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A long tick: one capture, one interval carried, the rest counted
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceCountsSkipsTest,
    "RealisticSensors.Controller.Cadence.LongTickCountsSkips", TestFlags)

bool FRSControllerCadenceCountsSkipsTest::RunTest(const FString& Parameters)
{
    constexpr float Step = 0.125f;
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
    Fx.Controller->CaptureInterval = Step;

    // The first skip of a session is a Warning; later ones are Verbose.
    AddExpectedErrorPlain(TEXT("skipped 5 interval(s). The capture rate is tick-bound"),
        EAutomationExpectedErrorFlags::Contains, 1);

    Fx.Controller->StartCapturing();
    Tick(Fx, 7.0 * Step, 7.0f * Step);
    TestEqual(TEXT("a 7-interval tick: one capture"), S->CaptureCount, 1);
    TestEqual(TEXT("...one carried, five skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(5));
    Tick(Fx, 0.25 * Step, 0.25f * Step);
    TestEqual(TEXT("the carried interval is captured at the next new instant"), S->CaptureCount, 2);
    Tick(Fx, 4.0 * Step, 4.0f * Step);
    TestEqual(TEXT("a second long tick: one more capture"), S->CaptureCount, 3);
    TestEqual(TEXT("...two more skipped, logged at Verbose"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(7));
    Fx.Controller->StopCapturing();

    Fx.Controller->StartCapturing();
    TestEqual(TEXT("StartCapturing resets the skip count"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// The rate follows the world clock, not the DeltaTime the tick is handed
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceWorldTimeNotTickDeltaTest,
    "RealisticSensors.Controller.Cadence.FollowsWorldTimeNotTickDelta", TestFlags)

bool FRSControllerCadenceWorldTimeNotTickDeltaTest::RunTest(const FString& Parameters)
{
    // The world advances 10 ms per tick; the tick's DeltaTime says 50 ms (more than the 33.3 ms
    // interval), then 1 ms. A cadence that accumulated DeltaTime would capture 100, then 3.
    for (const float TickDt : { 0.05f, 0.001f })
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* S = GroupSensor(Fx);
        Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
        Fx.Controller->SetCaptureRate(30.0f);
        Fx.Controller->StartCapturing();
        for (int32 i = 0; i < 100; ++i) { Tick(Fx, 0.01, TickDt); }
        TestTrue(FString::Printf(TEXT("tick delta %g s, world 10 ms per tick: 30 +/- 1 captures in one world second (got %d)"),
            TickDt, S->CaptureCount), S->CaptureCount >= 29 && S->CaptureCount <= 31);
        TestEqual(TEXT("...and nothing skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
        Fx.Controller->StopCapturing();
    }
    return true;
}

// ----------------------------------------------------------------------------
// An invalid CaptureInterval is refused LOUDLY
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceInvalidIntervalTest,
    "RealisticSensors.Controller.Cadence.InvalidIntervalRefused", TestFlags)

bool FRSControllerCadenceInvalidIntervalTest::RunTest(const FString& Parameters)
{
    const float BadIntervals[] = { 0.0f, -0.1f, 0.0005f,
        std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() };

    // --- StartCapturing: one Error per refused start (the five from Stopped, one from Paused) ---
    AddExpectedErrorPlain(TEXT("StartCapturing refused - CaptureInterval"), EAutomationExpectedErrorFlags::Contains,
        static_cast<int32>(UE_ARRAY_COUNT(BadIntervals)) + 1);
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* S = GroupSensor(Fx);
        Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
        for (const float Bad : BadIntervals)
        {
            Fx.Controller->CaptureInterval = Bad;
            Fx.Controller->StartCapturing();
            TestEqual(FString::Printf(TEXT("StartCapturing(FixedInterval, %g): stays Stopped"), Bad),
                Fx.Controller->GetCaptureState(), ESensorCaptureState::Stopped);
            TestFalse(FString::Printf(TEXT("StartCapturing(FixedInterval, %g): the sensor is not initialized"), Bad), S->IsInitialized());
            Fx.Controller->StopCapturing();   // a no-op when the start was refused
        }

        Fx.Controller->CaptureInterval = USensorWorldSubsystem::MinFixedTimestep;
        Fx.Controller->StartCapturing();
        TestTrue(TEXT("the minimum itself is accepted"), Fx.Controller->IsCapturing());

        // From Paused: a refused start leaves it Paused.
        Fx.Controller->PauseCapturing();
        Fx.Controller->CaptureInterval = 0.0f;
        Fx.Controller->StartCapturing();
        TestEqual(TEXT("a refused start from Paused stays Paused"), Fx.Controller->GetCaptureState(), ESensorCaptureState::Paused);
        Fx.Controller->StopCapturing();

        // The other policies ignore the interval.
        Fx.Controller->TickPolicy = ESensorTickPolicy::EveryFrame;
        Fx.Controller->StartCapturing();
        TestTrue(TEXT("EveryFrame ignores CaptureInterval"), Fx.Controller->IsCapturing());
        Fx.Controller->StopCapturing();
    }

    // --- written mid-session: one Error per capture session, no tick capture ---
    AddExpectedErrorPlain(TEXT("nothing is captured by the tick"), EAutomationExpectedErrorFlags::Contains, 2);
    {
        constexpr float Step = 0.125f;
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* S = GroupSensor(Fx);
        Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
        Fx.Controller->CaptureInterval = Step;
        for (int32 Session = 0; Session < 2; ++Session)
        {
            const int32 Before = S->CaptureCount;
            Fx.Controller->StartCapturing();
            Tick(Fx, Step, Step);
            TestEqual(TEXT("valid interval: one capture"), S->CaptureCount, Before + 1);

            Fx.Controller->CaptureInterval = 0.0f;
            for (int32 i = 0; i < 10; ++i) { Tick(Fx, Step, Step); }
            TestEqual(TEXT("invalid interval: ten ticks capture nothing (and log once)"), S->CaptureCount, Before + 1);

            // Valid again: the span under the invalid interval is not owed.
            Fx.Controller->CaptureInterval = Step;
            Tick(Fx, 0.5 * Step, 0.5f * Step);
            TestEqual(TEXT("valid again, half an interval later: nothing owed"), S->CaptureCount, Before + 1);
            Tick(Fx, 0.5 * Step, 0.5f * Step);
            TestEqual(TEXT("...a whole interval later: one capture"), S->CaptureCount, Before + 2);
            TestEqual(TEXT("...and nothing counted as skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
            Fx.Controller->StopCapturing();
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// Time under the Manual policy is not owed after a switch to FixedInterval
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceManualSpanTest,
    "RealisticSensors.Controller.Cadence.ManualSpanIsNotOwed", TestFlags)

bool FRSControllerCadenceManualSpanTest::RunTest(const FString& Parameters)
{
    constexpr float Step = 0.125f;
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->CaptureInterval = Step;
    Fx.Controller->StartCapturing();

    for (int32 i = 0; i < 100; ++i) { Tick(Fx, 1.0, 0.016f); }   // 100 s of world time under Manual
    TestEqual(TEXT("Manual: the tick captures nothing"), S->CaptureCount, 0);

    Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
    Tick(Fx, 0.5 * Step, 0.5f * Step);
    TestEqual(TEXT("switched to FixedInterval, half an interval later: the Manual span is not owed"), S->CaptureCount, 0);
    Tick(Fx, 0.5 * Step, 0.5f * Step);
    TestEqual(TEXT("...one interval after the switch: one capture"), S->CaptureCount, 1);
    TestEqual(TEXT("...and the Manual span is not counted as skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A shortened interval does not turn the old remainder into skipped intervals
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceShortenedIntervalTest,
    "RealisticSensors.Controller.Cadence.ShortenedIntervalCountsNoSkip", TestFlags)

bool FRSControllerCadenceShortenedIntervalTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* S = GroupSensor(Fx);
    Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
    Fx.Controller->CaptureInterval = 1.0f;
    Fx.Controller->StartCapturing();

    Tick(Fx, 0.9, 0.9f);
    TestEqual(TEXT("0.9 s of a 1 s interval: no capture yet"), S->CaptureCount, 0);

    // 0.9 s is 27 intervals at 30 Hz. None of them was ever asked for: no skip — and so no
    // "skipped N interval(s)" Warning, which is logged only for a tick that counted one.
    Fx.Controller->SetCaptureRate(30.0f);
    Tick(Fx, 0.01, 0.01f);
    TestEqual(TEXT("30 Hz, one 10 ms tick later: one capture"), S->CaptureCount, 1);
    TestEqual(TEXT("...and nothing counted as skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));

    // ...and nothing stays owed beyond the tick's own remainder: 10 ms carried, the next capture 3 ticks on.
    Tick(Fx, 0.01, 0.01f);
    Tick(Fx, 0.01, 0.01f);
    TestEqual(TEXT("20 ms later: no second capture"), S->CaptureCount, 1);
    Tick(Fx, 0.01, 0.01f);
    TestEqual(TEXT("30 ms later: the second capture"), S->CaptureCount, 2);
    TestEqual(TEXT("...still nothing skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
    Fx.Controller->StopCapturing();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceChangedIntervalTest,
    "RealisticSensors.Controller.Cadence.ChangedIntervalOwesAtMostOneStep", TestFlags)

bool FRSControllerCadenceChangedIntervalTest::RunTest(const FString& Parameters)
{
    // A GROWING step: one capture and one step owed at 0.125 s, then the interval becomes 1 s.
    {
        constexpr float Step = 0.125f;
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* S = GroupSensor(Fx);
        Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
        Fx.Controller->CaptureInterval = Step;
        Fx.Controller->StartCapturing();
        Tick(Fx, 2.0 * Step, 2.0f * Step);
        TestEqual(TEXT("growing: a two-step tick captures once (one step owed)"), S->CaptureCount, 1);

        Fx.Controller->CaptureInterval = 1.0f;
        Tick(Fx, 0.25, 0.25f);
        TestEqual(TEXT("growing: the owed 0.125 s is not a whole step of 1 s — no capture"), S->CaptureCount, 1);
        Tick(Fx, 0.5, 0.5f);
        TestEqual(TEXT("growing: 0.875 s accumulated — still none"), S->CaptureCount, 1);
        Tick(Fx, 0.125, 0.125f);
        TestEqual(TEXT("growing: the owed time was kept: 1 s accumulated, one capture"), S->CaptureCount, 2);
        TestEqual(TEXT("growing: nothing counted as skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
        Fx.Controller->StopCapturing();
    }

    // Changed across a Manual span: 0.9 s accumulated at 1 s, then Manual for 100 s of world time
    // with the rate set to 30 Hz meanwhile, then FixedInterval again.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* S = GroupSensor(Fx);
        Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
        Fx.Controller->CaptureInterval = 1.0f;
        Fx.Controller->StartCapturing();
        Tick(Fx, 0.9, 0.9f);

        Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
        for (int32 i = 0; i < 100; ++i) { Tick(Fx, 1.0, 0.016f); }
        Fx.Controller->SetCaptureRate(30.0f);
        Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;
        TestEqual(TEXT("Manual span: no capture so far"), S->CaptureCount, 0);

        Tick(Fx, 0.01, 0.01f);
        TestEqual(TEXT("Manual span: the old remainder is one new step — one capture"), S->CaptureCount, 1);
        TestEqual(TEXT("Manual span: nothing counted as skipped"), Fx.Controller->GetIntervalsSkipped(), static_cast<int64>(0));
        Tick(Fx, 0.01, 0.01f);
        Tick(Fx, 0.01, 0.01f);
        TestEqual(TEXT("Manual span: nothing more is owed"), S->CaptureCount, 1);
        Fx.Controller->StopCapturing();
    }
    return true;
}

// ----------------------------------------------------------------------------
// SetCaptureRate never produces an interval StartCapturing refuses
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSControllerCadenceSetCaptureRateTest,
    "RealisticSensors.Controller.Cadence.SetCaptureRateStaysStartable", TestFlags)

bool FRSControllerCadenceSetCaptureRateTest::RunTest(const FString& Parameters)
{
    // Which END each out-of-range rate lands on, not only "somewhere startable": a rate too
    // high (or infinite) is the shortest interval, everything that is no rate is the longest.
    struct FCase { float Rate; float Interval; };
    const float Min = USensorWorldSubsystem::MinFixedTimestep;
    const FCase OutOfRange[] = {
        { 5000.0f, Min }, { std::numeric_limits<float>::infinity(), Min },
        { 0.0f, 10.0f }, { -3.0f, 10.0f }, { std::numeric_limits<float>::quiet_NaN(), 10.0f },
        { 1e-39f, 10.0f },   // positive, but its interval overflows to +Inf
    };
    AddExpectedMessagePlain(TEXT("is outside [0.1,"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains,
        static_cast<int32>(UE_ARRAY_COUNT(OutOfRange)));

    RealisticSensorsTests::FControllerFixture Fx;
    GroupSensor(Fx);
    Fx.Controller->TickPolicy = ESensorTickPolicy::FixedInterval;

    for (const FCase& Case : OutOfRange)
    {
        Fx.Controller->SetCaptureRate(Case.Rate);
        TestEqual(FString::Printf(TEXT("SetCaptureRate(%g): the interval"), Case.Rate), Fx.Controller->CaptureInterval, Case.Interval);
        Fx.Controller->StartCapturing();
        TestTrue(FString::Printf(TEXT("SetCaptureRate(%g): StartCapturing is not refused"), Case.Rate), Fx.Controller->IsCapturing());
        Fx.Controller->StopCapturing();
    }

    // In range: taken as asked, no Warning (the expected count above is exact).
    Fx.Controller->SetCaptureRate(30.0f);
    TestEqual(TEXT("SetCaptureRate(30): 1/30 s"), Fx.Controller->CaptureInterval, 1.0f / 30.0f);
    Fx.Controller->SetCaptureRate(1000.0f);
    TestEqual(TEXT("SetCaptureRate(1000): the minimum interval"), Fx.Controller->CaptureInterval, Min);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
