// A world packed by FastGeo: the one Warning a camera sensor gives at its start. PackedWorld.h says what it detects
// and why without a build dependency.

#include "Core/PackedWorld.h"
#include "Core/LogCategories.h"
#include "Engine/AssetUserData.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "UObject/UObjectGlobals.h"

namespace RS::PackedWorld
{
    UClass* FindContainerClass()
    {
        return FindObject<UClass>(nullptr, ContainerClassPath);
    }

    int32 CountPackedLevels(const UWorld* World, UClass* ContainerClass)
    {
        if (!World || !ContainerClass || !ContainerClass->IsChildOf(UAssetUserData::StaticClass()))
        {
            return 0;
        }
        int32 Count = 0;
        for (ULevel* Level : World->GetLevels())
        {
            if (Level && Level->GetAssetUserDataOfClass(ContainerClass))
            {
                ++Count;
            }
        }
        return Count;
    }

    FString WarningLine(ESensorKind Kind, const FString& SensorName, int32 PackedLevels)
    {
        if (PackedLevels <= 0)
        {
            return FString();
        }
        // NOTE: each kind's words say what it does with an object it cannot reach through a component, as a packed
        // test world showed it (a street view, 1024 x 1024): segmentation labels components, so their pixels stay
        // unlabelled; branch mode's capture draws a show-only list of the components its walk found
        // (UThermalSensor::CaptureBranchPass), so packed objects are not drawn at all and what is behind them takes
        // their pixels. There a plane under the scene showed through, and 63 % of the solid pixels held a value; with
        // the plane hidden 1.7 % did, the objects that stay components. Material mode swaps materials on components,
        // so packed objects keep the scene's own and their pixels hold values that are no temperatures (some below
        // absolute zero); with untagged objects hidden its capture uses a show-only list too, and they are not drawn.
        // Stencil mode writes stencils on components, and a pixel at stencil 0 is NaN (UThermalSensor's stencil
        // decode): 97 % of the solid pixels.
        const TCHAR* What = TEXT("");
        switch (Kind)
        {
        case ESensorKind::Picture:
            What = TEXT("packed objects carry no labels");
            break;
        case ESensorKind::Labels:
            What = TEXT("packed objects carry no labels: this sensor leaves their pixels unlabelled, with no class and "
                "no instance");
            break;
        case ESensorKind::ThermalBranch:
            What = TEXT("packed objects carry no labels, and branch mode does not draw them: their pixels show what is "
                "behind them");
            break;
        case ESensorKind::ThermalMaterial:
            What = TEXT("packed objects carry no labels, and material mode cannot swap their materials: it draws them "
                "in the scene's own materials (with untagged objects hidden: not at all), so their temperatures mean nothing");
            break;
        case ESensorKind::ThermalLookup:
            What = TEXT("packed objects carry no labels, so stencil mode gives their pixels no temperature (NaN)");
            break;
        }
        return FString::Printf(TEXT("%s: this world is packed by FastGeo (%d loaded levels hold packed objects): %s"),
            *SensorName, PackedLevels, What);
    }

    int32 WarnIfPacked(const UWorld* World, ESensorKind Kind, const FString& SensorName)
    {
        const int32 PackedLevels = CountPackedLevels(World, FindContainerClass());
        if (PackedLevels > 0)
        {
            UE_LOG(LogRealisticSensors, Warning, TEXT("%s"), *WarningLine(Kind, SensorName, PackedLevels));
        }
        return PackedLevels;
    }
}
