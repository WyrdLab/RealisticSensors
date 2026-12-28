#include "Control/ThermalUseComponent.h"

#include "Algo/StableSort.h"
#include "Components/ArrowComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/LogCategories.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Thermal/ThermalBoneBox.h"
#include "Thermal/ThermalUseRecipes.h"

using namespace RS::Thermal::Use;

namespace
{
    /** A transform's place and turn alone. */
    FTransform NoScale(const FTransform& T) { return FTransform(T.GetRotation(), T.GetLocation()); }

    /** A mesh's box in a frame that has no scale, cm. A skeletal mesh gives the box of the mesh as it was made: its live
     *  bounds are those of its physics bodies, which can lie far outside the skin. */
    FBox BoxIn(const UPrimitiveComponent& Prim, const FTransform& Frame)
    {
        const FTransform ToFrame = Prim.GetComponentTransform() * Frame.Inverse();
        if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(&Prim))
        {
            if (const USkeletalMesh* Mesh = Cast<USkeletalMesh>(Skinned->GetSkinnedAsset()))
            {
                return Mesh->GetImportedBounds().GetBox().TransformBy(ToFrame);
            }
        }
        return Prim.CalcBounds(ToFrame).GetBox();
    }

    /** What a bone of a mesh component moves. */
    FBoneBox BoneBoxOn(const USkinnedMeshComponent& Skinned, const FName Bone)
    {
        const USkeletalMesh* const Mesh = Cast<USkeletalMesh>(Skinned.GetSkinnedAsset());
        return Mesh ? BoxOfBone(*Mesh, Bone) : FBoneBox();
    }

    /** Lay a part a bone names where what the bone moves is now: its box in the pose the mesh was made in, moved as the bone has
     *  moved since. One of no known size is a hinge. */
    void TakeBone(FModelPart& Part, const USkinnedMeshComponent& Skinned, const FTransform& Frame)
    {
        const FBoneBox Bone = BoneBoxOn(Skinned, Part.Name);
        Part.bHinge = !Bone.Box.IsValid;
        if (Part.bHinge) { return; }
        const FTransform ToFrame = Skinned.GetComponentTransform() * Frame.Inverse();
        // The skin's own way from the pose it was made in to where it is now, and the same in the actor's axes.
        const FTransform Moved = FTransform(CastChecked<USkeletalMesh>(Skinned.GetSkinnedAsset())->GetComposedRefPoseMatrix(Part.Name)).Inverse() * Skinned.GetSocketTransform(Part.Name, RTS_Component);
        const FTransform InActor = ToFrame.Inverse() * Moved * ToFrame;
        FVector Center;
        Bone.Box.TransformBy(ToFrame).GetCenterAndExtents(Center, Part.HalfExtent);
        Part.Center = InActor.TransformPosition(Center);
        Part.HalfExtent *= InActor.GetScale3D().GetAbs();
        Part.Turn = InActor.GetRotation();
    }

    /** Whether an axis is the shorter one of a model. A round thing's box is as wide as it is long, but for its corners. */
    bool IsAcross(const FVector& Size, const bool bAlongY)
    {
        constexpr double Wider = 1.05;
        return bAlongY ? Size.X > Wider * Size.Y : Size.Y > Wider * Size.X;
    }
}

bool UThermalUseComponent::DrivesAlongItsLength(const AActor& Actor, const EThermalUseFront Way)
{
    const FBox Box = ModelBox(Actor);
    return !Box.IsValid || !IsAcross(Box.GetSize(), Way == EThermalUseFront::PlusY || Way == EThermalUseFront::MinusY);
}

UThermalUseComponent::UThermalUseComponent()
{
    PrimaryComponentTick.bCanEverTick = false;   // the subsystem moves it, on the thermal clock
}

void UThermalUseComponent::OnRegister()
{
    Super::OnRegister();
    if (UWorld* World = GetWorld())
    {
        if (UThermalWorldSubsystem* Subsystem = World->GetSubsystem<UThermalWorldSubsystem>())
        {
            CachedSubsystem = Subsystem;
            Subsystem->RegisterThermalUse(this);
        }
    }
    if (const AActor* Owner = GetOwner()) { LastLocation = Owner->GetActorLocation(); }   // the first step starts here
}

void UThermalUseComponent::OnUnregister()
{
    if (UThermalWorldSubsystem* Subsystem = CachedSubsystem.Get()) { Subsystem->UnregisterThermalUse(this); }
    CachedSubsystem = nullptr;
    Super::OnUnregister();
}

#if WITH_EDITOR
void UThermalUseComponent::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
    Super::PostEditChangeProperty(Event);
    const FName Changed = Event.GetPropertyName();
    if (Changed == GET_MEMBER_NAME_CHECKED(UThermalUseComponent, Recipe) || Changed == GET_MEMBER_NAME_CHECKED(UThermalUseComponent, Front)) { StartOver(); }
}

bool UThermalUseComponent::CanEditChange(const FProperty* Property) const
{
    if (!Super::CanEditChange(Property)) { return false; }
    // NOTE: in place of an EditCondition, whose expressions cannot compare a name.
    return !Property || Property->GetFName() != GET_MEMBER_NAME_CHECKED(UThermalUseComponent, Spots) || Recipe.IsNone();
}
#endif

TArray<FName> UThermalUseComponent::RecipeOptions() const
{
    TArray<FName> Names{NAME_None};
    Names.Append(UThermalWorldSubsystem::UseRecipeNames());
    return Names;
}

void UThermalUseComponent::StartOver()
{
    Placed.Reset();
    bPlaced = false;
    bStarted = false;
}

float UThermalUseComponent::GetSpeed_kmh() const
{
    return SpeedOverride_kmh >= 0.0f ? SpeedOverride_kmh : MeasuredSpeed_kmh;
}

FDrive UThermalUseComponent::Drive() const
{
    return FDrive{ bEngineOn, GetSpeed_kmh(), FMath::Max(0.0f, RiseScale) };
}

TConstArrayView<FThermalUseSpot> UThermalUseComponent::Active() const
{
    if (!Recipe.IsNone()) { return Placed; }
    return MakeArrayView(Spots.GetData(), FMath::Min(Spots.Num(), MaxSpots));
}

bool UThermalUseComponent::EnsureStarted()
{
    if (bOff) { return false; }
    if (!Recipe.IsNone())
    {
        if (bPlaced && RecipesAtEdit != UThermalUseRecipes::Edits) { StartOver(); }   // an editor changed a recipe
        if (bPlaced && Placed.Num() == 0 && PartsKey() != NothingOn) { StartOver(); }   // the part it looks for may have come
        if (!bPlaced && !Place()) { return false; }
    }
    const TConstArrayView<FThermalUseSpot> Now = Active();
    bool bSame = bStarted && Live.Num() == Now.Num();
    for (int32 i = 0; bSame && i < Now.Num(); ++i) { bSame = Live[i].Name == Now[i].Name && Live[i].RidesOn == Now[i].RidesOn; }
    if (bSame) { return true; }
    if (Recipe.IsNone() && Spots.Num() > MaxSpots)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("Heat from use on '%s': %d spots, and an object carries at most %d; the rest are not drawn."),
            *GetNameSafe(GetOwner()), Spots.Num(), MaxSpots);
    }
    const bool bParked = !bStarted && StartParked_min >= 0.0f;
    TArray<FLive> Before = bStarted ? MoveTemp(Live) : TArray<FLive>();
    Live.Reset();
    for (const FThermalUseSpot& Spot : Now)
    {
        FLive& New = Live.AddDefaulted_GetRef();
        New.Name = Spot.Name;
        New.RidesOn = Spot.RidesOn;
        const int32 Was = Before.IndexOfByPredicate([&Spot](const FLive& L) { return L.Name == Spot.Name; });
        if (Was == INDEX_NONE)
        {
            New.State = bParked ? ParkedSince(Spot, Drive().RiseScale, StartParked_min) : Settled(Spot, Drive());
            continue;
        }
        New.State = Before[Was].State;
        Before.RemoveAt(Was);   // of two spots with one name each keeps its own, in their order
    }
    bStarted = true;
    return true;
}

int32 UThermalUseComponent::NumSpots()
{
    return EnsureStarted() ? Active().Num() : 0;
}

int32 UThermalUseComponent::NumLines()
{
    const int32 Spotted = NumSpots();
    if (Prints.Num() == 0) { return LinesFor(Spotted); }
    return FMath::Min((Spotted > 0 ? LinesFor(Spotted) : 0) + LinesFor(Prints.Num()), MaxLinesPerObject);
}

double UThermalUseComponent::FHeldPrint::ShareAt(const double Since_s) const
{
    // Set by hand: the calculated fade, its time stretched to the half-time given and its size to the first share.
    const double Stretch = Is.HalfLeft_s > 0.0f ? Fade->HalfLeft_s() / Is.HalfLeft_s : 1.0;
    const double Share = Fade->ShareAt(Since_s * Stretch);
    return Is.FirstShare > 0.0f ? FMath::Min(Is.FirstShare * Share / Fade->ShareAt(0.0), 1.0) : Share;
}

FDrawnSpot UThermalUseComponent::FHeldPrint::Drawn() const
{
    const bool bStrip = Is.Shape == EThermalPrintShape::Strip;
    const double Since_s = Age_s + (bStrip ? 0.5 * Is.Between_s : 0.0);   // a strip spreads as its middle has
    FDrawnSpot Out;
    Out.bPrint = true;
    Out.World = Local * Ride.Transform();
    switch (Is.Shape)
    {
    case EThermalPrintShape::Ball:     Out.Shape = EThermalUseShape::Ellipsoid; break;
    case EThermalPrintShape::Cylinder: Out.Shape = EThermalUseShape::Cylinder; break;
    case EThermalPrintShape::Picture:  Out.Shape = EThermalUseShape::Picture; break;
    default:                           Out.Shape = EThermalUseShape::Box; break;
    }
    const RS::Thermal::Print::FSpread Spread = RS::Thermal::Print::Spread(Out.Shape, Is.PictureLay, HalfExtent_cm, Is.SoftEdge,
        100.0 * FMath::Sqrt(2.0 * Diffusivity_m2_per_s * Since_s));
    Out.HalfExtent_cm = Spread.HalfExtent_cm;
    Out.SoftEdge = static_cast<float>(Spread.SoftEdge);
    Out.Blur_cm = static_cast<float>(Spread.Blur_cm);
    Out.Touch_C = Is.Touch_C;
    Out.Share = static_cast<float>(ShareAt(Age_s) * Spread.Share);
    Out.OldShare = bStrip ? static_cast<float>(ShareAt(Age_s + Is.Between_s) * Spread.Share) : Out.Share;
    Out.Picture = Out.Shape == EThermalUseShape::Picture ? Picture.Get() : nullptr;
    Out.Lay = Is.PictureLay;
    Out.LayoutFrom = Is.LayoutFrom;
    Out.LayoutTo = Is.LayoutTo;
    return Out;
}

int32 UThermalUseComponent::RemovePrintsIf(TFunctionRef<bool(const FHeldPrint&)> Gone)
{
    const int32 Went = Prints.RemoveAll([&Gone](const FHeldPrint& P) { return Gone(P); });
    if (Went > 0)
    {
        PrintPictures.Reset();
        for (const FHeldPrint& P : Prints) { if (UTexture* const Picture = P.Picture.Get()) { PrintPictures.AddUnique(Picture); } }
    }
    return Went;
}

int32 UThermalUseComponent::RemovePrints(const int32 Id)
{
    return RemovePrintsIf([Id](const FHeldPrint& P) { return Id == 0 || P.Id == Id; });
}

bool UThermalUseComponent::AddPrint(const FThermalPrint& Print, const int32 Id, const USceneComponent& On, const FName Socket,
                                    const FTransform& World, const FVector& HalfExtent_cm, const RS::Thermal::Print::FTouched& Touched, FString& WhyNot)
{
    FHeldPrint New;
    New.Is = Print;
    New.Is.Picture = nullptr;
    New.Id = Id;
    New.Picture = Print.Shape == EThermalPrintShape::Picture ? Print.Picture.Get() : nullptr;
    New.Ride = FRide{ &On, Socket };
    New.Local = NoScale(World) * New.Ride.Transform().Inverse();
    New.HalfExtent_cm = HalfExtent_cm;
    New.Age_s = FMath::Max(Print.Ago_s, 0.0f);
    New.Diffusivity_m2_per_s = Touched.Diffusivity_m2_per_s();
    New.Fade = RS::Thermal::Print::FFade::Shared(Touched, Print.Toucher, Print.Touched_s);
    const float Share = New.Drawn().Share;
    if (!(Share >= RS::Thermal::Print::GoneShare))
    {
        WhyNot = FString::Printf(TEXT("nothing of it is left to see: its share is %.2g, and below %g a print is gone"), Share, RS::Thermal::Print::GoneShare);
        return false;
    }

    // Room for it among those that are asked for: the faintest of them go, unless it is itself one of the faintest.
    TArray<int32> Going;
    auto MakeRoom = [&](TFunctionRef<bool(const FHeldPrint&)> Asked, const int32 Most, TFunctionRef<FString(int32 Num)> Full)
    {
        TArray<TPair<float, int32>> Held;   // share and number
        for (const FHeldPrint& P : Prints) { if (!Going.Contains(P.Id) && Asked(P)) { Held.Emplace(P.Drawn().Share, P.Id); } }
        const int32 TooMany = Held.Num() + 1 - Most;
        if (TooMany <= 0) { return true; }
        Algo::StableSortBy(Held, &TPair<float, int32>::Key);
        const bool bKept = Share >= Held[TooMany - 1].Key;
        if (bKept) { for (int32 i = 0; i < TooMany; ++i) { Going.Add(Held[i].Value); } }
        else { WhyNot = FString::Printf(TEXT("%s, and it is the faintest (its share is %.2g)"), *Full(Held.Num()), Share); }
        if (!bSaidPrintGone)
        {
            bSaidPrintGone = true;
            UE_LOG(LogRealisticSensors, Warning, TEXT("Print on '%s': %s; the faintest goes, which is %s (its share is %.3f). Said once for this object."),
                *GetNameSafe(GetOwner()), *Full(Held.Num()), bKept ? TEXT("an older one") : TEXT("the new one"), bKept ? Held[0].Key : Share);
        }
        return bKept;
    };
    // Reaches the new one's middle on the surface, whichever way it lies: judged by its shape as it is drawn now.
    const bool bWrapped = Print.Shape == EThermalPrintShape::Picture && Print.PictureLay == EThermalPictureLay::Wrapped;
    const FVector Touch = bWrapped ? World.TransformPositionNoScale(FVector(0.0, 0.0, HalfExtent_cm.Z)) : World.GetLocation();
    auto Reaches = [&Touch](const FHeldPrint& P)
    {
        const FDrawnSpot Drawn = P.Drawn();
        const FVector At = NoScale(Drawn.World).InverseTransformPosition(Touch), &Half = Drawn.HalfExtent_cm;
        if (Drawn.Shape == EThermalUseShape::Picture && Drawn.Lay == EThermalPictureLay::Wrapped)   // round Y, on the pipe
        {
            const double Radius = FVector2D(At.X, At.Z).Size() / Half.Z;
            return FMath::Abs(At.Y) < Half.Y && FMath::Abs(Radius - 1.0) < WrapReach && FMath::Abs(FMath::Atan2(At.X, At.Z)) * Half.Z < Half.X;
        }
        return (At / Half).GetAbsMax() < 1.0;
    };
    const int32 Spotted = NumSpots();
    if (!MakeRoom(Reaches, RS::Thermal::Print::MaxOnOnePlace, [](const int32 Num)
            { return FString::Printf(TEXT("%d prints reach one place, and at most %d may"), Num + 1, RS::Thermal::Print::MaxOnOnePlace); })
        || !MakeRoom([](const FHeldPrint&) { return true; }, MaxPrintsBeside(Spotted), [Spotted](const int32 Num)
            { return FString::Printf(TEXT("it holds %d prints, the most it can beside its %d warm spots"), Num, Spotted); })) { return false; }
    if (Going.Num() > 0) { RemovePrintsIf([&Going](const FHeldPrint& P) { return Going.Contains(P.Id); }); }

    if (UTexture* const Picture = New.Picture.Get()) { PrintPictures.AddUnique(Picture); }
    int32 Older = Prints.Num();   // behind every one that ended before it
    while (Older > 0 && Prints[Older - 1].Age_s < New.Age_s) { --Older; }
    Prints.Insert(MoveTemp(New), Older);
    return true;
}

uint32 UThermalUseComponent::PartsKey() const
{
    uint32 Key = 0;
    TInlineComponentArray<USceneComponent*> Scene(GetOwner());
    for (const USceneComponent* Component : Scene) { if (Component->IsRegistered()) { Key = HashCombine(Key, 2 * Component->GetUniqueID() + Component->IsVisible()); } }
    return Key;
}

FBox UThermalUseComponent::ModelBox(const AActor& Actor)
{
    const FTransform Frame = NoScale(Actor.GetActorTransform());
    TInlineComponentArray<UMeshComponent*> Meshes(&Actor);
    FBox Box(ForceInit);
    for (const UMeshComponent* Mesh : Meshes) { if (Mesh->IsRegistered() && Mesh->IsVisible()) { Box += BoxIn(*Mesh, Frame); } }
    return Box;
}

bool UThermalUseComponent::Place()
{
    const AActor* Owner = GetOwner();
    if (!Owner) { return false; }
    if (RecipesAtEdit != UThermalUseRecipes::Edits)   // held from here on: this is asked several times a picture until it can be placed
    {
        RecipesInUse = ObjectPtrWrap(UThermalWorldSubsystem::LoadUseRecipes());
        RecipesAtEdit = UThermalUseRecipes::Edits;
    }
    const FThermalUseRecipe* const Which = UThermalWorldSubsystem::FindUseRecipe(ObjectPtrDecay(RecipesInUse), Recipe);
    if (!Which)
    {
        if (SaidNoRecipe != Recipe)
        {
            SaidNoRecipe = Recipe;
            UE_LOG(LogRealisticSensors, Error, TEXT("Heat from use on '%s': there is no recipe '%s' (known: %s); nothing of it is drawn warm."),
                *GetNameSafe(Owner), *Recipe.ToString(),
                *FString::JoinBy(UThermalWorldSubsystem::UseRecipeNames(), TEXT(", "), [](const FName Known) { return Known.ToString(); }));
        }
        return false;
    }
    const FTransform Frame = NoScale(Owner->GetActorTransform());
    TInlineComponentArray<USceneComponent*> Scene(Owner);
    const FBox Box = ModelBox(*Owner);
    if (!Box.IsValid || Box.GetSize().GetMin() < MinSide_cm)
    {
        // Judged once: this is asked several times a picture, and the answer changes with the box alone.
        constexpr double SameBox_cm = 0.1;   // more than a moving actor's rounding
        if (RefusedBox.IsSet() && RefusedBox->IsValid == Box.IsValid && (!Box.IsValid || RefusedBox->Equals(Box, SameBox_cm))) { return false; }
        RefusedBox = Box;
        if (!Box.IsValid && !bSaidNoMesh)
        {
            bSaidNoMesh = true;
            UE_LOG(LogRealisticSensors, Warning, TEXT("Heat from use on '%s': no visible mesh to place its spots on; placed when there is one."),
                *GetNameSafe(Owner));
        }
        if (Box.IsValid && !bSaidNoSize)
        {
            bSaidNoSize = true;
            const FVector Size = Box.GetSize();
            UE_LOG(LogRealisticSensors, Warning, TEXT("Heat from use on '%s': its meshes measure %.2f x %.2f x %.2f m, and spots need a side above 0; ")
                TEXT("nothing of it is drawn warm until its meshes change."), *GetNameSafe(Owner), Size.X / 100.0, Size.Y / 100.0, Size.Z / 100.0);
        }
        return false;
    }
    RefusedBox.Reset();

    // What the model itself may name a part by: its components, then the bones, then the sockets of its meshes. A hidden mesh
    // names nothing, as it does not count for the box, nor do its bones and sockets.
    Scene.RemoveAll([](const USceneComponent* Component) { return !Component->IsRegistered() || (Component->IsA<UMeshComponent>() && !Component->IsVisible()); });
    TArray<FModelPart> Parts;
    auto Take = [&](const FName Name, const TCHAR* Kind, const FTransform& At, const FVector& Scale) -> FModelPart*
    {
        const FString Text = Name.ToString();
        if (!Which->Parts.ContainsByPredicate([&Text](const FThermalUsePart& Part) { return GoesBy(Part, Text); })) { return nullptr; }
        FModelPart& Part = Parts.AddDefaulted_GetRef();
        Part.Name = Name;
        Part.Kind = Kind;
        Part.Center = Frame.InverseTransformPosition(At.GetLocation());
        Part.Turn = Frame.GetRotation().Inverse() * At.GetRotation();
        Part.Scale = Scale;
        return &Part;
    };
    auto NamesAPart = [Which](const FName Name)
    {
        const FString Text = Name.ToString();
        return Which->Parts.ContainsByPredicate([&Text](const FThermalUsePart& Part) { return Part.Kind == EThermalUsePartKind::Part && GoesBy(Part, Text); });
    };
    for (const USceneComponent* Component : Scene)
    {
        FModelPart* const Part = Take(Component->GetFName(), TEXT("component"), Component->GetComponentTransform(), Component->GetRelativeScale3D());
        if (!Part) { continue; }
        if (const UMeshComponent* Mesh = Cast<UMeshComponent>(Component))
        {
            BoxIn(*Mesh, Frame).GetCenterAndExtents(Part->Center, Part->HalfExtent);
            Part->Turn = FQuat::Identity;   // that box lies along the actor's axes
        }
        else { Part->bOther = Component->GetClass() != USceneComponent::StaticClass() && !Component->IsA<UArrowComponent>(); }
    }
    // The bones in two rounds, those the skin itself shows the part of first: meshes that share a skeleton all have the bone, and
    // one of them, the body, has the hood. A name counts once.
    enum class ERound { BonesOfTheSkin, OtherBones, Sockets };
    for (const ERound Round : { ERound::BonesOfTheSkin, ERound::OtherBones, ERound::Sockets })
    {
        for (const USceneComponent* Component : Scene)
        {
            const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Component);
            for (const FName& Name : Component->GetAllSocketNames())
            {
                const bool bBone = Skinned && Skinned->GetBoneIndex(Name) != INDEX_NONE;
                // A wheel's bone is its hub, which is all a wheel needs; any other part's is where it turns, not where it is.
                const bool bSized = bBone && NamesAPart(Name);
                const ERound Its = !bBone ? ERound::Sockets : bSized && BoneBoxOn(*Skinned, Name).bByVertices ? ERound::BonesOfTheSkin : ERound::OtherBones;
                if (Its != Round) { continue; }
                // Its own scale, not that of the bones above it: a root bone scaled by 100 is common. A static mesh's socket has none above.
                const ERelativeTransformSpace Own = Skinned ? RTS_ParentBoneSpace : RTS_Component;
                FModelPart* const Part = Take(Name, bBone ? TEXT("bone") : TEXT("socket"), Component->GetSocketTransform(Name), Component->GetSocketTransform(Name, Own).GetScale3D());
                if (Part && bSized) { TakeBone(*Part, *Skinned, Frame); }
            }
        }
    }

    if (IsByLabel())
    {
        if (const TOptional<EThermalUseFront> Named = FrontByParts(*Which, Box, Parts))
        {
            Front = *Named;
            bFrontByParts = true;
        }
    }
    TArray<FString> Places;
    Placed = PlaceRecipe(*Which, Box, Front, Parts, Places);
    bPlaced = true;
    if (Placed.Num() == 0)   // no part of it: tried again when the actor's components change, and told once
    {
        NothingOn = PartsKey();
        if (SaidNothing == Recipe) { return true; }
        SaidNothing = Recipe;
    }
    if (Placed.Num() > MaxSpots)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("Heat from use on '%s': %d spots, and an object carries at most %d; the rest are not drawn."),
            *GetNameSafe(Owner), Placed.Num(), MaxSpots);
        Placed.SetNum(MaxSpots);
    }
    for (FThermalUseSpot& Spot : Placed)   // from the actor's axes into those of what it rides on
    {
        FRide Ride;
        if (FindRide(Spot.RidesOn, Ride)) { Spot.Local = Spot.Local * Frame * Ride.Transform().Inverse(); }
    }
    const FVector Size = Box.GetSize();
    FString What = Recipe.ToString();
    if (IsByLabel())
    {
        const TCHAR* const Axes[] = { TEXT("+X"), TEXT("-X"), TEXT("+Y"), TEXT("-Y") };   // of EThermalUseFront; a packaged game has no display names
        What += FString::Printf(TEXT(" by its label %s, seen to drive at %.0f km/h, its front %s (%s)"), *Label, GetSpeed_kmh(), Axes[static_cast<int32>(Front)],
            bFrontByParts ? TEXT("by the parts it names") : bTurned ? TEXT("turned round, it has driven more that way by now") : TEXT("the way it drives"));
    }
    UE_LOG(LogRealisticSensors, Log, TEXT("Heat from use on '%s': %s, %d spots on %.2f x %.2f x %.2f m; %s."),
        *GetNameSafe(Owner), *What, Placed.Num(), Size.X / 100.0, Size.Y / 100.0, Size.Z / 100.0, *FString::Join(Places, TEXT("; ")));
    const bool bAlongY = Front == EThermalUseFront::PlusY || Front == EThermalUseFront::MinusY;
    if (IsAcross(Size, bAlongY))
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("Heat from use on '%s': it is wider than it is long along the front it was given; ")
            TEXT("say which way it points (front=+x, -x, +y or -y in its RS_ThermalUse= tag)."), *GetNameSafe(Owner));
    }
    return true;
}

bool UThermalUseComponent::FindRide(const FName Name, FRide& Out) const
{
    const AActor* Owner = GetOwner();
    if (!Owner) { return false; }
    if (Name.IsNone())
    {
        Out = FRide{ Owner->GetRootComponent(), NAME_None };
        return Out.Component.IsValid();
    }
    const USceneComponent* Component = nullptr;
    FName Socket;
    if (!FindPart(*Owner, Name, Component, Socket)) { return false; }
    Out = FRide{ Component, Socket };
    return true;
}

bool UThermalUseComponent::FindPart(const AActor& Actor, const FName Name, const USceneComponent*& OutComponent, FName& OutSocket)
{
    TInlineComponentArray<USceneComponent*> Scene(&Actor);
    for (const bool bSockets : { false, true })
    {
        for (const USceneComponent* Component : Scene)
        {
            if (bSockets ? !Component->DoesSocketExist(Name) : Component->GetFName() != Name) { continue; }
            OutComponent = Component;
            OutSocket = bSockets ? Name : NAME_None;
            return true;
        }
    }
    return false;
}

bool UThermalUseComponent::FRide::IsThere() const
{
    const USceneComponent* C = Component.Get();
    return C && (Socket.IsNone() || C->DoesSocketExist(Socket));
}

FTransform UThermalUseComponent::FRide::Transform() const
{
    const USceneComponent* C = Component.Get();
    return C ? NoScale(C->GetSocketTransform(Socket)) : FTransform::Identity;
}

bool UThermalUseComponent::FollowPart(FLive& Spot)
{
    if (Spot.Ride.IsThere()) { return true; }
    if (FindRide(Spot.RidesOn, Spot.Ride))   // the first time, or its part was made again
    {
        SaidGone.Remove(Spot.RidesOn);
        return true;
    }
    // NOTE: never on the root instead: a lost wheel's warmth would then lie on the middle of the car.
    bool bSaid = false;
    SaidGone.Add(Spot.RidesOn, &bSaid);
    if (!bSaid)
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("Heat from use on '%s': it has no component, bone or socket '%s'; what rides on that is not drawn until it has."),
            *GetNameSafe(GetOwner()), *Spot.RidesOn.ToString());
    }
    return false;
}

void UThermalUseComponent::SetUse(const bool bEngine, const float Speed_kmh, const float Rise)
{
    EnsureStarted();       // at the state declared until now
    Label.Reset();         // ...and from now on it is as somebody says
    StepsToSettle = 0;     // what is said from now on is followed, not settled at
    bEngineOn = bEngine;
    SpeedOverride_kmh = Speed_kmh;
    RiseScale = Rise;
}

bool UThermalUseComponent::SetParkedSince(const float Minutes)
{
    if (!(Minutes >= 0.0f) || !FMath::IsFinite(Minutes)) { return false; }
    bEngineOn = false;
    Label.Reset();
    if (SpeedOverride_kmh > 0.0f) { SpeedOverride_kmh = -1.0f; }   // it stands, until it is seen to move
    StartParked_min = Minutes;
    bStarted = false;   // a car with no mesh yet takes it when it gets one
    EnsureStarted();
    return true;
}

TArray<FThermalUseReading> UThermalUseComponent::GetSpotRises()
{
    TArray<FThermalUseReading> Out;
    if (!EnsureStarted()) { return Out; }
    const TConstArrayView<FThermalUseSpot> Now = Active();
    for (int32 i = 0; i < Now.Num(); ++i)
    {
        Out.Add(FThermalUseReading{ Now[i].Name, static_cast<float>(Live[i].State.Rise_C), FollowPart(Live[i]) });
    }
    return Out;
}

void UThermalUseComponent::Advance(const double Dt_s)
{
    if (Prints.Num() > 0 && Dt_s > 0.0 && FMath::IsFinite(Dt_s))
    {
        for (FHeldPrint& P : Prints) { P.Age_s += Dt_s; }
        RemovePrintsIf([](const FHeldPrint& P) { return !P.Ride.Component.IsValid() || P.Drawn().Share < RS::Thermal::Print::GoneShare; });
    }
    if (!EnsureStarted()) { return; }
    auto Follow = [this](const double Span_s)
    {
        const TConstArrayView<FThermalUseSpot> Now = Active();
        const FDrive State = Drive();
        for (int32 i = 0; i < Now.Num(); ++i) { Live[i].State = Step(Now[i], Live[i].State, State, Span_s); }
    };
    double Left_s = Dt_s;
    if (IsByLabel() && bEngineOn && !Driving.IsUnderWay() && Dt_s > 0.0 && FMath::IsFinite(Dt_s))
    {
        // It stands, its engine idling. It goes off within the step where that is due: a step of an hour gives what small ones give.
        const UThermalWorldSubsystem* const World = CachedSubsystem.Get();
        const double Idles_s = 60.0 * FMath::Max(0.0, World ? World->LabelledVehicleIdle_min : 0.0f), On_s = Idles_s - Stood_s;
        Stood_s += Dt_s;
        if (Stood_s >= Idles_s)
        {
            Follow(On_s);
            bEngineOn = false;
            Left_s -= FMath::Max(On_s, 0.0);
        }
    }
    Follow(Left_s);
}

void UThermalUseComponent::MeasureSpeed(const float Dt_s)
{
    const AActor* Owner = GetOwner();
    if (!Owner || !(Dt_s > 0.0f)) { return; }
    const FVector Here = Owner->GetActorLocation();
    if (IsByLabel())
    {
        SeeDriving(Dt_s);
        MeasuredSpeed_kmh = static_cast<float>(Driving.Speed_kmh());
        LastLocation = Here;   // for whoever says something about it later
        // A script moves it by fits and starts, and a car sets off slowly: what its first second shows is its speed.
        if (SettleFor_s > 0.0 && Driving.Moves()) { Settle(); }
        SettleFor_s -= Dt_s;
        return;
    }
    if (LastLocation.IsSet())
    {
        const double Speed = FVector::Dist(Here, LastLocation.GetValue()) / Dt_s;   // cm/s
        if (Speed <= JumpAbove_cm_per_s && StepsToSettle > 0)
        {
            --StepsToSettle;
            MeasuredSpeed_kmh = static_cast<float>(Speed * 0.036);
            if (bStarted && SpeedOverride_kmh < 0.0f && StartParked_min < 0.0f) { Settle(); }
        }
        else if (Speed <= JumpAbove_cm_per_s)
        {
            MeasuredSpeed_kmh += static_cast<float>((Speed * 0.036 - MeasuredSpeed_kmh) * (1.0 - FMath::Exp(-Dt_s / static_cast<float>(SpeedSmoothing_s))));
        }
    }
    LastLocation = Here;
}

void UThermalUseComponent::Settle()
{
    if (!EnsureStarted()) { return; }
    const TConstArrayView<FThermalUseSpot> Now = Active();
    for (int32 i = 0; i < Now.Num(); ++i) { Live[i].State = Settled(Now[i], Drive()); }
}

bool UThermalUseComponent::IsColdAgain() const
{
    constexpr double Cold_C = 0.005;   // less than a picture's storage step
    return IsByLabel() && bStarted && !bEngineOn && !Driving.IsUnderWay()
        && !Live.ContainsByPredicate([](const FLive& Spot) { return FMath::Abs(Spot.State.Rise_C) >= Cold_C; });
}

void UThermalUseComponent::StartAsSeen(const FString& InLabel, const FName InRecipe, const FDriving& Seen)
{
    FUseTag AsTagged;
    AsTagged.Recipe = InRecipe;
    AsTagged.Front = Seen.Front();
    AppliedTag.Reset();
    TakeUse(AsTagged);
    Label = InLabel;
    Driving = Seen;
    Stood_s = 0.0;
    bFrontByParts = bTurned = false;
    MeasuredSpeed_kmh = static_cast<float>(Seen.Speed_kmh());
    StepsToSettle = 0;   // the speed is known: the spots settle at it when they are placed
    SettleFor_s = SpeedSmoothing_s;
    if (const AActor* Owner = GetOwner()) { LastLocation = Owner->GetActorLocation(); }
    EnsureStarted();     // now: whoever asks first may ask when it stands again
}

void UThermalUseComponent::SeeDriving(const double Dt_s)
{
    Driving.Step(GetOwner()->GetActorTransform(), Dt_s);
    if (Driving.Moves())
    {
        Stood_s = 0.0;
        if (Driving.Drives()) { bEngineOn = true; }
    }
    if (bFrontByParts || Driving.Front() == Front) { return; }
    Front = Driving.Front();
    bTurned = true;
    Placed.Reset();    // placed again the other way round; each spot keeps its warmth by its name
    bPlaced = false;
}

bool UThermalUseComponent::ApplyTag(const FUseTag& Tag, const FString& Text)
{
    if (Text == AppliedTag) { return false; }
    AppliedTag = Text;
    bOff = Tag.bOff;
    if (!bOff) { TakeUse(Tag); }   // off: what it was told by hand stays for when the tag goes
    return true;
}

void UThermalUseComponent::TakeUse(const FUseTag& Tag)
{
    bOff = false;
    Label.Reset();
    Recipe = Tag.Recipe;
    Front = Tag.Front;
    bEngineOn = Tag.bEngineOn;
    SpeedOverride_kmh = Tag.Speed_kmh;
    RiseScale = Tag.Rise;
    StartParked_min = Tag.Parked_min;
    StartOver();
    StepsToSettle = SettlingSteps;
}

void UThermalUseComponent::AddPictures(TArray<UTexture*>& Out)
{
    for (const TObjectPtr<UTexture>& Picture : PrintPictures) { if (Picture) { Out.AddUnique(Picture); } }
    if (!EnsureStarted()) { return; }
    for (const FThermalUseSpot& Spot : Active())
    {
        if (Spot.Shape == EThermalUseShape::Picture && Spot.Picture) { Out.AddUnique(Spot.Picture); }
    }
}

TArray<FDrawnSpot> UThermalUseComponent::DrawnSpots(TFunctionRef<int32(FName)> ColumnOf)
{
    TArray<FDrawnSpot> Out;
    const TConstArrayView<FThermalUseSpot> Now = EnsureStarted() ? Active() : TConstArrayView<FThermalUseSpot>();
    Out.Reserve(Now.Num() + Prints.Num());
    for (int32 i = 0; i < Now.Num(); ++i)
    {
        const FThermalUseSpot& Spot = Now[i];
        if (!FollowPart(Live[i])) { continue; }
        FDrawnSpot& Drawn = Out.AddDefaulted_GetRef();
        Drawn.World = NoScale(Spot.Local) * Live[i].Ride.Transform();
        Drawn.HalfExtent_cm = Spot.HalfExtent_cm;
        Drawn.Shape = Spot.Shape;
        Drawn.SoftEdge = Spot.SoftEdge;
        Drawn.Hollow = Spot.Hollow;
        Drawn.Rise_C = static_cast<float>(Live[i].State.Rise_C);
        Drawn.OnlyColumn = Spot.OnlyType.IsNone() ? INDEX_NONE : ColumnOf(Spot.OnlyType);
        Drawn.Place = i;
        Drawn.Picture = Spot.Shape == EThermalUseShape::Picture ? Spot.Picture.Get() : nullptr;
        Drawn.Lay = Spot.PictureLay;
        Drawn.LayoutFrom = Spot.LayoutFrom;
        Drawn.LayoutTo = Spot.LayoutTo;
    }
    for (const FHeldPrint& P : Prints) { if (P.Ride.IsThere()) { Out.Add(P.Drawn()); } }
    return Out;
}
