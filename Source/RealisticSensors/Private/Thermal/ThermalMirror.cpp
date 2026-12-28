// ThermalMirror.cpp — see Thermal/ThermalMirror.h.
#include "Thermal/ThermalMirror.h"

#include "Algo/Count.h"

namespace RS::Thermal::Mirror
{
    namespace
    {
        /** A box's half sizes as the joining counts them. */
        FVector ThickHalf(const FVector& Half)
        {
            constexpr double Least = 0.5 * JoinThickness_cm;
            return FVector(FMath::Max(Half.X, Least), FMath::Max(Half.Y, Least), FMath::Max(Half.Z, Least));
        }

        double Volume(const FVector& Half) { return 8.0 * Half.X * Half.Y * Half.Z; }

        /** Half the room a box takes up along the axes of a frame, its half sizes given. */
        FVector HalfIn(const FQuat& Frame, const FQuat& Turn, const FVector& Half)
        {
            const FVector X = Frame.UnrotateVector(Turn.RotateVector(FVector(Half.X, 0.0, 0.0))),
                          Y = Frame.UnrotateVector(Turn.RotateVector(FVector(0.0, Half.Y, 0.0))),
                          Z = Frame.UnrotateVector(Turn.RotateVector(FVector(0.0, 0.0, Half.Z)));
            return X.GetAbs() + Y.GetAbs() + Z.GetAbs();
        }

        double Height_cm(const FBoxShape& Shape) { return 2.0 * HalfIn(FQuat::Identity, Shape.Turn, Shape.Half).Z; }

        /** The least and the greatest of two looks. */
        void Widen(FLooks& Least, FLooks& Most, const FLooks& OtherLeast, const FLooks& OtherMost)
        {
            Least.Shade_C = FMath::Min(Least.Shade_C, OtherLeast.Shade_C);
            Least.Sun_C = FMath::Min(Least.Sun_C, OtherLeast.Sun_C);
            Most.Shade_C = FMath::Max(Most.Shade_C, OtherMost.Shade_C);
            Most.Sun_C = FMath::Max(Most.Sun_C, OtherMost.Sun_C);
        }

        float Spread_C(const FLooks& Least, const FLooks& Most) { return FMath::Max(Most.Shade_C - Least.Shade_C, Most.Sun_C - Least.Sun_C); }

        /** Joining at work: the boxes so far, and a grid that finds a box's neighbours. */
        class FJoining
        {
        public:
            explicit FJoining(TConstArrayView<FPiece> Pieces)
            {
                Nodes.Reserve(Pieces.Num() * 2);
                for (int32 i = 0; i < Pieces.Num(); ++i)
                {
                    FNode Node;
                    Node.Shape = Pieces[i].Shape;
                    Node.Least = Node.Most = Pieces[i].Looks;
                    Node.Held = Volume(ThickHalf(Pieces[i].Shape.Half));
                    Node.Id = Pieces[i].Id;
                    Node.Row = Pieces[i].Row;
                    Node.bAlone = Pieces[i].bAlone;
                    Node.Pieces.Add(i);
                    Put(MoveTemp(Node));
                }
            }

            /** Join until no two boxes fit. bAcross: also across a gap that others fill; InSwallow_C: SwallowSpread_C in force. */
            void Run(const bool bAcross, const float InSwallow_C)
            {
                Swallow_C = InSwallow_C;
                TArray<FWaiting> Waiting;
                auto Before = [](const FWaiting& A, const FWaiting& B) { return A.Size != B.Size ? A.Size < B.Size : A.Id < B.Id; };
                for (int32 i = 0; i < Nodes.Num(); ++i)
                {
                    if (Nodes[i].bLive && !Nodes[i].bAlone) { Waiting.Add(FWaiting{ Volume(Nodes[i].Shape.Half), Nodes[i].Id, i }); }
                }
                Waiting.Heapify(Before);
                TArray<int32> Near;
                TArray<FFit> Fits;
                while (Waiting.Num() > 0)
                {
                    FWaiting Next;
                    Waiting.HeapPop(Next, Before);
                    const int32 A = Next.Node;
                    if (!Nodes[A].bLive) { continue; }
                    Fits.Reset();
                    Find(Nodes[A].Min, Nodes[A].Max, bAcross ? JoinAcross_cm : JoinTouch_cm, Near);
                    for (const int32 B : Near)
                    {
                        FFit Fit;
                        if (B != A && FitTogether(A, B, bAcross, Fit)) { Fits.Add(Fit); }
                    }
                    // The one it fills a common box with best; of equals the smaller box, so that a wall grows course by course.
                    Fits.Sort([](const FFit& X, const FFit& Y)
                    {
                        if (X.Fill != Y.Fill) { return X.Fill > Y.Fill; }
                        return X.Size != Y.Size ? X.Size < Y.Size : X.OtherId < Y.OtherId;
                    });
                    for (const FFit& Fit : Fits)
                    {
                        FNode Joined;
                        if (!MakeJoined(A, Fit, Joined)) { continue; }
                        const FWaiting Again{ Volume(Joined.Shape.Half), Joined.Id, Nodes.Num() };
                        Put(MoveTemp(Joined));
                        Waiting.HeapPush(Again, Before);
                        break;
                    }
                }
            }

            int32 NumLive() const { return Algo::CountIf(Nodes, [](const FNode& Node) { return Node.bLive; }); }

            TArray<FJoined> Take()
            {
                TArray<FJoined> Out;
                for (FNode& Node : Nodes)
                {
                    if (!Node.bLive) { continue; }
                    FJoined& Box = Out.AddDefaulted_GetRef();
                    Box.Shape = Node.Shape;
                    Box.Id = Node.Id;
                    // Its pixels carry the rows of all its pieces, so none of them is the box's: the shader then leaves it out for
                    // a pixel that stands in it (Neighbours).
                    Box.Row = Node.Pieces.Num() == 1 ? Node.Row : 0;
                    Box.Pieces = MoveTemp(Node.Pieces);
                }
                Out.Sort([](const FJoined& A, const FJoined& B) { return A.Id < B.Id; });
                return Out;
            }

        private:
            struct FNode
            {
                FBoxShape Shape;
                FVector Min = FVector::ZeroVector, Max = FVector::ZeroVector;   // in the world
                FLooks Least, Most;
                double Held = 0.0;   // what it holds, by JoinThickness_cm
                uint64 Id = 0;
                int32 Row = 0;
                bool bAlone = false;
                bool bLive = true;
                TArray<int32> Pieces;
            };
            struct FWaiting
            {
                double Size = 0.0;
                uint64 Id = 0;
                int32 Node = 0;
            };
            /** Two boxes in a common one. */
            struct FFit
            {
                int32 Other = 0;
                uint64 OtherId = 0;
                FBoxShape Shape;
                double Size = 0.0;   // by JoinThickness_cm
                double Fill = 0.0;   // of it, by the two alone
                int32 GapAxis = INDEX_NONE;   // they do not touch: the gap between them, in the common box's frame
                double GapFrom = 0.0, GapTo = 0.0;
            };

            /** The grid's cell, cm; a box over more cells than MostCells is kept in a list that every search reads. As wide as a
             *  storey is long: with cells of 4 m a city's walls were each over too many, and joining it took three times as long. */
            static constexpr double Cell_cm = 1200.0;
            static constexpr int64 MostCells = 512;

            static FIntVector CellOf(const FVector& At)
            {
                return FIntVector(FMath::FloorToInt32(At.X / Cell_cm), FMath::FloorToInt32(At.Y / Cell_cm), FMath::FloorToInt32(At.Z / Cell_cm));
            }

            static int64 NumCells(const FIntVector& From, const FIntVector& To)
            {
                return int64(To.X - From.X + 1) * int64(To.Y - From.Y + 1) * int64(To.Z - From.Z + 1);
            }

            void Put(FNode&& Node)
            {
                const FVector Half = HalfIn(FQuat::Identity, Node.Shape.Turn, Node.Shape.Half);
                Node.Min = Node.Shape.Centre - Half;
                Node.Max = Node.Shape.Centre + Half;
                const int32 Index = Nodes.Num();
                const FIntVector From = CellOf(Node.Min), To = CellOf(Node.Max);
                if (NumCells(From, To) > MostCells) { Large.Add(Index); }
                else
                {
                    for (int32 x = From.X; x <= To.X; ++x)
                    for (int32 y = From.Y; y <= To.Y; ++y)
                    for (int32 z = From.Z; z <= To.Z; ++z) { Grid.FindOrAdd(FIntVector(x, y, z)).Add(Index); }
                }
                Nodes.Add(MoveTemp(Node));
                Live.Add(Index);
                Seen.Add(0);
            }

            /** The live boxes within Reach of a region. */
            void Find(const FVector& Min, const FVector& Max, const double Reach, TArray<int32>& Out)
            {
                Out.Reset();
                ++Search;
                const FVector Lo = Min - FVector(Reach), Hi = Max + FVector(Reach);
                auto Look = [&](const int32 i)
                {
                    if (Seen[i] == Search) { return; }
                    Seen[i] = Search;
                    const FNode& N = Nodes[i];
                    if (N.bLive && N.Min.X <= Hi.X && N.Max.X >= Lo.X && N.Min.Y <= Hi.Y && N.Max.Y >= Lo.Y && N.Min.Z <= Hi.Z && N.Max.Z >= Lo.Z) { Out.Add(i); }
                };
                const FIntVector From = CellOf(Lo), To = CellOf(Hi);
                if (NumCells(From, To) > MostCells)
                {
                    // Among the live ones, or each such search would go through all that was joined away.
                    for (int32 k = Live.Num() - 1; k >= 0; --k)
                    {
                        if (Nodes[Live[k]].bLive) { Look(Live[k]); }
                        else { Live.RemoveAtSwap(k); }
                    }
                    return;
                }
                for (const int32 i : Large) { Look(i); }
                for (int32 x = From.X; x <= To.X; ++x)
                for (int32 y = From.Y; y <= To.Y; ++y)
                for (int32 z = From.Z; z <= To.Z; ++z)
                {
                    if (TArray<int32>* const Cell = Grid.Find(FIntVector(x, y, z)))
                    {
                        // Boxes that were joined away are dropped here, or a cell of a large wall would hold all of its past.
                        for (int32 k = Cell->Num() - 1; k >= 0; --k)
                        {
                            if (Nodes[(*Cell)[k]].bLive) { Look((*Cell)[k]); }
                            else { Cell->RemoveAtSwap(k); }
                        }
                    }
                }
            }

            bool FitTogether(const int32 A, const int32 B, const bool bAcross, FFit& Out) const
            {
                const FNode& NA = Nodes[A];
                const FNode& NB = Nodes[B];
                if (NB.bAlone) { return false; }
                FLooks Least = NA.Least, Most = NA.Most;
                Widen(Least, Most, NB.Least, NB.Most);
                if (Spread_C(Least, Most) > JoinSpread_C) { return false; }

                const double SizeA = Volume(NA.Shape.Half), SizeB = Volume(NB.Shape.Half);
                const bool bAIsBig = SizeA != SizeB ? SizeA > SizeB : NA.Id < NB.Id;
                const FBoxShape& Big = bAIsBig ? NA.Shape : NB.Shape;
                const FBoxShape& Small = bAIsBig ? NB.Shape : NA.Shape;
                const FVector Off = Big.Turn.UnrotateVector(Small.Centre - Big.Centre);
                const FVector Half = HalfIn(Big.Turn, Small.Turn, Small.Half);
                for (int32 k = 0; k < 3; ++k)
                {
                    const double Gap = FMath::Abs(Off[k]) - Big.Half[k] - Half[k];
                    if (Gap <= JoinTouch_cm) { continue; }
                    if (!bAcross || Gap > JoinAcross_cm || Out.GapAxis != INDEX_NONE) { return false; }
                    Out.GapAxis = k;
                    Out.GapFrom = Off[k] > 0.0 ? Big.Half[k] : Off[k] + Half[k];
                    Out.GapTo = Off[k] > 0.0 ? Off[k] - Half[k] : -Big.Half[k];
                }
                // A low wall is not joined to the road it stands on: the two would be flat together, and so the ground. A cornice, as
                // flat as a road, lies on top.
                constexpr double Low_cm = 30.0;
                const bool bBigFlat = IsFlat(Big);
                if (bBigFlat != IsFlat(Small) && FMath::Max(Height_cm(Big), Height_cm(Small)) > Low_cm
                    && (bBigFlat ? Big : Small).Centre.Z < (bBigFlat ? Small : Big).Centre.Z) { return false; }

                const FVector Lo(FMath::Min(-Big.Half.X, Off.X - Half.X), FMath::Min(-Big.Half.Y, Off.Y - Half.Y), FMath::Min(-Big.Half.Z, Off.Z - Half.Z));
                const FVector Hi(FMath::Max(Big.Half.X, Off.X + Half.X), FMath::Max(Big.Half.Y, Off.Y + Half.Y), FMath::Max(Big.Half.Z, Off.Z + Half.Z));
                Out.Other = B;
                Out.OtherId = NB.Id;
                Out.Shape.Turn = Big.Turn;
                Out.Shape.Half = (Hi - Lo) * 0.5;
                const FVector Middle = (Lo + Hi) * 0.5;
                Out.Shape.Centre = Big.Centre + Big.Turn.RotateVector(Middle);
                if (Out.GapAxis != INDEX_NONE) { Out.GapFrom -= Middle[Out.GapAxis]; Out.GapTo -= Middle[Out.GapAxis]; }
                Out.Size = Volume(ThickHalf(Out.Shape.Half));
                Out.Fill = FMath::Min((NA.Held + NB.Held) / Out.Size, 1.0);
                // Across a gap, or late in the joining, what else lies in the common box may still fill it (MakeJoined).
                return bAcross ? Out.Fill >= 0.25 * JoinFill : Out.Fill >= JoinFill;
            }

            /** Make the common box, with everything that lies in it. False: a thing in it forbids it, or it would hold too little. */
            bool MakeJoined(const int32 A, const FFit& Fit, FNode& Out)
            {
                const FNode& NA = Nodes[A];
                const FNode& NB = Nodes[Fit.Other];
                Out.Shape = Fit.Shape;
                Out.Least = NA.Least;
                Out.Most = NA.Most;
                Widen(Out.Least, Out.Most, NB.Least, NB.Most);
                double Held = NA.Held + NB.Held, InGap = 0.0, GapSize = 0.0;
                const FVector Thick = ThickHalf(Fit.Shape.Half);
                if (Fit.GapAxis != INDEX_NONE)
                {
                    GapSize = Volume(Thick) / (2.0 * Thick[Fit.GapAxis]) * (Fit.GapTo - Fit.GapFrom);
                }

                const FVector Half = HalfIn(FQuat::Identity, Fit.Shape.Turn, Fit.Shape.Half);
                Find(Fit.Shape.Centre - Half, Fit.Shape.Centre + Half, 0.0, Inside);
                TArray<int32, TInlineAllocator<16>> Swallowed;
                for (const int32 C : Inside)
                {
                    if (C == A || C == Fit.Other) { continue; }
                    const FNode& NC = Nodes[C];
                    const FVector Off = Fit.Shape.Turn.UnrotateVector(NC.Shape.Centre - Fit.Shape.Centre);
                    const FVector Size = HalfIn(Fit.Shape.Turn, NC.Shape.Turn, NC.Shape.Half), ThickSize = ThickHalf(Size);
                    double Share = 1.0, Common = 1.0;   // of it, how much lies in the box; and how much of the gap it fills
                    for (int32 k = 0; k < 3; ++k)
                    {
                        const double Over = FMath::Min(Fit.Shape.Half[k], Off[k] + Size[k]) - FMath::Max(-Fit.Shape.Half[k], Off[k] - Size[k]);
                        Share *= FMath::Clamp(Over / (2.0 * Size[k]), 0.0, 1.0);
                        const bool bGap = k == Fit.GapAxis;
                        Common *= FMath::Max(FMath::Min(bGap ? Fit.GapTo : Thick[k], Off[k] + ThickSize[k])
                                             - FMath::Max(bGap ? Fit.GapFrom : -Thick[k], Off[k] - ThickSize[k]), 0.0);
                    }
                    FLooks Least = Out.Least, Most = Out.Most;
                    Widen(Least, Most, NC.Least, NC.Most);
                    const bool bAlike = Spread_C(Least, Most) <= Swallow_C;
                    if (Share >= 0.5 && !bAlike) { return false; }   // it would vanish in the box, and it shows
                    if (bAlike && !NC.bAlone)
                    {
                        InGap += Common;
                        if (Share >= 0.5) { Swallowed.Add(C); Held += NC.Held; }
                    }
                }
                if (Held < JoinFill * Fit.Size || (Fit.GapAxis != INDEX_NONE && InGap < 0.5 * GapSize)) { return false; }

                Out.Held = FMath::Min(Held, Fit.Size);
                Out.Id = FMath::Min(NA.Id, NB.Id);
                Swallowed.Add(A);
                Swallowed.Add(Fit.Other);
                for (const int32 C : Swallowed)
                {
                    FNode& Gone = Nodes[C];
                    Gone.bLive = false;
                    Out.Id = FMath::Min(Out.Id, Gone.Id);
                    Out.Pieces.Append(Gone.Pieces);
                }
                return true;
            }

            TArray<FNode> Nodes;
            TMap<FIntVector, TArray<int32>> Grid;
            TArray<int32> Large;
            TArray<int32> Live;   // and some joined away since the last search of all
            TArray<uint32> Seen;
            uint32 Search = 0;
            float Swallow_C = SwallowSpread_C;
            TArray<int32> Inside;
        };

        /** Draw the sides of a joined box in to where JoinReached of each is reached. */
        void DrawIn(FJoined& Box, TConstArrayView<FPiece> Pieces)
        {
            const FBoxShape Was = Box.Shape;
            FVector Lo = -Was.Half, Hi = Was.Half;
            for (int32 k = 0; k < NumSides; ++k)
            {
                const int32 Axis = k / 2, a = (Axis + 1) % 3, b = (Axis + 2) % 3;
                const double Way = k % 2 == 1 ? 1.0 : -1.0;
                TArray<TPair<double, double>> Reaches;   // how far out each piece reaches, and how much of the side it covers
                for (const int32 i : Box.Pieces)
                {
                    const FVector Off = Was.Turn.UnrotateVector(Pieces[i].Shape.Centre - Was.Centre);
                    const FVector Half = HalfIn(Was.Turn, Pieces[i].Shape.Turn, Pieces[i].Shape.Half);
                    Reaches.Emplace(FMath::Min(Way * Off[Axis] + Half[Axis], Was.Half[Axis]), Half[a] * Half[b] / (Was.Half[a] * Was.Half[b]));
                }
                Reaches.Sort([](const TPair<double, double>& A, const TPair<double, double>& B) { return A.Key != B.Key ? A.Key > B.Key : A.Value > B.Value; });
                double Covered = 0.0;
                for (const TPair<double, double>& Reach : Reaches)
                {
                    Covered += Reach.Value;
                    if (Covered < JoinReached) { continue; }
                    (Way > 0.0 ? Hi : Lo)[Axis] = Way * Reach.Key;
                    break;
                }
            }
            const FVector Half = (Hi - Lo) * 0.5;
            if (Half.X < 1.0 || Half.Y < 1.0 || Half.Z < 1.0) { return; }
            Box.Shape.Half = Half;
            Box.Shape.Centre = Was.Centre + Was.Turn.RotateVector((Lo + Hi) * 0.5);
        }

        /** A ray that starts in a box's own measure: where it enters and leaves, in the units of its direction, and by which side. */
        bool Meets(const FVector3f& From, const FVector3f& Along, float& OutIn, float& OutOut, int32& OutSide)
        {
            FVector3f Lo, Hi;
            for (int32 k = 0; k < 3; ++k)
            {
                const float D = FMath::Abs(Along[k]) <= 1.0e-9f ? Along[k] + 2.0e-9f : Along[k];
                const float A = (-1.0f - From[k]) / D, B = (1.0f - From[k]) / D;
                Lo[k] = FMath::Min(A, B);
                Hi[k] = FMath::Max(A, B);
            }
            OutIn = FMath::Max3(Lo.X, Lo.Y, Lo.Z);
            OutOut = FMath::Min3(Hi.X, Hi.Y, Hi.Z);
            const int32 Axis = Lo.X >= Lo.Y && Lo.X >= Lo.Z ? 0 : Lo.Y >= Lo.Z ? 1 : 2;
            OutSide = 2 * Axis + (Along[Axis] < 0.0f ? 1 : 0);
            return OutIn < OutOut && OutOut > 0.0f;
        }

        /** Split boxes at the middle of their widest spread until there are Groups of them. */
        void SplitByPlace(TConstArrayView<FListed> Boxes, TArrayView<int32> Which, const int32 Groups, TArray<TArrayView<int32>>& Out)
        {
            if (Groups <= 1) { Out.Add(Which); return; }
            FVector Lo = Boxes[Which[0]].Shape.Centre, Hi = Lo;
            for (const int32 i : Which) { Lo = Lo.ComponentMin(Boxes[i].Shape.Centre); Hi = Hi.ComponentMax(Boxes[i].Shape.Centre); }
            const FVector Size = Hi - Lo;
            const int32 Axis = Size.X >= Size.Y && Size.X >= Size.Z ? 0 : Size.Y >= Size.Z ? 1 : 2;
            Which.Sort([&Boxes, Axis](const int32 A, const int32 B)
            {
                const double PA = Boxes[A].Shape.Centre[Axis], PB = Boxes[B].Shape.Centre[Axis];
                return PA != PB ? PA < PB : A < B;
            });
            const int32 Left = Groups / 2, Cut = FMath::Min(Left * GroupSize, Which.Num());
            SplitByPlace(Boxes, Which.Left(Cut), Left, Out);
            SplitByPlace(Boxes, Which.RightChop(Cut), Groups - Left, Out);
        }

        FVector4f Texel(TConstArrayView<Branch::FLine> Lines, const int32 Line, const int32 i)
        {
            const float* const V = &Lines[Line].V[i * 4];
            return FVector4f(V[0], V[1], V[2], V[3]);
        }

        /** The shader's RsThermalInsideEdge: how much of a ray that is Width wide a box takes, by how far inside its outline it goes.
         *  An edge of the outline is one of the box's own, along an axis c; its distance to the ray lies in the plane of the other two. */
        float InsideEdge(const FVector3f& From, const FVector3f& Along, const FVector3f& Half, const float Width)
        {
            if (!(Width > 0.001f)) { return 1.0f; }
            float Least = 1.0e6f;
            for (int32 c = 0; c < 3; ++c)
            {
                const int32 a = (c + 1) % 3, b = (c + 2) % 3;
                const float DA = FMath::Abs(Along[a]), DB = FMath::Abs(Along[b]), Across = FMath::Sqrt(DA * DA + DB * DB);
                if (Across <= 1.0e-4f) { continue; }   // the ray runs along these edges: the other two pairs hold its outline
                const float SA = Along[a] >= 0.0f ? From[a] : -From[a], SB = Along[b] >= 0.0f ? From[b] : -From[b];
                const float One = ((Half[a] - SA) * DB + (Half[b] + SB) * DA) / Across;
                const float Two = ((Half[a] + SA) * DB + (Half[b] - SB) * DA) / Across;
                Least = FMath::Min3(Least, One, Two);
            }
            return FMath::Clamp(Least / Width, 0.0f, 1.0f);
        }
    }

    TArray<FJoined> Join(TConstArrayView<FPiece> Pieces)
    {
        FJoining Joining(Pieces);
        Joining.Run(false, SwallowSpread_C);   // what touches; then, among the few that are left, across the windows too
        Joining.Run(true, SwallowSpread_C);
        // Too many for the list: a pane lost in its wall is a few degrees off, a wall lost from the list is a hole with cold sky in it.
        if (Joining.NumLive() > MaxBoxes) { Joining.Run(true, LooseSwallow_C); }
        TArray<FJoined> Out = Joining.Take();
        for (FJoined& Box : Out) { if (Box.Pieces.Num() > 1) { DrawIn(Box, Pieces); } }
        return Out;
    }

    bool IsFlat(const FBoxShape& Shape)
    {
        const FVector Size = 2.0 * HalfIn(FQuat::Identity, Shape.Turn, Shape.Half);
        return Size.Z <= 5.0 || (Size.Z <= 200.0 && Size.Z <= 0.08 * FMath::Sqrt(Size.X * Size.Y));
    }

    double Fills_sr(const FBoxShape& Shape, const FVector& From)
    {
        const FVector To = Shape.Turn.UnrotateVector(Shape.Centre - From), H = Shape.Half;
        const FVector Beyond = (To.GetAbs() - H).ComponentMax(FVector::ZeroVector);
        const double Near = Beyond.Size();
        if (Near <= 0.0) { return UE_DOUBLE_TWO_PI; }
        const FVector D = To.GetAbs() / FMath::Max(To.Size(), 1.0e-6);
        const double Shadow = 4.0 * (D.X * H.Y * H.Z + D.Y * H.Z * H.X + D.Z * H.X * H.Y);
        return UE_DOUBLE_TWO_PI * (1.0 - Near / FMath::Sqrt(Near * Near + Shadow / UE_DOUBLE_PI));
    }

    FChoice Choose(TConstArrayView<FJoined> Boxes, const FVector& Camera, const TSet<uint64>& Held)
    {
        constexpr double Holding = 1.25;
        FChoice Out;
        TArray<TPair<double, int32>> Wanted;
        Wanted.Reserve(Boxes.Num());
        for (int32 i = 0; i < Boxes.Num(); ++i)
        {
            const FBoxShape& Shape = Boxes[i].Shape;
            if (Shape.Centre.Z + 0.5 * Height_cm(Shape) < Camera.Z && IsFlat(Shape)) { continue; }   // the ground
            const FVector To = Shape.Turn.UnrotateVector(Camera - Shape.Centre).GetAbs();
            if (To.X <= Shape.Half.X && To.Y <= Shape.Half.Y && To.Z <= Shape.Half.Z) { ++Out.NumAround; continue; }
            Wanted.Emplace(Fills_sr(Shape, Camera) * (Held.Contains(Boxes[i].Id) ? Holding : 1.0), i);
        }
        Wanted.Sort([&Boxes](const TPair<double, int32>& A, const TPair<double, int32>& B)
        {
            return A.Key != B.Key ? A.Key > B.Key : Boxes[A.Value].Id < Boxes[B.Value].Id;
        });
        const int32 Num = FMath::Min(Wanted.Num(), MaxBoxes);
        Out.NumTooMany = Wanted.Num() - Num;
        for (int32 i = 0; i < Num; ++i) { Out.Taken.Add(Wanted[i].Value); }
        return Out;
    }

    float SideTemperature_C(const Branch::FLine& Values, const FVector& Normal, const FSun& Sun, const float Lit)
    {
        // The positions are SurfaceScalarNames'. The terms are ThermalSide.ush's, RsThermalSide.
        const float* const V = Values.V;
        const float Pattern = V[1] * V[5] * Sun.Visibility
            * (static_cast<float>(FMath::Clamp(FVector::DotProduct(Normal, Sun.Toward), 0.0, 1.0)) * Lit - V[7]);
        const float Scalars = FMath::Lerp(V[4] + Pattern, V[2], V[3]);
        return FMath::Lerp(Scalars, V[15] + 0.5f * (V[13] + V[14]), V[12]);
    }

    float SideRadiance(const Branch::FLine& Values, const float T_C, const FVector& Normal, const FSurroundings& Around)
    {
        const Branch::FShineValues& Shine = Around.Shine;
        const float Eps = FMath::Clamp(Values.V[0], 0.0f, 1.0f);
        const float FSky = FMath::Clamp(FMath::Min(Values.V[6], static_cast<float>(0.5 * (1.0 + Normal.Z))), 0.0f, 1.0f);
        const float At = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(2.0f * FSky - 1.0f, -1.0f, 1.0f))) / TiltTableStepDeg;
        const int32 Lo = FMath::Clamp(FMath::FloorToInt32(At), 0, TiltTableEntries - 2);
        const float Sky = FMath::Lerp(Shine.SkyByTilt[Lo], Shine.SkyByTilt[Lo + 1], FMath::Clamp(At - Lo, 0.0f, 1.0f));
        const float Place = FMath::Lerp(Shine.Ground, Sky, FSky);
        return Eps * Around.RadianceOf(T_C) + (1.0f - Eps) * FMath::Lerp(Shine.ReflectedCold, Shine.ReflectedWarm, Place);
    }

    FVector SideNormal(const FBoxShape& Shape, const int32 Side)
    {
        FVector Axis = FVector::ZeroVector;
        Axis[Side / 2] = Side % 2 == 0 ? -1.0 : 1.0;
        return Shape.Turn.RotateVector(Axis);
    }

    bool IsInShade(TConstArrayView<FListed> Boxes, const int32 Own, const FVector& From, const FVector& Toward)
    {
        for (int32 i = 0; i < Boxes.Num(); ++i)
        {
            if (i == Own) { continue; }
            const FBoxShape& Shape = Boxes[i].Shape;
            const FVector Off = Shape.Centre - From;
            const double Along = FVector::DotProduct(Off, Toward), Radius2 = Shape.Half.SizeSquared();
            if (Off.SizeSquared() - Along * Along > Radius2 || (Along < 0.0 && Along * Along > Radius2)) { continue; }
            const FVector O = Shape.Turn.UnrotateVector(-Off) / Shape.Half, D = Shape.Turn.UnrotateVector(Toward) / Shape.Half;
            float In = 0.0f, Out = 0.0f;
            int32 Side = 0;
            if (Meets(FVector3f(O), FVector3f(D), In, Out, Side)) { return true; }
        }
        return false;
    }

    float WarmEnd(const float Cold, const float Warm, const float Hottest, const float PerC)
    {
        // Rounding moves a place by half a step at most.
        return FMath::Max(Warm, FMath::Min(Hottest, Cold + 2.0f * PlaceSteps * MostRounding_C * PerC));
    }

    void Rescale(Branch::FShineValues& Shine, const float Cold, const float Warm)
    {
        const float Was = Shine.ReflectedWarm - Shine.ReflectedCold, Off = Shine.ReflectedCold - Cold, Span = Warm - Cold;
        auto Move = [Was, Off, Span](float& Place) { Place = FMath::Clamp((Place * Was + Off) / Span, 0.0f, 1.0f); };
        Move(Shine.Ground);
        for (float& Place : Shine.SkyByTilt) { Move(Place); }
        for (float& Place : Shine.SkyByDirection) { Move(Place); }
        Shine.ReflectedCold = Cold;
        Shine.ReflectedWarm = Warm;
    }

    TArray<Branch::FLine> PackBoxes(TConstArrayView<FListed> Boxes, const FVector& Origin, const float Cold, const float Warm)
    {
        check(Boxes.Num() <= MaxBoxes);
        TArray<Branch::FLine> Lines;
        Lines.SetNum(1);
        auto Put = [&Lines](const int32 Line, const int32 Texel, const FVector& V, const double W)
        {
            if (Lines.Num() <= Line) { Lines.SetNum(Line + 1); }
            float* const To = &Lines[Line].V[Texel * 4];
            To[0] = static_cast<float>(V.X);
            To[1] = static_cast<float>(V.Y);
            To[2] = static_cast<float>(V.Z);
            To[3] = static_cast<float>(W);
        };
        auto PlaceOf = [Cold, Span = FMath::Max(Warm - Cold, 1.0e-6f * Warm)](const float Radiance) { return FMath::Clamp((Radiance - Cold) / Span, 0.0f, 1.0f); };

        TArray<int32> Order;
        for (int32 i = 0; i < Boxes.Num(); ++i) { Order.Add(i); }
        TArray<TArrayView<int32>> Groups;
        if (Boxes.Num() > 0) { SplitByPlace(Boxes, Order, (Boxes.Num() + GroupSize - 1) / GroupSize, Groups); }

        // The shader counts from the point as a float has it: so does every position here.
        const FVector From = FVector(FVector3f(Origin));
        Put(0, 0, FVector(Groups.Num(), From.X, From.Y), From.Z);
        float Least = 1.0f, Most = 0.0f;
        int32 Box = 0, Spot = 0;
        for (int32 g = 0; g < Groups.Num(); ++g)
        {
            FVector Lo = Boxes[Groups[g][0]].Shape.Centre, Hi = Lo;
            for (const int32 i : Groups[g]) { Lo = Lo.ComponentMin(Boxes[i].Shape.Centre); Hi = Hi.ComponentMax(Boxes[i].Shape.Centre); }
            const FVector Middle = 0.5 * (Lo + Hi);
            double Radius = 0.0;
            for (const int32 i : Groups[g]) { Radius = FMath::Max(Radius, FVector::Dist(Middle, Boxes[i].Shape.Centre) + Boxes[i].Shape.Half.Size()); }
            Put(0, GroupTexel + 2 * g, Middle - From, Radius);
            Put(0, GroupTexel + 2 * g + 1, FVector(Box, Groups[g].Num(), 0.0), 0.0);

            for (const int32 i : Groups[g])
            {
                const FListed& Listed = Boxes[i];
                const int32 Line = FirstBoxLine + Box / BoxesPerLine, First = Box % BoxesPerLine * BoxTexels;
                const FVector Off = From - Listed.Shape.Centre;
                for (int32 k = 0; k < 3; ++k)
                {
                    const FVector Row = SideNormal(Listed.Shape, 2 * k + 1) / Listed.Shape.Half[k];
                    Put(Line, First + k, Row, FVector::DotProduct(Row, Off));
                }
                float P[NumSides];
                for (int32 k = 0; k < NumSides; ++k)
                {
                    P[k] = PlaceOf(Listed.Radiance[k]);
                    Least = FMath::Min(Least, P[k]);
                    Most = FMath::Max(Most, P[k]);
                }
                Put(Line, First + 3, FVector(Listed.Row, Spot, Listed.Spots.Num()), 0.0);
                Put(Line, First + 4, FVector(P[0], P[1], P[2]), P[3]);
                Put(Line, First + 5, FVector(P[4], P[5], 0.0), 0.0);
                for (const FListedSpot& S : Listed.Spots)
                {
                    const int32 At = Spot % SpotsPerLine * SpotTexels, SpotLine = FirstSpotLine + Spot / SpotsPerLine;
                    const float Place = PlaceOf(S.Radiance);
                    Most = FMath::Max(Most, Place);
                    Put(SpotLine, At, S.Middle, Place);
                    Put(SpotLine, At + 1, S.Half, 0.0);
                    ++Spot;
                }
                ++Box;
            }
        }
        Put(0, 1, FVector(Least, Most, 0.0), 0.0);
        return Lines;
    }

    float Neighbours(TConstArrayView<Branch::FLine> Lines, const FVector& At, const FVector& Toward, const int32 Row,
                     const float Roughness, const float Beyond)
    {
        const FVector4f Head = Texel(Lines, 0, 0);
        const FVector3f P = FVector3f(At) - FVector3f(Head.Y, Head.Z, Head.W), M(Toward);
        auto Turned = [&Lines, &P, &M](const int32 Box, FVector3f& OutFrom, FVector3f& OutAlong, FVector3f& OutHalf)
        {
            for (int32 k = 0; k < 3; ++k)
            {
                const FVector4f R = Texel(Lines, FirstBoxLine + Box / BoxesPerLine, Box % BoxesPerLine * BoxTexels + k);
                const FVector3f Axis(R.X, R.Y, R.Z);
                OutFrom[k] = FVector3f::DotProduct(Axis, P) + R.W;
                OutAlong[k] = FVector3f::DotProduct(Axis, M);
                OutHalf[k] = 1.0f / Axis.Size();
            }
        };

        // The two nearest boxes on the way.
        float First_cm = 1.0e9f, Second_cm = 1.0e9f;
        int32 First = INDEX_NONE, Second = INDEX_NONE;
        FVector3f From, Along, Half;
        for (int32 g = 0; g < static_cast<int32>(Head.X); ++g)
        {
            const FVector4f Ball = Texel(Lines, 0, GroupTexel + 2 * g);
            const FVector3f Off = FVector3f(Ball.X, Ball.Y, Ball.Z) - P;
            const float Way = FVector3f::DotProduct(Off, M);
            if (Off.SizeSquared() - Way * Way > Ball.W * Ball.W || Way < -Ball.W || Way - Ball.W > Second_cm) { continue; }
            const FVector4f Which = Texel(Lines, 0, GroupTexel + 2 * g + 1);
            for (int32 Box = static_cast<int32>(Which.X); Box < static_cast<int32>(Which.X + Which.Y); ++Box)
            {
                Turned(Box, From, Along, Half);
                float In = 0.0f, Out = 0.0f;
                int32 Side = 0;
                if (!Meets(From, Along, In, Out, Side)) { continue; }
                const int32 BoxRow = static_cast<int32>(Texel(Lines, FirstBoxLine + Box / BoxesPerLine, Box % BoxesPerLine * BoxTexels + 3).X);
                if (BoxRow > 0) { if (BoxRow == Row) { continue; } }
                else
                {
                    const FVector3f Room = FVector3f::OneVector + FVector3f::OneVector * StandingMargin_cm / Half;
                    if (FMath::Abs(From.X) <= Room.X && FMath::Abs(From.Y) <= Room.Y && FMath::Abs(From.Z) <= Room.Z) { continue; }
                }
                In = FMath::Max(In, 0.0f);
                if (In < First_cm) { Second_cm = First_cm; Second = First; First_cm = In; First = Box; }
                else if (In < Second_cm) { Second_cm = In; Second = Box; }
            }
        }

        auto See = [&](const int32 Box, const float Behind)
        {
            if (Box == INDEX_NONE) { return Behind; }
            Turned(Box, From, Along, Half);
            float In = 0.0f, Out = 0.0f;
            int32 Side = 0;
            Meets(From, Along, In, Out, Side);
            const int32 Line = FirstBoxLine + Box / BoxesPerLine, Texel0 = Box % BoxesPerLine * BoxTexels;
            const float Own = Texel(Lines, Line, Texel0 + 4 + Side / 4)[Side % 4];
            const float Width = SpreadPerCm * Roughness * Roughness * FMath::Max(In, 0.0f);
            float Place = Own;
            const FVector4f Law = Texel(Lines, Line, Texel0 + 3);
            for (int32 s = static_cast<int32>(Law.Y); s < static_cast<int32>(Law.Y + Law.Z); ++s)
            {
                const int32 SpotLine = FirstSpotLine + s / SpotsPerLine, SpotTexel = s % SpotsPerLine * SpotTexels;
                const FVector4f Middle = Texel(Lines, SpotLine, SpotTexel), Size = Texel(Lines, SpotLine, SpotTexel + 1);
                const FVector3f Off = From - FVector3f(Middle.X, Middle.Y, Middle.Z), Room(Size.X, Size.Y, Size.Z);
                float SpotIn = 0.0f, SpotOut = 0.0f;
                int32 Ignored = 0;
                if (!Meets(Off / Room, Along / Room, SpotIn, SpotOut, Ignored) || SpotIn > In + SpotReach_cm) { continue; }
                Place = FMath::Max(Place, FMath::Lerp(Own, Middle.W, InsideEdge(Off * Half, Along * Half, Room * Half, Width)));
            }
            return FMath::Lerp(Behind, Place, InsideEdge(From * Half, Along * Half, Half, Width));
        };
        return See(First, See(Second, Beyond));
    }
}
