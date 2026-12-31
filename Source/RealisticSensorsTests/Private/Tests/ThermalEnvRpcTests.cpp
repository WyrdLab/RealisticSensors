// ThermalEnvRpcTests.cpp — set_environment and get_environment through the real /rpc route (RS ADR-0048
// decisions 2, 3, 4a, 6, 7; environment-state step 6). The handlers only map the format's problems to the
// wire; the format itself is Control/ThermalEnvFormat.h.
//
//   Thermal.EnvRpc.Set.UnknownVolumeAppliesNothing  a name no volume has refuses the whole call,
//                                                   volume_not_found with its path, and a valid world
//                                                   field and a valid volume field in it are not applied
//   Thermal.EnvRpc.Set.SharedNameRefused            a name two registered volumes share refuses, naming
//                                                   both; neither is written
//   Thermal.EnvRpc.Set.NamesByAdr0024               a volume answers to its RS_Name (any case), an
//                                                   untagged one to its FName, a tagged one NOT to its
//                                                   FName; the reply keys it by its name as registered
//   Thermal.EnvRpc.Set.BadFieldAppliesNothing       an unknown field, a field of the other group, a value
//                                                   out of range, a group that is not an object, an
//                                                   unknown group: refused with reason and path, nothing
//                                                   applied (the world layer through the params check)
//   Thermal.EnvRpc.Set.NullClearsEachLevel          null clears a field, a group, the world, one volume,
//                                                   every volume; a field left out is unchanged; the reply
//                                                   holds the touched layers and an empty `warnings`
//   Thermal.EnvRpc.Set.ClimateOnProfilelessVolumeRefused  decision 4a: a climate value on a volume with
//                                                   no climate profile refuses the call (its weather value
//                                                   is not applied); a climate null there is accepted
//   Thermal.EnvRpc.Set.UnreadOverrideWarns          decision 4a: a clear-sky temperature under the
//                                                   humidity model, a peak hour under one band's shape
//                                                   curve, a range a volume's inherit flag replaces — each
//                                                   one line in `warnings` and the call's one Warning; a
//                                                   call that sets the fixed model in the same breath none
//   Thermal.EnvRpc.Get.OverridesRoundTrip           each layer's `overrides`, sent back after everything
//                                                   was cleared, gives the same get_environment reply
//   Thermal.EnvRpc.Get.AtLayersAndWeights           `at` lists the world, then each contributing volume in
//                                                   apply order with its weight (a soft-edged one in
//                                                   (0,1)), and its values equal GetEnvironmentAt there
//   Thermal.EnvRpc.Get.AuthoredAndEncoding          `authored` is null where a volume sets nothing (no
//                                                   profile, an inherit flag) and the world holds no air
//                                                   pin; a volume's wind is a WORLD vector; the sky model
//                                                   is "humidity"/"fixed"; wind is [x, y, z]
//   Thermal.EnvRpc.Set.WetnessWetsTheGround         a wetness in the world's weather wets a road without
//                                                   rain, a volume's own replaces it inside, a value
//                                                   outside -1..1 is refused, null dries it (RS ADR-0066)
//   Thermal.EnvRpc.Get.Selection                    {} is the world and every volume, {"world": true} the
//                                                   world, {"volumes": [...]} those; an unknown name and
//                                                   `at` beside a selector are refused
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.EnvRpc;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Core/RsJson.h"   // RS::Json::KeyString — a reply key's own spelling
#include "Curves/CurveFloat.h"
#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Thermal/MaterialThermal.h"
#include "Thermal/ThermalLevelKeys.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The start of the decision-4a Warning (RS::Thermal::EnvFormat::ApplyChanges). */
    const TCHAR* const UnreadText = TEXT("set but not read");

    /** A fixture world with its RPC server and thermal subsystem, a bedrock profile, and the volumes it
     *  registered, which it unregisters at teardown. */
    struct FEnvRpcWorld : RealisticSensorsTests::FControllerFixture
    {
        USensorApiSubsystem* Api = nullptr;
        UThermalWorldSubsystem* Subsys = nullptr;
        TArray<AWeatherEnvironmentVolume*> Registered;

        FEnvRpcWorld()
        {
            if (!World) { return; }
            Api = World->GetSubsystem<USensorApiSubsystem>();
            Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
            if (Api) { Api->ApiToken.Reset(); }
            if (Subsys)
            {
                Subsys->SetTimeOfDayHours(12.0f);
                Subsys->DefaultClimateProfile = Profile();
            }
        }

        ~FEnvRpcWorld()
        {
            if (Subsys) { for (AWeatherEnvironmentVolume* V : Registered) { Subsys->UnregisterEnvironmentVolume(V); } }
        }

        bool Ok() const { return Api && Subsys; }

        UThermalClimateProfile* Profile() const { return NewObject<UThermalClimateProfile>(World); }

        /** A registered volume; Tag adds a tag (an RS_Name), bProfile gives it a default profile. */
        AWeatherEnvironmentVolume* Spawn(bool bUnbound, const TCHAR* Tag, bool bProfile)
        {
            AWeatherEnvironmentVolume* V = World->SpawnActor<AWeatherEnvironmentVolume>();
            if (!V) { return nullptr; }
            V->bUnbound = bUnbound;
            if (Tag) { V->Tags.Add(FName(Tag)); }
            if (bProfile) { V->ClimateProfile = Profile(); }
            Subsys->RegisterEnvironmentVolume(V);
            Registered.Add(V);
            return V;
        }

        RealisticSensorsTests::FRpcReply Call(const TCHAR* Method, const FString& ParamsJson) const
        {
            return RealisticSensorsTests::PostRpc(Api, FString::Printf(
                TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), Method, *ParamsJson));
        }
    };

    TSharedPtr<FJsonObject> ResultOf(const RealisticSensorsTests::FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        return (R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)) ? *Result : nullptr;
    }

    /** The object at a dotted path of member names below Root, or null. */
    TSharedPtr<FJsonObject> At(const TSharedPtr<FJsonObject>& Root, const FString& Path)
    {
        TArray<FString> Parts;
        Path.ParseIntoArray(Parts, TEXT("."));
        TSharedPtr<FJsonObject> O = Root;
        for (const FString& P : Parts)
        {
            const TSharedPtr<FJsonObject>* Next = nullptr;
            if (!O.IsValid() || !O->TryGetObjectField(P, Next)) { return nullptr; }
            O = *Next;
        }
        return O;
    }

    /** The member Key of Obj is JSON null (present, and null). */
    bool IsNull(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key)
    {
        const TSharedPtr<FJsonValue> V = Obj.IsValid() ? Obj->TryGetField(Key) : nullptr;
        return V.IsValid() && V->IsNull();
    }

    /** Obj's member Key as a number; NaN when absent or not a number. */
    double NumberOf(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key)
    {
        double D = 0.0;
        return (Obj.IsValid() && Obj->TryGetNumberField(Key, D)) ? D : std::numeric_limits<double>::quiet_NaN();
    }

    FString Text(const TSharedPtr<FJsonObject>& Obj)
    {
        FString Out;
        if (!Obj.IsValid()) { return TEXT("<none>"); }
        FJsonSerializer::Serialize(Obj.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out));
        return Out;
    }

    /** The volume's runtime humidity override, or -1 when it has none. */
    float VolumeHumidity(const UThermalWorldSubsystem* Subsys, const AWeatherEnvironmentVolume* V)
    {
        const FThermalEnvOverrides* O = Subsys->FindVolumeEnvOverrides(V);
        return (O && O->Humidity_pct.IsSet()) ? O->Humidity_pct.GetValue() : -1.0f;
    }
}

// ----------------------------------------------------------------------------
// 1. An unknown volume name refuses the call, and nothing in it is applied.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcUnknownVolumeTest,
    "RealisticSensors.Thermal.EnvRpc.Set.UnknownVolumeAppliesNothing", TestFlags)

bool FRSThermalEnvRpcUnknownVolumeTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    AWeatherEnvironmentVolume* A = Fx.Spawn(/*bUnbound=*/true, TEXT("RS_Name:WX_A"), /*bProfile=*/true);
    if (!A) { AddError(TEXT("could not spawn the volume")); return false; }

    // A valid world field, a valid volume field, then a name nothing has.
    const RealisticSensorsTests::FRpcReply R = Fx.Call(TEXT("set_environment"), TEXT(
        R"({"world": {"weather": {"humidity_pct": 81}}, "volumes": {"WX_A": {"weather": {"humidity_pct": 71}}, "WX_Nope": {"weather": {"humidity_pct": 61}}}})"));
    TestEqual(FString::Printf(TEXT("refused with -32602 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32602);
    TestEqual(TEXT("...reason volume_not_found"), R.ErrorDataString(TEXT("reason")), FString(TEXT("volume_not_found")));
    TestEqual(TEXT("...field: the name's path"), R.ErrorDataString(TEXT("field")), FString(TEXT("volumes.WX_Nope")));
    TestTrue(TEXT("...and the message says nothing was applied"), R.ErrorMessage().Contains(TEXT("nothing was applied")));
    TestFalse(TEXT("the valid world field was not applied"), Fx.Subsys->GetWorldEnvOverrides().Humidity_pct.IsSet());
    TestNull(TEXT("the valid volume field was not applied"), Fx.Subsys->FindVolumeEnvOverrides(A));
    return true;
}

// ----------------------------------------------------------------------------
// 2. A name two registered volumes share is refused.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcSharedNameTest,
    "RealisticSensors.Thermal.EnvRpc.Set.SharedNameRefused", TestFlags)

bool FRSThermalEnvRpcSharedNameTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    // A copy-pasted tagged actor, the authoring error this guards (both RS_Name spellings).
    AWeatherEnvironmentVolume* First = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_Twin"), /*bProfile=*/false);
    AWeatherEnvironmentVolume* Twin  = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name=WX_Twin"), /*bProfile=*/false);
    if (!First || !Twin) { AddError(TEXT("could not spawn the volumes")); return false; }

    const RealisticSensorsTests::FRpcReply R = Fx.Call(TEXT("set_environment"),
        TEXT(R"({"volumes": {"WX_Twin": {"weather": {"humidity_pct": 64}}}})"));
    TestEqual(FString::Printf(TEXT("refused with -32602 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32602);
    TestEqual(TEXT("...reason volume_not_found"), R.ErrorDataString(TEXT("reason")), FString(TEXT("volume_not_found")));
    TestEqual(TEXT("...field"), R.ErrorDataString(TEXT("field")), FString(TEXT("volumes.WX_Twin")));
    TestTrue(TEXT("...the message names both volumes"),
             R.ErrorMessage().Contains(First->GetPathName()) && R.ErrorMessage().Contains(Twin->GetPathName()));
    TestNull(TEXT("the first was not written"), Fx.Subsys->FindVolumeEnvOverrides(First));
    TestNull(TEXT("the twin was not written"), Fx.Subsys->FindVolumeEnvOverrides(Twin));
    return true;
}

// ----------------------------------------------------------------------------
// 3. Names by ADR-0024: RS_Name (any case), else FName; a tagged volume not by its FName.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcNamesTest,
    "RealisticSensors.Thermal.EnvRpc.Set.NamesByAdr0024", TestFlags)

bool FRSThermalEnvRpcNamesTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    AWeatherEnvironmentVolume* Tagged   = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_Shelter"), /*bProfile=*/false);
    AWeatherEnvironmentVolume* Untagged = Fx.Spawn(/*bUnbound=*/false, nullptr, /*bProfile=*/false);
    if (!Tagged || !Untagged) { AddError(TEXT("could not spawn the volumes")); return false; }

    // By RS_Name, in another case: the reply keys the volume by its name as registered.
    const RealisticSensorsTests::FRpcReply ByTag = Fx.Call(TEXT("set_environment"),
        TEXT(R"({"volumes": {"wx_SHELTER": {"weather": {"humidity_pct": 31}}}})"));
    TestTrue(FString::Printf(TEXT("a differently-cased RS_Name addresses the tagged volume (%s)"), *ByTag.ErrorMessage()),
             FMath::IsNearlyEqual(VolumeHumidity(Fx.Subsys, Tagged), 31.0f));
    // NOTE: FJsonObject's lookup ignores case, so the key's spelling is read off the object itself.
    const TSharedPtr<FJsonObject> Keyed = At(ResultOf(ByTag), TEXT("volumes"));
    TArray<FString> Keys;
    if (Keyed.IsValid()) { for (const auto& KV : Keyed->Values) { Keys.Add(RS::Json::KeyString(KV.Key)); } }
    TestTrue(FString::Printf(TEXT("...and the reply keys it 'WX_Shelter', as registered (%s)"), *FString::Join(Keys, TEXT(", "))),
             Keys.Num() == 1 && Keys[0].Equals(TEXT("WX_Shelter"), ESearchCase::CaseSensitive));
    TestEqual(TEXT("...the untagged volume was not written"), VolumeHumidity(Fx.Subsys, Untagged), -1.0f);

    // An untagged volume by its FName.
    const FString UntaggedName = Untagged->GetFName().ToString();
    const RealisticSensorsTests::FRpcReply ByFName = Fx.Call(TEXT("set_environment"), FString::Printf(
        TEXT(R"({"volumes": {"%s": {"weather": {"humidity_pct": 42}}}})"), *UntaggedName));
    TestTrue(FString::Printf(TEXT("an untagged volume answers to its FName '%s' (%s)"), *UntaggedName, *ByFName.ErrorMessage()),
             FMath::IsNearlyEqual(VolumeHumidity(Fx.Subsys, Untagged), 42.0f));

    // A tagged volume does not answer to its FName: the rule yields ONE name.
    const RealisticSensorsTests::FRpcReply ByTaggedFName = Fx.Call(TEXT("set_environment"), FString::Printf(
        TEXT(R"({"volumes": {"%s": {"weather": {"humidity_pct": 53}}}})"), *Tagged->GetFName().ToString()));
    TestEqual(TEXT("the tagged volume's FName is volume_not_found"), ByTaggedFName.ErrorDataString(TEXT("reason")),
              FString(TEXT("volume_not_found")));
    TestTrue(TEXT("...and it was not written"), FMath::IsNearlyEqual(VolumeHumidity(Fx.Subsys, Tagged), 31.0f));
    return true;
}

// ----------------------------------------------------------------------------
// 4. A bad field refuses with its reason and path, and nothing is applied.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcBadFieldTest,
    "RealisticSensors.Thermal.EnvRpc.Set.BadFieldAppliesNothing", TestFlags)

bool FRSThermalEnvRpcBadFieldTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    AWeatherEnvironmentVolume* A = Fx.Spawn(/*bUnbound=*/true, TEXT("RS_Name:WX_A"), /*bProfile=*/true);
    if (!A) { AddError(TEXT("could not spawn the volume")); return false; }

    struct FCase { const TCHAR* Params; const TCHAR* Reason; const TCHAR* Field; };
    const FCase Cases[] = {
        // In a volume layer (open in the schema: the reader refuses, with the value's path). Each carries
        // a valid world field first, which must not be applied.
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"weather": {"humidty_pct": 1}}}})"),
          TEXT("unknown_param"), TEXT("volumes.WX_A.weather.humidty_pct") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"climate": {"humidity_pct": 1}}}})"),
          TEXT("unknown_param"), TEXT("volumes.WX_A.climate.humidity_pct") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"weather": {"humidity_pct": 101}}}})"),
          TEXT("param_invalid"), TEXT("volumes.WX_A.weather.humidity_pct") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"weather": {"humidity_pct": "wet"}}}})"),
          TEXT("param_invalid"), TEXT("volumes.WX_A.weather.humidity_pct") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"climate": {"clear_sky_model": "cloudy"}}}})"),
          TEXT("param_invalid"), TEXT("volumes.WX_A.climate.clear_sky_model") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"weather": {"wind_velocity_m_per_s": [1, 2]}}}})"),
          TEXT("param_invalid"), TEXT("volumes.WX_A.weather.wind_velocity_m_per_s") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"weather": "wet"}}})"),
          TEXT("param_invalid"), TEXT("volumes.WX_A.weather") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": {"sky": {}}}})"),
          TEXT("unknown_param"), TEXT("volumes.WX_A.sky") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_A": 5}})"),
          TEXT("param_invalid"), TEXT("volumes.WX_A") },
        // In the world layer: the params check, whose oneOf names the layer.
        { TEXT(R"({"world": {"weather": {"humidity_pct": 101}}, "volumes": {"WX_A": {"weather": {"humidity_pct": 21}}}})"),
          TEXT("param_invalid"), TEXT("world") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "clear": true})"),
          TEXT("unknown_param"), TEXT("clear") },
    };
    for (const FCase& C : Cases)
    {
        const RealisticSensorsTests::FRpcReply R = Fx.Call(TEXT("set_environment"), C.Params);
        TestEqual(FString::Printf(TEXT("%s: -32602 (%s)"), C.Field, *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(FString::Printf(TEXT("%s: reason"), C.Field), R.ErrorDataString(TEXT("reason")), FString(C.Reason));
        TestEqual(FString::Printf(TEXT("%s: field"), C.Field), R.ErrorDataString(TEXT("field")), FString(C.Field));
        TestTrue(FString::Printf(TEXT("%s: the world was not written"), C.Field), Fx.Subsys->GetWorldEnvOverrides().IsEmpty());
        TestNull(FString::Printf(TEXT("%s: the volume was not written"), C.Field), Fx.Subsys->FindVolumeEnvOverrides(A));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 5. null clears each level; a field left out is unchanged.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcNullLevelsTest,
    "RealisticSensors.Thermal.EnvRpc.Set.NullClearsEachLevel", TestFlags)

bool FRSThermalEnvRpcNullLevelsTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    AWeatherEnvironmentVolume* A = Fx.Spawn(/*bUnbound=*/true,  TEXT("RS_Name:WX_A"), /*bProfile=*/true);
    AWeatherEnvironmentVolume* B = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_B"), /*bProfile=*/true);
    if (!A || !B) { AddError(TEXT("could not spawn the volumes")); return false; }
    const FThermalEnvOverrides& World = Fx.Subsys->GetWorldEnvOverrides();

    const RealisticSensorsTests::FRpcReply Set = Fx.Call(TEXT("set_environment"), TEXT(
        R"({"world": {"climate": {"air_temperature_mean_c": 25, "air_temperature_range_c": 5}, "weather": {"humidity_pct": 80, "cloud_cover_frac": 0.5}},)"
        R"( "volumes": {"WX_A": {"climate": {"solar_bulk_gain_c": 10}, "weather": {"humidity_pct": 70}}, "WX_B": {"weather": {"humidity_pct": 60}}}})"));
    const TSharedPtr<FJsonObject> SetResult = ResultOf(Set);
    TestNotNull(FString::Printf(TEXT("the set applies (%s)"), *Set.ErrorMessage()), SetResult.Get());
    if (!SetResult) { return false; }
    const TArray<TSharedPtr<FJsonValue>>* Warnings = nullptr;
    TestTrue(TEXT("the reply's warnings are present and empty"),
             SetResult->TryGetArrayField(TEXT("warnings"), Warnings) && Warnings->Num() == 0);
    TestEqual(TEXT("the reply holds the world's overrides"),
              NumberOf(At(SetResult, TEXT("world.overrides.weather")), TEXT("humidity_pct")), 80.0);
    TestEqual(TEXT("...and each named volume's"),
              NumberOf(At(SetResult, TEXT("volumes.WX_B.overrides.weather")), TEXT("humidity_pct")), 60.0);

    // A field: the others in its group and layer stay (a field left out is unchanged).
    Fx.Call(TEXT("set_environment"), TEXT(R"({"world": {"climate": {"air_temperature_mean_c": null}}})"));
    TestFalse(TEXT("field null: the mean is cleared"), World.AirTemperatureMean_C.IsSet());
    TestTrue(TEXT("...the range, left out, is unchanged"), World.AirTemperatureRange_C.Get(-1.0f) == 5.0f);
    TestTrue(TEXT("...and the weather too"), World.Humidity_pct.Get(-1.0f) == 80.0f);

    // A group.
    Fx.Call(TEXT("set_environment"), TEXT(R"({"world": {"weather": null}})"));
    TestTrue(TEXT("group null: the weather group is cleared"), !World.Humidity_pct.IsSet() && !World.CloudCover_frac.IsSet());
    TestTrue(TEXT("...the climate group is not"), World.AirTemperatureRange_C.IsSet());

    // The world.
    const RealisticSensorsTests::FRpcReply WorldNull = Fx.Call(TEXT("set_environment"), TEXT(R"({"world": null})"));
    TestTrue(TEXT("world null: the world is cleared"), World.IsEmpty());
    TestTrue(TEXT("...the reply's world overrides are {}"),
             At(ResultOf(WorldNull), TEXT("world.overrides")).IsValid() && At(ResultOf(WorldNull), TEXT("world.overrides"))->Values.Num() == 0);
    TestFalse(TEXT("...and the reply holds no volume (none was named)"), ResultOf(WorldNull).IsValid() && ResultOf(WorldNull)->HasField(TEXT("volumes")));
    TestTrue(TEXT("...the volumes keep theirs"), VolumeHumidity(Fx.Subsys, A) == 70.0f && VolumeHumidity(Fx.Subsys, B) == 60.0f);

    // One volume.
    Fx.Call(TEXT("set_environment"), TEXT(R"({"volumes": {"WX_A": null}})"));
    TestNull(TEXT("one volume null: it is cleared"), Fx.Subsys->FindVolumeEnvOverrides(A));
    TestEqual(TEXT("...the other is not"), VolumeHumidity(Fx.Subsys, B), 60.0f);

    // Every volume: the reply holds each registered volume.
    Fx.Call(TEXT("set_environment"), TEXT(R"({"volumes": {"WX_A": {"weather": {"humidity_pct": 71}}}})"));
    const RealisticSensorsTests::FRpcReply AllNull = Fx.Call(TEXT("set_environment"), TEXT(R"({"volumes": null})"));
    TestTrue(TEXT("volumes null: every volume is cleared"),
             !Fx.Subsys->FindVolumeEnvOverrides(A) && !Fx.Subsys->FindVolumeEnvOverrides(B));
    TestTrue(TEXT("...and the reply holds both"),
             At(ResultOf(AllNull), TEXT("volumes.WX_A")).IsValid() && At(ResultOf(AllNull), TEXT("volumes.WX_B")).IsValid());
    return true;
}

// ----------------------------------------------------------------------------
// 6. Decision 4a: a climate value on a volume with no climate profile refuses the call.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcProfilelessTest,
    "RealisticSensors.Thermal.EnvRpc.Set.ClimateOnProfilelessVolumeRefused", TestFlags)

bool FRSThermalEnvRpcProfilelessTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    AWeatherEnvironmentVolume* Bare = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_Bare"), /*bProfile=*/false);
    if (!Bare) { AddError(TEXT("could not spawn the volume")); return false; }

    const RealisticSensorsTests::FRpcReply R = Fx.Call(TEXT("set_environment"), TEXT(
        R"({"volumes": {"WX_Bare": {"weather": {"humidity_pct": 40}, "climate": {"solar_bulk_gain_c": 5}}}})"));
    TestEqual(FString::Printf(TEXT("refused with -32602 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32602);
    TestEqual(TEXT("...reason no_climate_profile"), R.ErrorDataString(TEXT("reason")), FString(TEXT("no_climate_profile")));
    TestEqual(TEXT("...field: the climate value"), R.ErrorDataString(TEXT("field")), FString(TEXT("volumes.WX_Bare.climate.solar_bulk_gain_c")));
    TestNull(TEXT("...and its weather value was not applied"), Fx.Subsys->FindVolumeEnvOverrides(Bare));

    const RealisticSensorsTests::FRpcReply Clear = Fx.Call(TEXT("set_environment"), TEXT(
        R"({"volumes": {"WX_Bare": {"climate": null, "weather": {"humidity_pct": 40}}}})"));
    TestNotNull(FString::Printf(TEXT("a climate null there is accepted (%s)"), *Clear.ErrorMessage()), ResultOf(Clear).Get());
    TestEqual(TEXT("...and the weather value applies"), VolumeHumidity(Fx.Subsys, Bare), 40.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 7. Decision 4a: a value its layer does not read is accepted, with a warning.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcUnreadWarnsTest,
    "RealisticSensors.Thermal.EnvRpc.Set.UnreadOverrideWarns", TestFlags)

bool FRSThermalEnvRpcUnreadWarnsTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    // Three calls warn below; the one that sets the fixed model in the same breath does not.
    AddExpectedMessagePlain(UnreadText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);

    // A banded bedrock whose band 0 has a diurnal shape curve (so it does not read the peak hour) and
    // whose base fields have none; both on the humidity sky model.
    UThermalClimateProfile* Shaped = Fx.Profile();
    Shaped->DiurnalShapeCurve = NewObject<UCurveFloat>(Fx.World);
    UBandedClimateProfile* Banded = NewObject<UBandedClimateProfile>(Fx.World);
    FClimateBand Band;
    Band.Region  = FBox(FVector(-1000.0), FVector(1000.0));
    Band.Profile = Shaped;
    Banded->Bands.Add(Band);
    Fx.Subsys->DefaultClimateProfile = Banded;
    AWeatherEnvironmentVolume* Front = Fx.Spawn(/*bUnbound=*/true, TEXT("RS_Name:WX_Front"), /*bProfile=*/true);
    if (!Front) { AddError(TEXT("could not spawn the volume")); return false; }
    Front->bInherit_AirTemperature = true;

    auto WarningsOf = [](const RealisticSensorsTests::FRpcReply& R)
    {
        TArray<FString> Out;
        const TArray<TSharedPtr<FJsonValue>>* W = nullptr;
        if (const TSharedPtr<FJsonObject> Result = ResultOf(R))
        {
            if (Result->TryGetArrayField(TEXT("warnings"), W)) { for (const TSharedPtr<FJsonValue>& V : *W) { Out.Add(V->AsString()); } }
        }
        return Out;
    };

    // The clear-sky temperature under the humidity model.
    const TArray<FString> Sky = WarningsOf(Fx.Call(TEXT("set_environment"),
        TEXT(R"({"world": {"climate": {"clear_sky_temperature_c": -20}}})")));
    TestEqual(TEXT("clear-sky temperature under the humidity model: one line"), Sky.Num(), 1);
    TestTrue(FString::Printf(TEXT("...naming the field and why (%s)"), Sky.Num() ? *Sky[0] : TEXT("")),
             Sky.Num() == 1 && Sky[0].Contains(TEXT("world climate.clear_sky_temperature_c")) && Sky[0].Contains(TEXT("humidity sky model")));
    TestTrue(TEXT("...and it is set all the same"), Fx.Subsys->GetWorldEnvOverrides().ClearSkyTemperature_C.IsSet());

    // The same with the fixed model in the same call: read, no line.
    const TArray<FString> Fixed = WarningsOf(Fx.Call(TEXT("set_environment"),
        TEXT(R"({"world": {"climate": {"clear_sky_model": "fixed", "clear_sky_temperature_c": -20}}})")));
    TestEqual(TEXT("with the fixed model set in the same call: no line"), Fixed.Num(), 0);

    // The peak hour, which one band of the banded bedrock does not read.
    const TArray<FString> Peak = WarningsOf(Fx.Call(TEXT("set_environment"),
        TEXT(R"({"world": {"climate": {"air_temperature_peak_hour_h": 14}}})")));
    TestTrue(FString::Printf(TEXT("a peak hour one band does not read: one line naming band 0 (%s)"), Peak.Num() ? *Peak[0] : TEXT("")),
             Peak.Num() == 1 && Peak[0].Contains(TEXT("band 0")) && Peak[0].Contains(TEXT("diurnal shape curve"))
             && !Peak[0].Contains(TEXT("base fields")));

    // A range the volume's inherit flag hands to the layer below.
    const TArray<FString> Inherit = WarningsOf(Fx.Call(TEXT("set_environment"),
        TEXT(R"({"volumes": {"WX_Front": {"climate": {"air_temperature_range_c": 3}}}})")));
    TestTrue(FString::Printf(TEXT("a range under bInherit_AirTemperature: one line (%s)"), Inherit.Num() ? *Inherit[0] : TEXT("")),
             Inherit.Num() == 1 && Inherit[0].Contains(TEXT("volume 'WX_Front' climate.air_temperature_range_c"))
             && Inherit[0].Contains(TEXT("bInherit_AirTemperature")));
    return true;
}

// ----------------------------------------------------------------------------
// 8. `overrides` round-trips: get, clear, send them back, get the same.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcRoundTripTest,
    "RealisticSensors.Thermal.EnvRpc.Get.OverridesRoundTrip", TestFlags)

bool FRSThermalEnvRpcRoundTripTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    AWeatherEnvironmentVolume* A = Fx.Spawn(/*bUnbound=*/true,  TEXT("RS_Name:WX_A"), /*bProfile=*/true);
    AWeatherEnvironmentVolume* B = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_B"), /*bProfile=*/false);
    if (!A || !B) { AddError(TEXT("could not spawn the volumes")); return false; }

    // Every kind of value: numbers (one that is not exact in binary), the enum, the wind.
    const RealisticSensorsTests::FRpcReply Set = Fx.Call(TEXT("set_environment"), TEXT(
        R"({"world": {"climate": {"clear_sky_model": "Fixed", "clear_sky_temperature_c": -12.3, "convection_coefficient_w_per_m2k": 4.7},)"
        R"( "weather": {"air_temperature_c": 0.31, "wind_velocity_m_per_s": [1.5, -2.25, 0.1]}},)"
        R"( "volumes": {"WX_A": {"climate": {"air_temperature_mean_c": 11.1}, "weather": {"humidity_pct": 66.6}},)"
        R"( "WX_B": {"weather": {"precipitation_rate_mm_per_h": 0.7}}}})"));
    TestNotNull(FString::Printf(TEXT("the set applies (%s)"), *Set.ErrorMessage()), ResultOf(Set).Get());

    const TSharedPtr<FJsonObject> Before = ResultOf(Fx.Call(TEXT("get_environment"), TEXT("{}")));
    if (!TestNotNull(TEXT("get_environment answers"), Before.Get())) { return false; }
    const FString WorldOverrides = Text(At(Before, TEXT("world.overrides")));
    const FString AOverrides = Text(At(Before, TEXT("volumes.WX_A.overrides")));
    const FString BOverrides = Text(At(Before, TEXT("volumes.WX_B.overrides")));
    AddInfo(FString::Printf(TEXT("world overrides: %s"), *WorldOverrides));

    Fx.Call(TEXT("set_environment"), TEXT(R"({"world": null, "volumes": null})"));
    TestTrue(TEXT("PRECONDITION: everything was cleared"),
             Fx.Subsys->GetWorldEnvOverrides().IsEmpty() && !Fx.Subsys->FindVolumeEnvOverrides(A) && !Fx.Subsys->FindVolumeEnvOverrides(B));

    // Each layer's overrides, unchanged, as a set_environment layer.
    const RealisticSensorsTests::FRpcReply Back = Fx.Call(TEXT("set_environment"), FString::Printf(
        TEXT(R"({"world": %s, "volumes": {"WX_A": %s, "WX_B": %s}})"), *WorldOverrides, *AOverrides, *BOverrides));
    TestNotNull(FString::Printf(TEXT("the overrides are accepted back (%s)"), *Back.ErrorMessage()), ResultOf(Back).Get());

    const TSharedPtr<FJsonObject> After = ResultOf(Fx.Call(TEXT("get_environment"), TEXT("{}")));
    TestEqual(TEXT("get_environment answers the same, every layer"), Text(After), Text(Before));
    TestTrue(TEXT("the enum went out lowercased"),
             At(Before, TEXT("world.overrides.climate")).IsValid()
             && At(Before, TEXT("world.overrides.climate"))->GetStringField(TEXT("clear_sky_model")) == TEXT("fixed"));
    return true;
}

// ----------------------------------------------------------------------------
// 9. `at`: the layers in apply order with their weights, and the values GetEnvironmentAt gives.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcAtTest,
    "RealisticSensors.Thermal.EnvRpc.Get.AtLayersAndWeights", TestFlags)

bool FRSThermalEnvRpcAtTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    Fx.Subsys->DefaultClimateProfile->Humidity_pct = 40.0f;
    // An unbound volume below (Priority -1) and a soft-edged one above it, with a runtime override.
    AWeatherEnvironmentVolume* Base = Fx.Spawn(/*bUnbound=*/true,  TEXT("RS_Name:WX_Base"), /*bProfile=*/false);
    AWeatherEnvironmentVolume* Soft = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_Soft"), /*bProfile=*/false);
    if (!Base || !Soft) { AddError(TEXT("could not spawn the volumes")); return false; }
    Base->Priority = -1.0f;
    Base->bOverride_Humidity = true;
    Base->Humidity_pct = 55.0f;
    Soft->BlendRadius_cm = 1.0e7f;
    const FVector Skirt(1.0e5, 0.0, 0.0);   // 1 km outside the brush, inside a 100 km skirt
    const float W = Soft->GetSpatialWeight(Skirt);
    TestTrue(FString::Printf(TEXT("PRECONDITION: the probe is in the skirt (weight %.6f in (0,1))"), W), W > 0.0f && W < 1.0f);
    Fx.Call(TEXT("set_environment"), TEXT(R"({"volumes": {"WX_Soft": {"weather": {"humidity_pct": 90, "air_temperature_c": 0}}}})"));

    const TSharedPtr<FJsonObject> R = ResultOf(Fx.Call(TEXT("get_environment"), TEXT(R"({"at": [100000, 0, 0]})")));
    if (!TestNotNull(TEXT("get_environment(at) answers"), R.Get())) { return false; }
    const TArray<TSharedPtr<FJsonValue>>* Layers = nullptr;
    if (!TestTrue(TEXT("it lists three layers"), R->TryGetArrayField(TEXT("layers"), Layers) && Layers->Num() == 3)) { return false; }
    const TSharedPtr<FJsonObject> L0 = (*Layers)[0]->AsObject(), L1 = (*Layers)[1]->AsObject(), L2 = (*Layers)[2]->AsObject();
    TestEqual(TEXT("the world first"), L0->GetStringField(TEXT("layer")), FString(TEXT("world")));
    TestEqual(TEXT("then the lower-priority volume"), L1->GetStringField(TEXT("name")), FString(TEXT("WX_Base")));
    TestEqual(TEXT("...at weight 1"), NumberOf(L1, TEXT("weight")), 1.0);
    TestEqual(TEXT("then the soft-edged one"), L2->GetStringField(TEXT("name")), FString(TEXT("WX_Soft")));
    TestEqual(TEXT("...a volume layer"), L2->GetStringField(TEXT("layer")), FString(TEXT("volume")));
    TestEqual(TEXT("...at its spatial weight"), static_cast<float>(NumberOf(L2, TEXT("weight"))), W);

    const FThermalEnvironment Env = Fx.Subsys->GetEnvironmentAt(Skirt);
    const TSharedPtr<FJsonObject> Weather = At(R, TEXT("values.weather"));
    const TSharedPtr<FJsonObject> Climate = At(R, TEXT("values.climate"));
    TestEqual(TEXT("values: the humidity is GetEnvironmentAt's"), static_cast<float>(NumberOf(Weather, TEXT("humidity_pct"))), Env.Humidity_pct);
    TestTrue(FString::Printf(TEXT("...a mix of 55 and 90 (%.4f)"), Env.Humidity_pct), Env.Humidity_pct > 55.0f && Env.Humidity_pct < 90.0f);
    TestEqual(TEXT("values: the air"), static_cast<float>(NumberOf(Weather, TEXT("air_temperature_c"))), Env.AirTemperature_C);
    TestEqual(TEXT("values: the precipitation"), static_cast<float>(NumberOf(Weather, TEXT("precipitation_rate_mm_per_h"))), Env.PrecipitationIntensity);
    TestEqual(TEXT("values: the cloud cover"), static_cast<float>(NumberOf(Weather, TEXT("cloud_cover_frac"))), Env.CloudCover);
    TestEqual(TEXT("values: the convection"), static_cast<float>(NumberOf(Climate, TEXT("convection_coefficient_w_per_m2k"))), Env.ConvectionCoefficient_W_per_m2K);
    TestEqual(TEXT("values: the bulk sun gain"), static_cast<float>(NumberOf(Climate, TEXT("solar_bulk_gain_c"))), Env.SolarBulkGain_C);
    const TArray<TSharedPtr<FJsonValue>>* AtEcho = nullptr;
    TestTrue(TEXT("the point is echoed, cm"), R->TryGetArrayField(TEXT("at"), AtEcho) && AtEcho->Num() == 3 && (*AtEcho)[0]->AsNumber() == 1.0e5);
    return true;
}

// ----------------------------------------------------------------------------
// 9b. A wetness set by hand, from the wire to the ground (RS ADR-0066).
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcWetnessTest,
    "RealisticSensors.Thermal.EnvRpc.Set.WetnessWetsTheGround", TestFlags)

bool FRSThermalEnvRpcWetnessTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    AWeatherEnvironmentVolume* Puddle = Fx.Spawn(/*bUnbound=*/true, TEXT("RS_Name:WX_Puddle"), /*bProfile=*/false);
    if (!Puddle) { AddError(TEXT("could not spawn the volume")); return false; }
    FMaterialThermal Road;
    Road.WaterHold_mm = 0.25f;
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("WetByHand")));
    Fx.Subsys->RegisterLevel(Key, Road, FVector::ZeroVector);
    auto ShareOfRoad = [&Fx, &Key]()   // -1: no wet surface
    {
        Fx.Subsys->ColdStartLevels();
        const FThermalLevel* L = Fx.Subsys->GetLevel(Key);
        return L && L->WetTwin.IsSet() ? L->WetTwin->WetShare : -1.0f;
    };
    auto WetnessThere = [&Fx]()
    {
        return NumberOf(At(ResultOf(Fx.Call(TEXT("get_environment"), TEXT(R"({"at": [0, 0, 0]})"))), TEXT("values.weather")), TEXT("wetness_frac"));
    };
    TestEqual(TEXT("nobody has set one: from the rain"), WetnessThere(), -1.0);
    TestEqual(TEXT("and there is none"), ShareOfRoad(), -1.0f);

    Fx.Call(TEXT("set_environment"), TEXT(R"({"world": {"weather": {"wetness_frac": 0.5}}})"));
    TestEqual(TEXT("the world's"), WetnessThere(), 0.5);
    TestEqual(TEXT("half the road is wet"), ShareOfRoad(), 0.5f);
    Fx.Call(TEXT("set_environment"), TEXT(R"({"volumes": {"WX_Puddle": {"weather": {"wetness_frac": 1}}}})"));
    TestEqual(TEXT("the volume's own, over it"), WetnessThere(), 1.0);
    TestEqual(TEXT("all of it is"), ShareOfRoad(), 1.0f);

    for (const TCHAR* Bad : { TEXT("1.5"), TEXT("-2") })
    {
        const RealisticSensorsTests::FRpcReply R = Fx.Call(TEXT("set_environment"), FString::Printf(TEXT(R"({"world": {"weather": {"wetness_frac": %s}}})"), Bad));
        TestEqual(FString::Printf(TEXT("%s: refused (%s)"), Bad, *R.ErrorMessage()), R.ErrorCode(), -32602);
    }
    Fx.Call(TEXT("set_environment"), TEXT(R"({"world": null, "volumes": null})"));
    TestEqual(TEXT("cleared: from the rain again"), WetnessThere(), -1.0);
    TestEqual(TEXT("and dry"), ShareOfRoad(), -1.0f);

    Puddle->bOverride_Wetness = true;
    Puddle->Wetness_frac = 0.25f;
    TestEqual(TEXT("one authored on the volume"), WetnessThere(), 0.25);
    TestEqual(TEXT("is in its `authored`"),
              NumberOf(At(ResultOf(Fx.Call(TEXT("get_environment"), TEXT("{}"))), TEXT("volumes.WX_Puddle.authored.weather")), TEXT("wetness_frac")), 0.25);
    return true;
}

// ----------------------------------------------------------------------------
// 10. `authored`, and the enum and wind encodings.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcAuthoredTest,
    "RealisticSensors.Thermal.EnvRpc.Get.AuthoredAndEncoding", TestFlags)

bool FRSThermalEnvRpcAuthoredTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    UThermalClimateProfile* Bedrock = Fx.Subsys->DefaultClimateProfile;
    Bedrock->AirTemperatureMean_C = 17.0f;
    // No profile, an authored humidity, an authored wind turned with the volume.
    AWeatherEnvironmentVolume* Bare = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_Bare"), /*bProfile=*/false);
    // A profile with its sky handed to the layer below.
    AWeatherEnvironmentVolume* Sky = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_Sky"), /*bProfile=*/true);
    if (!Bare || !Sky) { AddError(TEXT("could not spawn the volumes")); return false; }
    Bare->bOverride_Humidity = true;
    Bare->Humidity_pct = 33.0f;
    Bare->bOverride_Wind = true;
    Bare->WindVelocityLocal_m_per_s = FVector(2.0, 0.0, 0.0);
    Bare->GetRootComponent()->SetMobility(EComponentMobility::Movable);   // a static brush does not turn
    Bare->SetActorRotation(FRotator(0.0, 90.0, 0.0));
    Sky->bInherit_Sky = true;
    Sky->ClimateProfile->ConvectionCoefficient_W_per_m2K = 6.0f;

    const TSharedPtr<FJsonObject> R = ResultOf(Fx.Call(TEXT("get_environment"), TEXT("{}")));
    if (!TestNotNull(TEXT("get_environment answers"), R.Get())) { return false; }

    // The world: the bedrock's fields; no air pin, so no air.
    const TSharedPtr<FJsonObject> WC = At(R, TEXT("world.authored.climate")), WW = At(R, TEXT("world.authored.weather"));
    TestEqual(TEXT("world: the bedrock's mean"), NumberOf(WC, TEXT("air_temperature_mean_c")), 17.0);
    TestTrue(TEXT("world: the sky model is \"humidity\""), WC.IsValid() && WC->GetStringField(TEXT("clear_sky_model")) == TEXT("humidity"));
    TestTrue(TEXT("world: no air pin, so the air is null"), IsNull(WW, TEXT("air_temperature_c")));
    TestEqual(TEXT("world: every climate field is there"), WC.IsValid() ? WC->Values.Num() : 0, 8);
    TestEqual(TEXT("world: every weather field is there"), WW.IsValid() ? WW->Values.Num() : 0, 6);

    // No profile: the climate is null, the authored humidity is there, the wind is a WORLD vector.
    const TSharedPtr<FJsonObject> BC = At(R, TEXT("volumes.WX_Bare.authored.climate")), BW = At(R, TEXT("volumes.WX_Bare.authored.weather"));
    TestTrue(TEXT("no profile: the climate is null"), IsNull(BC, TEXT("air_temperature_mean_c")) && IsNull(BC, TEXT("solar_bulk_gain_c")));
    TestEqual(TEXT("no profile: the authored humidity"), NumberOf(BW, TEXT("humidity_pct")), 33.0);
    TestTrue(TEXT("no profile: no authored precipitation, so null"), IsNull(BW, TEXT("precipitation_rate_mm_per_h")));
    TestTrue(TEXT("no profile: no cloud cover, so null"), IsNull(BW, TEXT("cloud_cover_frac")));
    const TArray<TSharedPtr<FJsonValue>>* Wind = nullptr;
    TestTrue(TEXT("the authored wind is [x, y, z]"), BW.IsValid() && BW->TryGetArrayField(TEXT("wind_velocity_m_per_s"), Wind) && Wind->Num() == 3);
    if (Wind && Wind->Num() == 3)
    {
        const FVector Expected = Bare->GetResolvedWindWorld_m_per_s();
        TestTrue(FString::Printf(TEXT("...the WORLD vector (%.3f, %.3f), turned with the volume"), Expected.X, Expected.Y),
                 FMath::IsNearlyEqual((*Wind)[0]->AsNumber(), Expected.X, 1e-4) && FMath::IsNearlyEqual((*Wind)[1]->AsNumber(), Expected.Y, 1e-4)
                 && FMath::IsNearlyEqual(Expected.Y, 2.0, 1e-3));
    }

    // An inherit flag: the sky fields are null, the rest the profile's.
    const TSharedPtr<FJsonObject> SC = At(R, TEXT("volumes.WX_Sky.authored.climate")), SW = At(R, TEXT("volumes.WX_Sky.authored.weather"));
    TestTrue(TEXT("bInherit_Sky: the sky model and clear-sky temperature are null"),
             IsNull(SC, TEXT("clear_sky_model")) && IsNull(SC, TEXT("clear_sky_temperature_c")));
    TestTrue(TEXT("bInherit_Sky: the cloud cover is null"), IsNull(SW, TEXT("cloud_cover_frac")));
    TestEqual(TEXT("bInherit_Sky: the convection is the profile's"), NumberOf(SC, TEXT("convection_coefficient_w_per_m2k")), 6.0);

    // The world with an air pin holds it.
    Bedrock->bOverride_AirTemperature = true;
    Bedrock->AirTemperature_C = 8.0f;
    const TSharedPtr<FJsonObject> Pinned = ResultOf(Fx.Call(TEXT("get_environment"), TEXT(R"({"world": true})")));
    TestEqual(TEXT("an air pin is the world's authored air"), NumberOf(At(Pinned, TEXT("world.authored.weather")), TEXT("air_temperature_c")), 8.0);

    // The overrides' encodings: the enum lowercased, the wind [x, y, z].
    const TSharedPtr<FJsonObject> Set = ResultOf(Fx.Call(TEXT("set_environment"), TEXT(
        R"({"world": {"climate": {"clear_sky_model": "FIXED"}, "weather": {"wind_velocity_m_per_s": [3, 4, 0]}}})")));
    const TSharedPtr<FJsonObject> OC = At(Set, TEXT("world.overrides.climate")), OW = At(Set, TEXT("world.overrides.weather"));
    TestTrue(TEXT("the sky model override goes out \"fixed\""), OC.IsValid() && OC->GetStringField(TEXT("clear_sky_model")) == TEXT("fixed"));
    TestTrue(TEXT("...and is the Fixed model"), Fx.Subsys->GetWorldEnvOverrides().ClearSkyModel.Get(EClearSkyModel::Humidity) == EClearSkyModel::Fixed);
    const TArray<TSharedPtr<FJsonValue>>* OWind = nullptr;
    TestTrue(TEXT("the wind override goes out [3, 4, 0]"),
             OW.IsValid() && OW->TryGetArrayField(TEXT("wind_velocity_m_per_s"), OWind) && OWind->Num() == 3
             && (*OWind)[0]->AsNumber() == 3.0 && (*OWind)[1]->AsNumber() == 4.0 && (*OWind)[2]->AsNumber() == 0.0);
    TestEqual(TEXT("the overrides hold only what was set"), OC.IsValid() ? OC->Values.Num() : 0, 1);
    return true;
}

// ----------------------------------------------------------------------------
// 11. Selection: {}, {"world": true}, {"volumes": [...]}; refusals.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRpcSelectionTest,
    "RealisticSensors.Thermal.EnvRpc.Get.Selection", TestFlags)

bool FRSThermalEnvRpcSelectionTest::RunTest(const FString& Parameters)
{
    FEnvRpcWorld Fx;
    if (!Fx.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    if (!Fx.Spawn(/*bUnbound=*/true, TEXT("RS_Name:WX_A"), /*bProfile=*/true)
        || !Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_B"), /*bProfile=*/false))
    {
        AddError(TEXT("could not spawn the volumes")); return false;
    }

    const TSharedPtr<FJsonObject> All = ResultOf(Fx.Call(TEXT("get_environment"), TEXT("{}")));
    TestTrue(TEXT("{}: the world and both volumes"), All.IsValid() && All->HasField(TEXT("world"))
             && At(All, TEXT("volumes.WX_A")).IsValid() && At(All, TEXT("volumes.WX_B")).IsValid());

    const TSharedPtr<FJsonObject> World = ResultOf(Fx.Call(TEXT("get_environment"), TEXT(R"({"world": true})")));
    TestTrue(TEXT("{\"world\": true}: the world only"), World.IsValid() && World->HasField(TEXT("world")) && !World->HasField(TEXT("volumes")));

    const TSharedPtr<FJsonObject> One = ResultOf(Fx.Call(TEXT("get_environment"), TEXT(R"({"volumes": ["wx_b"]})")));
    TestTrue(TEXT("{\"volumes\": [\"wx_b\"]}: that volume only, keyed as registered"),
             One.IsValid() && !One->HasField(TEXT("world")) && At(One, TEXT("volumes.WX_B")).IsValid()
             && At(One, TEXT("volumes"))->Values.Num() == 1);

    const RealisticSensorsTests::FRpcReply Unknown = Fx.Call(TEXT("get_environment"), TEXT(R"({"volumes": ["WX_A", "WX_Nope"]})"));
    TestEqual(TEXT("an unknown name: volume_not_found"), Unknown.ErrorDataString(TEXT("reason")), FString(TEXT("volume_not_found")));
    TestEqual(TEXT("...field: its index"), Unknown.ErrorDataString(TEXT("field")), FString(TEXT("volumes[1]")));

    const RealisticSensorsTests::FRpcReply Both = Fx.Call(TEXT("get_environment"), TEXT(R"({"at": [0, 0, 0], "world": true})"));
    TestEqual(TEXT("'at' beside a selector: param_combination"), Both.ErrorDataString(TEXT("reason")), FString(TEXT("param_combination")));
    TestEqual(TEXT("...field 'at'"), Both.ErrorDataString(TEXT("field")), FString(TEXT("at")));

    const RealisticSensorsTests::FRpcReply False = Fx.Call(TEXT("get_environment"), TEXT(R"({"world": false})"));
    TestEqual(TEXT("{\"world\": false} is refused (the world is selected by true)"), False.ErrorDataString(TEXT("reason")),
              FString(TEXT("param_invalid")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
