// ThermalEnvRunFileTests.cpp — the run file `-RSEnvironment=<path>` (RS ADR-0048 decision 8; environment-state
// step 7): reading it, and applying it to a world through the same ReadChanges and ApplyChanges as
// set_environment. The process half (the switch read at module startup, the apply at each world's
// begin-play, the Error and the forced exit or the end of a PIE session) is held by the testbed's headless
// runs, not here: a test cannot set the process's command line, and its quit would end the test run.
//
//   Thermal.EnvRunFile.MissingFileRefused         a path to no file, and an empty one, are refused, naming
//                                                 the full path
//   Thermal.EnvRunFile.BadJsonRefused             broken JSON, an empty file and JSON that is not an object
//                                                 are refused, naming the path
//   Thermal.EnvRunFile.UnknownVolumeAppliesNothing  a volume name no registered volume has refuses the
//                                                 file, and its valid world and volume fields are not applied
//   Thermal.EnvRunFile.RefusesWhatTheRpcRefuses   an unknown key, a field of the other group, a value out of
//                                                 range or of the wrong type, in the world layer as in a
//                                                 volume's, an unknown top-level key and a climate value on a
//                                                 volume with no profile: each refused, nothing applied
//                                                 (the file has no schema check before ReadChanges)
//   Thermal.EnvRunFile.GoodFileLands              a file named by a path relative to the project directory
//                                                 sets the world's overrides and a named volume's, and the
//                                                 environment inside the volume has them
//   Thermal.EnvRunFile.EditorWorldUntouched       an editor world is not touched, nor its volumes looked up
//   Thermal.EnvRunFile.PieWorldApplied            a PIE world IS applied to, and a refusal there ends the PIE
//                                                 session while a game world's quits the process (RefusalFor)
//   Thermal.EnvRunFile.FindsSwitchAtTokenStart    the switch is found only at a token's start (any case, `-`
//                                                 or `/`, a quoted token or value); an empty value is found
//                                                 empty (and Read refuses it), not as the next switch
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.EnvRunFile;Quit"

#include "Misc/AutomationTest.h"
#include "../TestJudgesOwnLogLines.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalEnvRunFile.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Where these tests write their run files, relative to the project directory (a run file's base). */
    const TCHAR* const RelDir = TEXT("Saved/RealisticSensorsTests/EnvRunFile");

    /** Run files written for one test, deleted when it ends. */
    struct FRunFiles
    {
        TArray<FString> Written;

        /** Write Text to <RelDir>/<Name>.
         *  @return The path relative to the project directory, as a command line would give it. */
        FString Write(const TCHAR* Name, const FString& Text)
        {
            const FString Rel = FString(RelDir) / Name;
            const FString Full = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), Rel));
            FFileHelper::SaveStringToFile(Text, *Full);
            Written.Add(Full);
            return Rel;
        }

        ~FRunFiles()
        {
            for (const FString& F : Written) { IFileManager::Get().Delete(*F, /*RequireExists=*/false, /*EvenReadOnly=*/true); }
        }
    };

    /** A game world with its thermal subsystem at noon over a bedrock profile, and the volumes it
     *  registered, which it unregisters at teardown. */
    struct FRunFileWorld : RealisticSensorsTests::FControllerFixture
    {
        UThermalWorldSubsystem* Subsys = nullptr;
        TArray<AWeatherEnvironmentVolume*> Registered;

        FRunFileWorld()
        {
            Subsys = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
            if (Subsys)
            {
                Subsys->SetTimeOfDayHours(12.0f);
                Subsys->DefaultClimateProfile = NewObject<UThermalClimateProfile>(World);
            }
        }

        ~FRunFileWorld()
        {
            if (Subsys) { for (AWeatherEnvironmentVolume* V : Registered) { Subsys->UnregisterEnvironmentVolume(V); } }
        }

        /** A registered unbound volume tagged RS_Name:<Name>; bProfile gives it a default profile. */
        AWeatherEnvironmentVolume* Spawn(const TCHAR* Name, bool bProfile)
        {
            AWeatherEnvironmentVolume* V = World->SpawnActor<AWeatherEnvironmentVolume>();
            if (!V) { return nullptr; }
            V->bUnbound = true;
            V->Tags.Add(FName(FString::Printf(TEXT("RS_Name:%s"), Name)));
            if (bProfile) { V->ClimateProfile = NewObject<UThermalClimateProfile>(World); }
            Subsys->RegisterEnvironmentVolume(V);
            Registered.Add(V);
            return V;
        }

        /** Nothing is set on the world or on V. */
        bool Untouched(const AWeatherEnvironmentVolume* V) const
        {
            return Subsys->GetWorldEnvOverrides().IsEmpty() && !Subsys->FindVolumeEnvOverrides(V);
        }
    };

    /** A transient EDITOR world (as RsSunDriverTests' fixture: no InitializeActorsForPlay). */
    struct FEditorWorld
    {
        UWorld* World = nullptr;
        FWorldContext* WorldContext = nullptr;

        FEditorWorld()
        {
            WorldContext = &GEngine->CreateNewWorldContext(EWorldType::Editor);
            World = UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld*/ false);
            WorldContext->SetCurrentWorld(World);
        }

        ~FEditorWorld()
        {
            if (World)
            {
                World->BeginTearingDown();
                World->DestroyWorld(false);
            }
            if (WorldContext) { GEngine->DestroyWorldContext(World); }
            RealisticSensorsTests::FreeDestroyedTestWorlds();
        }
    };

    /** A transient PIE-type world, as FControllerFixture's game world (InitializeActorsForPlay), with its
     *  thermal subsystem over a bedrock profile. No PIE session runs: the gate under test reads the type. */
    struct FPieWorld
    {
        UWorld* World = nullptr;
        FWorldContext* WorldContext = nullptr;
        UThermalWorldSubsystem* Subsys = nullptr;
        AWeatherEnvironmentVolume* Volume = nullptr;

        FPieWorld()
        {
            WorldContext = &GEngine->CreateNewWorldContext(EWorldType::PIE);
            World = UWorld::CreateWorld(EWorldType::PIE, /*bInformEngineOfWorld*/ false);
            WorldContext->SetCurrentWorld(World);
            World->InitializeActorsForPlay(FURL(), /*bResetTime*/ true);
            Subsys = World->GetSubsystem<UThermalWorldSubsystem>();
            if (Subsys) { Subsys->DefaultClimateProfile = NewObject<UThermalClimateProfile>(World); }
        }

        ~FPieWorld()
        {
            if (Subsys && Volume) { Subsys->UnregisterEnvironmentVolume(Volume); }
            if (World)
            {
                World->BeginTearingDown();
                World->DestroyWorld(false);
            }
            if (WorldContext) { GEngine->DestroyWorldContext(World); }
            RealisticSensorsTests::FreeDestroyedTestWorlds();
        }
    };
}

// ----------------------------------------------------------------------------
// 1. A missing file is refused, naming the path.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFileMissingTest,
    "RealisticSensors.Thermal.EnvRunFile.MissingFileRefused", TestFlags)

bool FRSThermalEnvRunFileMissingTest::RunTest(const FString& Parameters)
{
    const FString Rel = FString(RelDir) / TEXT("no_such_run_file.json");
    const FString Full = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), Rel));
    IFileManager::Get().Delete(*Full, /*RequireExists=*/false, /*EvenReadOnly=*/true);

    RS::Thermal::EnvRunFile::FRunFile File;
    FString Problem;
    TestFalse(TEXT("a path to no file is refused"), RS::Thermal::EnvRunFile::Read(Rel, File, Problem));
    TestTrue(FString::Printf(TEXT("...naming the full path '%s' (%s)"), *Full, *Problem), Problem.Contains(Full));
    TestTrue(TEXT("...and saying it does not exist"), Problem.Contains(TEXT("does not exist")));
    TestFalse(TEXT("...with no document"), File.Doc.IsValid());

    Problem.Reset();
    TestFalse(TEXT("an empty path is refused"), RS::Thermal::EnvRunFile::Read(FString(), File, Problem));
    TestTrue(FString::Printf(TEXT("...saying it names no file (%s)"), *Problem), Problem.Contains(TEXT("names no file")));
    return true;
}

// ----------------------------------------------------------------------------
// 2. Bad JSON is refused, naming the path.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFileBadJsonTest,
    "RealisticSensors.Thermal.EnvRunFile.BadJsonRefused", TestFlags)

bool FRSThermalEnvRunFileBadJsonTest::RunTest(const FString& Parameters)
{
    FRunFiles Files;
    struct FCase { const TCHAR* Name; const TCHAR* Text; const TCHAR* Says; };
    const FCase Cases[] = {
        { TEXT("broken.json"),    TEXT(R"({"world": {"weather": {"humidity_pct": 50})"), TEXT("is not JSON") },
        { TEXT("empty.json"),     TEXT(""),                                               TEXT("is not JSON") },
        { TEXT("array.json"),     TEXT(R"([{"world": {}}])"),                             TEXT("not an object") },
        // NOTE: UE's JSON reader takes only an object or an array at the root, so a bare number is not JSON to it.
        { TEXT("number.json"),    TEXT("5"),                                              TEXT("is not JSON") },
    };
    for (const FCase& C : Cases)
    {
        const FString Rel = Files.Write(C.Name, C.Text);
        RS::Thermal::EnvRunFile::FRunFile File;
        FString Problem;
        TestFalse(FString::Printf(TEXT("%s is refused"), C.Name), RS::Thermal::EnvRunFile::Read(Rel, File, Problem));
        TestTrue(FString::Printf(TEXT("%s: ...naming its path (%s)"), C.Name, *Problem), Problem.Contains(File.Path) && !File.Path.IsEmpty());
        TestTrue(FString::Printf(TEXT("%s: ...saying '%s'"), C.Name, C.Says), Problem.Contains(C.Says));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 3. An unknown volume name refuses the file, and nothing in it is applied.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFileUnknownVolumeTest,
    "RealisticSensors.Thermal.EnvRunFile.UnknownVolumeAppliesNothing", TestFlags)

bool FRSThermalEnvRunFileUnknownVolumeTest::RunTest(const FString& Parameters)
{
    FRunFileWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    AWeatherEnvironmentVolume* A = Fx.Spawn(TEXT("WX_Run"), /*bProfile=*/true);
    if (!A) { AddError(TEXT("could not spawn the volume")); return false; }

    FRunFiles Files;
    const FString Rel = Files.Write(TEXT("unknown_volume.json"), TEXT(
        R"({"world": {"weather": {"humidity_pct": 81}}, "volumes": {"WX_Run": {"weather": {"humidity_pct": 71}}, "WX_Nope": {"weather": {"humidity_pct": 61}}}})"));
    RS::Thermal::EnvRunFile::FRunFile File;
    FString Problem;
    if (!RS::Thermal::EnvRunFile::Read(Rel, File, Problem)) { AddError(FString::Printf(TEXT("read: %s"), *Problem)); return false; }

    bool bApplied = true;
    TestFalse(TEXT("the file is refused"), RS::Thermal::EnvRunFile::Apply(File, *Fx.Subsys, bApplied, Problem));
    TestFalse(TEXT("...and not applied"), bApplied);
    TestTrue(FString::Printf(TEXT("...the problem names the volume and its path (%s)"), *Problem),
             Problem.Contains(TEXT("volumes.WX_Nope")) && Problem.Contains(TEXT("no registered weather volume")));
    TestTrue(TEXT("the valid world field and the valid volume field were not applied"), Fx.Untouched(A));
    return true;
}

// ----------------------------------------------------------------------------
// 4. Everything the RPC refuses, the file refuses: in every layer, with no schema check before it.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFileRefusesTest,
    "RealisticSensors.Thermal.EnvRunFile.RefusesWhatTheRpcRefuses", TestFlags)

bool FRSThermalEnvRunFileRefusesTest::RunTest(const FString& Parameters)
{
    FRunFileWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    AWeatherEnvironmentVolume* A    = Fx.Spawn(TEXT("WX_Run"), /*bProfile=*/true);
    AWeatherEnvironmentVolume* Bare = Fx.Spawn(TEXT("WX_Bare"), /*bProfile=*/false);
    if (!A || !Bare) { AddError(TEXT("could not spawn the volumes")); return false; }

    struct FCase { const TCHAR* Text; const TCHAR* Path; };
    const FCase Cases[] = {
        // The world layer: over RPC the schema check catches these first (param_invalid, field 'world');
        // here ReadChanges must, with the value's full path. Each carries a valid volume field, not applied.
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": {"weather": {"humidty_pct": 1}}})"),
          TEXT("world.weather.humidty_pct") },
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": {"climate": {"humidity_pct": 1}}})"),
          TEXT("world.climate.humidity_pct") },
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": {"weather": {"humidity_pct": 101}}})"),
          TEXT("world.weather.humidity_pct") },
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": {"weather": {"humidity_pct": "wet"}}})"),
          TEXT("world.weather.humidity_pct") },
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": {"climate": {"clear_sky_model": "cloudy"}}})"),
          TEXT("world.climate.clear_sky_model") },
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": {"weather": {"wind_velocity_m_per_s": [1, 2]}}})"),
          TEXT("world.weather.wind_velocity_m_per_s") },
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": {"sky": {}}})"),
          TEXT("world.sky") },
        { TEXT(R"({"volumes": {"WX_Run": {"weather": {"humidity_pct": 21}}}, "world": 5})"),
          TEXT("world") },
        // A volume's layer, as over RPC; each carries a valid world field first, not applied.
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_Run": {"weather": {"humidty_pct": 1}}}})"),
          TEXT("volumes.WX_Run.weather.humidty_pct") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_Run": {"weather": {"cloud_cover_frac": 2}}}})"),
          TEXT("volumes.WX_Run.weather.cloud_cover_frac") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": {"WX_Bare": {"climate": {"solar_bulk_gain_c": 3}}}})"),
          TEXT("volumes.WX_Bare.climate.solar_bulk_gain_c") },
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "volumes": []})"),
          TEXT("volumes") },
        // The top level.
        { TEXT(R"({"world": {"weather": {"humidity_pct": 11}}, "clear": true})"),
          TEXT("clear") },
    };
    FRunFiles Files;
    int32 i = 0;
    for (const FCase& C : Cases)
    {
        const FString Rel = Files.Write(*FString::Printf(TEXT("refused_%02d.json"), i++), C.Text);
        RS::Thermal::EnvRunFile::FRunFile File;
        FString Problem;
        if (!RS::Thermal::EnvRunFile::Read(Rel, File, Problem)) { AddError(FString::Printf(TEXT("%s: read: %s"), C.Path, *Problem)); continue; }
        bool bApplied = true;
        TestFalse(FString::Printf(TEXT("%s: refused"), C.Path), RS::Thermal::EnvRunFile::Apply(File, *Fx.Subsys, bApplied, Problem));
        TestFalse(FString::Printf(TEXT("%s: not applied"), C.Path), bApplied);
        TestTrue(FString::Printf(TEXT("%s: the problem names the path (%s)"), C.Path, *Problem),
                 Problem.Contains(FString::Printf(TEXT("'%s'"), C.Path)));
        TestTrue(FString::Printf(TEXT("%s: the world and the volumes were not written"), C.Path),
                 Fx.Untouched(A) && !Fx.Subsys->FindVolumeEnvOverrides(Bare));
    }
    return true;
}

// ----------------------------------------------------------------------------
// 5. A good file, named relative to the project directory, lands on the world and a named volume.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFileGoodTest,
    "RealisticSensors.Thermal.EnvRunFile.GoodFileLands", TestFlags)

bool FRSThermalEnvRunFileGoodTest::RunTest(const FString& Parameters)
{
    FRunFileWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: world / subsystem missing")); return false; }
    AWeatherEnvironmentVolume* A = Fx.Spawn(TEXT("WX_Run"), /*bProfile=*/true);
    if (!A) { AddError(TEXT("could not spawn the volume")); return false; }

    FRunFiles Files;
    const FString Rel = Files.Write(TEXT("good.json"), TEXT(
        R"({"world": {"climate": {"air_temperature_mean_c": 7.5}, "weather": {"humidity_pct": 66}},)"
        R"( "volumes": {"wx_run": {"weather": {"humidity_pct": 44, "precipitation_rate_mm_per_h": 3, "wind_velocity_m_per_s": [1, -2, 0]}}}})"));
    RS::Thermal::EnvRunFile::FRunFile File;
    FString Problem;
    TestTrue(FString::Printf(TEXT("the file is read (%s)"), *Problem), RS::Thermal::EnvRunFile::Read(Rel, File, Problem));
    const FString Expected = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), Rel));
    TestEqual(TEXT("...from the project directory, not the working directory"), File.Path, Expected);
    TestEqual(TEXT("ResolvePath agrees"), RS::Thermal::EnvRunFile::ResolvePath(Rel), Expected);
    TestEqual(TEXT("an absolute path resolves to itself"), RS::Thermal::EnvRunFile::ResolvePath(Expected), Expected);
    if (!File.Doc.IsValid()) { return false; }

    bool bApplied = false;
    TestTrue(FString::Printf(TEXT("the file is accepted (%s)"), *Problem), RS::Thermal::EnvRunFile::Apply(File, *Fx.Subsys, bApplied, Problem));
    TestTrue(TEXT("...and applied"), bApplied);

    const FThermalEnvOverrides& W = Fx.Subsys->GetWorldEnvOverrides();
    TestTrue(TEXT("the world's mean override is 7.5"), W.AirTemperatureMean_C.IsSet() && W.AirTemperatureMean_C.GetValue() == 7.5f);
    TestTrue(TEXT("the world's humidity override is 66"), W.Humidity_pct.IsSet() && W.Humidity_pct.GetValue() == 66.0f);
    TestFalse(TEXT("...and nothing else on the world"), W.AirTemperature_C.IsSet() || W.PrecipitationRate_mm_per_h.IsSet());

    const FThermalEnvOverrides* V = Fx.Subsys->FindVolumeEnvOverrides(A);
    TestNotNull(TEXT("the volume named in another case has overrides"), V);
    if (!V) { return false; }
    TestTrue(TEXT("its humidity override is 44"), V->Humidity_pct.IsSet() && V->Humidity_pct.GetValue() == 44.0f);
    TestTrue(TEXT("its precipitation override is 3"), V->PrecipitationRate_mm_per_h.IsSet() && V->PrecipitationRate_mm_per_h.GetValue() == 3.0f);
    TestTrue(TEXT("its wind override is the world vector [1, -2, 0]"),
             V->WindVelocity_m_per_s.IsSet() && V->WindVelocity_m_per_s.GetValue().Equals(FVector(1.0, -2.0, 0.0)));

    const FThermalEnvironment Env = Fx.Subsys->GetEnvironmentAt(FVector::ZeroVector);
    TestEqual(TEXT("inside the unbound volume the humidity is the volume's 44"), Env.Humidity_pct, 44.0f);
    TestEqual(TEXT("...and the precipitation its 3 mm/h"), Env.PrecipitationIntensity, 3.0f);
    return true;
}

// ----------------------------------------------------------------------------
// 6. An editor world is not touched.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFileEditorWorldTest,
    "RealisticSensors.Thermal.EnvRunFile.EditorWorldUntouched", TestFlags)

bool FRSThermalEnvRunFileEditorWorldTest::RunTest(const FString& Parameters)
{
    FEditorWorld Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("fixture: editor world / thermal subsystem missing")); return false; }
    TestFalse(TEXT("PRECONDITION: the world is not a game world"), Fx.World->IsGameWorld());

    FRunFiles Files;
    // A world field, and a volume name nothing has: in a game world this file is refused (test 3); in the
    // editor's it is not even looked at.
    const FString Rel = Files.Write(TEXT("editor.json"), TEXT(
        R"({"world": {"weather": {"humidity_pct": 81}}, "volumes": {"WX_Nope": {"weather": {"humidity_pct": 61}}}})"));
    RS::Thermal::EnvRunFile::FRunFile File;
    FString Problem;
    if (!RS::Thermal::EnvRunFile::Read(Rel, File, Problem)) { AddError(FString::Printf(TEXT("read: %s"), *Problem)); return false; }

    bool bApplied = true;
    TestTrue(FString::Printf(TEXT("an editor world does not refuse it (%s)"), *Problem),
             RS::Thermal::EnvRunFile::Apply(File, *Subsys, bApplied, Problem));
    TestFalse(TEXT("...and is not applied to"), bApplied);
    TestTrue(TEXT("...its world layer holds nothing"), Subsys->GetWorldEnvOverrides().IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------
// 7. A PIE world IS applied to; a refusal there ends the PIE session, a game world's quits the process.
// ----------------------------------------------------------------------------
// NOTE: a second world of a play type is alive beside the editor's, so whatever another plugin logs when it
// is created is logged here too (FRSJudgesOwnLogLinesTest; testbed .soul/mind.md item 31).
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFilePieWorldTest, RealisticSensorsTests::FRSJudgesOwnLogLinesTest,
    "RealisticSensors.Thermal.EnvRunFile.PieWorldApplied", TestFlags)

bool FRSThermalEnvRunFilePieWorldTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    FPieWorld Fx;
    if (!Fx.Subsys) { AddError(TEXT("fixture: PIE world / thermal subsystem missing")); return false; }
    TestEqual(TEXT("PRECONDITION: the world is a PIE world"), static_cast<int32>(Fx.World->WorldType), static_cast<int32>(EWorldType::PIE));
    Fx.Volume = Fx.World->SpawnActor<AWeatherEnvironmentVolume>();
    if (!Fx.Volume) { AddError(TEXT("could not spawn the volume")); return false; }
    Fx.Volume->bUnbound = true;
    Fx.Volume->Tags.Add(FName(TEXT("RS_Name:WX_Pie")));
    Fx.Subsys->RegisterEnvironmentVolume(Fx.Volume);

    FRunFiles Files;
    const FString Rel = Files.Write(TEXT("pie.json"), TEXT(
        R"({"world": {"weather": {"humidity_pct": 62}}, "volumes": {"WX_Pie": {"weather": {"humidity_pct": 38}}}})"));
    RS::Thermal::EnvRunFile::FRunFile File;
    FString Problem;
    if (!RS::Thermal::EnvRunFile::Read(Rel, File, Problem)) { AddError(FString::Printf(TEXT("read: %s"), *Problem)); return false; }

    bool bApplied = false;
    TestTrue(FString::Printf(TEXT("a PIE world accepts the file (%s)"), *Problem),
             RS::Thermal::EnvRunFile::Apply(File, *Fx.Subsys, bApplied, Problem));
    TestTrue(TEXT("...and IS applied to"), bApplied);
    const FThermalEnvOverrides& W = Fx.Subsys->GetWorldEnvOverrides();
    TestTrue(TEXT("its world humidity override is 62"), W.Humidity_pct.IsSet() && W.Humidity_pct.GetValue() == 62.0f);
    const FThermalEnvOverrides* V = Fx.Subsys->FindVolumeEnvOverrides(Fx.Volume);
    TestTrue(TEXT("its volume's humidity override is 38"), V && V->Humidity_pct.IsSet() && V->Humidity_pct.GetValue() == 38.0f);

    TestTrue(TEXT("a refusal in a PIE world ends the PIE session, not the editor"),
             RS::Thermal::EnvRunFile::RefusalFor(*Fx.World) == RS::Thermal::EnvRunFile::ERefusal::EndPlaySession);
    RealisticSensorsTests::FControllerFixture Game;
    TestTrue(TEXT("a refusal in a game world quits the process"),
             Game.World && RS::Thermal::EnvRunFile::RefusalFor(*Game.World) == RS::Thermal::EnvRunFile::ERefusal::QuitProcess);
    return true;
}

// ----------------------------------------------------------------------------
// 8. The switch is found only at a token's start; an empty value is empty, not the next switch.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRunFileSwitchTest,
    "RealisticSensors.Thermal.EnvRunFile.FindsSwitchAtTokenStart", TestFlags)

bool FRSThermalEnvRunFileSwitchTest::RunTest(const FString& Parameters)
{
    struct FCase { const TCHAR* Line; bool bFound; const TCHAR* Value; };
    const FCase Cases[] = {
        { TEXT("Map -game -RSEnvironment=run.json -unattended"),        true,  TEXT("run.json") },
        { TEXT("-RSEnvironment=C:\\data\\run.json"),                      true,  TEXT("C:\\data\\run.json") },
        { TEXT("Map /RSEnvironment=run.json"),                          true,  TEXT("run.json") },
        { TEXT("Map -rsenvironment=run.json"),                          true,  TEXT("run.json") },
        { TEXT("Map -RSEnvironment=\"D:\\a b\\run.json\" -x"),          true,  TEXT("D:\\a b\\run.json") },
        { TEXT("Map \"-RSEnvironment=D:\\a b\\run.json\" -x"),          true,  TEXT("D:\\a b\\run.json") },
        { TEXT("Map -RSEnvironment=a,b(1).json"),                       true,  TEXT("a,b(1).json") },
        { TEXT("Map -RSEnvironment= -unattended"),                      true,  TEXT("") },
        { TEXT("Map -game -RSEnvironment="),                            true,  TEXT("") },
        { TEXT("Map -XRSEnvironment=run.json"),                         false, TEXT("") },
        { TEXT("Map -Foo=-RSEnvironment=run.json"),                     false, TEXT("") },
        { TEXT("Map RSEnvironment=run.json"),                           false, TEXT("") },
        { TEXT("Map -XRSEnvironment=no.json -RSEnvironment=yes.json"),  true,  TEXT("yes.json") },
        { TEXT("Map -game"),                                            false, TEXT("") },
    };
    for (const FCase& C : Cases)
    {
        FString Value = TEXT("<untouched>");
        const bool bFound = RS::Thermal::EnvRunFile::FindSwitch(C.Line, Value);
        TestEqual(FString::Printf(TEXT("[%s]: found"), C.Line), bFound, C.bFound);
        if (C.bFound) { TestEqual(FString::Printf(TEXT("[%s]: value"), C.Line), Value, FString(C.Value)); }
    }

    // An empty value goes to Read, which refuses it.
    RS::Thermal::EnvRunFile::FRunFile File;
    FString Problem;
    TestFalse(TEXT("an empty value is refused by Read"), RS::Thermal::EnvRunFile::Read(FString(), File, Problem));
    TestTrue(FString::Printf(TEXT("...as naming no file (%s)"), *Problem), Problem.Contains(TEXT("names no file")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
