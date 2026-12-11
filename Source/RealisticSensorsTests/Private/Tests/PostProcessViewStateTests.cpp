// A camera sensor that decodes a post-process material keeps a persistent view state, whatever
// bUsingLumen says (2026-09-26).
//
// PURPOSE
// UMaterialInterface::OverrideBlendableSettings skips every post-process blendable when the view
// has no FSceneViewState (engine Materials/Material.cpp, `else if(!View.State) return;`), and a
// scene capture only keeps one when bCaptureEveryFrame or bAlwaysPersistRenderingState is set. The
// Lumen-off branch of ApplyLumenSettings set bAlwaysPersistRenderingState from the GDF flag alone,
// so a segmentation / stencil-thermal / flow sensor with bUsingLumen=false ran with NO post-process
// material on every frame and decoded the lit scene as data — measured on M1: a stencil sensor with
// Lumen off, 277k of 307k pixels non-integer class values on frames 0-5 (run ab_m1). A sensor
// with no PP material (RGB, DVS) must keep today's Lumen-off behaviour: the golden RGB camera relies
// on having no view state (the testbed's stages/scripts/golden/s12_radiometry.py RGB_CONFIG).
//
// HOW TO RUN (NullRHI is enough — this asserts the capture's property, not a render):
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CameraSensor.ViewState" \
//     -testexit="Automation Test Queue Empty" -ReportOutputPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "Materials/MaterialInterface.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    UTestCameraSensor* MakeLumenOffSensor(RealisticSensorsTests::FControllerFixture& Fx)
    {
        UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->bUsingLumen = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorViewStatePPTest,
    "RealisticSensors.CameraSensor.ViewState.LumenOffKeepsPostProcessMaterial", TestFlags)

bool FRSCameraSensorViewStatePPTest::RunTest(const FString& Parameters)
{
    UMaterialInterface* Stencil = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/RealisticSensors/Materials/MI_SemanticStencil.MI_SemanticStencil"));
    if (!Stencil)
    {
        AddError(TEXT("MI_SemanticStencil did not load"));
        return false;
    }

    // The sensor order of seg / thermal / flow: the PP material is added, and the (re)initialisation
    // that runs ApplyLumenSettings follows — a second session's InitializeSensor, or a bUsingLumen edit.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestCameraSensor* S = MakeLumenOffSensor(Fx);
        S->AddPostProcessingMaterial(Stencil, 1.0f);
        TestTrue(TEXT("adding a PP material keeps the view state"), S->bAlwaysPersistRenderingState);
        S->InitializeSensor();
        TestTrue(TEXT("Lumen off + a PP material: the view state survives ApplyLumenSettings "
                      "(without it the engine skips the PP material)"), S->bAlwaysPersistRenderingState);
    }

    // No PP material (RGB, DVS): Lumen off still means no persistent view state.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestCameraSensor* S = MakeLumenOffSensor(Fx);
        S->InitializeSensor();
        TestFalse(TEXT("Lumen off, no PP material, no GDF: no persistent view state (unchanged)"),
                  S->bAlwaysPersistRenderingState);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
