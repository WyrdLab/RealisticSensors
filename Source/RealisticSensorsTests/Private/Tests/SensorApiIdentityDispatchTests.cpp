// SensorApiIdentityDispatchTests.cpp — two owner decisions,
// fenced through the REAL dispatch and handlers:
//
//   Strict params — every RPC method refuses a params key it does not declare: -32602 naming the method
//         and the key, handler NOT called. Declared keys (any case, as FJsonObject reads them),
//         absent / null / empty params still pass. (A stale caller's `volume_label` used to be
//         ignored, and the weather it set landed on the unbound volume.)
//   ListSensors — list_sensors(actor_id) refuses an actor that does not exist (-32001); an actor with no
//         sensor gets an empty list.
//   Identity — actor identity by the ADR-0024 name (RS_Name tag value, else FName), never the editor
//         label: find_sensor's host_name, the rs.Stage.ClearAll keep-list, SetSourceEnabledByName.
//         A TAGGED actor answers to its RS_Name only.
//   FindSensor.ByTypeName — find_sensor's class filter is `type_name` (the name attach_sensor and
//         list_sensors give that value), any case; the old key `sensor_type` is an unknown param
//         (testbed 2.1d D6: sensor_type is the sensor_config.json key for another value).
//   Dispatch.InvokeNoResultIsAnError — a handler with neither result nor error is -32603 no_result
//         through InvokeMethod as on the wire (testbed 2.1i).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -nop4 \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.Dispatch;Automation RunTests RealisticSensors.Api.FindSensor;Automation RunTests RealisticSensors.Api.FindActors;Automation RunTests RealisticSensors.Stage;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/StaticMeshActor.h"
#include "HttpResultCallback.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 InvalidParams = -32602;
    constexpr int32 ActorNotFound = -32001;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDispatchUnknownParamTest,
    "RealisticSensors.Api.Dispatch.UnknownParamRefused",
    TestFlags)
bool FRsApiDispatchUnknownParamTest::RunTest(const FString& Parameters)
{
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    int32 Calls = 0;
    auto Handler = [&Calls](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        ++Calls;
        return MakeShared<FJsonObject>();
    };
    Sub->RegisterMethod(TEXT("probe"), Handler);
    Sub->RegisterMethod(TEXT("noargs"), Handler);
    if (!TestTrue(TEXT("the probe schema loads"), RealisticSensorsTests::LoadTestSchema(Sub,
        TEXT(R"("probe": {"params": {"type": "object", "properties": {"alpha": {}, "beta": {}}, "additionalProperties": false}},)")
        TEXT(R"("noargs": {"params": {"type": "object", "properties": {}, "additionalProperties": false}})"))))
    {
        return false;
    }

    int32 Code = 0;
    FString Msg;

    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetNumberField(TEXT("alpha"), 1.0);
    TestTrue(FString::Printf(TEXT("a declared key passes (%d %s)"), Code, *Msg), Sub->InvokeMethod(TEXT("probe"), P, Code, Msg).IsValid());
    TestEqual(TEXT("...and the handler ran"), Calls, 1);

    P->SetStringField(TEXT("volume_label"), TEXT("X"));
    TestFalse(TEXT("an undeclared key is refused"), Sub->InvokeMethod(TEXT("probe"), P, Code, Msg).IsValid());
    TestEqual(TEXT("...with -32602"), Code, InvalidParams);
    TestTrue(FString::Printf(TEXT("...naming the method and the key (got: %s)"), *Msg),
             Msg.StartsWith(TEXT("probe: unknown parameter 'volume_label'")));
    TestEqual(TEXT("...and the handler did NOT run"), Calls, 1);

    TSharedPtr<FJsonObject> Upper = MakeShared<FJsonObject>();
    Upper->SetNumberField(TEXT("BETA"), 2.0);
    TestTrue(TEXT("a declared key in another case passes (FJsonObject reads it case-insensitively too)"),
             Sub->InvokeMethod(TEXT("probe"), Upper, Code, Msg).IsValid());

    TestTrue(TEXT("null params pass"), Sub->InvokeMethod(TEXT("probe"), nullptr, Code, Msg).IsValid());
    TestTrue(TEXT("empty params pass"), Sub->InvokeMethod(TEXT("probe"), MakeShared<FJsonObject>(), Code, Msg).IsValid());
    TestTrue(TEXT("a no-params method accepts empty params"), Sub->InvokeMethod(TEXT("noargs"), MakeShared<FJsonObject>(), Code, Msg).IsValid());

    TSharedPtr<FJsonObject> Two = MakeShared<FJsonObject>();
    Two->SetNumberField(TEXT("zeta"), 1.0);
    Two->SetNumberField(TEXT("eta"), 1.0);
    TestFalse(TEXT("a no-params method refuses any key"), Sub->InvokeMethod(TEXT("noargs"), Two, Code, Msg).IsValid());
    TestEqual(TEXT("...with -32602"), Code, InvalidParams);
    TestTrue(FString::Printf(TEXT("...naming every unknown key, sorted, and 'no params' (got: %s)"), *Msg),
             Msg == TEXT("noargs: unknown parameters 'eta', 'zeta' (accepts: no params)"));

    TestFalse(TEXT("an unknown method is still -32601"), Sub->InvokeMethod(TEXT("nosuch"), nullptr, Code, Msg).IsValid());
    TestEqual(TEXT("...-32601"), Code, -32601);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDispatchRealRegistryTest,
    "RealisticSensors.Api.Dispatch.RealRegistryRefusesUnknownParam",
    TestFlags)
bool FRsApiDispatchRealRegistryTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    int32 Code = 0;
    FString Msg;

    // The incident shape: a param was renamed (volume_label -> volume_name, then set_weather became
    // set_environment, RS ADR-0048), and a stale caller still sending an old key must hear about it
    // instead of having it ignored and its change land somewhere else.
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("volume_name"), TEXT("S11_Weather"));
    P->SetNumberField(TEXT("intensity"), 5.0);
    TestFalse(TEXT("set_environment(volume_name=...) is refused"), Api->InvokeMethod(TEXT("set_environment"), P, Code, Msg).IsValid());
    TestEqual(TEXT("...with -32602"), Code, InvalidParams);
    TestTrue(FString::Printf(TEXT("...naming method and keys (got: %s)"), *Msg),
             Msg.StartsWith(TEXT("set_environment: unknown parameters 'intensity', 'volume_name'")));

    TSharedPtr<FJsonObject> Status = MakeShared<FJsonObject>();
    TestTrue(TEXT("get_world_status({}) passes"), Api->InvokeMethod(TEXT("get_world_status"), Status, Code, Msg).IsValid());
    Status->SetBoolField(TEXT("verbose"), true);
    TestFalse(TEXT("get_world_status({verbose}) is refused — it takes no params"),
              Api->InvokeMethod(TEXT("get_world_status"), Status, Code, Msg).IsValid());
    TestEqual(TEXT("...with -32602"), Code, InvalidParams);

    TSharedPtr<FJsonObject> L = MakeShared<FJsonObject>();
    L->SetStringField(TEXT("actor_id"), TEXT("NoSuchActor"));
    Api->InvokeMethod(TEXT("list_sensors"), L, Code, Msg);
    // The handler's own refusal (an unknown actor), not the dispatch's -32602: the declared key got through.
    TestEqual(FString::Printf(TEXT("list_sensors(actor_id) — a declared key — reaches the handler (%s)"), *Msg), Code, ActorNotFound);

    TSharedPtr<FJsonObject> Old = MakeShared<FJsonObject>();
    Old->SetStringField(TEXT("host_label"), TEXT("Anything"));
    Old->SetStringField(TEXT("sensor_name"), TEXT("Cam"));
    TestFalse(TEXT("find_sensor(host_label=...) — the old label key — is refused"),
              Api->InvokeMethod(TEXT("find_sensor"), Old, Code, Msg).IsValid());
    TestEqual(TEXT("...with -32602"), Code, InvalidParams);
    return true;
}

// list_sensors(actor_id) names an actor: one that does not exist is -32001, never an empty list (which is
// what an actor that exists and carries no sensor gets). Testbed 2.1d T3c (owner, 2026-10-23).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiListSensorsUnknownActorTest,
    "RealisticSensors.Api.ListSensors.UnknownActorRefused",
    TestFlags)
bool FRsApiListSensorsUnknownActorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AStaticMeshActor* Bare = Fx.World->SpawnActor<AStaticMeshActor>();
    AStaticMeshActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Bare || !Host) { AddError(TEXT("could not spawn the actors")); return false; }
    const RealisticSensorsTests::FRpcReply Attached = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "attach_sensor", "params": {"actor_id": "%s", "type_name": "IMUSensor", "name": "Imu", "control_mode": "Manual", "ensure_controller": false}})"),
        *Host->GetName()));
    if (!TestEqual(FString::Printf(TEXT("the IMU attaches (%s)"), *Attached.ErrorMessage()), Attached.ErrorCode(), 0)) { return false; }

    auto List = [Api](const FString& ActorId)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "list_sensors", "params": {"actor_id": "%s"}})"), *ActorId));
    };
    auto Ids = [](const RealisticSensorsTests::FRpcReply& R) -> FString
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Sensors = nullptr;
        if (!R.Body.IsValid() || !R.Body->TryGetObjectField(TEXT("result"), Result) || !(*Result)->TryGetArrayField(TEXT("sensors"), Sensors))
        {
            return TEXT("<no list>");
        }
        return FString::JoinBy(*Sensors, TEXT(","), [](const TSharedPtr<FJsonValue>& V) { return V->AsObject()->GetStringField(TEXT("sensor_id")); });
    };

    const RealisticSensorsTests::FRpcReply Missing = List(TEXT("NoSuchActor"));
    TestEqual(FString::Printf(TEXT("an unknown actor_id is -32001 (%s)"), *Missing.ErrorMessage()), Missing.ErrorCode(), ActorNotFound);
    TestEqual(TEXT("...data.reason"), Missing.ErrorDataString(TEXT("reason")), FString(TEXT("actor_not_found")));
    TestEqual(TEXT("...data.field"), Missing.ErrorDataString(TEXT("field")), FString(TEXT("actor_id")));
    TestEqual(TEXT("an actor with no sensor: an empty list"), Ids(List(Bare->GetName())), FString());
    TestEqual(TEXT("the host: its one sensor"), Ids(List(Host->GetName())), Host->GetName() + TEXT("::Imu"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiFindSensorHostNameTest,
    "RealisticSensors.Api.FindSensor.HostByAdr0024Name",
    TestFlags)
bool FRsApiFindSensorHostNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }

    auto SpawnHostWithImu = [&](AStaticMeshActor*& OutHost) -> bool
    {
        OutHost = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
        if (!OutHost) { return false; }
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), OutHost->GetName());
        P->SetStringField(TEXT("type_name"), TEXT("IMUSensor"));
        P->SetStringField(TEXT("name"), TEXT("Imu"));
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        int32 Code = 0;
        FString Msg;
        return Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg).IsValid();
    };
    auto Find = [&](const FString& HostName, int32& Code, FString& Msg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("host_name"), HostName);
        P->SetStringField(TEXT("sensor_name"), TEXT("Imu"));
        Code = 0;
        Msg.Reset();
        return Api->InvokeMethod(TEXT("find_sensor"), P, Code, Msg);
    };

    AStaticMeshActor* Tagged = nullptr;
    AStaticMeshActor* Plain = nullptr;
    if (!SpawnHostWithImu(Tagged) || !SpawnHostWithImu(Plain)) { AddError(TEXT("could not set up the hosts")); return false; }
    Tagged->Tags.Add(FName(TEXT("RS_Name=S99_Host")));   // either separator reads (ADR-0024)

    int32 Code = 0;
    FString Msg;
    FString Id;
    TSharedPtr<FJsonObject> R = Find(TEXT(" s99_host "), Code, Msg);
    TestTrue(FString::Printf(TEXT("a tagged host is found by its RS_Name, trimmed, any case (%d %s)"), Code, *Msg),
             R.IsValid() && R->TryGetStringField(TEXT("sensor_id"), Id) && Id.StartsWith(Tagged->GetName() + TEXT("::")));

    Find(Tagged->GetName(), Code, Msg);
    TestEqual(TEXT("a TAGGED host does not answer to its FName (the rule yields one name)"), Code, ActorNotFound);

    R = Find(Plain->GetName(), Code, Msg);
    TestTrue(FString::Printf(TEXT("an untagged host is found by its FName (%d %s)"), Code, *Msg),
             R.IsValid() && R->TryGetStringField(TEXT("sensor_id"), Id) && Id.StartsWith(Plain->GetName() + TEXT("::")));

    AStaticMeshActor* Twin = nullptr;
    if (!SpawnHostWithImu(Twin)) { AddError(TEXT("could not set up the twin")); return false; }
    Twin->Tags.Add(FName(TEXT("RS_Name:S99_Host")));
    TestFalse(TEXT("two hosts sharing one RS_Name are refused, not picked arbitrarily"), Find(TEXT("S99_Host"), Code, Msg).IsValid());
    TestTrue(FString::Printf(TEXT("...with -32602 naming the ambiguity (got %d: %s)"), Code, *Msg),
             Code == InvalidParams && Msg.Contains(TEXT("ambiguous")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiFindSensorByTypeNameTest,
    "RealisticSensors.Api.FindSensor.ByTypeName",
    TestFlags)
bool FRsApiFindSensorByTypeNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }

    AStaticMeshActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    int32 Code = 0;
    FString Msg;
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), TEXT("IMUSensor"));
        P->SetStringField(TEXT("name"), TEXT("Imu"));
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        if (!TestTrue(TEXT("the IMU attaches"), Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg).IsValid())) { return false; }
    }
    // find_sensor on the host with one more key (or none): its reply, and Code / Msg.
    auto Find = [&](const TCHAR* Key, const TCHAR* Value)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("host_name"), Host->GetName());
        if (Key) { P->SetStringField(Key, Value); }
        Code = 0;
        Msg.Reset();
        return Api->InvokeMethod(TEXT("find_sensor"), P, Code, Msg);
    };

    FString Id, Type;
    TSharedPtr<FJsonObject> R = Find(TEXT("type_name"), TEXT("imusensor"));
    TestTrue(FString::Printf(TEXT("type_name 'imusensor' finds the IMU, any case (%d %s)"), Code, *Msg),
             R.IsValid() && R->TryGetStringField(TEXT("sensor_id"), Id) && Id == Host->GetName() + TEXT("::Imu"));
    TestTrue(TEXT("...and the reply's type_name is the class name"),
             R.IsValid() && R->TryGetStringField(TEXT("type_name"), Type) && Type == TEXT("IMUSensor"));

    Find(TEXT("type_name"), TEXT("ThermalSensor"));
    TestEqual(FString::Printf(TEXT("type_name of a class the host does not carry is -32002 (%s)"), *Msg), Code, -32002);

    TestFalse(TEXT("the old key sensor_type is refused"), Find(TEXT("sensor_type"), TEXT("IMUSensor")).IsValid());
    TestTrue(FString::Printf(TEXT("...as an unknown param, -32602 naming it (got %d: %s)"), Code, *Msg),
             Code == InvalidParams && Msg.Contains(TEXT("unknown parameter 'sensor_type'")));

    TestFalse(TEXT("neither sensor_name nor type_name is refused"), Find(nullptr, nullptr).IsValid());
    TestTrue(FString::Printf(TEXT("...with -32602 naming both keys (got %d: %s)"), Code, *Msg),
             Code == InvalidParams && Msg.Contains(TEXT("sensor_name or type_name")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsStageClearAllSkipByNameTest,
    "RealisticSensors.Stage.ClearAllSkipByAdr0024Name",
    TestFlags)
bool FRsStageClearAllSkipByNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    auto SpawnWithThermal = [&](const TCHAR* RsNameTag, bool bHeldSource) -> TPair<AActor*, TWeakObjectPtr<UThermalObjectComponent>>
    {
        AActor* A = Fx.World->SpawnActor<AActor>();
        check(A);
        if (RsNameTag) { A->Tags.Add(FName(RsNameTag)); }
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(A);
        C->Shape = EThermalSourceShape::Point;
        C->Mobility = EComponentMobility::Movable;
        C->bSkipDynamics = bHeldSource;
        A->AddInstanceComponent(C);
        C->RegisterComponent();
        return TPair<AActor*, TWeakObjectPtr<UThermalObjectComponent>>(A, TWeakObjectPtr<UThermalObjectComponent>(C));
    };

    // --- SetSourceEnabledByName: ADR-0024 name, never the FName of a tagged actor -------------
    auto Src = SpawnWithThermal(TEXT("RS_Name:S99_Src"), /*bHeldSource*/ true);
    TestEqual(TEXT("SetSourceEnabled by the RS_Name (trimmed, any case) hits the source"),
              Subsys->SetSourceEnabledByName(TEXT(" s99_src "), false), 1);
    TestFalse(TEXT("...and disabled it"), Src.Value.IsValid() && Src.Value->bSourceEnabled);
    TestEqual(TEXT("a TAGGED source's FName matches nothing"),
              Subsys->SetSourceEnabledByName(Src.Key->GetName(), true), 0);

    // --- ClearAllStageAuthoring keep-list ------------------------------------------------------
    auto KeptByRsName   = SpawnWithThermal(TEXT("RS_Name=S99_Keep"), false);
    auto TaggedByFName  = SpawnWithThermal(TEXT("RS_Name:S99_Other"), false);
    auto PlainByFName   = SpawnWithThermal(nullptr, false);
    auto PlainUnlisted  = SpawnWithThermal(nullptr, false);

    TArray<FString> Skip;
    // The FName entry below keeps nothing (the actor is tagged), so the clear warns about it.
    AddExpectedMessagePlain(TEXT("matched NO actor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    Skip.Add(TEXT("s99_keep"));
    Skip.Add(TaggedByFName.Key->GetName());   // a tagged actor is NOT kept by its FName
    Skip.Add(PlainByFName.Key->GetName());
    Skip.Add(TEXT("S99_Src"));

    Subsys->ClearAllStageAuthoring(/*bThermalScene*/ true, /*bSensors*/ true, /*bOccluders*/ true,
                                   /*bAlsoStripTags*/ true, Skip);

    TestTrue(TEXT("kept by its RS_Name (any case)"), KeptByRsName.Value.IsValid());
    TestFalse(TEXT("a tagged actor listed by its FName is NOT kept"), TaggedByFName.Value.IsValid());
    TestTrue(TEXT("an untagged actor listed by its FName is kept"), PlainByFName.Value.IsValid());
    TestFalse(TEXT("an unlisted actor is cleared"), PlainUnlisted.Value.IsValid());
    TestTrue(TEXT("the held source listed by its RS_Name is kept"), Src.Value.IsValid());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsStageClearAllWarnsUnmatchedSkipTest,
    "RealisticSensors.Stage.ClearAllWarnsUnmatchedSkip",
    TestFlags)
bool FRsStageClearAllWarnsUnmatchedSkipTest::RunTest(const FString& Parameters)
{
    // A keep-list entry that names nothing is a silent no-op that strips the
    // actor's authoring in reattach mode only. Each entry's matches are counted; an entry that
    // keeps no actor is a Warning NAMING it (as spelled), and a matching entry is not.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    AActor* Kept = Fx.World->SpawnActor<AActor>();
    check(Kept);
    Kept->Tags.Add(FName(TEXT("RS_Name:S99_Fixture")));

    // EXACTLY one unmatched-entry Warning: the dead entry warns, the matching one does not (a
    // second line would make the count 2 and fail the test). The entry is named as spelled.
    AddExpectedMessagePlain(TEXT("matched NO actor"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    TArray<FString> Skip;
    Skip.Add(TEXT("s99_fixture"));       // matches (any case): no warning for it
    Skip.Add(TEXT("Sun_Directional"));   // the dead entry old stage.json files carried
    Subsys->ClearAllStageAuthoring(/*bThermalScene*/ true, /*bSensors*/ true, /*bOccluders*/ true,
                                   /*bAlsoStripTags*/ true, Skip);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiFindActorsAddressableNameTest,
    "RealisticSensors.Api.FindActors.AddressableName",
    TestFlags)
bool FRsApiFindActorsAddressableNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }

    AActor* Tagged = Fx.World->SpawnActor<AActor>();
    AActor* Plain = Fx.World->SpawnActor<AActor>();
    AActor* Unsafe = Fx.World->SpawnActor<AActor>();
    AActor* Empty = Fx.World->SpawnActor<AActor>();
    check(Tagged && Plain && Unsafe && Empty);
    Tagged->Tags.Add(FName(TEXT("RS_Name=S99_Addressable")));
    Unsafe->Tags.Add(FName(TEXT("RS_Name:has space")));   // not a safe folder name: refused as identity
    Empty->Tags.Add(FName(TEXT("RS_Name:")));             // no value: not identity
    // The unsafe value is refused LOUDLY, once per actor (FSensorExportUtils::GetRsActorName).
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 1);

    auto AddressableOf = [&](const AActor* A) -> FString
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("name"), A->GetName());
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("find_actors"), P, Code, Msg);
        const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
        FString Out = TEXT("<none>");
        if (R.IsValid() && R->TryGetArrayField(TEXT("actors"), Arr) && Arr && Arr->Num() == 1)
        {
            (*Arr)[0]->AsObject()->TryGetStringField(TEXT("addressable_name"), Out);
        }
        return Out;
    };

    TestEqual(TEXT("tagged -> its RS_Name value"), AddressableOf(Tagged), FString(TEXT("S99_Addressable")));
    TestEqual(TEXT("untagged -> its FName"), AddressableOf(Plain), Plain->GetName());
    TestEqual(TEXT("unsafe RS_Name -> its FName"), AddressableOf(Unsafe), Unsafe->GetName());
    TestEqual(TEXT("empty RS_Name -> its FName"), AddressableOf(Empty), Empty->GetName());
    return true;
}

using RealisticSensorsTests::FRpcHeaders;
using RealisticSensorsTests::FRpcReply;
using RealisticSensorsTests::PostRpc;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDispatchHttpPathTest,
    "RealisticSensors.Api.Dispatch.HttpPathRefusals",
    TestFlags)
bool FRsApiDispatchHttpPathTest::RunTest(const FString& Parameters)
{
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    Sub->ApiToken.Reset();
    int32 Calls = 0;
    Sub->RegisterMethod(TEXT("probe"), [&Calls](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        ++Calls;
        return MakeShared<FJsonObject>();
    });
    if (!TestTrue(TEXT("the probe schema loads"), RealisticSensorsTests::LoadTestSchema(Sub,
        TEXT(R"("probe": {"params": {"type": "object", "properties": {"alpha": {}}, "additionalProperties": false}})"))))
    {
        return false;
    }

    FRpcReply R = PostRpc(Sub, TEXT(R"({"jsonrpc":"2.0","id":1,"method":"probe","params":{"alpha":1}})"));
    TestTrue(TEXT("declared key over HTTP: 200"), R.Status == EHttpServerResponseCodes::Ok);
    TestTrue(TEXT("...with a result"), R.Body.IsValid() && R.Body->HasField(TEXT("result")));
    TestEqual(TEXT("...and the handler ran"), Calls, 1);

    R = PostRpc(Sub, TEXT(R"({"jsonrpc":"2.0","id":2,"method":"probe","params":{"volume_label":"X"}})"));
    TestEqual(TEXT("unknown key over HTTP: -32602"), R.ErrorCode(), -32602);
    TestTrue(FString::Printf(TEXT("...naming method and key (got: %s)"), *R.ErrorMessage()),
             R.ErrorMessage().StartsWith(TEXT("probe: unknown parameter 'volume_label'")));
    TestEqual(TEXT("...handler not run"), Calls, 1);

    // A NOTIFICATION (no id) whose dispatch is refused is still answered: the handler never ran,
    // and a 204 would read as success.
    R = PostRpc(Sub, TEXT(R"({"jsonrpc":"2.0","method":"probe","params":{"volume_label":"X"}})"));
    TestTrue(TEXT("refused notification: answered 200, not 204"), R.Status == EHttpServerResponseCodes::Ok);
    TestEqual(TEXT("...with -32602"), R.ErrorCode(), -32602);
    TestEqual(TEXT("...handler not run"), Calls, 1);

    R = PostRpc(Sub, TEXT(R"({"jsonrpc":"2.0","method":"probe","params":{"alpha":1}})"));
    TestTrue(TEXT("a valid notification: 204, no body"), R.Status == EHttpServerResponseCodes::NoContent);
    TestFalse(TEXT("...no body"), R.Body.IsValid());
    TestEqual(TEXT("...and the handler ran"), Calls, 2);

    for (const TCHAR* Bad : { TEXT("[1, 2]"), TEXT("\"alpha\""), TEXT("7"), TEXT("true") })
    {
        R = PostRpc(Sub, FString::Printf(TEXT(R"({"jsonrpc":"2.0","id":3,"method":"probe","params":%s})"), Bad));
        TestEqual(FString::Printf(TEXT("params %s: -32602"), Bad), R.ErrorCode(), -32602);
        TestTrue(FString::Printf(TEXT("params %s: says params must be an object (got: %s)"), Bad, *R.ErrorMessage()),
                 R.ErrorMessage().Contains(TEXT("params must be an object")));
    }
    TestEqual(TEXT("...no non-object params reached the handler"), Calls, 2);

    R = PostRpc(Sub, TEXT(R"({"jsonrpc":"2.0","id":4,"method":"probe","params":null})"));
    TestTrue(TEXT("params null: passes"), R.Body.IsValid() && R.Body->HasField(TEXT("result")));
    R = PostRpc(Sub, TEXT(R"({"jsonrpc":"2.0","id":5,"method":"probe"})"));
    TestTrue(TEXT("params absent: passes"), R.Body.IsValid() && R.Body->HasField(TEXT("result")));
    TestEqual(TEXT("...both ran the handler"), Calls, 4);

    R = PostRpc(Sub, TEXT(R"({"jsonrpc":"2.0","id":6,"method":"nosuch","params":[1]})"));
    TestEqual(TEXT("unknown method with array params: still -32601"), R.ErrorCode(), -32601);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiHttpBrowserRefusedTest,
    "RealisticSensors.Api.Http.BrowserRequestsRefused",
    TestFlags)
bool FRsApiHttpBrowserRefusedTest::RunTest(const FString& Parameters)
{
    // A web page open on the same machine can POST to a loopback listener. With no token (the
    // default) nothing else stops it reaching every method (console exec is off without a token, but
    // detach, clear_stage_authoring and start_recording are not), so /rpc refuses what only a
    // browser sends (an Origin header) and what a page can send without a CORS preflight (any
    // content type but application/json).
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    Sub->ApiToken.Reset();
    int32 Calls = 0;
    Sub->RegisterMethod(TEXT("probe"), [&Calls](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        ++Calls;
        return MakeShared<FJsonObject>();
    });
    if (!TestTrue(TEXT("the probe schema loads"), RealisticSensorsTests::LoadTestSchema(Sub,
        TEXT(R"("probe": {"params": {"type": "object", "properties": {}, "additionalProperties": false}})"))))
    {
        return false;
    }
    // Each refusal reason is logged ONCE at Warning, however many requests it refuses: exactly
    // two lines for the ~20 refusals below (Origin, Content-Type).
    AddExpectedMessagePlain(TEXT("refused an /rpc request"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

    // The decision itself, as the pure function of the headers the handler calls.
    {
        FRpcHeaders H;
        TestTrue(TEXT("classify: no headers -> ContentType"),
            USensorApiSubsystem::ClassifyRequestHeaders(H) == ERsRpcHeaderRefusal::ContentType);
        H.Add(TEXT("content-type"), { TEXT("application/json") });
        TestTrue(TEXT("classify: application/json -> None"),
            USensorApiSubsystem::ClassifyRequestHeaders(H) == ERsRpcHeaderRefusal::None);
        H.Add(TEXT("authorization"), { TEXT("Bearer x") });
        H.Add(TEXT("accept"), { TEXT("application/json") });
        TestTrue(TEXT("classify: rs_client's headers -> None"),
            USensorApiSubsystem::ClassifyRequestHeaders(H) == ERsRpcHeaderRefusal::None);
        H.Add(TEXT("origin"), { TEXT("http://localhost:3000") });
        TestTrue(TEXT("classify: any Origin -> BrowserOrigin"),
            USensorApiSubsystem::ClassifyRequestHeaders(H) == ERsRpcHeaderRefusal::BrowserOrigin);
        FRpcHeaders Two;
        Two.Add(TEXT("content-type"), { TEXT("application/json"), TEXT(" text/plain") });
        TestTrue(TEXT("classify: a second, non-JSON Content-Type value -> ContentType"),
            USensorApiSubsystem::ClassifyRequestHeaders(Two) == ERsRpcHeaderRefusal::ContentType);
    }

    const FString Body = TEXT(R"({"jsonrpc":"2.0","id":1,"method":"probe"})");
    const FString Notification = TEXT(R"({"jsonrpc":"2.0","method":"probe"})");
    auto With = [](std::initializer_list<TPair<FString, FString>> Pairs)
    {
        FRpcHeaders H;
        for (const TPair<FString, FString>& P : Pairs) { H.Add(P.Key, { P.Value }); }
        return H;
    };

    FRpcReply R = PostRpc(Sub, Body, With({ {TEXT("Content-Type"), TEXT("application/json")} }));
    TestTrue(TEXT("application/json, no Origin: 200"), R.Status == EHttpServerResponseCodes::Ok);
    TestTrue(TEXT("...with a result"), R.Body.IsValid() && R.Body->HasField(TEXT("result")));
    R = PostRpc(Sub, Body, With({ {TEXT("content-type"), TEXT("Application/JSON; charset=utf-8")} }));
    TestTrue(TEXT("lowercase header name, media-type parameters, any case: 200"), R.Status == EHttpServerResponseCodes::Ok);
    TestEqual(TEXT("...both ran the handler"), Calls, 2);

    // The header a browser adds to every cross-origin POST — whatever else the request says.
    for (const TCHAR* Origin : { TEXT("http://evil.example"), TEXT("http://127.0.0.1:8991"), TEXT("null"), TEXT("") })
    {
        R = PostRpc(Sub, Body, With({ {TEXT("Content-Type"), TEXT("application/json")}, {TEXT("Origin"), Origin} }));
        TestTrue(FString::Printf(TEXT("Origin '%s': 403"), Origin), R.Status == EHttpServerResponseCodes::Forbidden);
        TestEqual(FString::Printf(TEXT("Origin '%s': a JSON-RPC error body (-32600)"), Origin), R.ErrorCode(), -32600);
        TestTrue(FString::Printf(TEXT("Origin '%s': the message names the header (got: %s)"), Origin, *R.ErrorMessage()),
                 R.ErrorMessage().Contains(TEXT("Origin")));
    }
    R = PostRpc(Sub, Body, With({ {TEXT("Content-Type"), TEXT("text/plain")}, {TEXT("origin"), TEXT("http://evil.example")} }));
    TestTrue(TEXT("lowercase origin header: 403"), R.Status == EHttpServerResponseCodes::Forbidden);
    R = PostRpc(Sub, Notification, With({ {TEXT("Content-Type"), TEXT("application/json")}, {TEXT("Origin"), TEXT("http://evil.example")} }));
    TestTrue(TEXT("a notification with an Origin: answered 403, not 204"), R.Status == EHttpServerResponseCodes::Forbidden);

    // What a page can send WITHOUT a preflight (a "simple" request), and no content type at all.
    for (const TCHAR* Type : { TEXT("text/plain"), TEXT("text/plain;charset=UTF-8"), TEXT("application/x-www-form-urlencoded"),
                               TEXT("multipart/form-data; boundary=x"), TEXT("application/jsonx"), TEXT("") })
    {
        R = PostRpc(Sub, Body, With({ {TEXT("Content-Type"), Type} }));
        TestTrue(FString::Printf(TEXT("Content-Type '%s': 415"), Type), R.Status == EHttpServerResponseCodes::UnsupportedMedia);
        TestEqual(FString::Printf(TEXT("Content-Type '%s': a JSON-RPC error body (-32600)"), Type), R.ErrorCode(), -32600);
        TestTrue(FString::Printf(TEXT("Content-Type '%s': the message names the header (got: %s)"), Type, *R.ErrorMessage()),
                 R.ErrorMessage().Contains(TEXT("Content-Type: application/json")));
    }
    R = PostRpc(Sub, Body, FRpcHeaders());
    TestTrue(TEXT("no Content-Type header: 415"), R.Status == EHttpServerResponseCodes::UnsupportedMedia);
    R = PostRpc(Sub, Notification, FRpcHeaders());
    TestTrue(TEXT("a notification with no Content-Type: answered 415, not 204"), R.Status == EHttpServerResponseCodes::UnsupportedMedia);
    TestEqual(TEXT("no refused request reached the handler"), Calls, 2);

    // The refusal comes before the token check: a browser learns nothing about the token.
    Sub->ApiToken = TEXT("s3cret");
    R = PostRpc(Sub, Body, With({ {TEXT("Content-Type"), TEXT("application/json")}, {TEXT("Origin"), TEXT("http://evil.example")} }));
    TestTrue(TEXT("token set, Origin present, no Authorization: 403 (not 401)"), R.Status == EHttpServerResponseCodes::Forbidden);
    R = PostRpc(Sub, Body, With({ {TEXT("Content-Type"), TEXT("application/json")} }));
    TestTrue(TEXT("token set, a clean request without it: still 401"), R.Status == EHttpServerResponseCodes::Denied);
    TestEqual(TEXT("...handler not run"), Calls, 2);
    return true;
}


// A handler that answers neither a result nor an error: the dispatch alone (InvokeMethod) gives the
// HTTP path's -32603 no_result, never a null result with code 0 that reads as success
// (testbed 2.1i, FIXME fix).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDispatchInvokeNoResultTest,
    "RealisticSensors.Api.Dispatch.InvokeNoResultIsAnError",
    TestFlags)
bool FRsApiDispatchInvokeNoResultTest::RunTest(const FString& Parameters)
{
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    Sub->RegisterMethod(TEXT("empty"), [](const TSharedPtr<FJsonObject>&) -> FRsRpcReply { return TSharedPtr<FJsonObject>(); });
    if (!TestTrue(TEXT("the probe schema loads"), RealisticSensorsTests::LoadTestSchema(Sub,
        TEXT(R"("empty": {"params": {"type": "object", "properties": {}, "additionalProperties": false}})"))))
    {
        return false;
    }

    const RealisticSensorsTests::FRpcReply Wire = RealisticSensorsTests::PostRpc(Sub,
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"empty","params":{}})"));
    TestEqual(TEXT("precondition: on the wire the reply is -32603"), Wire.ErrorCode(), -32603);
    TestEqual(TEXT("precondition: ...data.reason no_result"), Wire.ErrorDataString(TEXT("reason")), FString(TEXT("no_result")));

    int32 Code = 0;
    FString Msg;
    TestFalse(TEXT("InvokeMethod gives no result"), Sub->InvokeMethod(TEXT("empty"), nullptr, Code, Msg).IsValid());
    TestEqual(TEXT("...and the HTTP path's code, -32603"), Code, -32603);
    TestEqual(TEXT("...and its message"), Msg, Wire.ErrorMessage());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
