// ThermalNeighbourList.cpp — see ThermalNeighbourList.h.
#include "CameraSensors/Segmentation/Thermal/ThermalNeighbourList.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/StaticMesh.h"
#include "HAL/PlatformTime.h"
#include "Hash/CityHash.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "StaticMeshResources.h"

namespace RS::Thermal::Mirror
{
    namespace
    {
        /** A thing no longer than this, cm, shows in no mirror. */
        constexpr double Smallest_cm = 15.0;
        /** A thing longer than this, cm, is a dome with the sky on it or a backdrop, not a neighbour: it would fill the view from
         *  everywhere and take the first place in the list. */
        constexpr double Largest_cm = 100000.0;
        /** A component of more instances than this is a crowd of leaves or pebbles, not walls; all of it is left out. */
        constexpr int32 MostInstances = 20000;
        /** A line whose looks moved by this much, °C, since the boxes were joined has them joined again. */
        constexpr float JoinAgain_C = 1.0f;
        /** A sun that turned by less than this, degrees, throws the same shade. */
        constexpr double SameSun_deg = 0.25;
        /** A warm spot is listed when it is this much warmer than its side, °C. */
        constexpr float SpotRise_C = 3.0f;
        /** The most a pixel may lose by not searching the list, °C. */
        constexpr float LeastChange_C = 0.02f;

        /** The triangles of each slot of a mesh, of its finest level of detail that is loaded. */
        void SlotTriangles(const UMeshComponent& Mesh, TArray<double>& Out)
        {
            Out.Init(0.0, Mesh.GetNumMaterials());
            auto Count = [&Out](const int32 Slot, const uint32 Triangles) { if (Out.IsValidIndex(Slot)) { Out[Slot] += Triangles; } };
            if (const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(&Mesh))
            {
                const UStaticMesh* const Asset = Static->GetStaticMesh();
                const FStaticMeshRenderData* const Data = Asset && !Asset->IsCompiling() ? Asset->GetRenderData() : nullptr;
                if (!Data || Data->LODResources.Num() == 0) { return; }
                for (const FStaticMeshSection& Section : Data->LODResources[0].Sections) { Count(Section.MaterialIndex, Section.NumTriangles); }
            }
            else if (const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(&Mesh))
            {
                const USkinnedAsset* const Asset = Skinned->GetSkinnedAsset();
                const FSkeletalMeshRenderData* const Data = Asset && !Asset->IsCompiling() ? Asset->GetResourceForRendering() : nullptr;
                if (!Data || Data->LODRenderData.Num() == 0) { return; }
                for (const FSkelMeshRenderSection& Section : Data->LODRenderData[0].RenderSections) { Count(Section.MaterialIndex, Section.NumTriangles); }
            }
        }

        const Branch::FLine* LineAt(TConstArrayView<float> Values, const int32 Line)
        {
            static_assert(sizeof(Branch::FLine) == Branch::LineFloats * sizeof(float));
            return (Line + 1) * Branch::LineFloats <= Values.Num() ? reinterpret_cast<const Branch::FLine*>(&Values[Line * Branch::LineFloats]) : nullptr;
        }

        /** Whether a value set's temperature is given, not solved: heat from use does not raise it (ThermalSide.ush). */
        bool IsGiven(const Branch::FLine& Line) { return Line.V[3] >= 0.5f || Line.V[12] >= 0.5f; }

        /** How much a black surface's radiance grows with one °C. */
        float RadiancePerC(const FThermalRadianceModel& Radiance, const float T_C) { return Radiance.EnvEndpoint(T_C + 0.5f) - Radiance.EnvEndpoint(T_C - 0.5f); }

        double Surface(const FVector& Half) { return Half.X * Half.Y + Half.Y * Half.Z + Half.Z * Half.X; }
    }

    bool FNeighbourList::Place(const FThing& Thing, FTransform& Out)
    {
        const UMeshComponent* const Mesh = Thing.Mesh.Get();
        if (!Mesh) { return false; }
        if (Thing.Instance == INDEX_NONE) { Out = Mesh->GetComponentTransform(); return true; }
        return CastChecked<UInstancedStaticMeshComponent>(Mesh)->GetInstanceTransform(Thing.Instance, Out, /*bWorldSpace=*/true);
    }

    FBoxShape FNeighbourList::ShapeOf(const FBox& Local, const FTransform& World)
    {
        FBoxShape Out;
        Out.Centre = World.TransformPosition(Local.GetCenter());
        Out.Turn = World.GetRotation();
        // A plane has no thickness, and a box of none has no measure of its own.
        Out.Half = (Local.GetExtent() * World.GetScale3D().GetAbs()).ComponentMax(FVector(1.0));
        return Out;
    }

    void FNeighbourList::Gather(TConstArrayView<FSource> Sources)
    {
        const double Start = FPlatformTime::Seconds();
        Things.Reset();
        Pieces.Reset();
        LooksOfLine.Reset();
        NumTooSmall = NumTooLarge = NumInCrowds = 0;

        // The rows of each actor: parts of one actor with rows of their own stand inside one another's boxes (a windscreen in the
        // car's body), and the windscreen would mirror the body it sits in. So they give up their rows: a pixel that stands in a
        // box without a row does not meet it.
        TMap<const AActor*, int32> RowOfActor;
        TSet<const AActor*> ManyRows;
        for (const FSource& Source : Sources)
        {
            const UMeshComponent* const Mesh = Source.Mesh.Get();
            if (!Mesh) { continue; }
            const int32* const Row = RowOfActor.Find(Mesh->GetOwner());
            if (!Row) { RowOfActor.Add(Mesh->GetOwner(), Source.Row); }
            else if (*Row != Source.Row) { ManyRows.Add(Mesh->GetOwner()); }
        }

        TArray<double> Triangles;
        for (const FSource& Source : Sources)
        {
            UMeshComponent* const Mesh = Source.Mesh.Get();
            if (!Mesh || Source.SlotLines.Num() == 0) { continue; }
            FThing Thing;
            Thing.Mesh = Mesh;
            Thing.Owner = Mesh->GetOwner();
            Thing.bSkinned = Mesh->IsA<USkinnedMeshComponent>();
            Thing.bMovable = Mesh->Mobility == EComponentMobility::Movable;
            const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(Mesh);
            const UInstancedStaticMeshComponent* const Instanced = Cast<UInstancedStaticMeshComponent>(Mesh);
            // The mesh's own box where it has one: a component's bounds may be stretched, and an instanced one's hold them all. A
            // spline bends its mesh.
            Thing.Local = Static && Static->GetStaticMesh() && !Mesh->IsA<USplineMeshComponent>() ? Static->GetStaticMesh()->GetBoundingBox() : Mesh->CalcBounds(FTransform::Identity).GetBox();
            if (!Thing.Local.IsValid) { continue; }

            // A thing of several materials reads as their mean by their triangles: how much of its surface each covers is not known
            // without going through them.
            SlotTriangles(*Mesh, Triangles);
            double All = 0.0;
            for (const TPair<int32, int32>& Slot : Source.SlotLines) { All += Triangles.IsValidIndex(Slot.Key) ? Triangles[Slot.Key] : 0.0; }
            for (const TPair<int32, int32>& Slot : Source.SlotLines)
            {
                const double Share = All > 0.0 ? Triangles[Slot.Key] / All : 1.0 / Source.SlotLines.Num();
                if (Share <= 0.0) { continue; }
                TPair<int32, float>* const Found = Thing.Lines.FindByPredicate([&Slot](const TPair<int32, float>& L) { return L.Key == Slot.Value; });
                if (Found) { Found->Value += static_cast<float>(Share); }
                else { Thing.Lines.Emplace(Slot.Value, static_cast<float>(Share)); }
                LooksOfLine.FindOrAdd(Slot.Value);
            }

            // Its number: from its name, so that a level gives the same list in every run.
            const FString Path = Mesh->GetPathName();
            const uint64 Name = CityHash64(reinterpret_cast<const char*>(*Path), Path.Len() * sizeof(TCHAR));
            const int32 Instances = Instanced ? Instanced->GetInstanceCount() : 1;
            if (Instances > MostInstances) { NumInCrowds += Instances; continue; }
            for (int32 i = 0; i < Instances; ++i)
            {
                Thing.Instance = Instanced ? i : INDEX_NONE;
                if (!Place(Thing, Thing.Last)) { continue; }
                FPiece Piece;
                Piece.Shape = ShapeOf(Thing.Local, Thing.Last);
                if (2.0 * Piece.Shape.Half.GetMax() < Smallest_cm) { ++NumTooSmall; continue; }
                if (2.0 * Piece.Shape.Half.GetMax() > Largest_cm) { ++NumTooLarge; continue; }
                Piece.Id = CityHash128to64(Uint128_64(Name, static_cast<uint64>(i)));
                Piece.Row = ManyRows.Contains(Thing.Owner) ? 0 : Source.Row;
                Piece.bAlone = Source.bInUse || Thing.bSkinned || Moved.Contains(Piece.Id);
                Pieces.Add(Piece);
                Things.Add(Thing);
            }
        }
        bJoin = true;
        bReport = true;
        GatherMs = 1000.0 * (FPlatformTime::Seconds() - Start);
    }

    void FNeighbourList::FollowWhatMoves()
    {
        // DEBT: a level's static mesh dragged in the editor while a sensor runs, and an instance moved in a component that is not
        // movable, keep their old box until the rows are resolved again; the proper way is an event for each.
        for (int32 i = 0; i < Things.Num(); ++i)
        {
            FThing& Thing = Things[i];
            if (!Thing.bMovable && !Thing.bSkinned) { continue; }
            FTransform Now;
            if (!Place(Thing, Now)) { continue; }
            const bool bMoved = !Now.Equals(Thing.Last, 0.01);
            if (!bMoved && !Thing.bSkinned) { continue; }
            Thing.Last = Now;
            if (Thing.bSkinned) { Thing.Local = Thing.Mesh->CalcBounds(FTransform::Identity).GetBox(); }
            Pieces[i].Shape = ShapeOf(Thing.Local, Now);
            if (!Pieces[i].bAlone)
            {
                Moved.Add(Pieces[i].Id);
                Pieces[i].bAlone = true;
                bJoin = true;
            }
            if (const int32* const Box = bJoin ? nullptr : BoxOfAlone.Find(i)) { Boxes[*Box].Shape = Pieces[i].Shape; }
        }
    }

    void FNeighbourList::LookAtLines(const FCapture& In, const FSurroundings& Around)
    {
        // How warm each value set looks from the side, in shade and with the sun on it.
        const FVector Level = FVector(In.Sun.Toward.X, In.Sun.Toward.Y, 0.0).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
        for (TPair<int32, FLineLooks>& Pair : LooksOfLine)
        {
            const Branch::FLine* const Line = LineAt(In.Values, Pair.Key);
            if (!Line) { continue; }
            auto Look = [&](const float Lit) { return Radiance.ApparentTempC(SideRadiance(*Line, SideTemperature_C(*Line, Level, In.Sun, Lit), Level, Around)); };
            Pair.Value.Now = FLooks{ Look(0.0f), Look(1.0f) };
            bJoin |= FMath::Abs(Pair.Value.Now.Shade_C - Pair.Value.AtJoin.Shade_C) > JoinAgain_C
                || FMath::Abs(Pair.Value.Now.Sun_C - Pair.Value.AtJoin.Sun_C) > JoinAgain_C;
        }
    }

    void FNeighbourList::JoinAgain()
    {
        const double Start = FPlatformTime::Seconds();
        for (TPair<int32, FLineLooks>& Pair : LooksOfLine) { Pair.Value.AtJoin = Pair.Value.Now; }
        for (int32 i = 0; i < Things.Num(); ++i)
        {
            FLooks& Looks = Pieces[i].Looks;
            Looks = FLooks();
            for (const TPair<int32, float>& Line : Things[i].Lines)
            {
                const FLooks& L = LooksOfLine[Line.Key].Now;
                Looks.Shade_C += Line.Value * L.Shade_C;
                Looks.Sun_C += Line.Value * L.Sun_C;
            }
        }
        Boxes = Join(Pieces);
        BoxSources.Reset();
        BoxOfAlone.Reset();
        for (int32 b = 0; b < Boxes.Num(); ++b)
        {
            // Each piece counts by its own surface: a bolt of many triangles is not the wall it sits in.
            TMap<int32, float> Lines;
            double All = 0.0;
            for (const int32 i : Boxes[b].Pieces) { All += Surface(Pieces[i].Shape.Half); }
            for (const int32 i : Boxes[b].Pieces)
            {
                const float Share = static_cast<float>(Surface(Pieces[i].Shape.Half) / All);
                for (const TPair<int32, float>& Line : Things[i].Lines) { Lines.FindOrAdd(Line.Key) += Share * Line.Value; }
            }
            BoxSources.AddDefaulted_GetRef().Lines = Lines.Array();
            if (Pieces[Boxes[b].Pieces[0]].bAlone) { BoxOfAlone.Add(Boxes[b].Pieces[0], b); }
        }
        bJoin = false;
        JoinMs = 1000.0 * (FPlatformTime::Seconds() - Start);
    }

    bool FNeighbourList::FindShade(TConstArrayView<FListed> List, const FSun& Sun)
    {
        const bool bUp = Sun.Visibility > 0.0f && Sun.Toward.Z > 0.0;
        bool bSame = bUp && Shade.Num() == List.Num() && FVector::DotProduct(ShadeSun, Sun.Toward) >= FMath::Cos(FMath::DegreesToRadians(SameSun_deg));
        for (int32 i = 0; bSame && i < List.Num(); ++i)
        {
            const FBoxShape& Was = ShadeShapes[i];
            const FBoxShape& Is = List[i].Shape;
            bSame = Was.Centre == Is.Centre && Was.Half == Is.Half && Was.Turn == Is.Turn;
        }
        if (bSame) { return true; }
        Shade.Init(0, List.Num());
        ShadeShapes.Reset();
        ShadeSun = Sun.Toward;
        for (int32 i = 0; i < List.Num(); ++i)
        {
            const FBoxShape& Shape = List[i].Shape;
            ShadeShapes.Add(Shape);
            for (int32 k = 0; bUp && k < NumSides; ++k)
            {
                const FVector Out = SideNormal(Shape, k);
                if (FVector::DotProduct(Out, Sun.Toward) <= 0.0) { continue; }   // turned away: the sun adds nothing either way
                if (IsInShade(List, i, Shape.Centre + Out * Shape.Half[k / 2], Sun.Toward)) { Shade[i] = static_cast<uint8>(Shade[i] | (1 << k)); }
            }
        }
        return bUp;
    }

    void FNeighbourList::AddSpots(const FCapture& In, const FSurroundings& Around, const FJoined& Box, const FBoxSource& Source, FListed& Out) const
    {
        const FThing& Thing = Things[Box.Pieces[0]];
        const TArray<Use::FDrawnSpot>* const Spots = In.Spots.Find(Thing.Owner);
        const Branch::FLine* const Line = Source.Lines.Num() > 0 ? LineAt(In.Values, Source.Lines[0].Key) : nullptr;
        if (!Spots || !Line || IsGiven(*Line)) { return; }
        TArray<TPair<float, FListedSpot>, TInlineAllocator<24>> Found;
        for (const Use::FDrawnSpot& Spot : *Spots)
        {
            // Pictures and prints are outlines on a surface: a box of theirs would be a slab of heat. Not mirrored.
            if (Spot.bPrint || Spot.Shape == EThermalUseShape::Picture || Spot.Rise_C < SpotRise_C) { continue; }
            FListedSpot One;
            One.Middle = Box.Shape.Turn.UnrotateVector(Spot.World.GetLocation() - Box.Shape.Centre) / Box.Shape.Half;
            // Its soft edge is where the rise falls off: the box ends where half of it is left. A round one covers less than its
            // box: as wide as a square of the same area.
            FVector Half = Spot.HalfExtent_cm * (1.0 - 0.5 * FMath::Clamp(Spot.SoftEdge, 0.0f, 1.0f));
            constexpr double Round = 0.8862;
            if (Spot.Shape == EThermalUseShape::Ellipsoid) { Half *= Round; }
            else if (Spot.Shape == EThermalUseShape::Cylinder) { Half.X *= Round; Half.Y *= Round; }
            FVector Reach = FVector::ZeroVector;
            for (int32 k = 0; k < 3; ++k)
            {
                FVector Axis = FVector::ZeroVector;
                Axis[k] = Half[k];
                Reach += Box.Shape.Turn.UnrotateVector(Spot.World.GetRotation().RotateVector(Axis)).GetAbs();
            }
            One.Half = Reach.ComponentMax(FVector(1.0)) / Box.Shape.Half;
            // On the side it lies nearest to.
            const FVector At = One.Middle.GetAbs();
            const int32 Axis = At.X >= At.Y && At.X >= At.Z ? 0 : At.Y >= At.Z ? 1 : 2;
            const FVector Normal = SideNormal(Box.Shape, 2 * Axis + (One.Middle[Axis] > 0.0 ? 1 : 0));
            One.Radiance = SideRadiance(*Line, SideTemperature_C(*Line, Normal, In.Sun, 0.0f) + Spot.Rise_C, Normal, Around);
            Found.Emplace(Spot.Rise_C * static_cast<float>(Surface(Half)), One);
        }
        // Of too many those that show most: warm and large.
        Found.StableSort([](const TPair<float, FListedSpot>& A, const TPair<float, FListedSpot>& B) { return A.Key > B.Key; });
        for (int32 i = 0; i < FMath::Min(Found.Num(), MaxSpots); ++i) { Out.Spots.Add(Found[i].Value); }
    }

    void FNeighbourList::UseBand(const bool bRBand, const float Low_um, const float High_um)
    {
        const FVector2f Band = bRBand ? FVector2f(Low_um, High_um) : FVector2f::ZeroVector;
        if (bRBand == Radiance.bRBand && Band == Band_um) { return; }   // the band's table is not free
        Band_um = Band;
        if (bRBand) { Radiance.InitRBand(Low_um, High_um); }
        else { Radiance.InitRGrey(); }
    }

    TArray<Branch::FLine> FNeighbourList::Build(const FCapture& In, Branch::FShineValues& Shine)
    {
        auto RadianceOf = [this](const float T_C) { return Radiance.EnvEndpoint(T_C); };
        const Branch::FShineValues Own = Shine;   // as the surroundings were before the list: what the sides reflect themselves
        const FSurroundings Around{ Own, RadianceOf };

        FollowWhatMoves();
        LookAtLines(In, Around);
        if (bJoin) { JoinAgain(); }
        const FChoice Choice = Choose(Boxes, In.Camera, Held);
        if (bReport)
        {
            bReport = false;
            Report = FString::Printf(TEXT("%d thing(s) stand around, in %d box(es) of which %d are listed; gathered in %.2f ms, joined in %.2f ms ")
                TEXT("(left out: %d smaller than %.0f cm, %d longer than %.0f m, %d in crowds of more than %d instances)"), Things.Num(), Boxes.Num(), Choice.Taken.Num(),
                GatherMs, JoinMs, NumTooSmall, Smallest_cm, NumTooLarge, Largest_cm / 100.0, NumInCrowds, MostInstances);
        }
        if (!bSaidLeftOut && Choice.NumAround + Choice.NumTooMany > 0)
        {
            bSaidLeftOut = true;
            LeftOut = FString::Printf(TEXT("%d box(es) the camera stands in and %d past the %d that fill most of the view around it"),
                                      Choice.NumAround, Choice.NumTooMany, MaxBoxes);
        }
        Held.Reset();
        for (const int32 b : Choice.Taken) { Held.Add(Boxes[b].Id); }
        if (Choice.Taken.Num() == 0) { return {}; }

        TArray<FListed> List;
        List.Reserve(Choice.Taken.Num());
        for (const int32 b : Choice.Taken)
        {
            FListed& Listed = List.AddDefaulted_GetRef();
            Listed.Shape = Boxes[b].Shape;
            Listed.Row = Boxes[b].Row;
        }
        const bool bSun = FindShade(List, In.Sun);
        float Cold = Own.ReflectedCold, Hottest = Own.ReflectedWarm;
        TMap<const AActor*, TPair<double, int32>> LargestOf;   // of each actor in use, the box its spots lie on
        for (int32 i = 0; i < List.Num(); ++i)
        {
            const int32 b = Choice.Taken[i];
            for (int32 k = 0; k < NumSides; ++k)
            {
                const FVector Normal = SideNormal(List[i].Shape, k);
                const float Lit = bSun && (Shade[i] & (1 << k)) == 0 ? 1.0f : 0.0f;
                float Sum = 0.0f, All = 0.0f;
                for (const TPair<int32, float>& Part : BoxSources[b].Lines)
                {
                    const Branch::FLine* const Line = LineAt(In.Values, Part.Key);
                    if (!Line) { continue; }
                    Sum += Part.Value * SideRadiance(*Line, SideTemperature_C(*Line, Normal, In.Sun, Lit), Normal, Around);
                    All += Part.Value;
                }
                List[i].Radiance[k] = All > 0.0f ? Sum / All : Own.ReflectedCold;
                Cold = FMath::Min(Cold, List[i].Radiance[k]);
                Hottest = FMath::Max(Hottest, List[i].Radiance[k]);
            }
            const FThing& Thing = Things[Boxes[b].Pieces[0]];
            if (Boxes[b].Pieces.Num() == 1 && In.Spots.Contains(Thing.Owner))
            {
                const FVector& Half = List[i].Shape.Half;
                TPair<double, int32>& Largest = LargestOf.FindOrAdd(Thing.Owner, TPair<double, int32>(0.0, i));
                if (Half.X * Half.Y * Half.Z > Largest.Key) { Largest = TPair<double, int32>(Half.X * Half.Y * Half.Z, i); }
            }
        }
        for (const TPair<const AActor*, TPair<double, int32>>& Pair : LargestOf)
        {
            const int32 i = Pair.Value.Value, b = Choice.Taken[i];
            AddSpots(In, Around, Boxes[b], BoxSources[b], List[i]);
            for (const FListedSpot& Spot : List[i].Spots) { Hottest = FMath::Max(Hottest, Spot.Radiance); }
        }

        const float Ground_C = Radiance.ApparentTempC(FMath::Lerp(Own.ReflectedCold, Own.ReflectedWarm, Own.Ground));
        const float Read_C = FMath::Min(In.Air_C, Ground_C);
        const float Warm = WarmEnd(Cold, Own.ReflectedWarm, Hottest, RadiancePerC(Radiance, Read_C));
        Rescale(Shine, Cold, Warm);
        Shine.NeighbourLine = Branch::FirstMirrorLine;
        // A pixel reads its change of radiance over how much a degree is worth where it reads. The colder, the less: so where a wet
        // surface on a clear night reads, 15 degrees below the air.
        Shine.NeighbourLeast = LeastChange_C * RadiancePerC(Radiance, Read_C - 15.0f) / FMath::Max(Warm - Cold, 1.0e-6f * Warm);
        return PackBoxes(List, In.Camera, Cold, Warm);
    }

    FString FNeighbourList::TakeReport() { return MoveTemp(Report); }
    FString FNeighbourList::TakeLeftOut() { return MoveTemp(LeftOut); }
}
