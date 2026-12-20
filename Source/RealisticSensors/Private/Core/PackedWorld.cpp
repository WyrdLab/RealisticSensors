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
        // NOTE: each kind's words say what it does with an object it cannot reach through a component: segmentation
        // labels components, so their pixels stay unlabelled; branch mode hands rows out to components, so they draw
        // at row 0, their material's column; material mode swaps materials on components, so they keep the scene's
        // own, whose colour the decode reads as a temperature; stencil mode writes stencils on components, and a
        // pixel at stencil 0 is NaN (UThermalSensor's stencil decode).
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
            What = TEXT("packed objects carry no labels, and thermal shows them by their material's kind only");
            break;
        case ESensorKind::ThermalMaterial:
            What = TEXT("packed objects carry no labels, and material mode cannot swap their materials: it draws them "
                "in the scene's own materials, so their temperatures mean nothing (branch mode shows them by their "
                "material's kind)");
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
