#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Core/SensorInterface.h"
#include "SensorPreviewComponent.generated.h"

class UCameraComponent;

/**
 * USensorPreviewComponent
 *
 * EXPERIMENTAL - Editor-only component providing sensor visualization and preview.
 *
 * Features:
 * - SelectedSensorIndex picks the active sensor among the actor's sensors (AvailableSensorNames)
 * - Preview camera that syncs to selected sensor's transform/FOV (on a sync, not continuously)
 * - Right-click -> Pilot to view from sensor's perspective
 *
 * Known Limitations:
 * - Aspect ratio/post-process sync may not work reliably
 * - bShowAllFrustums not yet implemented
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API USensorPreviewComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    USensorPreviewComponent();

#if WITH_EDITORONLY_DATA
    /**
     * Index of the selected sensor for preview.
     * Corresponds to position in AvailableSensorNames list; an edit is clamped to the sensors found.
     */
    UPROPERTY(EditAnywhere, Category = "Realistic Sensors", meta = (ClampMin = "0"))
    int32 SelectedSensorIndex = 0;

    /**
     * Auto-sync preview camera when active sensor changes (an edit of SelectedSensorIndex) and when
     * RefreshSensors finds sensors.
     */
    UPROPERTY(EditAnywhere, Category = "Realistic Sensors")
    bool bAutoSync = true;

    /**
     * NOT YET IMPLEMENTED - Show debug frustum visualization for all sensors.
     */
    UPROPERTY(EditAnywhere, Category = "Realistic Sensors", meta = (DisplayName = "Show All Frustums (NYI)"))
    bool bShowAllFrustums = false;

    /**
     * Names of available sensors (read-only display).
     */
    UPROPERTY(VisibleAnywhere, Category = "Realistic Sensors")
    TArray<FString> AvailableSensorNames;

    /** Preview camera - owned by this component, attached to actor */
    UPROPERTY()
    TObjectPtr<UCameraComponent> PreviewCamera;

    /** Cached sensors for quick lookup */
    TArray<TScriptInterface<ISensorInterface>> CachedSensors;
#endif

#if WITH_EDITOR
    // ========================================================================
    // UActorComponent Interface
    // ========================================================================

    virtual void OnRegister() override;
    virtual void OnUnregister() override;
    virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;

    // ========================================================================
    // Preview Control
    // ========================================================================

    /**
     * Refresh the list of available sensors on this actor.
     * Call after adding/removing sensor components dynamically.
     */
    UFUNCTION(CallInEditor, Category = "Realistic Sensors")
    void RefreshSensors();

    /**
     * Sync preview camera transform/FOV to active sensor.
     */
    UFUNCTION(CallInEditor, Category = "Realistic Sensors")
    void SyncToSensor();

    ///**
    // * Capture a single preview frame from active sensor.
    // */
    //UFUNCTION(CallInEditor, Category = "Realistic Sensors")
    //void CapturePreview();

    /**
     * Get the currently selected sensor.
     * @return The sensor at SelectedSensorIndex; empty when the list has no sensor there.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors")
    TScriptInterface<ISensorInterface> GetActiveSensor() const;

    /**
     * Get all sensors on this actor implementing ISensorInterface.
     * @return The sensors found by the last RefreshSensors (it runs at registration in the editor);
     *         empty before it runs.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors")
    TArray<TScriptInterface<ISensorInterface>> GetAvailableSensors() const;

private:
    void CreatePreviewCamera();
    void DestroyPreviewCamera();
    void UpdatePreviewFromSensor();
    void UpdateAvailableSensorNames();
#endif
};
