// ThermalBranchSettings.h — the project settings of the thermal camera's material mode (RS ADR-0057).
#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "ThermalBranchSettings.generated.h"

/**
 * Where the thermal camera's material mode keeps its two marks, one per object and one per view
 * (EThermalSourceMode::Material).
 *
 * Both are baked into the plugin's material functions when they are built (Content/Python/thermal_scene_build.py
 * reads these settings), so a change here needs a rebuild of the functions and a recompile of every edited material.
 * Set in the project's DefaultGame.ini, section [/Script/RealisticSensors.RsThermalBranchSettings].
 *
 * NOTE: the section is named after this class, whose name is kept so that a project's settings keep their place.
 */
UCLASS(config = Game, defaultconfig, BlueprintType,
       meta = (DisplayName = "Realistic Sensors: Thermal Material Mode"))
class REALISTICSENSORS_API URsThermalBranchSettings : public UDeveloperSettings
{
    GENERATED_BODY()

public:
    /** The custom primitive data slot that carries an object's row of the thermal table, [0, 35]. A project whose own
     *  materials read this slot must move it. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Thermal Material Mode",
              meta = (ClampMin = "0", ClampMax = "35"))
    int32 RowSlot = 35;

    /** The bit of the view's post-process user flags that turns the thermal side on, [0, 30]. A level whose own
     *  post-process volumes set this bit would turn every camera thermal: reserve it. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Thermal Material Mode",
              meta = (ClampMin = "0", ClampMax = "30"))
    int32 ViewUserFlagBit = 7;
};
