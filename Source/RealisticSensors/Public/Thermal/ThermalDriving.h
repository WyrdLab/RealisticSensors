// ThermalDriving.h — whether a labelled vehicle drives, how fast and which way round (RS ADR-0064), from the places it is
// seen at. A pure function of those, without a world.
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalUse.h"

namespace RS::Thermal::Use
{
    /** A step of the world faster than this is a jump (a teleport), not a movement, for the speed of an object somebody has put in use: 100 m/s. */
    inline constexpr double JumpAbove_cm_per_s = 10000.0;
    /** The time a measured speed is smoothed over, s; and how long after its last move a vehicle is still under way. */
    inline constexpr double SpeedSmoothing_s = 1.0;

    // ---- What a labelled vehicle has to do to drive. The numbers were tried on a model of drives and of things that are none (ADR-0064). ----
    /** Above this speed it drives, km/h: slower than a walk, and faster than one that is only settled on its mark. */
    inline constexpr double DrivesAbove_kmh = 3.0;
    /** ...up to this one: 250 km/h. */
    inline constexpr double DrivesBelow_cm_per_s = 250.0 / 0.036;
    /** ...once it is this far from where its movement began, cm, straight across and not along its way. */
    inline constexpr double DrivesAfter_cm = 50.0;
    /** ...and has made so many moves in a row, each going on from the one before, evenly. The first one of a movement is not among them. */
    inline constexpr int32 DrivesAfterEven = 5;
    /** ...or so many whose lengths and speeds are uneven, as a script's are where a recording makes every few frames a long one. That many places
     *  taken at random do not lie in one direction one after the other. */
    inline constexpr int32 DrivesAfterMoves = 10;
    /** What is less than this is no move yet, cm: short steps are added up, or one hitch would break the row of a slow car at many frames a second. */
    inline constexpr double Move_cm = 10.0;
    /** Two moves are even when the second's speed is the first's within this factor: a car that sets off, or frames of uneven length, */
    inline constexpr double EvenWithin = 2.1;
    /** ...and its speed or its way within this one: frames of uneven length change one of the two alone. */
    inline constexpr double EvenEither = 1.5;
    /** A move goes on from the one before when it changes its direction, in the world and on the vehicle itself, by no more than 37 degrees; and no further than that from the way
     *  away from where the row began, so that a turn on the spot is no drive. */
    inline constexpr double GoesOn_Cos = 0.8;
    /** It is taken to be the other way round only while it goes on that way for this far, cm. */
    inline constexpr double TurnsAfter_cm = 200.0;
    /** Below this it stands: a physics body is never quite still. */
    inline constexpr double StandsBelow_cm_per_s = 5.0;

    /**
     * What is seen of a vehicle's movement over the ground. Up and down do not count: one that drops onto its wheels or
     * stands on a lift does not drive.
     *
     * It is warm "as driven for long" once it drives, so what is no drive must not count: a script that places it in two or three
     * calls, that puts it somewhere else in every picture, a body that trembles. A drive is several moves in a row, each going on
     * in the direction of the one before. The first move of a movement may be the one that puts the vehicle on its mark, and is not counted.
     */
    class REALISTICSENSORS_API FDriving
    {
    public:
        /**
         * Take in where the vehicle is now.
         * @param Here  Its place and turn in the world. The first call only takes note of it.
         * @param Dt_s  Seconds of the world's clock since the call before; not above 0: nothing is taken in, and the next step
         *              has the whole way.
         */
        void Step(const FTransform& Here, double Dt_s);

        /** @return Whether it drives: DrivesAfterEven or DrivesAfterMoves moves in a row, DrivesAfter_cm come, faster than DrivesAbove_kmh. For up to
         *  SpeedSmoothing_s after it stopped too; not for some moves after one that did not go on from the others. */
        bool Drives() const { return (EvenInARow >= DrivesAfterEven || InARow >= DrivesAfterMoves) && Come_cm >= DrivesAfter_cm && Speed_kmh() > DrivesAbove_kmh; }
        /** @return Whether it moved in the last step. */
        bool Moves() const { return bMoves; }
        /** @return Whether it moved within the last second (SpeedSmoothing_s): a script does not move it in every step. */
        bool IsUnderWay() const { return bUnderWay; }
        /** @return Its speed over about the last second, km/h; over the time since its movement was first seen, while that is shorter. */
        double Speed_kmh() const { return Seconds > 0.0 ? 0.036 * Path_cm / Seconds : 0.0; }

        /**
         * Which way of its own axes its front points: the way it was first seen to drive, or the opposite one once it has driven more
         * that way, a metre at speed counting for more than a metre at a crawl, and goes on so for TurnsAfter_cm. So one that first
         * backs out of its place is the right way round some metres after it drives off.
         * @return The axis; +X while it has not driven.
         */
        EThermalUseFront Front() const { return FrontIs; }

    private:
        TOptional<FVector> Last;
        bool bUnderWay = false;
        bool bMoves = false;
        /** It drove once: from then on what it drove along each axis is kept. */
        bool bDrove = false;
        EThermalUseFront FrontIs = EThermalUseFront::PlusX;

        /** The moves in a row that go on from each other, the last of them that are even, where the first began, and how far that is by now. */
        int32 InARow = 0, EvenInARow = 0;
        FVector From = FVector::ZeroVector;
        double Come_cm = 0.0;
        /** The last of them: its speed, its way and its direction, in the world and on the vehicle. */
        double LastSpeed_cm_per_s = 0.0, LastWay_cm = 0.0;
        FVector LastAlong = FVector::ZeroVector, LastOwn = FVector::ZeroVector;
        /** Where the next one begins, and the time since. */
        FVector Mark = FVector::ZeroVector;
        double SinceMark_s = 0.0;

        /** The way and the time it took, the older the less (SpeedSmoothing_s). */
        double Path_cm = 0.0, Seconds = 0.0;
        double SinceMoved_s = 0.0;
        /** Way times speed along each axis, in the order of EThermalUseFront. */
        double Along[4] = {};

        /** A row of moves begins at a place: nothing of what came before counts for whether it drives. */
        void Begin(const FVector& At);
        /** Judge the way since the last move; short of Move_cm there is none yet. */
        void Judge(const FTransform& Here);
        void Halt();
    };
}
