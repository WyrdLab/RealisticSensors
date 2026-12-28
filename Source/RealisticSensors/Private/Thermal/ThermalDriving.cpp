// ThermalDriving.cpp — see Thermal/ThermalDriving.h.
#include "Thermal/ThermalDriving.h"

namespace RS::Thermal::Use
{
    namespace
    {
        /** How many times the larger of two is the smaller; both above 0. */
        double Factor(const double A, const double B) { return FMath::Max(A / B, B / A); }

        EThermalUseFront AxisOf(const FVector& Own)
        {
            return FMath::Abs(Own.X) >= FMath::Abs(Own.Y) ? (Own.X >= 0.0 ? EThermalUseFront::PlusX : EThermalUseFront::MinusX)
                : (Own.Y >= 0.0 ? EThermalUseFront::PlusY : EThermalUseFront::MinusY);
        }
    }

    void FDriving::Begin(const FVector& At)
    {
        InARow = EvenInARow = 0;
        From = Mark = At;
        Come_cm = SinceMark_s = 0.0;
        if (bDrove) { return; }
        Path_cm = Seconds = 0.0;   // what may have been a placing is no speed either
        FMemory::Memzero(Along);
    }

    void FDriving::Halt()
    {
        bUnderWay = false;
        Begin(*Last);
        Path_cm = Seconds = SinceMoved_s = 0.0;
    }

    void FDriving::Judge(const FTransform& Here)
    {
        const FVector At = Here.GetLocation(), Move = (At - Mark) * FVector(1.0, 1.0, 0.0);
        const double Way = Move.Size();
        if (Way < Move_cm) { return; }
        const FVector To = Move / Way, Own = Here.GetRotation().UnrotateVector(To);
        const double Speed = Way / SinceMark_s;
        if (InARow > 0 && (FVector::DotProduct(To, LastAlong) < GoesOn_Cos || FVector::DotProduct(Own, LastOwn) < GoesOn_Cos
            || FVector::DotProduct(To, (At - From).GetSafeNormal2D()) < GoesOn_Cos))
        {
            Begin(At);
            return;
        }
        const bool bEven = EvenInARow == 0 || (Factor(Speed, LastSpeed_cm_per_s) <= EvenWithin
            && FMath::Min(Factor(Speed, LastSpeed_cm_per_s), Factor(Way, LastWay_cm)) <= EvenEither);
        EvenInARow = bEven ? EvenInARow + 1 : 0;
        ++InARow;
        Come_cm = FVector::Dist2D(At, From);
        LastSpeed_cm_per_s = Speed;
        LastWay_cm = Way;
        LastAlong = To;
        LastOwn = Own;
        Mark = At;
        SinceMark_s = 0.0;
    }

    void FDriving::Step(const FTransform& Here, const double Dt_s)
    {
        if (!(Dt_s > 0.0)) { return; }
        const FVector At = Here.GetLocation();
        if (!Last.IsSet()) { Last = At; return; }
        bMoves = false;
        if (!bUnderWay && At == *Last) { return; }   // hundreds of parked cars end here
        const FVector Move = (At - *Last) * FVector(1.0, 1.0, 0.0);
        Last = At;
        const double Way = Move.Size();
        const bool bStep = Way > StandsBelow_cm_per_s * Dt_s;
        if (!bUnderWay && !bStep) { return; }
        // A script moves it now and then: a move takes the time since the one before it, whatever steps the world made in between.
        const double Took_s = SinceMoved_s + Dt_s;
        if (Took_s >= SpeedSmoothing_s || Way > DrivesBelow_cm_per_s * Took_s || !bUnderWay)
        {
            Halt();
            bUnderWay = bStep;   // where it went to is where a row can begin
            return;
        }
        SinceMoved_s = bStep ? 0.0 : Took_s;
        bMoves = bStep;
        SinceMark_s += Dt_s;
        const double Kept = FMath::Exp(-Dt_s / SpeedSmoothing_s);
        Path_cm = Path_cm * Kept + Way;
        Seconds = Seconds * Kept + Dt_s;
        if (!bStep) { return; }

        const FVector Own = Here.GetRotation().UnrotateVector(Move / Way);
        const EThermalUseFront Axis = AxisOf(Own);
        Along[static_cast<int32>(Axis)] += Way * Path_cm / Seconds;
        Judge(Here);
        if (!Drives()) { return; }
        if (!bDrove)
        {
            bDrove = true;
            FrontIs = Axis;
        }
        else if (AxisOf(-Own) == FrontIs && Come_cm >= TurnsAfter_cm && Along[static_cast<int32>(Axis)] > Along[static_cast<int32>(FrontIs)]) { FrontIs = Axis; }
    }
}
