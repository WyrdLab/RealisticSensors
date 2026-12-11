// SensorApiMethodNameTests.cpp — a JSON-RPC method name is matched WITH case (owner, testbed 2.1i).
//
//   Api.Dispatch.MethodNamesMatchCase   a name that differs from a registered one only in case is
//                                       an unknown method: -32601 method_not_found, through the
//                                       dispatch (InvokeMethod) and on the wire (the /rpc route),
//                                       for a probe registry and the real one; the exact name still
//                                       dispatches. The schema's lookup matches with case too: a
//                                       registered method the schema declares only in another case
//                                       has no schema (-32603 schema_unavailable), never another
//                                       entry's checks. Two names that differ only in case are two
//                                       methods, and GetRegisteredMethodNames sorts them by
//                                       character code (upper case first).
//
// Before: the registry was a TMap keyed by FString and the schema an FJsonObject, both ignoring
// case, so "Start_Recording" dispatched start_recording, and re-registering "PROBE" replaced "probe".
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.Dispatch;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Dom/JsonObject.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 MethodNotFound = -32601;
    constexpr int32 InternalError = -32603;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDispatchMethodNamesMatchCaseTest,
    "RealisticSensors.Api.Dispatch.MethodNamesMatchCase",
    TestFlags)
bool FRsApiDispatchMethodNamesMatchCaseTest::RunTest(const FString& Parameters)
{
    // ---- a probe registry ----
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    int32 Calls = 0;
    auto Handler = [&Calls](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        ++Calls;
        return MakeShared<FJsonObject>();
    };
    Sub->RegisterMethod(TEXT("probe"), Handler);
    Sub->RegisterMethod(TEXT("cased"), Handler);
    // The schema declares "probe" exactly, and "cased" only as "Cased".
    if (!TestTrue(TEXT("the probe schema loads"), RealisticSensorsTests::LoadTestSchema(Sub,
        TEXT(R"("probe": {"params": {"type": "object", "properties": {}, "additionalProperties": false}},)")
        TEXT(R"("Cased": {"params": {"type": "object", "properties": {}, "additionalProperties": false}})"))))
    {
        return false;
    }

    int32 Code = 0;
    FString Msg;
    // Call first, then describe: the order a function's arguments are evaluated in is unspecified.
    const bool bExact = Sub->InvokeMethod(TEXT("probe"), nullptr, Code, Msg).IsValid();
    TestTrue(FString::Printf(TEXT("the exact name dispatches (%d %s)"), Code, *Msg), bExact);
    TestEqual(TEXT("...and the handler ran"), Calls, 1);

    TestFalse(TEXT("\"Probe\" is not \"probe\""), Sub->InvokeMethod(TEXT("Probe"), nullptr, Code, Msg).IsValid());
    TestEqual(TEXT("...it is an unknown method: -32601"), Code, MethodNotFound);
    TestEqual(TEXT("...with the dispatcher's message"), Msg, FString(TEXT("Method 'Probe' not found")));
    TestEqual(TEXT("...and the handler did NOT run"), Calls, 1);

    TestFalse(TEXT("a registered method the schema declares only in another case is not dispatched"),
        Sub->InvokeMethod(TEXT("cased"), nullptr, Code, Msg).IsValid());
    TestEqual(TEXT("...-32603: the schema has no entry for it"), Code, InternalError);
    TestTrue(FString::Printf(TEXT("...schema_unavailable's message (got: %s)"), *Msg),
        Msg.StartsWith(TEXT("cased: the server has no schema for this method")));
    TestEqual(TEXT("...and the handler did NOT run"), Calls, 1);

    // On the wire: the same refusal, with the server's usual reason.
    const RealisticSensorsTests::FRpcReply Wire = RealisticSensorsTests::PostRpc(Sub,
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"PROBE","params":{}})"));
    TestEqual(TEXT("on the wire: \"PROBE\" is -32601"), Wire.ErrorCode(), MethodNotFound);
    TestEqual(TEXT("on the wire: data.reason is method_not_found"), Wire.ErrorDataString(TEXT("reason")), FString(TEXT("method_not_found")));
    TestEqual(TEXT("...and the handler did NOT run"), Calls, 1);

    // Two names that differ only in case are two methods, sorted by character code.
    Sub->RegisterMethod(TEXT("PROBE"), Handler);
    Sub->RegisterMethod(TEXT("b_method"), Handler);
    TestEqual(TEXT("\"PROBE\" beside \"probe\" is a fourth method, not a replacement"), Sub->GetRegisteredMethodCount(), 4);
    TestEqual(TEXT("GetRegisteredMethodNames sorts with case (upper case before lower)"),
        FString::Join(Sub->GetRegisteredMethodNames(), TEXT(",")), FString(TEXT("PROBE,b_method,cased,probe")));

    // ---- the real registry ----
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    const bool bRealExact = Api->InvokeMethod(TEXT("get_world_status"), nullptr, Code, Msg).IsValid();
    TestTrue(FString::Printf(TEXT("the real get_world_status dispatches (%d %s)"), Code, *Msg), bRealExact);
    TestFalse(TEXT("\"Get_World_Status\" is refused"), Api->InvokeMethod(TEXT("Get_World_Status"), nullptr, Code, Msg).IsValid());
    TestEqual(TEXT("...as an unknown method"), Code, MethodNotFound);
    const RealisticSensorsTests::FRpcReply Real = RealisticSensorsTests::PostRpc(Api,
        TEXT(R"({"jsonrpc":"2.0","id":2,"method":"Start_Recording","params":{}})"));
    TestEqual(TEXT("on the wire: \"Start_Recording\" is -32601"), Real.ErrorCode(), MethodNotFound);
    TestEqual(TEXT("...data.reason method_not_found"), Real.ErrorDataString(TEXT("reason")), FString(TEXT("method_not_found")));
    for (const FString& Name : Api->GetRegisteredMethodNames())
    {
        TestEqual(FString::Printf(TEXT("every registered name is lower case: %s"), *Name), Name, Name.ToLower());
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
