// ThermalApplyTagTests.cpp — ApplyThermalTagToComponent applies the tag it is given (testbed 2.1i).
//
//   Stage.ApplyThermalTagUsesTagString   UThermalWorldSubsystem::ApplyThermalTagToComponent parses
//                                        TagString itself. It used to append TagString to the owner's
//                                        tags and take the FIRST thermal tag that parsed, so an owner
//                                        carrying its own RS_ThermalDynamic= applied that one and
//                                        returned true — also for a TagString that does not parse.
//                                        Now a TagString that does not parse returns false and changes
//                                        nothing, whatever the owner carries, and the owner's tags are
//                                        left as they were.
//   Stage.ApplyThermalTagRefusesNonFinite
//                                        a temperature or heat generation that Atof reads as not finite
//                                        ("inf", "nan", an overflowing "1e39") is refused with one Error and
//                                        nothing applied (review fix, 2026-11-01). It was written straight to
//                                        CurrentT_bulk_C: a non-finite state the non-finite hold never sees.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Stage;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsStageApplyThermalTagUsesTagStringTest,
    "RealisticSensors.Stage.ApplyThermalTagUsesTagString", TestFlags)

bool FRsStageApplyThermalTagUsesTagStringTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    AActor* Owner = Fx.World->SpawnActor<AActor>();
    check(Owner);
    Owner->Tags.Add(FName(TEXT("RS_ThermalDynamic=40,fast")));   // the owner's own thermal tag
    const TArray<FName> OwnerTags = Owner->Tags;
    UThermalObjectComponent* Comp = NewObject<UThermalObjectComponent>(Owner);
    Owner->AddInstanceComponent(Comp);
    Comp->RegisterComponent();

    TestTrue(TEXT("a held-source tag applies"),
             Subsys->ApplyThermalTagToComponent(TEXT("RS_ThermalSource=75,0"), Comp));
    TestEqual(TEXT("...its temperature, not the owner's 40"), Comp->Temperature_C, 75.0f);
    TestTrue(TEXT("...and its form (a held source skips dynamics)"), Comp->bSkipDynamics);
    TestTrue(TEXT("the owner's tags are as they were"), Owner->Tags == OwnerTags);

    // A thermal tag with no temperature does not parse: refused, nothing changes, although the owner's
    // own tag would parse.
    AddExpectedMessagePlain(TEXT("missing temperature value"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    TestFalse(TEXT("a tag that does not parse is refused"),
              Subsys->ApplyThermalTagToComponent(TEXT("RS_ThermalDynamic="), Comp));
    TestEqual(TEXT("...and the temperature is unchanged"), Comp->Temperature_C, 75.0f);
    TestTrue(TEXT("...and the form is unchanged"), Comp->bSkipDynamics);

    // Not a thermal-object tag at all: refused the same way.
    TestFalse(TEXT("a tag of another family is refused"),
              Subsys->ApplyThermalTagToComponent(TEXT("RS_Seg=Car"), Comp));
    TestEqual(TEXT("...and the temperature is unchanged"), Comp->Temperature_C, 75.0f);
    TestTrue(TEXT("the owner's tags are still as they were"), Owner->Tags == OwnerTags);

    // A dynamic tag applies its own form over the held one.
    TestTrue(TEXT("a dynamic tag applies"),
             Subsys->ApplyThermalTagToComponent(TEXT("RS_ThermalDynamic=12,3600"), Comp));
    TestEqual(TEXT("...its temperature"), Comp->Temperature_C, 12.0f);
    TestFalse(TEXT("...and its form (dynamic)"), Comp->bSkipDynamics);
    return true;
}

// RED (2026-11-01, 885b16c0): "RS_ThermalSource=1e39 is refused" — it applied, Temperature_C inf.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsStageApplyThermalTagRefusesNonFiniteTest,
    "RealisticSensors.Stage.ApplyThermalTagRefusesNonFinite", TestFlags)

bool FRsStageApplyThermalTagRefusesNonFiniteTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    AActor* Owner = Fx.World->SpawnActor<AActor>();
    check(Owner);
    UThermalObjectComponent* Comp = NewObject<UThermalObjectComponent>(Owner);
    Owner->AddInstanceComponent(Comp);
    Comp->RegisterComponent();
    TestTrue(TEXT("a finite tag applies"), Subsys->ApplyThermalTagToComponent(TEXT("RS_ThermalSource=75,0"), Comp));

    const TCHAR* const Bad[] = {
        TEXT("RS_ThermalSource=1e39"), TEXT("RS_ThermalSource=inf"), TEXT("RS_ThermalSource=nan"),
        TEXT("RS_ThermalDynamic=-1e39,fast"), TEXT("RS_ThermalSource=40,1e39"), TEXT("RS_ThermalPhysics=40,inf"),
    };
    AddExpectedMessagePlain(TEXT("is not a finite float"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, UE_ARRAY_COUNT(Bad));
    for (const TCHAR* Tag : Bad)
    {
        TestFalse(FString::Printf(TEXT("%s is refused"), Tag), Subsys->ApplyThermalTagToComponent(Tag, Comp));
        TestEqual(FString::Printf(TEXT("%s: the temperature is unchanged"), Tag), Comp->Temperature_C, 75.0f);
        TestEqual(FString::Printf(TEXT("%s: the live temperature is unchanged"), Tag), Comp->CurrentT_bulk_C, 75.0f);
        TestEqual(FString::Printf(TEXT("%s: the heat generation is unchanged"), Tag), Comp->HeatGenerationRate_W, 0.0f);
        TestTrue(FString::Printf(TEXT("%s: the form is unchanged"), Tag), Comp->bSkipDynamics);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
