// ThermalNeighbourList.cpp — see ThermalNeighbourList.h.
#include "CameraSensors/Segmentation/Thermal/ThermalNeighbourList.h"

#include "Async/ParallelFor.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneCaptureComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/StaticMesh.h"
#include "HAL/PlatformTime.h"
#include "Hash/CityHash.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "StaticMeshResources.h"
#include "Thermal/MeshSunTable.h"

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
        /** What stands still is joined by squares of ground this long, cm: a change costs the joining of one of them. */
        constexpr double CellSize_cm = 2000.0;
        /** A thing whose box is off by more than this somewhere, cm, has moved. */
        constexpr double Moved_cm = 1.0;
        /** Value sets that drifted by less than this, °C, since the cells were last asked are not worth asking about. */
        constexpr float AskAgain_C = 0.25f;
        /** Two temperatures that pass one of the limits of joining are taken to have passed it when they are this far past, °C, or a
         *  pair at the limit would be joined and parted for ever. */
        constexpr float PastLimit_C = 1.0f;
        /** So many pieces are joined again in one capture because temperatures drifted, and at least one cell: at dawn every cell's
         *  do. A number of pieces, not a time: a time would differ from run to run. */
        constexpr int32 DriftPieces = 300;
        /** From where a thing fills this much of the view, steradians, it is seen as the boxes of its mesh, not as one. */
        constexpr double InParts_sr = 0.02;
        /** What a piece reflects matters little for what may be joined, and every sensor should find the same: the air, rounded to this, °C. */
        constexpr float RoundAir_C = 5.0f;
        /** A sun that turned by less than this, degrees, throws the same shade. */
        constexpr double SameSun_deg = 0.25;
        /** A warm spot is listed when it is this much warmer than its side, °C. */
        constexpr float SpotRise_C = 3.0f;

        /** The triangles of each slot of a mesh, of its finest level of detail that is loaded. A mesh still being built is waited for:
         *  what the first list holds must not depend on how far the building was. */
        void SlotTriangles(const UMeshComponent& Mesh, TArray<double>& Out)
        {
            Out.Init(0.0, Mesh.GetNumMaterials());
            auto Count = [&Out](const int32 Slot, const uint32 Triangles) { if (Out.IsValidIndex(Slot)) { Out[Slot] += Triangles; } };
            if (const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(&Mesh))
            {
                const UStaticMesh* const Asset = Static->GetStaticMesh();
                const FStaticMeshRenderData* const Data = Asset ? Asset->GetRenderData() : nullptr;
                if (!Data || Data->LODResources.Num() == 0) { return; }
                for (const FStaticMeshSection& Section : Data->LODResources[0].Sections) { Count(Section.MaterialIndex, Section.NumTriangles); }
            }
            else if (const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(&Mesh))
            {
                const USkinnedAsset* const Asset = Skinned->GetSkinnedAsset();
                const FSkeletalMeshRenderData* const Data = Asset ? Asset->GetResourceForRendering() : nullptr;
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

        /** The most a box can throw as a shadow, cm2, times four as Fills_sr has it. */
        double MostShadow(const FVector& Half) { return 4.0 * FVector(Half.Y * Half.Z, Half.Z * Half.X, Half.X * Half.Y).Size(); }

        /** The most a box with that shadow can fill of the view when it is nowhere nearer than this, steradians. */
        double MostFills_sr(const double Shadow, const double Near)
        {
            return UE_DOUBLE_TWO_PI * (1.0 - Near / FMath::Sqrt(FMath::Max(Near * Near + Shadow / UE_DOUBLE_PI, 1.0e-6)));
        }

        /** Whether something within Bounds could lie under something within Room. */
        bool LiesUnder(const FBox& Bounds, const FBox& Room)
        {
            return Bounds.Min.X <= Room.Max.X && Bounds.Max.X >= Room.Min.X && Bounds.Min.Y <= Room.Max.Y && Bounds.Max.Y >= Room.Min.Y && Bounds.Min.Z <= Room.Max.Z;
        }

        FBox BoundsOf(const FBoxShape& Shape)
        {
            FVector Half = FVector::ZeroVector;
            for (int32 k = 0; k < 3; ++k) { Half += SideNormal(Shape, 2 * k + 1).GetAbs() * Shape.Half[k]; }
            return FBox(Shape.Centre - Half, Shape.Centre + Half);
        }

        FBoxShape ShapeOf(const FVector& Middle, const FVector& Half, const FTransform& World)
        {
            FBoxShape Out;
            Out.Centre = World.TransformPosition(Middle);
            Out.Turn = World.GetRotation();
            // A plane has no thickness, and a box of none has no measure of its own.
            Out.Half = (Half * World.GetScale3D().GetAbs()).ComponentMax(FVector(1.0));
            return Out;
        }

        /** How far apart two places of one box are, cm, where they are farthest apart: a long wall turned by a hair moves at its end. */
        double Apart_cm(const FBoxShape& A, const FBoxShape& B)
        {
            const FQuat Turn = A.Turn.Inverse() * B.Turn;
            const double Angle = 2.0 * FMath::Asin(FMath::Min(FVector(Turn.X, Turn.Y, Turn.Z).Size(), 1.0));
            return FVector::Dist(A.Centre, B.Centre) + Angle * A.Half.Size() + (A.Half - B.Half).GetAbs().GetMax();
        }

        uint64 Number(const int32 Component, const int32 Thing) { return static_cast<uint64>(static_cast<uint32>(Component)) << 32 | static_cast<uint32>(Thing); }

        uint64 HashOf(const void* const Data, const int64 Bytes) { return CityHash64(static_cast<const char*>(Data), static_cast<uint32>(Bytes)); }
        uint64 HashWith(const uint64 A, const uint64 B) { return CityHash128to64(Uint128_64(A, B)); }
        uint64 HashOf(const FBoxShape& Shape)
        {
            const double All[] = { Shape.Centre.X, Shape.Centre.Y, Shape.Centre.Z, Shape.Turn.X, Shape.Turn.Y, Shape.Turn.Z, Shape.Turn.W, Shape.Half.X, Shape.Half.Y, Shape.Half.Z };
            return HashOf(All, sizeof(All));
        }

        /** The grounds joined so far that a sensor still holds, by a hash of their pieces: the sensors of a world find each other's. */
        template <typename TGround> TMap<uint64, TWeakPtr<const TGround>>& Grounds()
        {
            static TMap<uint64, TWeakPtr<const TGround>> All;
            return All;
        }
        int64 GNumJoined = 0;

        float Apart_C(const FLooks& A, const FLooks& B) { return FMath::Max(FMath::Abs(A.Shade_C - B.Shade_C), FMath::Abs(A.Sun_C - B.Sun_C)); }

        /** Whether two temperatures' distance passed one of the limits of joining. */
        bool PassedLimit(const float Was, const float Is)
        {
            for (const float Limit : { JoinSpread_C, SwallowSpread_C })
            {
                if ((Was <= Limit) != (Is <= Limit) && FMath::Abs(Is - Limit) > PastLimit_C) { return true; }
            }
            return false;
        }

        void AddLine(TArray<FLineShare, TInlineAllocator<2>>& To, const FLineShare& More)
        {
            FLineShare* const Found = To.FindByPredicate([&More](const FLineShare& L) { return L.Line == More.Line && L.Column == More.Column; });
            if (Found) { Found->Share += More.Share; }
            else { To.Add(More); }
        }

        /** Whether a spot warms what is drawn with a line, as the picture has it (ThermalSide.ush, RsThermalHeatFromUse): not a given
         *  temperature, and of a spot for one material that one's column alone. @param OnlyColumn  FDrawnSpot::OnlyColumn. */
        bool Warms(const int32 OnlyColumn, const FLineShare& Part, const Branch::FLine& Line) { return !IsGiven(Line) && (OnlyColumn < 0 || Part.Column == OnlyColumn); }
    }

    int64 FNeighbourList::GetNumJoined() { return GNumJoined; }

    // --- The world's things ---------------------------------------------------------------------------------------------------------

    void FNeighbourList::Gather(TConstArrayView<FSource> Sources)
    {
        const double Start = FPlatformTime::Seconds();

        // The boxes of all new meshes at once: where no library holds them (an editor) they are worked out on all threads.
        TSet<const UStaticMesh*> NewMeshes;
        for (const FSource& Source : Sources)
        {
            const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(Source.Mesh.Get());
            if (Static && Static->GetStaticMesh() && !ComponentOf.Contains(Static)) { NewMeshes.Add(Static->GetStaticMesh()); }
        }
        MeshSun::PrepareBoxes(NewMeshes.Array());

        // The rows of each actor: parts of one actor with rows of their own stand inside one another's boxes (a windscreen in the
        // car's body), and the windscreen would mirror the body it sits in. So they give up their rows: a pixel that stands in a
        // box without a row does not meet it.
        TMap<const AActor*, int32> RowOfActor;
        for (const FSource& Source : Sources)
        {
            const UMeshComponent* const Mesh = Source.Mesh.Get();
            if (!Mesh) { continue; }
            int32& Row = RowOfActor.FindOrAdd(Mesh->GetOwner(), Source.Row);
            if (Row != Source.Row) { Row = 0; }
        }

        for (FComponent& Component : Components) { Component.bSeen = false; }
        for (const FSource& Source : Sources)
        {
            UMeshComponent* const Mesh = Source.Mesh.Get();
            if (!Mesh || Source.SlotLines.Num() == 0) { continue; }
            const int32* Found = ComponentOf.Find(Mesh);
            if (Found)
            {
                const FComponent& Was = Components[*Found];
                const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(Mesh);
                const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(Mesh);
                const UObject* Asset = nullptr;
                if (Static) { Asset = Static->GetStaticMesh(); }
                else if (Skinned) { Asset = Skinned->GetSkinnedAsset(); }
                if (Was.Asset != Asset || Was.bInUse != Source.bInUse) { Remove(*Found); Found = nullptr; }
            }
            if (!Found)
            {
                const int32 New = Components.Add(FComponent());
                TakeUp(Components[New], Source, *Mesh);
                Found = &ComponentOf.Add(Mesh, New);
            }
            FComponent& Component = Components[*Found];
            Component.bSeen = true;
            Component.Row = RowOfActor[Mesh->GetOwner()];
            if (Component.SlotLines != Source.SlotLines)
            {
                Component.SlotLines = Source.SlotLines;
                FindLines(Component, *Mesh);
                for (const FThing& Thing : Component.Things)
                {
                    if (Thing.bIn && !Thing.bAlone) { Cells[Thing.Cell]->bJoin = true; }
                }
            }
        }
        for (auto It = Components.CreateIterator(); It; ++It) { if (!It->bSeen) { Remove(It.GetIndex()); } }
        bChosen = false;   // rows and lines may be others
        GatherMs = 1000.0 * (FPlatformTime::Seconds() - Start);
    }

    void FNeighbourList::TakeUp(FComponent& Component, const FSource& Source, UMeshComponent& Mesh)
    {
        Component.Mesh = &Mesh;
        Component.Key = &Mesh;
        Component.Owner = Mesh.GetOwner();
        Component.bInUse = Source.bInUse;
        // Its number: from its name, so that a level gives the same list in every run.
        const FString Path = Mesh.GetPathName();
        Component.Name = HashOf(*Path, Path.Len() * sizeof(TCHAR));
        if (const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(&Mesh))
        {
            const UStaticMesh* const Asset = Static->GetStaticMesh();
            Component.Asset = Asset;
            Component.Kind = Mesh.IsA<UInstancedStaticMeshComponent>() ? EKind::Instances : EKind::Single;
            // The mesh's own box: a component's bounds may be stretched, and an instanced one's hold them all. A spline bends its mesh.
            if (!Asset || Mesh.IsA<USplineMeshComponent>()) { Component.Local = Mesh.CalcBounds(FTransform::Identity).GetBox(); }
            else
            {
                Component.Local = Asset->GetBoundingBox();
                Component.Boxes = MeshSun::ResolveBoxes(Asset);
                if (Component.Boxes) { Component.Filled = FilledShare(*Component.Boxes); }
            }
        }
        else
        {
            const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(&Mesh);
            Component.Asset = Skinned ? Skinned->GetSkinnedAsset() : nullptr;
            Component.Kind = Mesh.IsA<UInstancedSkinnedMeshComponent>() ? EKind::SkinnedInstances : EKind::Skinned;
            // Each of a crowd is a thing of its own: the component's bounds hold all of them.
            Component.Local = Component.Kind == EKind::SkinnedInstances && Skinned->GetSkinnedAsset()
                ? Skinned->GetSkinnedAsset()->GetBounds().GetBox() : Mesh.CalcBounds(FTransform::Identity).GetBox();
        }
        if (Component.Kind == EKind::Single || Component.Kind == EKind::Skinned)
        {
            FThing& Thing = Component.Things.AddDefaulted_GetRef();
            Thing.Id = Component.Name;
            Thing.bAlone = Component.bInUse || Component.Kind == EKind::Skinned;
        }
    }

    void FNeighbourList::FindLines(FComponent& Component, const UMeshComponent& Mesh)
    {
        // Each slot counts by the surface it covers; where that is not known, by its triangles.
        TArray<double> Areas;
        auto Share = [&Component](TConstArrayView<double> Of, FLines& Out)
        {
            Out.Reset();
            double All = 0.0;
            for (const TPair<int32, Branch::FCell>& Slot : Component.SlotLines) { All += Of.IsValidIndex(Slot.Key) ? Of[Slot.Key] : 0.0; }
            for (const TPair<int32, Branch::FCell>& Slot : Component.SlotLines)
            {
                const double Part = All <= 0.0 ? 1.0 / Component.SlotLines.Num() : Of.IsValidIndex(Slot.Key) ? Of[Slot.Key] / All : 0.0;
                if (Part > 0.0) { AddLine(Out, FLineShare{ Slot.Value.Line, static_cast<float>(Part), Component.bInUse ? Slot.Value.Column : 0 }); }
            }
        };
        Component.PartLines.Reset();
        const bool bAreas = Component.Boxes && (*Component.Boxes)[0].SlotAreas.Num() > 0;
        if (bAreas) { for (const float A : (*Component.Boxes)[0].SlotAreas) { Areas.Add(A); } }
        else { SlotTriangles(Mesh, Areas); }
        Share(Areas, Component.Lines);
        for (int32 p = 1; Component.Boxes && p < Component.Boxes->Num(); ++p)
        {
            FLines& Part = Component.PartLines.AddDefaulted_GetRef();
            if (!bAreas) { Part = Component.Lines; continue; }
            Areas.Reset();
            for (const float A : (*Component.Boxes)[p].SlotAreas) { Areas.Add(A); }
            Share(Areas, Part);
        }
        Component.Looks = KindOf(Component.Lines);
    }

    int32 FNeighbourList::KindOf(const FLines& Lines)
    {
        FLines Sorted = Lines;
        Sorted.Sort([](const FLineShare& A, const FLineShare& B) { return A.Line != B.Line ? A.Line < B.Line : A.Column < B.Column; });
        uint64 Hash = 0;
        for (const FLineShare& Line : Sorted) { Hash = HashWith(Hash, HashWith(static_cast<uint64>(Line.Line), HashOf(&Line.Share, sizeof(float)))); }
        TArray<int32, TInlineAllocator<1>>& Same = KindOfHash.FindOrAdd(Hash);
        for (const int32 k : Same) { if (Kinds[k].Lines == Sorted) { return k; } }
        Same.Add(Kinds.Num());
        FLookKind& Kind = Kinds.AddDefaulted_GetRef();
        Kind.Lines = MoveTemp(Sorted);
        return Kinds.Num() - 1;
    }

    bool FNeighbourList::PlaceOf(const FComponent& Component, const int32 Instance, FTransform& Out)
    {
        const UMeshComponent* const Mesh = Component.Mesh.Get();
        if (!Mesh) { return false; }
        if (Component.Kind == EKind::Instances) { return CastChecked<UInstancedStaticMeshComponent>(Mesh)->GetInstanceTransform(Instance, Out, /*bWorldSpace=*/true); }
        if (Component.Kind == EKind::SkinnedInstances)
        {
            const TArray<FSkinnedMeshInstanceData>& All = CastChecked<UInstancedSkinnedMeshComponent>(Mesh)->GetInstanceData();
            if (!All.IsValidIndex(Instance)) { return false; }
            Out = FTransform(All[Instance].Transform) * Mesh->GetComponentTransform();
            return true;
        }
        Out = Mesh->GetComponentTransform();
        return true;
    }

    void FNeighbourList::FindListed(const USceneCaptureComponent* const Capture)
    {
        // The lists, thousands long where a sensor leaves much out, are read into sets once, and again when they changed.
        uint64 Hash = 1;
        const bool bNowShowOnly = Capture && Capture->PrimitiveRenderMode == ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
        if (Capture)
        {
            auto Add = [&Hash](const auto& List) { Hash = HashWith(Hash, HashWith(static_cast<uint64>(List.Num()), HashOf(List.GetData(), List.Num() * List.GetTypeSize()))); };
            Add(Capture->HiddenComponents);
            Add(Capture->HiddenActors);
            if (bNowShowOnly) { Add(Capture->ShowOnlyComponents); Add(Capture->ShowOnlyActors); }
        }
        if (Hash == ListsHash && bNowShowOnly == bShowOnly) { return; }
        ListsHash = Hash;
        bShowOnly = bNowShowOnly;
        Hidden.Reset();
        ShownOnly.Reset();
        if (!Capture) { return; }
        for (const TWeakObjectPtr<UPrimitiveComponent>& One : Capture->HiddenComponents) { Hidden.Add(One.Get()); }
        for (const TObjectPtr<AActor>& One : Capture->HiddenActors) { Hidden.Add(One); }
        Hidden.Remove(nullptr);
        if (!bShowOnly) { return; }
        for (const TWeakObjectPtr<UPrimitiveComponent>& One : Capture->ShowOnlyComponents) { ShownOnly.Add(One.Get()); }
        for (const TObjectPtr<AActor>& One : Capture->ShowOnlyActors) { ShownOnly.Add(One); }
        ShownOnly.Remove(nullptr);
    }

    FNeighbourList::FSighting FNeighbourList::LookAt(const FComponent& Component) const
    {
        FSighting Out;
        const UMeshComponent* const Mesh = Component.Mesh.Get();
        if (!Mesh) { return Out; }
        Out.bAlive = true;
        // What the capture draws, by the engine's own answer: visible, its actor and the actor it is a child of not hidden, not
        // hidden from captures, on no hidden list, and on the show-only list where the capture draws one.
        const AActor* const Owner = Mesh->GetOwner();
        Out.bShown = Mesh->IsRegistered() && !Mesh->IsEditorOnly() && Mesh->ShouldRender() && !Mesh->bHiddenInSceneCapture
            && !Hidden.Contains(Mesh) && !Hidden.Contains(Owner) && (!bShowOnly || ShownOnly.Contains(Mesh) || ShownOnly.Contains(Owner));
        if (!Out.bShown) { return Out; }
        const FTransform& World = Mesh->GetComponentTransform();
        Out.bMoved = !(World.GetLocation() == Component.World.GetLocation() && World.GetRotation() == Component.World.GetRotation() && World.GetScale3D() == Component.World.GetScale3D());
        // An instance added, taken away or moved tells nobody: all of them, as bytes.
        if (Component.Kind == EKind::Instances)
        {
            const TArray<FInstancedStaticMeshInstanceData>& All = CastChecked<UInstancedStaticMeshComponent>(Mesh)->PerInstanceSMData;
            Out.InstancesHash = HashWith(static_cast<uint64>(All.Num()), HashOf(All.GetData(), All.Num() * All.GetTypeSize()));
        }
        else if (Component.Kind == EKind::SkinnedInstances)
        {
            const TArray<FSkinnedMeshInstanceData>& All = CastChecked<UInstancedSkinnedMeshComponent>(Mesh)->GetInstanceData();
            Out.InstancesHash = HashWith(static_cast<uint64>(All.Num()), HashOf(All.GetData(), All.Num() * All.GetTypeSize()));
        }
        return Out;
    }

    void FNeighbourList::LookAround(const FCapture& In)
    {
        FindListed(In.Capture);
        // Side by side, each stretch noting what it found changed; then one after another, in the components' order.
        constexpr int32 Stretch = 64;
        TArray<TArray<TPair<int32, FSighting>>> Changed;
        Changed.SetNum(FMath::DivideAndRoundUp(Components.GetMaxIndex(), Stretch));
        ParallelFor(TEXT("RsMirrorLook"), Changed.Num(), 1, [this, &Changed](const int32 s)
        {
            for (int32 i = s * Stretch; i < FMath::Min((s + 1) * Stretch, Components.GetMaxIndex()); ++i)
            {
                if (!Components.IsValidIndex(i)) { continue; }
                const FComponent& Component = Components[i];
                const FSighting Now = LookAt(Component);
                const bool bSame = Now.bAlive && Now.bShown == Component.bShown
                    && (!Now.bShown || (!Now.bMoved && Now.InstancesHash == Component.InstancesHash && Component.Kind != EKind::Skinned));
                if (!bSame) { Changed[s].Emplace(i, Now); }
            }
        });

        for (const TArray<TPair<int32, FSighting>>& Some : Changed) { for (const TPair<int32, FSighting>& One : Some) { Follow(One.Key, One.Value); } }
    }

    void FNeighbourList::Follow(const int32 c, const FSighting& Now)
    {
        if (!Now.bAlive) { Remove(c); return; }
        FComponent& Component = Components[c];
        if (!Now.bShown)
        {
            if (Component.bShown) { for (int32 t = 0; t < Component.Things.Num(); ++t) { Leave(c, t); } }
            Component.bShown = false;
            return;
        }
        const bool bAppeared = !Component.bShown, bInstanced = Component.Kind == EKind::Instances || Component.Kind == EKind::SkinnedInstances;
        Component.bShown = true;
        // First which instance is which, or a component that moved would give a thing another one's place.
        if (bInstanced && (bAppeared || Now.InstancesHash != Component.InstancesHash)) { FollowInstances(c, Now.InstancesHash); }
        if (Now.bMoved || bAppeared || Component.Kind == EKind::Skinned)
        {
            const UMeshComponent* const Mesh = Component.Mesh.Get();
            Component.World = Mesh->GetComponentTransform();
            if (Component.Kind == EKind::Skinned) { Component.Local = Mesh->CalcBounds(FTransform::Identity).GetBox(); }
            FTransform Place;
            for (int32 t = 0; t < Component.Things.Num(); ++t)
            {
                if (bInstanced && Component.Things[t].Instance == INDEX_NONE) { continue; }
                if (PlaceOf(Component, Component.Things[t].Instance, Place)) { TakePlace(c, t, Place); }
            }
        }
    }

    void FNeighbourList::TakePlace(const int32 c, const int32 t, const FTransform& World)
    {
        FComponent& Component = Components[c];
        FThing& Thing = Component.Things[t];
        const FBoxShape Shape = ShapeOf(Component.Local.GetCenter(), Component.Local.GetExtent(), World);
        const double Length = 2.0 * Shape.Half.GetMax();
        const bool bFits = Component.Local.IsValid && Length >= Smallest_cm && Length <= Largest_cm;
        if (Thing.bIn && Thing.bAlone && bFits)
        {
            bChosen &= Thing.Shape.Centre == Shape.Centre && Thing.Shape.Half == Shape.Half && Thing.Shape.Turn == Shape.Turn;
            Thing.Shape = Shape;
            return;
        }
        if (Thing.bIn && bFits && Apart_cm(Thing.Shape, Shape) <= Moved_cm) { return; }   // it stays joined where it was
        if (Thing.bIn)
        {
            Leave(c, t);
            Thing.bAlone = true;   // what moved once will move again: joining it would join the ground it crosses at every capture
        }
        Thing.Shape = Shape;
        Thing.bFits = bFits;
        Enter(c, t);   // also one that did not fit when it was first seen: a thing scaled up from nothing, an instance out of a pool
    }

    void FNeighbourList::FollowInstances(const int32 c, const uint64 Hash)
    {
        FComponent& Component = Components[c];
        const UMeshComponent* const Mesh = Component.Mesh.Get();
        Component.InstancesHash = Hash;
        Component.Free.Append(Component.Freed);   // no cell names them any more
        Component.Freed.Reset();
        const uint8* Data = nullptr;
        int64 Step = 0;
        int32 Num = 0;
        if (Component.Kind == EKind::Instances)
        {
            const TArray<FInstancedStaticMeshInstanceData>& All = CastChecked<UInstancedStaticMeshComponent>(Mesh)->PerInstanceSMData;
            Data = reinterpret_cast<const uint8*>(All.GetData());
            Step = All.GetTypeSize();
            Num = All.Num();
        }
        else
        {
            const TArray<FSkinnedMeshInstanceData>& All = CastChecked<UInstancedSkinnedMeshComponent>(Mesh)->GetInstanceData();
            Data = reinterpret_cast<const uint8*>(All.GetData());
            Step = All.GetTypeSize();
            Num = All.Num();
        }
        const int64 PlaceBytes = Component.Kind == EKind::Instances ? Step : static_cast<int64>(sizeof(FTransform3f));
        if (Num > MostInstances) { NumInCrowds += Num; Num = 0; }

        // Which instance is which: an instance taken away hands its number to another, so it is known by its place. One that is in
        // no place known before has moved when the thing of its number is gone too, else it is new.
        TArray<uint64> Places;
        Places.SetNumUninitialized(Num);
        for (int32 i = 0; i < Num; ++i) { Places[i] = HashOf(Data + i * Step, PlaceBytes); }
        const TArray<int32> Was = MoveTemp(Component.ThingOf);
        Component.ThingOf.Init(INDEX_NONE, Num);
        TMultiMap<uint64, int32> Lost;
        for (int32 i = 0; i < Was.Num(); ++i)
        {
            if (i < Num && Component.Things[Was[i]].Place == Places[i]) { Component.ThingOf[i] = Was[i]; }
            else { Lost.Add(Component.Things[Was[i]].Place, Was[i]); }
        }
        TArray<int32> Unknown;
        for (int32 i = 0; i < Num; ++i)
        {
            if (Component.ThingOf[i] != INDEX_NONE) { continue; }
            if (const int32* const Found = Lost.Num() > 0 ? Lost.Find(Places[i]) : nullptr)
            {
                const int32 t = *Found;
                Component.ThingOf[i] = t;
                Component.Things[t].Instance = i;
                Lost.RemoveSingle(Places[i], t);
            }
            else { Unknown.Add(i); }
        }
        FTransform Place;
        for (const int32 i : Unknown)
        {
            const int32 Old = i < Was.Num() && Lost.FindPair(Component.Things[Was[i]].Place, Was[i]) ? Was[i] : INDEX_NONE;
            int32 t = Old;
            if (Old != INDEX_NONE) { Lost.RemoveSingle(Component.Things[Old].Place, Old); }
            else if (Component.Free.Num() > 0) { t = Component.Free.Pop(EAllowShrinking::No); Component.Things[t] = FThing(); }
            else { t = Component.Things.AddDefaulted(); }
            FThing& Thing = Component.Things[t];
            Component.ThingOf[i] = t;
            Thing.Instance = i;
            Thing.Place = Places[i];
            if (!PlaceOf(Component, i, Place)) { continue; }
            if (Old == INDEX_NONE)
            {
                Thing.Id = HashWith(Component.Name, Places[i]);
                Thing.bAlone = Component.bInUse || Component.Kind == EKind::SkinnedInstances;
            }
            TakePlace(c, t, Place);
        }
        for (const TPair<uint64, int32>& Gone : Lost)
        {
            Leave(c, Gone.Value);
            Component.Things[Gone.Value].Instance = INDEX_NONE;
            Component.Freed.Add(Gone.Value);
        }
    }

    void FNeighbourList::Enter(const int32 c, const int32 t)
    {
        FComponent& Component = Components[c];
        FThing& Thing = Component.Things[t];
        const bool bGone = (Component.Kind == EKind::Instances || Component.Kind == EKind::SkinnedInstances) && Thing.Instance == INDEX_NONE;
        if (Thing.bIn || bGone || !Thing.bFits) { return; }
        Thing.bIn = true;
        bChosen = false;
        if (Thing.bAlone) { Alone.Add(Number(c, t)); return; }
        Thing.Cell = FIntPoint(FMath::FloorToInt32(Thing.Shape.Centre.X / CellSize_cm), FMath::FloorToInt32(Thing.Shape.Centre.Y / CellSize_cm));
        TUniquePtr<FCell>& Cell = Cells.FindOrAdd(Thing.Cell);
        if (!Cell) { Cell = MakeUnique<FCell>(); }
        Cell->Members.Add(FRef{ c, t });
        Cell->bJoin = true;
    }

    void FNeighbourList::Leave(const int32 c, const int32 t)
    {
        FThing& Thing = Components[c].Things[t];
        if (!Thing.bIn) { return; }
        Thing.bIn = false;
        bChosen = false;
        if (Thing.bAlone) { Alone.Remove(Number(c, t)); }
        else { Cells[Thing.Cell]->bJoin = true; }   // the cell lets go of it when it is joined, in this capture
    }

    void FNeighbourList::Remove(const int32 c)
    {
        TSet<FIntPoint> Touched;
        for (int32 t = 0; t < Components[c].Things.Num(); ++t)
        {
            const FThing& Thing = Components[c].Things[t];
            if (Thing.bIn && !Thing.bAlone) { Touched.Add(Thing.Cell); }
            Leave(c, t);
        }
        // Its number goes to another component, so no cell may keep it.
        for (const FIntPoint& Key : Touched) { Cells[Key]->Members.RemoveAll([c](const FRef& Ref) { return Ref.Component == c; }); }
        ComponentOf.Remove(Components[c].Key);
        Components.RemoveAt(c);
    }

    // --- The joining ----------------------------------------------------------------------------------------------------------------

    void FNeighbourList::LookAtLines(const FCapture& In)
    {
        // How warm each value set looks from the side, in shade and with the sun on it. Without the sensor's band: a joined piece of
        // ground is every sensor's.
        const FVector Level = FVector(In.Sun.Toward.X, In.Sun.Toward.Y, 0.0).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
        const float Around_C = RoundAir_C * FMath::RoundToFloat(In.Air_C / RoundAir_C);
        const int32 Num = In.Values.Num() / Branch::LineFloats;
        LooksOfLine.SetNum(Num);
        for (int32 i = 0; i < Num; ++i)
        {
            const Branch::FLine& Line = *LineAt(In.Values, i);
            auto Look = [&](const float Lit) { return FMath::Lerp(Around_C, SideTemperature_C(Line, Level, In.Sun, Lit), FMath::Clamp(Line.V[0], 0.0f, 1.0f)); };
            LooksOfLine[i] = FLooks{ Look(0.0f), Look(1.0f) };
        }
        for (FLookKind& Kind : Kinds) { Kind.Now = LooksOf(Kind.Lines); }
    }

    FLooks FNeighbourList::LooksOf(const FLines& Lines) const
    {
        FLooks Out;
        for (const FLineShare& Line : Lines)
        {
            if (!LooksOfLine.IsValidIndex(Line.Line)) { continue; }
            Out.Shade_C += Line.Share * LooksOfLine[Line.Line].Shade_C;
            Out.Sun_C += Line.Share * LooksOfLine[Line.Line].Sun_C;
        }
        return Out;
    }

    void FNeighbourList::FindDrift(const FCapture& In)
    {
        bool bAsk = LooksAsked.Num() != LooksOfLine.Num();
        for (int32 i = 0; !bAsk && i < LooksOfLine.Num(); ++i) { bAsk = Apart_C(LooksOfLine[i], LooksAsked[i]) > AskAgain_C; }
        if (bAsk)
        {
            LooksAsked = LooksOfLine;
            for (TPair<FIntPoint, TUniquePtr<FCell>>& Pair : Cells)
            {
                // The pieces' mean moves with them, whatever it does. What needs another joining is two of them that grew apart, or
                // together, past a limit.
                FCell& Cell = *Pair.Value;
                for (int32 a = 0; !Cell.bJoin && !Cell.bDrifted && a < Cell.Looks.Num(); ++a)
                {
                    const FLooks& NowA = Kinds[Cell.Looks[a].Key].Now;
                    for (int32 b = 0; b < a; ++b)
                    {
                        if (!PassedLimit(Apart_C(Cell.Looks[a].Value, Cell.Looks[b].Value), Apart_C(NowA, Kinds[Cell.Looks[b].Key].Now))) { continue; }
                        Cell.bDrifted = true;
                        break;
                    }
                }
            }
        }
        TArray<TPair<double, FIntPoint>> Turn;   // the nearest first
        for (const TPair<FIntPoint, TUniquePtr<FCell>>& Pair : Cells)
        {
            if (!Pair.Value->bDrifted || Pair.Value->bJoin) { continue; }
            const FVector2D Off = FVector2D(In.Camera) / CellSize_cm - FVector2D(Pair.Key.X + 0.5, Pair.Key.Y + 0.5);
            Turn.Emplace(Off.SizeSquared(), Pair.Key);
        }
        Turn.Sort([](const TPair<double, FIntPoint>& A, const TPair<double, FIntPoint>& B)
        {
            return A.Key != B.Key ? A.Key < B.Key : A.Value.X != B.Value.X ? A.Value.X < B.Value.X : A.Value.Y < B.Value.Y;
        });
        int32 Num = 0;
        for (const TPair<double, FIntPoint>& One : Turn)
        {
            FCell& Cell = *Cells[One.Value];
            Num += Cell.Members.Num();
            if (Num > DriftPieces && Num > Cell.Members.Num()) { break; }
            Cell.bJoin = true;
        }
    }

    void FNeighbourList::JoinCells(const FCapture& In)
    {
        struct FWork
        {
            FIntPoint Key = FIntPoint::ZeroValue;
            FCell* Cell = nullptr;
            TArray<FPiece> Pieces;
            uint64 Hash = 0, Check = 0;
            TSharedPtr<FGround> New;
            TSharedPtr<const FGround> Was;   // its ground and what was known of it before
            TArray<FCell::FOpen> WasOpen;
            FBox Changed = FBox(ForceInit);   // round the boxes that are gone and the new ones
        };
        TArray<FWork> Work;
        for (TPair<FIntPoint, TUniquePtr<FCell>>& Pair : Cells)
        {
            if (Pair.Value->bJoin) { FWork& One = Work.AddDefaulted_GetRef(); One.Key = Pair.Key; One.Cell = Pair.Value.Get(); }
        }
        if (Work.Num() == 0) { return; }
        bChosen = false;

        ParallelFor(TEXT("RsMirrorPieces"), Work.Num(), 1, [this, &Work](const int32 w)
        {
            FWork& One = Work[w];
            FCell& Cell = *One.Cell;
            Cell.Members.RemoveAll([this, &One](const FRef& Ref)
            {
                const FThing& Thing = Components[Ref.Component].Things[Ref.Thing];
                return !Thing.bIn || Thing.bAlone || Thing.Cell != One.Key;
            });
            TArray<FPiece> Pieces;
            Pieces.Reserve(Cell.Members.Num());
            Cell.Looks.Reset();
            TSet<int32> Seen;
            for (const FRef& Ref : Cell.Members)
            {
                const FComponent& Component = Components[Ref.Component];
                const FThing& Thing = Component.Things[Ref.Thing];
                FPiece& Piece = Pieces.AddDefaulted_GetRef();
                Piece.Shape = Thing.Shape;
                Piece.Id = Thing.Id;
                Piece.Looks = Kinds[Component.Looks].Now;
                if (Component.Boxes) { Piece.Solid = (*Component.Boxes)[0].Solid; }
                Piece.Filled = Component.Filled;
                bool bKnown = false;
                Seen.Add(Component.Looks, &bKnown);
                if (!bKnown) { Cell.Looks.Emplace(Component.Looks, Piece.Looks); }
            }
            // In the order of the joining: then the pieces' places in the result are any sensor's.
            const TArray<int32> Order = JoinOrder(Pieces);
            TArray<FRef> Members;
            Members.Reserve(Order.Num());
            One.Pieces.Reserve(Order.Num());
            TArray<double> Bytes;
            Bytes.Reserve(17 * Order.Num());
            for (const int32 i : Order)
            {
                const FPiece& Piece = Pieces[i];
                One.Pieces.Add(Piece);
                Members.Add(Cell.Members[i]);
                const FVector& C = Piece.Shape.Centre;
                const FQuat& Q = Piece.Shape.Turn;
                const FVector& H = Piece.Shape.Half;
                double Id = 0.0;
                static_assert(sizeof(Id) == sizeof(Piece.Id));
                FMemory::Memcpy(&Id, &Piece.Id, sizeof(Id));
                Bytes.Append({ C.X, C.Y, C.Z, Q.X, Q.Y, Q.Z, Q.W, H.X, H.Y, H.Z, static_cast<double>(Piece.Looks.Shade_C), static_cast<double>(Piece.Looks.Sun_C),
                               static_cast<double>(Piece.Solid.X), static_cast<double>(Piece.Solid.Y), static_cast<double>(Piece.Solid.Z), static_cast<double>(Piece.Filled), Id });
            }
            Cell.Members = MoveTemp(Members);
            const char* const Data = reinterpret_cast<const char*>(Bytes.GetData());
            const uint32 Num = static_cast<uint32>(Bytes.Num() * sizeof(double));
            One.Hash = CityHash64(Data, Num);
            One.Check = CityHash64WithSeed(Data, Num, 0x9ae16a3b2f90404full);
        });

        TArray<int32> ToJoin;
        TMap<uint64, TWeakPtr<const FGround>>& Known = Grounds<FGround>();
        for (int32 w = 0; w < Work.Num(); ++w)
        {
            FWork& One = Work[w];
            One.Was = MoveTemp(One.Cell->Ground);
            One.WasOpen = MoveTemp(One.Cell->Open);
            One.Cell->Ground.Reset();
            if (One.Cell->Members.Num() == 0) { continue; }
            const TWeakPtr<const FGround>* const Found = Known.Find(One.Hash);
            const TSharedPtr<const FGround> Same = Found ? Found->Pin() : nullptr;
            if (Same && Same->Check == One.Check) { One.Cell->Ground = Same; continue; }
            One.New = MakeShared<FGround>();
            ToJoin.Add(w);
        }
        ParallelFor(TEXT("RsMirrorJoin"), ToJoin.Num(), 1, [&Work, &ToJoin](const int32 i)
        {
            FWork& One = Work[ToJoin[i]];
            One.New->Boxes = Join(One.Pieces);
            One.New->Check = One.Check;
            for (const FJoined& Box : One.New->Boxes) { One.New->Bounds += BoundsOf(Box.Shape); }
        });
        GNumJoined += ToJoin.Num();
        for (const int32 w : ToJoin)
        {
            Work[w].Cell->Ground = Work[w].New;
            Known.Add(Work[w].Hash, Work[w].Cell->Ground);
        }
        for (auto It = Known.CreateIterator(); It; ++It) { if (!It.Value().IsValid()) { It.RemoveCurrent(); } }

        ParallelFor(TEXT("RsMirrorLines"), Work.Num(), 1, [this, &Work](const int32 w)
        {
            // Most boxes of a piece of ground are the same after one of its pieces moved: they stay what they were found to be, ground or
            // not, and only the others may lie under something that asks again.
            FWork& One = Work[w];
            if (One.Cell->Ground) { AddUpLines(*One.Cell); }
            TMap<uint64, int32> Before;
            if (One.Was) { for (int32 b = 0; b < One.Was->Boxes.Num(); ++b) { Before.Add(HashOf(One.Was->Boxes[b].Shape), b); } }
            for (int32 b = 0; One.Cell->Ground && b < One.Cell->Ground->Boxes.Num(); ++b)
            {
                const FBoxShape& Shape = One.Cell->Ground->Boxes[b].Shape;
                int32 Same = INDEX_NONE;
                if (Before.RemoveAndCopyValue(HashOf(Shape), Same)) { One.Cell->Open[b] = One.WasOpen[Same]; }
                else { One.Changed += BoundsOf(Shape); }
            }
            for (const TPair<uint64, int32>& Gone : Before) { One.Changed += BoundsOf(One.Was->Boxes[Gone.Value].Shape); }
        });
        for (FWork& One : Work)
        {
            if (!One.Cell->Ground) { Cells.Remove(One.Key); continue; }
            One.Cell->bJoin = One.Cell->bDrifted = false;
        }
        TArray<FBox> Changed;
        for (const FWork& One : Work) { if (One.Changed.IsValid) { Changed.Add(One.Changed); } }
        AskAgainOver(Changed);
    }

    void FNeighbourList::AskAgainOver(TConstArrayView<FBox> Changed)
    {
        for (const TPair<FIntPoint, TUniquePtr<FCell>>& Pair : Cells)
        {
            FCell& Cell = *Pair.Value;
            TArray<const FBox*, TInlineAllocator<16>> Under;
            for (const FBox& One : Changed) { if (LiesUnder(One, Cell.Ground->Bounds)) { Under.Add(&One); } }
            for (int32 b = 0; Under.Num() > 0 && b < Cell.Open.Num(); ++b)
            {
                if (!Cell.Open[b].bKnown) { continue; }
                const FBox Room = BoundsOf(Cell.Ground->Boxes[b].Shape);
                Cell.Open[b].bKnown = !Under.ContainsByPredicate([&Room](const FBox* const One) { return LiesUnder(*One, Room); });
            }
        }
    }

    void FNeighbourList::FindFloorsAlone()
    {
        TArray<uint64> Order = Alone.Array();
        Order.Sort();
        TArray<FBoxShape> Now;
        for (const uint64 One : Order)
        {
            const FBoxShape& Shape = Components[static_cast<int32>(One >> 32)].Things[static_cast<int32>(One & 0xffffffffu)].Shape;
            if (IsFlat(Shape)) { Now.Add(Shape); }
        }
        auto Same = [](const FBoxShape& A, const FBoxShape& B) { return A.Centre == B.Centre && A.Half == B.Half && A.Turn == B.Turn; };
        TArray<FBox> Changed;
        for (int32 i = 0; i < FMath::Max(Now.Num(), FloorsAlone.Num()); ++i)
        {
            if (Now.IsValidIndex(i) && FloorsAlone.IsValidIndex(i) && Same(Now[i], FloorsAlone[i])) { continue; }
            if (Now.IsValidIndex(i)) { Changed.Add(BoundsOf(Now[i])); }
            if (FloorsAlone.IsValidIndex(i)) { Changed.Add(BoundsOf(FloorsAlone[i])); }
        }
        FloorsAlone = MoveTemp(Now);
        if (Changed.Num() > 0) { AskAgainOver(Changed); }
    }

    void FNeighbourList::AddUpLines(FCell& Cell)
    {
        const TArray<FJoined>& Boxes = Cell.Ground->Boxes;
        Cell.Lines.SetNum(Boxes.Num());
        Cell.MadeOf.Reset();
        Cell.MadeOf.SetNum(Boxes.Num());
        Cell.Sides.SetNum(Boxes.Num());
        Cell.Order.SetNum(Boxes.Num());
        Cell.Open.Init(FCell::FOpen(), Boxes.Num());
        for (int32 b = 0; b < Boxes.Num(); ++b)
        {
            // Each piece counts by its own surface: a bolt of many triangles is not the wall it sits in.
            FLines& Lines = Cell.Lines[b];
            Lines.Reset();
            double All = 0.0;
            // A thousand stones are one component's. Added up in the pieces' order, which is the same whatever order the world lists its
            // objects in, and so to the last bit.
            TMap<int32, double> OfComponent;
            struct FOfKind { double Area = 0.0; bool bLarge = false; };
            TMap<int32, FOfKind> OfKind;
            for (const int32 i : Boxes[b].Pieces)
            {
                const FRef& Ref = Cell.Members[i];
                const FVector& Half = Components[Ref.Component].Things[Ref.Thing].Shape.Half;
                const double Area = Surface(Half);
                All += Area;
                OfComponent.FindOrAdd(Ref.Component) += Area;
                FOfKind& Kind = OfKind.FindOrAdd(Components[Ref.Component].Looks);
                Kind.Area += Area;
                Kind.bLarge |= 2.0 * Half.GetMax() >= InsetSize_cm;
            }
            for (const TPair<int32, FOfKind>& Kind : OfKind)
            {
                FMadeOf& One = Cell.MadeOf[b].AddDefaulted_GetRef();
                One.Kind = Kind.Key;
                One.Share = static_cast<float>(Kind.Value.Area / All);
                One.Area = Kind.Value.Area;
                One.bLarge = Kind.Value.bLarge;
            }
            for (const TPair<int32, double>& Pair : OfComponent)
            {
                for (const FLineShare& Line : Components[Pair.Key].Lines) { AddLine(Lines, FLineShare{ Line.Line, static_cast<float>(Pair.Value / All) * Line.Share }); }
            }
            Cell.Sides[b] = MostShadow(Boxes[b].Shape.Half);
            Cell.Order[b] = b;
            Cell.Open[b].bFlat = IsFlat(Boxes[b].Shape);
        }
        Cell.Order.Sort([&Cell](const int32 A, const int32 B) { return Cell.Sides[A] != Cell.Sides[B] ? Cell.Sides[A] > Cell.Sides[B] : A < B; });
    }

    // --- The list -------------------------------------------------------------------------------------------------------------------

    bool FNeighbourList::IsGround(const FCapture& In, const FBoxShape& Shape, FCell::FOpen& Known) const
    {
        if (!Known.bFlat || Shape.Centre.Z >= In.Camera.Z) { return false; }
        if (Known.bKnown) { return !Known.bOpen; }
        Known.bKnown = true;
        const FBox Room = BoundsOf(Shape);
        TArray<const FCell*, TInlineAllocator<16>> Under;
        for (const TPair<FBox, FCell*>& Pair : Rooms)
        {
            if (LiesUnder(Pair.Key, Room)) { Under.Add(Pair.Value); }
        }
        TArray<const FBoxShape*, TInlineAllocator<64>> Below;
        auto Look = [&](const FBoxShape& Other)
        {
            const double Reach = Other.Half.Size();
            const FVector& C = Other.Centre;
            if (C.X - Reach > Room.Max.X || C.X + Reach < Room.Min.X || C.Y - Reach > Room.Max.Y || C.Y + Reach < Room.Min.Y || C.Z - Reach > Room.Max.Z) { return; }
            if (C == Shape.Centre && Other.Half == Shape.Half) { return; }   // itself
            Below.Add(&Other);
        };
        for (const FCell* const Cell : Under) { for (const FJoined& Box : Cell->Ground->Boxes) { Look(Box.Shape); } }
        for (const FBoxShape& Floor : FloorsAlone) { Look(Floor); }
        Known.bOpen = IsOpenUnder(Shape, [&](const FVector& From, double& OutTop)
        {
            bool bFound = In.Terrain(From, OutTop);
            for (const FBoxShape* const Box : Below)
            {
                const FVector At = Box->Turn.UnrotateVector(From - Box->Centre).GetAbs();
                double Top = From.Z;   // the point is in it: nothing is open there
                if ((At.X > Box->Half.X || At.Y > Box->Half.Y || At.Z > Box->Half.Z) && !TopUnder(*Box, From, Top)) { continue; }
                OutTop = bFound ? FMath::Max(OutTop, Top) : Top;
                bFound = true;
            }
            return bFound;
        });
        return !Known.bOpen;
    }

    void FNeighbourList::OfferThing(const FCapture& In, FChooser& Chooser, TArray<FOffered>& Offered, const FRef Ref)
    {
        const FComponent& Component = Components[Ref.Component];
        const FThing& Thing = Component.Things[Ref.Thing];
        const double Fills = Fills_sr(Thing.Shape, In.Camera);
        const bool bParts = Component.Boxes && Component.Boxes->Num() > 2 && Fills * (HeldInParts.Contains(Thing.Id) ? Holding : 1.0) > InParts_sr;
        FTransform World;
        if (!bParts || !PlaceOf(Component, Thing.Instance, World))
        {
            const FVector3f Solid = Component.Boxes ? (*Component.Boxes)[0].Solid : FVector3f::OneVector;
            Chooser.Offer(Thing.Shape, Solid, Thing.Id, Offered.Add(FOffered{ nullptr, INDEX_NONE, Ref }));
            return;
        }
        HeldInParts.Add(Thing.Id);
        for (int32 p = 1; p < Component.Boxes->Num(); ++p)
        {
            const FRsMeshBox& Box = (*Component.Boxes)[p];
            Chooser.Offer(ShapeOf(FVector(Box.Centre), FVector(Box.Half), World), Box.Solid, HashWith(Thing.Id, static_cast<uint64>(p)), Offered.Add(FOffered{ nullptr, INDEX_NONE, Ref, p }));
        }
    }

    void FNeighbourList::Choose(const FCapture& In)
    {
        if (bChosen && ChosenFrom == In.Camera) { return; }
        bChosen = true;
        ChosenFrom = In.Camera;
        Rooms.Reset();
        for (const TPair<FIntPoint, TUniquePtr<FCell>>& Pair : Cells) { Rooms.Emplace(Pair.Value->Ground->Bounds, Pair.Value.Get()); }
        FindFloorsAlone();
        FChooser Chooser(In.Camera);
        TArray<FOffered> Offered;
        for (const uint64 One : Alone)
        {
            const FRef Ref{ static_cast<int32>(One >> 32), static_cast<int32>(One & 0xffffffffu) };
            const FBoxShape& Shape = Components[Ref.Component].Things[Ref.Thing].Shape;
            FCell::FOpen Unknown;
            Unknown.bFlat = IsFlat(Shape);
            if (!IsGround(In, Shape, Unknown)) { OfferThing(In, Chooser, Offered, Ref); }
        }
        // The nearest ground first, and of each its largest boxes: what cannot fill as much as the least that has a place is not
        // looked at.
        TArray<TPair<double, FCell*>> Near;
        for (const TPair<FBox, FCell*>& Pair : Rooms) { Near.Emplace(FMath::Sqrt(Pair.Key.ComputeSquaredDistanceToPoint(In.Camera)), Pair.Value); }
        Near.Sort([](const TPair<double, FCell*>& A, const TPair<double, FCell*>& B) { return A.Key < B.Key; });
        for (const TPair<double, FCell*>& Pair : Near)
        {
            FCell& Cell = *Pair.Value;
            for (int32 o = 0; o < Cell.Order.Num(); ++o)
            {
                const int32 b = Cell.Order[o];
                if (MostFills_sr(Cell.Sides[b], Pair.Key) < Chooser.Least_sr()) { Chooser.Skip(Cell.Order.Num() - o); break; }
                const FJoined& Box = Cell.Ground->Boxes[b];
                if (MostFills_sr(Cell.Sides[b], FMath::Max(FVector::Dist(Box.Shape.Centre, In.Camera) - Box.Shape.Half.Size(), 0.0)) < Chooser.Least_sr()) { Chooser.Skip(1); continue; }
                if (IsGround(In, Box.Shape, Cell.Open[b])) { continue; }
                if (Box.Pieces.Num() == 1) { OfferThing(In, Chooser, Offered, Cell.Members[Box.Pieces[0]]); }
                else { Chooser.Offer(Box.Shape, Box.Solid, Box.Id, Offered.Add(FOffered{ &Cell, b })); }
            }
        }
        Taken.Reset();
        TSet<uint64> InParts;
        for (const FChooser::FTaken& Place : Chooser.Take())
        {
            FOffered& One = Taken.Add_GetRef(Offered[Place.Tag]);
            One.Share = Place.Share;
            if (One.Part != INDEX_NONE) { InParts.Add(Components[One.Ref.Component].Things[One.Ref.Thing].Id); }
        }
        HeldInParts = MoveTemp(InParts);
        if (!bSaidLeftOut && Chooser.NumAround + Chooser.NumTooMany > 0)
        {
            bSaidLeftOut = true;
            LeftOut = FString::Printf(TEXT("%d box(es) the camera stands in and %d past the %d that fill most of the view around it"),
                                      Chooser.NumAround, Chooser.NumTooMany, MaxBoxes);
        }
    }

    const FNeighbourList::FLines& FNeighbourList::LinesOf(const FOffered& One) const
    {
        if (One.Cell) { return One.Cell->Lines[One.Box]; }
        const FComponent& Component = Components[One.Ref.Component];
        return One.Part == INDEX_NONE ? Component.Lines : Component.PartLines[One.Part - 1];
    }

    void FNeighbourList::FindShade(TConstArrayView<FListed> List, const FSun& Sun)
    {
        const bool bUp = Sun.Visibility > 0.0f && Sun.Toward.Z > 0.0;
        if (!bUp) { SunOnSide.Reset(); return; }
        bool bSame = SunOnSide.Num() == NumSides * List.Num() && FVector::DotProduct(ShadeSun, Sun.Toward) >= FMath::Cos(FMath::DegreesToRadians(SameSun_deg));
        for (int32 i = 0; bSame && i < List.Num(); ++i)
        {
            const FBoxShape& Was = ShadeBoxes[i].Key;
            const FBoxShape& Is = List[i].Shape;
            bSame = Was.Centre == Is.Centre && Was.Half == Is.Half && Was.Turn == Is.Turn && ShadeBoxes[i].Value == List[i].Solid;
        }
        if (bSame) { return; }
        SunOnSide.Init(0.0f, NumSides * List.Num());   // a side turned away from it gets none
        ShadeBoxes.Reset();
        ShadeSun = Sun.Toward;
        for (int32 i = 0; i < List.Num(); ++i)
        {
            const FBoxShape& Shape = List[i].Shape;
            ShadeBoxes.Emplace(Shape, List[i].Solid);
            for (int32 k = 0; k < NumSides; ++k)
            {
                const FVector Out = SideNormal(Shape, k);
                if (FVector::DotProduct(Out, Sun.Toward) > 0.0) { SunOnSide[NumSides * i + k] = SunPast(List, i, Shape.Centre + Out * Shape.Half[k / 2], Sun.Toward); }
            }
        }
    }

    void FNeighbourList::AddSpots(const FCapture& In, const FSurroundings& Around, const AActor& Actor, TConstArrayView<int32> Boxes, TArray<FListed>& List) const
    {
        TArray<TPair<float, TPair<int32, FListedSpot>>, TInlineAllocator<24>> Found;
        for (const Use::FDrawnSpot& Spot : In.Spots[&Actor])
        {
            // Pictures and prints are outlines on a surface: a box of theirs would be a slab of heat. Not mirrored.
            if (Spot.bPrint || Spot.Shape == EThermalUseShape::Picture || Spot.Rise_C < SpotRise_C) { continue; }
            // It lies on the actor's box it is in, or nearest to; of several the largest: a grille lies on the car, not on its lamp. On one
            // that has hardly faded in it would not be seen: that one waits.
            int32 On = INDEX_NONE;
            double Nearest = MAX_dbl, Size = 0.0;
            const bool bAnyThere = Boxes.ContainsByPredicate([this](const int32 i) { return Taken[i].Share >= 0.5f; });
            for (const int32 i : Boxes)
            {
                if (bAnyThere && Taken[i].Share < 0.5f) { continue; }
                const FBoxShape& Shape = List[i].Shape;
                const double Off = (Shape.Turn.UnrotateVector(Spot.World.GetLocation() - Shape.Centre).GetAbs() - Shape.Half).ComponentMax(FVector::ZeroVector).Size();
                const double Volume = Shape.Half.X * Shape.Half.Y * Shape.Half.Z;
                if (On != INDEX_NONE && (Off > Nearest + 1.0 || (Off > Nearest - 1.0 && Volume <= Size))) { continue; }
                On = i;
                Nearest = Off;
                Size = Volume;
            }
            const FLines& Lines = LinesOf(Taken[On]);
            if (!Lines.ContainsByPredicate([&](const FLineShare& Part) { const Branch::FLine* const Line = LineAt(In.Values, Part.Line); return Line && Warms(Spot.OnlyColumn, Part, *Line); })) { continue; }
            const FBoxShape& Shape = List[On].Shape;
            FListedSpot One;
            One.Middle = Shape.Turn.UnrotateVector(Spot.World.GetLocation() - Shape.Centre) / Shape.Half;
            // Its soft edge is where the rise falls off: the box ends where half of it is left. A round one covers less than its
            // box: as wide as a square of the same area.
            FVector Half = Spot.HalfExtent_cm * (1.0 - 0.5 * FMath::Clamp(Spot.SoftEdge, 0.0f, 1.0f));
            constexpr double Round = 0.8862;
            if (Spot.Shape == EThermalUseShape::Ellipsoid) { Half *= Round; }
            else if (Spot.Shape == EThermalUseShape::Cylinder) { Half.X *= Round; Half.Y *= Round; }
            One.Half = HalfIn(Shape.Turn, Spot.World.GetRotation(), Half).ComponentMax(FVector(1.0)) / Shape.Half;
            // On the side it lies nearest to.
            const FVector At = One.Middle.GetAbs();
            const int32 Axis = At.X >= At.Y && At.X >= At.Z ? 0 : At.Y >= At.Z ? 1 : 2;
            const int32 Side = 2 * Axis + (One.Middle[Axis] > 0.0 ? 1 : 0);
            // Of all the materials and in the same sun as the side it lies on: by one alone a car whose first is bare metal had a
            // cold sky for a warm bonnet.
            One.Radiance = RadianceOf(In, Around, Lines, SideNormal(Shape, Side), SunOnSide.Num() > 0 ? SunOnSide[NumSides * On + Side] : 0.0f, Spot.Rise_C, Spot.OnlyColumn);
            Found.Emplace(Spot.Rise_C * static_cast<float>(Surface(Half)), TPair<int32, FListedSpot>(On, One));
        }
        // Of too many on one box those that show most: warm and large.
        Found.StableSort([](const auto& A, const auto& B) { return A.Key > B.Key; });
        for (const auto& One : Found)
        {
            auto& On = List[One.Value.Key].Spots;
            if (On.Num() < MaxWarmSpots) { On.Add(One.Value.Value); }
        }
    }

    float FNeighbourList::RadianceOf(const FCapture& In, const FSurroundings& Around, const FLines& Lines, const FVector& Normal, const float Lit, const float Rise_C, const int32 OnlyColumn)
    {
        float Sum = 0.0f, All = 0.0f;
        for (const FLineShare& Part : Lines)
        {
            const Branch::FLine* const Line = LineAt(In.Values, Part.Line);
            if (!Line) { continue; }
            Sum += Part.Share * SideRadiance(*Line, SideTemperature_C(*Line, Normal, In.Sun, Lit) + (Warms(OnlyColumn, Part, *Line) ? Rise_C : 0.0f), Normal, Around);
            All += Part.Share;
        }
        return All > 0.0f ? Sum / All : Around.Shine.ReflectedCold;
    }

    void FNeighbourList::AddInsets(const FCapture& In, const FSurroundings& Around, TConstArrayView<FBoxShape> Was, TConstArrayView<TPair<int32, int32>> Reaches, TArray<FListed>& List)
    {
        // Every kind of piece that looks unlike the rest of its wall, on each side it shows on.
        struct FOnSide
        {
            int32 Box = 0, Side = 0;
            float Share = 0.0f, Radiance = 0.0f, In = 0.0f;   // of the box's surface; what it sends; 0 to 1 as it comes in
            // The surface of all its pieces, those too small, too deep or hidden too, for the side's mean holds them all, and of those
            // that found a place. Not the area seen from the side: Share is of the surface.
            double All = 0.0, Shown = 0.0;
        };
        struct FFound
        {
            double Counts = 0.0, Surface = 0.0;
            int32 OnSide = 0;
            const FInset* Inset = nullptr;
        };
        struct FLook { float Sends = 0.0f, T_C = 0.0f, Share = 0.0f; };
        TArray<FOnSide> OnSides;
        TArray<FFound> Found;
        TArray<FLook> Looks, Sorted;
        for (int32 i = 0; i < List.Num(); ++i)
        {
            if (!Taken[i].Cell || Taken[i].Cell->MadeOf[Taken[i].Box].Num() < 2) { continue; }
            FCell& Cell = *Taken[i].Cell;
            TArray<FMadeOf>& MadeOf = Cell.MadeOf[Taken[i].Box];
            for (int32 k = 0; k < NumSides; ++k)
            {
                // A road the camera sees mirrors only sides that face the camera.
                const FVector Normal = SideNormal(Was[i], k);
                if (FVector::DotProduct(In.Camera - Was[i].Centre, Normal) <= Was[i].Half[k / 2]) { continue; }
                const float Lit = SunOnSide.IsValidIndex(NumSides * i + k) ? SunOnSide[NumSides * i + k] : 0.0f;
                // How warm the wall itself is: half of its surface is no warmer. Not the kind most of it is made of: where each plate has
                // a value set of its own, the largest is a door.
                Looks.Reset();
                for (const FMadeOf& One : MadeOf)
                {
                    const float Sends = RadianceOf(In, Around, Kinds[One.Kind].Lines, Normal, Lit, 0.0f);
                    Looks.Add(FLook{ Sends, Radiance.ApparentTempC(Sends), One.Share });
                }
                Sorted = Looks;
                Sorted.Sort([](const FLook& A, const FLook& B) { return A.T_C < B.T_C; });
                float Wall_C = Sorted.Last().T_C, Half = 0.0f;
                for (const FLook& One : Sorted) { Half += One.Share; if (Half >= 0.5f) { Wall_C = One.T_C; break; } }
                for (int32 m = 0; m < MadeOf.Num(); ++m)
                {
                    FMadeOf& Odd = MadeOf[m];
                    if (!Odd.bLarge) { continue; }
                    const float Sends = Looks[m].Sends, Apart = FMath::Abs(Looks[m].T_C - Wall_C);
                    const float ComesIn = FMath::Clamp((Apart - InsetSpread_C) / InsetFade_C + 1.0f, 0.0f, 1.0f);
                    if (ComesIn <= 0.0f) { continue; }
                    TOptional<TArray<FInset>>& Insets = Odd.On[k];
                    const TArray<int32>& Pieces = Cell.Ground->Boxes[Taken[i].Box].Pieces;
                    auto ShapeAt = [&](const int32 p) -> const FBoxShape& { return Components[Cell.Members[p].Component].Things[Cell.Members[p].Thing].Shape; };
                    if (!Insets)
                    {
                        TArray<FBoxShape> Shapes;
                        Shapes.Reserve(Pieces.Num());
                        for (const int32 p : Pieces) { Shapes.Add(ShapeAt(p)); }
                        Insets = InsetsOn(Was[i], k, Shapes, [&](const int32 p) { return Components[Cell.Members[Pieces[p]].Component].Looks == Odd.Kind; });
                    }
                    const int32 On = OnSides.Add(FOnSide{ i, k, Odd.Share, Sends, ComesIn, Odd.Area });
                    for (const FInset& Inset : *Insets) { Found.Add(FFound{ Apart * Inset.Area * Taken[i].Share, Surface(ShapeAt(Pieces[Inset.Piece]).Half), On, &Inset }); }
                }
            }
        }
        if (Found.Num() == 0) { return; }

        // Of too many those that show most: unlike, large, and on a box that has faded in.
        Found.StableSort([](const FFound& A, const FFound& B) { return A.Counts > B.Counts; });
        int32 Room = MaxListSpots;
        TArray<int32, TInlineAllocator<MaxBoxes>> Num;
        for (const FListed& Listed : List) { Room -= Listed.Spots.Num(); Num.Add(Listed.Spots.Num()); }
        int32 Kept = 0;
        for (const FFound& One : Found)
        {
            FOnSide& On = OnSides[One.OnSide];
            if (Kept >= Room || Num[On.Box] >= MaxSpots) { continue; }
            ++Num[On.Box];
            On.Shown += One.Surface;
            Found[Kept++] = One;
        }
        Found.SetNum(Kept);

        // What is shown for itself is taken out of what its side sends.
        for (int32 a = 0; a < OnSides.Num();)
        {
            const int32 Box = OnSides[a].Box, Side = OnSides[a].Side;
            float Out = 0.0f, Gone = 0.0f;
            for (; a < OnSides.Num() && OnSides[a].Box == Box && OnSides[a].Side == Side; ++a)
            {
                const FOnSide& On = OnSides[a];
                const float Share = On.Share * On.In * static_cast<float>(On.Shown / On.All);
                Out += Share * On.Radiance;
                Gone += Share;
            }
            float& Sends = List[Box].Radiance[Side];
            Sends = (Sends - Out) / (1.0f - Gone);
        }
        for (const FFound& One : Found)
        {
            const FOnSide& On = OnSides[One.OnSide];
            FListed& Listed = List[On.Box];
            FListedSpot& Spot = Listed.Spots.AddDefaulted_GetRef();
            Spot.Middle = (One.Inset->Middle + Listed.Shape.Turn.UnrotateVector(Was[On.Box].Centre - Listed.Shape.Centre)) / Listed.Shape.Half;
            Spot.Half = One.Inset->Half / Listed.Shape.Half;
            Spot.Radiance = FMath::Lerp(Listed.Radiance[On.Side], On.Radiance, On.In);
        }

        // Where a wall was lengthened into the next one, it shows that one's windows there.
        Room -= Kept;
        for (const TPair<int32, int32>& Reach : Reaches)
        {
            FListed& To = List[Reach.Key];
            const FListed& Next = List[Reach.Value];
            for (int32 s = 0; s < Num[Reach.Value] && Room > 0 && To.Spots.Num() < MaxSpots; ++s)
            {
                const FListedSpot& Spot = Next.Spots[s];
                const FVector Middle = To.Shape.Turn.UnrotateVector(Next.Shape.Centre + Next.Shape.Turn.RotateVector(Spot.Middle * Next.Shape.Half) - To.Shape.Centre);
                const FVector Half = HalfIn(To.Shape.Turn, Next.Shape.Turn, Spot.Half * Next.Shape.Half);
                if ((Middle.GetAbs() - Half - To.Shape.Half).GetMax() >= 0.0) { continue; }
                To.Spots.Add(FListedSpot{ Middle / To.Shape.Half, Half / To.Shape.Half, Spot.Radiance });
                --Room;
            }
        }
    }

    void FitScale(Branch::FShineValues& Shine, const FThermalRadianceModel& Radiance, const float Air_C, const float Cold, const float Hottest)
    {
        const float Ground_C = Radiance.ApparentTempC(FMath::Lerp(Shine.ReflectedCold, Shine.ReflectedWarm, Shine.Ground));
        const float Read_C = FMath::Min(Air_C, Ground_C);
        const auto [Warm, Knee] = WarmEnd(Cold, Shine.ReflectedWarm, Hottest, RadiancePerC(Radiance, Read_C));
        Rescale(Shine, Cold, Warm);
        Shine.ReflectedKnee = Knee;
        // A pixel reads its change of radiance over how much a degree is worth where it reads. The colder, the less: so where a wet
        // surface on a clear night reads, 15 degrees below the air.
        Shine.NeighbourLeast = LeastChange_C * RadiancePerC(Radiance, Read_C - 15.0f) / FMath::Max(Warm - Cold, 1.0e-6f * Warm);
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
        auto BlackAt = [this](const float T_C) { return Radiance.EnvEndpoint(T_C); };
        const Branch::FShineValues Own = Shine;   // as the surroundings were before the list: what the sides reflect themselves
        const FSurroundings Around{ Own, BlackAt };

        const double Start = FPlatformTime::Seconds();
        LookAround(In);
        LookAtLines(In);
        FindDrift(In);
        JoinCells(In);
        if (In.TerrainState != TerrainAsked)
        {
            // Terrain came, went or changed: whether something is open under a flat box is asked again, of all of them.
            TerrainAsked = In.TerrainState;
            bChosen = false;
            for (const TPair<FIntPoint, TUniquePtr<FCell>>& Pair : Cells) { for (FCell::FOpen& Open : Pair.Value->Open) { Open.bKnown = false; } }
        }
        const double JoinedAt = FPlatformTime::Seconds();
        Choose(In);
        if (bReport)
        {
            bReport = false;
            int32 NumThings = Alone.Num(), NumBoxes = Alone.Num(), NumTooSmall = 0, NumTooLarge = 0;
            for (const FComponent& Component : Components)
            {
                const bool bInstanced = Component.Kind == EKind::Instances || Component.Kind == EKind::SkinnedInstances;
                for (const FThing& Thing : Component.Things)
                {
                    if (!Component.bShown || Thing.bFits || (bInstanced && Thing.Instance == INDEX_NONE)) { continue; }
                    ++(2.0 * Thing.Shape.Half.GetMax() > Largest_cm ? NumTooLarge : NumTooSmall);
                }
            }
            for (const TPair<FIntPoint, TUniquePtr<FCell>>& Pair : Cells) { NumThings += Pair.Value->Members.Num(); NumBoxes += Pair.Value->Ground->Boxes.Num(); }
            Report = FString::Printf(TEXT("%d thing(s) stand around, in %d box(es) on %d piece(s) of ground; %d are listed; gathered in %.2f ms, joined in %.2f ms ")
                TEXT("(left out: %d smaller than %.0f cm, %d longer than %.0f m, %d in crowds of more than %d instances)"), NumThings, NumBoxes, Cells.Num(), Taken.Num(),
                GatherMs, 1000.0 * (JoinedAt - Start), NumTooSmall, Smallest_cm, NumTooLarge, Largest_cm / 100.0, NumInCrowds, MostInstances);
        }
        if (Taken.Num() == 0) { return {}; }

        TArray<FListed> List;
        List.Reserve(Taken.Num());
        for (const FOffered& One : Taken)
        {
            FListed& Listed = List.AddDefaulted_GetRef();
            if (One.Cell)
            {
                const FJoined& Box = One.Cell->Ground->Boxes[One.Box];
                Listed.Shape = Box.Shape;   // no row: its pixels carry many
                Listed.Solid = Box.Solid * One.Share;
                continue;
            }
            const FComponent& Component = Components[One.Ref.Component];
            const FThing& Thing = Component.Things[One.Ref.Thing];
            Listed.Row = Component.Row;
            Listed.Shape = Thing.Shape;
            Listed.Solid = (Component.Boxes ? (*Component.Boxes)[FMath::Max(One.Part, 0)].Solid : FVector3f::OneVector) * One.Share;
            FTransform World;
            if (One.Part != INDEX_NONE && PlaceOf(Component, Thing.Instance, World))
            {
                const FRsMeshBox& Box = (*Component.Boxes)[One.Part];
                Listed.Shape = ShapeOf(FVector(Box.Centre), FVector(Box.Half), World);
            }
        }
        FindShade(List, In.Sun);
        TArray<TPair<const AActor*, TArray<int32>>> InUse;   // each actor in use and its boxes
        for (int32 i = 0; i < List.Num(); ++i)
        {
            const FLines& Lines = LinesOf(Taken[i]);
            for (int32 k = 0; k < NumSides; ++k)
            {
                List[i].Radiance[k] = RadianceOf(In, Around, Lines, SideNormal(List[i].Shape, k), SunOnSide.Num() > 0 ? SunOnSide[NumSides * i + k] : 0.0f, 0.0f);
            }
            const AActor* const Owner = Taken[i].Cell ? nullptr : Components[Taken[i].Ref.Component].Owner;
            if (!Owner || !In.Spots.Contains(Owner)) { continue; }
            TPair<const AActor*, TArray<int32>>* Found = InUse.FindByPredicate([Owner](const auto& Pair) { return Pair.Key == Owner; });
            if (!Found) { Found = &InUse.Emplace_GetRef(Owner, TArray<int32>()); }
            Found->Value.Add(i);
        }
        TArray<FLooks, TInlineAllocator<MaxBoxes>> Looks;
        for (const FOffered& One : Taken) { Looks.Add(LooksOf(LinesOf(One))); }
        TArray<FBoxShape, TInlineAllocator<MaxBoxes>> Was;
        for (const FListed& Listed : List) { Was.Add(Listed.Shape); }
        const TArray<TPair<int32, int32>> Reaches = CloseSeams(List, [&Looks](const int32 A, const int32 B) { return Apart_C(Looks[A], Looks[B]) <= JoinSpread_C; });
        for (const TPair<const AActor*, TArray<int32>>& Pair : InUse) { AddSpots(In, Around, *Pair.Key, Pair.Value, List); }
        AddInsets(In, Around, Was, Reaches, List);
        float Cold = Own.ReflectedCold, Hottest = Own.ReflectedWarm;
        for (int32 i = 0; i < List.Num(); ++i)
        {
            // A box pulls the scale no more than it has faded in, or a hot one would coarsen the whole mirror at once.
            auto Take = [&, Share = Taken[i].Share](const float Sends) { Cold = FMath::Min(Cold, Own.ReflectedCold * (1.0f - Share) + Sends * Share); Hottest = FMath::Max(Hottest, Own.ReflectedWarm * (1.0f - Share) + Sends * Share); };
            for (const float Side : List[i].Radiance) { Take(Side); }
            for (const FListedSpot& Spot : List[i].Spots) { Take(Spot.Radiance); }
        }
        SortBySize(List);

        FitScale(Shine, Radiance, In.Air_C, Cold, Hottest);
        Shine.NeighbourLine = Branch::FirstMirrorLine;
        return PackBoxes(List, In.Camera, Shine.ReflectedCold, Shine.ReflectedWarm);
    }

    FString FNeighbourList::TakeReport() { return MoveTemp(Report); }
    FString FNeighbourList::TakeLeftOut() { return MoveTemp(LeftOut); }
}
