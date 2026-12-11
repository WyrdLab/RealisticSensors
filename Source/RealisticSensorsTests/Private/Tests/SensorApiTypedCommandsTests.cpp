// SensorApiTypedCommandsTests.cpp — the typed methods that replace console exec for the runner and the
// stage tests (testbed 2.1d D3/C2, T4a), on the wire (/rpc, so each reply is also checked against its
// `returns` schema in an editor build): what each returns, and each refusal with its code and `data`.
//
//   Api.Clock.SetAndGet            set_time_of_day (hour wrapped, rate given / omitted), set_time_multiplier
//                                  (M / 3600, a negative M stored as 0) and get_time_of_day answer with the
//                                  clock as it then stands; an hour that is not finite as a float is -32602
//                                  with field "hours" and moves nothing
//   Api.Clock.RefusedUnderAnOwner  under an outside owner (ADR-0037) both writes are -32010 with data.reason
//                                  "clock_owned_elsewhere", a message naming the owner, and neither the hour
//                                  nor the rate moved; get_time_of_day still answers and names the owner
//   Api.OpenMap                    a map that does not exist and a host address are -32602 with field "map"
//                                  and set no travel; an existing map is answered with its long name, and the
//                                  travel is only SET on the world's context (the engine travels at its next
//                                  tick, after the reply) — the test clears it again
//   Api.SetSourceEnabled           a held source matched by its RS_Name is switched, `matched` counts it; a
//                                  name that matches no held source is -32001 actor_not_found, field
//                                  actor_name, the message naming it, and switches nothing (owner 2026-10-26;
//                                  it answered matched 0)
//   Api.SunDriver                  with no directional light, the report is empty and attach_sun_driver is
//                                  -32001 actor_not_found; with one, the report reads its aim and the source's
//                                  toward-sun vector, attach adds a driver that takes the params and re-aims
//                                  the light, silences a '*ThermalSun*' actor, and a second attach is
//                                  added=false and leaves the driver as it was
//   Api.ClearStageAuthoring        thermal and sensor components go, RS_Thermal* tags are stripped, an actor
//                                  named in skip (by RS_Name) keeps everything; the count is the reply's
//   Api.ColdStartLevels            the released levels are counted, a pinned one is not
//   Api.Cvar                       get_cvar / set_cvar on an rs.* variable (any case; the value read back,
//                                  as the variable stores it); a non-rs name, an unknown rs name, a console
//                                  command and a read-only variable are -32602 with field "name"
//   Api.Dispatch.AbsentParamsAreEmpty  attach_sun_driver and clear_stage_authoring, the two methods whose params
//                                  are all optional and which read them unguarded, answer with params absent
//                                  and with params null, over the wire and through InvokeMethod(nullptr): the
//                                  dispatcher hands a handler an empty object, never null (a null was a fatal
//                                  check() in Development, a null dereference in Shipping)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestSensor.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Components/DirectionalLightComponent.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalTimeSource.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Thermal/MaterialThermal.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRpcReply;

    /** One call on the wire: `Method` with params `Params` (a JSON object's text). */
    FRpcReply Call(USensorApiSubsystem* Api, const TCHAR* Method, const FString& Params = TEXT("{}"))
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), Method, *Params));
    }

    /** The reply's `result`, or null. */
    TSharedPtr<FJsonObject> ResultOf(const FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        return (R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)) ? *Result : nullptr;
    }

    double Num(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key)
    {
        double D = -12345.0;
        if (Obj.IsValid()) { Obj->TryGetNumberField(Key, D); }
        return D;
    }

    FString Str(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key)
    {
        FString S = TEXT("<absent>");
        if (Obj.IsValid()) { Obj->TryGetStringField(Key, S); }
        return S;
    }

    /** Element I of the array member Key, or -12345. */
    double Elem(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, int32 I)
    {
        const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
        return (Obj.IsValid() && Obj->TryGetArrayField(Key, Arr) && Arr->IsValidIndex(I)) ? (*Arr)[I]->AsNumber() : -12345.0;
    }

    /** The I-th object of the array member Key, or null. */
    TSharedPtr<FJsonObject> Item(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, int32 I)
    {
        const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
        return (Obj.IsValid() && Obj->TryGetArrayField(Key, Arr) && Arr->IsValidIndex(I)) ? (*Arr)[I]->AsObject() : nullptr;
    }

    int32 Count(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key)
    {
        const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
        return (Obj.IsValid() && Obj->TryGetArrayField(Key, Arr)) ? Arr->Num() : -1;
    }

    /** A refusal's code, data.reason and data.field in one line, for a TestEqual that prints all three. */
    FString Refusal(const FRpcReply& R)
    {
        return FString::Printf(TEXT("%d %s %s"), R.ErrorCode(), *R.ErrorDataString(TEXT("reason")), *R.ErrorDataString(TEXT("field")));
    }

    /** Deliberately not "Tempo": a refusal that named the real owner from a hard-coded string would pass. */
    const TCHAR* const OwnerName = TEXT("T4aFakeOwner");

    class FFakeTimeSource : public IThermalTimeSource
    {
    public:
        TWeakObjectPtr<UThermalObjectComponent> Sun;
        virtual FString GetSourceName() const override { return OwnerName; }
        virtual FSample Sample() override { FSample S; S.TimeOfDayHours = 9.0f; return S; }
        virtual float SunElevationDegAtHour(float) const override { return -10.0f; }
        virtual UThermalObjectComponent* GetSun() const override { return Sun.Get(); }
    };

    /** A directional thermal source on its own actor (Movable, held). */
    UThermalObjectComponent* MakeDirectionalSource(UWorld* World)
    {
        AActor* Actor = World->SpawnActor<AActor>();
        check(Actor);
        UThermalObjectComponent* Source = NewObject<UThermalObjectComponent>(Actor);
        Source->Shape = EThermalSourceShape::Directional;
        Source->Mobility = EComponentMobility::Movable;
        Source->bSkipDynamics = true;
        Actor->SetRootComponent(Source);
        Actor->AddInstanceComponent(Source);
        Source->RegisterComponent();
        return Source;
    }

    UThermalObjectComponent* AddThermal(AActor* Actor, bool bHeld)
    {
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Actor);
        C->Shape = EThermalSourceShape::Point;
        C->Mobility = EComponentMobility::Movable;
        C->bSkipDynamics = bHeld;
        Actor->AddInstanceComponent(C);
        C->RegisterComponent();
        return C;
    }

    FThermalLevelKey TypeKey(const TCHAR* Name)
    {
        FThermalLevelKey K;
        K.Scope = EThermalLevelScope::Type;
        K.Name = FName(Name);
        return K;
    }

    struct FApiWorld
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorApiSubsystem* Api = nullptr;
        UThermalWorldSubsystem* TWS = nullptr;

        bool Ready(FAutomationTestBase& Test)
        {
            Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
            TWS = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
            if (!Api || !TWS) { Test.AddError(TEXT("USensorApiSubsystem or UThermalWorldSubsystem missing on the test world")); return false; }
            Api->ApiToken.Reset();
            return true;
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedClockSetAndGetTest, "RealisticSensors.Api.Clock.SetAndGet", TestFlags)
bool FRSApiTypedClockSetAndGetTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }

    FRpcReply R = Call(W.Api, TEXT("set_time_of_day"), TEXT(R"({"hours": 15.5, "rate_hours_per_sec": 0})"));
    TSharedPtr<FJsonObject> Res = ResultOf(R);
    TestTrue(FString::Printf(TEXT("set_time_of_day answers (%s)"), *Refusal(R)), Res.IsValid());
    TestEqual(TEXT("the reply's hour"), Num(Res, TEXT("time_of_day_hours")), 15.5, 1e-5);
    TestEqual(TEXT("the reply's rate"), Num(Res, TEXT("rate_hours_per_sec")), 0.0, 1e-9);
    TestEqual(TEXT("the reply's multiplier"), Num(Res, TEXT("time_multiplier")), 0.0, 1e-9);
    TestEqual(TEXT("the owner is RS"), Str(Res, TEXT("time_owner")), FString(TEXT("RS")));
    TestEqual(TEXT("the clock holds the hour"), W.TWS->GetTimeOfDayHours(), 15.5f, 1e-5f);

    // An omitted rate is left as it is; the hour wraps into [0, 24), negatives included.
    R = Call(W.Api, TEXT("set_time_of_day"), TEXT(R"({"hours": 26})"));
    Res = ResultOf(R);
    TestEqual(TEXT("26 h wraps to 2"), Num(Res, TEXT("time_of_day_hours")), 2.0, 1e-5);
    TestEqual(TEXT("an omitted rate stays 0"), W.TWS->TimeOfDayRate_hours_per_sec, 0.0f, 1e-9f);
    R = Call(W.Api, TEXT("set_time_of_day"), TEXT(R"({"hours": -1, "rate_hours_per_sec": 0.5})"));
    Res = ResultOf(R);
    TestEqual(TEXT("-1 h wraps to 23"), Num(Res, TEXT("time_of_day_hours")), 23.0, 1e-5);
    TestEqual(TEXT("a given rate is set"), W.TWS->TimeOfDayRate_hours_per_sec, 0.5f, 1e-7f);

    // The multiplier is simulated seconds per world second: 10 is 10/3600 h per second.
    R = Call(W.Api, TEXT("set_time_multiplier"), TEXT(R"({"multiplier": 10})"));
    Res = ResultOf(R);
    TestTrue(FString::Printf(TEXT("set_time_multiplier answers (%s)"), *Refusal(R)), Res.IsValid());
    TestEqual(TEXT("the reply's multiplier"), Num(Res, TEXT("time_multiplier")), 10.0, 1e-4);
    TestEqual(TEXT("the clock's rate, 10 s per second"), W.TWS->TimeOfDayRate_hours_per_sec, 0.00277777778f, 1e-8f);
    TestEqual(TEXT("the hour is untouched"), Num(Res, TEXT("time_of_day_hours")), 23.0, 1e-5);
    R = Call(W.Api, TEXT("set_time_multiplier"), TEXT(R"({"multiplier": -5})"));
    TestEqual(TEXT("a negative multiplier is stored as a frozen clock"), Num(ResultOf(R), TEXT("rate_hours_per_sec")), 0.0, 1e-9);

    R = Call(W.Api, TEXT("get_time_of_day"));
    Res = ResultOf(R);
    TestEqual(TEXT("get_time_of_day reads the hour"), Num(Res, TEXT("time_of_day_hours")), 23.0, 1e-5);
    TestEqual(TEXT("...and the rate"), Num(Res, TEXT("rate_hours_per_sec")), 0.0, 1e-9);
    TestEqual(TEXT("...and the owner"), Str(Res, TEXT("time_owner")), FString(TEXT("RS")));

    // Finite as a double, not as the float the clock stores: refused, nothing moved.
    R = Call(W.Api, TEXT("set_time_of_day"), TEXT(R"({"hours": 1e39})"));
    TestEqual(TEXT("an hour that is not finite as a float"), Refusal(R), FString(TEXT("-32602 param_invalid hours")));
    TestEqual(TEXT("...moved nothing"), W.TWS->GetTimeOfDayHours(), 23.0f, 1e-5f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedClockRefusedTest, "RealisticSensors.Api.Clock.RefusedUnderAnOwner", TestFlags)
bool FRSApiTypedClockRefusedTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(W.Fx.World);
    W.TWS->TimeOfDayRate_hours_per_sec = 0.25f;
    W.TWS->SetTimeSource(Fake);
    const float Hour0 = W.TWS->GetTimeOfDayHours();   // the owner's 9.0, snapped by SetTimeSource

    AddExpectedErrorPlain(FString::Printf(TEXT("set_time_of_day refused: the time of day is owned by %s"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(FString::Printf(TEXT("set_time_multiplier refused: the time of day is owned by %s"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 1);

    FRpcReply R = Call(W.Api, TEXT("set_time_of_day"), TEXT(R"({"hours": 5, "rate_hours_per_sec": 0.5})"));
    TestEqual(TEXT("set_time_of_day under an owner: -32010 with data.reason, no field"), Refusal(R),
              FString(TEXT("-32010 clock_owned_elsewhere <absent>")));
    TestTrue(FString::Printf(TEXT("...its message names the owner: '%s'"), *R.ErrorMessage()), R.ErrorMessage().Contains(OwnerName));
    TestEqual(TEXT("...the hour did not move"), W.TWS->GetTimeOfDayHours(), Hour0, 1e-6f);
    TestEqual(TEXT("...nor the rate (refused whole)"), W.TWS->TimeOfDayRate_hours_per_sec, 0.25f, 1e-9f);

    R = Call(W.Api, TEXT("set_time_multiplier"), TEXT(R"({"multiplier": 100})"));
    TestEqual(TEXT("set_time_multiplier under an owner: -32010 with data.reason"), Refusal(R),
              FString(TEXT("-32010 clock_owned_elsewhere <absent>")));
    TestTrue(FString::Printf(TEXT("...its message names the owner: '%s'"), *R.ErrorMessage()), R.ErrorMessage().Contains(OwnerName));
    TestEqual(TEXT("...the rate did not move"), W.TWS->TimeOfDayRate_hours_per_sec, 0.25f, 1e-9f);

    R = Call(W.Api, TEXT("get_time_of_day"));
    TestEqual(TEXT("get_time_of_day is not refused, and names the owner"), Str(ResultOf(R), TEXT("time_owner")), FString(OwnerName));
    TestEqual(TEXT("...and reads the owner's hour"), Num(ResultOf(R), TEXT("time_of_day_hours")), 9.0, 1e-5);

    W.TWS->SetTimeSource(nullptr);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedOpenMapTest, "RealisticSensors.Api.OpenMap", TestFlags)
bool FRSApiTypedOpenMapTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }
    FWorldContext* Context = W.Fx.WorldContext;
    if (!TestNotNull(TEXT("the fixture's world context"), Context)) { return false; }

    FRpcReply R = Call(W.Api, TEXT("open_map"), TEXT(R"({"map": "/Game/T4aNoSuchMap"})"));
    TestEqual(TEXT("a map that does not exist"), Refusal(R), FString(TEXT("-32602 param_invalid map")));
    TestTrue(TEXT("...sets no travel"), Context->TravelURL.IsEmpty());

    R = Call(W.Api, TEXT("open_map"), TEXT(R"({"map": "127.0.0.1:7777"})"));
    TestEqual(TEXT("a host address (network travel)"), Refusal(R), FString(TEXT("-32602 param_invalid map")));
    TestTrue(TEXT("...sets no travel"), Context->TravelURL.IsEmpty());

    R = Call(W.Api, TEXT("open_map"), TEXT(R"({"map": "/Engine/Maps/Entry"})"));
    TestEqual(FString::Printf(TEXT("an existing map is answered with its long name (%s)"), *Refusal(R)),
              Str(ResultOf(R), TEXT("map")), FString(TEXT("/Engine/Maps/Entry")));
    // The travel is SET, not done: the engine runs it at its next tick, after the reply has gone.
    TestEqual(TEXT("...the travel is set on the world's context"), Context->TravelURL, FString(TEXT("/Engine/Maps/Entry")));
    TestEqual(TEXT("...as an absolute travel, as `open` sets it"), static_cast<int32>(Context->TravelType), static_cast<int32>(TRAVEL_Absolute));
    TestTrue(TEXT("...and this world is still the context's"), Context->World() == W.Fx.World);
    Context->TravelURL.Empty();   // never let a test travel
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedSetSourceEnabledTest, "RealisticSensors.Api.SetSourceEnabled", TestFlags)
bool FRSApiTypedSetSourceEnabledTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }
    AActor* A = W.Fx.World->SpawnActor<AActor>();
    if (!TestNotNull(TEXT("the source actor"), A)) { return false; }
    A->Tags.Add(FName(TEXT("RS_Name:T4aHotSource")));
    UThermalObjectComponent* Held = AddThermal(A, /*bHeld*/ true);
    TestTrue(TEXT("a source starts enabled"), Held->bSourceEnabled);

    FRpcReply R = Call(W.Api, TEXT("set_source_enabled"), TEXT(R"({"actor_name": "t4ahotsource", "enabled": false})"));
    TestEqual(FString::Printf(TEXT("matched by its RS_Name, any case (%s)"), *Refusal(R)), Num(ResultOf(R), TEXT("matched")), 1.0);
    TestFalse(TEXT("...and switched off"), Held->bSourceEnabled);

    R = Call(W.Api, TEXT("set_source_enabled"), TEXT(R"({"actor_name": "T4aNoSuchSource", "enabled": true})"));
    TestEqual(TEXT("a name that matches no held source is -32001 actor_not_found, field actor_name"),
        Refusal(R), FString(TEXT("-32001 actor_not_found actor_name")));
    TestTrue(FString::Printf(TEXT("...the message names it (got: %s)"), *R.ErrorMessage()),
        R.ErrorMessage().Contains(TEXT("'T4aNoSuchSource'")));
    TestFalse(TEXT("...and switches nothing"), Held->bSourceEnabled);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedSunDriverTest, "RealisticSensors.Api.SunDriver", TestFlags)
bool FRSApiTypedSunDriverTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }
    W.TWS->SetTimeOfDayHours(12.0f);

    // ---- no directional light ----
    FRpcReply R = Call(W.Api, TEXT("get_sun_driver_report"));
    TSharedPtr<FJsonObject> Res = ResultOf(R);
    TestTrue(FString::Printf(TEXT("the report answers with no light (%s)"), *Refusal(R)), Res.IsValid());
    TestEqual(TEXT("...no lights"), Count(Res, TEXT("lights")), 0);
    TestEqual(TEXT("...no source"), Str(Res, TEXT("source")), FString());
    TestEqual(TEXT("...a zero toward-sun vector"), Elem(Res, TEXT("toward_sun"), 2), 0.0, 1e-9);
    R = Call(W.Api, TEXT("attach_sun_driver"));
    TestEqual(TEXT("attach with no light: -32001, no field"), Refusal(R), FString(TEXT("-32001 actor_not_found <absent>")));

    // ---- a rig: the light is the root, pointing straight down, the directional source rides it ----
    AActor* Rig = W.Fx.World->SpawnActor<AActor>();
    if (!TestNotNull(TEXT("the rig actor"), Rig)) { return false; }
    UDirectionalLightComponent* Light = NewObject<UDirectionalLightComponent>(Rig);
    Light->Mobility = EComponentMobility::Movable;
    Rig->SetRootComponent(Light);
    Light->SetRelativeRotation(FRotator(-90.0f, 0.0f, 0.0f));
    Light->RegisterComponent();
    UThermalObjectComponent* Source = NewObject<UThermalObjectComponent>(Rig);
    Source->Shape = EThermalSourceShape::Directional;
    Source->Mobility = EComponentMobility::Movable;
    Source->bSkipDynamics = true;
    Source->SetupAttachment(Light);
    Rig->AddInstanceComponent(Source);
    Source->RegisterComponent();
    FActorSpawnParameters SunParams;
    SunParams.Name = FName(TEXT("BP_ThermalSun_T4a"));
    AActor* BlueprintSun = W.Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, SunParams);
    if (!TestNotNull(TEXT("the '*ThermalSun*' actor"), BlueprintSun)) { return false; }
    // A plain AActor cannot tick, so its tick reads as off and attach would leave it alone: make it a ticking
    // one, as the Blueprint rig is.
    BlueprintSun->PrimaryActorTick.bCanEverTick = true;
    BlueprintSun->SetActorTickEnabled(true);
    if (!TestTrue(TEXT("the '*ThermalSun*' actor's tick is on"), BlueprintSun->IsActorTickEnabled())) { return false; }

    R = Call(W.Api, TEXT("get_sun_driver_report"));
    Res = ResultOf(R);
    TestEqual(TEXT("the report lists the one light"), Count(Res, TEXT("lights")), 1);
    const TSharedPtr<FJsonObject> L0 = Item(Res, TEXT("lights"), 0);
    TestEqual(TEXT("...by its component name"), Str(L0, TEXT("light")), Light->GetName());
    TestEqual(TEXT("...on its actor"), Str(L0, TEXT("actor")), Rig->GetName());
    TestEqual(TEXT("...pointing straight down"), Elem(L0, TEXT("rotation_pyr"), 0), -90.0, 1e-3);
    TestEqual(TEXT("the source is the rig's"), Str(Res, TEXT("source")), Source->GetName());
    TestEqual(TEXT("a light pointing down puts the sun overhead: toward_sun x"), Elem(Res, TEXT("toward_sun"), 0), 0.0, 1e-4);
    TestEqual(TEXT("...y"), Elem(Res, TEXT("toward_sun"), 1), 0.0, 1e-4);
    TestEqual(TEXT("...z"), Elem(Res, TEXT("toward_sun"), 2), 1.0, 1e-4);

    // ---- attach: the params reach the driver, which re-aims the rig at the clock's hour ----
    R = Call(W.Api, TEXT("attach_sun_driver"), TEXT(R"({"yaw_at_solar_noon_deg": 45, "azimuth_deg_per_hour": 10})"));
    Res = ResultOf(R);
    if (!TestTrue(FString::Printf(TEXT("attach answers (%s)"), *Refusal(R)), Res.IsValid())) { return false; }
    TestTrue(TEXT("...added"), Res->GetBoolField(TEXT("added")));
    TestEqual(TEXT("...on the rig"), Str(Res, TEXT("light_actor")), Rig->GetName());
    TestEqual(TEXT("...with the yaw asked for"), Num(Res, TEXT("yaw_at_solar_noon_deg")), 45.0, 1e-4);
    TestEqual(TEXT("...and the azimuth rate asked for"), Num(Res, TEXT("azimuth_deg_per_hour")), 10.0, 1e-4);
    TestEqual(TEXT("...one '*ThermalSun*' actor silenced"), Num(Res, TEXT("silenced_actors")), 1.0);
    TestFalse(TEXT("...its tick is off"), BlueprintSun->IsActorTickEnabled());
    TestEqual(TEXT("before: the authored aim"), Elem(Item(Res->GetObjectField(TEXT("before")), TEXT("lights"), 0), TEXT("rotation_pyr"), 0), -90.0, 1e-3);
    // Noon on the driver's default arc: 70 deg up, at the yaw the call gave.
    const TSharedPtr<FJsonObject> After0 = Item(Res->GetObjectField(TEXT("after")), TEXT("lights"), 0);
    TestEqual(TEXT("after: the driver aimed the light at noon's elevation"), Elem(After0, TEXT("rotation_pyr"), 0), -70.0, 1e-2);
    TestEqual(TEXT("after: ...and at the yaw the call gave"), Elem(After0, TEXT("rotation_pyr"), 1), 45.0, 1e-2);
    URsSunDriverComponent* Driver = Rig->FindComponentByClass<URsSunDriverComponent>();
    TestTrue(TEXT("the rig carries the driver"), Driver != nullptr);

    R = Call(W.Api, TEXT("attach_sun_driver"), TEXT(R"({"yaw_at_solar_noon_deg": 0})"));
    Res = ResultOf(R);
    TestTrue(FString::Printf(TEXT("a second attach answers (%s)"), *Refusal(R)), Res.IsValid());
    TestFalse(TEXT("...not added: one was there"), Res.IsValid() && Res->GetBoolField(TEXT("added")));
    TestEqual(TEXT("...and the driver keeps its yaw"), Num(Res, TEXT("yaw_at_solar_noon_deg")), 45.0, 1e-4);
    TArray<URsSunDriverComponent*> Drivers;
    Rig->GetComponents(Drivers);
    TestEqual(TEXT("still one driver on the rig"), Drivers.Num(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedClearStageAuthoringTest, "RealisticSensors.Api.ClearStageAuthoring", TestFlags)
bool FRSApiTypedClearStageAuthoringTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }

    AActor* Cleared = W.Fx.World->SpawnActor<AActor>();
    AActor* Kept = W.Fx.World->SpawnActor<AActor>();
    if (!TestNotNull(TEXT("the actors"), Cleared) || !TestNotNull(TEXT("the actors"), Kept)) { return false; }
    Cleared->Tags.Add(FName(TEXT("RS_Thermal=40")));
    Kept->Tags.Add(FName(TEXT("RS_Name:T4aKeep")));
    Kept->Tags.Add(FName(TEXT("RS_Thermal=40")));
    TWeakObjectPtr<UThermalObjectComponent> ClearedThermal = AddThermal(Cleared, false);
    TWeakObjectPtr<UThermalObjectComponent> KeptThermal = AddThermal(Kept, false);
    UTestSensor* Sensor = NewObject<UTestSensor>(Cleared);
    Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Cleared->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    TWeakObjectPtr<UTestSensor> ClearedSensor = Sensor;

    const FRpcReply R = Call(W.Api, TEXT("clear_stage_authoring"), TEXT(R"({"strip_tags": true, "skip": ["t4akeep"]})"));
    TestEqual(FString::Printf(TEXT("two components destroyed: a thermal one and a sensor (%s)"), *Refusal(R)),
              Num(ResultOf(R), TEXT("components_destroyed")), 2.0);
    TestTrue(TEXT("the thermal component went"), !ClearedThermal.IsValid() || ClearedThermal->IsBeingDestroyed());
    TestTrue(TEXT("the sensor went"), !ClearedSensor.IsValid() || ClearedSensor->IsBeingDestroyed());
    TestFalse(TEXT("the RS_Thermal tag was stripped"), Cleared->Tags.Contains(FName(TEXT("RS_Thermal=40"))));
    TestTrue(TEXT("the skipped actor kept its thermal component"), KeptThermal.IsValid() && !KeptThermal->IsBeingDestroyed());
    TestTrue(TEXT("...and its tag"), Kept->Tags.Contains(FName(TEXT("RS_Thermal=40"))));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedColdStartLevelsTest, "RealisticSensors.Api.ColdStartLevels", TestFlags)
bool FRSApiTypedColdStartLevelsTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }
    W.TWS->RegisterLevel(TypeKey(TEXT("T4aReleasedA")), FMaterialThermal(), FVector::ZeroVector);
    W.TWS->RegisterLevel(TypeKey(TEXT("T4aReleasedB")), FMaterialThermal(), FVector::ZeroVector);
    W.TWS->RegisterLevel(TypeKey(TEXT("T4aPinned")), FMaterialThermal(), FVector::ZeroVector);
    FRpcReply R = Call(W.Api, TEXT("pin_thermal_level"), TEXT(R"({"scope": "type", "name": "T4aPinned", "temp_c": 20})"));
    TestTrue(FString::Printf(TEXT("the pin took (%s)"), *Refusal(R)), ResultOf(R).IsValid());
    R = Call(W.Api, TEXT("get_thermal_levels"));
    if (!TestEqual(TEXT("the world holds the three levels this test registered, and no other"), Count(ResultOf(R), TEXT("levels")), 3)) { return false; }

    R = Call(W.Api, TEXT("thermal_cold_start_levels"));
    TestEqual(FString::Printf(TEXT("the two released levels re-seeded, the pinned one not counted (%s)"), *Refusal(R)),
              Num(ResultOf(R), TEXT("levels_reseeded")), 2.0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiTypedCvarTest, "RealisticSensors.Api.Cvar", TestFlags)
bool FRSApiTypedCvarTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }
    IConsoleManager& CM = IConsoleManager::Get();
    const TCHAR* const Name = TEXT("rs.Test.T4aApiCvar");
    const TCHAR* const ReadOnlyName = TEXT("rs.Test.T4aApiCvarReadOnly");
    IConsoleVariable* CVar = CM.RegisterConsoleVariable(Name, 3, TEXT("RealisticSensors.Api.Cvar's own variable"), ECVF_Default);
    IConsoleVariable* ReadOnly = CM.RegisterConsoleVariable(ReadOnlyName, 4, TEXT("RealisticSensors.Api.Cvar's read-only variable"), ECVF_ReadOnly);
    if (!TestNotNull(TEXT("the test variables registered"), CVar) || !TestNotNull(TEXT("the test variables registered"), ReadOnly))
    {
        CM.UnregisterConsoleObject(Name, false);
        CM.UnregisterConsoleObject(ReadOnlyName, false);
        return false;
    }

    FRpcReply R = Call(W.Api, TEXT("get_cvar"), TEXT(R"({"name": "RS.TEST.T4AAPICVAR"})"));
    TestEqual(FString::Printf(TEXT("get_cvar, any case: the value (%s)"), *Refusal(R)), Str(ResultOf(R), TEXT("value")), FString(TEXT("3")));
    TestEqual(TEXT("...under its registered name"), Str(ResultOf(R), TEXT("name")), FString(Name));

    R = Call(W.Api, TEXT("set_cvar"), FString::Printf(TEXT(R"({"name": "%s", "value": "7"})"), Name));
    TestEqual(FString::Printf(TEXT("set_cvar: the value read back (%s)"), *Refusal(R)), Str(ResultOf(R), TEXT("value")), FString(TEXT("7")));
    TestEqual(TEXT("...and the variable holds it"), CVar->GetInt(), 7);
    TestTrue(TEXT("...set with the console's priority"), (CVar->GetFlags() & ECVF_SetByMask) == ECVF_SetByConsole);
    R = Call(W.Api, TEXT("set_cvar"), FString::Printf(TEXT(R"({"name": "%s", "value": "1.5"})"), Name));
    TestEqual(TEXT("an int variable given 1.5: the reply is what it holds"), Str(ResultOf(R), TEXT("value")), CVar->GetString());
    TestEqual(TEXT("...which is 1"), CVar->GetInt(), 1);

    struct FRefused { const TCHAR* Method; FString Params; const TCHAR* Why; };
    const FRefused Refused[] = {
        { TEXT("get_cvar"), TEXT(R"({"name": "r.ScreenPercentage"})"), TEXT("a variable that is not RS's") },
        { TEXT("set_cvar"), TEXT(R"({"name": "r.ScreenPercentage", "value": "50"})"), TEXT("setting one that is not RS's") },
        { TEXT("get_cvar"), TEXT(R"({"name": "rs.T4a.NoSuchVariable"})"), TEXT("an rs name with no variable") },
        { TEXT("get_cvar"), TEXT(R"({"name": "rs.Thermal.SetTimeOfDay"})"), TEXT("an rs console COMMAND") },
        { TEXT("set_cvar"), FString::Printf(TEXT(R"({"name": "%s", "value": "9"})"), ReadOnlyName), TEXT("a read-only variable") },
    };
    for (const FRefused& C : Refused)
    {
        R = Call(W.Api, C.Method, C.Params);
        TestEqual(FString::Printf(TEXT("%s: -32602, field name"), C.Why), Refusal(R), FString(TEXT("-32602 param_invalid name")));
    }
    TestEqual(TEXT("the read-only variable is unchanged"), ReadOnly->GetInt(), 4);

    CM.UnregisterConsoleObject(Name, false);
    CM.UnregisterConsoleObject(ReadOnlyName, false);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiAbsentParamsAreEmptyTest, "RealisticSensors.Api.Dispatch.AbsentParamsAreEmpty", TestFlags)
bool FRSApiAbsentParamsAreEmptyTest::RunTest(const FString& Parameters)
{
    FApiWorld W;
    if (!W.Ready(*this)) { return false; }
    // A directional light, so attach_sun_driver has something to attach to (else it is -32001).
    AActor* Rig = W.Fx.World->SpawnActor<AActor>();
    if (!TestNotNull(TEXT("the rig actor"), Rig)) { return false; }
    UDirectionalLightComponent* Light = NewObject<UDirectionalLightComponent>(Rig);
    Light->Mobility = EComponentMobility::Movable;
    Rig->SetRootComponent(Light);
    Light->RegisterComponent();

    for (const TCHAR* Method : { TEXT("attach_sun_driver"), TEXT("clear_stage_authoring") })
    {
        const FRpcReply Absent = RealisticSensorsTests::PostRpc(W.Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s"})"), Method));
        TestTrue(FString::Printf(TEXT("%s with params absent: a success reply (%s)"), Method, *Refusal(Absent)),
                 ResultOf(Absent).IsValid());
        const FRpcReply Null = RealisticSensorsTests::PostRpc(W.Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 2, "method": "%s", "params": null})"), Method));
        TestTrue(FString::Printf(TEXT("%s with params null: a success reply (%s)"), Method, *Refusal(Null)),
                 ResultOf(Null).IsValid());
        int32 Code = 0;
        FString Msg;
        const bool bInvoked = W.Api->InvokeMethod(Method, nullptr, Code, Msg).IsValid();
        TestTrue(FString::Printf(TEXT("%s through InvokeMethod with null params: a result (%d %s)"), Method, Code, *Msg), bInvoked);
    }
    // The defaults applied: the first attach added a driver with the class defaults, and the light kept it
    // (clear_stage_authoring keeps a sun rig carrying a driver by class).
    TestNotNull(TEXT("the light's actor carries the driver"), Rig->FindComponentByClass<URsSunDriverComponent>());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
