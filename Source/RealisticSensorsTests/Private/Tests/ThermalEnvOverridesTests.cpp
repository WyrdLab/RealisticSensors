// ThermalEnvOverridesTests.cpp — the per-world runtime environment state (RS ADR-0048, step 2).
//
// UThermalWorldSubsystem holds one override set for the world and one per registered weather volume.
// GetEnvironmentAtHour applies the world's with the bedrock climate profile and a volume's with its
// own profile and over its authored overrides; set_environment writes these sets (through
// RS::Thermal::EnvFormat, which these tests call as its handler does), never an asset or a placed volume.
//
//   Thermal.EnvOverrides.SetThenClearRestoresAuthored  a world and a volume override, set and then
//                                                     cleared one field at a time, give back the
//                                                     authored values exactly, and leave no entry.
//   Thermal.EnvOverrides.AssetUnchangedAfterSet       a world change over the bedrock profile
//                                                     leaves every field of the profile asset as it
//                                                     was, and the resolved environment has the new
//                                                     air, as its reference air too. The FIXME's test.
//   Thermal.EnvOverrides.VolumeActorUnchangedAfterSet a change to a named volume leaves its
//                                                     bOverride_* flags and fields as authored, and
//                                                     the environment inside it has the new values.
//   Thermal.EnvOverrides.SoftEdgeMixesAsBefore        in a soft-edged volume's skirt, a runtime
//                                                     override mixes in by the volume's weight
//                                                     (LerpEnvironment), the same as an authored one.
//   Thermal.EnvOverrides.UnregisterDropsOverrides     a volume that unregisters loses its overrides,
//                                                     with one Log line naming it.
//   Thermal.EnvOverrides.AirOverrideSetsReferenceAir  under a Fixed sky, the world air override gives
//                                                     the same reference air and sky as the old pin.
//   Thermal.EnvOverrides.PrecipitationOverrideReachesSky  a world precipitation override over a dry
//                                                     bedrock raises the sky's precipitation and its
//                                                     cloud term, with a profile and without one.
//   Thermal.EnvOverrides.BandGetsWorldOverride        a banded bedrock's band gets the world override,
//                                                     its diurnal mean included.
//   Thermal.EnvOverrides.OverrideRebakesField         the env-field bake's signature moves with a world
//                                                     or volume override and comes back when cleared.
//
// One set of defaults (ADR-0048 decision 12, step 4): a world with no DefaultClimateProfile resolves from a
// default-constructed profile, and says so once in a [NoClimate] Warning.
//
//   Thermal.Defaults.NoProfileEqualsDefaultProfile    at two hours, no profile resolves every
//                                                     FThermalEnvironment field equal to a new profile.
//   Thermal.Defaults.NoClimateWarnsOnce               [NoClimate] fires once across several resolves.
//   Thermal.Defaults.NoClimateSilentWithProfile       silent with a DefaultClimateProfile, and with only
//                                                     an unbound volume that has a profile.
//   Thermal.Defaults.WorldMeanOverrideWithoutProfile  a world mean override with no profile moves the air.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.EnvOverrides+RealisticSensors.Thermal.Defaults;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalEnvFormat.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The text of the line UnregisterEnvironmentVolume logs when it drops a volume's overrides. */
    const TCHAR* const DroppedText = TEXT("its runtime environment overrides are dropped");

    /** The start of the [NoClimate] Warning (UThermalWorldSubsystem::WarnOnceIfNoClimateAuthored), as a
     *  plain needle and as a pattern (brackets escaped: unescaped they are a character class). */
    const TCHAR* const NoClimateText    = TEXT("[NoClimate] nothing in this world sets a climate");
    const TCHAR* const NoClimatePattern = TEXT("\\[NoClimate\\] nothing in this world sets a climate");

    /** A fixture world with its thermal subsystem at noon, and the volumes it registered, which it
     *  unregisters at teardown. */
    struct FEnvWorld : RealisticSensorsTests::FControllerFixture
    {
        UThermalWorldSubsystem* Subsys = nullptr;
        TArray<AWeatherEnvironmentVolume*> Registered;

        FEnvWorld()
        {
            Subsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
            if (Subsys) { Subsys->SetTimeOfDayHours(12.0f); }
        }

        ~FEnvWorld()
        {
            if (Subsys) { for (AWeatherEnvironmentVolume* V : Registered) { Subsys->UnregisterEnvironmentVolume(V); } }
        }

        UThermalClimateProfile* Profile() const { return NewObject<UThermalClimateProfile>(World); }

        AWeatherEnvironmentVolume* Spawn(bool bUnbound, const TCHAR* Tag = nullptr)
        {
            AWeatherEnvironmentVolume* V = World->SpawnActor<AWeatherEnvironmentVolume>();
            if (!V) { return nullptr; }
            V->bUnbound = bUnbound;
            if (Tag) { V->Tags.Add(FName(Tag)); }
            Subsys->RegisterEnvironmentVolume(V);
            Registered.Add(V);
            return V;
        }

        FThermalEnvironment At(const FVector& P = FVector::ZeroVector) const { return Subsys->GetEnvironmentAt(P); }

        /** Apply a change in the format (RS ADR-0048) as set_environment does: read, then apply.
         *  @return False when the change was refused (nothing applied). */
        bool SetEnv(const FString& Json) const
        {
            TSharedPtr<FJsonObject> Doc;
            if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Doc) || !Doc.IsValid()) { return false; }
            RS::Thermal::EnvFormat::FChanges Changes;
            RS::Thermal::EnvFormat::FProblem Problem;
            if (!RS::Thermal::EnvFormat::ReadChanges(*Subsys, Doc, Changes, Problem)) { return false; }
            RS::Thermal::EnvFormat::ApplyChanges(*Subsys, Changes);
            return true;
        }
    };
}

// ----------------------------------------------------------------------------
// 1. Set, then clear: the authored value comes back, on the world and on a volume.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesSetThenClearTest,
    "RealisticSensors.Thermal.EnvOverrides.SetThenClearRestoresAuthored", TestFlags)

bool FRSThermalEnvOverridesSetThenClearTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }

    UThermalClimateProfile* Bedrock = Fx.Profile();
    Bedrock->AirTemperatureMean_C     = 15.0f;
    Bedrock->AirTemperatureRange_C    = 8.0f;
    Bedrock->Humidity_pct             = 40.0f;
    Fx.Subsys->DefaultClimateProfile  = Bedrock;
    const FThermalEnvironment Authored = Fx.At();

    // ---- The world layer: a climate field and a weather field ----
    FThermalEnvOverrides World;
    World.AirTemperatureMean_C     = 25.0f;
    World.Humidity_pct             = 80.0f;
    TestTrue(TEXT("the world layer takes the overrides"), Fx.Subsys->MergeEnvOverrides(nullptr, World));
    const FThermalEnvironment WithWorld = Fx.At();
    TestEqual(TEXT("the mean override moves the air by the difference in means"),
              WithWorld.AirTemperature_C, Authored.AirTemperature_C + 10.0f, 1e-4f);
    TestEqual(TEXT("the humidity override applies"), WithWorld.Humidity_pct, 80.0f);

    TestTrue(TEXT("clearing the mean says it was set"),
             Fx.Subsys->ClearEnvOverride(nullptr, EThermalEnvOverrideField::AirTemperatureMean_C));
    TestEqual(TEXT("...and the air is authored again, exactly"), Fx.At().AirTemperature_C, Authored.AirTemperature_C);
    TestEqual(TEXT("...while the humidity override stays"), Fx.At().Humidity_pct, 80.0f);
    TestTrue(TEXT("clearing the humidity says it was set"),
             Fx.Subsys->ClearEnvOverride(nullptr, EThermalEnvOverrideField::Humidity_pct));
    TestFalse(TEXT("clearing it again says it was not"),
              Fx.Subsys->ClearEnvOverride(nullptr, EThermalEnvOverrideField::Humidity_pct));
    const FThermalEnvironment Cleared = Fx.At();
    TestEqual(TEXT("the world cleared: authored air"), Cleared.AirTemperature_C, Authored.AirTemperature_C);
    TestEqual(TEXT("the world cleared: authored humidity"), Cleared.Humidity_pct, Authored.Humidity_pct);
    TestEqual(TEXT("the world cleared: authored sky"), Cleared.SkyTemperature_C, Authored.SkyTemperature_C);
    TestTrue(TEXT("the world set is empty"), Fx.Subsys->GetWorldEnvOverrides().IsEmpty());

    // ---- A volume layer: over an authored override ----
    AWeatherEnvironmentVolume* Vol = Fx.Spawn(/*bUnbound=*/true);
    if (!Vol) { AddError(TEXT("could not spawn a weather volume")); return false; }
    Vol->bOverride_Humidity = true;
    Vol->Humidity_pct       = 30.0f;
    const FThermalEnvironment VolAuthored = Fx.At();
    TestEqual(TEXT("PRECONDITION: the volume's authored humidity applies"), VolAuthored.Humidity_pct, 30.0f);

    FThermalEnvOverrides VolSet;
    VolSet.Humidity_pct = 70.0f;
    TestTrue(TEXT("the volume layer takes the override"), Fx.Subsys->MergeEnvOverrides(Vol, VolSet));
    TestEqual(TEXT("the runtime override wins over the authored one"), Fx.At().Humidity_pct, 70.0f);
    TestTrue(TEXT("clearing it says it was set"),
             Fx.Subsys->ClearEnvOverride(Vol, EThermalEnvOverrideField::Humidity_pct));
    TestEqual(TEXT("the volume's authored humidity is back"), Fx.At().Humidity_pct, 30.0f);
    TestEqual(TEXT("...and its air as before"), Fx.At().AirTemperature_C, VolAuthored.AirTemperature_C);
    TestNull(TEXT("an emptied volume set leaves no entry"), Fx.Subsys->FindVolumeEnvOverrides(Vol));
    TestTrue(TEXT("the authored flag was never touched"), Vol->bOverride_Humidity && Vol->Humidity_pct == 30.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 2. A world change writes the world layer, never the bedrock asset (the FIXME's own test).
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesAssetUnchangedTest,
    "RealisticSensors.Thermal.EnvOverrides.AssetUnchangedAfterSet", TestFlags)

bool FRSThermalEnvOverridesAssetUnchangedTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }

    UThermalClimateProfile* Bedrock = Fx.Profile();
    Bedrock->AirTemperatureMean_C     = 18.0f;
    Fx.Subsys->DefaultClimateProfile  = Bedrock;
    // Every field of the profile the change below could reach, as authored.
    const bool  Pin0 = Bedrock->bOverride_AirTemperature;
    const float PinC0 = Bedrock->AirTemperature_C, Precip0 = Bedrock->PrecipitationRate_mm_per_h,
                Hum0 = Bedrock->Humidity_pct, Mean0 = Bedrock->AirTemperatureMean_C;

    TestTrue(TEXT("a world change over the bedrock profile applies"), Fx.SetEnv(TEXT(
        R"({"world": {"weather": {"air_temperature_c": -4, "precipitation_rate_mm_per_h": 2, "humidity_pct": 90}}})")));

    TestTrue(TEXT("the profile is not pinned"), Bedrock->bOverride_AirTemperature == Pin0);
    TestEqual(TEXT("its pin value is as authored"), Bedrock->AirTemperature_C, PinC0);
    TestEqual(TEXT("its precipitation is as authored"), Bedrock->PrecipitationRate_mm_per_h, Precip0);
    TestEqual(TEXT("its humidity is as authored"), Bedrock->Humidity_pct, Hum0);
    TestEqual(TEXT("its mean is as authored"), Bedrock->AirTemperatureMean_C, Mean0);

    const FThermalEnvOverrides& World = Fx.Subsys->GetWorldEnvOverrides();
    TestTrue(TEXT("the world layer holds the air"),
             World.AirTemperature_C.IsSet() && World.AirTemperature_C.GetValue() == -4.0f);

    const FThermalEnvironment Env = Fx.At();
    TestEqual(TEXT("the resolved air is the new air"), Env.AirTemperature_C, -4.0f);
    TestEqual(TEXT("...and so is the reference air, as the pin did"), Env.ClearSkyReferenceAir_C, -4.0f);
    TestEqual(TEXT("the resolved precipitation is the new one"), Env.PrecipitationIntensity, 2.0f);
    TestEqual(TEXT("the resolved humidity is the new one"), Env.Humidity_pct, 90.0f);
    TestTrue(TEXT("the phase emerges from the new air: snow"), Env.PrecipitationType == EPrecipitationType::Snow);
    return true;
}

// ----------------------------------------------------------------------------
// 3. A volume change writes its runtime overrides, never the actor.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesVolumeActorUnchangedTest,
    "RealisticSensors.Thermal.EnvOverrides.VolumeActorUnchangedAfterSet", TestFlags)

bool FRSThermalEnvOverridesVolumeActorUnchangedTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    Fx.Subsys->DefaultClimateProfile = Fx.Profile();

    AWeatherEnvironmentVolume* Vol = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_EnvCell"));
    if (!Vol) { AddError(TEXT("could not spawn a weather volume")); return false; }
    // Authored: an air override on, the rest off.
    Vol->bOverride_AirTemperature = true;   Vol->AirTemperature_C = 12.0f;
    Vol->bOverride_Humidity = false;        Vol->Humidity_pct = 50.0f;
    Vol->bOverride_PrecipitationRate      = false;  Vol->PrecipitationRate_mm_per_h = 0.0f;
    TestTrue(TEXT("PRECONDITION: the bounded volume contains the probe point"),
             Vol->GetSpatialWeight(FVector::ZeroVector) == 1.0f);

    TestTrue(TEXT("a change to the named volume applies"), Fx.SetEnv(TEXT(
        R"({"volumes": {"WX_EnvCell": {"weather": {"air_temperature_c": 3, "humidity_pct": 77, "precipitation_rate_mm_per_h": 1}}}})")));

    TestTrue(TEXT("the authored air override is as it was"),
             Vol->bOverride_AirTemperature && Vol->AirTemperature_C == 12.0f);
    TestTrue(TEXT("the humidity flag and value are as authored"), !Vol->bOverride_Humidity && Vol->Humidity_pct == 50.0f);
    TestTrue(TEXT("the precipitation flag and value are as authored"),
             !Vol->bOverride_PrecipitationRate && Vol->PrecipitationRate_mm_per_h == 0.0f);

    const FThermalEnvOverrides* Runtime = Fx.Subsys->FindVolumeEnvOverrides(Vol);
    TestTrue(TEXT("the volume's runtime set holds the three fields"),
             Runtime && Runtime->AirTemperature_C.IsSet()
             && Runtime->Humidity_pct.IsSet() && Runtime->PrecipitationRate_mm_per_h.IsSet());
    TestTrue(TEXT("the world layer was not written"), Fx.Subsys->GetWorldEnvOverrides().IsEmpty());

    const FThermalEnvironment Env = Fx.At();
    TestEqual(TEXT("inside: the runtime air wins over the authored one"), Env.AirTemperature_C, 3.0f);
    TestEqual(TEXT("inside: the runtime humidity"), Env.Humidity_pct, 77.0f);
    TestEqual(TEXT("inside: the runtime precipitation"), Env.PrecipitationIntensity, 1.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 4. In a soft skirt a runtime override mixes in by the weight, as an authored one does.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesSoftEdgeTest,
    "RealisticSensors.Thermal.EnvOverrides.SoftEdgeMixesAsBefore", TestFlags)

bool FRSThermalEnvOverridesSoftEdgeTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    UThermalClimateProfile* Bedrock = Fx.Profile();
    Bedrock->Humidity_pct = 40.0f;
    Fx.Subsys->DefaultClimateProfile = Bedrock;

    const FVector Skirt(1.0e5, 0.0, 0.0);   // 1 km outside the brush, inside a 100 km skirt
    const FThermalEnvironment Outer = Fx.At(Skirt);

    AWeatherEnvironmentVolume* Vol = Fx.Spawn(/*bUnbound=*/false);
    if (!Vol) { AddError(TEXT("could not spawn a weather volume")); return false; }
    Vol->BlendRadius_cm = 1.0e7f;
    const float W = Vol->GetSpatialWeight(Skirt);
    TestTrue(FString::Printf(TEXT("PRECONDITION: the probe is in the skirt (weight %.6f in (0,1))"), W), W > 0.0f && W < 1.0f);

    FThermalEnvOverrides Set;
    Set.AirTemperature_C = 0.0f;
    Set.Humidity_pct     = 90.0f;
    TestTrue(TEXT("the volume takes the overrides"), Fx.Subsys->MergeEnvOverrides(Vol, Set));
    const FThermalEnvironment Runtime = Fx.At(Skirt);

    // The mix: LerpEnvironment(outer, contribution, w). Air and humidity pass the end-of-composition
    // sky resolve untouched, so the resolved Outer gives the pre-resolve values.
    FThermalEnvironment Contribution = Outer;
    Contribution.AirTemperature_C = 0.0f;
    Contribution.Humidity_pct     = 90.0f;
    const FThermalEnvironment Expected = UThermalWorldSubsystem::LerpEnvironment(Outer, Contribution, W);
    TestEqual(TEXT("the air is LerpEnvironment(outer, contribution, w)"), Runtime.AirTemperature_C, Expected.AirTemperature_C, 1e-5f);
    TestEqual(TEXT("the humidity is LerpEnvironment(outer, contribution, w)"), Runtime.Humidity_pct, Expected.Humidity_pct, 1e-5f);

    // ...and exactly what the same values AUTHORED on the volume give.
    TestTrue(TEXT("clear the runtime air"), Fx.Subsys->ClearEnvOverride(Vol, EThermalEnvOverrideField::AirTemperature_C));
    TestTrue(TEXT("clear the runtime humidity"), Fx.Subsys->ClearEnvOverride(Vol, EThermalEnvOverrideField::Humidity_pct));
    Vol->bOverride_AirTemperature = true;  Vol->AirTemperature_C = 0.0f;
    Vol->bOverride_Humidity       = true;  Vol->Humidity_pct             = 90.0f;
    const FThermalEnvironment Authored = Fx.At(Skirt);
    TestEqual(TEXT("as authored: air"), Runtime.AirTemperature_C, Authored.AirTemperature_C);
    TestEqual(TEXT("as authored: humidity"), Runtime.Humidity_pct, Authored.Humidity_pct);
    TestEqual(TEXT("as authored: sky"), Runtime.SkyTemperature_C, Authored.SkyTemperature_C);
    TestEqual(TEXT("as authored: in-band sky"), Runtime.SkyTemperatureInband_C, Authored.SkyTemperatureInband_C);
    TestEqual(TEXT("as authored: reference air"), Runtime.ClearSkyReferenceAir_C, Authored.ClearSkyReferenceAir_C);
    return true;
}

// ----------------------------------------------------------------------------
// 5. A volume that unregisters drops its overrides, with one Log line naming it.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesUnregisterDropsTest,
    "RealisticSensors.Thermal.EnvOverrides.UnregisterDropsOverrides", TestFlags)

bool FRSThermalEnvOverridesUnregisterDropsTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    Fx.Subsys->DefaultClimateProfile = Fx.Profile();

    AWeatherEnvironmentVolume* Vol = Fx.Spawn(/*bUnbound=*/true, TEXT("RS_Name:WX_Leaving"));
    AWeatherEnvironmentVolume* Bare = Fx.Spawn(/*bUnbound=*/false);
    if (!Vol || !Bare) { AddError(TEXT("could not spawn the weather volumes")); return false; }
    FThermalEnvOverrides Set;
    Set.Humidity_pct = 95.0f;
    TestTrue(TEXT("the volume takes the override"), Fx.Subsys->MergeEnvOverrides(Vol, Set));
    TestEqual(TEXT("PRECONDITION: it applies"), Fx.At().Humidity_pct, 95.0f);

    RealisticSensorsTests::FTextCapture Dropped(DroppedText);
    RealisticSensorsTests::FTextCapture Named(TEXT("'WX_Leaving'"));
    Fx.Subsys->UnregisterEnvironmentVolume(Vol);
    TestEqual(TEXT("one line says the overrides were dropped"), Dropped.Num(), 1);
    TestTrue(TEXT("...and names the volume"), Named.Num() >= 1);
    TestNull(TEXT("the volume has no overrides"), Fx.Subsys->FindVolumeEnvOverrides(Vol));
    Fx.Subsys->UnregisterEnvironmentVolume(Bare);
    TestEqual(TEXT("a volume with no overrides unregisters without that line"), Dropped.Num(), 1);

    Fx.Subsys->RegisterEnvironmentVolume(Vol);
    TestNull(TEXT("registered again, it has none"), Fx.Subsys->FindVolumeEnvOverrides(Vol));
    TestEqual(TEXT("...and the environment is the authored one"), Fx.At().Humidity_pct,
              Fx.Subsys->DefaultClimateProfile->Humidity_pct);

    FThermalEnvOverrides Orphan;
    Orphan.Humidity_pct = 10.0f;
    TestFalse(TEXT("an unregistered volume takes no override"), Fx.Subsys->MergeEnvOverrides(Bare, Orphan));
    TestNull(TEXT("...and holds none"), Fx.Subsys->FindVolumeEnvOverrides(Bare));
    return true;
}

// ----------------------------------------------------------------------------
// 6. Under a Fixed sky the world air override is the old pin: same reference air, same sky.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesAirSetsReferenceTest,
    "RealisticSensors.Thermal.EnvOverrides.AirOverrideSetsReferenceAir", TestFlags)

bool FRSThermalEnvOverridesAirSetsReferenceTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }

    auto FixedSky = [&Fx]()
    {
        UThermalClimateProfile* P = Fx.Profile();
        P->AirTemperatureMean_C     = 15.0f;
        P->ClearSkyModel            = EClearSkyModel::Fixed;
        P->ClearSkyTemperature_C    = -20.0f;
        P->Humidity_pct             = 55.0f;
        return P;
    };
    // The old way: the profile pinned.
    UThermalClimateProfile* Pinned = FixedSky();
    Pinned->bOverride_AirTemperature = true;
    Pinned->AirTemperature_C         = 5.0f;
    Fx.Subsys->DefaultClimateProfile = Pinned;
    const FThermalEnvironment Old = Fx.At();

    // The new way: the same profile unpinned, and the world's runtime air.
    UThermalClimateProfile* Free = FixedSky();
    Fx.Subsys->DefaultClimateProfile = Free;
    TestEqual(TEXT("PRECONDITION: unpinned, the reference air is the mean"), Fx.At().ClearSkyReferenceAir_C, 15.0f);
    TestTrue(TEXT("the world's air applies"), Fx.SetEnv(TEXT(R"({"world": {"weather": {"air_temperature_c": 5}}})")));
    const FThermalEnvironment New = Fx.At();

    TestEqual(TEXT("the reference air is the pin's"), New.ClearSkyReferenceAir_C, Old.ClearSkyReferenceAir_C);
    TestEqual(TEXT("the air is the pin's"), New.AirTemperature_C, Old.AirTemperature_C);
    TestEqual(TEXT("the broadband sky is the pin's"), New.SkyTemperature_C, Old.SkyTemperature_C);
    TestEqual(TEXT("the in-band sky is the pin's"), New.SkyTemperatureInband_C, Old.SkyTemperatureInband_C);
    TestFalse(TEXT("the profile is still unpinned"), Free->bOverride_AirTemperature);
    return true;
}

// ----------------------------------------------------------------------------
// 7. A world precipitation override seeds the sky's precipitation.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesPrecipReachesSkyTest,
    "RealisticSensors.Thermal.EnvOverrides.PrecipitationOverrideReachesSky", TestFlags)

bool FRSThermalEnvOverridesPrecipReachesSkyTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    UThermalClimateProfile* Dry = Fx.Profile();
    Dry->bOverride_AirTemperature   = true;
    Dry->AirTemperature_C           = 20.0f;
    Dry->Humidity_pct               = 60.0f;
    Dry->CloudCover_frac            = 0.0f;
    Dry->PrecipitationRate_mm_per_h = 0.0f;
    Fx.Subsys->DefaultClimateProfile = Dry;
    const FThermalEnvironment Clear = Fx.At();
    TestTrue(TEXT("PRECONDITION: a dry bedrock has a clear sky"),
             FMath::IsNearlyZero(Clear.CloudFractionEffective) && Clear.SkyPrecipitationIntensity_mm_per_h == 0.0f);

    FThermalEnvOverrides Rain;
    Rain.PrecipitationRate_mm_per_h = 5.0f;
    Fx.Subsys->MergeEnvOverrides(nullptr, Rain);
    const FThermalEnvironment Wet = Fx.At();
    TestEqual(TEXT("the sky's precipitation is the override"), Wet.SkyPrecipitationIntensity_mm_per_h, 5.0f);
    TestTrue(TEXT("...so the deck closes"), FMath::IsNearlyEqual(Wet.CloudFractionEffective, 1.0f, 1e-4f));
    TestTrue(TEXT("...and the sky is warmer"), Wet.SkyTemperature_C > Clear.SkyTemperature_C + 1.0f);

    // With no profile the override lies on the default profile's values (ADR-0048 decision 12),
    // before the sky is seeded too.
    Fx.Subsys->DefaultClimateProfile = nullptr;
    const FThermalEnvironment NoProfile = Fx.At();
    TestEqual(TEXT("no profile: the sky's precipitation is the override"), NoProfile.SkyPrecipitationIntensity_mm_per_h, 5.0f);
    TestEqual(TEXT("no profile: so is the surface's"), NoProfile.PrecipitationIntensity, 5.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 8. A banded bedrock's band gets the world override.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesBandTest,
    "RealisticSensors.Thermal.EnvOverrides.BandGetsWorldOverride", TestFlags)

bool FRSThermalEnvOverridesBandTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }

    UThermalClimateProfile* Inner = Fx.Profile();
    Inner->AirTemperatureMean_C     = 10.0f;
    Inner->AirTemperatureRange_C    = 0.0f;   // constant air: the air IS the mean
    Inner->Humidity_pct             = 40.0f;
    UBandedClimateProfile* Banded = NewObject<UBandedClimateProfile>(Fx.World);
    Banded->AirTemperatureRange_C = 0.0f;
    Banded->Humidity_pct          = 50.0f;
    FClimateBand Band;
    Band.Region  = FBox(FVector(-1000.0), FVector(1000.0));
    Band.Profile = Inner;
    Banded->Bands.Add(Band);
    Fx.Subsys->DefaultClimateProfile = Banded;

    const FVector InBand = FVector::ZeroVector;
    const FVector OutOfBand(1.0e5, 0.0, 0.0);
    TestEqual(TEXT("PRECONDITION: the band applies inside it"), Fx.At(InBand).Humidity_pct, 40.0f);
    TestEqual(TEXT("PRECONDITION: the base fields apply outside it"), Fx.At(OutOfBand).Humidity_pct, 50.0f);

    FThermalEnvOverrides World;
    World.Humidity_pct             = 85.0f;
    World.AirTemperatureMean_C     = 30.0f;
    Fx.Subsys->MergeEnvOverrides(nullptr, World);
    const FThermalEnvironment In = Fx.At(InBand);
    TestEqual(TEXT("inside the band: the world humidity"), In.Humidity_pct, 85.0f);
    TestEqual(TEXT("inside the band: the world mean drives the band's air"), In.AirTemperature_C, 30.0f, 1e-4f);
    TestEqual(TEXT("inside the band: ...and is its reference air"), In.ClearSkyReferenceAir_C, 30.0f);
    TestEqual(TEXT("outside every band: the world humidity too"), Fx.At(OutOfBand).Humidity_pct, 85.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 9. The env-field bake's skip signature moves with a runtime override.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvOverridesOverrideRebakesFieldTest,
    "RealisticSensors.Thermal.EnvOverrides.OverrideRebakesField", TestFlags)

bool FRSThermalEnvOverridesOverrideRebakesFieldTest::RunTest(const FString& Parameters)
{
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    Fx.Subsys->DefaultClimateProfile = Fx.Profile();
    AWeatherEnvironmentVolume* Vol = Fx.Spawn(/*bUnbound=*/false, TEXT("RS_Name:WX_BakeCell"));
    if (!Vol) { AddError(TEXT("could not spawn a weather volume")); return false; }

    UThermalWorldSubsystem* Subsys = Fx.Subsys;
    auto Sig = [Subsys]()
    {
        return Subsys->EnvFieldBakeSignature(nullptr, FVector2D(-1000.0), FVector2D(2000.0), 0.0f, 10000.0f, -10000.0f);
    };
    const uint32 Authored = Sig();

    TestTrue(TEXT("a world change applies"), Fx.SetEnv(TEXT(R"({"world": {"weather": {"precipitation_rate_mm_per_h": 3}}})")));
    const uint32 AfterWorld = Sig();
    TestNotEqual(TEXT("a world override moves the signature"), AfterWorld, Authored);

    TestTrue(TEXT("a volume change applies"), Fx.SetEnv(TEXT(R"({"volumes": {"WX_BakeCell": {"weather": {"air_temperature_c": -2}}}})")));
    TestNotEqual(TEXT("a volume override moves it again"), Sig(), AfterWorld);

    Subsys->ClearEnvOverride(Vol, EThermalEnvOverrideField::AirTemperature_C);
    Subsys->ClearEnvOverride(nullptr, EThermalEnvOverrideField::PrecipitationRate_mm_per_h);
    TestEqual(TEXT("cleared, the authored signature is back"), Sig(), Authored);

    // An override whose value equals any sentinel the signature might use still moves it: an unset
    // field is told apart by its own bit, not by a value. -11 and -7 were sentinels once.
    for (const float Value : { -11.0f, -7.0f, -1.0f, 0.0f })
    {
        TestTrue(TEXT("a world change applies"), Fx.SetEnv(FString::Printf(
            TEXT(R"({"world": {"weather": {"air_temperature_c": %.1f}}})"), Value)));
        TestNotEqual(*FString::Printf(TEXT("a world air override of %.1f moves the signature"), Value), Sig(), Authored);
        Subsys->ClearEnvOverride(nullptr, EThermalEnvOverrideField::AirTemperature_C);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 10. One set of defaults: no profile resolves as a default-constructed one (ADR-0048 decision 12).
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalDefaultsNoProfileEqualsDefaultProfileTest,
    "RealisticSensors.Thermal.Defaults.NoProfileEqualsDefaultProfile", TestFlags)

bool FRSThermalDefaultsNoProfileEqualsDefaultProfileTest::RunTest(const FString& Parameters)
{
    // The no-profile resolves log [NoClimate]; that is the point of another test.
    AddExpectedError(NoClimatePattern, EAutomationExpectedErrorFlags::Contains, 0);
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }

    const UScriptStruct* Struct = FThermalEnvironment::StaticStruct();
    for (const float Hour : { 5.0f, 15.0f })
    {
        Fx.Subsys->DefaultClimateProfile = nullptr;
        const FThermalEnvironment NoProfile = Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, Hour);
        Fx.Subsys->DefaultClimateProfile = Fx.Profile();
        const FThermalEnvironment WithProfile = Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, Hour);

        // Every reflected field, so a field added later is compared without editing this test.
        int32 Compared = 0;
        for (TFieldIterator<FProperty> It(Struct); It; ++It)
        {
            ++Compared;
            const FProperty* Prop = *It;
            if (!Prop->Identical_InContainer(&NoProfile, &WithProfile))
            {
                FString A, B;
                Prop->ExportText_InContainer(0, A, &NoProfile, nullptr, nullptr, PPF_None);
                Prop->ExportText_InContainer(0, B, &WithProfile, nullptr, nullptr, PPF_None);
                AddError(FString::Printf(TEXT("hour %.0f: %s is %s with no profile, %s with a default profile"),
                                         Hour, *Prop->GetName(), *A, *B));
            }
        }
        TestTrue(*FString::Printf(TEXT("hour %.0f: the struct's fields were compared"), Hour), Compared > 0);

        // Not the struct's own member defaults, which differ from a profile's (ADR-0048 Context, "Two
        // sets of defaults"): without this, two paths that both ignored the profile would pass above.
        TestEqual(*FString::Printf(TEXT("hour %.0f: no profile has the default profile's sky openness"), Hour),
                  NoProfile.SkyOpenness, GetDefault<UThermalClimateProfile>()->SkyOpenness);
        TestNotEqual(*FString::Printf(TEXT("hour %.0f: ...not the struct's"), Hour),
                     NoProfile.SkyOpenness, FThermalEnvironment().SkyOpenness);
    }
    Fx.Subsys->DefaultClimateProfile = nullptr;
    TestNotEqual(TEXT("no profile: the air follows a daily cycle (5 h against 15 h)"),
                 Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, 5.0f).AirTemperature_C,
                 Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, 15.0f).AirTemperature_C);
    return true;
}

// ----------------------------------------------------------------------------
// 11. [NoClimate] fires once per world, across several resolves.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalDefaultsNoClimateWarnsOnceTest,
    "RealisticSensors.Thermal.Defaults.NoClimateWarnsOnce", TestFlags)

bool FRSThermalDefaultsNoClimateWarnsOnceTest::RunTest(const FString& Parameters)
{
    // EXACTLY once: the latch is half of what is under test.
    AddExpectedError(NoClimatePattern, EAutomationExpectedErrorFlags::Contains, 1);
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    TestNull(TEXT("PRECONDITION: the world has no DefaultClimateProfile"), Fx.Subsys->DefaultClimateProfile.Get());

    // A bounded volume with a profile covers only its region: the world still has no climate.
    AWeatherEnvironmentVolume* Bounded = Fx.Spawn(/*bUnbound=*/false);
    if (!Bounded) { AddError(TEXT("could not spawn a weather volume")); return false; }
    Bounded->ClimateProfile = Fx.Profile();

    Fx.At();
    Fx.At(FVector(5000.0, 0.0, 0.0));
    Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, 3.0f);
    Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, 21.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 12. [NoClimate] is silent when something authors the climate.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalDefaultsNoClimateSilentWithProfileTest,
    "RealisticSensors.Thermal.Defaults.NoClimateSilentWithProfile", TestFlags)

bool FRSThermalDefaultsNoClimateSilentWithProfileTest::RunTest(const FString& Parameters)
{
    {
        FEnvWorld Fx;
        if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
        Fx.Subsys->DefaultClimateProfile = Fx.Profile();
        RealisticSensorsTests::FTextCapture Lines(NoClimateText);
        Fx.At();
        Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, 3.0f);
        TestEqual(TEXT("a DefaultClimateProfile: no [NoClimate]"), Lines.Num(), 0);
    }
    {
        FEnvWorld Fx;
        if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
        AWeatherEnvironmentVolume* Unbound = Fx.Spawn(/*bUnbound=*/true);
        if (!Unbound) { AddError(TEXT("could not spawn a weather volume")); return false; }
        Unbound->ClimateProfile = Fx.Profile();
        TestNull(TEXT("PRECONDITION: the world has no DefaultClimateProfile"), Fx.Subsys->DefaultClimateProfile.Get());
        RealisticSensorsTests::FTextCapture Lines(NoClimateText);
        Fx.At();
        Fx.Subsys->GetEnvironmentAtHour(FVector::ZeroVector, 3.0f);
        TestEqual(TEXT("only an unbound volume with a profile: no [NoClimate]"), Lines.Num(), 0);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 13. With no profile, the world's mean override has a diurnal model to feed.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalDefaultsWorldMeanOverrideWithoutProfileTest,
    "RealisticSensors.Thermal.Defaults.WorldMeanOverrideWithoutProfile", TestFlags)

bool FRSThermalDefaultsWorldMeanOverrideWithoutProfileTest::RunTest(const FString& Parameters)
{
    AddExpectedError(NoClimatePattern, EAutomationExpectedErrorFlags::Contains, 0);
    FEnvWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    TestNull(TEXT("PRECONDITION: the world has no DefaultClimateProfile"), Fx.Subsys->DefaultClimateProfile.Get());

    const FThermalEnvironment Before = Fx.At();
    FThermalEnvOverrides Warmer;
    Warmer.AirTemperatureMean_C     = GetDefault<UThermalClimateProfile>()->AirTemperatureMean_C + 7.0f;
    TestTrue(TEXT("the world layer takes the override"), Fx.Subsys->MergeEnvOverrides(nullptr, Warmer));
    const FThermalEnvironment After = Fx.At();
    TestEqual(TEXT("the air moves by the difference in means"),
              After.AirTemperature_C, Before.AirTemperature_C + 7.0f, 1e-4f);
    TestEqual(TEXT("...and so does the reference air"),
              After.ClearSkyReferenceAir_C, Before.ClearSkyReferenceAir_C + 7.0f, 1e-4f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
