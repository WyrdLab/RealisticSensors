// An actor class whose child-actor component is a NATIVE DEFAULT SUB-OBJECT — nested under the
// class default object, not a construction-script template. The sun-table bake's Blueprint walk
// meets such a component INSIDE its object-hash iteration over the default object, which is the
// one place it must only note the child class and walk it afterwards
// (RealisticSensors.Thermal.MeshSunTableExtraAssetsNestedChildActor).
#pragma once

#include "CoreMinimal.h"
#include "Components/ChildActorComponent.h"
#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "TestChildActorHost.generated.h"

UCLASS()
class ATestChildActorHost : public AActor
{
    GENERATED_BODY()

public:
    ATestChildActorHost()
    {
        RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
        Payload = CreateDefaultSubobject<UChildActorComponent>(TEXT("Payload"));
        Payload->SetupAttachment(RootComponent);
    }

    UPROPERTY()
    TObjectPtr<UChildActorComponent> Payload;
};
