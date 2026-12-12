#include "Visualization/SensorDisplay.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/Canvas.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "UObject/ConstructorHelpers.h"
#include "Core/LogCategories.h"

// ============================================================================
// Construction
// ============================================================================

ASensorDisplay::ASensorDisplay()
{
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.bStartWithTickEnabled = true;

    // Create root scene component
    RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));

    // Create display mesh (plane)
    DisplayMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("DisplayMesh"));
    DisplayMesh->SetupAttachment(RootComponent);
    DisplayMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    DisplayMesh->SetCastShadow(false);

    // Load default plane mesh
    static ConstructorHelpers::FObjectFinder<UStaticMesh> PlaneMesh(
        TEXT("/Engine/BasicShapes/Plane.Plane"));
    if (PlaneMesh.Succeeded())
    {
        DisplayMesh->SetStaticMesh(PlaneMesh.Object);
    }

    // Try to load default display material
    static ConstructorHelpers::FObjectFinder<UMaterialInterface> DefaultMaterial(
        TEXT("/RealisticSensors/Materials/MI_SensorDisplay.MI_SensorDisplay"));
    if (DefaultMaterial.Succeeded())
    {
        BaseMaterial = DefaultMaterial.Object;
    }
}

// ============================================================================
// AActor Interface
// ============================================================================

void ASensorDisplay::BeginPlay()
{
    Super::BeginPlay();

    ResolveTargetSensor();
    InitializeDisplay();
    UpdateMaterialBinding();
    
    // Capture initial snapshot if not in live mode
    if (UpdateMode != ESensorDisplayUpdateMode::Live)
    {
        CaptureSnapshot();
    }
}

void ASensorDisplay::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    CachedSensor.Reset();
    CachedSourceRT.Reset();
    SnapshotRT = nullptr;

    Super::EndPlay(EndPlayReason);
}

void ASensorDisplay::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);

    // Handle auto-rebind if sensor became invalid
    if (!CachedSensor.IsValid() && bAutoRebind && TargetActor)
    {
        TryRebind();
    }

    // Check if source RT changed
    UTextureRenderTarget2D* CurrentSourceRT = GetSourceRenderTarget();
    if (CurrentSourceRT != CachedSourceRT.Get())
    {
        CachedSourceRT = CurrentSourceRT;
        
        if (UpdateMode == ESensorDisplayUpdateMode::Live)
        {
            ApplyTextureToMaterial(CurrentSourceRT);
        }
        
        // Update aspect ratio if dimensions changed
        if (CurrentSourceRT && CurrentSourceRT->SizeX > 0 && CurrentSourceRT->SizeY > 0)
        {
            float NewAspect = static_cast<float>(CurrentSourceRT->SizeX) / static_cast<float>(CurrentSourceRT->SizeY);
            if (!FMath::IsNearlyEqual(NewAspect, CachedAspectRatio, 0.01f))
            {
                CachedAspectRatio = NewAspect;
                UpdateMeshScale();
            }
        }
    }

    // Handle snapshot mode updates
    if (UpdateMode == ESensorDisplayUpdateMode::Timer)
    {
        TimeSinceLastUpdate += DeltaTime;
        if (TimeSinceLastUpdate >= UpdateInterval)
        {
            TimeSinceLastUpdate = 0.0f;
            CaptureSnapshot();
        }
    }
}

#if WITH_EDITOR
void ASensorDisplay::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    FName PropertyName = PropertyChangedEvent.Property ? 
        PropertyChangedEvent.Property->GetFName() : NAME_None;

    if (PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, DisplayWidth))
    {
        UpdateMeshScale();
    }
    else if (PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, BaseMaterial) ||
             PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, TextureParameterName) ||
             PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, EmissiveParameterName))
    {
        SetupMaterial();
        UpdateMaterialBinding();
    }
    else if (PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, EmissiveStrength))
    {
        if (DynamicMaterial)
        {
            DynamicMaterial->SetScalarParameterValue(EmissiveParameterName, EmissiveStrength);
        }
    }
    else if (PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, TargetActor) ||
             PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, TargetSensorName))
    {
        ResolveTargetSensor();
        UpdateAspectRatioFromSensor();
        UpdateMeshScale();
        UpdateMaterialBinding();
    }
    else if (PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, DisplaySource))
    {
        CachedSourceRT.Reset();
        UpdateMaterialBinding();
    }
    else if (PropertyName == GET_MEMBER_NAME_CHECKED(ASensorDisplay, UpdateMode))
    {
        TimeSinceLastUpdate = 0.0f;
        UpdateMaterialBinding();
        if (UpdateMode != ESensorDisplayUpdateMode::Live)
        {
            CaptureSnapshot();
        }
    }
}

void ASensorDisplay::OnConstruction(const FTransform& Transform)
{
    Super::OnConstruction(Transform);

    ResolveTargetSensor();
    if (UpdateAspectRatioFromSensor())
    {
        UpdateMeshScale();
    }

    if (!DynamicMaterial)
    {
        SetupMaterial();
    }
}
#endif

// ============================================================================
// Sensor Binding
// ============================================================================

TArray<FName> ASensorDisplay::GetAvailableSensorNames() const
{
    TArray<FName> Names;
    
    if (TargetActor)
    {
        TArray<UCameraSensorBase*> Sensors;
        TargetActor->GetComponents<UCameraSensorBase>(Sensors, true);
        
        for (UCameraSensorBase* Sensor : Sensors)
        {
            if (Sensor)
            {
                Names.Add(Sensor->GetFName());
            }
        }
    }
    
    if (Names.Num() == 0)
    {
        Names.Add(NAME_None);
    }
    
    return Names;
}

UCameraSensorBase* ASensorDisplay::GetTargetSensor() const
{
    return CachedSensor.Get();
}

void ASensorDisplay::SetTargetSensor(UCameraSensorBase* Sensor)
{
    CachedSensor = Sensor;
    
    if (Sensor)
    {
        TargetActor = Sensor->GetOwner();
        TargetSensorName = Sensor->GetFName();
    }
    else
    {
        TargetActor = nullptr;
        TargetSensorName = NAME_None;
    }
    
    CachedSourceRT.Reset();
    UpdateMaterialBinding();
}

void ASensorDisplay::ResolveTargetSensor()
{
    CachedSensor.Reset();
    
    if (!TargetActor || TargetSensorName.IsNone())
    {
        return;
    }
    
    // Find component by name
    TArray<UCameraSensorBase*> Sensors;
    TargetActor->GetComponents<UCameraSensorBase>(Sensors, true);
    
    for (UCameraSensorBase* Sensor : Sensors)
    {
        if (Sensor && Sensor->GetFName() == TargetSensorName)
        {
            CachedSensor = Sensor;
            return;
        }
    }
    
    // If exact name not found, try first sensor
    if (Sensors.Num() > 0 && Sensors[0])
    {
        CachedSensor = Sensors[0];
        TargetSensorName = Sensors[0]->GetFName();
    }
}

void ASensorDisplay::TryRebind()
{
    if (!TargetActor)
    {
        return;
    }

    TArray<UCameraSensorBase*> Sensors;
    TargetActor->GetComponents<UCameraSensorBase>(Sensors, true);

    if (Sensors.Num() > 0 && Sensors[0])
    {
        CachedSensor = Sensors[0];
        TargetSensorName = Sensors[0]->GetFName();
        CachedSourceRT.Reset();
        UpdateMaterialBinding();
    }
}

// ============================================================================
// Display Configuration
// ============================================================================

void ASensorDisplay::SetDisplaySource(ESensorDisplaySource NewSource)
{
    if (DisplaySource != NewSource)
    {
        DisplaySource = NewSource;
        CachedSourceRT.Reset();
        UpdateMaterialBinding();
    }
}

void ASensorDisplay::ToggleDisplaySource()
{
    SetDisplaySource(DisplaySource == ESensorDisplaySource::RenderTarget 
        ? ESensorDisplaySource::Visualization 
        : ESensorDisplaySource::RenderTarget);
}

// ============================================================================
// Update Mode
// ============================================================================

void ASensorDisplay::SetUpdateMode(ESensorDisplayUpdateMode NewMode)
{
    if (UpdateMode != NewMode)
    {
        UpdateMode = NewMode;
        TimeSinceLastUpdate = 0.0f;
        UpdateMaterialBinding();
        
        if (UpdateMode != ESensorDisplayUpdateMode::Live)
        {
            CaptureSnapshot();
        }
    }
}

void ASensorDisplay::CaptureSnapshot()
{
    UTextureRenderTarget2D* SourceRT = GetSourceRenderTarget();
    if (!SourceRT)
    {
        return;
    }

    EnsureSnapshotRT(SourceRT->SizeX, SourceRT->SizeY);
    
    if (SnapshotRT)
    {
        CopyToSnapshotRT();
    }
}

// ============================================================================
// Runtime Control
// ============================================================================

void ASensorDisplay::RefreshDisplay()
{
    ResolveTargetSensor();
    CachedSourceRT.Reset();
    UpdateMaterialBinding();
    
    if (UpdateAspectRatioFromSensor())
    {
        UpdateMeshScale();
    }
    
    if (UpdateMode != ESensorDisplayUpdateMode::Live)
    {
        CaptureSnapshot();
    }
}

void ASensorDisplay::ClearDisplay()
{
    ApplyTextureToMaterial(nullptr);
}

void ASensorDisplay::SetDisplayWidth(float Width)
{
    DisplayWidth = FMath::Max(1.0f, Width);
    UpdateMeshScale();
}

bool ASensorDisplay::IsDisplayingValidContent() const
{
    if (UpdateMode == ESensorDisplayUpdateMode::Live)
    {
        return CachedSourceRT.IsValid();
    }
    return SnapshotRT != nullptr;
}

// ============================================================================
// Internal Methods
// ============================================================================

void ASensorDisplay::InitializeDisplay()
{
    SetupMaterial();
    UpdateMeshScale();
}

void ASensorDisplay::SetupMaterial()
{
    if (!BaseMaterial)
    {
        BaseMaterial = LoadObject<UMaterialInterface>(nullptr,
            TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"));
    }

    if (BaseMaterial)
    {
        DynamicMaterial = UMaterialInstanceDynamic::Create(BaseMaterial, this);
        
        if (DynamicMaterial)
        {
            DynamicMaterial->SetScalarParameterValue(EmissiveParameterName, EmissiveStrength);
            
            if (DisplayMesh)
            {
                DisplayMesh->SetMaterial(0, DynamicMaterial);
            }
        }
    }
}

void ASensorDisplay::UpdateMeshScale()
{
    if (!DisplayMesh)
    {
        return;
    }

    float Height = DisplayWidth / CachedAspectRatio;
    float ScaleX = DisplayWidth / 100.0f;
    float ScaleY = Height / 100.0f;

    DisplayMesh->SetRelativeScale3D(FVector(ScaleX, ScaleY, 1.0f));
}

UTextureRenderTarget2D* ASensorDisplay::GetSourceRenderTarget() const
{
    UCameraSensorBase* Sensor = CachedSensor.Get();
    if (!Sensor)
    {
        return nullptr;
    }

    switch (DisplaySource)
    {
        case ESensorDisplaySource::RenderTarget:
            return Sensor->GetRenderTarget();

        case ESensorDisplaySource::Visualization:
            return Sensor->GetVisualizationRenderTarget();

        default:
            return nullptr;
    }
}

namespace
{
    /** Is what this target holds a screen-encoded picture (its display gamma is the tonemapper's curve)? */
    bool IsScreenEncoded(const UTextureRenderTarget2D* Target)
    {
        return Target && Target->GetDisplayGamma() > 1.0f;
    }
}

void ASensorDisplay::ApplyTextureToMaterial(UTextureRenderTarget2D* Texture)
{
    if (DynamicMaterial)
    {
        DynamicMaterial->SetTextureParameterValue(TextureParameterName, Texture);

        // HDR sources need exposure compensation, LDR (visualization) doesn't
        bool bIsHDR = (DisplaySource == ESensorDisplaySource::RenderTarget) &&
            CachedSensor.IsValid() && CachedSensor->IsHDR();
        DynamicMaterial->SetScalarParameterValue(TEXT("IsHDRSource"), bIsHDR ? 1.0f : 0.0f);

        // The material samples the texture as light, so a screen-encoded picture must be decoded first (RS ADR-0056).
        // A snapshot is a plain linear target: whether its picture is encoded was kept when it was copied.
        const bool bIsEncoded = Texture && Texture == SnapshotRT ? bSnapshotIsEncoded : IsScreenEncoded(Texture);
        DynamicMaterial->SetScalarParameterValue(TEXT("IsEncodedSource"), bIsEncoded ? 1.0f : 0.0f);
    }
}

bool ASensorDisplay::UpdateAspectRatioFromSensor()
{
    UTextureRenderTarget2D* RT = GetSourceRenderTarget();
    if (RT && RT->SizeX > 0 && RT->SizeY > 0)
    {
        CachedAspectRatio = static_cast<float>(RT->SizeX) / static_cast<float>(RT->SizeY);
        return true;
    }
    
    UCameraSensorBase* Sensor = CachedSensor.Get();
    if (Sensor)
    {
        int32 Width = Sensor->GetImageWidth();
        int32 Height = Sensor->GetImageHeight();
        if (Width > 0 && Height > 0)
        {
            CachedAspectRatio = static_cast<float>(Width) / static_cast<float>(Height);
            return true;
        }
    }
    
    return false;
}

void ASensorDisplay::EnsureSnapshotRT(int32 Width, int32 Height)
{
    if (Width <= 0 || Height <= 0)
    {
        return;
    }

    if (!SnapshotRT || SnapshotWidth != Width || SnapshotHeight != Height)
    {
        SnapshotRT = NewObject<UTextureRenderTarget2D>(this, TEXT("SnapshotRT"));
        SnapshotRT->RenderTargetFormat = RTF_RGBA8;
        SnapshotRT->InitAutoFormat(Width, Height);
        SnapshotRT->UpdateResourceImmediate(true);
        
        SnapshotWidth = Width;
        SnapshotHeight = Height;

        if (UpdateMode != ESensorDisplayUpdateMode::Live)
        {
            ApplyTextureToMaterial(SnapshotRT);
        }
    }
}

void ASensorDisplay::CopyToSnapshotRT()
{
    UTextureRenderTarget2D* SourceRT = GetSourceRenderTarget();
    if (!SourceRT || !SnapshotRT)
    {
        return;
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    UCanvas* Canvas = nullptr;
    FVector2D CanvasSize;
    FDrawToRenderTargetContext Context;
    
    UKismetRenderingLibrary::BeginDrawCanvasToRenderTarget(World, SnapshotRT, Canvas, CanvasSize, Context);
    
    if (Canvas)
    {
        Canvas->K2_DrawTexture(
            SourceRT,
            FVector2D::ZeroVector,
            CanvasSize,
            FVector2D::ZeroVector,
            FVector2D::UnitVector,
            FLinearColor::White,
            EBlendMode::BLEND_Opaque
        );
    }
    
    UKismetRenderingLibrary::EndDrawCanvasToRenderTarget(World, Context);

    bSnapshotIsEncoded = IsScreenEncoded(SourceRT);   // the canvas copies the bytes as they are
    if (UpdateMode != ESensorDisplayUpdateMode::Live)
    {
        ApplyTextureToMaterial(SnapshotRT);
    }
}

void ASensorDisplay::UpdateMaterialBinding()
{
    if (!DynamicMaterial)
    {
        return;
    }

    if (UpdateMode == ESensorDisplayUpdateMode::Live)
    {
        UTextureRenderTarget2D* SourceRT = GetSourceRenderTarget();
        CachedSourceRT = SourceRT;
        ApplyTextureToMaterial(SourceRT);
    }
    else
    {
        UTextureRenderTarget2D* SourceRT = GetSourceRenderTarget();
        if (SourceRT)
        {
            EnsureSnapshotRT(SourceRT->SizeX, SourceRT->SizeY);
        }
        ApplyTextureToMaterial(SnapshotRT);
    }
}
