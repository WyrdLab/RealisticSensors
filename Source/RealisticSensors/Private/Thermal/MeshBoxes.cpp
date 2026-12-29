// MeshBoxes.cpp — see MeshBoxes.h.
#include "Thermal/MeshBoxes.h"

namespace RS::Thermal::Mirror
{
    namespace
    {
        /** The mesh's longest side is looked at in this many steps. */
        constexpr int32 Steps = 40;
        /** A cut is made when it leaves out at least this share of the room round the whole mesh: the room over a car's bonnet is
         *  worth it, a ball's corners are not. */
        constexpr float WorthACut = 0.08f;
        /** A side of a cut part moves in past what is sparse there, a branch that sticks out, the leaves at a crown's rim, a car's
         *  mirror: while no more than this share of the part's surface lies outside it, and less than SparseHalf of what would lie
         *  there if the surface were spread evenly from end to end. */
        constexpr float SparseShare = 0.06f;
        constexpr float SparseHalf = 0.5f;
        /** Outlines are drawn with this many points a side. */
        constexpr int32 OutlinePoints = 64;

        struct FBounds
        {
            FVector3f Lo = FVector3f(MAX_flt), Hi = FVector3f(-MAX_flt);

            void Add(const FVector3f& P) { Lo = Lo.ComponentMin(P); Hi = Hi.ComponentMax(P); }
            void Add(const FBounds& B) { Lo = Lo.ComponentMin(B.Lo); Hi = Hi.ComponentMax(B.Hi); }
            bool IsEmpty() const { return Lo.X > Hi.X; }
            /** Its volume, no side thinner than Least: a flat mesh has room round it too. */
            float Room(const float Least) const
            {
                if (IsEmpty()) { return 0.0f; }
                const FVector3f S = Hi - Lo;
                return FMath::Max(S.X, Least) * FMath::Max(S.Y, Least) * FMath::Max(S.Z, Least);
            }
        };

        /** A step of the mesh's room with something in it: where, and what of it is taken up. */
        struct FCell
        {
            int32 At[3] = { 0, 0, 0 };
            FBounds Taken;
        };

        /** A cut: between two steps along an axis. */
        struct FCut
        {
            int32 Axis = INDEX_NONE, Before = 0;
            float Saved = 0.0f;
        };

        /** Part of the mesh: its cells, and the room they were cut to. */
        struct FPart
        {
            TArray<FCell> Cells;
            FBounds Taken;
            /** The room, in steps: from Lo up to, not with, Hi. */
            int32 Lo[3] = { 0, 0, 0 }, Hi[3] = { 0, 0, 0 };
            FCut Best;
        };

        /** The cut that saves the most room at once. */
        FCut BestCut(TConstArrayView<FCell> Cells, const FBounds& Taken, const float Least)
        {
            FCut Best;
            const float All = Taken.Room(Least);
            for (int32 k = 0; k < 3; ++k)
            {
                FBounds Slice[Steps + 1], Above[Steps + 2];
                for (const FCell& Cell : Cells) { Slice[Cell.At[k]].Add(Cell.Taken); }
                for (int32 i = Steps; i >= 0; --i) { Above[i] = Above[i + 1]; Above[i].Add(Slice[i]); }
                FBounds Below;
                for (int32 i = 1; i <= Steps; ++i)
                {
                    Below.Add(Slice[i - 1]);
                    if (Below.IsEmpty() || Above[i].IsEmpty()) { continue; }
                    const float Saved = All - Below.Room(Least) - Above[i].Room(Least);
                    if (Saved > Best.Saved) { Best = FCut{ k, i, Saved }; }
                }
            }
            return Best;
        }

        void Split(TConstArrayView<FCell> Cells, const FCut& Cut, FPart& OutBelow, FPart& OutAbove)
        {
            for (const FCell& Cell : Cells)
            {
                FPart& Into = Cell.At[Cut.Axis] < Cut.Before ? OutBelow : OutAbove;
                Into.Cells.Add(Cell);
                Into.Taken.Add(Cell.Taken);
            }
        }

        /** Whether every slice of a part, across each axis, reaches from end to end, as a plain block's do: no cut helps then. */
        bool IsFull(const FPart& Part, const float Least)
        {
            for (int32 k = 0; k < 3; ++k)
            {
                FBounds Slice[Steps];
                for (const FCell& Cell : Part.Cells) { Slice[Cell.At[k]].Add(Cell.Taken); }
                const int32 a = (k + 1) % 3, b = (k + 2) % 3;
                for (const FBounds& One : Slice)
                {
                    if (One.IsEmpty()) { continue; }
                    if (One.Lo[a] > Part.Taken.Lo[a] + Least || One.Hi[a] < Part.Taken.Hi[a] - Least
                        || One.Lo[b] > Part.Taken.Lo[b] + Least || One.Hi[b] < Part.Taken.Hi[b] - Least) { return false; }
                }
            }
            return true;
        }

        /** The cut that saves the most together with the best cut after it: a table's or an arch's first cut alone saves little. */
        FCut CutAhead(const FPart& Part, const float Least)
        {
            FCut Best = BestCut(Part.Cells, Part.Taken, Least);
            float BestSum = Best.Saved;
            if (IsFull(Part, Least)) { return Best; }
            const float All = Part.Taken.Room(Least);
            for (int32 k = 0; k < 3; ++k)
            {
                for (int32 i = Part.Lo[k] + 1; i < Part.Hi[k]; i += 2)   // every other step: the cuts themselves are found step by step
                {
                    FPart Below, Above;
                    Split(Part.Cells, FCut{ k, i, 0.0f }, Below, Above);
                    if (Below.Cells.Num() == 0 || Above.Cells.Num() == 0) { continue; }
                    const float Saved = FMath::Max(All - Below.Taken.Room(Least) - Above.Taken.Room(Least), 0.0f);
                    const float Next = FMath::Max(BestCut(Below.Cells, Below.Taken, Least).Saved, BestCut(Above.Cells, Above.Taken, Least).Saved);
                    // Two cuts must beat one by enough to be worth a second box.
                    if (0.6f * (Saved + Next) > BestSum) { BestSum = 0.6f * (Saved + Next); Best = FCut{ k, i, Saved }; }
                }
            }
            Best.Saved = BestSum;
            return Best;
        }

        /** The part of a polygon on one side of a plane across an axis. */
        void Clip(TArray<FVector3f, TInlineAllocator<12>>& Polygon, const int32 Axis, const float At, const bool bKeepAbove)
        {
            TArray<FVector3f, TInlineAllocator<12>> Out;
            for (int32 i = 0; i < Polygon.Num(); ++i)
            {
                const FVector3f A = Polygon[i], B = Polygon[(i + 1) % Polygon.Num()];
                const float DA = bKeepAbove ? A[Axis] - At : At - A[Axis], DB = bKeepAbove ? B[Axis] - At : At - B[Axis];
                if (DA >= 0.0f) { Out.Add(A); }
                if ((DA >= 0.0f) != (DB >= 0.0f)) { Out.Add(A + (B - A) * (DA / (DA - DB))); }
            }
            Polygon = MoveTemp(Out);
        }

        /** Outlines seen along the three axes, as points on a grid. */
        struct FOutlines
        {
            FVector3f Lo, Step;
            /** A point's bits: the mesh is met in the room, before it, behind it. */
            TArray<uint8> Seen[3];
            enum : uint8 { InRoom = 1, Before = 2, Behind = 4 };

            FOutlines(const FBounds& Room)
            {
                Lo = Room.Lo;
                for (int32 k = 0; k < 3; ++k)
                {
                    Step[k] = FMath::Max(Room.Hi[k] - Room.Lo[k], 1.0e-3f) / OutlinePoints;
                    Seen[k].Init(0, OutlinePoints * OutlinePoints);
                }
            }

            /** Draw a polygon seen along one axis. */
            void Draw(const int32 k, TConstArrayView<FVector3f> Polygon, const bool bHoles, const uint32 Which, const uint8 Bit)
            {
                const int32 a = (k + 1) % 3, b = (k + 2) % 3;
                float LoB = MAX_flt, HiB = -MAX_flt;
                for (const FVector3f& P : Polygon) { LoB = FMath::Min(LoB, P[b]); HiB = FMath::Max(HiB, P[b]); }
                const int32 First = FMath::Max(FMath::CeilToInt32((LoB - Lo[b]) / Step[b] - 0.5f), 0);
                const int32 Last = FMath::Min(FMath::FloorToInt32((HiB - Lo[b]) / Step[b] - 0.5f), OutlinePoints - 1);
                for (int32 y = First; y <= Last; ++y)
                {
                    // The polygon is convex: a line across it enters once and leaves once.
                    const float At = Lo[b] + (static_cast<float>(y) + 0.5f) * Step[b];
                    float From = MAX_flt, To = -MAX_flt;
                    for (int32 i = 0; i < Polygon.Num(); ++i)
                    {
                        const FVector3f& P = Polygon[i];
                        const FVector3f& Q = Polygon[(i + 1) % Polygon.Num()];
                        if ((P[b] <= At) == (Q[b] <= At)) { continue; }
                        const float X = P[a] + (Q[a] - P[a]) * (At - P[b]) / (Q[b] - P[b]);
                        From = FMath::Min(From, X);
                        To = FMath::Max(To, X);
                    }
                    if (From > To) { continue; }
                    const int32 X0 = FMath::Max(FMath::CeilToInt32((From - Lo[a]) / Step[a] - 0.5f), 0);
                    const int32 X1 = FMath::Min(FMath::FloorToInt32((To - Lo[a]) / Step[a] - 0.5f), OutlinePoints - 1);
                    for (int32 x = X0; x <= X1; ++x)
                    {
                        const int32 Point = y * OutlinePoints + x;
                        // Every other point of a material with holes, by a rule that has no pattern and is the same in every run.
                        if (bHoles && ((Which * 2654435761u ^ static_cast<uint32>(Point) * 2246822519u) >> 13 & 1u)) { continue; }
                        Seen[k][Point] |= Bit;
                    }
                }
            }

            /** The share of points where the mesh is. Where a box was cut out of a closed body its ends are open: a line that meets the
             *  mesh before the room and behind it runs through the body. */
            FVector3f Shares() const
            {
                FVector3f Out;
                for (int32 k = 0; k < 3; ++k)
                {
                    int32 Num = 0;
                    for (const uint8 One : Seen[k]) { Num += (One & InRoom) || One == (Before | Behind) ? 1 : 0; }
                    Out[k] = static_cast<float>(Num) / static_cast<float>(OutlinePoints * OutlinePoints);
                }
                return Out;
            }
        };

        /** Move the sides in past what is sparse (SparseShare). Areas: each polygon's surface. */
        void LeaveOutSparse(FBounds& Bounds, TConstArrayView<TArray<FVector3f, TInlineAllocator<12>>> Polygons, TConstArrayView<float> Areas)
        {
            float All = 0.0f;
            for (const float Area : Areas) { All += Area; }
            const FBounds Was = Bounds;
            TArray<TPair<float, float>> Reaches;   // how far in from the side a polygon's outer end lies, and its surface
            for (int32 Side = 0; Side < 6; ++Side)
            {
                const int32 k = Side / 2;
                const float Size = Was.Hi[k] - Was.Lo[k];
                Reaches.Reset();
                for (int32 i = 0; i < Polygons.Num(); ++i)
                {
                    float In = MAX_flt;
                    for (const FVector3f& P : Polygons[i]) { In = FMath::Min(In, Side % 2 == 0 ? P[k] - Was.Lo[k] : Was.Hi[k] - P[k]); }
                    Reaches.Emplace(In, Areas[i]);
                }
                Reaches.Sort([](const TPair<float, float>& A, const TPair<float, float>& B) { return A.Key < B.Key; });
                float Outside = 0.0f, Move = 0.0f;
                for (const TPair<float, float>& One : Reaches)
                {
                    if (Outside > SparseShare * All) { break; }
                    if (Outside * Size < SparseHalf * One.Key * All) { Move = One.Key; }
                    Outside += One.Value;
                }
                (Side % 2 == 0 ? Bounds.Lo : Bounds.Hi)[k] = Side % 2 == 0 ? Was.Lo[k] + Move : Was.Hi[k] - Move;
            }
            for (int32 k = 0; k < 3; ++k) { if (Bounds.Lo[k] > Bounds.Hi[k]) { Bounds.Lo[k] = Was.Lo[k]; Bounds.Hi[k] = Was.Hi[k]; } }
        }

        /** The box round what of the mesh lies in a room. */
        FRsMeshBox BoxOf(TConstArrayView<FMeshTriangle> Triangles, const FBounds& Room, const bool bCut)
        {
            FBounds Exact;
            TArray<TArray<FVector3f, TInlineAllocator<12>>> Polygons;
            TArray<int32> Of;
            TArray<float> Areas;
            FRsMeshBox Out;
            for (int32 t = 0; t < Triangles.Num(); ++t)
            {
                const FMeshTriangle& Triangle = Triangles[t];
                FBounds Round;
                for (const FVector3f& P : Triangle.P) { Round.Add(P); }
                if (Round.Hi.X < Room.Lo.X || Round.Lo.X > Room.Hi.X || Round.Hi.Y < Room.Lo.Y || Round.Lo.Y > Room.Hi.Y
                    || Round.Hi.Z < Room.Lo.Z || Round.Lo.Z > Room.Hi.Z) { continue; }
                TArray<FVector3f, TInlineAllocator<12>> Polygon;
                for (const FVector3f& P : Triangle.P) { Polygon.Add(P); }
                for (int32 k = 0; k < 3; ++k)
                {
                    if (Round.Lo[k] < Room.Lo[k] && Polygon.Num() > 0) { Clip(Polygon, k, Room.Lo[k], true); }
                    if (Round.Hi[k] > Room.Hi[k] && Polygon.Num() > 0) { Clip(Polygon, k, Room.Hi[k], false); }
                }
                if (Polygon.Num() < 3) { continue; }
                FVector3f Area = FVector3f::ZeroVector;
                for (int32 i = 2; i < Polygon.Num(); ++i) { Area += FVector3f::CrossProduct(Polygon[i - 1] - Polygon[0], Polygon[i] - Polygon[0]); }
                const int32 Slot = FMath::Max(Triangle.Slot, 0);
                if (Slot >= Out.SlotAreas.Num()) { Out.SlotAreas.SetNumZeroed(Slot + 1); }
                Areas.Add(0.5f * Area.Size());
                Out.SlotAreas[Slot] += Areas.Last();
                for (const FVector3f& P : Polygon) { Exact.Add(P); }
                Polygons.Add(MoveTemp(Polygon));
                Of.Add(t);
            }
            if (Exact.IsEmpty()) { return Out; }
            if (bCut) { LeaveOutSparse(Exact, Polygons, Areas); }
            Out.Centre = (Exact.Lo + Exact.Hi) * 0.5f;
            Out.Half = (Exact.Hi - Exact.Lo) * 0.5f;
            FOutlines Outlines(Exact);
            for (int32 i = 0; i < Polygons.Num(); ++i)
            {
                for (int32 k = 0; k < 3; ++k) { Outlines.Draw(k, Polygons[i], Triangles[Of[i]].bHoles, static_cast<uint32>(Of[i]), FOutlines::InRoom); }
            }
            for (int32 t = 0; bCut && t < Triangles.Num(); ++t)
            {
                const FMeshTriangle& Triangle = Triangles[t];
                for (int32 k = 0; k < 3; ++k)
                {
                    const float Middle = (Triangle.P[0][k] + Triangle.P[1][k] + Triangle.P[2][k]) / 3.0f;
                    const uint8 Bit = Middle < Room.Lo[k] ? FOutlines::Before : Middle > Room.Hi[k] ? FOutlines::Behind : 0;
                    if (Bit != 0) { Outlines.Draw(k, TConstArrayView<FVector3f>(Triangle.P, 3), Triangle.bHoles, static_cast<uint32>(t), Bit); }
                }
            }
            Out.Solid = Outlines.Shares();
            // Seen edge on, a flat mesh has no outline to speak of; as a box it is as solid as it is from the front.
            const float Most = FMath::Max3(Out.Half.X, Out.Half.Y, Out.Half.Z);
            for (int32 k = 0; k < 3; ++k)
            {
                if (Out.Half[k] <= 0.01f * Most) { const float Front = Out.Solid[k]; Out.Solid = Out.Solid.ComponentMax(FVector3f(Front)); }
            }
            return Out;
        }
    }

    TArray<FRsMeshBox> FitBoxes(TConstArrayView<FMeshTriangle> Triangles)
    {
        FBounds All;
        for (const FMeshTriangle& Triangle : Triangles) { for (const FVector3f& P : Triangle.P) { All.Add(P); } }
        if (All.IsEmpty()) { return {}; }
        const FVector3f Size = All.Hi - All.Lo;
        const float Step = FMath::Max3(Size.X, Size.Y, Size.Z) / Steps;
        if (Step <= 0.0f) { return {}; }

        // Which steps of the room the mesh is in: points over each triangle, half a step apart.
        TMap<int32, int32> Which;
        FPart Whole;
        for (const FMeshTriangle& Triangle : Triangles)
        {
            const FVector3f U = Triangle.P[1] - Triangle.P[0], V = Triangle.P[2] - Triangle.P[0];
            const float Longest = FMath::Max3(U.Size(), V.Size(), (V - U).Size());
            const int32 Num = FMath::Clamp(FMath::CeilToInt32(Longest / (0.5f * Step)), 1, 4 * Steps);
            for (int32 i = 0; i <= Num; ++i)
            {
                for (int32 j = 0; i + j <= Num; ++j)
                {
                    const FVector3f P = Triangle.P[0] + U * (static_cast<float>(i) / Num) + V * (static_cast<float>(j) / Num);
                    FCell Cell;
                    for (int32 k = 0; k < 3; ++k) { Cell.At[k] = FMath::Clamp(FMath::FloorToInt32((P[k] - All.Lo[k]) / Step), 0, Steps - 1); }
                    const int32 Key = (Cell.At[2] * Steps + Cell.At[1]) * Steps + Cell.At[0];
                    const int32* Found = Which.Find(Key);
                    if (!Found) { Found = &Which.Add(Key, Whole.Cells.Add(Cell)); }
                    Whole.Cells[*Found].Taken.Add(P);
                }
            }
        }
        Whole.Taken = All;
        for (int32 k = 0; k < 3; ++k) { Whole.Hi[k] = Steps; }

        const float Least = Step, Worth = WorthACut * All.Room(Least);
        Whole.Best = CutAhead(Whole, Least);
        TArray<FPart> Parts;
        Parts.Add(MoveTemp(Whole));
        while (Parts.Num() < MaxMeshBoxes)
        {
            int32 Next = 0;
            for (int32 i = 1; i < Parts.Num(); ++i) { if (Parts[i].Best.Saved > Parts[Next].Best.Saved) { Next = i; } }
            const FCut Cut = Parts[Next].Best;
            if (Cut.Axis == INDEX_NONE || Cut.Saved < Worth) { break; }
            FPart Below, Above;
            Split(Parts[Next].Cells, Cut, Below, Above);
            for (FPart* const Part : { &Below, &Above })
            {
                for (int32 k = 0; k < 3; ++k) { Part->Lo[k] = Parts[Next].Lo[k]; Part->Hi[k] = Parts[Next].Hi[k]; }
            }
            Below.Hi[Cut.Axis] = Above.Lo[Cut.Axis] = Cut.Before;
            Below.Best = CutAhead(Below, Least);
            Above.Best = CutAhead(Above, Least);
            Parts[Next] = MoveTemp(Below);
            Parts.Add(MoveTemp(Above));
        }

        TArray<FRsMeshBox> Out;
        Out.Add(BoxOf(Triangles, All, false));
        if (Parts.Num() == 1) { const FRsMeshBox One = Out[0]; Out.Add(One); return Out; }
        for (const FPart& Part : Parts)
        {
            // Its room, out to the ends of the mesh where nothing was cut.
            FBounds Room;
            for (int32 k = 0; k < 3; ++k)
            {
                Room.Lo[k] = Part.Lo[k] == 0 ? All.Lo[k] : All.Lo[k] + static_cast<float>(Part.Lo[k]) * Step;
                Room.Hi[k] = Part.Hi[k] == Steps ? All.Hi[k] : All.Lo[k] + static_cast<float>(Part.Hi[k]) * Step;
            }
            FRsMeshBox Box = BoxOf(Triangles, Room, true);
            if (Box.SlotAreas.Num() > 0) { Out.Add(MoveTemp(Box)); }
        }
        return Out;
    }

    float FilledShare(TConstArrayView<FRsMeshBox> Boxes)
    {
        if (Boxes.Num() < 2) { return 1.0f; }
        // No side thinner than a centimetre, or a sheet would fill nothing.
        auto Room = [](const FRsMeshBox& Box) { const FVector3f H = Box.Half.ComponentMax(FVector3f(0.5f)); return H.X * H.Y * H.Z; };
        float Sum = 0.0f;
        for (int32 i = 1; i < Boxes.Num(); ++i) { Sum += Room(Boxes[i]); }
        return FMath::Min(Sum / Room(Boxes[0]), 1.0f);
    }
}
