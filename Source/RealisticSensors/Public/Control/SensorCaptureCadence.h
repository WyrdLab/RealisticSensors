#pragma once

#include "CoreMinimal.h"

/** How FSensorCaptureCadence::Tick decides. */
enum class ESensorCadenceMode : uint8
{
    /** One capture per tick whose world time differs from the previous capture's: none while the
     *  world is paused, except the first tick of a session, which captures the instant it started at. */
    EveryInstant,
    /** At most one capture per tick; the long-run rate is <= 1/Step of WORLD time (ConsumeFixedTimestep). */
    FixedStep,
    /** No tick captures (the owner captures on request only, or is paused): the tick asks for none,
     *  and the world time it covers is not owed to a later step (Rebase). */
    Manual,
};

/** What one tick decided (FSensorCaptureCadence::Tick). */
struct FSensorCadenceDecision
{
    /** Capture now. */
    bool bCapture = false;
    /** Whole steps this tick dropped (FixedStep only); already added to GetTotalSkipped(). */
    int32 Skipped = 0;
    /** The world-time advance since the previous tick, in seconds: what the decision was made on. */
    float WorldDelta = 0.0f;
};

/**
 * FSensorCaptureCadence
 *
 * "Capture on this tick?" — ONE implementation, owned by value by each FSensorCaptureDriver (the
 * world recorder's and every USensorController's; RS ADR-0039 decision 2). It follows WORLD
 * time, carries one owed step, counts the steps it drops, and never asks for a capture at an instant
 * its owner already captured. Plain state, no UWorld: the owner passes the world time in and performs
 * the capture itself.
 * Tests: RealisticSensors.WorldSubsystem.FixedTimestep.*, RealisticSensors.WorldSubsystem.EveryFrame.*,
 * RealisticSensors.Controller.Cadence.*.
 */
struct REALISTICSENSORS_API FSensorCaptureCadence
{
    /**
     * The FixedStep capture decision for one engine tick, pure so it is testable.
     * Adds DeltaTime to InOutAccumulated and returns 1 when at least one Step has
     * accumulated, else 0 — never more than 1. The capture consumes one Step; at most
     * ONE further step stays owed, which the next call captures whatever its DeltaTime
     * (so tick jitter around Step loses nothing), and whole steps beyond that are
     * dropped and returned in OutSkipped. InOutAccumulated leaves in [0, 2*Step).
     *
     * An accumulator within StepTolerance*Step of a whole number of steps counts as reaching it:
     * a world clock that advances by float deltas against an absolute target (Tempo's FixedStep)
     * lands one ulp short of the float Step, and a strict compare lost one step in twenty
     * (review, modelled). A non-finite or negative DeltaTime counts as 0
     * (a negative, NaN or infinite accumulator on entry is reset to 0). Step <= 0 (or NaN)
     * returns 0 and leaves the accumulator untouched.
     * @param InOutAccumulated  World seconds accumulated toward the next step; updated in place.
     * @param DeltaTime         World seconds this tick advanced.
     * @param Step              The step, in world seconds.
     * @param OutSkipped        Set to the whole steps dropped by this call; 0 when none (always
     *                          written, also when Step is refused).
     * @return 1 when a capture is due, else 0.
     */
    static int32 ConsumeFixedTimestep(float& InOutAccumulated, float DeltaTime, float Step, int32& OutSkipped);

    /** Relative slack, in steps, within which ConsumeFixedTimestep counts an accumulated step as whole. */
    static constexpr double StepTolerance = 1e-4;

    /** Session start: nothing accumulated, nothing skipped, and the next Tick measures its world
     *  advance from WorldNow.
     *  @param WorldNow  World time in seconds at the session's start. */
    void Reset(double WorldNow);

    /** The owner did not run Tick for a while (a paused controller, the Manual policy, an invalid
     *  step) and that world time is not owed: the next Tick measures its advance from WorldNow.
     *  Keeps the accumulated time and the skip count.
     *  Tests: RealisticSensors.Controller.Cadence.PausedSpanIsNotOwed, .ManualSpanIsNotOwed.
     *  @param WorldNow  World time in seconds the next Tick measures its advance from. */
    void Rebase(double WorldNow) { LastTickWorldTime = WorldNow; }

    /**
     * The decision for one tick of the owner, at world time WorldNow. Call once per tick while the
     * owner's session runs (FSensorCaptureDriver::Tick). Manual asks for no capture and is a Rebase.
     * @param WorldNow           World time in seconds at this tick.
     * @param Mode               How to decide (ESensorCadenceMode).
     * @param Step               FixedStep's step in WORLD seconds; ignored by EveryInstant. It may
     *                           differ from the previous FixedStep tick's (a controller's
     *                           CaptureInterval can be written mid-session): what had accumulated
     *                           is then worth at most ONE step of the new size, and the excess is
     *                           neither owed nor counted as skipped.
     * @param PreviousCaptureNs  world time (ns) of the owner's previous capture in this session,
     *                           whoever asked for it (FSensorTimingInfo::WorldSecondsToNs);
     *                           INDEX_NONE = none yet.
     * @return Whether to capture now, the steps dropped (FixedStep only) and the world advance
     *         since the previous tick. No mode asks for a capture at PreviousCaptureNs's instant.
     */
    FSensorCadenceDecision Tick(double WorldNow, ESensorCadenceMode Mode, float Step, int64 PreviousCaptureNs);

    /** Steps dropped since Reset (FixedStep; FSensorCadenceDecision::Skipped summed).
     *  @return That count. */
    int64 GetTotalSkipped() const { return TotalSkipped; }

private:
    /** World seconds accumulated toward the next step, in [0, 2*Step). */
    float Accumulated = 0.0f;
    /** Step of the previous FixedStep tick; 0 = none since Reset. */
    float LastStep = 0.0f;
    /** World time at the owner's previous tick (Reset's or Rebase's, before the first): FixedStep's input. */
    double LastTickWorldTime = 0.0;
    int64 TotalSkipped = 0;
};
