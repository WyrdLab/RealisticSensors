// CameraSensorFirstRenderCutTests.cpp — EVERY render of a capture is a camera cut for the sensors
// that ask for it (UCameraSensorBase::RenderCapturePass, CutsCameraOnEveryRender), and no render is
// one for the others.
//
// NOTE: the file and the group keep the name "FirstRenderCut" from when only a capture's first
// render was cut (until 2026-11-20: RS ADR-0052, decision 9; ADR-0023, 2026-11-23). Dated records
// cite the tests by that name (ADR-0023, ADR-0052, the testbed's run logs), so renaming them would
// break those references.
//
// PURPOSE
// A scene capture that keeps a view state is culled by the occlusion queries its previous render
// issued. For a capture's first render that is the previous capture — another pose — so thermal
// and segmentation frames drew stale visibility (measured; the NOTE at RenderCapturePass); for a
// later render of the same capture it is the render before it. The sensors that opt in
// (CutsCameraOnEveryRender: thermal in both modes, segmentation) send every render as a camera
// cut, which makes the engine ignore the queries the view holds, so the pictures one capture makes
// are made under the same conditions.
//
// WHAT IS DRIVEN
// Real captures (PerformCapture) of the real sensors, three in a row, under -nullrhi — the scene
// renders nothing there, but every pass still goes through RenderCapturePass. After EACH capture:
//   - the sensor's count of renders SENT AS A CUT advanced by exactly its number of renders (not
//     zero: the cut was asked for before the render went out; and again on the second and third
//     capture, not only on the sensor's first): material-mode thermal with the material-id pass
//     sends TWO, its id render cut too (ThermalSensor.cpp, at the id pass's RenderCapturePass;
//     RS ADR-0023, 2026-11-23), and so does a two-draw segmentation capture, its second instance
//     draw cut too (CapturePasses in SemanticSegmentationExport.cpp; RS ADR-0052, decision 9);
//     material-mode thermal with its true-depth check on (rs.Thermal.TrueDepth 1, the default)
//     sends one more, its distance picture (RS ADR-0055): three with the id pass, two without;
//     with the check off, two and one;
//   - no cut is left pending on the component;
//   - the capture made the renders its mode has (two for material-mode thermal with the id pass
//     and for segmentation with instances in a world that draws twice, RS ADR-0052; one for
//     material-mode thermal without the material_type output, stencil-mode thermal and a one-draw
//     capture), so "both of them" is a statement about two; segmentation with instances returns
//     the world's stencil loan by the capture's end.
// A sensor that does not opt in (the base's default; optical flow's explicit false) sends none.
//
// MUTATIONS THIS MUST FAIL (each red): the cut deleted from RenderCapturePass (every sensor that
// asks: 0 cuts); a cut on every render whatever the sensor says (RGB, depth and optical flow: 1
// cut a capture; run red 2026-11-23); a sensor that asks cut on its capture's FIRST render only
// (two-draw segmentation and thermal with the id pass: 1 cut a capture, not 2; run red
// 2026-11-23); the cut set after CaptureScene instead of before (the count is taken before the
// render goes out: 0 cuts); the flag not cleared after the render (a cut left pending); the
// per-capture render counter never reset (the renders a capture made grow capture by capture).
//
// Under -nullrhi every readback enqueue of these captures warns "SensorAsyncReadback: No render
// target resource" (a render target has no resource there): the fixture's, not a finding.
//
// WHAT THIS IS NOT
// The pixel-level proof: that a render sent as a cut draws the right surfaces is shown by a
// rendered hold / move / hold capture, which needs a renderer.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CameraSensor.FirstRenderCut; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/DepthSensor.h"
#include "CameraSensors/OpticalFlowSensor.h"
#include "CameraSensors/SceneCaptureSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "HAL/IConsoleManager.h"
#include "../TestNullRhiReadback.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    template <typename SensorType>
    SensorType* AddSensor(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, TFunctionRef<void(SensorType&)> Configure)
    {
        SensorType* S = NewObject<SensorType>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        // The segmentation sensor writes instance_map.json at init whatever the flags below say.
        S->GetCommonSettings().OutputPath = TEXT("RealisticSensorsTests/FirstRenderCut");
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Configure(*S);
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        return S;
    }

    /** Three captures of S; after each, the cut count advanced by CutsPerCapture, the capture made
     *  RendersPerCapture renders, and no cut is pending. */
    void CaptureThrice(FAutomationTestBase& Test, UCameraSensorBase* S, const TCHAR* What, int32 RendersPerCapture, int32 CutsPerCapture)
    {
        if (!Test.TestTrue(FString::Printf(TEXT("%s: initialized under this RHI"), What), S && S->IsInitialized()))
        {
            return;
        }
        Test.TestFalse(FString::Printf(TEXT("%s: precondition, no cut pending"), What), static_cast<bool>(S->bCameraCutThisFrame));
        int64 PreviousNs = INDEX_NONE;
        for (int32 Capture = 0; Capture < 3; ++Capture)
        {
            const int64 CutsBefore = S->GetCameraCutRenderCount();
            const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Capture, 1.0 + 0.1 * Capture, PreviousNs);
            PreviousNs = Timing.CaptureEndNs;
            Test.TestTrue(FString::Printf(TEXT("%s: capture %d ran"), What, Capture), S->PerformCapture(Timing));
            Test.TestEqual(FString::Printf(TEXT("%s: capture %d made its renders"), What, Capture),
                           S->GetRenderCountOfLastCapture(), RendersPerCapture);
            Test.TestEqual(FString::Printf(TEXT("%s: capture %d sent this many renders as a camera cut"), What, Capture),
                           S->GetCameraCutRenderCount() - CutsBefore, static_cast<int64>(CutsPerCapture));
            Test.TestFalse(FString::Printf(TEXT("%s: after capture %d no cut is left pending"), What, Capture),
                           static_cast<bool>(S->bCameraCutThisFrame));
        }
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorFirstRenderCutThermalTest,
    "RealisticSensors.CameraSensor.FirstRenderCut.ThermalBothModes", TestFlags)

bool FRSCameraSensorFirstRenderCutThermalTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    // The fixture's worlds set no climate and register no thermal sun, and say so. Not under test here.
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    AddExpectedError(TEXT("\\[NoSun\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    // The material-id render is a camera cut too, so both pictures of a frame are made under the same conditions (RS
    // ADR-0023, 2026-11-23): material mode with that output sends two. With the true-depth check on, the distance
    // picture is one more render, and a cut too, so it is made under the thermal pass's conditions (RS ADR-0055).
    IConsoleVariable* TrueDepth = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.Thermal.TrueDepth"));
    if (!TestNotNull(TEXT("precondition: rs.Thermal.TrueDepth exists"), TrueDepth))
    {
        return false;
    }
    const int32 SavedTrueDepth = TrueDepth->GetInt();
    for (const int32 Switch : { 1, 0 })
    {
        TrueDepth->Set(Switch, ECVF_SetByCode);
        const int32 DistancePicture = Switch;   // one more render (and cut) a capture with the check on
        {
            RealisticSensorsTests::FControllerFixture Fx;
            UThermalSensor* Material = AddSensor<UThermalSensor>(Fx, *FString::Printf(TEXT("CutMaterial%d"), Switch),
                [](UThermalSensor& S)
            {
                S.Config.SourceMode = EThermalSourceMode::Material;
                S.Config.bExportAllDebugChannels = true;   // the material-id pass: a second render
            });
            CaptureThrice(*this, Material, *FString::Printf(TEXT("thermal, material mode, material-id pass, true depth %d"),
                Switch), /*Renders*/ 2 + DistancePicture, /*Cuts*/ 2 + DistancePicture);
        }
        {
            RealisticSensorsTests::FControllerFixture Fx;
            UThermalSensor* MaterialNoId = AddSensor<UThermalSensor>(Fx, *FString::Printf(TEXT("CutMaterialNoId%d"), Switch),
                [](UThermalSensor& S)
            {
                S.Config.SourceMode = EThermalSourceMode::Material;   // the default outputs: no material_type, no id pass
            });
            CaptureThrice(*this, MaterialNoId, *FString::Printf(TEXT("thermal, material mode, no material-id pass, true depth %d"),
                Switch), /*Renders*/ 1 + DistancePicture, /*Cuts*/ 1 + DistancePicture);
        }
    }
    TrueDepth->Set(SavedTrueDepth, ECVF_SetByCode);
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalSensor* Stencil = AddSensor<UThermalSensor>(Fx, TEXT("CutStencil"), [](UThermalSensor& S)
        {
            S.Config.SourceMode = EThermalSourceMode::Stencil;
        });
        CaptureThrice(*this, Stencil, TEXT("thermal, stencil mode"), /*Renders*/ 1, /*Cuts*/ 1);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorFirstRenderCutSegmentationTest,
    "RealisticSensors.CameraSensor.FirstRenderCut.Segmentation", TestFlags)

bool FRSCameraSensorFirstRenderCutSegmentationTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    // Under NullRHI no material has compiled shaders, so a frame drawn twice is joined unchecked and says so once (RS
    // ADR-0052 decision 15). Declared ONLY there: with a GPU the start compiles the shipped material and the line must
    // not appear.
    if (!FApp::CanEverRender())
    {
        AddExpectedMessagePlain(TEXT("has no compiled shaders on this platform yet"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
    }
    for (const bool bTwoDraws : { true, false })
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
        WS->bStartInstancesInTwoDraws = bTwoDraws;   // the world draws twice: the high byte is a second render
        USemanticSegmentationSensor* Draws = AddSensor<USemanticSegmentationSensor>(Fx,
            bTwoDraws ? TEXT("CutSegTwoDraws") : TEXT("CutSegOneDraw"), [](USemanticSegmentationSensor& S)
        {
            S.Config.bEnableInstanceOutput = true;
        });
        // The second (high-byte) draw is a camera cut too (RS ADR-0052, decision 9): a two-draw capture sends two.
        CaptureThrice(*this, Draws, bTwoDraws ? TEXT("segmentation, stencil draws, twice") : TEXT("segmentation, stencil draws, once"),
            /*Renders*/ bTwoDraws ? 2 : 1, /*Cuts*/ bTwoDraws ? 2 : 1);
        TestFalse(TEXT("the world's stencil loan was returned by the capture"), FRsLabelTablesTestAccess::AreStencilsLent(*WS));
    }
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USemanticSegmentationSensor* Single = AddSensor<USemanticSegmentationSensor>(Fx, TEXT("CutSegSingle"), [](USemanticSegmentationSensor& S) {});
        CaptureThrice(*this, Single, TEXT("segmentation, class pass only"), /*Renders*/ 1, /*Cuts*/ 1);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCameraSensorFirstRenderCutOptInTest,
    "RealisticSensors.CameraSensor.FirstRenderCut.OnlySensorsThatAsk", TestFlags)

bool FRSCameraSensorFirstRenderCutOptInTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    // The base's default: a camera sensor that did not ask renders with its history — the lit
    // sensors (undecided: the FIXME in UCameraSensorBase::CapturePasses) and optical flow, which
    // says no on purpose (a cut restarts the previous view its flow is measured against).
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USceneCaptureSensor* Rgb = AddSensor<USceneCaptureSensor>(Fx, TEXT("CutRgb"), [](USceneCaptureSensor& S) {});
        CaptureThrice(*this, Rgb, TEXT("RGB"), /*Renders*/ 1, /*Cuts*/ 0);
    }
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UDepthSensor* Depth = AddSensor<UDepthSensor>(Fx, TEXT("CutDepth"), [](UDepthSensor& S) {});
        CaptureThrice(*this, Depth, TEXT("depth"), /*Renders*/ 1, /*Cuts*/ 0);
    }
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UOpticalFlowSensor* Flow = AddSensor<UOpticalFlowSensor>(Fx, TEXT("CutFlow"), [](UOpticalFlowSensor& S) {});
        CaptureThrice(*this, Flow, TEXT("optical flow"), /*Renders*/ 1, /*Cuts*/ 0);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
