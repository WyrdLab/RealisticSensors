// ThermalFirstFrameShadersTests.cpp — a material-mode thermal sensor makes the first-frame shader rounds (RS
// ADR-0053) after its material swap, once per recording: RS ADR-0053, decision 10.
//
// PURPOSE
// The material pass is decoded AS DATA. An editor process builds a material's shaders the first time something draws
// with it and draws the engine's fallback material until they arrive, so in a freshly started editor the first frames
// of a recording were the fallback decoded as emissivity and temperature (measured; the NOTE at the call in
// UThermalSensor::CaptureThermalPass). The materials the pass draws are on the meshes only once its swap is in place,
// so for material mode the rounds of "ask, wait" (RS::FirstFrameShaders::RunAtRecordingStart) run there, and the
// camera base's own rounds before the passes are skipped (UThermalSensor::MakesFirstFrameShaderRoundsItself).
//
// WHAT IS DRIVEN
//   .MaterialModeAfterTheSwapOncePerRecording — real captures (PerformCapture) of a material-mode sensor whose engine
//     calls are fakes (UTestShaderStepThermalSensor): the early ask at the start, before any swap; at a recording's
//     first capture the rounds, every ask and wait of them with the swap in place, and no other call (the base's
//     rounds before the passes would be calls without it); none at the later captures; the rounds again at the next
//     recording's first capture. Any RHI: under -nullrhi the swap runs (nothing renders).
//   .MaterialModeReadsTheWorldSwitch — the world's bWaitForShadersAtRecordingStart off: at the first capture one ask
//     after the swap and no wait, and the wait-off Warning, as for every sensor that cuts the camera. Any RHI.
//   .StencilModeAsTheBase — stencil mode has no material pass: the base's rounds at the first capture, as segmentation
//     has them, and nothing more. Any RHI.
//   .MaterialModeAsksForThePassMaterialAtStart — at its start a material-mode sensor asks for its pass material's map
//     (on no mesh before the first swap), without waiting; a stencil-mode sensor does not. Any RHI.
//   .OwnMaterialsBeforeTheDistancePicture — with the true-depth check on (RS ADR-0055) the distance picture draws the
//     scene's OWN materials before the swap: at a recording's first capture rounds run before it (own materials on the
//     mesh, no render sent yet), then the rounds after the swap as above (the distance picture sent); none later; both
//     again at the next recording. The tests above run with the check off, to judge the rounds after the swap alone.
//     SEEN RED (2026-12-09, UTC): the call in RenderTrueDepthPicture removed, only the rounds after the swap ran.
//   .PassMaterialCompleteAfterFirstCapture — after ONE capture of a world holding one mesh, with the engine's real
//     calls, the pass material's shader map is complete. The ONE test here that proves the shaders are built, and it
//     needs a REAL RHI: under -nullrhi no material has a resource, the test checks nothing, says "NOT RUN" in a
//     warning and returns true. The suite's standing -nullrhi run therefore does NOT exercise it; the command under
//     HOW TO RUN does.
//
// SEEN RED (2026-11-24): the call in CaptureThermalPass removed by a local edit (the base still skipping material
// mode): .MaterialModeAfterTheSwapOncePerRecording and .MaterialModeReadsTheWorldSwitch red under -nullrhi (only the
// early ask was made), and .PassMaterialCompleteAfterFirstCapture red on a real RHI (the map still incomplete). The
// last was also red with the rounds after the swap while the ask was the engine's call alone, which skips a dynamic
// instance of an incomplete parent (RS ADR-0053, decision 9).
//
// WHAT THIS IS NOT
// The pixel-level proof: that a recording's frames are the settled image from the first one. The rounds themselves are
// RealisticSensors.CameraSensor.FirstFrameShaders.* (CameraSensorFirstFrameShadersTests.cpp).
//
// HOW TO RUN — all but the last under -nullrhi with the suite; the last with a real RHI, a fresh process (a shader
// built by an earlier test of the same process may already be there). From WSL, against the testbed (<testbed> its
// checkout):
//   "/mnt/c/Program Files/Epic Games/UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" \
//     '<testbed>\RealisticSensorsTestbed.uproject' \
//     -unattended -RenderOffScreen -NoSplash -NoLiveCoding -NoTextureStreaming \
//     '-ExecCmds=Automation RunTests RealisticSensors.Thermal.FirstFrameShaders.PassMaterialCompleteAfterFirstCapture;Quit' \
//     '-TestExit=Automation Test Queue Empty' -log=thermal_first_frame_shaders.log

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestShaderStepThermalSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "SceneInterface.h"
#include "Misc/App.h"
#include "HAL/IConsoleManager.h"
#include "../TestNullRhiReadback.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The run that proves the pass material's shaders are built: the real-RHI test with -RenderOffScreen, no
     *  -nullrhi. ONE spelling: .PassMaterialCompleteAfterFirstCapture prints it when it could not run. */
    const TCHAR* const RealRhiCommand =
        TEXT("UnrealEditor-Cmd.exe <testbed>.uproject -unattended -RenderOffScreen -NoSplash -NoLiveCoding ")
        TEXT("-NoTextureStreaming -ExecCmds=\"Automation RunTests ")
        TEXT("RealisticSensors.Thermal.FirstFrameShaders.PassMaterialCompleteAfterFirstCapture;Quit\" ")
        TEXT("-TestExit=\"Automation Test Queue Empty\" (command at the top of ThermalFirstFrameShadersTests.cpp)");

    /** The wait-off Warning's text (RS::FirstFrameShaders::RunAtRecordingStart). */
    const TCHAR* const WaitOffWarning = TEXT("with the wait switched off");

    /** Set up Sensor as a Manual 16 x 16 thermal sensor of Mode on the fixture's host, and register it. */
    template <typename TSensor>
    TSensor* AddThermalSensor(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, EThermalSourceMode Mode)
    {
        TSensor* S = NewObject<TSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        S->Config.SourceMode = Mode;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    /** A cube actor with the engine's own material. Mobility MUST be Movable BEFORE SetStaticMesh: a spawned
     *  AStaticMeshActor's component is Static and refuses a mesh change. */
    AStaticMeshActor* SpawnCube(UWorld* World)
    {
        UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
        AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>();
        if (!Mesh || !Actor)
        {
            return nullptr;
        }
        UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        return Actor;
    }

    bool CaptureOnce(UThermalSensor* S, int64 Frame, int64& PreviousNs)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
        PreviousNs = Timing.CaptureEndNs;
        return S->PerformCapture(Timing);
    }

    /** A cube, and a fake-engine thermal sensor of Mode watching it, started (the early ask is its first call).
     *  @return The sensor; null after an Error when the scene or the start failed. */
    UTestShaderStepThermalSensor* StartWatchingSensor(FAutomationTestBase& Test, RealisticSensorsTests::FControllerFixture& Fx,
        const TCHAR* Name, EThermalSourceMode Mode, const TArray<bool>& AskFindsWork)
    {
        AStaticMeshActor* Cube = SpawnCube(Fx.World);
        if (!Test.TestNotNull(TEXT("the cube spawned"), Cube))
        {
            return nullptr;
        }
        UTestShaderStepThermalSensor* S = AddThermalSensor<UTestShaderStepThermalSensor>(Fx, Name, Mode);
        S->ShaderEngine.AskFindsWork = AskFindsWork;
        S->WatchedMesh = Cube->GetStaticMeshComponent();
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        if (!Test.TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())
            || !Test.TestNotNull(TEXT("precondition: the sensor has its pass material"), S->Config.ThermalPassMaterial.Get()))
        {
            return nullptr;
        }
        return S;
    }

    /** Sets rs.Thermal.TrueDepth for its scope and puts the value it found back. */
    struct FTrueDepthSwitchScope
    {
        IConsoleVariable* Var = nullptr;
        int32 Saved = 1;
        explicit FTrueDepthSwitchScope(int32 Value)
        {
            Var = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.Thermal.TrueDepth"));
            if (Var)
            {
                Saved = Var->GetInt();
                Var->Set(Value, ECVF_SetByCode);
            }
        }
        ~FTrueDepthSwitchScope()
        {
            if (Var)
            {
                Var->Set(Saved, ECVF_SetByCode);
            }
        }
    };

    /** The calls a material-mode sensor's start makes: the early ask, then the ask for its pass material. */
    FString MaterialModeStartCalls(const UThermalSensor& S)
    {
        return FString::Printf(TEXT("ask for:%s"), *GetNameSafe(S.Config.ThermalPassMaterial.Get()));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalFirstFrameShadersMaterialModeTest,
    "RealisticSensors.Thermal.FirstFrameShaders.MaterialModeAfterTheSwapOncePerRecording", TestFlags)

bool FRSThermalFirstFrameShadersMaterialModeTest::RunTest(const FString& Parameters)
{
    // What this test judges (the calls) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope NoDistancePicture(0);   // the rounds after the swap alone (.OwnMaterialsBeforeTheDistancePicture)
    RealisticSensorsTests::FControllerFixture Fx;
    // Asks: 0 the early ask (nothing); 1, 2 the first recording's rounds (work, then nothing); 3, 4 the second's.
    UTestShaderStepThermalSensor* S = StartWatchingSensor(*this, Fx, TEXT("FirstFrameShadersMaterial"),
        EThermalSourceMode::Material, { false, true, false, true, false });
    if (!S)
    {
        return false;
    }
    const FString Start = MaterialModeStartCalls(*S);
    TestEqual(TEXT("the start: the early ask and the ask for the pass material"), S->ShaderEngine.Calls, Start);
    TestEqual(TEXT("the early ask: before any swap"), S->SwapAtCall, FString(TEXT("n")));

    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestEqual(TEXT("the first capture: the rounds (ask, wait, ask) and no other call"), S->ShaderEngine.Calls,
        Start + TEXT(" ask wait ask"));
    TestEqual(TEXT("the first capture: every call with the swap in place (none before the passes)"), S->SwapAtCall,
        FString(TEXT("nyyy")));
    TestTrue(TEXT("precondition: the swap is undone after the capture"),
        S->WatchedMesh.IsValid() && S->WatchedMesh->GetMaterial(0)->GetMaterial() != S->Config.ThermalPassMaterial->GetMaterial());
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestTrue(TEXT("capture 2 ran"), CaptureOnce(S, 2, PreviousNs));
    TestEqual(TEXT("the later captures: no call"), S->ShaderEngine.Calls, Start + TEXT(" ask wait ask"));

    // The next recording: what the pass draws is the scene's, and it may have gained materials.
    S->OnRecordingSessionStarted();
    TestEqual(TEXT("a recording start alone calls nothing (the swap is not in place)"), S->ShaderEngine.Calls,
        Start + TEXT(" ask wait ask"));
    // (Frame numbers and capture times run on: this test is not about a recording's numbering.)
    TestTrue(TEXT("the next recording's first capture ran"), CaptureOnce(S, 3, PreviousNs));
    TestTrue(TEXT("the next recording's second capture ran"), CaptureOnce(S, 4, PreviousNs));
    TestEqual(TEXT("the next recording's first capture: the rounds again, then nothing"), S->ShaderEngine.Calls,
        Start + TEXT(" ask wait ask ask wait ask"));
    TestEqual(TEXT("the next recording's rounds: with the swap in place"), S->SwapAtCall, FString(TEXT("nyyyyyy")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalFirstFrameShadersWorldSwitchTest,
    "RealisticSensors.Thermal.FirstFrameShaders.MaterialModeReadsTheWorldSwitch", TestFlags)

bool FRSThermalFirstFrameShadersWorldSwitchTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    // The first capture's ask leaves jobs to build with the wait off: its Warning, once.
    AddExpectedMessagePlain(WaitOffWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FTrueDepthSwitchScope NoDistancePicture(0);   // the rounds after the swap alone (.OwnMaterialsBeforeTheDistancePicture)
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!WS)
    {
        return false;
    }
    WS->bWaitForShadersAtRecordingStart = false;   // this test world's subsystem only
    // Asks: 0 the early ask (nothing); 1 the first capture's (work); after it, nothing.
    UTestShaderStepThermalSensor* S = StartWatchingSensor(*this, Fx, TEXT("FirstFrameShadersSwitch"),
        EThermalSourceMode::Material, { false, true });
    if (!S)
    {
        return false;
    }
    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestEqual(TEXT("the world's switch off, work at the first capture: one ask and no wait"), S->ShaderEngine.Calls,
        MaterialModeStartCalls(*S) + TEXT(" ask"));
    TestEqual(TEXT("that ask: with the swap in place"), S->SwapAtCall, FString(TEXT("ny")));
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
    UTestShaderStepThermalSensor* S = StartWatchingSensor(*this, Fx, TEXT("FirstFrameShadersStencil"),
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
    TestEqual(TEXT("stencil mode: no swap at any call (it has no material pass)"), S->SwapAtCall, FString(TEXT("nnnn")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalFirstFrameShadersOwnMaterialsBeforeTheDistancePictureTest,
    "RealisticSensors.Thermal.FirstFrameShaders.OwnMaterialsBeforeTheDistancePicture", TestFlags)

bool FRSThermalFirstFrameShadersOwnMaterialsBeforeTheDistancePictureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope DistancePicture(1);
    RealisticSensorsTests::FControllerFixture Fx;
    // Asks: 0 the early ask; per recording, the rounds before the distance picture (work, then nothing) and the
    // rounds after the swap (work, then nothing).
    UTestShaderStepThermalSensor* S = StartWatchingSensor(*this, Fx, TEXT("FirstFrameShadersOwnMaterials"),
        EThermalSourceMode::Material, { false, true, false, true, false, true, false, true, false });
    if (!S)
    {
        return false;
    }
    const FString Start = MaterialModeStartCalls(*S);
    const FString OneRecording = TEXT(" ask wait ask ask wait ask");
    int64 PreviousNs = INDEX_NONE;
    S->RendersAtCall.Reset();
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestEqual(TEXT("the first capture: the rounds before the distance picture, then the rounds after the swap"),
        S->ShaderEngine.Calls, Start + OneRecording);
    TestEqual(TEXT("the first rounds with the mesh in its own material, the second with the swap in place"),
        S->SwapAtCall, FString(TEXT("nnnnyyy")));
    TestEqual(TEXT("the first rounds before any render, the second after the distance picture"), S->RendersAtCall,
        FString(TEXT("000111")));
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestEqual(TEXT("a later capture: no call"), S->ShaderEngine.Calls, Start + OneRecording);

    S->OnRecordingSessionStarted();
    TestTrue(TEXT("the next recording's first capture ran"), CaptureOnce(S, 2, PreviousNs));
    TestEqual(TEXT("the next recording: both rounds again"), S->ShaderEngine.Calls, Start + OneRecording + OneRecording);
    TestEqual(TEXT("the next recording: in the same order"), S->SwapAtCall, FString(TEXT("nnnnyyynnnyyy")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalFirstFrameShadersAskForPassMaterialTest,
    "RealisticSensors.Thermal.FirstFrameShaders.MaterialModeAsksForThePassMaterialAtStart", TestFlags)

bool FRSThermalFirstFrameShadersAskForPassMaterialTest::RunTest(const FString& Parameters)
{
    // At its start a material-mode sensor asks for its pass material's map (on no mesh before the first swap), after the
    // early ask and without a wait; a stencil-mode sensor has no pass material to ask for (RS ADR-0053, decision 11).
    // No capture is made, so no readback is refused.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestShaderStepThermalSensor* S = StartWatchingSensor(*this, Fx, TEXT("FirstFrameShadersAskForMaterial"),
            EThermalSourceMode::Material, {});
        if (!S)
        {
            return false;
        }
        TestEqual(TEXT("material mode: the early ask, then the ask for the pass material, no wait"),
            S->ShaderEngine.Calls, MaterialModeStartCalls(*S));
    }
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestShaderStepThermalSensor* S = StartWatchingSensor(*this, Fx, TEXT("FirstFrameShadersAskForStencil"),
            EThermalSourceMode::Stencil, {});
        if (!S)
        {
            return false;
        }
        TestEqual(TEXT("stencil mode: the early ask only"), S->ShaderEngine.Calls, FString(TEXT("ask")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalFirstFrameShadersCompleteTest,
    "RealisticSensors.Thermal.FirstFrameShaders.PassMaterialCompleteAfterFirstCapture", TestFlags)

bool FRSThermalFirstFrameShadersCompleteTest::RunTest(const FString& Parameters)
{
    // What this test judges (a shader map) needs no readback; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    RealisticSensorsTests::FControllerFixture Fx;
    // One mesh for the pass to draw: the swap puts a MID of the pass material on it.
    if (!TestNotNull(TEXT("the cube spawned"), SpawnCube(Fx.World)))
    {
        return false;
    }
    UThermalSensor* S = AddThermalSensor<UThermalSensor>(Fx, TEXT("FirstFrameShadersComplete"), EThermalSourceMode::Material);
    static_cast<UCameraSensorBase*>(S)->InitializeSensor();
    if (!TestTrue(TEXT("initialized under this RHI"), S->IsInitialized())
        || !TestNotNull(TEXT("the sensor has its pass material"), S->Config.ThermalPassMaterial.Get())
        || !TestNotNull(TEXT("the test world has a scene"), Fx.World->Scene))
    {
        return false;
    }

    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));

    const FMaterialResource* Res = S->Config.ThermalPassMaterial->GetMaterialResource(Fx.World->Scene->GetShaderPlatform());
    if (!Res)
    {
        if (!FApp::CanEverRender())
        {
            // NOTE: under -nullrhi no material has a resource, so there is nothing to be complete: the test returns
            // true having checked NOTHING. Said in so many words, with the command that does run it. The "NOT RUN"
            // text is what tools/lanes/cpp_verdict.py (SELF_NOT_RUN_MARK) lists as checked nothing.
            AddWarning(FString::Printf(
                TEXT("NOT RUN: under NullRHI no material has a resource, so this test checked nothing and its pass "
                     "says nothing about the pass material's shaders. It runs with a real RHI only: %s"),
                RealRhiCommand));
            return true;
        }
        AddError(TEXT("the thermal pass material has no material resource for this shader platform under a real RHI"));
        return false;
    }
    TestTrue(TEXT("the pass material's shader map is complete after the recording's first capture (an incomplete "
                  "one draws the fallback material: its output decoded as thermal data)"),
             Res->IsGameThreadShaderMapComplete());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
