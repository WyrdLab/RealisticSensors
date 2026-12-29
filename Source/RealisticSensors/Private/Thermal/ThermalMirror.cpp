// ThermalMirror.cpp — see Thermal/ThermalMirror.h.
#include "Thermal/ThermalMirror.h"

#include "Async/ParallelFor.h"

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
    }

    void FChooser::Offer(const FBoxShape& Shape, const FVector3f& Solid, const uint64 Id, const bool bHeld, const int64 Tag)
    {
        const FVector To = Shape.Turn.UnrotateVector(Camera - Shape.Centre).GetAbs();
        if (To.X <= Shape.Half.X && To.Y <= Shape.Half.Y && To.Z <= Shape.Half.Z) { ++NumAround; return; }
        const float Mean = MeanSolid(Shape, Solid);
        const FOffer One{ Fills_sr(Shape, Camera) * Mean * (bHeld ? Holding : 1.0), Id, Tag, Shapes.Num(), Mean > 0.5f };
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

    void FChooser::CountWhatShows()
    {
        // The lines of sight, the same ones always: all round, closer together near the horizon, where a wet road's mirrored rays go.
        static const TArray<FVector3f> Lines = []()
        {
            constexpr float Lowest = -0.6f, GoldenAngle = 2.39996323f;
            TArray<FVector3f> Out;
            for (int32 i = 0; i < SightLines; ++i)
            {
                const float At = Lowest + (1.0f - Lowest) * (static_cast<float>(i) + 0.5f) / SightLines, Up = At * FMath::Abs(At);
                const float Level = FMath::Sqrt(1.0f - Up * Up), Round = GoldenAngle * static_cast<float>(i);
                Out.Add(FVector3f(Level * FMath::Cos(Round), Level * FMath::Sin(Round), Up));
            }
            return Out;
        }();
        struct FHit
        {
            int32 Line = 0;
            float In = 0.0f;
        };
        TArray<TArray<FHit>> HitsOf;
        HitsOf.SetNum(Best.Num());
        ParallelFor(TEXT("RsMirrorSight"), Best.Num(), 16, [this, &HitsOf](const int32 b)
        {
            TArray<FHit>& Hits = HitsOf[b];
            const FBoxShape& Shape = Shapes[Best[b].Shape];
            const FVector3f To(Shape.Centre - Camera);
            const float Radius2 = static_cast<float>(Shape.Half.SizeSquared()), Far2 = To.SizeSquared();
            FVector3f Rows[3], From;
            for (int32 k = 0; k < 3; ++k)
            {
                Rows[k] = FVector3f(SideNormal(Shape, 2 * k + 1) / Shape.Half[k]);
                From[k] = -FVector3f::DotProduct(To, Rows[k]);
            }
            for (int32 i = 0; i < SightLines; ++i)
            {
                const float Along = FVector3f::DotProduct(To, Lines[i]);
                if (Far2 > Radius2 && (Along < 0.0f || Far2 - Along * Along > Radius2)) { continue; }
                const FVector3f Dir(FVector3f::DotProduct(Lines[i], Rows[0]), FVector3f::DotProduct(Lines[i], Rows[1]), FVector3f::DotProduct(Lines[i], Rows[2]));
                float In = 0.0f, Out = 0.0f;
                int32 Side = 0;
                if (!Meets(From, Dir, In, Out, Side)) { continue; }
                Hits.Add(FHit{ i, In });
            }
        });
        TArray<float> Wall;
        Wall.Init(MAX_flt, SightLines);
        for (int32 b = 0; b < Best.Num(); ++b)
        {
            if (!Best[b].bHides) { continue; }
            for (const FHit& Hit : HitsOf[b]) { Wall[Hit.Line] = FMath::Min(Wall[Hit.Line], Hit.In); }
        }
        // One that no line meets is small, and nobody knows; a hidden one still comes before nothing.
        for (int32 b = 0; b < Best.Num(); ++b)
        {
            int32 Shows = 0;
            for (const FHit& Hit : HitsOf[b]) { Shows += Hit.In <= Wall[Hit.Line]; }
            Best[b].Fills *= HitsOf[b].Num() == 0 ? 0.5 : FMath::Max(static_cast<double>(Shows) / HitsOf[b].Num(), 0.02);
        }
    }

    TArray<int64> FChooser::Take()
    {
        if (Best.Num() > MaxBoxes) { CountWhatShows(); }
        Best.Sort([](const FOffer& A, const FOffer& B) { return GoesFirst(B, A); });
        TArray<int64> Out;
        for (int32 i = 0; i < FMath::Min(Best.Num(), MaxBoxes); ++i) { Out.Add(Best[i].Tag); }
        NumTooMany += FMath::Max(Best.Num() - MaxBoxes, 0);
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

    void CloseSeams(TArrayView<FListed> Boxes, TFunctionRef<bool(int32 A, int32 B)> Alike)
    {
        // How far a side may stand out of the other box and still be taken as lying in it: a plate a little thicker than the next.
        constexpr double Flush_cm = 5.0;
        TArray<FBoxShape, TInlineAllocator<MaxBoxes>> Was;
        for (const FListed& Box : Boxes) { Was.Add(Box.Shape); }
        auto Takes = [](const FBoxShape& Outer, const FVector& Centre, const FQuat& Turn, const FVector& Half)
        {
            const FQuat To = Outer.Turn.Inverse() * Turn;
            const FVector Reach = To.RotateVector(FVector(Half.X, 0.0, 0.0)).GetAbs() + To.RotateVector(FVector(0.0, Half.Y, 0.0)).GetAbs() + To.RotateVector(FVector(0.0, 0.0, Half.Z)).GetAbs();
            const FVector Over = Outer.Turn.UnrotateVector(Centre - Outer.Centre).GetAbs() + Reach - Outer.Half;
            return Over.GetMax() <= Flush_cm;
        };
        TArray<int32, TInlineAllocator<MaxBoxes>> Near;
        for (int32 a = 0; a < Was.Num(); ++a)
        {
            const FBoxShape& A = Was[a];
            Near.Reset();
            for (int32 b = 0; b < Was.Num(); ++b)
            {
                // One it stands in is none it ends at.
                if (b != a && FVector::DistSquared(A.Centre, Was[b].Centre) <= FMath::Square(A.Half.Size() + Was[b].Half.Size() + Flush_cm)
                    && !Takes(Was[b], A.Centre, A.Turn, FVector::ZeroVector) && Alike(a, b)) { Near.Add(b); }
            }
            if (Near.Num() == 0) { continue; }
            for (int32 Side = 0; Side < NumSides; ++Side)
            {
                const int32 Axis = Side / 2;
                const FVector Out = SideNormal(A, Side), End = A.Centre + Out * A.Half[Axis];
                double Best = 0.0;
                for (const int32 b : Near)
                {
                    const FBoxShape& B = Was[b];
                    // What does not take the short piece takes no longer one.
                    for (double Lap = SeamLap_cm / 8.0; Lap <= SeamLap_cm; Lap *= 2.0)
                    {
                        FVector Half = A.Half;
                        Half[Axis] = 0.5 * Lap;
                        if (!Takes(B, End + Out * (0.5 * Lap), A.Turn, Half)) { break; }
                        Best = FMath::Max(Best, Lap);
                    }
                }
                FBoxShape& Shape = Boxes[a].Shape;
                Shape.Centre += Out * (0.5 * Best);
                Shape.Half[Axis] += 0.5 * Best;
            }
        }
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
                Put(Line, First + 3, FVector(Listed.Row, SpotBase * Spot + Listed.Spots.Num(), i), Listed.Solid.X);
                Put(Line, First + 4, FVector(P[0], P[1], P[2]), P[3]);
                Put(Line, First + 5, FVector(P[4], P[5], Listed.Solid.Y), Listed.Solid.Z);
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

        // The nearest boxes on the way.
        float Cm[MaxMet];
        int32 Met[MaxMet];
        for (int32 k = 0; k < MaxMet; ++k) { Cm[k] = 1.0e9f; Met[k] = INDEX_NONE; }
        FVector3f From, Along, Half;
        for (int32 g = 0; g < static_cast<int32>(Head.X); ++g)
        {
            const FVector4f Ball = Texel(Lines, 0, GroupTexel + 2 * g);
            const FVector3f Off = FVector3f(Ball.X, Ball.Y, Ball.Z) - P;
            const float Way = FVector3f::DotProduct(Off, M);
            if (Off.SizeSquared() - Way * Way > Ball.W * Ball.W || Way < -Ball.W || Way - Ball.W > Cm[MaxMet - 1]) { continue; }
            const FVector4f Which = Texel(Lines, 0, GroupTexel + 2 * g + 1);
            for (int32 Box = static_cast<int32>(Which.X); Box < static_cast<int32>(Which.X + Which.Y); ++Box)
            {
                Turned(Box, From, Along, Half);
                float In = 0.0f, Out = 0.0f;
                int32 Side = 0;
                if (!Meets(From, Along, In, Out, Side)) { continue; }
                const FVector4f Law = Texel(Lines, FirstBoxLine + Box / BoxesPerLine, Box % BoxesPerLine * BoxTexels + 3);
                const FVector3f Room = FVector3f::OneVector + FVector3f::OneVector * StandingMargin_cm / Half;
                const bool bIn = FMath::Abs(From.X) <= Room.X && FMath::Abs(From.Y) <= Room.Y && FMath::Abs(From.Z) <= Room.Z;
                if (bIn && (Law.X < 0.5f || static_cast<int32>(Law.X) == Row)) { continue; }
                In = FMath::Max(In, 0.0f) + RankStep_cm * Law.Z;
                for (int32 k = 0, Put = Box; k < MaxMet; ++k)
                {
                    if (In < Cm[k]) { Swap(In, Cm[k]); Swap(Put, Met[k]); }
                }
            }
        }

        auto See = [&](const int32 Box, const float Behind)
        {
            Turned(Box, From, Along, Half);
            float In = 0.0f, Out = 0.0f;
            int32 Side = 0;
            Meets(From, Along, In, Out, Side);
            const int32 Line = FirstBoxLine + Box / BoxesPerLine, Texel0 = Box % BoxesPerLine * BoxTexels;
            const FVector4f Law = Texel(Lines, Line, Texel0 + 3), Ends = Texel(Lines, Line, Texel0 + 5);
            const float Own = Texel(Lines, Line, Texel0 + 4 + Side / 4)[Side % 4];
            const float Solid = Side < 2 ? Law.W : Side < 4 ? Ends.Z : Ends.W;
            const float Width = SpreadPerCm * Roughness * Roughness * FMath::Max(In, 0.0f);
            float Place = Own;
            const int32 Which = static_cast<int32>(Law.Y);
            for (int32 s = Which / SpotBase; s < Which / SpotBase + Which % SpotBase; ++s)
            {
                const int32 SpotLine = FirstSpotLine + s / SpotsPerLine, SpotTexel = s % SpotsPerLine * SpotTexels;
                const FVector4f Middle = Texel(Lines, SpotLine, SpotTexel), Size = Texel(Lines, SpotLine, SpotTexel + 1);
                const FVector3f Off = From - FVector3f(Middle.X, Middle.Y, Middle.Z), Room(Size.X, Size.Y, Size.Z);
                float SpotIn = 0.0f, SpotOut = 0.0f;
                int32 Ignored = 0;
                if (!Meets(Off / Room, Along / Room, SpotIn, SpotOut, Ignored) || SpotIn > In + SpotReach_cm) { continue; }
                Place = FMath::Max(Place, FMath::Lerp(Own, Middle.W, InsideEdge(Off * Half, Along * Half, Room * Half, Width)));
            }
            return FMath::Lerp(Behind, Place, Solid * InsideEdge(From * Half, Along * Half, Half, Width));
        };
        float Place = Beyond;
        for (int32 k = MaxMet - 1; k >= 0; --k) { if (Met[k] != INDEX_NONE) { Place = See(Met[k], Place); } }
        return Place;
    }
}
