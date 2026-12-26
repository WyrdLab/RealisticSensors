// ThermalUse.cpp — see Thermal/ThermalUse.h.
#include "Thermal/ThermalUse.h"
#include "Thermal/ThermalPictures.h"

namespace RS::Thermal::Use
{
    float CurveRise_C(const FThermalUseSpot& Spot, const float Speed_kmh)
    {
        if (!(Speed_kmh > 0.0f)) { return Spot.RiseStanding_C; }
        if (Speed_kmh <= TownSpeed_kmh)
        {
            return FMath::Lerp(Spot.RiseStanding_C, Spot.RiseTown_C, Speed_kmh / TownSpeed_kmh);
        }
        const float Share = (Speed_kmh - TownSpeed_kmh) / (MotorwaySpeed_kmh - TownSpeed_kmh);
        return FMath::Lerp(Spot.RiseTown_C, Spot.RiseMotorway_C, FMath::Min(Share, 1.0f));
    }

    FState Settled(const FThermalUseSpot& Spot, const FDrive& Drive)
    {
        FState State;
        State.Warmth = (!Spot.bNeedsEngine || Drive.bEngineOn) ? 1.0 : 0.0;
        const double Curve = CurveRise_C(Spot, Drive.Speed_kmh) * Drive.RiseScale;
        State.Rise_C = State.Warmth * Curve;
        return State;
    }

    FState Step(const FThermalUseSpot& Spot, const FState& State, const FDrive& Drive, const double Dt_s)
    {
        if (!(Dt_s > 0.0) || !FMath::IsFinite(Dt_s)) { return State; }
        const double End = (!Spot.bNeedsEngine || Drive.bEngineOn) ? 1.0 : 0.0;
        const double Tau = Spot.bNeedsEngine ? FMath::Max(0.0f, Drive.bEngineOn ? Spot.EngineWarm_s : Spot.EngineCool_s) : 0.0;
        const double Curve = CurveRise_C(Spot, Drive.Speed_kmh) * Drive.RiseScale;

        // The engine's warmth, exactly.
        auto WarmthAt = [&](double t) { return Tau > 0.0 ? End + (State.Warmth - End) * FMath::Exp(-t / Tau) : End; };
        // The surface behind it with one lag b, exactly: it follows Curve * Warmth, a constant plus one exponential.
        auto RiseAt = [&](double t, double Warmth0, double Rise0, double b)
        {
            if (b <= 0.0) { return Curve * (Tau > 0.0 ? End + (Warmth0 - End) * FMath::Exp(-t / Tau) : End); }
            const double Own = FMath::Exp(-t / b);
            double Rise = Curve * End + (Rise0 - Curve * End) * Own;
            if (Tau > 0.0)
            {
                // a/(a-b) (e^(-t/a) - e^(-t/b)) with a = Tau; its limit t/b e^(-t/b) where the two constants agree.
                const double u = t / b - t / Tau;
                const double Both = FMath::Abs(u) > 1e-4 ? Tau / (Tau - b) * (FMath::Exp(-t / Tau) - Own)
                                                         : t / b * Own * (1.0 + 0.5 * u);
                Rise += Curve * (Warmth0 - End) * Both;
            }
            return Rise;
        };

        FState Out;
        Out.Warmth = WarmthAt(Dt_s);
        const double LagUp = FMath::Max(0.0f, Spot.LagUp_s), LagDown = FMath::Max(0.0f, Spot.LagDown_s);
        // Which way the surface goes: toward its target, or along with it when it is there already.
        const double Ahead = Curve * WarmthAt(0.0) - State.Rise_C;              // the target above the surface now
        const double ToGo = Tau > 0.0 ? Curve * (State.Warmth - End) : 0.0;     // how far the target will still fall
        const bool bUp = Ahead != 0.0 ? Ahead > 0.0 : ToGo < 0.0;
        const double First = bUp ? LagUp : LagDown;
        Out.Rise_C = RiseAt(Dt_s, State.Warmth, State.Rise_C, First);

        // The target moves one way, so the surface meets it once at most, and only a target that comes toward it; from
        // there on the surface follows with the other lag. The time they meet: where the two exponentials are equal.
        if (LagUp != LagDown && Ahead * ToGo > 0.0)
        {
            double Met_s = 0.0;                                                  // no lag: on the target at once
            if (First > 0.0)
            {
                const double k = 1.0 / First - 1.0 / Tau, x = Ahead / ToGo * Tau * k;
                Met_s = x <= -1.0 ? Dt_s : FMath::Abs(k * Dt_s) > 1e-9 ? FMath::Loge(1.0 + x) / k : Ahead / ToGo * Tau;
            }
            if (Met_s < Dt_s)
            {
                const double Met = WarmthAt(Met_s);
                Out.Rise_C = RiseAt(Dt_s - Met_s, Met, Curve * Met, bUp ? LagDown : LagUp);
            }
        }
        return Out;
    }

    FState ParkedSince(const FThermalUseSpot& Spot, const float RiseScale, const double Minutes)
    {
        const FState Driven = Settled(Spot, FDrive{true, TownSpeed_kmh, RiseScale});
        return Step(Spot, Driven, FDrive{false, 0.0f, RiseScale}, Minutes * 60.0);
    }

    bool ParseTag(const FString& Value, FUseTag& Out, FString& OutError)
    {
        TArray<FString> Parts;
        Value.ParseIntoArray(Parts, TEXT(","), /*InCullEmpty=*/false);
        for (FString& Part : Parts) { Part.TrimStartAndEndInline(); }
        FUseTag Tag;
        if (Parts.Num() > 0 && Parts[0].Equals(TEXT("Car"), ESearchCase::IgnoreCase)) { Tag.Preset = EThermalUsePreset::Car; }
        else if (Parts.Num() > 0 && Parts[0].Equals(TEXT("ElectricCar"), ESearchCase::IgnoreCase)) { Tag.Preset = EThermalUsePreset::ElectricCar; }
        else
        {
            OutError = FString::Printf(TEXT("'%s' is not a preset (Car, ElectricCar)"), Parts.Num() > 0 ? *Parts[0] : TEXT(""));
            return false;
        }

        TSet<FString> Seen;
        for (int32 i = 1; i < Parts.Num(); ++i)
        {
            FString Key, Val;
            if (!Parts[i].Split(TEXT("="), &Key, &Val))
            {
                OutError = FString::Printf(TEXT("'%s' is not key=value"), *Parts[i]);
                return false;
            }
            Key = Key.TrimStartAndEnd().ToLower();
            Val = Val.TrimStartAndEnd().ToLower();
            bool bAlready = false;
            Seen.Add(Key, &bAlready);
            if (bAlready)
            {
                OutError = FString::Printf(TEXT("'%s' is given twice"), *Key);
                return false;
            }
            auto Number = [&](float& OutNumber)
            {
                OutNumber = Val.IsNumeric() ? FCString::Atof(*Val) : -1.0f;
                return OutNumber >= 0.0f && FMath::IsFinite(OutNumber);
            };
            bool bGood = false;
            if (Key == TEXT("engine"))
            {
                bGood = Val == TEXT("on") || Val == TEXT("off");
                Tag.bEngineOn = Val == TEXT("on");
            }
            else if (Key == TEXT("speed"))  { bGood = Number(Tag.Speed_kmh); }
            else if (Key == TEXT("parked")) { bGood = Number(Tag.Parked_min); }
            else if (Key == TEXT("rise"))   { bGood = Number(Tag.Rise); }
            else if (Key == TEXT("front"))
            {
                bGood = true;
                if      (Val == TEXT("+x") || Val == TEXT("x")) { Tag.Front = EThermalUseFront::PlusX; }
                else if (Val == TEXT("-x"))                     { Tag.Front = EThermalUseFront::MinusX; }
                else if (Val == TEXT("+y") || Val == TEXT("y")) { Tag.Front = EThermalUseFront::PlusY; }
                else if (Val == TEXT("-y"))                     { Tag.Front = EThermalUseFront::MinusY; }
                else                                            { bGood = false; }
            }
            else
            {
                OutError = FString::Printf(TEXT("unknown key '%s' (known: engine, speed, parked, rise, front)"), *Key);
                return false;
            }
            if (!bGood)
            {
                OutError = FString::Printf(TEXT("'%s' is not a value for %s (engine: on or off; speed, parked, rise: a ")
                                           TEXT("number of 0 or more; front: +x, -x, +y or -y)"), *Val, *Key);
                return false;
            }
        }
        if (Tag.Parked_min >= 0.0f)
        {
            if ((Seen.Contains(TEXT("engine")) && Tag.bEngineOn) || Tag.Speed_kmh > 0.0f)
            {
                OutError = TEXT("a parked car has its engine off and stands still: parked= goes with neither engine=on nor a speed");
                return false;
            }
            Tag.bEngineOn = false;
        }
        Out = Tag;
        return true;
    }

    FQuat FrontRotation(const EThermalUseFront Front)
    {
        switch (Front)
        {
        case EThermalUseFront::MinusX: return FRotator(0.0, 180.0, 0.0).Quaternion();
        case EThermalUseFront::PlusY:  return FRotator(0.0, 90.0, 0.0).Quaternion();
        case EThermalUseFront::MinusY: return FRotator(0.0, -90.0, 0.0).Quaternion();
        default:                       return FQuat::Identity;
        }
    }

    bool IsWheelName(const FString& Name)
    {
        auto Holds = [&Name](const TCHAR* Word) { return Name.Contains(Word, ESearchCase::IgnoreCase); };
        return (Holds(TEXT("wheel")) || Holds(TEXT("tire")) || Holds(TEXT("tyre")))
            && !Holds(TEXT("steer")) && !Holds(TEXT("arch")) && !Holds(TEXT("well")) && !Holds(TEXT("house"))
            && !Holds(TEXT("base"));
    }

    namespace
    {
        /** The rises and time constants of a spot; minutes, turned into seconds here. */
        struct FLaw
        {
            float Standing, Town, Motorway;
            bool bNeedsEngine;
            float Warm_min, Cool_min, Up_min, Down_min;
        };

        // Rises above the same surface of an unused car, °C, and time constants, minutes, of an ordinary passenger car.
        // Measured on parked and idling cars, on tyres on a test drum and on silencers in a hall; one car differs from
        // another by half of any of them.
        // Ref: bonnet after parking, wheels, exhaust tips: thermal videos of 8 cars, arXiv 1804.10805, Fig. 3 and 4.
        // Ref: tyres 10 to 24 °C and 6 to 7 min: Chalmers University theses on tyre rolling resistance, inner surface
        //      (odr.chalmers.se bitstreams 121c94c2, 88b7fc7d); T = 0.9 air + 0.33 km/h: Geosci. Model Dev. 9, 547 (2016), eq. 14.
        // Ref: silencer and its 3 to 6 min: SAE 2006-01-1167, Fig. 11. Underbody 20 to 44 °C: Geosci. Model Dev. 9, 547, eq. 19.
        // NOTE: PLACEHOLDERS, no measurement found: every EngineWarm but the exhaust's and the underbody's; the cooling of the
        //       bonnet and the grille; the grille's own lag; how fast a wheel centre warms; the electric car's bonnet.
        // NOTE: INFERRED, the sources give a direction and no number: the bonnet's rises while driving and its surface's 2
        //       minutes; the grille's rise, the standing one too; every rise at motorway speed but the tyre's; the electric
        //       car's wheel centre (one source, about its brakes alone). That the rest of the bonnet rises half as far as the
        //       patch is by eye.
        constexpr FLaw BonnetRear     {24.0f, 10.0f,  6.0f, true,  10.0f, 60.0f, 2.0f, 2.0f};
        constexpr FLaw Bonnet         {12.0f,  5.0f,  3.0f, true,  10.0f, 60.0f, 2.0f, 2.0f};
        constexpr FLaw Grille         {18.0f, 18.0f, 18.0f, true,   6.0f, 20.0f, 0.5f, 0.5f};
        constexpr FLaw Tyre           { 0.0f, 12.0f, 22.0f, false,  0.0f,  0.0f, 6.0f, 20.0f};
        constexpr FLaw WheelCentre    { 0.0f, 25.0f, 15.0f, false,  0.0f,  0.0f, 6.0f, 20.0f};
        constexpr FLaw ExhaustTip     {25.0f, 30.0f, 50.0f, true,   4.0f,  8.0f, 0.0f, 0.0f};
        constexpr FLaw Underbody      {25.0f, 25.0f, 25.0f, true,   4.0f, 10.0f, 0.0f, 0.0f};
        constexpr FLaw ElectricCentre { 0.0f, 10.0f,  6.0f, false,  0.0f,  0.0f, 6.0f, 20.0f};
        constexpr FLaw ElectricBonnet { 2.0f,  1.0f,  1.0f, true,  10.0f, 60.0f, 2.0f, 2.0f};

        FThermalUseSpot MakeSpot(const TCHAR* Name, const FLaw& Law)
        {
            FThermalUseSpot Spot;
            Spot.Name = FName(Name);
            Spot.RiseStanding_C = Law.Standing;
            Spot.RiseTown_C = Law.Town;
            Spot.RiseMotorway_C = Law.Motorway;
            Spot.bNeedsEngine = Law.bNeedsEngine;
            Spot.EngineWarm_s = Law.Warm_min * 60.0f;
            Spot.EngineCool_s = Law.Cool_min * 60.0f;
            Spot.LagUp_s = Law.Up_min * 60.0f;
            Spot.LagDown_s = Law.Down_min * 60.0f;
            return Spot;
        }

        /** A wheel in the vehicle's own directions. */
        struct FWheel
        {
            FName RidesOn;
            FVector Center = FVector::ZeroVector;
            double Radius = 0.0, HalfWidth = 0.0;
        };
    }

    TArray<FThermalUseSpot> PlacePreset(const EThermalUsePreset Preset, const FBox& Box, const EThermalUseFront Front,
                                        TConstArrayView<FWheelPart> Parts, TArray<FString>& OutWheels)
    {
        OutWheels.Reset();
        TArray<FThermalUseSpot> Spots;
        if (Preset == EThermalUsePreset::Custom || !Box.IsValid) { return Spots; }
        const FQuat ToActor = FrontRotation(Front);
        const FBox Body = Box.TransformBy(FTransform(ToActor.Inverse()));
        const FVector Size = Body.GetSize();
        if (Size.GetMin() < MinSide_cm) { return Spots; }
        const double L = Size.X, W = Size.Y, H = Size.Z;

        // The proportions of an ordinary car of today (4.5 m long, 1.8 m wide, 1.5 m high, wheels 0.65 m across): read
        // off a few side views, not a standard. They only place what the model itself does not name.
        const double Radius = 0.072 * L, HalfWidth = 0.09 * W;
        auto At = [&Body](double FromNose, double FromLeft, double FromBottom)   // shares of length, width and height
        {
            const FVector Whole = Body.GetSize();
            return FVector(Body.Max.X - FromNose * Whole.X, Body.Min.Y + FromLeft * Whole.Y, Body.Min.Z + FromBottom * Whole.Z);
        };

        // The wheels the model names, then the corners it left empty.
        TArray<FWheel> Wheels;
        TArray<int32> Quadrants;
        auto QuadrantOf = [&Body](const FVector& C) { return (C.X < Body.GetCenter().X ? 2 : 0) + (C.Y > Body.GetCenter().Y ? 1 : 0); };
        static const TCHAR* Corner[4] = {TEXT("front_left"), TEXT("front_right"), TEXT("rear_left"), TEXT("rear_right")};
        for (const FWheelPart& Part : Parts)
        {
            FWheel Wheel;
            Wheel.RidesOn = Part.Name;
            Wheel.Center = ToActor.UnrotateVector(Part.Center);
            const FVector Half = ToActor.UnrotateVector(Part.HalfExtent).GetAbs();
            if (Half.GetMax() > 0.0)
            {
                Wheel.Radius = FMath::Max(Half.X, Half.Z);
                Wheel.HalfWidth = FMath::Clamp(Half.Y, 0.03 * W, 0.15 * W);
                if (Wheel.Radius < 0.5 * Radius || Wheel.Radius > 1.8 * Radius) { continue; }   // a wheel nut, or four wheels in one mesh
            }
            else   // a bone or a socket: as high above the bottom as the hub it stands for
            {
                Wheel.Radius = FMath::Clamp(Wheel.Center.Z - Body.Min.Z, 0.5 * Radius, 1.5 * Radius);
                Wheel.HalfWidth = HalfWidth;
            }
            if (!Body.ExpandBy(0.1 * Size).IsInsideOrOn(Wheel.Center)) { continue; }
            const bool bSame = Wheels.ContainsByPredicate([&](const FWheel& Other)
            {
                const FVector D = (Other.Center - Wheel.Center).GetAbs();
                return FMath::Max(D.X, D.Z) < Radius && D.Y < 0.3 * W;
            });
            // Two spots a wheel, and the car's five others: what a heat line can hold, with room kept for a wheel in
            // each corner still empty.
            const int32 Quadrant = QuadrantOf(Wheel.Center);
            int32 Empty = 0;
            for (int32 q = 0; q < 4; ++q) { Empty += q != Quadrant && !Quadrants.Contains(q); }
            if (bSame || Wheels.Num() + 1 + Empty > (MaxSpotsPerLine - 5) / 2) { continue; }
            Wheels.Add(Wheel);
            Quadrants.Add(Quadrant);
            OutWheels.Add(FString::Printf(TEXT("%s: %s '%s'"), Corner[Quadrants.Last()], Part.Kind, *Part.Name.ToString()));
        }
        for (int32 q = 0; q < 4; ++q)
        {
            if (Quadrants.Contains(q)) { continue; }
            FWheel Wheel;
            Wheel.Center = At(q < 2 ? 0.195 : 1.0 - 0.215, (q & 1) ? 1.0 - 0.09 : 0.09, 0.0);
            Wheel.Center.Z = Body.Min.Z + Radius;
            Wheel.Radius = Radius;
            Wheel.HalfWidth = HalfWidth;
            Wheels.Add(Wheel);
            Quadrants.Add(q);
            OutWheels.Add(FString::Printf(TEXT("%s: by the proportions of an ordinary car"), Corner[q]));
        }

        const bool bElectric = Preset == EThermalUsePreset::ElectricCar;
        auto Add = [&](FThermalUseSpot Spot, const FVector& Center, const FVector& Half, EThermalUseShape Shape, float SoftEdge)
        {
            Spot.Local = FTransform(ToActor, ToActor.RotateVector(Center));
            Spot.HalfExtent_cm = Half;
            Spot.Shape = Shape;
            Spot.SoftEdge = SoftEdge;
            Spots.Add(Spot);
            return Spots.Num() - 1;
        };
        // Each shape reaches well above and below the skin it warms: how high a bonnet lies differs from car to car.
        Add(MakeSpot(TEXT("bonnet"), bElectric ? ElectricBonnet : Bonnet), At(0.15, 0.5, 0.62), FVector(0.14 * L, 0.42 * W, 0.24 * H),
            EThermalUseShape::Box, 0.4f);
        if (!bElectric)
        {
            // Its soft edge is wide: it stands out from the bonnet's own warmth over about a third of the width. Upright and
            // tall, so that a high bonnet is as warm as a low one.
            Add(MakeSpot(TEXT("bonnet_rear"), BonnetRear), At(0.21, 0.40, 0.60), FVector(0.11 * L, 0.29 * W, 0.50 * H),
                EThermalUseShape::Cylinder, 0.9f);
            Add(MakeSpot(TEXT("grille"), Grille), At(0.02, 0.5, 0.36), FVector(0.05 * L, 0.30 * W, 0.13 * H), EThermalUseShape::Box, 0.5f);
            // NOTE: on the left at the rear: where a pipe sits differs from car to car, and a model does not say.
            Add(MakeSpot(TEXT("exhaust_tip"), ExhaustTip), At(0.995, 0.22, 0.19), FVector(0.045 * L, 0.07 * W, 0.07 * H),
                EThermalUseShape::Ellipsoid, 0.7f);
            Add(MakeSpot(TEXT("underbody"), Underbody), At(0.5, 0.5, 0.12), FVector(0.40 * L, 0.32 * W, 0.08 * H), EThermalUseShape::Box, 0.4f);
        }
        TMap<int32, int32> InCorner;
        for (int32 i = 0; i < Wheels.Num(); ++i)
        {
            const FWheel& Wheel = Wheels[i];
            const int32 Which = ++InCorner.FindOrAdd(Quadrants[i]);
            const FString Tail = FString(Corner[Quadrants[i]]) + (Which > 1 ? FString::Printf(TEXT("_%d"), Which) : FString());
            // A little wider than the tyre, so that its tread lies inside the soft edge; its bore is the wheel's own part.
            const FQuat Axle = FQuat::FindBetweenNormals(FVector::UpVector, FVector::RightVector);
            const int32 T = Add(MakeSpot(*(TEXT("tyre_") + Tail), Tyre), Wheel.Center,
                                FVector(1.08 * Wheel.Radius, 1.08 * Wheel.Radius, 1.1 * Wheel.HalfWidth), EThermalUseShape::Cylinder, 0.06f);
            Spots[T].Hollow = 0.60f;
            // Twice the tyre's width: the hub's face lies well inside the soft edge, and outside the wheel there is only air.
            const int32 C = Add(MakeSpot(*(TEXT("wheel_") + Tail), bElectric ? ElectricCentre : WheelCentre), Wheel.Center,
                                FVector(0.70 * Wheel.Radius, 0.70 * Wheel.Radius, 2.0 * Wheel.HalfWidth), EThermalUseShape::Cylinder, 0.5f);
            for (const int32 k : {T, C})
            {
                Spots[k].RidesOn = Wheel.RidesOn;
                Spots[k].Local.SetRotation(ToActor * Axle);
            }
        }
        check(Spots.Num() <= MaxSpotsPerLine);
        return Spots;
    }

    namespace
    {
        /** Whether a heat line can hold a spot. */
        bool IsDrawable(const FDrawnSpot& Spot)
        {
            return Spot.Rise_C > 0.0f && FMath::IsFinite(Spot.Rise_C) && !Spot.World.ContainsNaN()
                && !Spot.HalfExtent_cm.ContainsNaN() && Spot.HalfExtent_cm.GetMin() > 0.0
                && (Spot.Shape != EThermalUseShape::Picture || Spot.Tile >= 0);
        }

        /** The radius of a ball around a spot, cm. */
        double Reach_cm(const FDrawnSpot& Spot)
        {
            const FVector& H = Spot.HalfExtent_cm;
            switch (Spot.Shape)
            {
            case EThermalUseShape::Ellipsoid: return H.GetMax();
            case EThermalUseShape::Cylinder:  return FMath::Sqrt(FMath::Square(FMath::Max(H.X, H.Y)) + H.Z * H.Z);
            default:                          return H.Size();
            }
        }

        /** Split the spots by place into groups that hold MaxSpotsPerLine at most: across the longest side, in two halves of as
         *  equal a share as the groups allow. NOTE: a plain median would leave 240 spots in 16 groups of 15. */
        void SplitByPlace(TConstArrayView<const FDrawnSpot*> Spots, TArrayView<int32> Which, int32 Groups, TArray<TArrayView<int32>>& Out)
        {
            if (Groups <= 1) { Out.Add(Which); return; }
            FBox Box(ForceInit);
            for (const int32 i : Which) { Box += Spots[i]->World.GetLocation(); }
            const FVector Size = Box.GetSize();
            const int32 Axis = Size.X >= Size.Y && Size.X >= Size.Z ? 0 : Size.Y >= Size.Z ? 1 : 2;
            Which.Sort([&Spots, Axis](const int32 A, const int32 B)
            {
                const double PA = Spots[A]->World.GetLocation()[Axis], PB = Spots[B]->World.GetLocation()[Axis];
                return PA != PB ? PA < PB : A < B;
            });
            const int32 Left = Groups / 2, Cut = Which.Num() * Left / Groups;
            SplitByPlace(Spots, Which.Left(Cut), Left, Out);
            SplitByPlace(Spots, Which.RightChop(Cut), Groups - Left, Out);
        }

        /** Put a spot into its four texels. */
        void PackSpot(float* Texel, const FDrawnSpot& Spot, const FVector& Origin)
        {
            const FVector FromCenter = Origin - Spot.World.GetLocation();
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                const FVector Row = Spot.World.GetUnitAxis(static_cast<EAxis::Type>(EAxis::X + Axis)) / Spot.HalfExtent_cm[Axis];
                Texel[Axis * 4 + 0] = static_cast<float>(Row.X);
                Texel[Axis * 4 + 1] = static_cast<float>(Row.Y);
                Texel[Axis * 4 + 2] = static_cast<float>(Row.Z);
                Texel[Axis * 4 + 3] = static_cast<float>(FVector::DotProduct(Row, FromCenter));
            }
            Texel[12] = Spot.Rise_C;
            Texel[13] = FMath::Clamp(Spot.SoftEdge, 0.001f, 1.0f);
            Texel[14] = static_cast<float>(Spot.Shape)
                      + (Spot.Shape == EThermalUseShape::Cylinder ? FMath::Clamp(Spot.Hollow, 0.0f, 0.9f) : 0.0f)
                      + (Spot.Shape == EThermalUseShape::Picture ? static_cast<float>(ShapeNumbers * Spot.Tile) : 0.0f);
            Texel[15] = static_cast<float>(Spot.OnlyColumn);
        }
    }

    TArray<Branch::FLine> PackHeatLines(TConstArrayView<FDrawnSpot> Spots, const FVector& Origin, TConstArrayView<int32> Numbers)
    {
        check(Numbers.Num() >= 1 && Numbers.Num() <= MaxLinesPerObject);
        TArray<const FDrawnSpot*> Drawn;
        for (const FDrawnSpot& Spot : Spots)
        {
            if (Drawn.Num() == Numbers.Num() * MaxSpotsPerLine) { break; }
            if (IsDrawable(Spot)) { Drawn.Add(&Spot); }
        }
        TArray<int32> Order;
        for (int32 i = 0; i < Drawn.Num(); ++i) { Order.Add(i); }
        TArray<TArrayView<int32>> Groups;
        SplitByPlace(Drawn, Order, LinesFor(Drawn.Num()), Groups);

        TArray<Branch::FLine> Lines;
        Lines.SetNum(Numbers.Num());
        for (Branch::FLine& Line : Lines)
        {
            Line.V[1] = static_cast<float>(Origin.X);
            Line.V[2] = static_cast<float>(Origin.Y);
            Line.V[3] = static_cast<float>(Origin.Z);
        }
        for (int32 g = 0; g < Groups.Num(); ++g)
        {
            if (Groups[g].Num() == 0) { continue; }   // no spot at all: its ball stays 0, and ends the groups
            FBox Around(ForceInit);
            for (int32 i = 0; i < Groups[g].Num(); ++i)
            {
                const FDrawnSpot& Spot = *Drawn[Groups[g][i]];
                PackSpot(&Lines[g].V[(1 + i * SpotTexels) * 4], Spot, Origin);
                Around += FBox::BuildAABB(Spot.World.GetLocation(), FVector(Reach_cm(Spot)));
            }
            Lines[g].V[0] = static_cast<float>(Groups[g].Num());
            const FVector Center = Around.GetCenter();
            double Radius = 0.0;
            for (const int32 i : Groups[g])
            {
                Radius = FMath::Max(Radius, FVector::Dist(Center, Drawn[i]->World.GetLocation()) + Reach_cm(*Drawn[i]));
            }
            float* const Ball = &Lines[0].V[(GroupTexel + 2 * g) * 4];
            const FVector Off = Center - Origin;
            Ball[0] = static_cast<float>(Off.X);
            Ball[1] = static_cast<float>(Off.Y);
            Ball[2] = static_cast<float>(Off.Z);
            Ball[3] = static_cast<float>(Radius) + BallMargin_cm;
            Ball[4] = static_cast<float>(Numbers[g]);
        }
        return Lines;
    }

    float HeatAt_C(TFunctionRef<const Branch::FLine&(int32 Line)> LineAt, const int32 First, const FSurfacePoint& At,
                   TFunctionRef<float(int32 Tile, FVector2f UV, float Mip)> PictureAt)
    {
        auto Texel = [](const Branch::FLine& Line, int32 i) { return FVector4f(Line.V[i * 4], Line.V[i * 4 + 1], Line.V[i * 4 + 2], Line.V[i * 4 + 3]); };
        auto Smooth = [](float t) { t = FMath::Clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); };
        const Branch::FLine& Own = LineAt(First);
        const FVector4f Head = Texel(Own, 0);
        const FVector4f P(At.WorldPos - FVector3f(Head.Y, Head.Z, Head.W), 1.0f);
        float Rise_C = 0.0f;
        for (int32 g = 0; g < MaxLinesPerObject; ++g)
        {
            const FVector4f Ball = Texel(Own, GroupTexel + 2 * g);
            if (!(Ball.W > 0.0f)) { break; }
            const FVector3f Off = FVector3f(P.X, P.Y, P.Z) - FVector3f(Ball.X, Ball.Y, Ball.Z);
            if (Off.Dot(Off) > Ball.W * Ball.W) { continue; }
            const Branch::FLine& Line = LineAt(FMath::RoundToInt(Texel(Own, GroupTexel + 2 * g + 1).X));
            const int32 Num = FMath::Min(static_cast<int32>(Texel(Line, 0).X), MaxSpotsPerLine);
            for (int32 i = 0; i < Num; ++i)
            {
                const int32 T = 1 + i * SpotTexels;
                const FVector4f RowX = Texel(Line, T);
                FVector3f q;
                q.X = Dot4(RowX, P);
                if (FMath::Abs(q.X) >= 1.0f) { continue; }
                const FVector4f RowY = Texel(Line, T + 1);
                q.Y = Dot4(RowY, P);
                if (FMath::Abs(q.Y) >= 1.0f) { continue; }
                const FVector4f RowZ = Texel(Line, T + 2);
                const FVector4f Law = Texel(Line, T + 3);
                if (Law.W >= 0.0f && FMath::RoundToInt(Law.W) != At.Column) { continue; }
                q.Z = Dot4(RowZ, P);
                float d = q.Size();
                float Share = 1.0f;
                if (Law.Z >= 3.0f)
                {
                    d = FMath::Abs(q.Z);
                    const FVector3f Z(RowZ.X, RowZ.Y, RowZ.Z);
                    Share = d < 1.0f ? Smooth(At.Normal.Dot(Z) / Z.Size() / PictureFacing) : 0.0f;
                    if (Share > 0.0f)
                    {
                        const float PerCm = 0.5f * Pictures::TileTexels * FMath::Max(FVector3f(RowX.X, RowX.Y, RowX.Z).Size(), FVector3f(RowY.X, RowY.Y, RowY.Z).Size());
                        Share *= PictureAt(static_cast<int32>(Law.Z) / ShapeNumbers, FVector2f(q.X, q.Y) * 0.5f + 0.5f,
                                           FMath::Clamp(FMath::Log2(FMath::Max(At.Pixel_cm * PerCm, 1.0f)), 0.0f, static_cast<float>(Pictures::NumMips - 1)));
                    }
                }
                else if (Law.Z >= 2.0f)
                {
                    const float Across = FVector2f(q.X, q.Y).Size();
                    d = FMath::Max(Across, FMath::Abs(q.Z));
                    const float Hollow = Law.Z - 2.0f;
                    if (Hollow > 0.0f) { Share = Smooth((Across - Hollow) / Law.Y); }
                }
                else if (Law.Z >= 1.0f) { d = q.GetAbsMax(); }
                Rise_C = FMath::Max(Rise_C, Law.X * Smooth((1.0f - d) / Law.Y) * Share);
            }
        }
        return Rise_C;
    }
}
