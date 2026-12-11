// RsTagParseTests.cpp — the RS_ actor-tag grammar.
//
// ONE splitter, FSensorExportUtils::ParseRsTag, is the only thing in the plugin that
// knows how an RS_ tag separates its key from its value. Owner decision 2026-09-01:
// "= and : should both be accepted for tagging" — so every reader accepts both, and
// this file is where that is nailed down. If a case here goes red, some tag the owner
// authored in a map stopped resolving; that failure is otherwise SILENT (an unmatched
// tag is simply skipped, no log), which is why it is a test and not a comment.
//
// Also covers the two helpers built on the same grammar: GetRsTagKey (the WRITE
// side — which key a caller's tag claims, used by set_actor_tags' replace rule)
// and IsMalformedRsTag (the shapes that LOOK like a key and resolve to nothing,
// which the RS_Name readers warn about instead of degrading to an FName).

#include "Misc/AutomationTest.h"
#include "Core/SensorExportUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsTagParseTest,
    "RealisticSensors.Core.RsTagParse",
    TestFlags)
bool FRsTagParseTest::RunTest(const FString& Parameters)
{
    FString Value;

    // --- Both separators, same key ---
    Value.Reset();
    TestTrue(TEXT("'=' separates"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Name=BP_Truck")), TEXT("RS_Name"), Value));
    TestEqual(TEXT("'=' value"), Value, TEXT("BP_Truck"));

    Value.Reset();
    TestTrue(TEXT("':' separates"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Name:BP_Car")), TEXT("RS_Name"), Value));
    TestEqual(TEXT("':' value"), Value, TEXT("BP_Car"));

    // --- Key is case-insensitive ---
    Value.Reset();
    TestTrue(TEXT("tag case ignored"), FSensorExportUtils::ParseRsTag(FString(TEXT("rs_name:Lower")), TEXT("RS_Name"), Value));
    TestEqual(TEXT("tag case value"), Value, TEXT("Lower"));

    Value.Reset();
    TestTrue(TEXT("key case ignored"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Seg=Car")), TEXT("rs_seg"), Value));
    TestEqual(TEXT("key case value"), Value, TEXT("Car"));

    // --- Key may be given WITH a trailing separator (every configured prefix is) ---
    Value.Reset();
    TestTrue(TEXT("key with '='"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Seg=Car")), TEXT("RS_Seg="), Value));
    TestEqual(TEXT("key with '=' value"), Value, TEXT("Car"));

    Value.Reset();
    TestTrue(TEXT("key with '=' vs ':' tag"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Seg:Car")), TEXT("RS_Seg="), Value));
    TestEqual(TEXT("key with '=' vs ':' value"), Value, TEXT("Car"));

    Value.Reset();
    TestTrue(TEXT("key with ':'"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Name=X")), TEXT("RS_Name:"), Value));
    TestEqual(TEXT("key with ':' value"), Value, TEXT("X"));

    // --- No separator is not a match ---
    Value.Reset();
    TestFalse(TEXT("bare key, no separator"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Name")), TEXT("RS_Name"), Value));
    TestFalse(TEXT("no separator, has text"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_NameBP_Truck")), TEXT("RS_Name"), Value));

    // --- A key must be FOLLOWED by a separator: the prefix-swallow trap ---
    // Without this, "RS_Thermal" matches "RS_ThermalTex=/Game/T_Rust" and a texture
    // path is handed to the temperature parser.
    TestFalse(TEXT("RS_ThermalTex= is not RS_Thermal"),
        FSensorExportUtils::ParseRsTag(FString(TEXT("RS_ThermalTex=/Game/T_Rust")), TEXT("RS_Thermal"), Value));
    TestFalse(TEXT("RS_ThermalTexPattern= is not RS_ThermalTex"),
        FSensorExportUtils::ParseRsTag(FString(TEXT("RS_ThermalTexPattern=/Game/T,0,1")), TEXT("RS_ThermalTex"), Value));
    Value.Reset();
    TestTrue(TEXT("RS_Thermal= still matches RS_Thermal"),
        FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Thermal=45.0")), TEXT("RS_Thermal="), Value));
    TestEqual(TEXT("RS_Thermal= value"), Value, TEXT("45.0"));

    // --- Empty value: a match with an empty string, not a failure ---
    Value = TEXT("stale");
    TestTrue(TEXT("empty value matches"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Seg=")), TEXT("RS_Seg"), Value));
    TestEqual(TEXT("empty value is empty"), Value, TEXT(""));

    // --- The value may itself contain separators (only the FIRST one splits) ---
    Value.Reset();
    TestTrue(TEXT("value with ':'"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Name=Vehicle:run1")), TEXT("RS_Name"), Value));
    TestEqual(TEXT("value with ':' kept whole"), Value, TEXT("Vehicle:run1"));

    Value.Reset();
    TestTrue(TEXT("value with '='"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Thermal:45,eps=0.3")), TEXT("RS_Thermal="), Value));
    TestEqual(TEXT("value with '=' kept whole"), Value, TEXT("45,eps=0.3"));

    // --- Whitespace is trimmed off the tag and the value ---
    Value.Reset();
    TestTrue(TEXT("whitespace tolerated"), FSensorExportUtils::ParseRsTag(FString(TEXT("  RS_Seg= Car  ")), TEXT("RS_Seg"), Value));
    TestEqual(TEXT("whitespace value"), Value, TEXT("Car"));

    // --- Non-matching key ---
    TestFalse(TEXT("different key"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Seg=Car")), TEXT("RS_Name"), Value));
    TestFalse(TEXT("empty key never matches"), FSensorExportUtils::ParseRsTag(FString(TEXT("RS_Seg=Car")), TEXT("="), Value));

    // --- FName overload and the predicate agree with the string form ---
    Value.Reset();
    TestTrue(TEXT("FName overload"), FSensorExportUtils::ParseRsTag(FName(TEXT("RS_Name=FromFName")), TEXT("RS_Name"), Value));
    TestEqual(TEXT("FName overload value"), Value, TEXT("FromFName"));

    TestTrue(TEXT("IsRsTagKey true"), FSensorExportUtils::IsRsTagKey(TEXT("RS_Name=X"), TEXT("RS_Name:")));
    TestFalse(TEXT("IsRsTagKey false"), FSensorExportUtils::IsRsTagKey(TEXT("RS_NameX"), TEXT("RS_Name")));

    // --- GetRsTagKey: the WRITE side (set_actor_tags' replace rule) ---
    // Both separators cut at the same place, the FIRST one wins, a separator-less
    // tag is its own key, leading whitespace is trimmed, and the key's own case is
    // PRESERVED (callers compare it case-insensitively).
    TestEqual(TEXT("key of '='"),        FSensorExportUtils::GetRsTagKey(TEXT("RS_Thermal=45")),      TEXT("RS_Thermal"));
    TestEqual(TEXT("key of ':'"),        FSensorExportUtils::GetRsTagKey(TEXT("RS_Name:BP_Car")),     TEXT("RS_Name"));
    TestEqual(TEXT("first sep wins"),    FSensorExportUtils::GetRsTagKey(TEXT("RS_Name=Vehicle:r1")), TEXT("RS_Name"));
    TestEqual(TEXT("first sep wins 2"),  FSensorExportUtils::GetRsTagKey(TEXT("RS_Name:Vehicle=r1")), TEXT("RS_Name"));
    TestEqual(TEXT("no separator"),      FSensorExportUtils::GetRsTagKey(TEXT("RS_Track")),           TEXT("RS_Track"));
    TestEqual(TEXT("leading space"),     FSensorExportUtils::GetRsTagKey(TEXT("   RS_Seg=Car  ")),    TEXT("RS_Seg"));
    TestEqual(TEXT("case preserved"),    FSensorExportUtils::GetRsTagKey(TEXT("rs_NaMe=X")),          TEXT("rs_NaMe"));
    TestEqual(TEXT("empty key"),         FSensorExportUtils::GetRsTagKey(TEXT("=orphan")),            TEXT(""));

    // --- IsMalformedRsTag: the three shapes that must NOT degrade silently ---
    // Each of these looked like an identity claim and resolved to nothing; the
    // sensor logs once per actor rather than falling back to the FName in silence.
    TestTrue(TEXT("malformed: bare key"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Name"), TEXT("RS_Name")));
    TestTrue(TEXT("malformed: space before separator"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Name =X"), TEXT("RS_Name")));
    TestTrue(TEXT("malformed: no separator at all"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_NameX"), TEXT("RS_Name")));
    TestTrue(TEXT("malformed: empty value"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Name="), TEXT("RS_Name")));
    TestTrue(TEXT("malformed: empty value, ':'"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Name:   "), TEXT("RS_Name")));
    // ... and the shapes that are FINE, so the warning cannot cry wolf.
    TestFalse(TEXT("well-formed '=' is not malformed"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Name=X"), TEXT("RS_Name")));
    TestFalse(TEXT("well-formed ':' is not malformed"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Name:X"), TEXT("RS_Name")));
    TestFalse(TEXT("an unrelated tag is not malformed"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Seg=Car"), TEXT("RS_Name")));
    TestFalse(TEXT("empty key never reports malformed"),
        FSensorExportUtils::IsMalformedRsTag(TEXT("RS_Name"), TEXT("=")));

    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
