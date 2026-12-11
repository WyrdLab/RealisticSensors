// PropertyTrackerKeyTests.cpp — the tracked key of a struct field is its FName, one spelling in the
// editor and a packaged build. The old key was
// GetDisplayNameText, editor-only metadata ("Max Speed" in the editor, absent when cooked).
//
// What is fenced: a NATIVE struct's bool `bX` tracks under "bX" — not the display name "X" nor
// "B X" — and a Blueprint struct field's `<Authored>_<N>_<32-hex GUID>` FName strips to the
// authored name through the pure StripUserStructFieldSuffix.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -nop4 \
//     -ExecCmds="Automation RunTests RealisticSensors.PropertyTracker;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestTrackedStruct.h"
#include "Control/PropertyTrackerActor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsPropertyTrackerFieldKeyTest,
    "RealisticSensors.PropertyTracker.FieldKey",
    TestFlags)
bool FRsPropertyTrackerFieldKeyTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    APropertyTrackerActor* Tracker = Fx.World->SpawnActor<APropertyTrackerActor>();
    if (!Tracker) { AddError(TEXT("could not spawn APropertyTrackerActor")); return false; }

    FRsTestTrackedStruct Value;
    Value.bX = true;
    Tracker->SetTrackedStructInternal(TEXT("S"), FRsTestTrackedStruct::StaticStruct(), &Value);
    const TMap<FString, FTrackedValue>& Tracked = Tracker->GetTrackedValues();

    const FTrackedValue* BX = Tracked.Find(TEXT("S.bX"));
    TestNotNull(TEXT("a native bool field bX tracks under its FName 'S.bX'"), BX);
    if (BX)
    {
        TestTrue(TEXT("...as a Bool"), BX->Type == FTrackedValue::EType::Bool);
        TestTrue(TEXT("...with the struct's value"), BX->BoolValue);
    }
    // The display-name spellings the old key produced.
    TestFalse(TEXT("not under the display name 'S.X'"), Tracked.Contains(TEXT("S.X")));
    TestFalse(TEXT("not under the display name 'S.B X'"), Tracked.Contains(TEXT("S.B X")));
    TestTrue(TEXT("MaxSpeed tracks under 'S.MaxSpeed', not 'S.Max Speed'"),
             Tracked.Contains(TEXT("S.MaxSpeed")) && !Tracked.Contains(TEXT("S.Max Speed")));

    // The key function directly, on the native struct's own property.
    const FProperty* BXProp = FRsTestTrackedStruct::StaticStruct()->FindPropertyByName(TEXT("bX"));
    TestNotNull(TEXT("reflection finds bX"), BXProp);
    if (BXProp)
    {
        TestEqual(TEXT("MakeTrackedFieldKey(native, bX) == 'bX'"),
                  APropertyTrackerActor::MakeTrackedFieldKey(FRsTestTrackedStruct::StaticStruct(), BXProp),
                  FString(TEXT("bX")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsPropertyTrackerStripSuffixTest,
    "RealisticSensors.PropertyTracker.StripUserStructFieldSuffix",
    TestFlags)
bool FRsPropertyTrackerStripSuffixTest::RunTest(const FString& Parameters)
{
    const FString Guid = TEXT("0123456789ABCDEF0123456789ABCDEF");   // 32 hex characters
    TestEqual(TEXT("'Name_12_<guid>' -> 'Name'"),
              APropertyTrackerActor::StripUserStructFieldSuffix(TEXT("Name_12_") + Guid), FString(TEXT("Name")));
    TestEqual(TEXT("an underscore in the authored name survives: 'Engine_Temp_3_<guid>' -> 'Engine_Temp'"),
              APropertyTrackerActor::StripUserStructFieldSuffix(TEXT("Engine_Temp_3_") + Guid), FString(TEXT("Engine_Temp")));
    TestEqual(TEXT("a name too short to carry the suffix is unchanged"),
              APropertyTrackerActor::StripUserStructFieldSuffix(TEXT("bX")), FString(TEXT("bX")));
    TestEqual(TEXT("a long native-looking name with no counter underscore is unchanged"),
              APropertyTrackerActor::StripUserStructFieldSuffix(TEXT("NoUnderscoreAtAll") + Guid), FString(TEXT("NoUnderscoreAtAll") + Guid));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
