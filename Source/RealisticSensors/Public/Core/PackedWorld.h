#pragma once

#include "CoreMinimal.h"

class UClass;
class UWorld;

/**
 * A world packed by Epic's FastGeoStreaming plugin (experimental): its transformer turns a partitioned world's fixed
 * objects into a lightweight form that keeps no component while the game runs. Every sensor of this plugin finds
 * objects by their components, so packed objects carry no labels, and what a picture shows of them depends on the
 * sensor. A camera sensor says so once, as one Warning, when it starts in such a world; the recording carries on.
 *
 * NOTE: the plugin takes no build dependency on FastGeo (it is experimental): a packed level is known by the
 * container FastGeo adds to it as asset user data (FastGeoContainer, Within = Level), found by its class's path, so
 * a project without the plugin, a partitioned world that is not packed, and a world launched with
 * -DPCVars=FastGeo.EnableTransformer=0 all count 0 levels.
 * NOTE: the count is taken at the sensor's start, over the levels loaded then: a sensor that starts before any packed
 * cell has streamed in gives no line.
 */
namespace RS::PackedWorld
{
    /** What a sensor's line says it does with packed objects: one value per kind of sensor, each line true for it. */
    enum class ESensorKind : uint8
    {
        /** A sensor that draws the world and labels nothing itself: colour, depth, optical flow, events, the cube. */
        Picture,
        /** A label or instance sensor (segmentation): packed objects are unlabelled in its pictures. */
        Labels,
        /** Thermal in branch mode: its capture draws everything but the components its walk kept out, so packed objects
         *  are drawn by their material's kind (one with no switch in its own look); with untagged objects hidden, not. */
        ThermalBranch,
        /** Thermal in material mode: their materials cannot be swapped, so they draw in the scene's own materials. */
        ThermalMaterial,
        /** Thermal in stencil (per-class look-up) mode: they carry no stencil value of the plugin's. */
        ThermalLookup,
    };

    /** The path of the class FastGeo attaches to every level it packed. */
    inline constexpr const TCHAR* ContainerClassPath = TEXT("/Script/FastGeoStreaming.FastGeoContainer");

    /** FastGeo's container class, if its module is loaded.
     *  @return The class at ContainerClassPath, or nullptr when no such class is loaded. */
    REALISTICSENSORS_API UClass* FindContainerClass();

    /** How many of the world's loaded levels hold a container of the given class as asset user data.
     *  @param World           The world to look at; nullptr counts 0.
     *  @param ContainerClass  The container class (FindContainerClass()); nullptr counts 0.
     *  @return The number of levels that hold one. */
    REALISTICSENSORS_API int32 CountPackedLevels(const UWorld* World, UClass* ContainerClass);

    /** The Warning line for a sensor of a kind in a world with PackedLevels packed levels.
     *  @param Kind          What the sensor does with packed objects.
     *  @param SensorName    The sensor's name, which the line starts with.
     *  @param PackedLevels  The number of packed levels loaded at the sensor's start.
     *  @return The line, or an empty string when PackedLevels is 0 or less (no line). */
    REALISTICSENSORS_API FString WarningLine(ESensorKind Kind, const FString& SensorName, int32 PackedLevels);

    /** Logs WarningLine for the sensor's world as a Warning, when it holds packed levels.
     *  @param World       The sensor's world.
     *  @param Kind        What the sensor does with packed objects.
     *  @param SensorName  The sensor's name.
     *  @return The number of packed levels found (0: nothing logged). */
    REALISTICSENSORS_API int32 WarnIfPacked(const UWorld* World, ESensorKind Kind, const FString& SensorName);
}
