// An actor class that HOSTS a World sensor as a native default sub-object — what a Blueprint
// with a sensor component is. The sensor registers with the world recorder in its own BeginPlay,
// which runs when the ACTOR begins play: before SpawnActor returns once the world has begun play,
// and only after FinishSpawning for a deferred spawn. The actor-name tests need exactly that
// order (RealisticSensors.ActorNames.SetRsName.SensorHostIsNamedBeforeItBeginsPlay).
#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "TestSensor.h"
#include "TestSensorHost.generated.h"

UCLASS()
class ATestSensorHost : public AActor
{
    GENERATED_BODY()

public:
    ATestSensorHost()
    {
        RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
        Cam = CreateDefaultSubobject<UTestSensor>(TEXT("Cam"));
        Cam->SetupAttachment(RootComponent);
        Cam->GetCommonSettings().ControlMode = ESensorControlMode::World;
        Cam->GetCommonSettings().bExportConfigMetadata = false;
    }

    UPROPERTY()
    TObjectPtr<UTestSensor> Cam;
};
