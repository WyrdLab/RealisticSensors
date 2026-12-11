#include "Control/RsContextKey.h"
#include "Control/SensorWorldSubsystem.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"

ARsContextKey::ARsContextKey()
{
    PrimaryActorTick.bCanEverTick = false;
    // A root, so the actor can be placed and moved in a level like any other; it renders nothing.
    RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void ARsContextKey::BeginPlay()
{
    Super::BeginPlay();

    if (USensorWorldSubsystem* Subsystem = GetWorld()->GetSubsystem<USensorWorldSubsystem>())
    {
        Subsystem->RegisterContextKey(this);   // a refusal is its Error
    }
}

void ARsContextKey::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (UWorld* World = GetWorld())
    {
        if (USensorWorldSubsystem* Subsystem = World->GetSubsystem<USensorWorldSubsystem>())
        {
            Subsystem->UnregisterContextKey(this);
        }
    }

    Super::EndPlay(EndPlayReason);
}
