// ThermalEnvFormat.h
//
// The runtime environment state's one JSON format (RS ADR-0048 decisions 2 to 5 and 7): the field
// names and the rule that maps them, reading a change in the format and laying it on a world's
// override state, and writing a layer's authored and override values. set_environment and
// get_environment (Api/Handlers/ThermalHandlers.cpp) are its callers, and the run file (decision 8,
// Control/ThermalEnvRunFile.h) goes through ReadChanges and ApplyChanges too, so a file and a call
// cannot read one document two ways.
#pragma once

#include "CoreMinimal.h"
#include "Control/ThermalEnvironment.h"   // FThermalEnvOverrides, EThermalEnvOverrideField
#include "Dom/JsonObject.h"

class AWeatherEnvironmentVolume;
class UThermalWorldSubsystem;

namespace RS::Thermal::EnvFormat
{
    /** The group of a layer a field is in. */
    enum class EGroup : uint8
    {
        Climate,
        Weather,
    };

    /** What a field's value is on the wire. */
    enum class EKind : uint8
    {
        /** A JSON number in [Min, Max], stored as a float. */
        Number,
        /** An enum's name in lower case: ClearSkyModel's "humidity" or "fixed" (decision 5). */
        Enum,
        /** A world vector [x, y, z], m/s, each a JSON number finite as a float. */
        Vector,
    };

    /** One field of the format (ADR-0048 decision 4's table). */
    struct FEnvField
    {
        /** The override field it is. */
        EThermalEnvOverrideField Field = EThermalEnvOverrideField::AirTemperature_C;
        /** Its group. */
        EGroup Group = EGroup::Weather;
        /** Its wire kind. */
        EKind Kind = EKind::Number;
        /** Its C++ name: FThermalEnvOverrides' member and the climate profile's property. */
        FString CppName;
        /** Its wire name, CppToWire(CppName). */
        FString WireName;
        /** A Number's member of FThermalEnvOverrides; null for the enum and the vector. */
        TOptional<float> FThermalEnvOverrides::* Number = nullptr;
        /** A Number's accepted range, inclusive: the asset fields' clamps, so a runtime value is one
         *  the editor could author. Unused for the other kinds. */
        double Min = 0.0;
        /** See Min. */
        double Max = 0.0;
    };

    /** Every field, in FThermalEnvOverrides' order (the climate group first), its wire name made by
     *  the rule from FThermalEnvOverrides::FieldNames.
     *  @return The fields. */
    REALISTICSENSORS_API const TArray<FEnvField>& Fields();

    /** The wire name of a group.
     *  @param Group  The group.
     *  @return "climate" or "weather". */
    REALISTICSENSORS_API const TCHAR* GroupName(EGroup Group);

    // ADR-0048 decision 5: one mechanical rule maps a C++ name to its wire name and back. The part
    // before the unit goes PascalCase <-> snake_case, the unit comes from ONE list and is lowercased on
    // the wire, and going back the longest unit that ends the name wins (precipitation_rate_mm_per_h
    // is mm_per_h, not h). An enum takes no unit. Test: RealisticSensors.Thermal.EnvNames.
    // FormatMapsToAssetFields, against the ADR's table, which the test keeps as its own copy.

    /** The units a field name may end in, in their C++ spelling: C, h, pct, frac, mm_per_h, m_per_s,
     *  W_per_m2K. A field with a unit not here adds it here (ADR-0048 "What would make it wrong").
     *  @return The unit list. */
    REALISTICSENSORS_API const TArray<FString>& Units();

    /** The longest unit of Units() that ends a name after a `_`.
     *  @param Name   A C++ name (units compared as spelled) or a wire name (compared in lower case).
     *  @param bWire  True when Name is a wire name.
     *  @return The unit in its C++ spelling; empty when none ends the name (an enum). */
    REALISTICSENSORS_API FString FindUnit(const FString& Name, bool bWire);

    /** The rule, C++ to wire: PascalCase to snake_case, then `_` and the unit in lower case.
     *  @param CppName  A C++ field name (AirTemperature_C).
     *  @return Its wire name (air_temperature_c). */
    REALISTICSENSORS_API FString CppToWire(const FString& CppName);

    /** The rule, wire to C++: snake_case to PascalCase, then `_` and the unit's C++ spelling.
     *  @param WireName  A wire field name (convection_coefficient_w_per_m2k).
     *  @return Its C++ name (ConvectionCoefficient_W_per_m2K). */
    REALISTICSENSORS_API FString WireToCpp(const FString& WireName);

    /** A volume's name in the format: its ADR-0024 name (RS_Name tag, else FName), as registered.
     *  @param Volume  The volume.
     *  @return The name. */
    REALISTICSENSORS_API FString VolumeName(const AWeatherEnvironmentVolume* Volume);

    /** The registered volume a name in the format denotes (ADR-0048 decision 2): the one whose
     *  ADR-0024 name equals Name, ignoring case. A tagged volume answers to its RS_Name only.
     *  @param Subsys    The world's thermal subsystem.
     *  @param Name      The name, as the caller sent it.
     *  @param OutWhyNot Why there is none, when there is none: no volume has the name, or two share
     *                   it (both named).
     *  @return The volume; null when no registered volume, or more than one, has the name. */
    REALISTICSENSORS_API AWeatherEnvironmentVolume* FindVolume(const UThermalWorldSubsystem& Subsys,
                                                                 const FString& Name, FString& OutWhyNot);

    /** What kind of problem refused a change. */
    enum class EProblem : uint8
    {
        /** A key that is not a layer, a group or a field of that group. */
        UnknownKey,
        /** A value of the wrong type, out of range or not finite; a layer or group that is neither an
         *  object nor null. */
        BadValue,
        /** A volume name that matches no registered volume, or more than one. */
        VolumeNotFound,
        /** A climate override on a volume with no climate profile (decision 4a). */
        NoClimateProfile,
    };

    /** Why a change was refused. */
    struct FProblem
    {
        /** What kind of problem. */
        EProblem Kind = EProblem::BadValue;
        /** The path in the document of the value at fault, members dotted ("volumes.Cell.weather.
         *  humidity_pct"). */
        FString Field;
        /** What is wrong, for a person. */
        FString Message;
    };

    /** One layer's part of a change, as read: what to clear, then what to set. */
    struct FLayerChange
    {
        /** The layer was null: clear every field. */
        bool bClearAll = false;
        /** Its climate group was null. */
        bool bClearClimate = false;
        /** Its weather group was null. */
        bool bClearWeather = false;
        /** The fields that were null. */
        TArray<EThermalEnvOverrideField> Cleared;
        /** The fields that carried a value. */
        FThermalEnvOverrides Set;
    };

    /** One volume's part of a change. */
    struct FVolumeChange
    {
        /** The volume, registered when the change was read. */
        AWeatherEnvironmentVolume* Volume = nullptr;
        /** Its part. */
        FLayerChange Change;
    };

    /** A whole change, read and checked, nothing applied yet. */
    struct FChanges
    {
        /** The document names the world layer. */
        bool bWorld = false;
        /** The world's part, when bWorld. */
        FLayerChange World;
        /** "volumes" was null: clear every registered volume. */
        bool bClearAllVolumes = false;
        /** Each named volume's part, in the document's order. */
        TArray<FVolumeChange> Volumes;
    };

    /** Read a change in the format (decisions 2 and 3): {"world": layer|null, "volumes": {"<name>":
     *  layer|null}|null}, a layer {"climate": {...}|null, "weather": {...}|null}, a field a value or
     *  null; null clears everything below it, a key left out is unchanged. Every name is resolved and
     *  every value read and checked here, before anything is applied, so a refused document changes
     *  nothing. Keys match ignoring case (FJsonObject's do). Never writes the subsystem.
     *  @param Subsys      The world's thermal subsystem (its registered volumes resolve the names).
     *  @param Doc         The document; null reads as {} (no change).
     *  @param Out         The change, when it was read.
     *  @param OutProblem  The first problem found, when there is one.
     *  @return False, with OutProblem set, when the document is refused. */
    REALISTICSENSORS_API bool ReadChanges(const UThermalWorldSubsystem& Subsys, const TSharedPtr<FJsonObject>& Doc,
                                          FChanges& Out, FProblem& OutProblem);

    /** Lay a change ReadChanges read on the world's override state: on each layer it names, first the
     *  clears, then the values. It never touches a surface temperature (decision 6). Then, for each
     *  value the change set that its layer does not read (decision 4a: a field the layer's profile
     *  does not read in its base fields or one of its bands, or a climate field a volume's inherit
     *  flag replaces), one line; all of them go in ONE Warning in the log.
     *  @param Subsys   The world's thermal subsystem.
     *  @param Changes  The change, from ReadChanges in the same call (its volumes still registered).
     *  @return The lines for the values that are set and not read; empty when there are none. */
    REALISTICSENSORS_API TArray<FString> ApplyChanges(UThermalWorldSubsystem& Subsys, const FChanges& Changes);

    // NOTE: every object below is a fresh one filled in sorted key order (case-sensitive ordinal, which
    // for these names is Python's sorted()), so it is written sorted: the engine writes an object's
    // members in the order they were added (Ref: UE 5.8 Json/Public/Serialization/JsonSerializer.h:271).
    // The TrackedActors frame's `properties.rs.environment` (ADR-0048 decision 11) needs the order;
    // the layers inside the RPC replies come from the same writers, but the replies' own top level is
    // not sorted (set_environment writes world, volumes, warnings). Test: RealisticSensors.Thermal.EnvRecording.KeysSorted.

    /** A layer's values in the format: {"climate": {...}, "weather": {...}}, enums lowercased, the
     *  wind as [x, y, z], each group's fields in sorted order.
     *  @param Values       One value per field; unset where the layer has none.
     *  @param bEveryField  True: every field of both groups, null where unset (`authored`). False: only
     *                      the set fields, and a group only when it has one (`overrides`, which a
     *                      caller can send back unchanged as a set_environment layer).
     *  @return The object. */
    REALISTICSENSORS_API TSharedRef<FJsonObject> ValuesToJson(const FThermalEnvOverrides& Values, bool bEveryField);

    /** One layer as get_environment returns it (decision 7): {"authored": ValuesToJson(authored, every
     *  field), "overrides": ValuesToJson(its runtime overrides, only what is set)}.
     *  @param Subsys  The world's thermal subsystem.
     *  @param Volume  The volume layer; nullptr for the world layer.
     *  @return The object. */
    REALISTICSENSORS_API TSharedRef<FJsonObject> LayerToJson(const UThermalWorldSubsystem& Subsys,
                                                             const AWeatherEnvironmentVolume* Volume);

    /** {"<name>": LayerToJson(volume)} for each volume, keyed by its ADR-0024 name as registered, the
     *  names in sorted order. Two volumes whose names are equal ignoring case (which no call can
     *  address: decision 2) cannot both be keys (FJsonObject's keys ignore case): the first in Volumes
     *  is kept and the other goes in OutLeftOut, for the caller to say.
     *  @param Subsys      The world's thermal subsystem.
     *  @param Volumes     The volumes, registered.
     *  @param OutLeftOut  The volumes left out for a shared name; emptied first.
     *  @return The object. */
    REALISTICSENSORS_API TSharedRef<FJsonObject> VolumesToJson(const UThermalWorldSubsystem& Subsys,
                                                               const TArray<AWeatherEnvironmentVolume*>& Volumes,
                                                               TArray<const AWeatherEnvironmentVolume*>& OutLeftOut);

    /** The whole state, as get_environment {} returns it and every TrackedActors frame writes it at
     *  `properties.rs.environment` (decisions 7 and 11): {"volumes": VolumesToJson(every registered
     *  volume), "world": LayerToJson(world)}.
     *  @param Subsys      The world's thermal subsystem; null writes the state of one with nothing in
     *                     it (its class default): the world layer of a default-constructed profile
     *                     (decision 12), no overrides, and "volumes": {}.
     *  @param OutLeftOut  The volumes left out for a shared name (VolumesToJson); emptied first.
     *  @return The object. */
    REALISTICSENSORS_API TSharedRef<FJsonObject> StateToJson(const UThermalWorldSubsystem* Subsys,
                                                             TArray<const AWeatherEnvironmentVolume*>& OutLeftOut);

    /** The format's fields that a resolved environment holds, as get_environment `at` returns them:
     *  climate clear_sky_model, convection and the two sun gains; weather air, humidity, cloud cover,
     *  precipitation and wind. The diurnal mean, range and peak hour and the clear-sky temperature are
     *  inputs to the air and the sky, not values at a point, and are not written.
     *  @param Env  A resolved environment (UThermalWorldSubsystem::GetEnvironmentAt).
     *  @return {"climate": {...}, "weather": {...}}. */
    REALISTICSENSORS_API TSharedRef<FJsonObject> EnvironmentToJson(const FThermalEnvironment& Env);
}
