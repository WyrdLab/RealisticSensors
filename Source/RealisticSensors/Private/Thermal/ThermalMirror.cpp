// ThermalMirror.cpp — see Thermal/ThermalMirror.h.
#include "Thermal/ThermalMirror.h"

#include "Async/ParallelFor.h"
#include "Thermal/ThermalWetness.h"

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

        double Height_cm(const FBoxShape& Shape) { return 2.0 * HalfIn(FQuat::Identity, Shape.Turn, Shape.Half).Z; }

        /** The turned box's own area across each of its axes, as solid as it is. */
        FVector SolidAreas(const FBoxShape& Shape, const FVector3f& Solid)
        {
            const FVector& H = Shape.Half;
            return 4.0 * FVector(H.Y * H.Z * Solid.X, H.Z * H.X * Solid.Y, H.X * H.Y * Solid.Z);
        }

        /** How solid a box is on the whole: its outlines' shares, each by its size. */
        float MeanSolid(const FBoxShape& Shape, const FVector3f& Solid)
        {
            const FVector Covered = SolidAreas(Shape, Solid), All = SolidAreas(Shape, FVector3f::OneVector);
            return static_cast<float>((Covered.X + Covered.Y + Covered.Z) / FMath::Max(All.X + All.Y + All.Z, 1.0e-6));
        }

        /** The least and the greatest looks of what a box holds. */
        struct FSpread
        {
            FLooks Least, Most;

            FSpread() = default;
            explicit FSpread(const FLooks& One) : Least(One), Most(One) {}
            void Add(const FSpread& Other)
            {
                Least.Shade_C = FMath::Min(Least.Shade_C, Other.Least.Shade_C);
                Least.Sun_C = FMath::Min(Least.Sun_C, Other.Least.Sun_C);
                Most.Shade_C = FMath::Max(Most.Shade_C, Other.Most.Shade_C);
                Most.Sun_C = FMath::Max(Most.Sun_C, Other.Most.Sun_C);
            }
            /** Its width with another added. */
            float With(const FSpread& Other) const
            {
                return FMath::Max(FMath::Max(Most.Shade_C, Other.Most.Shade_C) - FMath::Min(Least.Shade_C, Other.Least.Shade_C),
                                  FMath::Max(Most.Sun_C, Other.Most.Sun_C) - FMath::Min(Least.Sun_C, Other.Least.Sun_C));
            }
        };

        double FillNeeded(const FVector& Half) { return 2.0 * Half.GetMax() <= SmallBox_cm ? JoinFillSmall : JoinFill; }

        /** Joining at work: the boxes so far, and an index to find those near a place. */
        class FJoining
        {
        public:
            /** @param Pieces  The pieces. @param Order  The order they are taken in (JoinOrder). */
            FJoining(TConstArrayView<FPiece> Pieces, TConstArrayView<int32> Order)
            {
                TArray<int32> Single;
                if (Pieces.Num() > PileFrom) { Pile(Pieces, Order, Single); }
                else { Single.Append(Order.GetData(), Order.Num()); }
                Nodes.Reserve(Nodes.Num() + Single.Num() * 2);
                for (const int32 i : Single)
                {
                    const FPiece& Piece = Pieces[i];
                    FNode Node;
                    Node.Shape = Piece.Shape;
                    Node.Looks = FSpread(Piece.Looks);
                    Node.Held = Volume(ThickHalf(Piece.Shape.Half)) * Piece.Filled;
                    Node.Solid = MeanSolid(Piece.Shape, Piece.Solid);
                    Node.Pieces.Add(i);
                    Put(MoveTemp(Node));
                }
                MakeIndex();
            }

            /** Join until no two boxes fit. bAcross: also across a gap that others fill. */
            void Run(const bool bAcross)
            {
                TArray<FWaiting> Waiting;
                auto Before = [](const FWaiting& A, const FWaiting& B) { return A.Size != B.Size ? A.Size < B.Size : A.Node < B.Node; };
                for (int32 i = 0; i < Nodes.Num(); ++i)
                {
                    if (Nodes[i].bLive) { Waiting.Add(FWaiting{ Volume(Nodes[i].Shape.Half), i }); }
                }
                Waiting.Heapify(Before);
                TArray<int32> Others;
                TArray<FFit> Fits;
                while (Waiting.Num() > 0)
                {
                    FWaiting Next;
                    Waiting.HeapPop(Next, Before, EAllowShrinking::No);
                    const int32 A = Next.Node;
                    if (!Nodes[A].bLive) { continue; }
                    Fits.Reset();
                    Find(Nodes[A].Min, Nodes[A].Max, bAcross ? JoinAcross_cm : JoinTouch_cm, Others);
                    for (const int32 B : Others)
                    {
                        FFit Fit;
                        if (B != A && FitTogether(A, B, bAcross, Fit)) { Fits.Add(Fit); }
                    }
                    // The one it fills a common box with best; of equals the smaller box, so that a wall grows course by course.
                    Fits.Sort([](const FFit& X, const FFit& Y)
                    {
                        if (X.Fill != Y.Fill) { return X.Fill > Y.Fill; }
                        return X.Size != Y.Size ? X.Size < Y.Size : X.Other < Y.Other;
                    });
                    for (const FFit& Fit : Fits)
                    {
                        FNode Joined;
                        if (!MakeJoined(A, Fit, Joined)) { continue; }
                        const FWaiting Again{ Volume(Joined.Shape.Half), Nodes.Num() };
                        Put(MoveTemp(Joined));
                        Waiting.HeapPush(Again, Before);
                        break;
                    }
                }
            }

            TArray<FJoined> Take()
            {
                TArray<FJoined> Out;
                for (FNode& Node : Nodes)
                {
                    if (!Node.bLive) { continue; }
                    FJoined& Box = Out.AddDefaulted_GetRef();
                    Box.Shape = Node.Shape;
                    Box.Pieces = MoveTemp(Node.Pieces);
                }
                return Out;
            }

        private:
            /** Heap the small pieces, a heap for each metre of ground and each three degrees. OutSingle: the pieces in no heap. */
            void Pile(TConstArrayView<FPiece> Pieces, TConstArrayView<int32> Order, TArray<int32>& OutSingle)
            {
                struct FPile
                {
                    TArray<int32> Pieces;
                    FSpread Looks;
                    FVector Min = FVector(MAX_dbl), Max = FVector(-MAX_dbl), Shadows = FVector::ZeroVector;
                };
                TMap<TTuple<FIntVector, FIntVector>, int32> Which;
                TArray<FPile> Piles;   // in the order of their first pieces
                for (const int32 i : Order)
                {
                    const FPiece& Piece = Pieces[i];
                    if (2.0 * Piece.Shape.Half.GetMax() > PileSize_cm) { OutSingle.Add(i); continue; }
                    const FVector At = Piece.Shape.Centre / PileSize_cm;
                    const TTuple<FIntVector, FIntVector> Key(
                        FIntVector(FMath::FloorToInt32(At.X), FMath::FloorToInt32(At.Y), FMath::FloorToInt32(At.Z)),
                        FIntVector(FMath::FloorToInt32(Piece.Looks.Shade_C / JoinSpread_C), FMath::FloorToInt32(Piece.Looks.Sun_C / JoinSpread_C), 0));
                    const int32* Found = Which.Find(Key);
                    if (!Found)
                    {
                        Found = &Which.Add(Key, Piles.AddDefaulted());
                        Piles.Last().Looks = FSpread(Piece.Looks);
                    }
                    FPile& Into = Piles[*Found];
                    // The room and the shadows it takes along the world's axes.
                    const FVector& H = Piece.Shape.Half;
                    const FVector Areas = SolidAreas(Piece.Shape, Piece.Solid);
                    FVector Half = FVector::ZeroVector;
                    for (int32 k = 0; k < 3; ++k)
                    {
                        const FVector Axis = SideNormal(Piece.Shape, 2 * k + 1).GetAbs();
                        Half += Axis * H[k];
                        Into.Shadows += Axis * Areas[k];
                    }
                    Into.Pieces.Add(i);
                    Into.Looks.Add(FSpread(Piece.Looks));
                    Into.Min = Into.Min.ComponentMin(Piece.Shape.Centre - Half);
                    Into.Max = Into.Max.ComponentMax(Piece.Shape.Centre + Half);
                }
                for (FPile& Pile : Piles)
                {
                    if (Pile.Pieces.Num() < 2) { OutSingle.Append(Pile.Pieces); continue; }
                    FNode Heap;
                    Heap.Shape.Centre = 0.5 * (Pile.Min + Pile.Max);
                    Heap.Shape.Half = 0.5 * (Pile.Max - Pile.Min);
                    Heap.Looks = Pile.Looks;
                    // Stones that lie at random cover one another: of n that each cover a share a, 1 - exp(-n a) is covered.
                    const FVector All = SolidAreas(Heap.Shape, FVector3f::OneVector);
                    FVector3f Solid;
                    for (int32 k = 0; k < 3; ++k) { Solid[k] = static_cast<float>(1.0 - FMath::Exp(-Pile.Shadows[k] / FMath::Max(All[k], 1.0))); }
                    Heap.Solid = MeanSolid(Heap.Shape, Solid);
                    Heap.Held = Volume(ThickHalf(Heap.Shape.Half));   // a heap is a thing: how thin it is, its solidity says
                    Heap.Pieces = MoveTemp(Pile.Pieces);
                    Put(MoveTemp(Heap));
                }
            }

            struct FNode
            {
                FBoxShape Shape;
                /** Where its axes point. */
                FVector Axis[3];
                FVector Min = FVector::ZeroVector, Max = FVector::ZeroVector;   // in the world
                FSpread Looks;
                double Held = 0.0;    // what it holds, by JoinThickness_cm
                float Solid = 1.0f;   // on the whole
                bool bLive = true, bFlat = false;
                TArray<int32> Pieces;
            };
            struct FWaiting
            {
                double Size = 0.0;
                int32 Node = 0;
            };
            /** Two boxes in a common one. */
            struct FFit
            {
                int32 Other = 0;
                FBoxShape Shape;
                double Size = 0.0;   // by JoinThickness_cm
                double Fill = 0.0;   // of it, by the two alone
                int32 GapAxis = INDEX_NONE;   // they do not touch: the gap between them, in the common box's frame
                double GapFrom = 0.0, GapTo = 0.0;
            };
            /** Half the room a box takes up along another's axes. */
            static FVector HalfAlong(const FNode& Frame, const FNode& Box)
            {
                FVector Out;
                for (int32 k = 0; k < 3; ++k)
                {
                    Out[k] = FMath::Abs(FVector::DotProduct(Frame.Axis[k], Box.Axis[0])) * Box.Shape.Half.X
                           + FMath::Abs(FVector::DotProduct(Frame.Axis[k], Box.Axis[1])) * Box.Shape.Half.Y
                           + FMath::Abs(FVector::DotProduct(Frame.Axis[k], Box.Axis[2])) * Box.Shape.Half.Z;
                }
                return Out;
            }

            static FVector Along(const FNode& Frame, const FVector& V)
            {
                return FVector(FVector::DotProduct(Frame.Axis[0], V), FVector::DotProduct(Frame.Axis[1], V), FVector::DotProduct(Frame.Axis[2], V));
            }

            void Put(FNode&& Node)
            {
                for (int32 k = 0; k < 3; ++k) { Node.Axis[k] = SideNormal(Node.Shape, 2 * k + 1); }
                const FVector& H = Node.Shape.Half;
                const FVector Half = Node.Axis[0].GetAbs() * H.X + Node.Axis[1].GetAbs() * H.Y + Node.Axis[2].GetAbs() * H.Z;
                Node.Min = Node.Shape.Centre - Half;
                Node.Max = Node.Shape.Centre + Half;
                Node.bFlat = IsFlat(Node.Shape);
                Nodes.Add(MoveTemp(Node));
                if (Words > 0) { Index(Nodes.Num() - 1); }
            }

            /** The slab of an axis a coordinate lies in; what lies beyond the ends is in the end slabs. */
            int32 SlabOf(const int32 Axis, const double At) const { return FMath::Clamp(static_cast<int32>((At - From[Axis]) * PerCm[Axis]), 0, Slabs - 1); }

            /** The index: each axis cut into slabs, and for each slab a bit for each box that reaches into it. A box is near a place
             *  when its bit is set on all three axes. */
            void MakeIndex()
            {
                if (Nodes.Num() == 0) { return; }
                Words = (2 * Nodes.Num() + 63) / 64;   // every joining makes one box out of two or more
                Live.SetNumZeroed(Words);
                FVector Lo = Nodes[0].Min, Hi = Nodes[0].Max;
                for (const FNode& Node : Nodes) { Lo = Lo.ComponentMin(Node.Min); Hi = Hi.ComponentMax(Node.Max); }
                From = Lo;
                for (int32 k = 0; k < 3; ++k)
                {
                    PerCm[k] = Slabs / FMath::Max(Hi[k] - Lo[k], 1.0);
                    InSlab[k].SetNumZeroed(Slabs * Words);
                }
                for (int32 i = 0; i < Nodes.Num(); ++i) { Index(i); }
            }

            void Index(const int32 i)
            {
                const uint64 Bit = 1ull << (i % 64);
                Live[i / 64] |= Bit;
                for (int32 k = 0; k < 3; ++k)
                {
                    const int32 Last = SlabOf(k, Nodes[i].Max[k]);
                    for (int32 s = SlabOf(k, Nodes[i].Min[k]); s <= Last; ++s) { InSlab[k][s * Words + i / 64] |= Bit; }
                }
            }

            /** The live boxes within Reach of a region, in the order they were made. */
            void Find(const FVector& Min, const FVector& Max, const double Reach, TArray<int32>& Out)
            {
                Out.Reset();
                const FVector Lo = Min - FVector(Reach), Hi = Max + FVector(Reach);
                Near = Live;
                for (int32 k = 0; k < 3; ++k)
                {
                    const int32 First = SlabOf(k, Lo[k]), Last = SlabOf(k, Hi[k]);
                    if (First == 0 && Last == Slabs - 1) { continue; }
                    Reached.Reset();
                    Reached.Append(&InSlab[k][First * Words], Words);
                    uint64* const Any = Reached.GetData();
                    for (int32 s = First + 1; s <= Last; ++s)
                    {
                        const uint64* const Slab = &InSlab[k][s * Words];
                        for (int32 w = 0; w < Words; ++w) { Any[w] |= Slab[w]; }
                    }
                    uint64* const All = Near.GetData();
                    for (int32 w = 0; w < Words; ++w) { All[w] &= Any[w]; }
                }
                for (int32 w = 0; w < Words; ++w)
                {
                    for (uint64 Left = Near[w]; Left != 0; Left &= Left - 1)
                    {
                        const int32 i = 64 * w + static_cast<int32>(FMath::CountTrailingZeros64(Left));
                        const FNode& Node = Nodes[i];
                        if (Node.Min.X <= Hi.X && Node.Max.X >= Lo.X && Node.Min.Y <= Hi.Y && Node.Max.Y >= Lo.Y && Node.Min.Z <= Hi.Z && Node.Max.Z >= Lo.Z) { Out.Add(i); }
                    }
                }
            }

            bool FitTogether(const int32 A, const int32 B, const bool bAcross, FFit& Out) const
            {
                const FNode& NA = Nodes[A];
                const FNode& NB = Nodes[B];
                if (NA.Looks.With(NB.Looks) > JoinSpread_C || FMath::Abs(NA.Solid - NB.Solid) > JoinSolid) { return false; }

                const double SizeA = Volume(NA.Shape.Half), SizeB = Volume(NB.Shape.Half);
                const bool bAIsBig = SizeA != SizeB ? SizeA > SizeB : A < B;
                const FNode& Big = bAIsBig ? NA : NB;
                const FNode& Small = bAIsBig ? NB : NA;
                const FVector Off = Along(Big, Small.Shape.Centre - Big.Shape.Centre);
                const FVector Half = HalfAlong(Big, Small);
                const FVector& BigHalf = Big.Shape.Half;
                for (int32 k = 0; k < 3; ++k)
                {
                    const double Gap = FMath::Abs(Off[k]) - BigHalf[k] - Half[k];
                    if (Gap <= JoinTouch_cm) { continue; }
                    if (!bAcross || Gap > JoinAcross_cm || Out.GapAxis != INDEX_NONE) { return false; }
                    Out.GapAxis = k;
                    Out.GapFrom = Off[k] > 0.0 ? BigHalf[k] : Off[k] + Half[k];
                    Out.GapTo = Off[k] > 0.0 ? Off[k] - Half[k] : -BigHalf[k];
                }
                const FVector Lo(FMath::Min(-BigHalf.X, Off.X - Half.X), FMath::Min(-BigHalf.Y, Off.Y - Half.Y), FMath::Min(-BigHalf.Z, Off.Z - Half.Z));
                const FVector Hi(FMath::Max(BigHalf.X, Off.X + Half.X), FMath::Max(BigHalf.Y, Off.Y + Half.Y), FMath::Max(BigHalf.Z, Off.Z + Half.Z));
                Out.Shape.Half = (Hi - Lo) * 0.5;
                Out.Size = Volume(ThickHalf(Out.Shape.Half));
                Out.Fill = FMath::Min((NA.Held + NB.Held) / Out.Size, 1.0);
                // Across a gap, or late in the joining, what else lies in the common box may still fill it (MakeJoined).
                if (Out.Fill < (bAcross ? 0.25 : 1.0) * FillNeeded(Out.Shape.Half)) { return false; }

                // A low wall is not joined to the road it stands on: the two would be flat together, and so the ground. A cornice, as
                // flat as a road, lies on top.
                constexpr double Low_cm = 30.0;
                const bool bBigFlat = Big.bFlat;
                if (bBigFlat != Small.bFlat && FMath::Max(Big.Max.Z - Big.Min.Z, Small.Max.Z - Small.Min.Z) > Low_cm
                    && (bBigFlat ? Big : Small).Shape.Centre.Z < (bBigFlat ? Small : Big).Shape.Centre.Z) { return false; }

                Out.Other = B;
                Out.Shape.Turn = Big.Shape.Turn;
                const FVector Middle = (Lo + Hi) * 0.5;
                Out.Shape.Centre = Big.Shape.Centre + Big.Axis[0] * Middle.X + Big.Axis[1] * Middle.Y + Big.Axis[2] * Middle.Z;
                if (Out.GapAxis != INDEX_NONE) { Out.GapFrom -= Middle[Out.GapAxis]; Out.GapTo -= Middle[Out.GapAxis]; }
                return true;
            }

            /** Make the common box, with everything that lies in it. False: a thing in it forbids it, or it would hold too little. */
            bool MakeJoined(const int32 A, const FFit& Fit, FNode& Out)
            {
                const FNode& NA = Nodes[A];
                const FNode& NB = Nodes[Fit.Other];
                Out.Shape = Fit.Shape;
                for (int32 k = 0; k < 3; ++k) { Out.Axis[k] = SideNormal(Out.Shape, 2 * k + 1); }
                Out.Looks = NA.Looks;
                Out.Looks.Add(NB.Looks);
                Out.Solid = static_cast<float>((NA.Held * NA.Solid + NB.Held * NB.Solid) / FMath::Max(NA.Held + NB.Held, 1.0e-6));
                double Held = NA.Held + NB.Held, InGap = 0.0, GapSize = 0.0;
                const FVector& Room = Fit.Shape.Half;
                const FVector Thick = ThickHalf(Room);
                if (Fit.GapAxis != INDEX_NONE)
                {
                    GapSize = Volume(Thick) / (2.0 * Thick[Fit.GapAxis]) * (Fit.GapTo - Fit.GapFrom);
                }

                const FVector Half = Out.Axis[0].GetAbs() * Room.X + Out.Axis[1].GetAbs() * Room.Y + Out.Axis[2].GetAbs() * Room.Z;
                Find(Fit.Shape.Centre - Half, Fit.Shape.Centre + Half, 0.0, Inside);
                TArray<int32, TInlineAllocator<16>> Swallowed;
                for (const int32 C : Inside)
                {
                    if (C == A || C == Fit.Other) { continue; }
                    const FNode& NC = Nodes[C];
                    const FVector Off = Along(Out, NC.Shape.Centre - Fit.Shape.Centre);
                    const FVector Size = HalfAlong(Out, NC), ThickSize = ThickHalf(Size);
                    double Share = 1.0, Common = 1.0, Beyond = 0.0;   // of it, how much lies in the box; how much of the gap it fills; how far it sticks out, past what is allowed
                    for (int32 k = 0; k < 3; ++k)
                    {
                        const double Over = FMath::Min(Room[k], Off[k] + Size[k]) - FMath::Max(-Room[k], Off[k] - Size[k]);
                        Share *= FMath::Clamp(Over / (2.0 * Size[k]), 0.0, 1.0);
                        Beyond = FMath::Max(Beyond, FMath::Abs(Off[k]) + Size[k] - (1.0 + JoinBeyond) * Room[k]);
                        const bool bGap = k == Fit.GapAxis;
                        Common *= FMath::Max(FMath::Min(bGap ? Fit.GapTo : Thick[k], Off[k] + ThickSize[k])
                                             - FMath::Max(bGap ? Fit.GapFrom : -Thick[k], Off[k] - ThickSize[k]), 0.0);
                    }
                    if (Out.Looks.With(NC.Looks) > SwallowSpread_C)
                    {
                        if (Share >= 0.5) { return false; }   // it would vanish in the box, and it shows
                        continue;
                    }
                    InGap += Common;
                    if (Share < 0.5) { continue; }
                    if (Beyond > JoinTouch_cm) { return false; }   // four wheels do not make a box that the car's body sticks out of
                    Swallowed.Add(C);
                    Held += NC.Held;
                }
                if (Held < FillNeeded(Room) * Fit.Size || (Fit.GapAxis != INDEX_NONE && InGap < 0.5 * GapSize)) { return false; }

                Out.Held = FMath::Min(Held, Fit.Size);
                Swallowed.Add(A);
                Swallowed.Add(Fit.Other);
                for (const int32 C : Swallowed)
                {
                    FNode& Gone = Nodes[C];
                    Gone.bLive = false;
                    Live[C / 64] &= ~(1ull << (C % 64));
                    Out.Pieces.Append(Gone.Pieces);
                }
                return true;
            }

            TArray<FNode> Nodes;
            static constexpr int32 Slabs = 32;
            FVector From = FVector::ZeroVector, PerCm = FVector::ZeroVector;
            int32 Words = 0;   // the numbers that hold a bit for each box
            TArray<uint64> Live, InSlab[3], Near, Reached;
            TArray<int32> Inside;
        };

        /** Put the sides of a joined box where its pieces are: each side to where a quarter of it (JoinReached) is reached, or one
         *  cornice would pull the whole wall out. And how solid it is: what its pieces cover of each of its sides.
         *  bOutward: outwards too, since what a box swallowed may stick out of it, a wall's last metre for one. */
        void Finish(FJoined& Box, TConstArrayView<FPiece> Pieces, const bool bOutward)
        {
            const FBoxShape Was = Box.Shape;
            FVector Axes[3];
            for (int32 k = 0; k < 3; ++k) { Axes[k] = SideNormal(Was, 2 * k + 1); }
            TArray<FVector> Offs, Halves;   // each piece in the box's frame
            Offs.Reserve(Box.Pieces.Num());
            Halves.Reserve(Box.Pieces.Num());
            FVector Shadows = FVector::ZeroVector;
            for (const int32 i : Box.Pieces)
            {
                const FPiece& Piece = Pieces[i];
                const FVector Areas = SolidAreas(Piece.Shape, Piece.Solid), Off = Piece.Shape.Centre - Was.Centre;
                FVector Half = FVector::ZeroVector;
                for (int32 k = 0; k < 3; ++k)
                {
                    const FVector Axis = SideNormal(Piece.Shape, 2 * k + 1);
                    const FVector Along = FVector(FVector::DotProduct(Axes[0], Axis), FVector::DotProduct(Axes[1], Axis), FVector::DotProduct(Axes[2], Axis)).GetAbs();
                    Half += Along * Piece.Shape.Half[k];
                    Shadows += Along * Areas[k];
                }
                Offs.Add(FVector(FVector::DotProduct(Axes[0], Off), FVector::DotProduct(Axes[1], Off), FVector::DotProduct(Axes[2], Off)));
                Halves.Add(Half);
            }

            FVector Lo = -Was.Half, Hi = Was.Half;
            TArray<TPair<double, double>> Reaches;   // how far out each piece reaches, and how much of the side it covers
            const FVector Thick = ThickHalf(Was.Half);   // thin things count as in the joining: a road beside a kerb keeps its box as wide as both
            auto Outer = [](const TPair<double, double>& A, const TPair<double, double>& B) { return A.Key != B.Key ? A.Key > B.Key : A.Value > B.Value; };
            for (int32 k = 0; k < NumSides; ++k)
            {
                const int32 Axis = k / 2, a = (Axis + 1) % 3, b = (Axis + 2) % 3;
                const double Way = k % 2 == 1 ? 1.0 : -1.0;
                Reaches.Reset();
                for (int32 i = 0; i < Offs.Num(); ++i)
                {
                    const double Reach = Way * Offs[i][Axis] + Halves[i][Axis];
                    const FVector Covers = ThickHalf(Halves[i]);
                    Reaches.Emplace(bOutward ? Reach : FMath::Min(Reach, Was.Half[Axis]), Covers[a] * Covers[b] / (Thick[a] * Thick[b]));
                }
                Reaches.Heapify(Outer);
                double Covered = 0.0;
                while (Reaches.Num() > 0)
                {
                    TPair<double, double> Reach;
                    Reaches.HeapPop(Reach, Outer, EAllowShrinking::No);
                    Covered += Reach.Value;
                    if (Covered < JoinReached) { continue; }
                    (Way > 0.0 ? Hi : Lo)[Axis] = Way * Reach.Key;
                    break;
                }
            }
            const FVector Half = (Hi - Lo) * 0.5;
            if (Half.X >= 1.0 && Half.Y >= 1.0 && Half.Z >= 1.0)
            {
                Box.Shape.Half = Half;
                Box.Shape.Centre = Was.Centre + Was.Turn.RotateVector((Lo + Hi) * 0.5);
            }

            const FVector All = SolidAreas(Box.Shape, FVector3f::OneVector);
            for (int32 k = 0; k < 3; ++k)
            {
                // Pieces side by side cover the sum of what each covers; loose stones that lie on one another cover less.
                const double Sum = Shadows[k] / FMath::Max(All[k], 1.0);
                Box.Solid[k] = static_cast<float>(Box.Pieces.Num() > PileFrom ? 1.0 - FMath::Exp(-Sum) : FMath::Min(Sum, 1.0));
            }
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

        /** The shader's RsThermalLobe: a rough surface's lobe, in a box's axes. */
        struct FLobe
        {
            FVector3f Up, Side;
            /** How far it reaches per cm of the way: up, down, to either side. */
            float High = 0.0f, Low = 0.0f, Wide = 0.0f;
        };

        /** The shader's RsThermalShareOf: how much of a lobe falls into a box's outline. The outline is where three strips meet, one
         *  between the two edges along each of the box's axes; of the lobe each strip takes what the two edges leave, each edge as far
         *  off as it is where the ray passes it. The two narrowest strips give the share. */
        float ShareOf(const FVector3f& From, const FVector3f& Along, const FVector3f& Half, const FLobe& Lobe)
        {
            const float Far = FMath::Max(FVector3f::DotProduct(Along.GetAbs(), Half) - FVector3f::DotProduct(From, Along), 0.0f);   // the way to its far end
            FVector3f Strip;
            for (int32 c = 0; c < 3; ++c)
            {
                const int32 a = (c + 1) % 3, b = (c + 2) % 3;
                const float DA = FMath::Abs(Along[a]), DB = FMath::Abs(Along[b]), Across = FMath::Sqrt(DA * DA + DB * DB);
                if (Across <= 1.0e-4f) { Strip[c] = 1.0f; continue; }   // the ray runs along these edges: the other two hold the outline
                const float WayA = Along[a] >= 0.0f ? 1.0f : -1.0f, WayB = Along[b] >= 0.0f ? 1.0f : -1.0f, SA = From[a] * WayA, SB = From[b] * WayB;
                // How far inside each edge the ray passes, and where along it.
                const float One = ((Half[a] - SA) * DB + (Half[b] + SB) * DA) / Across, Two = ((Half[a] + SA) * DB + (Half[b] - SB) * DA) / Across;
                const float AtOne = FMath::Clamp(((Half[a] - SA) * DA - (Half[b] + SB) * DB) / (Across * Across), 0.0f, Far);
                const float AtTwo = FMath::Clamp(((Half[b] - SB) * DB - (Half[a] + SA) * DA) / (Across * Across), 0.0f, Far);
                // How far the lobe reaches in from the first edge and out over it; for the second the other way round.
                const float U = (Lobe.Up[b] * WayB * DA - Lobe.Up[a] * WayA * DB) / Across, S = (Lobe.Side[b] * WayB * DA - Lobe.Side[a] * WayA * DB) / Across * Lobe.Wide;
                const float High = FMath::Sqrt(U * U * Lobe.High * Lobe.High + S * S), Low = FMath::Sqrt(U * U * Lobe.Low * Lobe.Low + S * S);
                const float In = U >= 0.0f ? High : Low, Out = U >= 0.0f ? Low : High;
                constexpr float Sharp_cm = 0.001f;   // an edge without a lobe
                const float LeftByOne = FMath::Clamp((One + In * AtOne + Sharp_cm) / ((In + Out) * AtOne + 2.0f * Sharp_cm), 0.0f, 1.0f);
                const float LeftByTwo = FMath::Clamp((Two + Out * AtTwo + Sharp_cm) / ((In + Out) * AtTwo + 2.0f * Sharp_cm), 0.0f, 1.0f);
                Strip[c] = FMath::Max(LeftByOne + LeftByTwo - 1.0f, 0.0f);
            }
            return FMath::Min3(Strip.X * Strip.Y, Strip.Y * Strip.Z, Strip.Z * Strip.X);
        }
    }

    FVector HalfIn(const FQuat& Frame, const FQuat& Turn, const FVector& Half)
    {
        const FVector X = Frame.UnrotateVector(Turn.RotateVector(FVector(Half.X, 0.0, 0.0))),
                      Y = Frame.UnrotateVector(Turn.RotateVector(FVector(0.0, Half.Y, 0.0))),
                      Z = Frame.UnrotateVector(Turn.RotateVector(FVector(0.0, 0.0, Half.Z)));
        return X.GetAbs() + Y.GetAbs() + Z.GetAbs();
    }

    TArray<int32> JoinOrder(TConstArrayView<FPiece> Pieces)
    {
        TArray<int32> Order;
        Order.Reserve(Pieces.Num());
        for (int32 i = 0; i < Pieces.Num(); ++i) { Order.Add(i); }
        Order.Sort([&Pieces](const int32 A, const int32 B)
        {
            const FBoxShape& SA = Pieces[A].Shape;
            const FBoxShape& SB = Pieces[B].Shape;
            const double VA = Volume(SA.Half), VB = Volume(SB.Half);
            if (VA != VB) { return VA < VB; }
            if (SA.Centre.X != SB.Centre.X) { return SA.Centre.X < SB.Centre.X; }
            if (SA.Centre.Y != SB.Centre.Y) { return SA.Centre.Y < SB.Centre.Y; }
            if (SA.Centre.Z != SB.Centre.Z) { return SA.Centre.Z < SB.Centre.Z; }
            return Pieces[A].Id < Pieces[B].Id;
        });
        return Order;
    }

    TArray<FJoined> Join(TConstArrayView<FPiece> Pieces)
    {
        FJoining Joining(Pieces, JoinOrder(Pieces));
        Joining.Run(false);   // what touches; then, among the few that are left, across the windows too
        Joining.Run(true);
        TArray<FJoined> Out = Joining.Take();
        TArray<FVector> Centres;
        for (const FJoined& Box : Out) { Centres.Add(Box.Shape.Centre); }
        auto Holds = [](const FBoxShape& Shape, const FVector& At)
        {
            const FVector Off = Shape.Turn.UnrotateVector(At - Shape.Centre).GetAbs();
            return Off.X <= Shape.Half.X && Off.Y <= Shape.Half.Y && Off.Z <= Shape.Half.Z;
        };
        for (FJoined& Box : Out)
        {
            Box.Id = Pieces[Box.Pieces[0]].Id;
            for (const int32 i : Box.Pieces) { Box.Id = FMath::Min(Box.Id, Pieces[i].Id); }
            Box.Solid = Pieces[Box.Pieces[0]].Solid;
            if (Box.Pieces.Num() == 1) { continue; }
            const FJoined Was = Box;
            Finish(Box, Pieces, true);
            // Not over a thing that was left out of it, a hot plate in the wall for one: that would vanish in it after all.
            if (Centres.ContainsByPredicate([&](const FVector& At) { return Holds(Box.Shape, At) && !Holds(Was.Shape, At); }))
            {
                Box = Was;
                Finish(Box, Pieces, false);
            }
        }
        return Out;
    }

    bool IsFlat(const FBoxShape& Shape)
    {
        const FVector Size = 2.0 * HalfIn(FQuat::Identity, Shape.Turn, Shape.Half);
        return Size.Z <= 5.0 || (Size.Z <= 200.0 && Size.Z <= 0.08 * FMath::Sqrt(Size.X * Size.Y));
    }

    bool TopUnder(const FBoxShape& Shape, const FVector& From, double& OutTop)
    {
        const FVector O = Shape.Turn.UnrotateVector(From - Shape.Centre), D = Shape.Turn.UnrotateVector(FVector::DownVector);
        double In = -MAX_dbl, Out = MAX_dbl;
        for (int32 k = 0; k < 3; ++k)
        {
            if (FMath::Abs(D[k]) < 1.0e-9)
            {
                if (FMath::Abs(O[k]) > Shape.Half[k]) { return false; }
                continue;
            }
            const double A = (-Shape.Half[k] - O[k]) / D[k], B = (Shape.Half[k] - O[k]) / D[k];
            In = FMath::Max(In, FMath::Min(A, B));
            Out = FMath::Min(Out, FMath::Max(A, B));
        }
        if (In >= Out || In <= 0.0) { return false; }
        OutTop = From.Z - In;
        return true;
    }

    bool IsOpenUnder(const FBoxShape& Flat, TFunctionRef<bool(const FVector& From, double& OutTop)> Below)
    {
        // The axis it is thin along, the way it points down; nine points of the side it turns down.
        int32 Thin = 0;
        for (int32 k = 1; k < 3; ++k) { if (FMath::Abs(SideNormal(Flat, 2 * k + 1).Z) > FMath::Abs(SideNormal(Flat, 2 * Thin + 1).Z)) { Thin = k; } }
        const double Down = SideNormal(Flat, 2 * Thin + 1).Z > 0.0 ? -1.0 : 1.0;
        constexpr int32 PerSide = 3;
        int32 Open = 0;
        for (int32 i = 0; i < PerSide * PerSide; ++i)
        {
            FVector At = FVector::ZeroVector;
            At[Thin] = Down * Flat.Half[Thin];
            At[(Thin + 1) % 3] = 0.6 * (i % PerSide - 1) * Flat.Half[(Thin + 1) % 3];
            At[(Thin + 2) % 3] = 0.6 * (i / PerSide - 1) * Flat.Half[(Thin + 2) % 3];
            const FVector From = Flat.Centre + Flat.Turn.RotateVector(At);
            double Top = 0.0;
            if (Below(From, Top) && From.Z - Top > OpenGap_cm) { ++Open; }
        }
        return 3 * Open >= PerSide * PerSide;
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

    namespace
    {
        /** Which of two offers a full list lets go first; as a heap's order, the one it lets go first on top. */
        template <typename TOffer> bool GoesFirst(const TOffer& A, const TOffer& B) { return A.Fills != B.Fills ? A.Fills < B.Fills : A.Id > B.Id; }

        /** How far a box has faded in that counts for so much, when one that counts for Out is left out: 0 to 1. With Out at 0 it is there
         *  in full if it counts at all. */
        double FadeIn(const double Counts, const double Out)
        {
            return FMath::Clamp((Counts - Out) / FMath::Max((FadeOver - 1.0) * Out, 1.0e-12), 0.0, 1.0);
        }

        /** A box as the camera sees it: cm, counted from the camera. */
        struct FSeen
        {
            FVector3f To, Toward;             // to its middle, and the way there
            FVector3f Axes[3], From, Half;    // its axes; the camera from its middle, along them; its half sizes
            float Dist = 0.0f, Near = 0.0f;   // to its middle, to its nearest point
            float Hides = 1.0f;               // how far it hides what is behind it, 0 to 1
            float Radius = 0.0f, Sine = 0.0f;   // of the ball round it, and of half the angle that fills; 1 inside it

            FSeen(const FBoxShape& Shape, const FVector& Camera) : To(Shape.Centre - Camera), Half(Shape.Half)
            {
                Dist = To.Size();
                Toward = To / FMath::Max(Dist, 1.0e-3f);
                for (int32 k = 0; k < 3; ++k)
                {
                    Axes[k] = FVector3f(SideNormal(Shape, 2 * k + 1));
                    From[k] = -FVector3f::DotProduct(To, Axes[k]);
                }
                Near = (From.GetAbs() - Half).ComponentMax(FVector3f::ZeroVector).Size();
                Radius = Half.Size();
                Sine = Dist > Radius ? Radius / Dist : 1.0f;
            }
        };

        /**
         * How much of a round soft spot a box's outline covers, seen along a line. The outline is where three strips meet, as in ShareOf,
         * but the soft edge is as wide everywhere: with one that grows along the way, what is covered jumps where the line turns
         * from one side of an edge to the other.
         * @param From   Where the line begins, from the box's middle along its axes, cm.
         * @param Along  Its direction along them, a unit vector.
         * @param Half   The box's half sizes, cm.
         * @param Wide   The spot's radius, cm, more than 0.
         */
        float Covers(const FVector3f& From, const FVector3f& Along, const FVector3f& Half, const float Wide)
        {
            FVector3f Strip;
            for (int32 c = 0; c < 3; ++c)
            {
                const int32 a = (c + 1) % 3, b = (c + 2) % 3;
                const float Across = FMath::Sqrt(Along[a] * Along[a] + Along[b] * Along[b]);
                if (Across <= 1.0e-4f) { Strip[c] = 1.0f; continue; }   // the line runs along these edges: the other two hold the outline
                const float Off = (From[a] * Along[b] - From[b] * Along[a]) / Across, Reach = (Half[a] * FMath::Abs(Along[b]) + Half[b] * FMath::Abs(Along[a])) / Across;
                const float LeftByOne = FMath::Clamp(0.5f + 0.5f * (Reach - Off) / Wide, 0.0f, 1.0f), LeftByTwo = FMath::Clamp(0.5f + 0.5f * (Reach + Off) / Wide, 0.0f, 1.0f);
                Strip[c] = FMath::Max(LeftByOne + LeftByTwo - 1.0f, 0.0f);
            }
            return FMath::Min3(Strip.X * Strip.Y, Strip.Y * Strip.Z, Strip.Z * Strip.X);
        }

        /**
         * How much of a box shows past the others, seen from the camera. Measured at points of its own sides, each with a soft edge
         * somewhat wider than the piece of the side it stands for: so it does not jump as the camera moves, for a small box as for a large one.
         * @param Box     Its place in Seen.
         * @param Hiders  The places of those that hide what is behind them.
         * @return Of what its sides fill of the view, the share that nothing nearer covers.
         */
        float ShareThatShows(const int32 Box, TConstArrayView<FSeen> Seen, TConstArrayView<int32> Hiders)
        {
            constexpr int32 PerEdge = 2;   // points along either edge of a side
            constexpr float EdgeReach = 2.5f, LeastReach = 0.002f, MostReach = 0.5f;   // the soft edge, in radii of a disc that fills as much as the piece
            constexpr float InOver = 0.03f, InOver_cm = 5.0f;   // a box that comes nearer than a point covers it bit by bit over this share of the way, and this
            struct FPoint
            {
                FVector3f Toward;
                float Dist = 0.0f, Sr = 0.0f, Reach = 0.0f;
            };
            TArray<FPoint, TInlineAllocator<3 * PerEdge * PerEdge>> Points;
            const FSeen& Own = Seen[Box];
            float Farthest = 0.0f, Widest = 0.0f;
            for (int32 k = 0; k < 3; ++k)
            {
                const float Before = FMath::Abs(Own.From[k]) - Own.Half[k];   // the camera from the side's plane
                if (Before <= 0.0f) { continue; }
                const int32 a = (k + 1) % 3, b = (k + 2) % 3;
                const FVector3f Middle = Own.To + Own.Axes[k] * (Own.From[k] >= 0.0f ? Own.Half[k] : -Own.Half[k]);
                const float Piece = 4.0f * Own.Half[a] * Own.Half[b] / (PerEdge * PerEdge);
                for (int32 i = 0; i < PerEdge * PerEdge; ++i)
                {
                    const float A = (2 * (i % PerEdge) + 1.0f) / PerEdge - 1.0f, B = (2 * (i / PerEdge) + 1.0f) / PerEdge - 1.0f;
                    const FVector3f At = Middle + Own.Axes[a] * (A * Own.Half[a]) + Own.Axes[b] * (B * Own.Half[b]);
                    FPoint& Point = Points.AddDefaulted_GetRef();
                    Point.Dist = At.Size();
                    Point.Toward = At / Point.Dist;
                    Point.Sr = Piece * Before / (Point.Dist * Point.Dist * Point.Dist);   // 0 for a side seen edge on
                    Point.Reach = FMath::Clamp(EdgeReach * FMath::Sqrt(Point.Sr / UE_PI), LeastReach, MostReach);
                    Farthest = FMath::Max(Farthest, Point.Dist);
                    Widest = FMath::Max(Widest, Point.Reach);
                }
            }

            // The hiders that may cover some of it: not those that begin behind it, nor those whose ball, wider by the widest soft edge,
            // lies beside its own. That is an angle between the two middles of more than both balls' together; compared by cosines, squared.
            constexpr float Corner = 1.7321f;   // a soft edge brings a box's corner this much nearer than its sides
            TArray<const FSeen*, TInlineAllocator<MaxCandidates>> Near;
            for (const int32 h : Hiders)
            {
                const FSeen& Hider = Seen[h];
                if (h == Box || Hider.Near - Corner * Widest * Hider.Dist >= Farthest) { continue; }
                const float Sine = Hider.Sine * (1.0f + Widest) + Widest, Over = FVector3f::DotProduct(Hider.Toward, Own.Toward) + Own.Sine * Sine;
                if (Own.Sine < 1.0f && Sine < 1.0f && Over * FMath::Abs(Over) < (1.0f - Own.Sine * Own.Sine) * (1.0f - Sine * Sine)) { continue; }
                Near.Add(&Hider);
            }

            float All = 0.0f, Free = 0.0f;
            for (const FPoint& Point : Points)
            {
                float Covered = 0.0f;
                for (const FSeen* const One : Near)
                {
                    const FSeen& Hider = *One;
                    const float Along = FVector3f::DotProduct(Hider.To, Point.Toward);
                    constexpr float LeastWide_cm = 0.001f;
                    const float Wide = Point.Reach * FMath::Clamp(Along, Hider.Near, FMath::Max(Point.Dist, Hider.Near)) + LeastWide_cm;   // of the soft edge, at its middle
                    if (Along < -Hider.Radius || Hider.Dist * Hider.Dist - Along * Along > FMath::Square(Hider.Radius + Point.Reach * FMath::Max(Along + Hider.Radius, 0.0f))) { continue; }
                    const FVector3f Way(FVector3f::DotProduct(Point.Toward, Hider.Axes[0]), FVector3f::DotProduct(Point.Toward, Hider.Axes[1]), FVector3f::DotProduct(Point.Toward, Hider.Axes[2]));
                    // Where it enters and leaves the box, made as much larger as its soft edge is wide there.
                    float In = 0.0f, Out = MAX_flt;
                    for (int32 k = 0; k < 3; ++k)
                    {
                        const float PerCm = 1.0f / FMath::Max(FMath::Abs(Way[k]), 1.0e-9f), Middle = (Way[k] < 0.0f ? Hider.From[k] : -Hider.From[k]) * PerCm, Reach = (Hider.Half[k] + Wide) * PerCm;
                        In = FMath::Max(In, Middle - Reach);
                        Out = FMath::Min(Out, Middle + Reach);
                    }
                    if (In >= Out) { continue; }
                    const float Nearer = FMath::Min((Point.Dist - In) / (InOver * Point.Dist + InOver_cm), 1.0f);
                    if (Nearer <= 0.0f) { continue; }
                    // A box right beside the camera is left behind bit by bit too: Covers asks along the line both ways.
                    const float Ahead = FMath::Min(Out / (2.0f * Wide), 1.0f);
                    Covered += Hider.Hides * Ahead * Nearer * Covers(Hider.From, Way, Hider.Half, Wide);
                    if (Covered >= 1.0f) { break; }
                }
                All += Point.Sr;
                Free += Point.Sr * FMath::Max(1.0f - Covered, 0.0f);
            }
            return All > 0.0f ? Free / All : 1.0f;   // none: the camera is on the box, to a rounding
        }
    }

    void FChooser::Offer(const FBoxShape& Shape, const FVector3f& Solid, const uint64 Id, const int64 Tag)
    {
        const FVector To = Shape.Turn.UnrotateVector(Camera - Shape.Centre).GetAbs();
        if (To.X <= Shape.Half.X && To.Y <= Shape.Half.Y && To.Z <= Shape.Half.Z) { ++NumAround; return; }
        const float Mean = MeanSolid(Shape, Solid);
        const FOffer One{ Fills_sr(Shape, Camera) * Mean, Id, Tag, Shapes.Num(), Mean > 0.5f };
        auto First = [](const FOffer& A, const FOffer& B) { return GoesFirst(A, B); };
        if (Best.Num() == MaxCandidates)
        {
            ++NumTooMany;
            if (GoesFirst(One, Best[0])) { return; }
            Best.HeapPopDiscard(First, EAllowShrinking::No);
        }
        Best.HeapPush(One, First);
        Shapes.Add(Shape);
    }

    void FChooser::MeasureWhatShows(const double Cut)
    {
        // In the order of Best, which is by what they fill: the covers of a point add up in one order, whatever order was offered.
        TArray<FSeen> Seen;
        TArray<int32> Hiders;
        Seen.Reserve(Best.Num());
        for (int32 i = 0; i < Best.Num(); ++i)
        {
            Seen.Emplace(Shapes[Best[i].Shape], Camera);
            // One near the cut hides as little as it counts: or all behind it would jump when it comes into Best or drops out.
            Seen.Last().Hides = static_cast<float>(FadeIn(Best[i].Fills, Cut));
            if (Best[i].bHides && Seen.Last().Hides > 0.0f) { Hiders.Add(i); }
        }
        // In steps of a fixed length: how far this looks must not depend on the number of threads. The first step is mostly the last.
        constexpr int32 FirstStep = 128, NextStep = 32;
        constexpr double Least = 0.02;   // a hidden one still comes before nothing
        int32 Num = 0;
        for (bool bDone = false; !bDone;)
        {
            const int32 From = Num;
            Num = FMath::Min(From + (From == 0 ? FirstStep : NextStep), Best.Num());
            ParallelFor(TEXT("RsMirrorShows"), Num - From, 4, [&](const int32 i)
            {
                double& Fills = Best[From + i].Fills;
                Fills *= FadeIn(Fills, Cut) * FMath::Max(static_cast<double>(ShareThatShows(From + i, Seen, Hiders)), Least);
            });
            // None of the rest fills more than the next of them would in full view.
            int32 NumAbove = 0;
            for (int32 i = 0; Num < Best.Num() && i < Num; ++i) { NumAbove += Best[i].Fills >= Best[Num].Fills; }
            bDone = Num == Best.Num() || NumAbove > MaxBoxes;
        }
        Best.SetNum(Num);
    }

    TArray<FChooser::FTaken> FChooser::Take()
    {
        auto First = [](const FOffer& A, const FOffer& B) { return GoesFirst(B, A); };
        Best.Sort(First);
        const bool bAll = Best.Num() <= MaxBoxes;
        if (!bAll)
        {
            const double Cut = NumTooMany > 0 ? Best.Last().Fills : 0.0;   // what the last that is looked at more closely fills, when some are not
            NumTooMany += Best.Num() - MaxBoxes;
            MeasureWhatShows(Cut);
            Best.Sort(First);
        }
        TArray<FTaken> Out;
        for (int32 i = 0; i < FMath::Min(Best.Num(), MaxBoxes); ++i)
        {
            Out.Add(FTaken{ Best[i].Tag, bAll ? 1.0f : static_cast<float>(FadeIn(Best[i].Fills, Best[MaxBoxes].Fills)) });
        }
        Best.Reset();
        Shapes.Reset();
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

    float SunPast(TConstArrayView<FListed> Boxes, const int32 Own, const FVector& From, const FVector& Toward)
    {
        float Left = 1.0f;
        for (int32 i = 0; i < Boxes.Num() && Left > 0.01f; ++i)
        {
            if (i == Own) { continue; }
            const FBoxShape& Shape = Boxes[i].Shape;
            const FVector Off = Shape.Centre - From;
            const double Along = FVector::DotProduct(Off, Toward), Radius2 = Shape.Half.SizeSquared();
            if (Off.SizeSquared() - Along * Along > Radius2 || (Along < 0.0 && Along * Along > Radius2)) { continue; }
            const FVector O = Shape.Turn.UnrotateVector(-Off) / Shape.Half, D = Shape.Turn.UnrotateVector(Toward) / Shape.Half;
            float In = 0.0f, Out = 0.0f;
            int32 Side = 0;
            if (Meets(FVector3f(O), FVector3f(D), In, Out, Side)) { Left *= 1.0f - Boxes[i].Solid[Side / 2]; }
        }
        return Left;
    }

    FWarmEnd WarmEnd(const float Cold, const float Warm, const float Hottest, const float PerC)
    {
        // Rounding moves a place by half a step at most.
        const float Fine = Cold + 2.0f * PlaceSteps * MostRounding_C * PerC;
        if (Hottest <= FMath::Max(Fine, Warm)) { return { FMath::Max(Warm, Hottest), 1.0f }; }
        const float Bend = Cold + FineShare * (Fine - Cold);
        const float End = FMath::Max(Warm, FMath::Min(Hottest, Bend + 2.0f * (1.0f - FineShare) * PlaceSteps * MostRoundingHot_C * PerC));
        return { End, (Bend - Cold) / (End - Cold) };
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

    float WetEmissivityOf(const Branch::FLine& Values)
    {
        const float Dry = FMath::Clamp(Values.V[0], 0.0f, 1.0f), Mark = Values.V[Branch::LineWetFloat];
        return Mark > 0.0f ? FMath::Lerp(Dry, Wet::WaterEmissivity, Mark - 1.0f) : Dry;   // ThermalSide.ush, RsThermalSurfaceAt: Film
    }

    FReach ReachOf(const Branch::FLine& Values, const float SunVisibility)
    {
        // The positions are SurfaceScalarNames' and ThermalBranchTable.h's. The terms are ThermalSide.ush's, RsThermalSurfaceAt.
        using namespace Branch;
        const float* const V = Values.V;
        // The sun pattern of a unit of absorptivity: nothing of the sun, and all of it.
        float Shaded = -V[5] * SunVisibility * V[7], Lit = V[5] * SunVisibility * (1.0f - V[7]);
        if (V[LineMemoryFloat] > 0.5f)
        {
            Shaded = -V[LineMemoryMeanFloat];
            Lit = Shaded + V[LineMemoryTailFloat];
            for (int32 k = 0; k < MaxSuns; ++k) { Lit += V[(SunGainTexel + k / 3) * 4 + 1 + k % 3]; }
        }
        const float* const Detail = V + AbsorptionDetailTexel * 4;   // slope, strength, limit
        const float MostSun = FMath::Max(FMath::Abs(Shaded), FMath::Abs(Lit));
        // One surface's range: its level, its gain for the sun, how much a colour may move it; then what stands in for all that.
        auto Range = [&](const float Level_C, const float Gain, const float Colour_C)
        {
            auto At = [&](const float Pattern, const float Texture_C) { return FMath::Lerp(FMath::Lerp(Level_C + V[1] * Gain * Pattern, V[2], V[3]), Texture_C, V[12]); };
            return FReach{ FMath::Min(At(Shaded, V[15] + FMath::Min(V[13], V[14])), At(Lit, V[15] + FMath::Min(V[13], V[14]))) - Colour_C,
                           FMath::Max(At(Shaded, V[15] + FMath::Max(V[13], V[14])), At(Lit, V[15] + FMath::Max(V[13], V[14]))) + Colour_C };
        };
        const bool bDetail = Detail[1] > 0.0f;
        FReach Out = Range(V[4], 1.0f, bDetail ? Detail[2] * (FMath::Abs(Detail[0]) + MostSun) : 0.0f);
        if (V[LineWetFloat] > 0.0f)
        {
            const float* const Wet = V + WetTexel * 4 + 1;   // less than dry, gain, slope
            const FReach Under = Range(V[4] + Wet[0], Wet[1], bDetail ? Detail[2] * (FMath::Abs(Wet[2]) + MostSun * V[LineWetColourFloat]) : 0.0f);
            Out = { FMath::Min(Out.Coldest_C, Under.Coldest_C), FMath::Max(Out.Hottest_C, Under.Hottest_C) };
        }
        const float Noise_C = V[9] > 0.0f ? FMath::Max(V[10], 0.0f) : 0.0f;
        Out.Coldest_C -= Noise_C;
        Out.Hottest_C += Noise_C;

        // The heat sources, each as near as the pixel's sum lets it come.
        constexpr float Zero_K = 273.15f, StefanBoltzmann = 5.670374419e-8f;
        float Warms_C = 0.0f, Cools_C = 0.0f, Warmest_C = Out.Hottest_C, Coolest_C = Out.Coldest_C;
        const int32 Sources = FMath::Min(static_cast<int32>(V[16]), HeatSourceSlots);
        for (int32 i = 0; i < Sources; ++i)
        {
            const float T_K = V[(ScalarTexels + i) * 4 + 3], Seen = V[(ScalarTexels + HeatSourceSlots + i) * 4];
            if (T_K < 1.0f) { continue; }
            const float PerK4 = V[0] * StefanBoltzmann * V[17] * V[11] * Seen / FMath::Max(V[18] * V[18], 1.0e-6f);
            Warms_C += PerK4 * FMath::Max(FMath::Pow(T_K, 4.0f) - FMath::Pow(Out.Coldest_C + Zero_K, 4.0f), 0.0f);
            Cools_C += PerK4 * FMath::Max(FMath::Pow(Out.Hottest_C + Zero_K, 4.0f) - FMath::Pow(T_K, 4.0f), 0.0f);
            Warmest_C = FMath::Max(Warmest_C, T_K - Zero_K);
            Coolest_C = FMath::Min(Coolest_C, T_K - Zero_K);
        }
        Out.Hottest_C = FMath::Min(Out.Hottest_C + Warms_C, Warmest_C) - V[19];
        Out.Coldest_C = FMath::Max(Out.Coldest_C - Cools_C, Coolest_C) - V[19];
        return Out;
    }

    FHandedOver ReadHandedOver(const FVector3f& Pixel, const float Strength, const float CosToView)
    {
        FHandedOver Out;
        const bool bMirrors = Pixel.Z >= 3.5f, bBelowZero = bMirrors ? Pixel.Z >= 8.0f : Pixel.Z >= 2.0f;
        Out.T_C = bBelowZero ? -Pixel.Y : Pixel.Y;
        Out.Reflected = 1.0f - Pixel.X;
        if (!bMirrors) { return Out; }
        Out.Roughness = bBelowZero ? (Pixel.Z - 8.0f) / 8.0f : (Pixel.Z - 4.0f) / 4.0f;
        const float Gloss = Strength * FMath::Square(1.0f - Out.Roughness);
        const float Rise = Gloss * FMath::Pow(1.0f - FMath::Clamp(FMath::Abs(CosToView), 0.0f, 1.0f), 5.0f);
        const float Own = FMath::Clamp((Out.Reflected - Rise) / FMath::Max(1.0f - Rise, 0.000001f), 0.0f, Out.Reflected);
        Out.Mirrored = FMath::Clamp(1.0f - Own * (1.0f - Gloss) / FMath::Max(Out.Reflected, 0.000001f), 0.0f, 1.0f);
        return Out;
    }

    TArray<TPair<int32, int32>> CloseSeams(TArrayView<FListed> Boxes, TFunctionRef<bool(int32 A, int32 B)> Alike)
    {
        TArray<TPair<int32, int32>> Reaches;
        // How far a side may stand out of the other box and still be taken as lying in it: a plate a little thicker than the next.
        constexpr double Flush_cm = 5.0;
        TArray<FBoxShape, TInlineAllocator<MaxBoxes>> Was;
        for (const FListed& Box : Boxes) { Was.Add(Box.Shape); }
        /** Another box as one box lies in it: that one's middle and its axes, in the other's frame. */
        struct FOther
        {
            int32 Box = 0;
            FVector Middle, Axis[3];
        };
        TArray<FOther, TInlineAllocator<MaxBoxes>> Near;
        for (int32 a = 0; a < Was.Num(); ++a)
        {
            const FBoxShape& A = Was[a];
            Near.Reset();
            for (int32 b = 0; b < Was.Num(); ++b)
            {
                const FBoxShape& B = Was[b];
                if (b == a || FVector::DistSquared(A.Centre, B.Centre) > FMath::Square(A.Half.Size() + B.Half.Size() + Flush_cm) || !Alike(a, b)) { continue; }
                FOther Other;
                Other.Box = b;
                Other.Middle = B.Turn.UnrotateVector(A.Centre - B.Centre);
                if ((Other.Middle.GetAbs() - B.Half).GetMax() <= Flush_cm) { continue; }   // one it stands in is none it ends at
                for (int32 k = 0; k < 3; ++k) { Other.Axis[k] = B.Turn.UnrotateVector(SideNormal(A, 2 * k + 1)); }
                Near.Add(Other);
            }
            if (Near.Num() == 0) { continue; }
            for (int32 Side = 0; Side < NumSides; ++Side)
            {
                const int32 Axis = Side / 2;
                const double Way = Side % 2 == 1 ? 1.0 : -1.0;
                double Best = 0.0;
                int32 Into = INDEX_NONE;
                for (const FOther& Other : Near)
                {
                    // What does not take the short piece takes no longer one.
                    for (double Lap = SeamLap_cm / 8.0; Lap <= SeamLap_cm; Lap *= 2.0)
                    {
                        FVector Half = A.Half;
                        Half[Axis] = 0.5 * Lap;
                        const FVector Middle = Other.Middle + Other.Axis[Axis] * (Way * (A.Half[Axis] + 0.5 * Lap));
                        const FVector Reach = Other.Axis[0].GetAbs() * Half.X + Other.Axis[1].GetAbs() * Half.Y + Other.Axis[2].GetAbs() * Half.Z;
                        if ((Middle.GetAbs() + Reach - Was[Other.Box].Half).GetMax() > Flush_cm) { break; }
                        if (Lap > Best) { Best = Lap; Into = Other.Box; }
                    }
                }
                if (Into == INDEX_NONE) { continue; }
                Reaches.Emplace(a, Into);
                FBoxShape& Shape = Boxes[a].Shape;
                Shape.Centre += SideNormal(A, Side) * (0.5 * Best);
                Shape.Half[Axis] += 0.5 * Best;
            }
        }
        return Reaches;
    }

    TArray<FInset> InsetsOn(const FBoxShape& Box, const int32 Side, TConstArrayView<FBoxShape> Pieces, TFunctionRef<bool(int32 Piece)> Wanted)
    {
        const int32 Axis = Side / 2, a = (Axis + 1) % 3, b = (Axis + 2) % 3;
        const double Way = Side % 2 == 1 ? 1.0 : -1.0;
        TArray<FVector> Middles, Halves;   // of every piece, in the box's frame
        Middles.Reserve(Pieces.Num());
        Halves.Reserve(Pieces.Num());
        for (const FBoxShape& Piece : Pieces)
        {
            Middles.Add(Box.Turn.UnrotateVector(Piece.Centre - Box.Centre));
            Halves.Add(HalfIn(Box.Turn, Piece.Turn, Piece.Half));
        }
        auto Reach = [&](const int32 i) { return Way * Middles[i][Axis] + Halves[i][Axis]; };
        TArray<FInset> Out;
        for (int32 i = 0; i < Pieces.Num(); ++i)
        {
            const double Area = Halves[i][a] * Halves[i][b];
            if (4.0 * Area < InsetSize_cm * InsetSize_cm || 2.0 * FMath::Max(Halves[i][a], Halves[i][b]) < InsetSize_cm
                || Reach(i) < Box.Half[Axis] - SpotReach_cm || !Wanted(i)) { continue; }
            FInset& One = Out.AddDefaulted_GetRef();
            One.Piece = i;
            One.Middle = Middles[i];
            One.Middle[Axis] = Way * Box.Half[Axis];
            One.Half = Halves[i];
            One.Half[Axis] = 1.0;
            One.Area = Area;
        }
        Out.Sort([&Pieces](const FInset& A, const FInset& B)
        {
            if (A.Area != B.Area) { return A.Area > B.Area; }
            const double ZA = Pieces[A.Piece].Centre.Z, ZB = Pieces[B.Piece].Centre.Z;
            return ZA != ZB ? ZA < ZB : A.Piece < B.Piece;
        });
        int32 Num = 0;
        for (int32 o = 0; o < Out.Num(); ++o)
        {
            const int32 i = Out[o].Piece;
            bool bHidden = false;
            for (int32 j = 0; !bHidden && j < Pieces.Num(); ++j)
            {
                bHidden = Reach(j) > Reach(i) + 1.0 && FMath::Abs(Middles[j][a] - Middles[i][a]) < Halves[j][a] && FMath::Abs(Middles[j][b] - Middles[i][b]) < Halves[j][b];
            }
            if (!bHidden) { Out[Num++] = Out[o]; }
        }
        Out.SetNum(Num);
        return Out;
    }

    void SortBySize(TArray<FListed>& Boxes)
    {
        Boxes.Sort([](const FListed& A, const FListed& B)
        {
            const double VA = Volume(A.Shape.Half), VB = Volume(B.Shape.Half);
            if (VA != VB) { return VA < VB; }
            const FVector& CA = A.Shape.Centre;
            const FVector& CB = B.Shape.Centre;
            return CA.X != CB.X ? CA.X < CB.X : CA.Y != CB.Y ? CA.Y < CB.Y : CA.Z < CB.Z;
        });
    }

    TArray<Branch::FLine> PackBoxes(TConstArrayView<FListed> Boxes, const FVector& Origin, const float Cold, const float Warm)
    {
        check(Boxes.Num() <= MaxBoxes);
        int32 NumSpots = 0;
        for (const FListed& Listed : Boxes) { NumSpots += Listed.Spots.Num(); }
        check(NumSpots <= MaxListSpots);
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
        // The nearest group first: what stands behind a wall that was met is not looked at.
        auto Nearest = [&](const TArrayView<int32>& Group)
        {
            double Best = MAX_dbl;
            for (const int32 i : Group) { Best = FMath::Min(Best, FVector::Dist(Boxes[i].Shape.Centre, Origin) - Boxes[i].Shape.Half.Size()); }
            return Best;
        };
        Groups.StableSort([&](const TArrayView<int32>& A, const TArrayView<int32>& B) { return Nearest(A) < Nearest(B); });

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
                Put(Line, First + 3, FVector(Listed.Row, SpotBase * Spot + Listed.Spots.Num(), i), Listed.Solid.X);
                Put(Line, First + 4, FVector(P[0], P[1], P[2]), P[3]);
                Put(Line, First + 5, FVector(P[4], P[5], Listed.Solid.Y), Listed.Solid.Z);
                for (const FListedSpot& S : Listed.Spots)
                {
                    const int32 At = Spot % SpotsPerLine * SpotTexels, SpotLine = FirstSpotLine + Spot / SpotsPerLine;
                    const float Place = PlaceOf(S.Radiance);
                    Least = FMath::Min(Least, Place);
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

    float Neighbours(TConstArrayView<Branch::FLine> Lines, const FVector& At, const FVector& Toward, const FVector& Normal, const int32 Row,
                     const float Roughness, const float Beyond)
    {
        const FVector4f Head = Texel(Lines, 0, 0);
        const FVector3f P = FVector3f(At) - FVector3f(Head.Y, Head.Z, Head.W), M(Toward), N(Normal);
        const float Rise = FMath::Max(FVector3f::DotProduct(N, M), 0.01f);
        FVector3f Side = FVector3f::CrossProduct(N, M);
        if (Side.Size() <= 1.0e-4f) { Side = FVector3f::CrossProduct(FMath::Abs(M.Z) < 0.7f ? FVector3f::UpVector : FVector3f::ForwardVector, M); }   // straight out the lobe is round
        Side /= Side.Size();
        const FVector3f Up = FVector3f::CrossProduct(M, Side);
        FLobe Lobe;
        Lobe.High = LobeReach * Roughness * Roughness;
        Lobe.Low = FMath::Min(Lobe.High, Rise);
        Lobe.Wide = Lobe.High * Rise;

        // The ray and the lobe in a box: from where and along what in its own measure, and in cm along its axes.
        FVector3f From, Along, Half, FromCm, AlongCm;
        auto Turned = [&](const int32 Box)
        {
            for (int32 k = 0; k < 3; ++k)
            {
                const FVector4f R = Texel(Lines, FirstBoxLine + Box / BoxesPerLine, Box % BoxesPerLine * BoxTexels + k);
                const FVector3f Axis(R.X, R.Y, R.Z);
                Half[k] = 1.0f / Axis.Size();
                From[k] = FVector3f::DotProduct(Axis, P) + R.W;
                Along[k] = FVector3f::DotProduct(Axis, M);
                FromCm[k] = From[k] * Half[k];
                AlongCm[k] = Along[k] * Half[k];
                Lobe.Up[k] = FVector3f::DotProduct(Axis, Up) * Half[k];
                Lobe.Side[k] = FVector3f::DotProduct(Axis, Side) * Half[k];
            }
        };
        // A box as large as the lobe can still touch. By the way to its middle: by the way to its far end a long street would be met
        // from inside, on a side the ray never passes.
        auto Widened = [&Lobe](const FVector3f& InFrom, const FVector3f& InAlong, const FVector3f& InHalf)
        {
            return InHalf + FVector3f::OneVector * (Lobe.High * FMath::Max(-FVector3f::DotProduct(InFrom, InAlong), 0.0f));
        };

        float Ways[MaxMet] = {}, Shares[MaxMet] = {};   // no share: no box
        int32 Boxes[MaxMet] = {}, Sides[MaxMet] = {};
        float Wall = 1.0e9f;   // the way to the nearest box that takes the ray whole
        for (int32 g = 0; g < static_cast<int32>(Head.X); ++g)
        {
            const FVector4f Ball = Texel(Lines, 0, GroupTexel + 2 * g);
            const FVector3f Off = FVector3f(Ball.X, Ball.Y, Ball.Z) - P;
            const float Way = FVector3f::DotProduct(Off, M), Radius = Ball.W + Lobe.High * FMath::Max(Way + Ball.W, 0.0f);
            if (Off.SizeSquared() - Way * Way > Radius * Radius || Way < -Ball.W || Way - Radius > Wall) { continue; }
            const FVector4f Which = Texel(Lines, 0, GroupTexel + 2 * g + 1);
            for (int32 Box = static_cast<int32>(Which.X); Box < static_cast<int32>(Which.X + Which.Y); ++Box)
            {
                Turned(Box);
                float In = 0.0f, Out = 0.0f;
                int32 Met = 0;
                if (!Meets(From, Along, In, Out, Met))
                {
                    const FVector3f Room = Widened(FromCm, AlongCm, Half);
                    if (!Meets(FromCm / Room, AlongCm / Room, In, Out, Met)) { continue; }
                }
                const FVector4f Law = Texel(Lines, FirstBoxLine + Box / BoxesPerLine, Box % BoxesPerLine * BoxTexels + 3);
                const FVector4f Ends = Texel(Lines, FirstBoxLine + Box / BoxesPerLine, Box % BoxesPerLine * BoxTexels + 5);
                const FVector3f Room = Half + FVector3f::OneVector * StandingMargin_cm;
                const bool bIn = FMath::Abs(FromCm.X) <= Room.X && FMath::Abs(FromCm.Y) <= Room.Y && FMath::Abs(FromCm.Z) <= Room.Z;
                if (bIn && (Law.X < 0.5f || static_cast<int32>(Law.X) == Row)) { continue; }
                In = FMath::Max(In, 0.0f) + RankStep_cm * Law.Z;
                if (In > Wall) { continue; }
                const float Share = (Met < 2 ? Law.W : Met < 4 ? Ends.Z : Ends.W) * ShareOf(FromCm, AlongCm, Half, Lobe);
                if (Share >= WholeShare)
                {
                    Wall = In;
                    for (int32 k = 0; k < MaxMet; ++k) { if (Ways[k] > Wall) { Shares[k] = 0.0f; } }
                }
                int32 Least = 0;
                for (int32 k = 1; k < MaxMet; ++k) { if (Shares[k] < Shares[Least]) { Least = k; } }
                if (Share > Shares[Least]) { Ways[Least] = In; Shares[Least] = Share; Boxes[Least] = Box; Sides[Least] = Met; }
            }
        }

        // What a box shows: its side, and the spots on it, each as much as the lobe takes of it.
        auto See = [&](const int32 Box, const int32 Met, const float Way)
        {
            Turned(Box);
            const int32 Line = FirstBoxLine + Box / BoxesPerLine, Texel0 = Box % BoxesPerLine * BoxTexels;
            const float Own = Texel(Lines, Line, Texel0 + 4 + Met / 4)[Met % 4];
            const int32 Which = static_cast<int32>(Texel(Lines, Line, Texel0 + 3).Y);
            float Place = Own, Least = Own, Most = Own;
            for (int32 s = Which / SpotBase; s < Which / SpotBase + Which % SpotBase; ++s)
            {
                const int32 SpotLine = FirstSpotLine + s / SpotsPerLine, SpotTexel = s % SpotsPerLine * SpotTexels;
                const FVector4f Middle = Texel(Lines, SpotLine, SpotTexel), Size = Texel(Lines, SpotLine, SpotTexel + 1);
                const FVector3f Off = (From - FVector3f(Middle.X, Middle.Y, Middle.Z)) * Half, Room = FVector3f(Size.X, Size.Y, Size.Z) * Half;
                float In = 0.0f, Out = 0.0f;
                int32 Ignored = 0;
                if (!Meets(Off / Room, AlongCm / Room, In, Out, Ignored))
                {
                    const FVector3f Wide = Widened(Off, AlongCm, Room);
                    if (!Meets(Off / Wide, AlongCm / Wide, In, Out, Ignored)) { continue; }
                }
                if (In > Way + SpotReach_cm) { continue; }
                Place += (Middle.W - Own) * ShareOf(Off, AlongCm, Room, Lobe);
                Least = FMath::Min(Least, Middle.W);
                Most = FMath::Max(Most, Middle.W);
            }
            return FMath::Clamp(Place, Least, Most);   // two spots one over the other are no hotter than the hotter one
        };
        float Place = 0.0f, Left = 1.0f;
        for (int32 n = 0; n < MaxMet && Left > 1.0f - WholeShare; ++n)
        {
            int32 Next = INDEX_NONE;
            for (int32 k = 0; k < MaxMet; ++k) { if (Shares[k] > 0.0f && (Next == INDEX_NONE || Ways[k] < Ways[Next])) { Next = k; } }
            if (Next == INDEX_NONE) { break; }
            Place += Left * Shares[Next] * See(Boxes[Next], Sides[Next], Ways[Next]);
            Left *= 1.0f - Shares[Next];
            Shares[Next] = 0.0f;
        }
        return Place + Left * Beyond;
    }
}
