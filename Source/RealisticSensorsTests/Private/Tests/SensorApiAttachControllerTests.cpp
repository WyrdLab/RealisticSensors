// SensorApiAttachControllerTests.cpp — attach_controller's name (testbed 2.1d D4/D-1, RS ADR-0044):
// `name` is required, and a second call with a name already in use on the actor returns THAT
// controller when every setting it asks for is the one the controller holds, and is refused when
// one differs. Returning the old controller for a call that asked for another tick policy or rate
// would ignore the request without a word (a silent substitution).
//
//   Api.AttachController.SameNameSameSettings  the second call succeeds with the same controller_id,
//                                              and no second controller is made; a rate that
//                                              stores as the same interval is the same setting
//   Api.AttachController.SameNameOtherSettings each differing setting (tick_policy, capture_rate_hz,
//                                              output_path, auto_start) is -32006 with data
//                                              {reason: "controller_settings_differ", field}, and
//                                              the controller is left as it was; a name held by a
//                                              component that is not a controller stays name_in_use
//   Api.AttachController.NameRequired          no name, or an empty one, is refused by the params
//                                              check (-32602, field "name"); nothing is made
//   Api.AttachController.AutoControllerByName  the controller attach_sensor makes (ensure_controller) is
//                                              returned by attach_controller with its name and default
//                                              settings: its class-default interval is the one 30 Hz
//                                              stores (it was 0.033333f, read back as 30.0003 Hz, and
//                                              the call was refused controller_settings_differ)
//   Api.NoneNameRefused                        a name that is "None" in any case (the engine's
//                                              NAME_None, which names no component: the engine picked
//                                              one and each retry made another) is -32602 with field
//                                              "name" for attach_controller and attach_sensor; nothing
//                                              is made
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.AttachController;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorController.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterface.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** attach_controller on the wire, params `{"actor_id": <Host>, <Rest>}`. */
    RealisticSensorsTests::FRpcReply AttachController(USensorApiSubsystem* Api, const AActor* Host, const TCHAR* Rest)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "attach_controller", "params": {"actor_id": "%s"%s%s}})"),
            *Host->GetName(), *Rest ? TEXT(", ") : TEXT(""), Rest));
    }

    /** The reply's result.controller_id, or "<none>". */
    FString ControllerIdOf(const RealisticSensorsTests::FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        FString Id = TEXT("<none>");
        if (R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)) { (*Result)->TryGetStringField(TEXT("controller_id"), Id); }
        return Id;
    }

    int32 ControllersOn(const AActor* Host)
    {
        TArray<USensorController*> Controllers;
        Host->GetComponents(Controllers);
        int32 N = 0;
        for (const USensorController* C : Controllers) { N += IsValid(C) ? 1 : 0; }
        return N;
    }

    /** The settings every case below starts from (auto_start false: nothing captures). */
    const TCHAR* const FirstCall =
        TEXT(R"("name": "Ctl", "tick_policy": "FixedInterval", "capture_rate_hz": 10, "output_path": "RealisticSensorsTests/AttachController", "auto_start": false)");
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiAttachControllerSameSettingsTest,
    "RealisticSensors.Api.AttachController.SameNameSameSettings", TestFlags)

bool FRSApiAttachControllerSameSettingsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AActor>();
    if (!TestNotNull(TEXT("the host spawned"), Host)) { return false; }

    const RealisticSensorsTests::FRpcReply First = AttachController(Api, Host, FirstCall);
    const FString Id = ControllerIdOf(First);
    if (!TestEqual(FString::Printf(TEXT("the first call makes the controller (%d %s)"), First.ErrorCode(), *First.ErrorMessage()),
        Id, Host->GetName() + TEXT("::Ctl")))
    {
        return false;
    }

    // The same call again — a client retry — and the same settings spelled another way: an enum in another
    // case, a rate that stores as the same float interval (10 Hz and 10.000000001 Hz are one float).
    const TCHAR* Same[] = {
        FirstCall,
        TEXT(R"("name": "Ctl", "tick_policy": "fixedinterval", "capture_rate_hz": 10.000000001, "output_path": "RealisticSensorsTests/AttachController", "auto_start": false)"),
    };
    for (const TCHAR* Rest : Same)
    {
        const RealisticSensorsTests::FRpcReply R = AttachController(Api, Host, Rest);
        TestEqual(FString::Printf(TEXT("%s: the same controller_id (%d %s)"), Rest, R.ErrorCode(), *R.ErrorMessage()), ControllerIdOf(R), Id);
    }
    TestEqual(TEXT("no second controller was made"), ControllersOn(Host), 1);

    // The rate is compared as the interval it stores, not as a rate read back from it: 30 Hz reads back as
    // 1 / (1/30 as a float), which is not 30, and two rates above 1000 Hz both store the shortest interval
    // StartCapturing accepts. Each pair is one setting.
    struct FPair { const TCHAR* Name; const TCHAR* First; const TCHAR* Second; };
    const FPair Pairs[] = {
        { TEXT("Ctl30"),   TEXT("30"),   TEXT("30") },
        { TEXT("CtlFast"), TEXT("2000"), TEXT("5000") },
    };
    for (const FPair& P : Pairs)
    {
        const FString Rest1 = FString::Printf(TEXT(R"("name": "%s", "tick_policy": "FixedInterval", "capture_rate_hz": %s, "auto_start": false)"), P.Name, P.First);
        const FString Rest2 = FString::Printf(TEXT(R"("name": "%s", "tick_policy": "FixedInterval", "capture_rate_hz": %s, "auto_start": false)"), P.Name, P.Second);
        const RealisticSensorsTests::FRpcReply R1 = AttachController(Api, Host, *Rest1);
        const RealisticSensorsTests::FRpcReply R2 = AttachController(Api, Host, *Rest2);
        TestEqual(FString::Printf(TEXT("%s: made at %s Hz (%d %s)"), P.Name, P.First, R1.ErrorCode(), *R1.ErrorMessage()),
            ControllerIdOf(R1), Host->GetName() + TEXT("::") + P.Name);
        TestEqual(FString::Printf(TEXT("%s: %s Hz returns it (%d %s)"), P.Name, P.Second, R2.ErrorCode(), *R2.ErrorMessage()),
            ControllerIdOf(R2), ControllerIdOf(R1));
    }
    TestEqual(TEXT("one controller per name"), ControllersOn(Host), 3);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiAttachControllerOtherSettingsTest,
    "RealisticSensors.Api.AttachController.SameNameOtherSettings", TestFlags)

bool FRSApiAttachControllerOtherSettingsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // its root component holds a name too
    if (!TestNotNull(TEXT("the host spawned"), Host)) { return false; }

    const RealisticSensorsTests::FRpcReply First = AttachController(Api, Host, FirstCall);
    if (!TestEqual(FString::Printf(TEXT("the first call makes the controller (%d %s)"), First.ErrorCode(), *First.ErrorMessage()),
        ControllerIdOf(First), Host->GetName() + TEXT("::Ctl")))
    {
        return false;
    }
    USensorController* Ctl = nullptr;
    {
        TArray<USensorController*> Controllers;
        Host->GetComponents(Controllers);
        Ctl = Controllers.Num() == 1 ? Controllers[0] : nullptr;
    }
    if (!TestNotNull(TEXT("one controller on the host"), Ctl)) { return false; }
    const float IntervalBefore = Ctl->CaptureInterval;

    struct FCase { const TCHAR* Rest; const TCHAR* Field; };
    const FCase Cases[] = {
        // An absent setting is its schema default, and the default differs from what the controller holds.
        { TEXT(R"("name": "Ctl", "capture_rate_hz": 10, "output_path": "RealisticSensorsTests/AttachController", "auto_start": false)"), TEXT("tick_policy") },
        { TEXT(R"("name": "Ctl", "tick_policy": "FixedInterval", "capture_rate_hz": 20, "output_path": "RealisticSensorsTests/AttachController", "auto_start": false)"), TEXT("capture_rate_hz") },
        { TEXT(R"("name": "Ctl", "tick_policy": "FixedInterval", "capture_rate_hz": 10, "output_path": "RealisticSensorsTests/Elsewhere", "auto_start": false)"), TEXT("output_path") },
        { TEXT(R"("name": "Ctl", "tick_policy": "FixedInterval", "capture_rate_hz": 10, "output_path": "RealisticSensorsTests/AttachController", "auto_start": true)"), TEXT("auto_start") },
        // Two differ: the field is the first, in the schema's order.
        { TEXT(R"("name": "Ctl", "tick_policy": "Manual", "capture_rate_hz": 20)"), TEXT("tick_policy") },
    };
    for (const FCase& C : Cases)
    {
        const RealisticSensorsTests::FRpcReply R = AttachController(Api, Host, C.Rest);
        TestEqual(FString::Printf(TEXT("%s: -32006 (%s)"), C.Field, *R.ErrorMessage()), R.ErrorCode(), -32006);
        TestEqual(FString::Printf(TEXT("%s: data.reason"), C.Field), R.ErrorDataString(TEXT("reason")), FString(TEXT("controller_settings_differ")));
        TestEqual(FString::Printf(TEXT("%s: data.field names the setting"), C.Field), R.ErrorDataString(TEXT("field")), FString(C.Field));
    }
    TestTrue(TEXT("the controller is as it was: FixedInterval"), Ctl->TickPolicy == ESensorTickPolicy::FixedInterval);
    TestEqual(TEXT("...its interval"), Ctl->CaptureInterval, IntervalBefore);
    // The controller holds the folder attach_controller resolved (under the output roots, testbed 2.3).
    TestEqual(TEXT("...its output path"), Ctl->OutputPath,
        FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/AttachController")));
    TestFalse(TEXT("...not auto-starting, not capturing"), Ctl->bAutoStart || Ctl->IsCapturing());
    TestEqual(TEXT("no second controller was made"), ControllersOn(Host), 1);

    // A name another kind of component holds is not a controller to return: name_in_use, as before.
    const FString RootName = Host->GetRootComponent() ? Host->GetRootComponent()->GetName() : FString(TEXT("<no root>"));
    const RealisticSensorsTests::FRpcReply Taken = AttachController(Api, Host,
        *FString::Printf(TEXT(R"("name": "%s", "auto_start": false)"), *RootName));
    TestEqual(FString::Printf(TEXT("the root component's name: -32006 (%s)"), *Taken.ErrorMessage()), Taken.ErrorCode(), -32006);
    TestEqual(TEXT("...name_in_use"), Taken.ErrorDataString(TEXT("reason")), FString(TEXT("name_in_use")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiAttachControllerNameRequiredTest,
    "RealisticSensors.Api.AttachController.NameRequired", TestFlags)

bool FRSApiAttachControllerNameRequiredTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AActor>();
    if (!TestNotNull(TEXT("the host spawned"), Host)) { return false; }

    struct FCase { const TCHAR* What; const TCHAR* Rest; const TCHAR* Reason; };
    const FCase Cases[] = {
        { TEXT("no name"),    TEXT(R"("auto_start": false)"),             TEXT("param_missing") },
        { TEXT("empty name"), TEXT(R"("name": "", "auto_start": false)"), TEXT("param_invalid") },
    };
    for (const FCase& C : Cases)
    {
        const RealisticSensorsTests::FRpcReply R = AttachController(Api, Host, C.Rest);
        TestEqual(FString::Printf(TEXT("%s: -32602 (%s)"), C.What, *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(FString::Printf(TEXT("%s: data.reason"), C.What), R.ErrorDataString(TEXT("reason")), FString(C.Reason));
        TestEqual(FString::Printf(TEXT("%s: data.field"), C.What), R.ErrorDataString(TEXT("field")), FString(TEXT("name")));
    }
    TestEqual(TEXT("no controller was made"), ControllersOn(Host), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiAttachControllerAutoControllerByNameTest,
    "RealisticSensors.Api.AttachController.AutoControllerByName", TestFlags)

bool FRSApiAttachControllerAutoControllerByNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    // The auto-made controller writes under ITS default output root (Saved/RealisticSensors), in a folder
    // named for its host: a name of this test's own, removed at the end.
    FActorSpawnParameters SpawnParams;
    SpawnParams.Name = TEXT("RsTest_AutoControllerHost");
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>(SpawnParams);   // attach needs a root component
    if (!TestNotNull(TEXT("the host spawned"), Host)) { return false; }
    const FString HostDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("RealisticSensors"), Host->GetName());

    // A Group sensor with ensure_controller (the default): attach_sensor makes the controller, with the
    // class defaults, and names it in the reply.
    const RealisticSensorsTests::FRpcReply Attached = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "attach_sensor", "params": {"actor_id": "%s", "type_name": "IMUSensor", "name": "Imu", "control_mode": "Group"}})"),
        *Host->GetName()));
    const FString AutoId = ControllerIdOf(Attached);
    FString HostPart, CtlName;
    if (TestTrue(FString::Printf(TEXT("attach_sensor made a controller (%s; %d %s)"), *AutoId, Attached.ErrorCode(), *Attached.ErrorMessage()),
        AutoId.Split(TEXT("::"), &HostPart, &CtlName)))
    {
        // attach_controller with that name and nothing else: every setting at its default, which is
        // what the auto-made controller holds — so it is THAT controller, not a refusal.
        const RealisticSensorsTests::FRpcReply Again = AttachController(Api, Host,
            *FString::Printf(TEXT(R"("name": "%s")"), *CtlName));
        TestEqual(FString::Printf(TEXT("the same controller_id (%d %s)"), Again.ErrorCode(), *Again.ErrorMessage()),
            ControllerIdOf(Again), AutoId);
        TestEqual(TEXT("no second controller was made"), ControllersOn(Host), 1);
    }

    TArray<USensorController*> Controllers;
    Host->GetComponents(Controllers);
    for (USensorController* C : Controllers) { C->StopCapturing(); }
    FSensorExportUtils::FlushPendingExports(5.0f);
    IFileManager::Get().DeleteDirectory(*HostDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiNoneNameRefusedTest,
    "RealisticSensors.Api.NoneNameRefused", TestFlags)

bool FRSApiNoneNameRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach_sensor needs a root component
    if (!TestNotNull(TEXT("the host spawned"), Host)) { return false; }

    for (const TCHAR* None : { TEXT("None"), TEXT("none"), TEXT("NONE") })
    {
        // Twice each: a retry made a second auto-named component.
        for (int32 Try = 0; Try < 2; ++Try)
        {
            const RealisticSensorsTests::FRpcReply C = AttachController(Api, Host,
                *FString::Printf(TEXT(R"("name": "%s", "auto_start": false)"), None));
            TestEqual(FString::Printf(TEXT("attach_controller '%s': -32602 (%s)"), None, *C.ErrorMessage()), C.ErrorCode(), -32602);
            TestEqual(FString::Printf(TEXT("attach_controller '%s': data.reason"), None), C.ErrorDataString(TEXT("reason")), FString(TEXT("param_invalid")));
            TestEqual(FString::Printf(TEXT("attach_controller '%s': data.field"), None), C.ErrorDataString(TEXT("field")), FString(TEXT("name")));

            const RealisticSensorsTests::FRpcReply S = RealisticSensorsTests::PostRpc(Api, FString::Printf(
                TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "attach_sensor", "params": {"actor_id": "%s", "type_name": "IMUSensor", "name": "%s", "control_mode": "Manual", "ensure_controller": false}})"),
                *Host->GetName(), None));
            TestEqual(FString::Printf(TEXT("attach_sensor '%s': -32602 (%s)"), None, *S.ErrorMessage()), S.ErrorCode(), -32602);
            TestEqual(FString::Printf(TEXT("attach_sensor '%s': data.reason"), None), S.ErrorDataString(TEXT("reason")), FString(TEXT("param_invalid")));
            TestEqual(FString::Printf(TEXT("attach_sensor '%s': data.field"), None), S.ErrorDataString(TEXT("field")), FString(TEXT("name")));
        }
    }
    TestEqual(TEXT("no controller was made"), ControllersOn(Host), 0);
    TestEqual(TEXT("no sensor was made"), Host->GetComponentsByInterface(USensorInterface::StaticClass()).Num(), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
