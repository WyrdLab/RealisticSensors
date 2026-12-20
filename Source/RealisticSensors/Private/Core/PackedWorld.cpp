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
        // unlabelled; branch mode's capture draws everything but the components its walk kept out
        // (UThermalSensor::CaptureBranchPass), so a packed object is drawn through its material's switch, by its
        // material's kind (row 0: it has no component to carry a row, so no temperature of its own and no held one),
        // and one whose material has no switch draws its own look, which no run-time check can see: the scene tool's
        // dry run in the editor lists such materials (scene_result.json, "unswitched"). With untagged objects hidden
        // the capture draws its walk's list alone, and packed objects are not drawn. Material mode swaps materials on
        // components, so packed objects keep the scene's own and their pixels hold values that are no temperatures (some
        // below absolute zero); with untagged objects hidden its capture uses a show-only list too, and they are not
        // drawn.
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
            What = TEXT("packed objects carry no labels; branch mode draws them by their material's kind, none with a "
                "temperature of its own or a held one; one whose material has no thermal switch is drawn in its own look, "
                "which is no temperature: check the map's materials in the editor (the scene tool's dry run lists them "
                "as 'unswitched' in scene_result.json); with untagged objects hidden they are not drawn");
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
