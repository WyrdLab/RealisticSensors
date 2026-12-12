#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "SensorDisplay.generated.h"

class UStaticMeshComponent;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UTextureRenderTarget2D;
class UCameraSensorBase;

/**
 * Display source selection.
 */
UENUM(BlueprintType)
enum class ESensorDisplaySource : uint8
{
    /** Show main render target. */
    RenderTarget        UMETA(DisplayName = "Render Target"),
    
    /** Show visualization render target (if available). */
    Visualization       UMETA(DisplayName = "Visualization")
};

/**
 * Display update mode.
 */
UENUM(BlueprintType)
enum class ESensorDisplayUpdateMode : uint8
{
    /** Update every frame (live). */
    Live                UMETA(DisplayName = "Live"),
    
    /** Update at fixed intervals. */
    Timer               UMETA(DisplayName = "Timer"),
    
    /** Update only on manual trigger. */
    Manual              UMETA(DisplayName = "Manual")
};

/**
 * ASensorDisplay
 * 
 * In-world display actor for camera sensor outputs.
 * Shows sensor render targets on a plane in the world.
 * 
 * Features:
 * - Displays render target or visualization from any camera sensor
 * - Live, timer, or manual update modes
 * - Configurable size and material
 */
UCLASS(BlueprintType, Blueprintable, ClassGroup = "RealisticSensors")
class REALISTICSENSORS_API ASensorDisplay : public AActor
{
    GENERATED_BODY()

public:
    ASensorDisplay();

    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void Tick(float DeltaTime) override;

#if WITH_EDITOR
    virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
    virtual void OnConstruction(const FTransform& Transform) override;
#endif

    // ========================================================================
    // Sensor Binding
    // ========================================================================

    /** Actor containing the target sensor. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    TObjectPtr<AActor> TargetActor;

    /** Name of the sensor component to display (compared ignoring case). When TargetActor has no
     *  camera sensor of that name, its first camera sensor is shown and this name is set to it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (GetOptions = "GetAvailableSensorNames"))
    FName TargetSensorName;

    /** Automatically rebind, each tick, to TargetActor's first camera sensor if the bound sensor
     *  becomes invalid. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    bool bAutoRebind = true;

    /** Get list of available sensor names on TargetActor.
     *  @return The names of TargetActor's camera sensors; just None when it has none or is unset. */
    UFUNCTION()
    TArray<FName> GetAvailableSensorNames() const;

    /** Get the currently bound sensor.
     *  @return The sensor; nullptr when none is bound or it was destroyed. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Display")
    UCameraSensorBase* GetTargetSensor() const;

    /** Set target sensor directly.
     *  @param Sensor  The camera sensor to show; its owner becomes TargetActor. nullptr unbinds. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void SetTargetSensor(UCameraSensorBase* Sensor);

    // ========================================================================
    // Display Configuration
    // ========================================================================

    /** Which render target to display. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    ESensorDisplaySource DisplaySource = ESensorDisplaySource::RenderTarget;

    /** Set display source.
     *  @param NewSource  RenderTarget (the capture target) or Visualization (the 8-bit preview). */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void SetDisplaySource(ESensorDisplaySource NewSource);

    /** Toggle between RenderTarget and Visualization sources. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void ToggleDisplaySource();

    // ========================================================================
    // Update Mode
    // ========================================================================

    /** How the display updates. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    ESensorDisplayUpdateMode UpdateMode = ESensorDisplayUpdateMode::Live;

    /** Update interval in seconds of game time (for Timer mode). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "UpdateMode == ESensorDisplayUpdateMode::Timer", 
                ClampMin = "0.001", UIMin = "0.016"))
    float UpdateInterval = 0.1f;

    /** Set update mode.
     *  @param NewMode  Live, Timer or Manual; switching to Timer or Manual takes a snapshot at once. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void SetUpdateMode(ESensorDisplayUpdateMode NewMode);

    /** Capture a snapshot (for Timer/Manual modes). */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void CaptureSnapshot();

    // ========================================================================
    // Appearance
    // ========================================================================

    /** Display width in world units. Height is calculated from aspect ratio. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (ClampMin = "1.0", UIMin = "10.0"))
    float DisplayWidth = 100.0f;

    /** Base material for display. Must have the texture parameter TextureParameterName; the
     *  display also sets its scalars EmissiveParameterName, IsHDRSource and IsEncodedSource (1: the
     *  texture is screen-encoded, decode it). Default
     *  MI_SensorDisplay; null: the engine's default material, which shows no sensor image. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    TObjectPtr<UMaterialInterface> BaseMaterial;

    /** Name of texture parameter in material. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FName TextureParameterName = TEXT("DisplayTexture");

    /** Emissive strength multiplier. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (ClampMin = "0.0"))
    float EmissiveStrength = 1.0f;

    /** Name of emissive parameter in material. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FName EmissiveParameterName = TEXT("EmissiveStrength");

    /** Set display width.
     *  @param Width  Width in world units (cm), at least 1; the height follows the aspect ratio. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void SetDisplayWidth(float Width);

    // ========================================================================
    // Components
    // ========================================================================

    /** Display mesh component. */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    TObjectPtr<UStaticMeshComponent> DisplayMesh;

    // ========================================================================
    // Runtime Control
    // ========================================================================

    /** Refresh display binding and appearance. */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void RefreshDisplay();

    /** Clear display (show nothing). */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Display")
    void ClearDisplay();

    /** Check if displaying valid content.
     *  @return In Live mode, true when a sensor render target is bound; otherwise true once a
     *          snapshot exists. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Display")
    bool IsDisplayingValidContent() const;

    /** Get the dynamic material instance.
     *  @return The display's material instance; nullptr before the display is set up. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Realistic Sensors|Display")
    UMaterialInstanceDynamic* GetDisplayMaterial() const { return DynamicMaterial; }

protected:
    /** The display mesh's material instance, made from BaseMaterial; the sensor's texture is
     *  set on it. */
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> DynamicMaterial;

    /** Timer and Manual modes: the RGBA8 copy of the source render target that the display shows,
     *  sized to the source and remade when the source's size changes. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> SnapshotRT;

    TWeakObjectPtr<UCameraSensorBase> CachedSensor;
    TWeakObjectPtr<UTextureRenderTarget2D> CachedSourceRT;
    float CachedAspectRatio = 16.0f / 9.0f;
    float TimeSinceLastUpdate = 0.0f;
    int32 SnapshotWidth = 0;
    /** Whether the picture SnapshotRT holds is screen-encoded: that of the source it was copied from. */
    bool bSnapshotIsEncoded = false;
    int32 SnapshotHeight = 0;

    void InitializeDisplay();
    void SetupMaterial();
    void UpdateMeshScale();
    UTextureRenderTarget2D* GetSourceRenderTarget() const;
    void ApplyTextureToMaterial(UTextureRenderTarget2D* Texture);
    void ResolveTargetSensor();
    void TryRebind();
    bool UpdateAspectRatioFromSensor();
    void EnsureSnapshotRT(int32 Width, int32 Height);
    void CopyToSnapshotRT();
    void UpdateMaterialBinding();
};
