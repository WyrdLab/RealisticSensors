// ThermalShadowMemory.h — how much of a surface's answer to the sun of a while ago is still there (RS ADR-0059), as
// pure functions.
//
// With FThermalConfig::bShadowMemory on, a pixel's sun pattern is not that of this instant but a weighted sum of the
// patterns at a few kept times: now, and up to MaxPastMaps past ones, each with the sun and the shadow map of its time.
// The weights are the surface's own step response R (AnsweredShare), spread over the kept times by hat functions
// (MapWeights). The automation tests hold both to numbers computed outside the engine.
#pragma once

#include "CoreMinimal.h"

namespace RS::Thermal::ShadowMemory
{
    /** Past shadow maps a history keeps, beside the live one. */
    inline constexpr int32 MaxPastMaps = 11;
    /** Kept times in all: the live map (index 0) and the past ones. */
    inline constexpr int32 MaxMaps = MaxPastMaps + 1;
    /** The ages a history aims at, minutes: the live map's 0, then the past maps'. */
    inline constexpr double MapAges_min[MaxMaps] = { 0, 5, 12, 22, 35, 55, 80, 115, 165, 235, 330, 460 };
    /** A new past map is due when this much simulated time has passed since the last one, s. */
    inline constexpr double MapInterval_s = 300.0;

    /** How a surface answers a step of absorbed sunlight. */
    struct FAnswer
    {
        /** The surface's own time constant, s: a level's FThermalLevel::LastSolvedTau_s. */
        double Tau_s = 0.0;
        /** True for a surface on heavy ground (FMaterialThermal::GroundThermalInertia_tiu above 0). */
        bool bGround = false;
    };

    /**
     * exp(x²)·erfc(x), without the overflow its two factors have at a large x.
     * @param X  0 or more.
     * @return The scaled complementary error function: 1 at 0, about 1/(x·√π) at a large x.
     */
    REALISTICSENSORS_API double ErfcScaled(double X);

    /**
     * R: the share of its full answer a surface has reached a time after the sunlight it absorbs was stepped up.
     * On ground: 1 − exp(x)·erfc(√x), x = t·(H/P)², the surface of a half-space of thermal inertia P that loses heat
     * through the conductance H. NOTE: H/P comes out of the time constant alone, because a ground level's is
     * tau = P/(√(2ω)·H) (RS::Thermal::LevelTau_s): x = t/(2ω·tau²). Without ground: 1 − exp(−t/tau).
     * Ref: Carslaw & Jaeger, Conduction of Heat in Solids, 2nd ed., §2.7 (the half-space with a radiating surface).
     * @param Answer  The surface.
     * @param Age_s   The time since the step, s.
     * @return 0 at 0 or before, rising to 1; 1 at once for a time constant that is not above 0.
     */
    REALISTICSENSORS_API double AnsweredShare(const FAnswer& Answer, double Age_s);

    /**
     * The integral of AnsweredShare from 0 to a time, s: what the hat functions of MapWeights need.
     * @param Answer  The surface.
     * @param Age_s   The upper end, s.
     * @return The integral; 0 at 0 or before.
     */
    REALISTICSENSORS_API double AnsweredShareIntegral(const FAnswer& Answer, double Age_s);

    /**
     * The weight of each kept time in a surface's sun pattern: the integral of R' over a hat function that is 1 at that
     * time and 0 at its neighbours. With the time before the oldest one (the return) they sum to 1, so a sun and a shadow
     * that never moved give the pattern of this instant.
     * The live map never weighs less than it does when the newest past map is MapInterval_s old; what it lacks comes out
     * of that map's weight. A thing that moves is in the live map and in no past one: without this its shadow went out
     * each time a new map took the live one's weight over at age 0, and came back as that map aged. A map that comes in at
     * age 0 when the one before is exactly MapInterval_s old weighs nothing; at coarser steps it has a small weight, which
     * changes nothing for what stands still: the new map equals the live one there.
     * @param Answer  The surface.
     * @param Ages_s  The kept times' ages, s, ascending, the live map's 0 first.
     * @param Out     The weights, one per age.
     * @return The weight of the time before the oldest, 0.2 on asphalt at the ages of MapAges_min.
     */
    REALISTICSENSORS_API double MapWeights(const FAnswer& Answer, TConstArrayView<double> Ages_s, TArrayView<double> Out);

    /**
     * The sun of the time before the oldest kept map, as a share of that map's own. With the map's own sun a trace would
     * deepen again hours after its shadow has gone, when the oldest map comes to be one of a high sun. The nights and
     * mornings of that time are weak.
     * @param Answer        The surface.
     * @param OldestAge_s   The oldest map's age, s.
     * @param OldestSun     The sun on level ground at that map's time, in any unit.
     * @param HourlySun     The same over the hours before that map, each one's middle, the latest first; the time before
     *                      them takes their plain mean.
     * @return The mean of HourlySun, each hour weighted by how much of the answer to it is still there, over OldestSun;
     *         at most 1, so a map of a sun just risen lends its slant light to no other hour; 1 with nothing to go by.
     */
    REALISTICSENSORS_API double SunBeforeOldest(const FAnswer& Answer, double OldestAge_s, double OldestSun,
                                                TConstArrayView<double> HourlySun);

    /**
     * Which past map to let go when there is one too many: the oldest when the next one already reaches the oldest age
     * aimed at (MapAges_min), else the one whose neighbours lie closest together, measured by the spacing aimed at
     * there. The newest and the oldest are never the closest.
     * @param PastAges_s  The past maps' ages, s, ascending; at least three.
     * @return Its index in PastAges_s.
     */
    REALISTICSENSORS_API int32 MapToDrop(TConstArrayView<double> PastAges_s);

    /**
     * Did the simulated clock run since the past was last settled (assumed, or a map taken), or was it set? It ran when the
     * hour moved as far as the thermal seconds did, within a minute and 0.4 of the seconds that ran, and no two captures lie
     * more than an hour apart: over a longer gap nothing was seen.
     * NOTE: measured from the last settled moment, not from the last capture: an hour set on in small steps while no seconds
     * run adds up. Not from further back either: a running clock adds its steps to an hour of 32 bits, which after 16:00
     * holds steps of 0.0069 s alone. A step of 0.01 s counts there as 0.0069: a third of the way is lost, 100 s between two
     * maps. With steps under 0.0043 s the hour drifts by more than is allowed here before the next map comes, or stops: such
     * a clock is taken for one that was set.
     * @param Gap_s    Thermal seconds since the last capture (UThermalWorldSubsystem::GetThermalSeconds).
     * @param Seconds  Thermal seconds since the past was last settled, or since the last capture where the hour and the
     *                 seconds are two clocks (EThermalOwnerPhysicsClock::WorldSeconds under an outside owner).
     * @param Hours    The change of the time of day since then, hours; a passed midnight is taken out here.
     * @return True when it ran, or stood still.
     */
    REALISTICSENSORS_API bool ClockRan(double Gap_s, double Seconds, double Hours);
}
