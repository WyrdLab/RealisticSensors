// DVSBlueprintApiTests.cpp — the DVS sensor's Blueprint surface (owner, testbed 2.1i).
//
//   DVS.Blueprint.NoPollEventBatch   UDVSSensor has no PollEventBatch: a batch it took was never
//                                    exported (the sensor's own per-capture export drains the same
//                                    queue), so a Blueprint that polled took events out of the
//                                    session's files. The batches reach a caller through the sinks;
//                                    GetLastBatch reads the last one exported.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.Blueprint;Quit"

#include "Misc/AutomationTest.h"
#include "CameraSensors/DVS/DVSSensor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSBlueprintNoPollTest,
    "RealisticSensors.DVS.Blueprint.NoPollEventBatch", TestFlags)

bool FRSDVSBlueprintNoPollTest::RunTest(const FString& Parameters)
{
    const UClass* Class = UDVSSensor::StaticClass();
    TestNull(TEXT("UDVSSensor has no PollEventBatch"), Class->FindFunctionByName(TEXT("PollEventBatch")));
    TestNotNull(TEXT("precondition: the lookup finds a function the class has (GetLastBatch)"),
        Class->FindFunctionByName(TEXT("GetLastBatch")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
