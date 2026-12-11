// ThermalEnvRecordingTests.cpp — RS ADR-0048 decision 11: the world's runtime environment state in every
// TrackedActors frame, as `properties.rs.environment` (environment-state step 8).
//
//   Thermal.EnvRecording.OnEveryFrame         the entry is on frames 0, 1, 2 of a world with no volume and no
//                                             profile (a still actor delta-compressed away after frame 0):
//                                             `rs` holds context and environment, "volumes": {}, the world's
//                                             authored and (empty) overrides; the file spells "environment":
//   Thermal.EnvRecording.NoSubsystemState     StateToJson with no subsystem writes what that world writes: the
//                                             world layer of a default-constructed profile, "volumes": {}
//   Thermal.EnvRecording.KeysSorted           every object of the entry, at every level, has its keys in
//                                             case-sensitive ordinal order (volumes registered out of order,
//                                             overrides in both groups)
//   Thermal.EnvRecording.ChangesAfterSet      a change read and applied (ReadChanges / ApplyChanges) between two
//                                             builds is in the next frame and not the one before; each frame's
//                                             entry equals get_environment {}'s reply at its build; clearing
//                                             it gives frame 0's entry back
//   Thermal.EnvRecording.SharedNameSaidOnce   a volume left out for a name another has is said in ONE Warning
//                                             per session, not at every frame; the kept one is written
//
// The frames are read from disk: a Manual session on the file sink, CaptureManual (which waits for the
// files), the session's TrackedActors/<frame>.json. Two JSON objects are compared as their condensed text,
// which holds their key order too.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.EnvRecording;Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestRpcHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalEnvironment.h"   // UThermalClimateProfile
#include "Control/ThermalEnvFormat.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    using namespace RsNameTestHelpers;
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The text of the recorder's shared-name Warning, and of no other line. */
    constexpr const TCHAR* LeftOutText = TEXT("is left out of TrackedActors' properties.rs.environment");

    /** A game level that has begun play, its recorder, RPC server and thermal subsystem. */
    struct FEnvLevel
    {
        FGameLevel Lv;
        USensorWorldSubsystem* WS = nullptr;
        USensorApiSubsystem* Api = nullptr;
        UThermalWorldSubsystem* Subsys = nullptr;

        FEnvLevel()
        {
            Lv.InitializeForPlay();
            Lv.BeginPlay();
            WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
            Api = Lv.World->GetSubsystem<USensorApiSubsystem>();
            Subsys = Lv.World->GetSubsystem<UThermalWorldSubsystem>();
            if (Api) { Api->ApiToken.Reset(); }
        }

        bool Ok() const { return WS && Api && Subsys; }

        /** A weather volume named Name (an RS_Name tag), with a default profile when bProfile; it registers
         *  at its BeginPlay and unregisters at the level's teardown. */
        AWeatherEnvironmentVolume* SpawnVolume(const TCHAR* Name, bool bProfile)
        {
            FActorSpawnParameters P;
            P.bDeferConstruction = true;
            AWeatherEnvironmentVolume* V = Lv.World->SpawnActor<AWeatherEnvironmentVolume>(
                AWeatherEnvironmentVolume::StaticClass(), FTransform::Identity, P);
            if (!V) { return nullptr; }
            V->bUnbound = true;
            V->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:%s"), Name)));
            if (bProfile) { V->ClimateProfile = NewObject<UThermalClimateProfile>(Lv.World); }
            V->FinishSpawning(FTransform::Identity);
            return V;
        }

        /** Read and apply one change in the format, as set_environment does; false when it is refused. */
        bool Apply(FAutomationTestBase& Test, const TCHAR* Json)
        {
            RS::Thermal::EnvFormat::FChanges Changes;
            RS::Thermal::EnvFormat::FProblem Problem;
            if (!RS::Thermal::EnvFormat::ReadChanges(*Subsys, ParseJson(Json), Changes, Problem))
            {
                Test.AddError(FString::Printf(TEXT("the change %s was refused: %s"), Json, *Problem.Message));
                return false;
            }
            RS::Thermal::EnvFormat::ApplyChanges(*Subsys, Changes);
            return true;
        }

        /** get_environment {}'s `result`, through the real /rpc route; null when it failed. */
        TSharedPtr<FJsonObject> GetEnvironment() const
        {
            const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api,
                TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "get_environment", "params": {}})"));
            const TSharedPtr<FJsonObject>* Result = nullptr;
            return (R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)) ? *Result : nullptr;
        }
    };

    /** One Manual capture whose files are on disk; the frame number in OutFrame. */
    bool CaptureFrame(FAutomationTestBase& Test, USensorWorldSubsystem* WS, int64& OutFrame)
    {
        TArray<FSensorCaptureReport> Report;
        bool bFlushed = false;
        double FlushMs = 0.0;
        FString Error;
        if (!WS->CaptureManual(OutFrame, Report, bFlushed, FlushMs, Error))
        {
            Test.AddError(FString::Printf(TEXT("CaptureManual failed: %s"), *Error));
            return false;
        }
        return Test.TestTrue(TEXT("the capture's files are on disk"), bFlushed);
    }

    /** The text of a session's TrackedActors frame on disk; "" when it is not there. */
    FString FrameText(const TCHAR* Session, int64 Frame)
    {
        FString Text;
        FFileHelper::LoadFileToString(Text, *(SessionDir(Session) / TEXT("TrackedActors") / FString::Printf(TEXT("%06lld.json"), Frame)));
        return Text;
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

    /** A frame's `properties.rs.environment`; null when any level of it is missing. */
    TSharedPtr<FJsonObject> EnvironmentOf(const TCHAR* Session, int64 Frame)
    {
        return At(ParseJson(FrameText(Session, Frame)), TEXT("properties.rs.environment"));
    }

    /** An object as condensed text, its members in the order they were read; "<none>" for null. */
    FString Text(const TSharedPtr<FJsonObject>& Obj)
    {
        if (!Obj.IsValid()) { return TEXT("<none>"); }
        FString Out;
        FJsonSerializer::Serialize(Obj.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out));
        return Out;
    }

    /** The keys of a JSON object, in the order its members were read. */
    FString KeysOf(const TSharedPtr<FJsonObject>& Object)
    {
        if (!Object.IsValid()) { return TEXT("<none>"); }
        TArray<FString> Keys;
        for (const auto& Pair : Object->Values) { Keys.Add(FString(*Pair.Key)); }   // UE 5.8: the keys are UE::FSharedString
        return FString::Join(Keys, TEXT(","));
    }

    /** Every object below Obj (Obj too) whose keys are not in case-sensitive ordinal order, as its path. */
    void UnsortedObjects(const TSharedPtr<FJsonObject>& Obj, const FString& Path, TArray<FString>& Out)
    {
        FString Prev;
        bool bFirst = true;
        for (const auto& Pair : Obj->Values)
        {
            const FString Key(*Pair.Key);
            if (!bFirst && FCString::Strcmp(*Prev, *Key) >= 0) { Out.AddUnique(Path); }
            Prev = Key;
            bFirst = false;
            const TSharedPtr<FJsonObject>* Child = nullptr;
            if (Pair.Value->TryGetObject(Child)) { UnsortedObjects(*Child, Path + TEXT(".") + Key, Out); }
        }
    }

    /** The number of objects at and below Obj. */
    int32 CountObjects(const TSharedPtr<FJsonObject>& Obj)
    {
        int32 N = 1;
        for (const auto& Pair : Obj->Values)
        {
            const TSharedPtr<FJsonObject>* Child = nullptr;
            if (Pair.Value->TryGetObject(Child)) { N += CountObjects(*Child); }
        }
        return N;
    }
}

// ----------------------------------------------------------------------------
// 1. On every frame, a world with no volume and no profile included.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRecordingEveryFrameTest,
    "RealisticSensors.Thermal.EnvRecording.OnEveryFrame", TestFlags)

bool FRSThermalEnvRecordingEveryFrameTest::RunTest(const FString& Parameters)
{
    FEnvLevel L;
    if (!L.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    TestTrue(TEXT("precondition: no volume is registered"), L.Subsys->GetRegisteredEnvironmentVolumes().IsEmpty());
    TestNull(TEXT("precondition: no climate profile is set"), L.Subsys->DefaultClimateProfile.Get());
    const TCHAR* Session = TEXT("EnvRecording_EveryFrame");
    // A tracked actor that never moves: after frame 0 its record is delta-compressed away, the properties not.
    SpawnActor(L.Lv.World, TEXT("Env_Still"), nullptr, { TEXT("RS_Track") });
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    for (int32 i = 0; i < 3; ++i)
    {
        int64 Frame = -1;
        if (!CaptureFrame(*this, L.WS, Frame)) { break; }
        const TSharedPtr<FJsonObject> Root = ParseJson(FrameText(Session, Frame));
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!TestTrue(FString::Printf(TEXT("frame %lld is on disk"), Frame), Root.IsValid() && Root->TryGetArrayField(TEXT("actors"), Actors)))
        {
            break;
        }
        TestEqual(FString::Printf(TEXT("frame %lld: the still actor is written only in frame 0"), Frame), Actors->Num(), Frame == 0 ? 1 : 0);
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: rs holds context and environment"), Frame),
            KeysOf(At(Root, TEXT("properties.rs"))), FString(TEXT("context,environment")));
        const TSharedPtr<FJsonObject> Env = At(Root, TEXT("properties.rs.environment"));
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: the entry holds volumes and world"), Frame), KeysOf(Env), FString(TEXT("volumes,world")));
        const TSharedPtr<FJsonObject> Volumes = At(Env, TEXT("volumes"));
        TestTrue(FString::Printf(TEXT("frame %lld: \"volumes\": {}"), Frame), Volumes.IsValid() && Volumes->Values.IsEmpty());
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: the world layer holds authored and overrides"), Frame),
            KeysOf(At(Env, TEXT("world"))), FString(TEXT("authored,overrides")));
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: the world's authored holds both groups"), Frame),
            KeysOf(At(Env, TEXT("world.authored"))), FString(TEXT("climate,weather")));
        const TSharedPtr<FJsonObject> Overrides = At(Env, TEXT("world.overrides"));
        TestTrue(FString::Printf(TEXT("frame %lld: no override is set: \"overrides\": {}"), Frame), Overrides.IsValid() && Overrides->Values.IsEmpty());
        // NOTE: the spelling Python readers look up, matched WITH case in the file's text: the JSON reader
        // looks keys up ignoring case, so it cannot pin it.
        TestTrue(FString::Printf(TEXT("frame %lld: the file spells the key \"environment\":"), Frame),
            FrameText(Session, Frame).Contains(TEXT("\"environment\":"), ESearchCase::CaseSensitive));
    }
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

// ----------------------------------------------------------------------------
// 2. No subsystem: the state of a world with nothing in it.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRecordingNoSubsystemTest,
    "RealisticSensors.Thermal.EnvRecording.NoSubsystemState", TestFlags)

bool FRSThermalEnvRecordingNoSubsystemTest::RunTest(const FString& Parameters)
{
    FEnvLevel L;
    if (!L.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    TArray<const AWeatherEnvironmentVolume*> LeftOut;
    const TSharedPtr<FJsonObject> None = RS::Thermal::EnvFormat::StateToJson(nullptr, LeftOut);
    TestTrue(TEXT("no subsystem: nothing left out"), LeftOut.IsEmpty());
    const TSharedPtr<FJsonObject> Volumes = At(None, TEXT("volumes"));
    TestTrue(TEXT("no subsystem: \"volumes\": {}"), Volumes.IsValid() && Volumes->Values.IsEmpty());
    double Mean = 0.0;
    const TSharedPtr<FJsonObject> Climate = At(None, TEXT("world.authored.climate"));
    TestTrue(TEXT("no subsystem: the world's authored mean air is a default-constructed profile's"),
        Climate.IsValid() && Climate->TryGetNumberField(TEXT("air_temperature_mean_c"), Mean)
        && FMath::IsNearlyEqual(Mean, static_cast<double>(GetDefault<UThermalClimateProfile>()->AirTemperatureMean_C), 1e-6));

    const TCHAR* Session = TEXT("EnvRecording_NoSubsystem");
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    int64 Frame = -1;
    if (CaptureFrame(*this, L.WS, Frame))
    {
        TestEqualSensitive(TEXT("it is what a world with no profile and no volume writes"), Text(None), Text(EnvironmentOf(Session, Frame)));
    }
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

// ----------------------------------------------------------------------------
// 3. Keys sorted at every level.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRecordingKeysSortedTest,
    "RealisticSensors.Thermal.EnvRecording.KeysSorted", TestFlags)

bool FRSThermalEnvRecordingKeysSortedTest::RunTest(const FString& Parameters)
{
    FEnvLevel L;
    if (!L.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    L.Subsys->DefaultClimateProfile = NewObject<UThermalClimateProfile>(L.Lv.World);
    // Registered out of order. Ordinal: 'W' < 'w', then 'a' < 'b'.
    for (const TCHAR* Name : { TEXT("wx_b"), TEXT("WX_C"), TEXT("wx_a") })
    {
        if (!L.SpawnVolume(Name, /*bProfile=*/true)) { AddError(TEXT("could not spawn a volume")); return false; }
    }
    // Overrides in both groups of the world and of one volume, each set in table order.
    if (!L.Apply(*this, TEXT(R"({"world": {"climate": {"air_temperature_mean_c": 9, "solar_bulk_gain_c": 20, "clear_sky_model": "fixed"},)"
                             R"( "weather": {"air_temperature_c": 4, "humidity_pct": 70, "wind_velocity_m_per_s": [1, 2, 0]}},)"
                             R"( "volumes": {"wx_a": {"climate": {"convection_coefficient_w_per_m2k": 6, "air_temperature_range_c": 8},)"
                             R"( "weather": {"precipitation_rate_mm_per_h": 2, "cloud_cover_frac": 0.5}}}})")))
    {
        return false;
    }

    const TCHAR* Session = TEXT("EnvRecording_Sorted");
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    int64 Frame = -1;
    if (CaptureFrame(*this, L.WS, Frame))
    {
        const TSharedPtr<FJsonObject> Env = EnvironmentOf(Session, Frame);
        if (TestTrue(TEXT("the frame holds the entry"), Env.IsValid()))
        {
            TestEqualSensitive(TEXT("the volumes in sorted order"), KeysOf(At(Env, TEXT("volumes"))), FString(TEXT("WX_C,wx_a,wx_b")));
            TestEqualSensitive(TEXT("the world's set overrides in sorted order"), KeysOf(At(Env, TEXT("world.overrides.weather"))),
                FString(TEXT("air_temperature_c,humidity_pct,wind_velocity_m_per_s")));
            TestEqualSensitive(TEXT("a volume's set climate overrides in sorted order"), KeysOf(At(Env, TEXT("volumes.wx_a.overrides.climate"))),
                FString(TEXT("air_temperature_range_c,convection_coefficient_w_per_m2k")));
            TArray<FString> Unsorted;
            UnsortedObjects(Env, TEXT("environment"), Unsorted);
            TestEqualSensitive(FString::Printf(TEXT("every one of the entry's %d objects has its keys sorted"), CountObjects(Env)),
                FString::Join(Unsorted, TEXT(" ")), FString());
        }
    }
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

// ----------------------------------------------------------------------------
// 4. A change lands on the frame after it, and every entry equals get_environment {}.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRecordingChangesAfterSetTest,
    "RealisticSensors.Thermal.EnvRecording.ChangesAfterSet", TestFlags)

bool FRSThermalEnvRecordingChangesAfterSetTest::RunTest(const FString& Parameters)
{
    FEnvLevel L;
    if (!L.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    L.Subsys->DefaultClimateProfile = NewObject<UThermalClimateProfile>(L.Lv.World);
    if (!L.SpawnVolume(TEXT("WX_Cell"), /*bProfile=*/true)) { AddError(TEXT("could not spawn the volume")); return false; }

    const TCHAR* Session = TEXT("EnvRecording_Changes");
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    int64 Frame0 = -1, Frame1 = -1, Frame2 = -1;
    if (!CaptureFrame(*this, L.WS, Frame0)) { return false; }
    const FString Reply0 = Text(L.GetEnvironment());
    // Applied after build 0: not in frame 0, in frame 1.
    if (!L.Apply(*this, TEXT(R"({"world": {"weather": {"humidity_pct": 81}}, "volumes": {"WX_Cell": {"climate": {"convection_coefficient_w_per_m2k": 7}}}})")))
    {
        return false;
    }
    if (!CaptureFrame(*this, L.WS, Frame1)) { return false; }
    const FString Reply1 = Text(L.GetEnvironment());
    // Cleared after build 1: frame 2 is frame 0's state again.
    if (!L.Apply(*this, TEXT(R"({"world": null, "volumes": null})"))) { return false; }
    if (!CaptureFrame(*this, L.WS, Frame2)) { return false; }
    const FString Reply2 = Text(L.GetEnvironment());
    TestTrue(TEXT("three consecutive frames"), Frame0 == 0 && Frame1 == 1 && Frame2 == 2);

    const TSharedPtr<FJsonObject> Env0 = EnvironmentOf(Session, Frame0);
    const TSharedPtr<FJsonObject> Env1 = EnvironmentOf(Session, Frame1);
    const TSharedPtr<FJsonObject> Env2 = EnvironmentOf(Session, Frame2);
    TestEqualSensitive(TEXT("frame 0's entry equals get_environment {} at its build"), Text(Env0), Reply0);
    TestEqualSensitive(TEXT("frame 1's entry equals get_environment {} at its build"), Text(Env1), Reply1);
    TestEqualSensitive(TEXT("frame 2's entry equals get_environment {} at its build"), Text(Env2), Reply2);
    TestNotEqual(TEXT("frame 1's entry differs from frame 0's"), Text(Env1), Text(Env0));
    TestEqualSensitive(TEXT("frame 0, built before the change: no world override"), Text(At(Env0, TEXT("world.overrides"))), FString(TEXT("{}")));
    TestEqualSensitive(TEXT("frame 1, built after it: the world's humidity"), Text(At(Env1, TEXT("world.overrides"))),
        FString(TEXT(R"({"weather":{"humidity_pct":81}})")));
    TestEqualSensitive(TEXT("frame 1: the volume's convection"), Text(At(Env1, TEXT("volumes.WX_Cell.overrides"))),
        FString(TEXT(R"({"climate":{"convection_coefficient_w_per_m2k":7}})")));
    TestEqualSensitive(TEXT("frame 1: the authored values did not move"), Text(At(Env1, TEXT("world.authored"))), Text(At(Env0, TEXT("world.authored"))));
    TestEqualSensitive(TEXT("frame 2, built after the clear: frame 0's entry"), Text(Env2), Text(Env0));
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

// ----------------------------------------------------------------------------
// 5. A shared name is said once per session.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalEnvRecordingSharedNameTest,
    "RealisticSensors.Thermal.EnvRecording.SharedNameSaidOnce", TestFlags)

bool FRSThermalEnvRecordingSharedNameTest::RunTest(const FString& Parameters)
{
    FEnvLevel L;
    if (!L.Ok()) { AddError(TEXT("fixture: world / subsystems missing")); return false; }
    // Equal ignoring case: FJsonObject's keys cannot hold both. The first registered is kept.
    AWeatherEnvironmentVolume* Kept = L.SpawnVolume(TEXT("WX_Twin"), /*bProfile=*/true);
    AWeatherEnvironmentVolume* Other = L.SpawnVolume(TEXT("wx_twin"), /*bProfile=*/false);
    if (!Kept || !Other) { AddError(TEXT("could not spawn the volumes")); return false; }
    AddExpectedMessagePlain(LeftOutText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

    const TCHAR* Session = TEXT("EnvRecording_SharedName");
    if (!TestTrue(TEXT("the session started"), StartManual(L.WS, Session))) { return false; }
    for (int32 i = 0; i < 3; ++i)
    {
        int64 Frame = -1;
        if (!CaptureFrame(*this, L.WS, Frame)) { break; }
        TestEqualSensitive(FString::Printf(TEXT("frame %lld: the first registered is written, under its name"), Frame),
            KeysOf(At(EnvironmentOf(Session, Frame), TEXT("volumes"))), FString(TEXT("WX_Twin")));
    }
    L.WS->StopRecording();
    DeleteSession(Session);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
