#include "Control/ThermalUseComponent.h"

#include "Components/MeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/LogCategories.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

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
    if (Preset != EThermalUsePreset::Custom) { return Placed; }
    return MakeArrayView(Spots.GetData(), FMath::Min(Spots.Num(), MaxSpots));
}

bool UThermalUseComponent::EnsureStarted()
{
    if (Preset != EThermalUsePreset::Custom && Placed.Num() == 0 && !Place()) { return false; }
    const TConstArrayView<FThermalUseSpot> Now = Active();
    bool bSame = bStarted && Live.Num() == Now.Num();
    for (int32 i = 0; bSame && i < Now.Num(); ++i) { bSame = Live[i].Name == Now[i].Name && Live[i].RidesOn == Now[i].RidesOn; }
    if (bSame) { return true; }
    if (Preset == EThermalUsePreset::Custom && Spots.Num() > MaxSpots)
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

bool UThermalUseComponent::Place()
{
    const AActor* Owner = GetOwner();
    if (!Owner) { return false; }
    const FTransform Frame = NoScale(Owner->GetActorTransform());
    TInlineComponentArray<USceneComponent*> Scene(Owner);
    FBox Box(ForceInit);
    for (const USceneComponent* Component : Scene)
    {
        const UMeshComponent* Mesh = Cast<UMeshComponent>(Component);
        if (Mesh && Mesh->IsRegistered() && Mesh->IsVisible()) { Box += BoxIn(*Mesh, Frame); }
    }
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
            UE_LOG(LogRealisticSensors, Warning, TEXT("Heat from use on '%s': its meshes measure %.2f x %.2f x %.2f m, and a car has no side of 0; ")
                TEXT("nothing of it is drawn warm until its meshes change."), *GetNameSafe(Owner), Size.X / 100.0, Size.Y / 100.0, Size.Z / 100.0);
        }
        return false;
    }
    RefusedBox.Reset();

    // What the model itself calls a wheel: its components, then the bones, then the sockets of its meshes.
    TArray<FWheelPart> Parts;
    for (const USceneComponent* Component : Scene)
    {
        if (!Component->IsRegistered() || !IsWheelName(Component->GetName())) { continue; }
        FWheelPart& Part = Parts.AddDefaulted_GetRef();
        Part.Name = Component->GetFName();
        Part.Center = Frame.InverseTransformPosition(Component->GetComponentLocation());
        if (const UMeshComponent* Mesh = Cast<UMeshComponent>(Component))
        {
            BoxIn(*Mesh, Frame).GetCenterAndExtents(Part.Center, Part.HalfExtent);
        }
    }
    for (const bool bBones : { true, false })
    {
        for (const USceneComponent* Component : Scene)
        {
            const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Component);
            for (const FName& Name : Component->GetAllSocketNames())
            {
                const bool bBone = Skinned && Skinned->GetBoneIndex(Name) != INDEX_NONE;
                if (bBone != bBones || !IsWheelName(Name.ToString())) { continue; }
                FWheelPart& Part = Parts.AddDefaulted_GetRef();
                Part.Name = Name;
                Part.Kind = bBone ? TEXT("bone") : TEXT("socket");
                Part.Center = Frame.InverseTransformPosition(Component->GetSocketLocation(Name));
            }
        }
    }

    TArray<FString> Wheels;
    Placed = PlacePreset(Preset, Box, Front, Parts, Wheels);
    for (FThermalUseSpot& Spot : Placed)   // from the actor's axes into those of what it rides on
    {
        FRide Ride;
        if (FindRide(Spot.RidesOn, Ride)) { Spot.Local = Spot.Local * Frame * Ride.Transform().Inverse(); }
    }
    const FVector Size = Box.GetSize();
    UE_LOG(LogRealisticSensors, Log, TEXT("Heat from use on '%s': %d spots on %.2f x %.2f x %.2f m; wheels: %s."),
        *GetNameSafe(Owner), Placed.Num(), Size.X / 100.0, Size.Y / 100.0, Size.Z / 100.0, *FString::Join(Wheels, TEXT("; ")));
    const bool bAlongY = Front == EThermalUseFront::PlusY || Front == EThermalUseFront::MinusY;
    if (bAlongY ? Size.X > Size.Y : Size.Y > Size.X)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("Heat from use on '%s': it is wider than it is long along the front it was given; ")
            TEXT("say which way it points (front=+x, -x, +y or -y in its RS_ThermalUse= tag)."), *GetNameSafe(Owner));
    }
    return Placed.Num() > 0;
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
    TInlineComponentArray<USceneComponent*> Scene(Owner);
    for (const USceneComponent* Component : Scene)
    {
        if (Component->GetFName() == Name) { Out = FRide{ Component, NAME_None }; return true; }
    }
    for (const USceneComponent* Component : Scene)
    {
        if (Component->DoesSocketExist(Name)) { Out = FRide{ Component, Name }; return true; }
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
    StepsToSettle = 0;     // what is said from now on is followed, not settled at
    bEngineOn = bEngine;
    SpeedOverride_kmh = Speed_kmh;
    RiseScale = Rise;
}

bool UThermalUseComponent::SetParkedSince(const float Minutes)
{
    if (!(Minutes >= 0.0f) || !FMath::IsFinite(Minutes)) { return false; }
    bEngineOn = false;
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
    if (!EnsureStarted()) { return; }
    const TConstArrayView<FThermalUseSpot> Now = Active();
    const FDrive State = Drive();
    for (int32 i = 0; i < Now.Num(); ++i) { Live[i].State = Step(Now[i], Live[i].State, State, Dt_s); }
}

void UThermalUseComponent::MeasureSpeed(const float Dt_s)
{
    const AActor* Owner = GetOwner();
    if (!Owner || !(Dt_s > 0.0f)) { return; }
    constexpr double Smoothing_s = 1.0;
    constexpr double JumpAbove_cm_per_s = 10000.0;
    const FVector Here = Owner->GetActorLocation();
    if (LastLocation.IsSet())
    {
        const double Speed = FVector::Dist(Here, LastLocation.GetValue()) / Dt_s;   // cm/s
        if (Speed <= JumpAbove_cm_per_s && StepsToSettle > 0)
        {
            --StepsToSettle;
            MeasuredSpeed_kmh = static_cast<float>(Speed * 0.036);
            if (bStarted && SpeedOverride_kmh < 0.0f && StartParked_min < 0.0f && EnsureStarted())
            {
                const TConstArrayView<FThermalUseSpot> Now = Active();
                for (int32 i = 0; i < Now.Num(); ++i) { Live[i].State = Settled(Now[i], Drive()); }
            }
        }
        else if (Speed <= JumpAbove_cm_per_s)
        {
            MeasuredSpeed_kmh += static_cast<float>((Speed * 0.036 - MeasuredSpeed_kmh) * (1.0 - FMath::Exp(-Dt_s / Smoothing_s)));
        }
    }
    LastLocation = Here;
}

bool UThermalUseComponent::ApplyTag(const FUseTag& Tag, const FString& Text)
{
    if (Text == AppliedTag) { return false; }
    AppliedTag = Text;
    Preset = Tag.Preset;
    Front = Tag.Front;
    bEngineOn = Tag.bEngineOn;
    SpeedOverride_kmh = Tag.Speed_kmh;
    RiseScale = Tag.Rise;
    StartParked_min = Tag.Parked_min;
    Placed.Reset();
    bStarted = false;
    StepsToSettle = SettlingSteps;
    return true;
}

TArray<FDrawnSpot> UThermalUseComponent::DrawnSpots(TFunctionRef<int32(FName)> ColumnOf)
{
    TArray<FDrawnSpot> Out;
    if (!EnsureStarted()) { return Out; }
    const TConstArrayView<FThermalUseSpot> Now = Active();
    Out.Reserve(Now.Num());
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
    }
    return Out;
}
