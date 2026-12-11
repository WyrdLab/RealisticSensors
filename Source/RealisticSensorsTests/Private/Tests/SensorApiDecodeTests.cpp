// SensorApiDecodeTests.cpp — request-body decode unit tests (no HTTP, no world).
// Review 2026-07-02 C++ finding M6: the body was widened byte-per-char (ANSI),
// mangling any multibyte UTF-8. Worked only because Python json.dumps escapes
// to ASCII by default.
#include "Misc/AutomationTest.h"
#include "Api/SensorApiSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDecodeAsciiTest,
    "RealisticSensors.Api.Decode.Ascii",
    TestFlags)
bool FRsApiDecodeAsciiTest::RunTest(const FString& Parameters)
{
    const ANSICHAR* Src = "{\"jsonrpc\":\"2.0\"}";
    TArray<uint8> Body(reinterpret_cast<const uint8*>(Src), FCStringAnsi::Strlen(Src));
    TestEqual(TEXT("ascii round-trip"),
        USensorApiSubsystem::DecodeRequestBody(Body),
        FString(TEXT("{\"jsonrpc\":\"2.0\"}")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDecodeUtf8Test,
    "RealisticSensors.Api.Decode.Utf8",
    TestFlags)
bool FRsApiDecodeUtf8Test::RunTest(const FString& Parameters)
{
    // "héllo" as UTF-8 bytes: 'h', 0xC3 0xA9 (U+00E9), 'l', 'l', 'o'
    const uint8 Src[] = { 0x68, 0xC3, 0xA9, 0x6C, 0x6C, 0x6F };
    TArray<uint8> Body(Src, UE_ARRAY_COUNT(Src));
    const FString Decoded = USensorApiSubsystem::DecodeRequestBody(Body);
    TestEqual(TEXT("decoded length is 5 chars, not 6 bytes"), Decoded.Len(), 5);
    TestEqual(TEXT("second char is U+00E9"),
        static_cast<uint32>(Decoded[1]), static_cast<uint32>(0x00E9));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiDecodeEmptyTest,
    "RealisticSensors.Api.Decode.Empty",
    TestFlags)
bool FRsApiDecodeEmptyTest::RunTest(const FString& Parameters)
{
    TestEqual(TEXT("empty body -> empty string"),
        USensorApiSubsystem::DecodeRequestBody(TArray<uint8>()).Len(), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
