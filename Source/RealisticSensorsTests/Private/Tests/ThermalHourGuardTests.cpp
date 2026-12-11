// ThermalHourGuardTests.cpp — the thermal clock refuses a non-finite hour and wraps into [0,24)
// (testbed 2.1i).
//
//   Thermal.Hour.SetRefusesNonFinite     SetTimeOfDayHours(NaN / ±inf) is refused: a Warning, false, the
//                                        clock keeps its hour and OnTimeOfDayChanged is not broadcast. The
//                                        wrap used to turn it into a NaN hour, stored and broadcast.
//   Thermal.Hour.SpinupRefusesNonFinite  DiurnalSpinup with a non-finite FromHour or TargetHour is refused
//                                        (Refusal set, an Error) before anything changes: the clock, the
//                                        components' temperatures and the thermal seconds.
//   Thermal.Hour.WrapStaysBelow24        WrapHours24 returns a value in [0,24) for every finite input. An
//                                        input in [-2^-20, 0) (about -9.5e-7 to 0) used to wrap to exactly
//                                        24.0: in float32, 24 + h rounds to 24 there. It now wraps to 0
//                                        (24 is midnight, 0). DiurnalSpinup wraps through it too.
//   Thermal.Hour.CommandRefusesRateWithBadHour
//                                        rs.Thermal.SetTimeOfDay <nan> <rate> is refused whole: neither the
//                                        hour nor the rate is written.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Hour;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "HAL/IConsoleManager.h"
#include "Misc/StringOutputDevice.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const float NonFinite[] = { NAN, INFINITY, -INFINITY };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalHourSetRefusesNonFiniteTest,
    "RealisticSensors.Thermal.Hour.SetRefusesNonFinite", TestFlags)

bool FRSThermalHourSetRefusesNonFiniteTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    TestTrue(TEXT("a finite hour is set"), Subsys->SetTimeOfDayHours(10.5f));
    int32 Broadcasts = 0;
    const FDelegateHandle H = Subsys->OnTimeOfDayChanged.AddLambda([&Broadcasts](float) { ++Broadcasts; });

    AddExpectedMessagePlain(TEXT("SetTimeOfDayHours refused"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, UE_ARRAY_COUNT(NonFinite));
    for (const float Bad : NonFinite)
    {
        TestFalse(FString::Printf(TEXT("SetTimeOfDayHours(%f) is refused"), Bad), Subsys->SetTimeOfDayHours(Bad));
        TestEqual(FString::Printf(TEXT("... and the clock keeps 10.5 h (after %f)"), Bad),
                  Subsys->GetTimeOfDayHours(), 10.5f, 0.0f);
    }
    TestEqual(TEXT("... and nothing was broadcast"), Broadcasts, 0);

    TestTrue(TEXT("a finite hour after them is set"), Subsys->SetTimeOfDayHours(26.0f));
    TestEqual(TEXT("... wrapped"), Subsys->GetTimeOfDayHours(), 2.0f, 1.0e-6f);
    TestEqual(TEXT("... and broadcast once"), Broadcasts, 1);
    Subsys->OnTimeOfDayChanged.Remove(H);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalHourSpinupRefusesNonFiniteTest,
    "RealisticSensors.Thermal.Hour.SpinupRefusesNonFinite", TestFlags)

bool FRSThermalHourSpinupRefusesNonFiniteTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    // One dynamic component, so the spin-up has something to solve and does not return early.
    AActor* A = Fx.World->SpawnActor<AActor>();
    check(A);
    UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(A);
    C->bSkipDynamics = false;
    A->AddInstanceComponent(C);
    C->RegisterComponent();

    TestTrue(TEXT("the clock is set"), Subsys->SetTimeOfDayHours(9.0f));
    C->CurrentT_bulk_C = 33.0f;
    const double SecondsBefore = Subsys->GetThermalSeconds();

    // Three bad FromHours, then three bad TargetHours.
    AddExpectedErrorPlain(TEXT("DiurnalSpinup refused"), EAutomationExpectedErrorFlags::Contains,
                          2 * UE_ARRAY_COUNT(NonFinite));
    for (const float Bad : NonFinite)
    {
        for (const bool bFrom : { true, false })
        {
            const FThermalSolveReport R = bFrom ? Subsys->DiurnalSpinup(12.0f, Bad, 300.0f, 50)
                                                : Subsys->DiurnalSpinup(Bad, 0.0f, 300.0f, 50);
            const FString What = FString::Printf(TEXT("%s %f"), bFrom ? TEXT("FromHour") : TEXT("TargetHour"), Bad);
            TestFalse(FString::Printf(TEXT("%s: refused with a reason"), *What), R.Refusal.IsEmpty());
            TestEqual(FString::Printf(TEXT("%s: no step ran"), *What), R.Iterations, 0);
            TestEqual(FString::Printf(TEXT("%s: the clock keeps 9 h"), *What), Subsys->GetTimeOfDayHours(), 9.0f, 0.0f);
            TestEqual(FString::Printf(TEXT("%s: the component keeps its temperature"), *What), C->CurrentT_bulk_C, 33.0f, 0.0f);
            TestTrue(FString::Printf(TEXT("%s: the thermal seconds did not move"), *What),
                     Subsys->GetThermalSeconds() == SecondsBefore);
        }
    }

    const FThermalSolveReport Ok = Subsys->DiurnalSpinup(12.0f, 6.0f, 600.0f, 200);
    TestTrue(TEXT("a finite spin-up still runs"), Ok.Refusal.IsEmpty() && Ok.Iterations > 0);
    TestEqual(TEXT("... and ends on its target"), Subsys->GetTimeOfDayHours(), 12.0f, 1.0e-5f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalHourWrapStaysBelow24Test,
    "RealisticSensors.Thermal.Hour.WrapStaysBelow24", TestFlags)

bool FRSThermalHourWrapStaysBelow24Test::RunTest(const FString& Parameters)
{
    // Float32: the largest float below 24 is 24 - 2^-19 (1.9e-6), so 24 + h rounds to 24 for
    // h in [-9.54e-7, 0) (the tie goes to 24, the even mantissa).
    const float TinyNegative[] = { -1.0e-7f, -5.0e-7f, -9.0e-7f, -9.5367431640625e-7f, -TNumericLimits<float>::Min() };
    for (const float Hr : TinyNegative)
    {
        const float W = UThermalWorldSubsystem::WrapHours24(Hr);
        TestTrue(FString::Printf(TEXT("WrapHours24(%g) = %.9g is in [0,24)"), Hr, W), W >= 0.0f && W < 24.0f);
        TestTrue(FString::Printf(TEXT("WrapHours24(%g) is 0 (24 is 0)"), Hr), W == 0.0f);
    }

    // Away from that band the wrap is unchanged, bit for bit.
    struct FCase { float In; float Out; };
    const FCase Cases[] = {
        { 0.0f, 0.0f }, { 23.5f, 23.5f }, { 24.0f, 0.0f }, { 25.0f, 1.0f }, { -1.0f, 23.0f },
        { -2.0e-6f, 24.0f - 2.0e-6f }, { -24.0f, 0.0f }, { -25.5f, 22.5f }, { 48.25f, 0.25f } };
    for (const FCase& K : Cases)
    {
        const float W = UThermalWorldSubsystem::WrapHours24(K.In);
        TestTrue(FString::Printf(TEXT("WrapHours24(%g) = %.9g, expected %.9g"), K.In, W, K.Out), W == K.Out);
    }
    TestTrue(TEXT("WrapHours24(NaN) is NaN, as documented"), FMath::IsNaN(UThermalWorldSubsystem::WrapHours24(NAN)));

    // And the clock itself, which goes through the wrap.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }
    Subsys->SetTimeOfDayHours(-1.0e-7f);
    TestTrue(FString::Printf(TEXT("SetTimeOfDayHours(-1e-7) holds %.9g, in [0,24)"), Subsys->GetTimeOfDayHours()),
             Subsys->GetTimeOfDayHours() >= 0.0f && Subsys->GetTimeOfDayHours() < 24.0f);

    // DiurnalSpinup wraps its hours through WrapHours24: a tiny negative FromHour starts at 0, which its
    // own Log line states (the only place the start hour is visible: 24.0 and 0 are one hour to the
    // clock, which wraps again, and give one span).
    AActor* A = Fx.World->SpawnActor<AActor>();
    check(A);
    UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(A);
    C->bSkipDynamics = false;
    A->AddInstanceComponent(C);
    C->RegisterComponent();
    RealisticSensorsTests::FTextCapture FromZero(TEXT("DiurnalSpinup: 0.00 h -> 6.00 h"));
    RealisticSensorsTests::FTextCapture From24(TEXT("DiurnalSpinup: 24.00 h"));
    const FThermalSolveReport R = Subsys->DiurnalSpinup(6.0f, -1.0e-7f, 600.0f, 200);
    TestTrue(TEXT("the spin-up from -1e-7 h runs"), R.Refusal.IsEmpty() && R.Iterations > 0);
    TestEqual(TEXT("...and starts at 0.00 h"), FromZero.Num(), 1);
    TestEqual(TEXT("...not at 24.00 h"), From24.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalHourCommandRefusesRateTest,
    "RealisticSensors.Thermal.Hour.CommandRefusesRateWithBadHour", TestFlags)

bool FRSThermalHourCommandRefusesRateTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    TestTrue(TEXT("the clock is set"), Subsys->SetTimeOfDayHours(8.0f));
    Subsys->TimeOfDayRate_hours_per_sec = 0.0f;
    AddExpectedMessagePlain(TEXT("SetTimeOfDayHours refused"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    FStringOutputDevice Out;
    IConsoleManager::Get().ProcessUserConsoleInput(TEXT("rs.Thermal.SetTimeOfDay nan 0.5"), Out, Fx.World);
    TestEqual(TEXT("the hour is not written"), Subsys->GetTimeOfDayHours(), 8.0f, 0.0f);
    TestEqual(TEXT("...nor the rate"), Subsys->TimeOfDayRate_hours_per_sec, 0.0f, 0.0f);
    TestTrue(FString::Printf(TEXT("...and the command says it was refused (%s)"), *Out), Out.Contains(TEXT("refused")));

    IConsoleManager::Get().ProcessUserConsoleInput(TEXT("rs.Thermal.SetTimeOfDay 9 0.25"), Out, Fx.World);
    TestEqual(TEXT("a finite hour is written"), Subsys->GetTimeOfDayHours(), 9.0f, 1.0e-6f);
    TestEqual(TEXT("...with its rate"), Subsys->TimeOfDayRate_hours_per_sec, 0.25f, 1.0e-7f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
