// Tests for FSensorCaptureCadence::ConsumeFixedTimestep — the FixedTimestep
// recording decision for one engine tick — and for the cadence's input, WORLD time.
//
// PURPOSE
// FixedTimestep captures at most ONCE per engine tick and carries at most one step
// owed to the next tick; whole steps beyond that are dropped and counted, never
// caught up. An unbounded catch-up loop spirals whenever a capture costs more wall
// time than the timestep, and captures made inside one tick are duplicates of the
// same world state (see the NOTE in FSensorCaptureCadence::Tick, SensorCaptureCadence.cpp).
// Carrying one owed step is what keeps tick jitter around the step from losing
// frames when the engine keeps up on average (JitterThatKeepsUpLosesNothing).
//
// Steps are dyadic (0.125 s) so every multiple is exact in float and the expected
// counts do not depend on rounding.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.WorldSubsystem.FixedTimestep; Quit"

#include "Misc/AutomationTest.h"
#include "../TestSensor.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorCaptureCadence.h"
#include "Control/SensorWorldSubsystem.h"
#include "Dom/JsonObject.h"

#include <cmath>
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr float Step = 0.125f;
    constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float Inf = std::numeric_limits<float>::infinity();

    int32 Consume(float& Acc, float Dt, float InStep, int32& Skipped)
    {
        return FSensorCaptureCadence::ConsumeFixedTimestep(Acc, Dt, InStep, Skipped);
    }
}

// ----------------------------------------------------------------------------
// (a) dt < step accumulates, then yields exactly one capture
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepAccumulatesThenCapturesOnceTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.AccumulatesThenCapturesOnce",
    TestFlags)

bool FRSFixedTimestepAccumulatesThenCapturesOnceTest::RunTest(const FString& Parameters)
{
    float Acc = 0.0f;
    int32 Skipped = -1;

    const float Dt = Step * 0.5f;
    TestEqual(TEXT("first half-step: no capture"), Consume(Acc, Dt, Step, Skipped), 0);
    TestEqual(TEXT("first half-step: nothing skipped"), Skipped, 0);
    TestEqual(TEXT("first half-step: accumulated"), Acc, Dt);

    TestEqual(TEXT("second half-step: exactly one capture"), Consume(Acc, Dt, Step, Skipped), 1);
    TestEqual(TEXT("second half-step: nothing skipped"), Skipped, 0);
    TestEqual(TEXT("second half-step: remainder is zero"), Acc, 0.0f);
    return true;
}

// ----------------------------------------------------------------------------
// (b) one tick of 7 steps: one capture, one step carried, five skipped
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepLongTickCapturesOnceTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.LongTickCapturesOnceAndCountsSkips",
    TestFlags)

bool FRSFixedTimestepLongTickCapturesOnceTest::RunTest(const FString& Parameters)
{
    float Acc = 0.0f;
    int32 Skipped = -1;

    TestEqual(TEXT("a 7-step tick yields exactly one capture"), Consume(Acc, 7.0f * Step, Step, Skipped), 1);
    TestEqual(TEXT("one step carried owed, the other five skipped"), Skipped, 5);
    TestTrue(FString::Printf(TEXT("accumulator carries one owed step: in [step, 2*step) (was %f)"), Acc),
        Acc >= Step && Acc < 2.0f * Step);

    // The carried step is captured on the next tick, however short it is.
    TestEqual(TEXT("the owed step captures on a zero-length next tick"), Consume(Acc, 0.0f, Step, Skipped), 1);
    TestEqual(TEXT("...with nothing further skipped"), Skipped, 0);

    // A non-integral long tick keeps its fractional remainder on top of the owed step.
    Acc = 0.0f;
    TestEqual(TEXT("a 7.5-step tick yields exactly one capture"), Consume(Acc, 7.5f * Step, Step, Skipped), 1);
    TestEqual(TEXT("7.5-step tick skips five"), Skipped, 5);
    TestEqual(TEXT("7.5-step tick carries one and a half steps"), Acc, 1.5f * Step);

    // Boundary: exactly 3 steps leaves exactly 2 after the capture — one carried, one dropped.
    Acc = 0.0f;
    TestEqual(TEXT("a 3-step tick yields exactly one capture"), Consume(Acc, 3.0f * Step, Step, Skipped), 1);
    TestEqual(TEXT("3-step tick skips exactly one"), Skipped, 1);
    TestEqual(TEXT("3-step tick carries exactly one step"), Acc, Step);
    return true;
}

// ----------------------------------------------------------------------------
// (c) a sustained dt = 1.4 x step never yields > 1 per call, stays bounded
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepSustainedOverrunBoundedTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.SustainedOverrunStaysBounded",
    TestFlags)

bool FRSFixedTimestepSustainedOverrunBoundedTest::RunTest(const FString& Parameters)
{
    const float Dt = 1.4f * Step;
    constexpr int32 Calls = 1000;

    float Acc = 0.0f;
    int64 TotalCaptures = 0;
    int64 TotalSkipped = 0;
    int32 MaxPerCall = 0;
    float MaxAcc = 0.0f;
    float MinAcc = 0.0f;

    for (int32 i = 0; i < Calls; ++i)
    {
        int32 Skipped = 0;
        const int32 Captures = Consume(Acc, Dt, Step, Skipped);
        MaxPerCall = FMath::Max(MaxPerCall, Captures);
        MaxAcc = FMath::Max(MaxAcc, Acc);
        MinAcc = FMath::Min(MinAcc, Acc);
        TotalCaptures += Captures;
        TotalSkipped += Skipped;
    }

    TestTrue(FString::Printf(TEXT("never more than one capture per call (max seen %d)"), MaxPerCall),
        MaxPerCall <= 1);
    TestTrue(FString::Printf(TEXT("accumulator stays in [0, 2*step) (min %f, max %f)"), MinAcc, MaxAcc),
        MinAcc >= 0.0f && MaxAcc < 2.0f * Step);
    TestEqual(TEXT("dt > step: every call captures"), TotalCaptures, static_cast<int64>(Calls));

    // Conservation: every elapsed step is captured, counted as skipped, or still owed.
    const double ElapsedSteps = static_cast<double>(Calls) * Dt / Step;
    const double Accounted = static_cast<double>(TotalCaptures + TotalSkipped) + Acc / Step;
    TestTrue(FString::Printf(TEXT("captures + skipped + accumulator account for elapsed time (%.3f vs %.3f)"),
        Accounted, ElapsedSteps), FMath::Abs(Accounted - ElapsedSteps) < 1e-3);
    return true;
}

// ----------------------------------------------------------------------------
// (e) jitter that keeps up on average loses nothing
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepJitterThatKeepsUpLosesNothingTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.JitterThatKeepsUpLosesNothing",
    TestFlags)

bool FRSFixedTimestepJitterThatKeepsUpLosesNothingTest::RunTest(const FString& Parameters)
{
    // Ticks alternate 0.5 and 1.5 steps: mean exactly one step, so the engine keeps
    // up. Dropping ALL excess would lose half the frames here (each 1.5-step tick
    // lands on 2.0 and throws a step away); carrying one owed step loses none.
    constexpr int32 Calls = 1000;
    float Acc = 0.0f;
    int64 TotalCaptures = 0;
    int64 TotalSkipped = 0;
    for (int32 i = 0; i < Calls; ++i)
    {
        int32 Skipped = 0;
        TotalCaptures += Consume(Acc, (i % 2 == 0) ? 0.5f * Step : 1.5f * Step, Step, Skipped);
        TotalSkipped += Skipped;
    }
    TestEqual(TEXT("nothing skipped when the ticks keep up on average"), TotalSkipped, static_cast<int64>(0));
    TestEqual(TEXT("one capture per elapsed step (the first half-step tick captures nothing)"),
        TotalCaptures, static_cast<int64>(Calls - 1));
    return true;
}

// ----------------------------------------------------------------------------
// (f) an accumulator a float ulp short of a step still reaches it (StepTolerance)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepUlpShortReachesStepTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.UlpShortOfAStepReachesIt",
    TestFlags)

bool FRSFixedTimestepUlpShortReachesStepTest::RunTest(const FString& Parameters)
{
    // 0.1 is not dyadic: Tempo's FixedStep deltas (float(k/10 - SimTime)) land as low as 0.0999999940, one ulp under 0.1f.
    constexpr float Tenth = 0.1f;
    const float UlpShort = std::nextafter(Tenth, 0.0f);
    float Acc = 0.0f;
    int32 Skipped = -1;
    TestEqual(TEXT("one ulp short of the step: one capture"), Consume(Acc, UlpShort, Tenth, Skipped), 1);
    TestEqual(TEXT("...nothing skipped"), Skipped, 0);
    TestEqual(TEXT("...and nothing (not a negative remainder) carried"), Acc, 0.0f);

    Acc = 0.0f;
    TestEqual(TEXT("a clear half step: still no capture"), Consume(Acc, 0.5f * Tenth, Tenth, Skipped), 0);
    return true;
}

// ----------------------------------------------------------------------------
// (d) step <= 0 or NaN: no capture, no hang, accumulator untouched
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepNonPositiveStepTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.NonPositiveStepNeverCaptures",
    TestFlags)

bool FRSFixedTimestepNonPositiveStepTest::RunTest(const FString& Parameters)
{
    for (const float BadStep : { 0.0f, -0.1f, NaN })
    {
        const float Before = 0.03f;
        float Acc = Before;
        int32 Skipped = -1;
        TestEqual(FString::Printf(TEXT("step %f: no capture"), BadStep), Consume(Acc, 0.5f, BadStep, Skipped), 0);
        TestEqual(FString::Printf(TEXT("step %f: nothing skipped"), BadStep), Skipped, 0);
        TestEqual(FString::Printf(TEXT("step %f: accumulator unchanged"), BadStep), Acc, Before);
    }
    return true;
}

// ----------------------------------------------------------------------------
// (g) a non-finite or negative DeltaTime counts as zero
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepBadDeltaCountsAsZeroTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.BadDeltaCountsAsZero",
    TestFlags)

bool FRSFixedTimestepBadDeltaCountsAsZeroTest::RunTest(const FString& Parameters)
{
    for (const float BadDt : { NaN, Inf,
                               -Inf, -0.5f })
    {
        const float Before = 0.5f * Step;
        float Acc = Before;
        int32 Skipped = -1;
        TestEqual(FString::Printf(TEXT("dt %f: no capture"), BadDt), Consume(Acc, BadDt, Step, Skipped), 0);
        TestEqual(FString::Printf(TEXT("dt %f: nothing skipped"), BadDt), Skipped, 0);
        TestEqual(FString::Printf(TEXT("dt %f: accumulator unchanged"), BadDt), Acc, Before);
    }

    // A poisoned accumulator on entry is reset, and the call leaves it in range.
    for (const float BadAcc : { NaN, Inf, -Inf, -1.0f })
    {
        float Acc = BadAcc;
        int32 Skipped = -1;
        TestEqual(FString::Printf(TEXT("accumulator %f + half step: no capture"), BadAcc),
            Consume(Acc, 0.5f * Step, Step, Skipped), 0);
        TestEqual(FString::Printf(TEXT("accumulator %f + half step: nothing skipped"), BadAcc), Skipped, 0);
        TestEqual(FString::Printf(TEXT("accumulator %f was reset before accumulating"), BadAcc), Acc, 0.5f * Step);
    }
    return true;
}

// ----------------------------------------------------------------------------
// (h) the tick wiring: skips accumulated on the session and reset by StartRecording;
//     a carried step waits for the world to move
// ----------------------------------------------------------------------------
//
// Drives the REAL OnWorldTick through the engine delegate it is bound to, on the
// lifecycle fixture's transient world; the world's capture (FSensorCaptureDriver::Tick) counts a frame even with
// no GPU work, and a World-mode UTestSensor counts its PerformCapture calls. The cadence
// reads WORLD time, so each simulated tick advances World->TimeSeconds (TickWorld).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepTickWiringTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.TickWiringCountsOnTheSession",
    TestFlags)

bool FRSFixedTimestepTickWiringTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem not present on the transient test world -- the tick wiring cannot be driven."));
        return false;
    }
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));

    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    // Session 1 skips exactly once (5 steps), so each Warning fires exactly once.
    AddExpectedErrorPlain(TEXT("skipped 5 timestep(s). The capture rate is tick-bound"),
        EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("skipped 5 timestep(s) of"), EAutomationExpectedErrorFlags::Contains, 1);

    TestTrue(TEXT("session 1 starts"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, Step, TEXT("FixedTimestepWiring"), TEXT("RealisticSensorsTests")));

    Tick(Step);          // one step of world time: one capture
    TestEqual(TEXT("first step: one frame"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(1));
    TestEqual(TEXT("first step: no skip"), WS->GetCurrentSession().TotalTimestepsSkipped, static_cast<int64>(0));
    TestEqual(TEXT("first step: the sensor captured once"), Sensor->CaptureCount, 1);

    Tick(7.0f * Step);   // a 7-step advance: one capture, one step carried, five skipped
    TestEqual(TEXT("7-step advance: one more frame"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(2));
    TestEqual(TEXT("7-step advance: five skips counted on the session"),
        WS->GetCurrentSession().TotalTimestepsSkipped, static_cast<int64>(5));
    TestEqual(TEXT("7-step advance: the sensor captured once more"), Sensor->CaptureCount, 2);

    Tick(0.0f);          // the world did not move: the owed step waits, the captured instant is not captured again
    TestEqual(TEXT("paused tick: no duplicate of the captured instant"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(2));
    Tick(Step);          // the world moves: the owed step is captured
    TestEqual(TEXT("next advance: the carried step captured"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(3));
    TestEqual(TEXT("next advance: nothing more skipped"), WS->GetCurrentSession().TotalTimestepsSkipped, static_cast<int64>(5));

    WS->StopRecording();

    // Session 2: StartRecording resets the skip count AND re-arms the first-tick rule.
    TestTrue(TEXT("session 2 starts"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, Step, TEXT("FixedTimestepWiring2"), TEXT("RealisticSensorsTests")));
    TestEqual(TEXT("session 2: skip count reset"), WS->GetCurrentSession().TotalTimestepsSkipped, static_cast<int64>(0));
    Tick(Step);
    TestEqual(TEXT("session 2 first step: one frame"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(1));
    TestEqual(TEXT("session 2 first step: no skip"), WS->GetCurrentSession().TotalTimestepsSkipped, static_cast<int64>(0));
    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// (h2) the cadence follows WORLD time, not the engine tick delta:
//      a paused world is never re-captured, and an external clock that advances the
//      world faster than the tick (Tempo's FixedStep) gets one capture per step
// ----------------------------------------------------------------------------

namespace
{
    /** One engine tick: the world advanced by WorldDt during the previous tick; the engine's own delta is TickDt. */
    void TickWorldApart(UWorld* World, float WorldDt, float TickDt)
    {
        World->TimeSeconds += WorldDt;
        FWorldDelegates::OnWorldTickStart.Broadcast(World, LEVELTICK_All, TickDt);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepFollowsWorldTimeTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.FollowsWorldTime",
    TestFlags)

bool FRSFixedTimestepFollowsWorldTimeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem not present on the transient test world -- the tick wiring cannot be driven."));
        return false;
    }
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
    TestTrue(TEXT("session starts"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, Step, TEXT("FollowsWorldTime"), TEXT("RealisticSensorsTests")));
    auto Frames = [WS]() { return WS->GetCurrentSession().TotalFramesCaptured; };

    // Paused: the engine ticks a whole step each time, the world does not move.
    for (int32 i = 0; i < 5; ++i) { TickWorldApart(Fx.World, 0.0f, Step); }
    TestEqual(TEXT("paused world: no capture however long the ticks"), Frames(), static_cast<int64>(0));

    // Stepped one step at a time, each step in a near-instant tick.
    for (int32 i = 0; i < 3; ++i) { TickWorldApart(Fx.World, Step, 0.001f); TickWorldApart(Fx.World, 0.0f, Step); }
    TestEqual(TEXT("three single steps, each followed by a paused tick: three captures"), Frames(), static_cast<int64>(3));

    // advance_steps(20): one step per tick, ticks far shorter than a step.
    for (int32 i = 0; i < 20; ++i) { TickWorldApart(Fx.World, Step, 0.001f); }
    TestEqual(TEXT("twenty fast steps: twenty more captures"), Frames(), static_cast<int64>(23));
    TestEqual(TEXT("...and nothing skipped"), WS->GetCurrentSession().TotalTimestepsSkipped, static_cast<int64>(0));

    // Slowed (time dilation 0.5 at a step-long tick): one capture per two ticks.
    for (int32 i = 0; i < 4; ++i) { TickWorldApart(Fx.World, 0.5f * Step, Step); }
    TestEqual(TEXT("half-speed world: two captures in four step-long ticks"), Frames(), static_cast<int64>(25));
    TestEqual(TEXT("the sensor captured every frame"), Sensor->CaptureCount, 25);
    WS->StopRecording();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepTempoFixedStepTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.TempoFixedStepEveryStepOnce",
    TestFlags)

bool FRSFixedTimestepTempoFixedStepTest::RunTest(const FString& Parameters)
{
    // Tempo's FixedStep (ATempoWorldSettings::FixupDeltaSeconds) returns float(k/StepsPerSecond - SimTime) for the
    // k-th step, and the engine adds that float to the double clock. At 10 steps/s against FixedTimestep 0.1f those
    // deltas land an ulp either side of the step; a strict compare lost one step per advance_steps(20) (modelled
    // across 43 start times). Start where it was measured: sim time 0.6 s, paused.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem not present on the transient test world -- the tick wiring cannot be driven."));
        return false;
    }
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
    constexpr int32 StepsPerSecond = 10;
    int64 K = 6;
    Fx.World->TimeSeconds = static_cast<double>(K) / StepsPerSecond;
    TestTrue(TEXT("session starts"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, 0.1f, TEXT("TempoFixedStep"), TEXT("RealisticSensorsTests")));
    auto TempoStep = [&]()
    {
        ++K;
        const float Delta = static_cast<float>(static_cast<double>(K) / StepsPerSecond - Fx.World->TimeSeconds);
        TickWorldApart(Fx.World, Delta, 0.001f);
    };
    auto Paused = [&Fx]() { TickWorldApart(Fx.World, 0.0f, 0.1f); };
    auto Frames = [WS]() { return WS->GetCurrentSession().TotalFramesCaptured; };

    for (int32 i = 0; i < 5; ++i) { Paused(); }
    TestEqual(TEXT("paused at start: nothing"), Frames(), static_cast<int64>(0));
    for (int32 i = 0; i < 20; ++i) { TempoStep(); }
    Paused(); Paused();
    TestEqual(TEXT("advance_steps(20): twenty captures"), Frames(), static_cast<int64>(20));
    for (int32 i = 0; i < 10; ++i) { TempoStep(); Paused(); Paused(); }
    TestEqual(TEXT("ten step() calls, each then paused: ten more"), Frames(), static_cast<int64>(30));
    TestEqual(TEXT("nothing skipped"), WS->GetCurrentSession().TotalTimestepsSkipped, static_cast<int64>(0));
    TestEqual(TEXT("the sensor captured every frame"), Sensor->CaptureCount, 30);
    WS->StopRecording();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSEveryFrameFollowsWorldTimeTest,
    "RealisticSensors.WorldSubsystem.EveryFrame.FollowsWorldTime",
    TestFlags)

bool FRSEveryFrameFollowsWorldTimeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem not present on the transient test world -- the tick wiring cannot be driven."));
        return false;
    }
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
    TestTrue(TEXT("session starts"),
        WS->StartRecording(ERSRecordingMode::EveryFrame, 0.0f, TEXT("EveryFrameWorldTime"), TEXT("RealisticSensorsTests")));
    auto Frames = [WS]() { return WS->GetCurrentSession().TotalFramesCaptured; };

    TickWorldApart(Fx.World, 0.0f, Step);
    TestEqual(TEXT("first tick, paused: the instant the session started at is captured"), Frames(), static_cast<int64>(1));
    for (int32 i = 0; i < 5; ++i) { TickWorldApart(Fx.World, 0.0f, Step); }
    TestEqual(TEXT("paused: that instant is never captured again"), Frames(), static_cast<int64>(1));
    for (int32 i = 0; i < 3; ++i) { TickWorldApart(Fx.World, Step, 0.001f); }
    TestEqual(TEXT("three advancing ticks: three more"), Frames(), static_cast<int64>(4));
    TestEqual(TEXT("the sensor captured every frame"), Sensor->CaptureCount, 4);
    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// (i) an invalid FixedTimestep is refused LOUDLY, by StartRecording and the RPC,
//     and a refused start leaves a running session alone
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSFixedTimestepInvalidStepRefusedTest,
    "RealisticSensors.WorldSubsystem.FixedTimestep.InvalidStepRefused",
    TestFlags)

bool FRSFixedTimestepInvalidStepRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }

    const float BadSteps[] = { 0.0f, -0.1f, 0.0005f, NaN, Inf };

    // --- StartRecording itself (the Blueprint path) ---
    AddExpectedErrorPlain(TEXT("StartRecording refused - FixedTimestep"), EAutomationExpectedErrorFlags::Contains,
        static_cast<int32>(UE_ARRAY_COUNT(BadSteps)) + 1);
    for (const float Bad : BadSteps)
    {
        TestFalse(FString::Printf(TEXT("StartRecording(FixedTimestep, %g) returns false"), Bad),
            WS->StartRecording(ERSRecordingMode::FixedTimestep, Bad, TEXT("Refused"), TEXT("RealisticSensorsTests")));
        TestFalse(FString::Printf(TEXT("StartRecording(FixedTimestep, %g) starts no session"), Bad), WS->IsRecording());
    }
    TestTrue(TEXT("the minimum itself is accepted"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, USensorWorldSubsystem::MinFixedTimestep,
            TEXT("AtMinimum"), TEXT("RealisticSensorsTests")));
    // The session folder carries the session name, so it identifies the session even
    // when two starts land in the same second (SessionId is a timestamp).
    const FString RunningPath = WS->GetCurrentSession().OutputPath;
    TestFalse(TEXT("a refused start over a running session returns false"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, 0.0f, TEXT("Refused"), TEXT("RealisticSensorsTests")));
    TestTrue(TEXT("...and the running session is untouched"),
        WS->IsRecording() && WS->GetCurrentSession().OutputPath == RunningPath);
    TestTrue(TEXT("Manual ignores the timestep"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.0f, TEXT("ManualZero"), TEXT("RealisticSensorsTests")));
    WS->StopRecording();

    // --- the start_recording RPC: -32602 naming the value and the minimum ---
    auto Start = [Api](double Ts, bool bForce, int32& OutCode, FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), FString::Printf(TEXT("Rpc_%g_%d"), Ts, bForce ? 1 : 0));
        P->SetStringField(TEXT("mode"), TEXT("FixedTimestep"));
        P->SetNumberField(TEXT("timestep_seconds"), Ts);
        P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
        P->SetBoolField(TEXT("force"), bForce);
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("start_recording"), P, OutCode, OutMsg);
    };
    for (const double Bad : { 0.0, -0.1, 0.0005, static_cast<double>(NaN), static_cast<double>(Inf), 1e39 })
    {
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> R = Start(Bad, false, Code, Msg);
        TestFalse(FString::Printf(TEXT("rpc timestep %g: no result"), Bad), R.IsValid());
        TestEqual(FString::Printf(TEXT("rpc timestep %g: -32602"), Bad), Code, -32602);
        // The params check refuses what the schema says (below its minimum, not finite); 1e39 passes
        // it as a double and the handler refuses it as not finite as a float (ReadFloatParam).
        const TCHAR* Says = !FMath::IsFinite(Bad) ? TEXT("must be a finite number")
                          : Bad < 0.001 ? TEXT("below its minimum 0.001") : TEXT("is not finite as a float");
        TestTrue(FString::Printf(TEXT("rpc timestep %g: message names the bound (%s)"), Bad, *Msg), Msg.Contains(Says));
        TestFalse(FString::Printf(TEXT("rpc timestep %g: no session"), Bad), WS->IsRecording());
    }
    {
        int32 Code = 0;
        FString Msg;
        Start(0.0005, false, Code, Msg);
        TestTrue(FString::Printf(TEXT("rpc message names the value (%s)"), *Msg), Msg.Contains(TEXT("0.0005")));
    }

    // A refused forced takeover must not stop the running session (validated before takeover).
    int32 Code = 0;
    FString Msg;
    TestTrue(TEXT("rpc: a valid start succeeds"), Start(0.1, false, Code, Msg).IsValid());
    const FString RpcRunningPath = WS->GetCurrentSession().OutputPath;
    const TSharedPtr<FJsonObject> Refused = Start(0.0, true, Code, Msg);
    TestFalse(TEXT("rpc: forced takeover with a bad timestep is refused"), Refused.IsValid());
    TestEqual(TEXT("rpc: ...with -32602"), Code, -32602);
    TestTrue(TEXT("rpc: ...and the running session is untouched"),
        WS->IsRecording() && WS->GetCurrentSession().OutputPath == RpcRunningPath);
    WS->StopRecording();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
