// SensorApiExecGateTests.cpp — policy: console exec is the endpoint that turns a config API into RCE
// (review C++ finding 1). Testbed 2.1d C1: OFF by default, and allowed only when enabled in config
// (bEnableConsoleExec) AND an ApiToken is set — no loopback exemption, so what the configured bind
// address says no longer matters. A refusal is -32013 with data {reason: "exec_disabled"}.
//
// Policy, through the /rpc route as a client reads it: the class default is off (and no committed
// config turns it on, since the CDO carries the config); off without a token, off with a token, on
// without a token on a loopback bind, on without a token on any bind: each -32013 exec_disabled, the
// command not run; on with a token, and the request carrying it: a reply.
//
// UnhandledCommandIsAnError: a command GEngine->Exec does not handle (a typo, or a build without
// that console object) is a JSON-RPC error, -32603 with data {reason: "command_not_handled",
// output}, never a success reply; a handled one is a success reply without an `ok` key (it could
// only ever be true). Through the /rpc route, as a client reads it (testbed 2.1d A1).
#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiExecGateTest,
    "RealisticSensors.Api.ExecGate.Policy",
    TestFlags)
bool FRsApiExecGateTest::RunTest(const FString& Parameters)
{
    TestFalse(TEXT("exec is off by default: the class default, which carries EVERY config layer this run read -- a local or Saved "
                   "config that turns exec on fails this test; turn it on for one run with an -ini override instead"),
              GetDefault<USensorApiSubsystem>()->bEnableConsoleExec);

    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }

    // A console variable's name prints its value: a command that is handled, and harmless.
    const FString Body = TEXT(R"({"jsonrpc":"2.0","id":1,"method":"exec_console_command","params":{"command":"rs.Export.Threads"}})");
    RealisticSensorsTests::FRpcHeaders WithToken = RealisticSensorsTests::ClientHeaders();
    WithToken.Add(TEXT("Authorization"), { TEXT("Bearer s3cret") });

    struct FCase { const TCHAR* What; bool bEnabled; const TCHAR* Bind; const TCHAR* Token; };
    const FCase Refused[] = {
        { TEXT("off, no token, loopback"),  false, TEXT("localhost"), TEXT("") },
        { TEXT("off, token"),               false, TEXT("localhost"), TEXT("s3cret") },
        { TEXT("on, no token, loopback"),   true,  TEXT("localhost"), TEXT("") },
        { TEXT("on, no token, 127.0.0.1"),  true,  TEXT("127.0.0.1"), TEXT("") },
        { TEXT("on, no token, any bind"),   true,  TEXT("any"),       TEXT("") },
    };
    for (const FCase& C : Refused)
    {
        Api->bEnableConsoleExec = C.bEnabled;
        Api->HttpBindAddress = C.Bind;
        Api->ApiToken = C.Token;
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(
            Api, Body, Api->ApiToken.IsEmpty() ? RealisticSensorsTests::ClientHeaders() : WithToken);
        TestFalse(FString::Printf(TEXT("%s: no result"), C.What), R.Body.IsValid() && R.Body->HasField(TEXT("result")));
        TestEqual(FString::Printf(TEXT("%s: -32013 (ExecDisabled)"), C.What), R.ErrorCode(), -32013);
        TestEqual(FString::Printf(TEXT("%s: data.reason"), C.What), R.ErrorDataString(TEXT("reason")), FString(TEXT("exec_disabled")));
        TestEqual(FString::Printf(TEXT("%s: no data.field (no param is at fault)"), C.What), R.ErrorDataString(TEXT("field")), FString(TEXT("<absent>")));
        TestTrue(FString::Printf(TEXT("%s: the message names both settings ('%s')"), C.What, *R.ErrorMessage()),
                 R.ErrorMessage().Contains(TEXT("bEnableConsoleExec")) && R.ErrorMessage().Contains(TEXT("ApiToken")));
    }

    Api->bEnableConsoleExec = true;
    Api->HttpBindAddress = TEXT("any");
    Api->ApiToken = TEXT("s3cret");
    const RealisticSensorsTests::FRpcReply Allowed = RealisticSensorsTests::PostRpc(Api, Body, WithToken);
    const TSharedPtr<FJsonObject>* Result = nullptr;
    TestTrue(FString::Printf(TEXT("on + token: a reply (error %d %s)"), Allowed.ErrorCode(), *Allowed.ErrorMessage()),
             Allowed.Body.IsValid() && Allowed.Body->TryGetObjectField(TEXT("result"), Result));
    Api->HttpBindAddress = TEXT("localhost");
    const RealisticSensorsTests::FRpcReply AllowedLoopback = RealisticSensorsTests::PostRpc(Api, Body, WithToken);
    TestTrue(FString::Printf(TEXT("on + token, loopback: a reply (error %d %s)"), AllowedLoopback.ErrorCode(), *AllowedLoopback.ErrorMessage()),
             AllowedLoopback.Body.IsValid() && AllowedLoopback.Body->TryGetObjectField(TEXT("result"), Result));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiExecUnhandledIsErrorTest,
    "RealisticSensors.Api.Exec.UnhandledCommandIsAnError",
    TestFlags)
bool FRsApiExecUnhandledIsErrorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    // The gate open for this world only (enabled + a token, which every request below carries).
    Api->bEnableConsoleExec = true;
    Api->ApiToken = TEXT("s3cret");
    RealisticSensorsTests::FRpcHeaders WithToken = RealisticSensorsTests::ClientHeaders();
    WithToken.Add(TEXT("Authorization"), { TEXT("Bearer s3cret") });

    const RealisticSensorsTests::FRpcReply Bad = RealisticSensorsTests::PostRpc(Api,
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"exec_console_command","params":{"command":"rs.NoSuchCommand_ExecTest 1"}})"), WithToken);
    TestFalse(TEXT("an unhandled command: no result"), Bad.Body.IsValid() && Bad.Body->HasField(TEXT("result")));
    TestEqual(TEXT("...but an internal error: the command ran and nothing handled it"), Bad.ErrorCode(), -32603);
    TestEqual(TEXT("...data.reason"), Bad.ErrorDataString(TEXT("reason")), FString(TEXT("command_not_handled")));
    TestEqual(TEXT("...data.field"), Bad.ErrorDataString(TEXT("field")), FString(TEXT("command")));
    TestTrue(TEXT("...data.output is the command's captured output, a string"),
        Bad.ErrorDataString(TEXT("output")) != TEXT("<absent>"));
    TestTrue(FString::Printf(TEXT("...the message names the command: '%s'"), *Bad.ErrorMessage()),
        Bad.ErrorMessage().Contains(TEXT("rs.NoSuchCommand_ExecTest")));

    // Typing a console variable's name prints its value: handled.
    const RealisticSensorsTests::FRpcReply Good = RealisticSensorsTests::PostRpc(Api,
        TEXT(R"({"jsonrpc":"2.0","id":2,"method":"exec_console_command","params":{"command":"rs.Export.Threads"}})"), WithToken);
    const TSharedPtr<FJsonObject>* Result = nullptr;
    if (!TestTrue(FString::Printf(TEXT("a handled command: a result (error %d %s)"), Good.ErrorCode(), *Good.ErrorMessage()),
        Good.Body.IsValid() && Good.Body->TryGetObjectField(TEXT("result"), Result)))
    {
        return false;
    }
    TestFalse(TEXT("...with no 'ok' key"), (*Result)->HasField(TEXT("ok")));
    TestEqual(TEXT("...echoing the command"), (*Result)->GetStringField(TEXT("command")), FString(TEXT("rs.Export.Threads")));
    TestTrue(FString::Printf(TEXT("...and its output names the variable: '%s'"), *(*Result)->GetStringField(TEXT("output"))),
        (*Result)->GetStringField(TEXT("output")).Contains(TEXT("rs.Export.Threads")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
