// Two asset user data classes for the packed-world tests (RealisticSensors.PackedWorld.*): one stands in for the
// container a packing plugin attaches to every level it packed, the other for any other asset user data a level holds.
// The plugin finds the real container by its class's path (Core/PackedWorld.h); the tests hand these in instead, so
// they run in a project without that plugin.
#pragma once

#include "CoreMinimal.h"
#include "Engine/AssetUserData.h"
#include "TestPackedContainer.generated.h"

UCLASS()
class UTestPackedContainer : public UAssetUserData
{
    GENERATED_BODY()
};

UCLASS()
class UTestOtherLevelUserData : public UAssetUserData
{
    GENERATED_BODY()
};
