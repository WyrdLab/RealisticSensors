#include "Visualization/SensorPreviewComponent.h"

#if WITH_EDITOR
#include "Camera/CameraComponent.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Components/SceneCaptureComponent2D.h"
#include "GameFramework/Actor.h"
#include "Core/LogCategories.h"
#endif

// ============================================================================
// Construction
// ============================================================================

USensorPreviewComponent::USensorPreviewComponent()
{
    PrimaryComponentTick.bCanEverTick = false;

#if WITH_EDITORONLY_DATA
    bAutoSync = true;
    bShowAllFrustums = false;
    SelectedSensorIndex = 0;
#endif
}

#if WITH_EDITOR

// ============================================================================
// UActorComponent Interface
// ============================================================================

void USensorPreviewComponent::OnRegister()
{
    Super::OnRegister();

    CreatePreviewCamera();
    RefreshSensors();
}

void USensorPreviewComponent::OnUnregister()
{
    DestroyPreviewCamera();
    Super::OnUnregister();
}

void USensorPreviewComponent::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
    Super::PostEditChangeProperty(Event);

    if (!Event.Property)
    {
        return;
    }

    FName PropertyName = Event.Property->GetFName();

    if (PropertyName == GET_MEMBER_NAME_CHECKED(USensorPreviewComponent, SelectedSensorIndex))
    {
        // Clamp to valid range
        if (CachedSensors.Num() > 0)
        {
            SelectedSensorIndex = FMath::Clamp(SelectedSensorIndex, 0, CachedSensors.Num() - 1);
        }
        else
        {
            SelectedSensorIndex = 0;
        }
        
        if (bAutoSync)
        {
            SyncToSensor();
        }
    }
}

// ============================================================================
// Preview Control
// ============================================================================

void USensorPreviewComponent::RefreshSensors()
{
    CachedSensors.Empty();

    AActor* Owner = GetOwner();
    if (!Owner)
    {
        UpdateAvailableSensorNames();
        return;
    }

    // Find all scene components implementing ISensorInterface
    TArray<USceneComponent*> SceneComponents;
    Owner->GetComponents<USceneComponent>(SceneComponents);

    for (USceneComponent* Component : SceneComponents)
    {
        if (!Component || Component == PreviewCamera)
        {
            continue;
        }

        ISensorInterface* SensorInterface = Cast<ISensorInterface>(Component);
        if (!SensorInterface)
        {
            continue;
        }

        TScriptInterface<ISensorInterface> ScriptInterface;
        ScriptInterface.SetObject(Component);
        ScriptInterface.SetInterface(SensorInterface);
        CachedSensors.Add(ScriptInterface);
    }

    UpdateAvailableSensorNames();

    // Clamp index to valid range
    if (CachedSensors.Num() > 0)
    {
        SelectedSensorIndex = FMath::Clamp(SelectedSensorIndex, 0, CachedSensors.Num() - 1);
        if (bAutoSync)
        {
            SyncToSensor();
        }
    }
    else
    {
        SelectedSensorIndex = 0;
    }

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorPreviewComponent: Found %d sensors on %s"),
        CachedSensors.Num(), *Owner->GetName());
}

void USensorPreviewComponent::SyncToSensor()
{
    UpdatePreviewFromSensor();
}

//void USensorPreviewComponent::CapturePreview()
//{
//    TScriptInterface<ISensorInterface> ActiveSensor = GetActiveSensor();
//    if (!ActiveSensor)
//    {
//        UE_LOG(LogRealisticSensors, Warning, TEXT("SensorPreviewComponent: No active sensor selected"));
//        return;
//    }
//
//    // Initialize if needed, then capture
//    if (!ActiveSensor->IsInitialized())
//    {
//        ActiveSensor->InitializeSensor();
//    }
//
//    ActiveSensor->CaptureNow();
//
//    UE_LOG(LogRealisticSensors, Log, TEXT("SensorPreviewComponent: Captured preview from %s"),
//        *ActiveSensor->GetSensorName());
//}

TScriptInterface<ISensorInterface> USensorPreviewComponent::GetActiveSensor() const
{
    if (CachedSensors.IsValidIndex(SelectedSensorIndex))
    {
        return CachedSensors[SelectedSensorIndex];
    }
    return TScriptInterface<ISensorInterface>();
}

TArray<TScriptInterface<ISensorInterface>> USensorPreviewComponent::GetAvailableSensors() const
{
    return CachedSensors;
}

// ============================================================================
// Internal Methods
// ============================================================================

void USensorPreviewComponent::CreatePreviewCamera()
{
    if (PreviewCamera)
    {
        return;
    }

    AActor* Owner = GetOwner();
    if (!Owner)
    {
        return;
    }

    // Create camera owned by this component, attached to actor's root
    PreviewCamera = NewObject<UCameraComponent>(this, TEXT("PreviewCamera"));
    if (PreviewCamera)
    {
        PreviewCamera->SetupAttachment(Owner->GetRootComponent());
        PreviewCamera->RegisterComponent();
        PreviewCamera->bUsePawnControlRotation = false;

        // Default settings
        PreviewCamera->SetFieldOfView(90.0f);
        PreviewCamera->SetConstraintAspectRatio(false);
        
        UE_LOG(LogRealisticSensors, Log, TEXT("SensorPreviewComponent: Created preview camera"));
    }
}

void USensorPreviewComponent::DestroyPreviewCamera()
{
    if (PreviewCamera)
    {
        PreviewCamera->DestroyComponent();
        PreviewCamera = nullptr;
    }
}

void USensorPreviewComponent::UpdatePreviewFromSensor()
{
    if (!PreviewCamera)
    {
        CreatePreviewCamera();
    }

    TScriptInterface<ISensorInterface> ActiveSensor = GetActiveSensor();
    if (!PreviewCamera || !ActiveSensor)
    {
        return;
    }

    // Get the sensor as a scene component for transform
    UObject* SensorObj = ActiveSensor.GetObject();
    USceneComponent* SensorComponent = Cast<USceneComponent>(SensorObj);
    if (!SensorComponent)
    {
        return;
    }

    // Sync transform
    PreviewCamera->SetWorldTransform(SensorComponent->GetComponentTransform());

    // Try CameraSensorBase first for full property sync
    UCameraSensorBase* CameraSensor = Cast<UCameraSensorBase>(SensorObj);
    if (CameraSensor)
    {
        PreviewCamera->SetFieldOfView(CameraSensor->FOVAngle);

        if (CameraSensor->ProjectionType == ECameraProjectionMode::Orthographic)
        {
            PreviewCamera->SetProjectionMode(ECameraProjectionMode::Orthographic);
            PreviewCamera->SetOrthoWidth(CameraSensor->OrthoWidth);
        }
        else
        {
            PreviewCamera->SetProjectionMode(ECameraProjectionMode::Perspective);
        }

        // Constrain aspect ratio to match sensor resolution
        float AspectRatio = CameraSensor->GetAspectRatio();
        PreviewCamera->bConstrainAspectRatio = true;
        PreviewCamera->AspectRatio = AspectRatio;

        UE_LOG(LogRealisticSensors, Log,
            TEXT("SensorPreviewComponent: Synced to '%s' (FOV=%.1f, %dx%d, aspect=%.3f)"),
            *ActiveSensor->GetSensorName(), CameraSensor->FOVAngle,
            CameraSensor->GetImageWidth(), CameraSensor->GetImageHeight(), AspectRatio);
    }
    else
    {
        // Fallback: plain USceneCaptureComponent2D (non-RealisticSensors capture)
        USceneCaptureComponent2D* SceneCapture = Cast<USceneCaptureComponent2D>(SensorObj);
        if (SceneCapture)
        {
            PreviewCamera->SetFieldOfView(SceneCapture->FOVAngle);

            if (SceneCapture->ProjectionType == ECameraProjectionMode::Orthographic)
            {
                PreviewCamera->SetProjectionMode(ECameraProjectionMode::Orthographic);
                PreviewCamera->SetOrthoWidth(SceneCapture->OrthoWidth);
            }
            else
            {
                PreviewCamera->SetProjectionMode(ECameraProjectionMode::Perspective);
            }

            // No resolution info available — unconstrain aspect
            PreviewCamera->bConstrainAspectRatio = false;

            UE_LOG(LogRealisticSensors, Log,
                TEXT("SensorPreviewComponent: Synced to '%s' (FOV=%.1f, no resolution info)"),
                *ActiveSensor->GetSensorName(), SceneCapture->FOVAngle);
        }
        else
        {
            // Non-camera sensor (future: IMU, LiDAR) — transform only
            PreviewCamera->SetFieldOfView(90.0f);
            PreviewCamera->SetProjectionMode(ECameraProjectionMode::Perspective);
            PreviewCamera->bConstrainAspectRatio = false;

            UE_LOG(LogRealisticSensors, Log,
                TEXT("SensorPreviewComponent: Synced transform to '%s' (non-camera sensor)"),
                *ActiveSensor->GetSensorName());
        }
    }
}

void USensorPreviewComponent::UpdateAvailableSensorNames()
{
#if WITH_EDITORONLY_DATA
    AvailableSensorNames.Empty();

    for (int32 i = 0; i < CachedSensors.Num(); i++)
    {
        const TScriptInterface<ISensorInterface>& Sensor = CachedSensors[i];
        if (Sensor)
        {
            AvailableSensorNames.Add(FString::Printf(TEXT("[%d] %s"), i, *Sensor->GetSensorName()));
        }
    }
#endif
}

#endif // WITH_EDITOR
