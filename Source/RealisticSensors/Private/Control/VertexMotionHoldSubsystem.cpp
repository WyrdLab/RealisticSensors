#include "Control/VertexMotionHoldSubsystem.h"

#include "Components/SkinnedMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Core/LogCategories.h"

namespace
{
    /** A static or skinned mesh component's vertex movement switch; false for any other mesh (not held). */
    bool MovesVertices(const UMeshComponent* Mesh)
    {
        if (const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(Mesh))
        {
            return Static->bEvaluateWorldPositionOffset != 0;
        }
        if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Mesh))
        {
            return Skinned->EvaluateWorldPositionOffset();
        }
        return false;
    }

    /** Set it through the component's own setter: the proxy's flag follows, in every view. */
    void SetMovesVertices(UMeshComponent* Mesh, bool bOn)
    {
        if (UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(Mesh))
        {
            Static->SetEvaluateWorldPositionOffset(bOn);
        }
        else if (USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Mesh))
        {
            Skinned->SetEvaluateWorldPositionOffset(bOn);
        }
    }
}

bool UVertexMotionHoldSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
    if (const UWorld* World = Cast<UWorld>(Outer))
    {
        return World->IsGameWorld();
    }
    return false;
}

void UVertexMotionHoldSubsystem::Acquire(const UObject* Holder)
{
    check(IsInGameThread());
    if (!Holder || IsHolder(Holder))
    {
        return;
    }
    const bool bWasHeld = IsHeld();
    Holders.Add(TWeakObjectPtr<const UObject>(Holder));
    if (bWasHeld)
    {
        return;
    }
    // A hold whose every holder was destroyed without a Release is still on until the next sweep ends it: it is bound
    // already, and a second binding would sweep twice and outlive the hold's end (EndHold removes one handle).
    // Test: RealisticSensors.VertexMotionHold.AcquireAfterADeadHolderBindsOnce.
    if (PreSendHandle.IsValid())
    {
        const int32 Turned = Sweep();
        UE_LOG(LogRealisticSensors, Log,
            TEXT("VertexMotionHold: the hold on %s is taken over by %s (its holders before were gone): %d components "
                 "turned off (RS ADR-0055)"),
            *GetNameSafe(GetWorld()), *GetPathNameSafe(Holder), Turned);
        return;
    }
    // NOTE: components made LATER are held by the sweep before every render of the world. The engine sends its
    // end-of-frame updates before every scene capture (USceneCaptureComponent2D::CaptureScene) and at the end of every
    // frame, and broadcasts this delegate first, "so systems can complete work that could introduce additional
    // components" (LevelTick.cpp): a component turned off here is updated by that same call, before the view draws.
    // So landscape grass made near a moving camera, or a mesh spawned mid-recording, is still in no picture with
    // its movement. Test: RealisticSensors.VertexMotionHold.LaterComponentsAreHeld.
    PreSendHandle = FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.AddUObject(
        this, &UVertexMotionHoldSubsystem::HandlePreSendAllEndOfFrameUpdates);
    const int32 Turned = Sweep();
    UE_LOG(LogRealisticSensors, Log,
        TEXT("VertexMotionHold: vertex movement held off on every static and skinned mesh of %s, for %s: %d "
             "components turned off; meshes made later are turned off before every render (RS ADR-0055)"),
        *GetNameSafe(GetWorld()), *GetPathNameSafe(Holder), Turned);
}

void UVertexMotionHoldSubsystem::Release(const UObject* Holder)
{
    check(IsInGameThread());
    const int32 Before = Holders.Num();
    Holders.RemoveAll([Holder](const TWeakObjectPtr<const UObject>& H) { return !H.IsValid() || H.Get() == Holder; });
    if (Holders.Num() != Before && !IsHeld())
    {
        EndHold();
    }
}

bool UVertexMotionHoldSubsystem::IsHolder(const UObject* Holder) const
{
    return Holder && Holders.ContainsByPredicate([Holder](const TWeakObjectPtr<const UObject>& H) { return H.Get() == Holder; });
}

bool UVertexMotionHoldSubsystem::IsHeld() const
{
    return Holders.ContainsByPredicate([](const TWeakObjectPtr<const UObject>& H) { return H.IsValid(); });
}

int32 UVertexMotionHoldSubsystem::NumHeldComponents() const
{
    int32 N = 0;
    for (const TWeakObjectPtr<UMeshComponent>& C : HeldComponents)
    {
        N += C.IsValid() ? 1 : 0;
    }
    return N;
}

int32 UVertexMotionHoldSubsystem::Sweep()
{
    check(IsInGameThread());
    // A holder destroyed without its Release holds nothing: dropped, and when it was the last, the hold ends.
    Holders.RemoveAll([](const TWeakObjectPtr<const UObject>& H) { return !H.IsValid(); });
    UWorld* World = GetWorld();
    if (Holders.Num() == 0 || !World)
    {
        if (PreSendHandle.IsValid())
        {
            EndHold();
        }
        return 0;
    }
    int32 Turned = 0;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        It->ForEachComponent<UMeshComponent>(/*bIncludeFromChildActors*/ false, [this, &Turned](UMeshComponent* Mesh)
        {
            if (!Mesh || !Mesh->IsRegistered() || !MovesVertices(Mesh))
            {
                return;
            }
            SetMovesVertices(Mesh, false);
            if (!HeldKeys.Contains(Mesh))
            {
                HeldKeys.Add(Mesh);
                HeldComponents.Add(Mesh);
            }
            ++Turned;
        });
    }
    return Turned;
}

void UVertexMotionHoldSubsystem::HandlePreSendAllEndOfFrameUpdates(UWorld* InWorld)
{
    if (InWorld == GetWorld())
    {
        const int32 Turned = Sweep();
        UE_CLOG(Turned > 0, LogRealisticSensors, Verbose,
            TEXT("VertexMotionHold: %d components made since the last render turned off (RS ADR-0055)"), Turned);
    }
}

void UVertexMotionHoldSubsystem::EndHold()
{
    if (PreSendHandle.IsValid())
    {
        FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.Remove(PreSendHandle);
        PreSendHandle.Reset();
    }
    // A component someone else turned back on meanwhile is left as it is; one that is gone is skipped.
    int32 GivenBack = 0;
    for (const TWeakObjectPtr<UMeshComponent>& C : HeldComponents)
    {
        UMeshComponent* Mesh = C.Get();
        if (Mesh && !MovesVertices(Mesh) && (Mesh->IsA<UStaticMeshComponent>() || Mesh->IsA<USkinnedMeshComponent>()))
        {
            SetMovesVertices(Mesh, true);
            ++GivenBack;
        }
    }
    if (HeldComponents.Num() > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("VertexMotionHold: the hold on %s ended: %d components have their vertex movement back (%d were "
                 "turned off, the rest are gone or were turned on again by others) (RS ADR-0055)"),
            *GetNameSafe(GetWorld()), GivenBack, HeldComponents.Num());
    }
    HeldComponents.Empty();
    HeldKeys.Empty();
}

void UVertexMotionHoldSubsystem::Deinitialize()
{
    Holders.Empty();
    EndHold();
    Super::Deinitialize();
}
