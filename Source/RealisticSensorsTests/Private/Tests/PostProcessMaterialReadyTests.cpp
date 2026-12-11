// A post-process material a camera sensor decodes AS DATA must be complete before its first draw
// (2026-09-26).
//
// PURPOSE
// Stencil-mode thermal and segmentation read their image through MI_SemanticStencil (CustomStencil
// / 255). The editor compiles missing shaders ON DEMAND, and a draw that finds one missing renders a
// FALLBACK in its place. Measured on M1: the first stencil capture of a fresh process
// was not a stencil image (90% of pixels not a multiple of 1/255; the lit scene decoded as ~114 class
// ids), every later one exact, and a sensor attached later in the same process was right from its
// frame 0. UCameraSensorBase::AddPostProcessingMaterial therefore compiles the material's missing
// shaders before the first capture; this test asserts the material it was handed is complete after.
//
// HOW TO RUN — needs a REAL RHI; under -nullrhi no material has a resource and the test warns "NOT RUN".
// Seen red (incomplete) against the build without the fix. From WSL (the exact command used; <thermal-host> is
// the thermal host project's checkout, <Project> its Unreal project):
//   "/mnt/c/Program Files/Epic Games/UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" \
//     '<thermal-host>\<Project>\<Project>.uproject' \
//     -unattended -RenderOffScreen -NoSplash -NoLiveCoding \
//     '-ExecCmds=Automation RunTests RealisticSensors.CameraSensor.PostProcessMaterialCompleteBeforeFirstDraw;Quit' \
//     '-TestExit=Automation Test Queue Empty' -log=pp_ready.log

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestCameraSensor.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "SceneInterface.h"
#include "Misc/App.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorPPMaterialCompleteTest,
    "RealisticSensors.CameraSensor.PostProcessMaterialCompleteBeforeFirstDraw", TestFlags)

bool FRSCameraSensorPPMaterialCompleteTest::RunTest(const FString& Parameters)
{
    UMaterialInterface* Stencil = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/RealisticSensors/Materials/MI_SemanticStencil.MI_SemanticStencil"));
    if (!Stencil)
    {
        AddError(TEXT("MI_SemanticStencil did not load"));
        return false;
    }

    RealisticSensorsTests::FControllerFixture Fx;
    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();

    S->AddPostProcessingMaterial(Stencil, 1.0f);

    if (!TestNotNull(TEXT("the test world has a scene"), Fx.World->Scene))
    {
        return false;
    }
    const FMaterialResource* Res = Stencil->GetMaterialResource(Fx.World->Scene->GetShaderPlatform());
    if (!Res)
    {
        // FApp::CanEverRender is false under -nullrhi (it parses the flag), and needs no RHI module link.
        if (!FApp::CanEverRender())
        {
            // NOTE: under -nullrhi no material has a resource, so there is nothing to be complete.
            // Said out loud rather than passed silently: the suite's -nullrhi run does NOT exercise this.
            // The "NOT RUN" text is what tools/lanes/cpp_verdict.py (SELF_NOT_RUN_MARK) lists as checked nothing.
            AddWarning(TEXT("NOT RUN: under NullRHI no material has a resource, so this test checked nothing and "
                            "its pass says nothing about the shader completion. It runs with a real RHI only: "
                            "-RenderOffScreen (command at the top of this file)"));
            return true;
        }
        AddError(TEXT("MI_SemanticStencil has no material resource for this shader platform under a real RHI"));
        return false;
    }
    TestTrue(TEXT("the post-process material's shader map is complete before the first draw "
                  "(an incomplete one renders the fallback: scene color decoded as data)"),
             Res->IsGameThreadShaderMapComplete());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
