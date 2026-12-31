// ThermalEnvNamesTests.cpp — the environment format's names (RS ADR-0048 decisions 4 and 5, step 5).
//
// One mechanical rule maps a wire name to its C++ name and back: the part before the unit goes
// snake_case ↔ PascalCase, the unit comes from one list and is lowercased on the wire, and going back
// the longest unit that ends the name wins. An enum takes no unit. The asset fields carry the C++ names.
// The rule is RS::Thermal::EnvFormat's (Control/ThermalEnvFormat.h), the one the RPCs use; the ADR's table
// and unit list are kept here as the independent check.
//
//   Thermal.EnvNames.FormatMapsToAssetFields  the production unit list is the ADR's; every wire name of
//                                             the ADR's field table maps to the table's C++ name by the
//                                             production rule, and back, and is the format's field of
//                                             that name, in that group and order; every field is a
//                                             UThermalClimateProfile property of that name; every
//                                             weather field is an AWeatherEnvironmentVolume property of
//                                             that name, except the wind (volume-relative, so
//                                             WindVelocityLocal_m_per_s) and the cloud cover (a volume
//                                             authors none); and FThermalEnvOverrides' field list is
//                                             the table's C++ names, in order.
//   Thermal.EnvNames.OldAssetNamesRedirect    each of the 12 [CoreRedirects] PropertyRedirects in
//                                             Config/DefaultRealisticSensors.ini resolves its old name
//                                             to the new property on its class (and, for the profile,
//                                             on UBandedClimateProfile through the super chain). Only
//                                             5 of the 12 are exercised by saved testbed content; a
//                                             consumer's assets may hold any of them.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.EnvNames;Quit"

#include "Misc/AutomationTest.h"
#include "Control/ThermalEnvFormat.h"
#include "Control/ThermalEnvironment.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** One row of ADR-0048 decision 4's field table. */
    struct FEnvNameRow
    {
        const TCHAR* Group;   // "climate" or "weather"
        const TCHAR* Wire;
        const TCHAR* Cpp;
    };

    // The ADR's table, in its order (which is also FThermalEnvOverrides' declaration order).
    const FEnvNameRow EnvNameTable[] = {
        { TEXT("climate"), TEXT("air_temperature_mean_c"),           TEXT("AirTemperatureMean_C") },
        { TEXT("climate"), TEXT("air_temperature_range_c"),          TEXT("AirTemperatureRange_C") },
        { TEXT("climate"), TEXT("air_temperature_peak_hour_h"),      TEXT("AirTemperaturePeakHour_h") },
        { TEXT("climate"), TEXT("clear_sky_model"),                  TEXT("ClearSkyModel") },
        { TEXT("climate"), TEXT("clear_sky_temperature_c"),          TEXT("ClearSkyTemperature_C") },
        { TEXT("climate"), TEXT("convection_coefficient_w_per_m2k"), TEXT("ConvectionCoefficient_W_per_m2K") },
        { TEXT("climate"), TEXT("solar_bulk_gain_c"),                TEXT("SolarBulkGain_C") },
        { TEXT("climate"), TEXT("solar_surface_gain_c"),             TEXT("SolarSurfaceGain_C") },
        { TEXT("weather"), TEXT("air_temperature_c"),                TEXT("AirTemperature_C") },
        { TEXT("weather"), TEXT("humidity_pct"),                     TEXT("Humidity_pct") },
        { TEXT("weather"), TEXT("cloud_cover_frac"),                 TEXT("CloudCover_frac") },
        { TEXT("weather"), TEXT("precipitation_rate_mm_per_h"),      TEXT("PrecipitationRate_mm_per_h") },
        { TEXT("weather"), TEXT("wetness_frac"),                     TEXT("Wetness_frac") },
        { TEXT("weather"), TEXT("wind_velocity_m_per_s"),            TEXT("WindVelocity_m_per_s") },
    };

    // ADR-0048 decision 5: the one unit list, in its C++ spelling, as the ADR writes it.
    const TCHAR* const EnvUnits[] = {
        TEXT("C"), TEXT("h"), TEXT("pct"), TEXT("frac"), TEXT("mm_per_h"), TEXT("m_per_s"), TEXT("W_per_m2K"),
    };

    /** The property of that exact name on Class, or null. FindFProperty matches an FName, which
     *  ignores case, so the spelling is checked too. */
    const FProperty* FindExactProperty(const UClass* Class, const FString& Name)
    {
        const FProperty* Prop = FindFProperty<FProperty>(Class, FName(*Name));
        return (Prop && Prop->GetName().Equals(Name, ESearchCase::CaseSensitive)) ? Prop : nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvNamesFormatMapsToAssetFieldsTest,
    "RealisticSensors.Thermal.EnvNames.FormatMapsToAssetFields", TestFlags)
bool FRSThermalEnvNamesFormatMapsToAssetFieldsTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::EnvFormat;
    TestEqual(TEXT("the ADR's table has 14 fields"), (int32)UE_ARRAY_COUNT(EnvNameTable), 14);

    // The production unit list is the ADR's.
    TArray<FString> AdrUnits;
    for (const TCHAR* Unit : EnvUnits) { AdrUnits.Add(Unit); }
    TestTrue(FString::Printf(TEXT("the unit list is the ADR's (got %s)"), *FString::Join(Units(), TEXT(", "))),
             Units().Num() == AdrUnits.Num()
             && !Units().ContainsByPredicate([&AdrUnits](const FString& U)
                    { return !AdrUnits.ContainsByPredicate([&U](const FString& A) { return A.Equals(U, ESearchCase::CaseSensitive); }); }));

    // The rule, both ways.
    for (const FEnvNameRow& Row : EnvNameTable)
    {
        const FString ToCpp = WireToCpp(Row.Wire);
        TestTrue(FString::Printf(TEXT("%s -> %s by the rule (got %s)"), Row.Wire, Row.Cpp, *ToCpp),
                 ToCpp.Equals(Row.Cpp, ESearchCase::CaseSensitive));
        const FString ToWire = CppToWire(Row.Cpp);
        TestTrue(FString::Printf(TEXT("%s -> %s by the rule (got %s)"), Row.Cpp, Row.Wire, *ToWire),
                 ToWire.Equals(Row.Wire, ESearchCase::CaseSensitive));
    }
    // The longest unit wins: `_h` also ends this name.
    TestTrue(TEXT("precipitation_rate_mm_per_h takes mm_per_h, not h"),
             FindUnit(TEXT("precipitation_rate_mm_per_h"), /*bWire=*/true).Equals(TEXT("mm_per_h"), ESearchCase::CaseSensitive));
    TestTrue(TEXT("an enum takes no unit"), FindUnit(TEXT("clear_sky_model"), /*bWire=*/true).IsEmpty());

    // The format's fields are the table's, in its order and groups: what the RPCs read and write.
    const TArray<FEnvField>& Format = Fields();
    TestEqual(TEXT("the format has 14 fields"), Format.Num(), (int32)UE_ARRAY_COUNT(EnvNameTable));
    for (int32 i = 0; i < Format.Num() && i < (int32)UE_ARRAY_COUNT(EnvNameTable); ++i)
    {
        const FEnvNameRow& Row = EnvNameTable[i];
        TestTrue(FString::Printf(TEXT("format field %d is %s / %s in %s (got %s / %s in %s)"), i, Row.Wire, Row.Cpp, Row.Group,
                                 *Format[i].WireName, *Format[i].CppName, GroupName(Format[i].Group)),
                 Format[i].WireName.Equals(Row.Wire, ESearchCase::CaseSensitive)
                 && Format[i].CppName.Equals(Row.Cpp, ESearchCase::CaseSensitive)
                 && FCString::Strcmp(GroupName(Format[i].Group), Row.Group) == 0);
    }

    // The climate profile carries every field under its C++ name.
    for (const FEnvNameRow& Row : EnvNameTable)
    {
        TestNotNull(*FString::Printf(TEXT("UThermalClimateProfile has %s (%s)"), Row.Cpp, Row.Group),
                    FindExactProperty(UThermalClimateProfile::StaticClass(), Row.Cpp));
    }

    // The volume carries every weather field under its C++ name, with two exceptions (decision 5 and
    // decision 7): its wind turns with the volume, so it is the volume-relative WindVelocityLocal_m_per_s,
    // and a volume authors no cloud cover (its sky comes from its profile or from below).
    const UClass* VolumeClass = AWeatherEnvironmentVolume::StaticClass();
    for (const FEnvNameRow& Row : EnvNameTable)
    {
        if (FCString::Strcmp(Row.Group, TEXT("weather")) != 0) { continue; }
        const FString Cpp = Row.Cpp;
        if (Cpp.Equals(TEXT("WindVelocity_m_per_s"), ESearchCase::CaseSensitive))
        {
            TestNotNull(TEXT("the volume's wind is WindVelocityLocal_m_per_s"),
                        FindExactProperty(VolumeClass, TEXT("WindVelocityLocal_m_per_s")));
            TestNull(TEXT("the volume has no world-vector WindVelocity_m_per_s"), FindExactProperty(VolumeClass, Cpp));
            continue;
        }
        if (Cpp.Equals(TEXT("CloudCover_frac"), ESearchCase::CaseSensitive))
        {
            TestNull(TEXT("the volume authors no cloud cover"), FindExactProperty(VolumeClass, Cpp));
            continue;
        }
        TestNotNull(*FString::Printf(TEXT("AWeatherEnvironmentVolume has %s"), *Cpp), FindExactProperty(VolumeClass, Cpp));
    }

    // The runtime override set's fields (not reflected: its exported field list, which the code's own
    // field macro writes, so each name is a member and an EThermalEnvOverrideField value).
    const TArray<FString> Fields = FThermalEnvOverrides::FieldNames();
    TestEqual(TEXT("FThermalEnvOverrides has 14 fields"), Fields.Num(), (int32)UE_ARRAY_COUNT(EnvNameTable));
    for (int32 i = 0; i < Fields.Num() && i < (int32)UE_ARRAY_COUNT(EnvNameTable); ++i)
    {
        TestTrue(FString::Printf(TEXT("FThermalEnvOverrides field %d is %s (got %s)"), i, EnvNameTable[i].Cpp, *Fields[i]),
                 Fields[i].Equals(EnvNameTable[i].Cpp, ESearchCase::CaseSensitive));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvNamesOldAssetNamesRedirectTest,
    "RealisticSensors.Thermal.EnvNames.OldAssetNamesRedirect",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSThermalEnvNamesOldAssetNamesRedirectTest::RunTest(const FString& Parameters)
{
    // RS ADR-0048 decision 5: the asset fields were renamed with PropertyRedirects so saved assets
    // (ours and consumers') keep their values. Data tolerance, not a code alias.
    struct FRedirect { const UStruct* Class; const TCHAR* Old; const TCHAR* New; };
    const UStruct* Profile = UThermalClimateProfile::StaticClass();
    const UStruct* Volume  = AWeatherEnvironmentVolume::StaticClass();
    const FRedirect Redirects[] = {
        { Profile, TEXT("AmbientMeanTemperature_C"),         TEXT("AirTemperatureMean_C") },
        { Profile, TEXT("AmbientDiurnalRange_C"),            TEXT("AirTemperatureRange_C") },
        { Profile, TEXT("AmbientPeakHour_h"),                TEXT("AirTemperaturePeakHour_h") },
        { Profile, TEXT("bPinAirTemperature"),               TEXT("bOverride_AirTemperature") },
        { Profile, TEXT("AirTemperaturePin_C"),              TEXT("AirTemperature_C") },
        { Profile, TEXT("CloudCover"),                       TEXT("CloudCover_frac") },
        { Profile, TEXT("PrecipitationIntensity"),           TEXT("PrecipitationRate_mm_per_h") },
        { Profile, TEXT("WindVelocity"),                     TEXT("WindVelocity_m_per_s") },
        { Volume,  TEXT("AirTemperatureOverride_C"),         TEXT("AirTemperature_C") },
        { Volume,  TEXT("bOverride_PrecipitationIntensity"), TEXT("bOverride_PrecipitationRate") },
        { Volume,  TEXT("PrecipitationIntensity"),           TEXT("PrecipitationRate_mm_per_h") },
        { Volume,  TEXT("WindVelocity"),                     TEXT("WindVelocityLocal_m_per_s") },
    };
    for (const FRedirect& R : Redirects)
    {
        const FName Got = FProperty::FindRedirectedPropertyName(R.Class, FName(R.Old));
        TestEqual(FString::Printf(TEXT("%s.%s redirects to %s"), *R.Class->GetName(), R.Old, R.New),
                  Got.ToString(), FString(R.New));
        TestNotNull(FString::Printf(TEXT("%s.%s exists"), *R.Class->GetName(), R.New),
                    FindFProperty<FProperty>(R.Class, FName(R.New)));
        if (R.Class == Profile)
        {
            // A banded profile is a subclass. FindRedirectedPropertyName looks at the one struct it is
            // given; the tagged-property loader walks the super chain itself and asks each struct
            // (engine Class.cpp, the GetSuperStructIterator loops), so this does the same walk.
            FName Banded = NAME_None;
            for (const UStruct* S = UBandedClimateProfile::StaticClass(); S && Banded.IsNone(); S = S->GetSuperStruct())
            {
                Banded = FProperty::FindRedirectedPropertyName(S, FName(R.Old));
            }
            TestEqual(FString::Printf(TEXT("BandedClimateProfile.%s redirects to %s (through its super chain)"), R.Old, R.New),
                      Banded.ToString(), FString(R.New));
        }
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
