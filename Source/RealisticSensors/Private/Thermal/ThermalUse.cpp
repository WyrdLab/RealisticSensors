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

    bool ParseTag(const FString& Value, const TConstArrayView<FName> Recipes, FUseTag& Out, FString& OutError)
    {
        TArray<FString> Parts;
        Value.ParseIntoArray(Parts, TEXT(","), /*InCullEmpty=*/false);
        for (FString& Part : Parts) { Part.TrimStartAndEndInline(); }
        FUseTag Tag;
        const FString Asked = Parts.Num() > 0 ? Parts[0] : FString();
        const FName* const Recipe = Recipes.FindByPredicate([&Asked](const FName Known) { return Known.ToString().Equals(Asked, ESearchCase::IgnoreCase); });
        if (!Recipe)
        {
            OutError = FString::Printf(TEXT("'%s' is not a recipe (known: %s)"), *Asked,
                *FString::JoinBy(Recipes, TEXT(", "), [](const FName Known) { return Known.ToString(); }));
            return false;
        }
        Tag.Recipe = *Recipe;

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

    namespace
    {
        /** A corner of a rectangle of the texture layout, in LayoutSteps. */
        FVector2f PackedCorner(const FVector2D& At)
        {
            return FVector2f(static_cast<float>(FMath::RoundToDouble(FMath::Clamp(At.X, 0.0, 1.0) * LayoutSteps)),
                             static_cast<float>(FMath::RoundToDouble(FMath::Clamp(At.Y, 0.0, 1.0) * LayoutSteps)));
        }

    }

    bool HasEmptyLayout(const FDrawnSpot& Spot)
    {
        return Spot.Shape == EThermalUseShape::Picture && Spot.Lay == EThermalPictureLay::ByTexture
            && !PackedCorner(Spot.LayoutTo).ComponentwiseAllGreaterThan(PackedCorner(Spot.LayoutFrom));
    }

    FString WrittenName(const FName Spot)
    {
        return Spot.ToString().ToLower();
    }

    namespace
    {
        /** Whether a heat line can hold a spot. */
        bool IsDrawable(const FDrawnSpot& Spot)
        {
            return Spot.Rise_C > 0.0f && FMath::IsFinite(Spot.Rise_C) && !Spot.World.ContainsNaN()
                && !Spot.HalfExtent_cm.ContainsNaN() && Spot.HalfExtent_cm.GetMin() > 0.0
                && (Spot.Shape != EThermalUseShape::Picture || (Spot.Tile >= 0 && !HasEmptyLayout(Spot)));
        }

        /** The radius of a ball around a spot, cm. */
        double Reach_cm(const FDrawnSpot& Spot)
        {
            const FVector& H = Spot.HalfExtent_cm;
            switch (Spot.Shape)
            {
            case EThermalUseShape::Ellipsoid: return H.GetMax();
            case EThermalUseShape::Cylinder:  return FMath::Sqrt(FMath::Square(FMath::Max(H.X, H.Y)) + H.Z * H.Z);
            case EThermalUseShape::Picture:
                if (Spot.Lay == EThermalPictureLay::Wrapped) { return FMath::Sqrt(FMath::Square((1.0 + WrapReach) * H.Z) + H.Y * H.Y); }
                return H.Size();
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
            const bool bPicture = Spot.Shape == EThermalUseShape::Picture;
            const FVector& H = Spot.HalfExtent_cm;
            const FVector Unit = bPicture && Spot.Lay == EThermalPictureLay::Wrapped ? FVector((1.0 + WrapReach) * H.Z, H.Y, H.X) : H;
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                const FVector Row = Spot.World.GetUnitAxis(static_cast<EAxis::Type>(EAxis::X + Axis)) / Unit[Axis];
                Texel[Axis * 4 + 0] = static_cast<float>(Row.X);
                Texel[Axis * 4 + 1] = static_cast<float>(Row.Y);
                Texel[Axis * 4 + 2] = static_cast<float>(Row.Z);
                Texel[Axis * 4 + 3] = static_cast<float>(FVector::DotProduct(Row, FromCenter));
            }
            if (bPicture && Spot.Lay == EThermalPictureLay::ByTexture)
            {
                auto InOne = [](const FVector2f& Corner) { return Corner.X * (LayoutSteps + 1.0f) + Corner.Y; };   // 24 bits: exact
                Texel[8] = static_cast<float>(1.0 / H.Z);
                Texel[9] = Texel[11];
                Texel[10] = InOne(PackedCorner(Spot.LayoutFrom));
                Texel[11] = InOne(PackedCorner(Spot.LayoutTo));
            }
            Texel[12] = Spot.Rise_C;
            Texel[13] = FMath::Clamp(Spot.SoftEdge, 0.001f, 1.0f);
            Texel[14] = static_cast<float>(Spot.Shape)
                      + (Spot.Shape == EThermalUseShape::Cylinder ? FMath::Clamp(Spot.Hollow, 0.0f, 0.9f) : 0.0f)
                      + (bPicture ? static_cast<float>(static_cast<int32>(Spot.Lay) + ShapeNumbers * Spot.Tile) : 0.0f);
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
        auto LayoutCorner = [](float InOne) { const float U = FMath::FloorToFloat(InOne / (LayoutSteps + 1.0f)); return FVector2f(U, InOne - U * (LayoutSteps + 1.0f)) / LayoutSteps; };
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
                    const int32 Number = static_cast<int32>(Law.Z), Lay = Number % ShapeNumbers - 3;
                    const FVector3f X(RowX.X, RowX.Y, RowX.Z), Y(RowY.X, RowY.Y, RowY.Z), Z(RowZ.X, RowZ.Y, RowZ.Z);
                    FVector2f UV = FVector2f(q.X, q.Y) * 0.5f + 0.5f;
                    float Facing = 1.0f, Texels;   // the pixel's width in the picture's texels
                    if (Lay == 0)        // thrown flat along z
                    {
                        d = FMath::Abs(q.Z);
                        Facing = At.Normal.Dot(Z) / Z.Size();
                        Texels = At.Pixel_cm * (0.5f * Pictures::TileTexels * FMath::Max(X.Size(), Y.Size()));
                    }
                    else if (Lay == 1)   // round y: across and out in radii, and the arc at the radius it is meant for
                    {
                        const float HalfWidth = (1.0f + WrapReach) * X.Size() / Z.Size();   // of the picture, in radii
                        const float Across = (1.0f + WrapReach) * q.X, Out = q.Z * HalfWidth;
                        const float Radius = FMath::Max(FMath::Sqrt(Across * Across + Out * Out), 1e-6f);
                        const float Arc = FMath::Atan2(Across, Out) / HalfWidth;
                        d = FMath::Abs(Arc) < 1.0f ? FMath::Abs(Radius - 1.0f) / WrapReach : 1.0f;
                        Facing = At.Normal.Dot(X / X.Size() * Across + Z / Z.Size() * Out) / Radius;
                        UV.X = Arc * 0.5f + 0.5f;
                        Texels = At.Pixel_cm * (0.5f * Pictures::TileTexels * FMath::Max(Z.Size(), Y.Size()));
                    }
                    else                 // by the texture layout, inside the box
                    {
                        const FVector3f Up = X.Cross(Y);
                        const FVector2f From = LayoutCorner(RowZ.Z), Size = LayoutCorner(RowZ.W) - From;
                        UV = (FVector2f(FMath::Frac(At.UV.X), FMath::Frac(At.UV.Y)) - From) / Size;
                        const bool bIn = FMath::Abs(Up.Dot(FVector3f(P.X, P.Y, P.Z)) / Up.Size() * RowZ.X + RowZ.Y) < 1.0f
                            && UV.X >= 0.0f && UV.Y >= 0.0f && UV.X <= 1.0f && UV.Y <= 1.0f;
                        d = bIn ? 0.0f : 1.0f;
                        const float Beside = (At.UVBeside / Size).Size(), Below = (At.UVBelow / Size).Size();
                        Texels = Pictures::TileTexels * FMath::Min(FMath::Max(Beside, Below), 4.0f * FMath::Min(Beside, Below));
                    }
                    Share = d < 1.0f ? Smooth(Facing / PictureFacing) : 0.0f;
                    if (Share > 0.0f)
                    {
                        Share *= PictureAt(Number / ShapeNumbers, UV,
                                           FMath::Clamp(FMath::Log2(FMath::Max(Texels, 1.0f)), 0.0f, static_cast<float>(Pictures::NumMips - 1)));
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
