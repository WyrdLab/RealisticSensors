#include "Thermal/ThermalMotionHold.h"

#include "Components/MeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "PrimitiveSceneProxy.h"

namespace RS::Thermal
{
    FMotionHoldHooks FMotionHoldHooks::Engine()
    {
        FMotionHoldHooks H;
        H.Classify = [](const UMeshComponent& Mesh) -> EMotionHoldKind
        {
            const FPrimitiveSceneProxy* Proxy = Mesh.SceneProxy;
            if (!Mesh.IsRegistered() || !Mesh.IsVisible() || !Proxy)
            {
                return EMotionHoldKind::Still;
            }
            // Left to their own material, as the swap walk leaves them (matched by class name: no Landscape module).
            if (Mesh.GetClass()->GetName().Contains(TEXT("Landscape")))
            {
                return EMotionHoldKind::Still;
            }
            const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(&Mesh);
            const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(&Mesh);
            const bool bSwitchOn = Static ? Static->bEvaluateWorldPositionOffset != 0
                                 : Skinned ? Skinned->EvaluateWorldPositionOffset()
                                 : Proxy->EvaluateWorldPositionOffset();
            // A material that always moves ignores the switch and the disable distance alike.
            if (Proxy->AnyMaterialAlwaysEvaluatesWorldPositionOffset())
            {
                return EMotionHoldKind::NotHeld;
            }
            if (!bSwitchOn || !Proxy->AnyMaterialHasWorldPositionOffset())
            {
                return EMotionHoldKind::Still;
            }
            if (Skinned)
            {
                return EMotionHoldKind::Skeletal;
            }
            return (Static && Proxy->IsNaniteMesh()) ? EMotionHoldKind::Nanite : EMotionHoldKind::NotHeld;
        };
        H.SetProxyDisableDistance = [](UMeshComponent& Mesh, int32 DistanceCm)
        {
            if (FPrimitiveSceneProxy* Proxy = Mesh.SceneProxy)
            {
                Proxy->SetWorldPositionOffsetDisableDistance_GameThread(DistanceCm);
            }
        };
        H.OwnDisableDistance = [](const UMeshComponent& Mesh) -> int32
        {
            if (const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(&Mesh))
            {
                return Static->GetWorldPositionOffsetDisableDistance();
            }
            if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(&Mesh))
            {
                return Skinned->GetWorldPositionOffsetDisableDistance();
            }
            return 0;
        };
        return H;
    }

    FScopedMotionHold::FScopedMotionHold(TConstArrayView<UMeshComponent*> Meshes, FMotionHoldHooks InHooks)
        : Hooks(MoveTemp(InHooks))
    {
        for (UMeshComponent* Mesh : Meshes)
        {
            if (!Mesh)
            {
                continue;
            }
            switch (Hooks.Classify(*Mesh))
            {
            case EMotionHoldKind::Still:
                continue;
            case EMotionHoldKind::NotHeld:
                ++HeldCounts.NotHeld;
                continue;
            case EMotionHoldKind::Nanite:
                ++HeldCounts.Nanite;
                break;
            case EMotionHoldKind::Skeletal:
                ++HeldCounts.Skeletal;
                break;
            }
            Hooks.SetProxyDisableDistance(*Mesh, MotionHoldDistanceCm);
            Held.Add(Mesh);
        }
    }

    FScopedMotionHold::~FScopedMotionHold()
    {
        // The component's own value, read now: a proxy made again during the hold already has it, and gets it again.
        for (const TWeakObjectPtr<UMeshComponent>& Weak : Held)
        {
            if (UMeshComponent* Mesh = Weak.Get())
            {
                Hooks.SetProxyDisableDistance(*Mesh, Hooks.OwnDisableDistance(*Mesh));
            }
        }
    }

    TArray<UMeshComponent*> FScopedMotionHold::MeshesOf(UWorld* World)
    {
        TArray<UMeshComponent*> Out;
        if (!World)
        {
            return Out;
        }
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            It->ForEachComponent<UMeshComponent>(/*bIncludeFromChildActors*/ false,
                [&Out](UMeshComponent* Mesh) { Out.Add(Mesh); });
        }
        return Out;
    }
}
