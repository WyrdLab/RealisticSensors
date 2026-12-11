// ThermalClearAllOccludersTests.cpp — a stage clear removes every occluder of an actor (testbed 2.1i).
//
//   Stage.ClearAllRemovesEveryOccluder   UThermalWorldSubsystem::ClearAllStageAuthoring with bOccluders
//                                        destroys EVERY UThermalOccluderComponent on each actor and
//                                        counts each one; it found only the first per actor
//                                        (FindComponentByClass), so a second occluder survived the clear.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Stage;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalOccluderComponent.h"
#include "Control/ThermalWorldSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    UThermalOccluderComponent* AddOccluder(AActor* Actor)
    {
        UThermalOccluderComponent* Occ = NewObject<UThermalOccluderComponent>(Actor);
        Actor->AddInstanceComponent(Occ);
        Occ->RegisterComponent();
        return Occ;
    }

    int32 NumOccluders(const AActor* Actor)
    {
        TArray<UThermalOccluderComponent*> Occs;
        Actor->GetComponents<UThermalOccluderComponent>(Occs);
        int32 Live = 0;
        for (const UThermalOccluderComponent* O : Occs)
        {
            if (O && IsValid(O) && !O->IsBeingDestroyed()) { ++Live; }
        }
        return Live;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsStageClearAllRemovesEveryOccluderTest,
    "RealisticSensors.Stage.ClearAllRemovesEveryOccluder", TestFlags)

bool FRsStageClearAllRemovesEveryOccluderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present on the transient test world.")); return false; }

    AActor* Three = Fx.World->SpawnActor<AActor>();
    AActor* One = Fx.World->SpawnActor<AActor>();
    check(Three && One);
    AddOccluder(Three); AddOccluder(Three); AddOccluder(Three);
    AddOccluder(One);
    TestEqual(TEXT("fixture: three occluders on the first actor"), NumOccluders(Three), 3);

    const int32 Destroyed = Subsys->ClearAllStageAuthoring(/*bThermalScene*/ false, /*bSensors*/ false,
        /*bOccluders*/ true, /*bAlsoStripTags*/ false, TArray<FString>());
    TestEqual(TEXT("every occluder is destroyed and counted (3 + 1)"), Destroyed, 4);
    TestEqual(TEXT("no occluder is left on the actor that had three"), NumOccluders(Three), 0);
    TestEqual(TEXT("no occluder is left on the actor that had one"), NumOccluders(One), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
