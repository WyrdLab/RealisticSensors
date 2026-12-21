// ThermalFirstFrameShadersTests.cpp — a thermal sensor makes the first-frame shader rounds (RS ADR-0053) as every
// camera does: the base's rounds, before the passes, once per recording, in both source modes.
//
// PURPOSE
// The thermal picture is decoded AS DATA. An editor process builds a material's shaders the first time something draws
// with it and draws the engine's fallback material until they arrive, so in a freshly started editor the first frames
// of a recording would be the fallback decoded as temperatures. Both modes draw materials that are on the meshes
// already: stencil mode the scene's own and its post-process material, material mode the scene's own materials with
// their thermal side (RS ADR-0057). So the camera base's rounds of "ask, wait" (RS::FirstFrameShaders::RunAtRecordingStart)
// before the passes cover them, and the sensor makes none of its own.
//
// WHAT IS DRIVEN (all under -nullrhi; the engine calls are fakes, UTestShaderStepThermalSensor)
//   .MaterialModeAsTheBase — the early ask at the start; at a recording's first capture the base's rounds and no other
//     call; none at the later captures; the rounds again at the next recording's first capture.
//   .StencilModeAsTheBase — the same for stencil mode, within one recording.
//
// WHAT THIS IS NOT
// The pixel-level proof: that a recording's frames are the settled image from the first one. The rounds themselves are
// RealisticSensors.CameraSensor.FirstFrameShaders.* (CameraSensorFirstFrameShadersTests.cpp).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.FirstFrameShaders; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestShaderStepThermalSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "../TestNullRhiReadback.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    bool CaptureOnce(UThermalSensor* S, int64 Frame, int64& PreviousNs)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
        PreviousNs = Timing.CaptureEndNs;
        return S->PerformCapture(Timing);
    }

    /** A Manual 16 x 16 fake-engine thermal sensor of Mode on the fixture's host, started (the early ask is its first
     *  call).
     *  @return The sensor; null after an Error when the start failed. */
    UTestShaderStepThermalSensor* StartSensor(FAutomationTestBase& Test, RealisticSensorsTests::FControllerFixture& Fx,
        const TCHAR* Name, EThermalSourceMode Mode, const TArray<bool>& AskFindsWork)
    {
        UTestShaderStepThermalSensor* S = NewObject<UTestShaderStepThermalSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        S->Config.SourceMode = Mode;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        S->ShaderEngine.AskFindsWork = AskFindsWork;
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        return Test.TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized()) ? S : nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalFirstFrameShadersMaterialModeTest,
    "RealisticSensors.Thermal.FirstFrameShaders.MaterialModeAsTheBase", TestFlags)

bool FRSThermalFirstFrameShadersMaterialModeTest::RunTest(const FString& Parameters)
{
    // What this test judges (the calls) needs no GPU; under NullRHI the capture draws nothing after the base's rounds
    // (no render, no readback).
    RealisticSensorsTests::ExpectNullRhiThermalTableRefusal(*this, /*Sensors*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    // Asks: 0 the early ask (nothing); 1, 2 the first recording's rounds (work, then nothing); 3, 4 the second's; after
    // them, work on every ask: a call the base does not make would wait.
    UTestShaderStepThermalSensor* S = StartSensor(*this, Fx, TEXT("FirstFrameShadersMaterial"),
        EThermalSourceMode::Material, { false, true, false, true, false, true, true });
    if (!S)
    {
        return false;
    }
    TestEqual(TEXT("the start: the early ask alone"), S->ShaderEngine.Calls, FString(TEXT("ask")));
    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestEqual(TEXT("the first capture: the base's rounds (ask, wait, ask) and no other call"), S->ShaderEngine.Calls,
        FString(TEXT("ask ask wait ask")));
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestEqual(TEXT("a later capture: no call"), S->ShaderEngine.Calls, FString(TEXT("ask ask wait ask")));

    // The next recording: what is drawn is the scene's, and it may have gained materials.
    S->OnRecordingSessionStarted();
    TestTrue(TEXT("the next recording's first capture ran"), CaptureOnce(S, 2, PreviousNs));
    TestTrue(TEXT("the next recording's second capture ran"), CaptureOnce(S, 3, PreviousNs));
    TestEqual(TEXT("the next recording's first capture: the rounds again, then nothing"), S->ShaderEngine.Calls,
        FString(TEXT("ask ask wait ask ask wait ask")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalFirstFrameShadersStencilModeTest,
    "RealisticSensors.Thermal.FirstFrameShaders.StencilModeAsTheBase", TestFlags)

bool FRSThermalFirstFrameShadersStencilModeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    RealisticSensorsTests::FControllerFixture Fx;
    // Asks: 0 the early ask (nothing); 1, 2 the first capture's rounds (work, then nothing); after them, work on every
    // ask: a call the base does not make would wait.
    UTestShaderStepThermalSensor* S = StartSensor(*this, Fx, TEXT("FirstFrameShadersStencil"),
        EThermalSourceMode::Stencil, { false, true, false, true, true, true });
    if (!S)
    {
        return false;
    }
    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestEqual(TEXT("stencil mode: the early ask, the base's rounds at the first capture, nothing at the second"),
        S->ShaderEngine.Calls, FString(TEXT("ask ask wait ask")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
