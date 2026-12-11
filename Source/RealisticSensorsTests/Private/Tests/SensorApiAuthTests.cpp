// SensorApiAuthTests.cpp — bearer-token check, no HTTP listener needed.
#include "Misc/AutomationTest.h"
#include "Api/SensorApiSubsystem.h"
#include "HttpServerRequest.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiAuthTest,
    "RealisticSensors.Api.Auth.BearerToken",
    TestFlags)
bool FRsApiAuthTest::RunTest(const FString& Parameters)
{
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    FHttpServerRequest Request;

    // Empty token -> everything authorized.
    Sub->ApiToken = TEXT("");
    TestTrue(TEXT("no token configured -> authorized"), Sub->IsAuthorized(Request));

    // Token set, no header -> denied.
    Sub->ApiToken = TEXT("s3cret");
    TestFalse(TEXT("token set, no header -> denied"), Sub->IsAuthorized(Request));

    // Wrong value -> denied.
    Request.Headers.Add(TEXT("Authorization"), { TEXT("Bearer wrong") });
    TestFalse(TEXT("wrong token -> denied"), Sub->IsAuthorized(Request));

    // Correct value -> authorized (case-insensitive header name).
    Request.Headers.Reset();
    Request.Headers.Add(TEXT("authorization"), { TEXT("Bearer s3cret") });
    TestTrue(TEXT("correct token, lowercase header -> authorized"), Sub->IsAuthorized(Request));

    // The token is compared case-sensitively (FString's operator== ignores case: "s3cRet" passed).
    Request.Headers.Reset();
    Request.Headers.Add(TEXT("Authorization"), { TEXT("Bearer s3cRet") });
    TestFalse(TEXT("the token with one letter's case flipped -> denied"), Sub->IsAuthorized(Request));

    // A prefix of the token, and the token with more after it -> denied.
    Request.Headers.Reset();
    Request.Headers.Add(TEXT("Authorization"), { TEXT("Bearer s3cre") });
    TestFalse(TEXT("a prefix of the token -> denied"), Sub->IsAuthorized(Request));
    Request.Headers.Reset();
    Request.Headers.Add(TEXT("Authorization"), { TEXT("Bearer s3cretX") });
    TestFalse(TEXT("the token with a character after it -> denied"), Sub->IsAuthorized(Request));

    // The scheme word is case-insensitive (RFC 7235 section 2.1), as it was.
    Request.Headers.Reset();
    Request.Headers.Add(TEXT("Authorization"), { TEXT("bearer s3cret") });
    TestTrue(TEXT("the right token under a lowercase scheme word -> authorized"), Sub->IsAuthorized(Request));

    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
