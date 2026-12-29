// ThermalTerrain.cpp — see ThermalTerrain.h.
#include "CameraSensors/Segmentation/Thermal/ThermalTerrain.h"

#include "Hash/CityHash.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "LandscapeInfo.h"
#include "LandscapeInfoMap.h"
#include "LandscapeProxy.h"

namespace RS::Thermal::Mirror
{
    FTerrain::FTerrain(const UWorld& World)
    {
        // The engine's own list: looking for them among a city's actors takes a tenth of the whole list of what stands around.
        const ULandscapeInfoMap* const All = ULandscapeInfoMap::FindLandscapeInfoMap(&World);
        if (!All) { return; }
        for (const TPair<FGuid, TObjectPtr<ULandscapeInfo>>& Pair : All->Map)
        {
            if (Pair.Value) { Pair.Value->ForEachLandscapeProxy([this](const ALandscapeProxy* const One) { Add(*One); return true; }); }
        }
    }

    void FTerrain::Add(const ALandscapeProxy& Landscape)
    {
        Landscapes.Add(&Landscape);
        const FTransform& Place = Landscape.GetActorTransform();
        const FVector At = Place.GetLocation(), Size = Place.GetScale3D();
        const FQuat Turn = Place.GetRotation();
        const double Where[] = { At.X, At.Y, At.Z, Turn.X, Turn.Y, Turn.Z, Turn.W, Size.X, Size.Y, Size.Z, static_cast<double>(Landscape.GetUniqueID()) };
        uint64 One = CityHash64(reinterpret_cast<const char*>(Where), sizeof(Where));
        for (const ULandscapeHeightfieldCollisionComponent* const Part : Landscape.CollisionComponents)
        {
            // It has heights only once its height field is there, which may be later than itself where a level streams in.
            if (!Part || !Part->HeightfieldRef) { continue; }
            const FBox& Box = Part->CachedLocalBox;
            const double Heights[] = { Box.Min.Z, Box.Max.Z };
            const uint64 Field[] = { One, reinterpret_cast<uint64>(Part->HeightfieldRef.GetReference()), CityHash64(reinterpret_cast<const char*>(&Part->HeightfieldGuid), sizeof(FGuid)) };
            One = CityHash64WithSeed(reinterpret_cast<const char*>(Heights), sizeof(Heights), CityHash64(reinterpret_cast<const char*>(Field), sizeof(Field)));
        }
        State += One;   // whatever order the world lists them in
    }

    bool FTerrain::HeightUnder(const FVector& From, double& OutTop) const
    {
        for (const ALandscapeProxy* const One : Landscapes)
        {
            const TOptional<float> Height = One->GetHeightAtLocation(From);
            if (Height && *Height < From.Z) { OutTop = *Height; return true; }
        }
        return false;
    }
}
