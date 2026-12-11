// SegmentationCaptureStateTests.cpp — the state the segmentation sensor's renders draw with.
//
// PURPOSE
// The sensor draws one view once, or twice in a world whose instance numbers need two bytes (the stencil draws, RS
// ADR-0052), each time with the class render's state: the lighting work neither image reads is switched off when the
// stencil material reads only depth and stencil.
//
//   Segmentation.CaptureState.LightingOff
//       USemanticSegmentationSensor::ApplyLightingOffCaptureState (perf 3a): the lighting work both
//       renders skip -- every flag it names off, Lumen stopped through the post-process methods --
//       and what the class image needs left as it was (post-processing and the post-process
//       material, translucency, anti-aliasing and the primitive types). Byte identity of the images
//       is the capture A/B's and the goldens' (the testbed's, not here).
//
//   Segmentation.CaptureState.ShippedMaterialReadsOnlyDepthAndStencil
//       USemanticSegmentationSensor::ReadsOnlyDepthAndStencil, which decides whether that state applies:
//       null -> false; the shipped MI_SemanticStencil, compiled -> true (its debug static switch, which
//       reads the lit scene colour, is off by default). Needs a real RHI for the shader map; under
//       -nullrhi the second check says NOT RUN.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp. Substitute the filter
//   RealisticSensors.Segmentation.CaptureState.

#include "Misc/AutomationTest.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Materials/MaterialInterface.h"
#include "ShowFlags.h"
#include "Engine/Scene.h"   // FPostProcessSettings
#include "Misc/App.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegCaptureStateLightingOffTest,
    "RealisticSensors.Segmentation.CaptureState.LightingOff",
    TestFlags)

bool FRSSegCaptureStateLightingOffTest::RunTest(const FString& Parameters)
{
    FEngineShowFlags Flags(ESFIM_Game);
    FPostProcessSettings Settings;
    Settings.bOverride_DynamicGlobalIlluminationMethod = true;
    Settings.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::Lumen;   // ApplyLumenSettings
    Settings.bOverride_ReflectionMethod = true;
    Settings.ReflectionMethod = EReflectionMethod::Lumen;
    USemanticSegmentationSensor::ApplyLightingOffCaptureState(Flags, Settings);

    const TCHAR* Off[] = {
        TEXT("Lighting"), TEXT("DeferredLighting"), TEXT("DynamicShadows"), TEXT("ContactShadows"),
        TEXT("CapsuleShadows"), TEXT("RayTracedDistanceFieldShadows"), TEXT("LightFunctions"),
        TEXT("LightShafts"), TEXT("GlobalIllumination"), TEXT("LumenGlobalIllumination"),
        TEXT("LumenReflections"), TEXT("ReflectionEnvironment"), TEXT("ScreenSpaceReflections"),
        TEXT("AmbientOcclusion"), TEXT("ScreenSpaceAO"), TEXT("DistanceFieldAO"), TEXT("SkyLighting"),
        TEXT("Fog"), TEXT("VolumetricFog"), TEXT("Atmosphere"), TEXT("Cloud") };
    for (const TCHAR* Name : Off)
    {
        const int32 Index = Flags.FindIndexByName(Name);
        if (TestTrue(FString::Printf(TEXT("precondition: '%s' is a show flag"), Name), Index != INDEX_NONE))
        {
            TestFalse(FString::Printf(TEXT("'%s' is off"), Name), Flags.GetSingleFlag(Index));
        }
    }
    // The class image IS the post-process material's output; translucency can write scene depth
    // (the material reads it); anti-aliasing is the sensor's own choice; and the primitives drawn
    // decide every pixel.
    const TCHAR* Kept[] = {
        TEXT("PostProcessing"), TEXT("PostProcessMaterial"), TEXT("Translucency"), TEXT("AntiAliasing"),
        TEXT("StaticMeshes"), TEXT("SkeletalMeshes"), TEXT("Landscape"), TEXT("InstancedFoliage"),
        TEXT("InstancedGrass"), TEXT("InstancedStaticMeshes"), TEXT("Particles"), TEXT("NaniteMeshes"),
        TEXT("Decals") };
    for (const TCHAR* Name : Kept)
    {
        const int32 Index = Flags.FindIndexByName(Name);
        if (TestTrue(FString::Printf(TEXT("precondition: '%s' is a show flag"), Name), Index != INDEX_NONE))
        {
            TestEqual(FString::Printf(TEXT("'%s' is left as the game default"), Name),
                Flags.GetSingleFlag(Index), FEngineShowFlags(ESFIM_Game).GetSingleFlag(Index));
        }
    }
    TestTrue(TEXT("the GI method is overridden"), Settings.bOverride_DynamicGlobalIlluminationMethod != 0);
    TestEqual(TEXT("to None (no Lumen scene, no GI)"), static_cast<int32>(Settings.DynamicGlobalIlluminationMethod),
        static_cast<int32>(EDynamicGlobalIlluminationMethod::None));
    TestTrue(TEXT("the reflection method is overridden"), Settings.bOverride_ReflectionMethod != 0);
    TestEqual(TEXT("to None"), static_cast<int32>(Settings.ReflectionMethod), static_cast<int32>(EReflectionMethod::None));

    // Only turns things off: a flag that was off stays off.
    FEngineShowFlags AllOff(ESFIM_Game);
    AllOff.SetPostProcessing(false);
    AllOff.SetTranslucency(false);
    FPostProcessSettings Unused;
    USemanticSegmentationSensor::ApplyLightingOffCaptureState(AllOff, Unused);
    TestFalse(TEXT("post-processing the sensor turned off stays off"), AllOff.PostProcessing != 0);
    TestFalse(TEXT("translucency the sensor turned off stays off"), AllOff.Translucency != 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegCaptureStateShippedMaterialTest,
    "RealisticSensors.Segmentation.CaptureState.ShippedMaterialReadsOnlyDepthAndStencil",
    TestFlags)

bool FRSSegCaptureStateShippedMaterialTest::RunTest(const FString& Parameters)
{
    TestFalse(TEXT("no material: the full lit render"), USemanticSegmentationSensor::ReadsOnlyDepthAndStencil(nullptr));
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("NOT RUN: under NullRHI no material has a shader map, so the shipped material was not "
                        "checked. It runs with a real RHI only: -RenderOffScreen (command at the top of "
                        "DVSGpuReadbackTests.cpp)"));
        return true;
    }
    UMaterialInterface* Shipped = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/RealisticSensors/Materials/MI_SemanticStencil.MI_SemanticStencil"));
    if (!TestNotNull(TEXT("the shipped stencil material loads"), Shipped))
    {
        return false;
    }
    Shipped->EnsureIsComplete();   // as UCameraSensorBase::AddPostProcessingMaterial does at a sensor's init
    TestTrue(TEXT("the shipped material, debug switch at its default, reads only depth and stencil"),
        USemanticSegmentationSensor::ReadsOnlyDepthAndStencil(Shipped));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
