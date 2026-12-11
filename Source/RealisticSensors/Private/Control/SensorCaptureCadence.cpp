#include "Control/SensorCaptureCadence.h"
#include "Core/SensorTimingTypes.h"

int32 FSensorCaptureCadence::ConsumeFixedTimestep(
    float& InOutAccumulated, float DeltaTime, float Step, int32& OutSkipped)
{
    OutSkipped = 0;
    if (!(Step > 0.0f))   // also rejects NaN; a zero step would loop forever
    {
        return 0;
    }
    if (!(InOutAccumulated >= 0.0f && FMath::IsFinite(InOutAccumulated)))   // negative, NaN or Inf on entry
    {
        InOutAccumulated = 0.0f;
    }
    const float Dt = (FMath::IsFinite(DeltaTime) && DeltaTime > 0.0f) ? DeltaTime : 0.0f;

    InOutAccumulated += Dt;
    const double StepD = Step;
    if (static_cast<double>(InOutAccumulated) < StepD * (1.0 - StepTolerance))
    {
        return 0;
    }

    // One capture consumes one step (a hair short of one counts: the header). At most
    // ONE more step stays owed for the next tick; every whole step beyond that is dropped
    // and counted. Double math so a long hitch over a tiny step cannot overflow the count.
    double Rest = FMath::Max(static_cast<double>(InOutAccumulated) - StepD, 0.0);
    const double WholeSteps = FMath::FloorToDouble(Rest / StepD + StepTolerance);
    if (WholeSteps >= 2.0)
    {
        const double Drop = WholeSteps - 1.0;
        OutSkipped = static_cast<int32>(FMath::Min(Drop, static_cast<double>(MAX_int32)));
        Rest -= Drop * StepD;
    }
    InOutAccumulated = static_cast<float>(Rest);
    // Float rounding can land a hair outside [0, 2*Step); the contract is strict.
    if (!(InOutAccumulated >= 0.0f))
    {
        InOutAccumulated = 0.0f;
    }
    else if (!(InOutAccumulated < 2.0f * Step))
    {
        // Unreachable in exact arithmetic (Rest < 2*Step there); float rounding only.
        // Keeping one owed step drops the rest, so count it.
        ensureMsgf(false, TEXT("ConsumeFixedTimestep: accumulator %g rounded to >= 2*Step (%g); clamped to Step"),
            InOutAccumulated, Step);
        InOutAccumulated = Step;
        OutSkipped = (OutSkipped < MAX_int32) ? OutSkipped + 1 : OutSkipped;
    }
    return 1;
}

void FSensorCaptureCadence::Reset(double WorldNow)
{
    Accumulated = 0.0f;
    LastStep = 0.0f;
    LastTickWorldTime = WorldNow;
    TotalSkipped = 0;
}

FSensorCadenceDecision FSensorCaptureCadence::Tick(
    double WorldNow, ESensorCadenceMode Mode, float Step, int64 PreviousCaptureNs)
{
    // NOTE: the cadence follows WORLD time, not the engine tick's DeltaTime: the world-time difference between two
    // ticks already includes pause (0), time dilation and whatever drives the world clock (Tempo). And an instant the
    // owner's session already captured is never captured again, whatever is owed: it would be the same world state
    // under a second frame number. Measured under Tempo stepping with the tick delta:
    // paused, the same instant was re-captured ~10x/s; a fast advance_steps lost 8 of 20 steps. (Why the world
    // recorder's own tick delta cannot say whether the world will advance, with the engine line numbers: the NOTE
    // in USensorWorldSubsystem::OnWorldTick.)
    // Test: RealisticSensors.WorldSubsystem.FixedTimestep.FollowsWorldTime, .TempoFixedStepEveryStepOnce,
    // RealisticSensors.WorldSubsystem.EveryFrame.FollowsWorldTime, RealisticSensors.Controller.Cadence.TickNeverRecapturesAnInstant.
    FSensorCadenceDecision Decision;
    Decision.WorldDelta = static_cast<float>(WorldNow - LastTickWorldTime);
    LastTickWorldTime = WorldNow;
    const bool bNewInstant = PreviousCaptureNs == INDEX_NONE
        || FSensorTimingInfo::WorldSecondsToNs(WorldNow) != PreviousCaptureNs;

    switch (Mode)
    {
        case ESensorCadenceMode::EveryInstant:
            Decision.bCapture = bNewInstant;
            break;

        case ESensorCadenceMode::FixedStep:
        {
            // NOTE: at most ONE capture per engine tick. At most one step stays owed
            // across ticks (so jitter around the step loses nothing); whole steps beyond
            // that are DROPPED and counted, never caught up. Two reasons. (1) Captures
            // made inside one tick share one World->GetTimeSeconds() — they are
            // duplicates of the same world state stamped as distinct frames, a data
            // defect. (2) The old unbounded catch-up loop is a geometric spiral whenever
            // one capture costs more wall time than FixedTimestep: each tick owes more
            // captures than the last. Measured in S10_Body at f60c2c3 (timestep 0.1 s;
            // the thermal host project's evidence folder, probe_s10_rpc_latency_f60c2c3*.log):
            // set_actor_transform took 0.241 / 0.484 / 0.869 / 1.665 / 2.714 / 5.068 s
            // on successive calls, and the engine log's thermal PatternMean pushes (~one
            // per capture: 285 pushes to 289 frames over the probe) grew ~1.27x per
            // engine frame, 50 -> 63 -> ... -> 788 -> 1005, the last in ONE frame that
            // lasted ~129 s wall. Under staircase load the depth-6 readback queue
            // dropped 935 readbacks (superproject 5756283).
            // Test: RealisticSensors.WorldSubsystem.FixedTimestep.*
            // The step is in WORLD seconds (the NOTE above the switch).

            // The step changed since the previous tick (a controller's CaptureInterval written
            // mid-session; a world session's never changes): the accumulator was built against the
            // old step. It is worth at most ONE step of the new size — a capture is due — and the
            // excess is neither owed nor a skip: no step of the new size was ever asked for over
            // that time. Uncapped, 0.9 s accumulated at a 1 s step then read at 1/30 s counted 25
            // skipped intervals and logged them, for a capture cadence nothing had missed.
            // Test: RealisticSensors.Controller.Cadence.ShortenedIntervalCountsNoSkip.
            if (LastStep > 0.0f && Step != LastStep && Step > 0.0f)
            {
                Accumulated = FMath::Min(Accumulated, Step);
            }
            LastStep = Step;

            if (!bNewInstant)
            {
                // Already captured (the world has not moved since the session's last capture: it is paused): bank the
                // advance, but at most one step — every instant the bank covers WAS captured, so the excess is neither
                // owed nor a skip. The owed step waits until the world moves.
                // NOTE: "already captured" is by ANY capture of the owner's session, not only a tick's: after a
                // controller's CaptureNow() the tick at that instant lands here too. The accumulator is capped at one
                // step and the excess is neither owed nor counted, so a host that calls CaptureNow() before every tick
                // gets no tick captures under FixedInterval.
                Accumulated = FMath::Min(Accumulated + FMath::Max(Decision.WorldDelta, 0.0f), Step);
                break;
            }
            Decision.bCapture = ConsumeFixedTimestep(Accumulated, Decision.WorldDelta, Step, Decision.Skipped) > 0;
            TotalSkipped += Decision.Skipped;
            break;
        }

        case ESensorCadenceMode::Manual:
            // No capture, and nothing accumulated: the advance measured above is dropped, which is
            // Rebase (the time-stamp moved, the accumulator and the step kept).
            // Test: RealisticSensors.Controller.Cadence.ManualSpanIsNotOwed.
            break;
    }
    return Decision;
}
