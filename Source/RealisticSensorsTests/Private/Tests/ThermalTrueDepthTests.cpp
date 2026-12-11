// ThermalTrueDepthTests.cpp — material-mode thermal checks each pixel against a distance picture taken with the
// scene's own materials (RS ADR-0055).
//
// PURPOSE
// The thermal pass draws every mesh with one thermal material, so it lost a leaf card's holes and the back of a
// surface whose own material is two-sided. Before the material swap the sensor now renders distances from its own view
// with every mesh's own material (RenderTrueDepthPicture); the two-sided pass drops a pixel whose distance does not
// match. So a back face is drawn only where the scene's own material draws it: the back of a one-sided surface is not
// in the distance picture, and the pass drops it. A see-through slot
// is not in that picture, so it draws through an UNCHECKED twin of its pass instance (UncheckedTwinOf), and every write
// to a pass instance reaches its twin through one door (SetPassScalar / SetPassTexture).
//
// WHAT IS DRIVEN (all under -nullrhi: nothing is drawn, every render still goes through RenderCapturePass, which the
// test sensor, UTestTrueDepthThermalSensor, notes)
//   .TwinTakesLaterWrites — a twin made from a pass instance reads the check off and the instance's values, and a
//     value written to the instance AFTER the twin was made reaches the twin. SEEN RED (2026-12-08): the twin's write
//     removed from SetPassScalar, the later value did not reach it.
//   .DistancePictureBeforeTheSwap — one capture of a world with an opaque and a see-through cube: the first render is
//     the distance picture (scene depth, into the sensor's own target, both cubes in their own materials, translucency
//     off), the second the thermal pass (both cubes swapped; the opaque one through the shared instance, the
//     see-through one through that instance's unchecked twin; no global illumination, sky lighting or shadows). The
//     twin is kept while used and dropped after a walk that did not use it.
//   .HideModeShowsWhatThePassDraws — UntaggedFallback Hide: the distance picture hides and shows exactly what the
//     thermal pass does (the walk's show-only list: the bound cube, not the untagged one).
//   .OwnPicturePerSensor — two sensors in one world: each has its own distance picture, sized like it, renders into
//     it, and its pass instances read it.
//   .SwitchOff — rs.Thermal.TrueDepth 0: no distance picture is rendered.
//   .OffForTheSunShadowMap — with the sun's shadow map on, the check's switch in the world's collection is off while
//     that map renders and on again for the thermal pass; with the check off it stays off for both. SEEN RED
//     (2026-12-09, UTC): the off-push before the sun's render removed, the switch read 1 at that render.
//   .HeldInstancesReadTheNewPicture — a re-init in place at another size with bAutoLabelOnInit off: the actor binding
//     and the inline instance the sensor kept, never written again, read the CURRENT distance picture (the re-init
//     reuses the picture object: same outer, same name). Measured 2026-12-09 (UTC): the same object, its new size.
//   .LogLineAtEveryChange — the check's log line comes once, and again at every change of the tolerances, a change
//     smaller than the old printed digits included, and names the sensor by owner actor and component. SEEN RED
//     (2026-12-09, UTC) on the text-judged version: no line for 0.5 -> 0.5001 cm.
//   .DepthShiftTwinTakesLaterWrites — the depth-shift twin (a slot whose own material has a Pixel Depth Offset) is
//     marked `bTrueDepthShift` 1, is another instance than the checked one and the unchecked twin, and takes a value
//     written to the instance after it was made. SEEN RED (2026-12-09, UTC): the depth-shift twins left out of
//     SetPassScalar, the later values did not reach it.
//   .DepthShiftingSlots — one capture of an opaque, a see-through and a depth-shifting cube: three instances (the
//     shared one, its unchecked twin, its depth-shift twin); the depth-shift twin kept while used and dropped after a
//     walk that did not use it; the log line says how many slots are depth-shifting, once and at a change. SEEN RED
//     (2026-12-09, UTC): with no slot found depth-shifting, the cube drew through the shared instance.
//   .AllowanceInTheCollection — rs.Thermal.TrueDepth.DepthShiftAllowanceCm defaults to 0, and at 0 the thermal pass
//     is sent the collection value it was sent before the allowance existed (w 0); 25 reaches w, below 0 and NaN as 0;
//     the check's log line names it and comes again at its change. SEEN RED (2026-12-09, UTC): w pushed as 0, it
//     read 0 at allowance 25.
//
// WHAT THIS IS NOT
// The pixel-level proof (a card's holes show the wall; a pane is drawn; the back of a two-sided surface is drawn and
// the back of a one-sided one is not), which needs a renderer: the testbed's stage for it.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.TrueDepth; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestTrueDepthThermalSensor.h"
#include "../TestNullRhiReadback.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "MaterialCachedData.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* const TranslucentMaterialPath = TEXT("/Engine/EngineDebugMaterials/M_SimpleTranslucent.M_SimpleTranslucent");

    /** A Manual material-mode test sensor of Size x Size on the fixture's host, registered, not started. */
    UTestTrueDepthThermalSensor* AddSensor(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, int32 Size = 16)
    {
        UTestTrueDepthThermalSensor* S = NewObject<UTestTrueDepthThermalSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = Size;
        S->ImageHeight = Size;
        S->Config.SourceMode = EThermalSourceMode::Material;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    bool Start(FAutomationTestBase& Test, UTestTrueDepthThermalSensor* S)
    {
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        return Test.TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())
            && Test.TestNotNull(TEXT("precondition: it has its pass material"), S->Config.ThermalPassMaterial.Get())
            && Test.TestNotNull(TEXT("precondition: it has its distance picture"), S->GetTrueDepthRT());
    }

    /** A cube with the engine's own material, or Material when given. Movable BEFORE SetStaticMesh (a spawned
     *  AStaticMeshActor's component is Static and refuses a mesh change). */
    UStaticMeshComponent* SpawnCube(UWorld* World, UMaterialInterface* Material = nullptr, const TCHAR* Tag = nullptr)
    {
        UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
        AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>();
        if (!Mesh || !Actor)
        {
            return nullptr;
        }
        if (Tag)
        {
            Actor->Tags.Add(FName(Tag));
        }
        UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        if (Material)
        {
            SMC->SetMaterial(0, Material);
        }
        return SMC;
    }

    bool CaptureOnce(UThermalSensor* S, int64 Frame, int64& PreviousNs)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
        PreviousNs = Timing.CaptureEndNs;
        return S->PerformCapture(Timing);
    }

    /** A transient opaque material whose Pixel Depth Offset input is connected (a constant of OffsetCm), with its graph
     *  analysed as a saved material's is (UMaterial::UpdateCachedExpressionData): what IsDepthShifting asks. */
    UMaterial* MakeDepthShiftingMaterial(float OffsetCm)
    {
        UMaterial* M = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
        UMaterialExpressionConstant* Offset = NewObject<UMaterialExpressionConstant>(M);
        Offset->R = OffsetCm;
        M->GetExpressionCollection().AddExpression(Offset);
        M->GetEditorOnlyData()->PixelDepthOffset.Expression = Offset;
        M->UpdateCachedExpressionData();
        return M;
    }

    /** The scalar Name of MID, or -12345 when it has none. */
    float ScalarOf(const UMaterialInstanceDynamic* MID, const TCHAR* Name)
    {
        float V = 0.0f;
        return (MID && MID->GetScalarParameterValue(FName(Name), V)) ? V : -12345.0f;
    }

    /** Counts the log lines that contain Needle while it is registered with GLog. */
    struct FLineCounter : public FOutputDevice
    {
        FString Needle;
        TArray<FString> Lines;
        explicit FLineCounter(const FString& InNeedle) : Needle(InNeedle) { GLog->AddOutputDevice(this); }
        virtual ~FLineCounter() override { GLog->RemoveOutputDevice(this); }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if (FCString::Strstr(V, *Needle))
            {
                Lines.Add(V);
            }
        }
        int32 Num() const
        {
            GLog->Flush();
            return Lines.Num();
        }
    };

    /** Sets a float console variable for its scope and puts the value it found back. */
    struct FFloatCVarScope
    {
        IConsoleVariable* Var = nullptr;
        float Saved = 0.0f;
        explicit FFloatCVarScope(const TCHAR* Name) : Var(IConsoleManager::Get().FindConsoleVariable(Name))
        {
            if (Var)
            {
                Saved = Var->GetFloat();
            }
        }
        void Set(float Value) const
        {
            if (Var)
            {
                Var->Set(Value, ECVF_SetByCode);
            }
        }
        ~FFloatCVarScope()
        {
            if (Var)
            {
                Var->Set(Saved, ECVF_SetByCode);
            }
        }
    };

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
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthTwinTakesLaterWritesTest,
    "RealisticSensors.Thermal.TrueDepth.TwinTakesLaterWrites", TestFlags)

bool FRSThermalTrueDepthTwinTakesLaterWritesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthTwinWrites"));
    if (!Start(*this, S))
    {
        return false;
    }
    UMaterialInstanceDynamic* Checked = S->GetAmbientMID();
    if (!TestNotNull(TEXT("precondition: the ambient pass instance"), Checked))
    {
        return false;
    }
    S->WriteScalar(Checked, TEXT("BaseT_C"), 11.5f);
    UMaterialInstanceDynamic* Twin = S->MakeTwin(Checked);
    if (!TestNotNull(TEXT("the twin was made"), Twin))
    {
        return false;
    }
    TestTrue(TEXT("the twin is another instance"), Twin != Checked);
    TestTrue(TEXT("asked again, the same twin"), S->MakeTwin(Checked) == Twin);
    TestEqual(TEXT("the twin's check is off"), ScalarOf(Twin, TEXT("bTrueDepthCheck")), 0.0f);
    TestTrue(TEXT("the checked instance's check is not off"), ScalarOf(Checked, TEXT("bTrueDepthCheck")) != 0.0f);
    TestEqual(TEXT("the twin starts with the instance's values"), ScalarOf(Twin, TEXT("BaseT_C")), 11.5f);
    UTexture* TwinDepth = nullptr;
    TestTrue(TEXT("the twin reads the sensor's distance picture"),
        Twin->GetTextureParameterValue(FName(TEXT("TrueDepthTex")), TwinDepth) && TwinDepth == S->GetTrueDepthRT());

    // The decisive part: a value written to the instance after the twin was made.
    S->WriteScalar(Checked, TEXT("BaseT_C"), 37.25f);
    S->WriteScalar(Checked, TEXT("bEmitMaterialId"), 1.0f);
    TestEqual(TEXT("a later BaseT_C reaches the twin"), ScalarOf(Twin, TEXT("BaseT_C")), 37.25f);
    TestEqual(TEXT("a later bEmitMaterialId reaches the twin"), ScalarOf(Twin, TEXT("bEmitMaterialId")), 1.0f);
    TestEqual(TEXT("and the twin's check stays off"), ScalarOf(Twin, TEXT("bTrueDepthCheck")), 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthBeforeTheSwapTest,
    "RealisticSensors.Thermal.TrueDepth.DistancePictureBeforeTheSwap", TestFlags)

bool FRSThermalTrueDepthBeforeTheSwapTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope Switch(1);
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterialInterface* Translucent = LoadObject<UMaterialInterface>(nullptr, TranslucentMaterialPath);
    if (!TestNotNull(TEXT("precondition: the engine's translucent material"), Translucent)
        || !TestEqual(TEXT("precondition: it is translucent"), (int32)Translucent->GetBlendMode(), (int32)BLEND_Translucent))
    {
        return false;
    }
    UStaticMeshComponent* Opaque = SpawnCube(Fx.World);
    UStaticMeshComponent* SeeThrough = SpawnCube(Fx.World, Translucent);
    if (!TestNotNull(TEXT("the opaque cube"), Opaque) || !TestNotNull(TEXT("the see-through cube"), SeeThrough))
    {
        return false;
    }
    UMaterialInterface* const OpaqueOwn = Opaque->GetMaterial(0);
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthBeforeSwap"));
    S->WatchedMeshes = { Opaque, SeeThrough };
    if (!Start(*this, S))
    {
        return false;
    }
    UMaterialInstanceDynamic* Shared = S->GetAmbientMID();   // both untagged cubes resolve to it

    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    if (!TestEqual(TEXT("two renders: the distance picture, then the thermal pass"), S->Renders.Num(), 2))
    {
        return false;
    }
    const FTrueDepthRenderSeen& Depth = S->Renders[0];
    const FTrueDepthRenderSeen& Pass = S->Renders[1];
    TestEqual(TEXT("the distance picture is scene depth"), (int32)Depth.Source, (int32)SCS_SceneDepth);
    TestTrue(TEXT("into the sensor's own target"), Depth.Target == S->GetTrueDepthRT());
    TestTrue(TEXT("with the opaque cube in its own material"), Depth.WatchedMaterials[0] == OpaqueOwn);
    TestTrue(TEXT("with the see-through cube in its own material"), Depth.WatchedMaterials[1] == Translucent);
    TestFalse(TEXT("the distance picture draws no translucency"), Depth.bTranslucency);
    TestTrue(TEXT("the thermal pass renders into another target"), Pass.Target != S->GetTrueDepthRT());

    UMaterialInstanceDynamic* Twin = S->FindTwin(Shared);
    TestNotNull(TEXT("the see-through slot made a twin of the shared instance"), Twin);
    TestEqual(TEXT("one twin"), S->NumTwins(), 1);
    TestTrue(TEXT("the opaque cube draws through the shared (checked) instance"), Pass.WatchedMaterials[0] == Shared);
    TestTrue(TEXT("the see-through cube draws through its twin"), Twin && Pass.WatchedMaterials[1] == Twin);
    TestEqual(TEXT("the twin's check is off"), ScalarOf(Twin, TEXT("bTrueDepthCheck")), 0.0f);
    TestFalse(TEXT("the thermal pass: no global illumination"), Pass.bGlobalIllumination);
    TestFalse(TEXT("the thermal pass: no Lumen global illumination"), Pass.bLumenGlobalIllumination);
    TestFalse(TEXT("the thermal pass: no sky lighting"), Pass.bSkyLighting);
    TestFalse(TEXT("the thermal pass: no dynamic shadows"), Pass.bDynamicShadows);
    TestTrue(TEXT("after the capture both cubes have their own materials back"),
        Opaque->GetMaterial(0) == OpaqueOwn && SeeThrough->GetMaterial(0) == Translucent);

    S->Renders.Reset();
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestTrue(TEXT("a twin in use is kept: the same one the next capture"), S->FindTwin(Shared) == Twin);

    SeeThrough->SetMaterial(0, nullptr);   // nothing see-through any more
    S->Renders.Reset();
    TestTrue(TEXT("capture 2 ran"), CaptureOnce(S, 2, PreviousNs));
    TestEqual(TEXT("a twin the walk did not use is dropped"), S->NumTwins(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthHideModeTest,
    "RealisticSensors.Thermal.TrueDepth.HideModeShowsWhatThePassDraws", TestFlags)

bool FRSThermalTrueDepthHideModeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope Switch(1);
    RealisticSensorsTests::FControllerFixture Fx;
    UStaticMeshComponent* Bound = SpawnCube(Fx.World, nullptr, TEXT("RS_Thermal=45"));
    UStaticMeshComponent* Untagged = SpawnCube(Fx.World);
    if (!TestNotNull(TEXT("the bound cube"), Bound) || !TestNotNull(TEXT("the untagged cube"), Untagged))
    {
        return false;
    }
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthHide"));
    S->Config.UntaggedFallback = EUntaggedFallback::Hide;
    if (!Start(*this, S))
    {
        return false;
    }
    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    if (!TestEqual(TEXT("two renders: the distance picture, then the thermal pass"), S->Renders.Num(), 2))
    {
        return false;
    }
    const FTrueDepthRenderSeen& Depth = S->Renders[0];
    const FTrueDepthRenderSeen& Pass = S->Renders[1];
    const TArray<const UPrimitiveComponent*> BoundOnly = { Bound };
    TestEqual(TEXT("precondition: the thermal pass shows only its list"), (int32)Pass.RenderMode,
        (int32)ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList);
    TestTrue(TEXT("precondition: the list is the bound cube alone"), Pass.ShowOnly == BoundOnly);
    TestEqual(TEXT("the distance picture shows only a list too"), (int32)Depth.RenderMode,
        (int32)ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList);
    TestTrue(TEXT("the same list: the untagged cube, hidden in the pass, is hidden in the distance picture"),
        Depth.ShowOnly == BoundOnly);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthOwnPictureTest,
    "RealisticSensors.Thermal.TrueDepth.OwnPicturePerSensor", TestFlags)

bool FRSThermalTrueDepthOwnPictureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope Switch(1);
    RealisticSensorsTests::FControllerFixture Fx;
    if (!TestNotNull(TEXT("a cube"), SpawnCube(Fx.World)))
    {
        return false;
    }
    UTestTrueDepthThermalSensor* A = AddSensor(Fx, TEXT("TrueDepthOwnA"), 16);
    UTestTrueDepthThermalSensor* B = AddSensor(Fx, TEXT("TrueDepthOwnB"), 24);
    if (!Start(*this, A) || !Start(*this, B))
    {
        return false;
    }
    TestTrue(TEXT("two distance pictures, not one shared"), A->GetTrueDepthRT() != B->GetTrueDepthRT());
    TestEqual(TEXT("A's is A's size"), A->GetTrueDepthRT()->SizeX, 16);
    TestEqual(TEXT("B's is B's size"), B->GetTrueDepthRT()->SizeX, 24);
    int64 PreviousA = INDEX_NONE;
    int64 PreviousB = INDEX_NONE;
    TestTrue(TEXT("A captured"), CaptureOnce(A, 0, PreviousA));
    TestTrue(TEXT("B captured"), CaptureOnce(B, 0, PreviousB));
    for (UTestTrueDepthThermalSensor* S : { A, B })
    {
        const FString Who = S->GetName();
        TestTrue(FString::Printf(TEXT("%s rendered its distance picture into its own target"), *Who),
            S->Renders.Num() > 0 && S->Renders[0].Target == S->GetTrueDepthRT());
        UTexture* Read = nullptr;
        TestTrue(FString::Printf(TEXT("%s's pass instance reads its own distance picture"), *Who),
            S->GetAmbientMID() && S->GetAmbientMID()->GetTextureParameterValue(FName(TEXT("TrueDepthTex")), Read)
            && Read == S->GetTrueDepthRT());
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthSwitchOffTest,
    "RealisticSensors.Thermal.TrueDepth.SwitchOff", TestFlags)

bool FRSThermalTrueDepthSwitchOffTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope Switch(0);
    RealisticSensorsTests::FControllerFixture Fx;
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthSwitchOff"));
    if (!Start(*this, S))
    {
        return false;
    }
    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestEqual(TEXT("one render: the thermal pass, no distance picture"), S->Renders.Num(), 1);
    TestTrue(TEXT("and it is not the distance picture"),
        S->Renders.Num() == 1 && S->Renders[0].Target != S->GetTrueDepthRT());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthOffForTheSunShadowMapTest,
    "RealisticSensors.Thermal.TrueDepth.OffForTheSunShadowMap", TestFlags)

bool FRSThermalTrueDepthOffForTheSunShadowMapTest::RunTest(const FString& Parameters)
{
    // The sun's view is a second camera drawing the swapped meshes; with the check on it would compare its pixels with
    // THIS camera's distance picture at the same screen position and push them away (no cast shadow from a swapped
    // mesh). No stage shows it: see the commit that added this test.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    for (const int32 SwitchValue : { 1, 0 })
    {
        FTrueDepthSwitchScope Switch(SwitchValue);
        RealisticSensorsTests::FControllerFixture Fx;
        if (!TestNotNull(TEXT("a cube"), SpawnCube(Fx.World)))
        {
            return false;
        }
        UTestTrueDepthThermalSensor* S = AddSensor(Fx, SwitchValue ? TEXT("TrueDepthSunOn") : TEXT("TrueDepthSunOff"));
        S->bThermalUsesSunShadowDepthMap = true;
        if (!Start(*this, S))
        {
            return false;
        }
        const FString Case = FString::Printf(TEXT("rs.Thermal.TrueDepth %d"), SwitchValue);
        int64 PreviousNs = INDEX_NONE;
        for (int64 Frame = 0; Frame < 2; ++Frame)
        {
            S->Renders.Reset();
            S->SunShadowSwitch.Reset();
            TestTrue(FString::Printf(TEXT("%s: capture %lld ran"), *Case, Frame), CaptureOnce(S, Frame, PreviousNs));
            if (!TestEqual(FString::Printf(TEXT("%s: one sun shadow map render"), *Case), S->SunShadowSwitch.Num(), 1)
                || !TestTrue(FString::Printf(TEXT("%s: and a thermal pass"), *Case), S->Renders.Num() > 0))
            {
                return false;
            }
            TestEqual(FString::Printf(TEXT("%s: the switch is off while the sun's map renders"), *Case),
                S->SunShadowSwitch[0], 0.0f);
            const FTrueDepthRenderSeen& Pass = S->Renders.Last();
            TestTrue(FString::Printf(TEXT("%s: the last render is the thermal pass"), *Case),
                Pass.Target != S->GetTrueDepthRT());
            TestEqual(FString::Printf(TEXT("%s: the switch for the thermal pass"), *Case),
                Pass.TrueDepthSwitch, SwitchValue ? 1.0f : 0.0f);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthHeldInstancesTest,
    "RealisticSensors.Thermal.TrueDepth.HeldInstancesReadTheNewPicture", TestFlags)

bool FRSThermalTrueDepthHeldInstancesTest::RunTest(const FString& Parameters)
{
    FTrueDepthSwitchScope Switch(1);
    RealisticSensorsTests::FControllerFixture Fx;
    UStaticMeshComponent* Bound = SpawnCube(Fx.World, nullptr, TEXT("RS_Thermal=45"));
    if (!TestNotNull(TEXT("the bound cube"), Bound))
    {
        return false;
    }
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthHeld"), 16);
    if (!Start(*this, S))
    {
        return false;
    }
    const auto BindingOf = [S, Bound]() -> UMaterialInstanceDynamic*
    {
        for (const FThermalMaterialModeBinding& B : S->ActorMIDBindings)
        {
            if (B.Actor.Get() == Bound->GetOwner())
            {
                return B.MID;
            }
        }
        return nullptr;
    };
    const auto Reads = [](const UMaterialInstanceDynamic* MID) -> const UTexture*
    {
        UTexture* T = nullptr;
        return (MID && MID->GetTextureParameterValue(FName(TEXT("TrueDepthTex")), T)) ? T : nullptr;
    };
    FMaterialThermal Inline;
    Inline.Emissivity = 0.83f;
    UMaterialInstanceDynamic* const BindingMID = BindingOf();
    UMaterialInstanceDynamic* const InlineMID = S->GetOrCreateInlineMID(Inline);
    const UTextureRenderTarget2D* const FirstPicture = S->GetTrueDepthRT();
    if (!TestNotNull(TEXT("precondition: the cube is bound"), BindingMID)
        || !TestNotNull(TEXT("precondition: an inline instance"), InlineMID)
        || !TestTrue(TEXT("precondition: both read the first picture"),
            Reads(BindingMID) == FirstPicture && Reads(InlineMID) == FirstPicture))
    {
        return false;
    }

    // A re-init in place at another size (a resolution change between sessions), the labels not scanned again.
    S->Config.bAutoLabelOnInit = false;
    S->ShutdownSensor();
    S->ImageWidth = 24;
    S->ImageHeight = 24;
    if (!Start(*this, S))
    {
        return false;
    }
    const UTextureRenderTarget2D* const NewPicture = S->GetTrueDepthRT();
    TestTrue(TEXT("the current distance picture is the new size"), NewPicture && NewPicture->SizeX == 24);
    TestTrue(TEXT("the binding was kept (the same instance)"), BindingOf() == BindingMID);
    TestTrue(TEXT("the inline instance was kept"), S->InlineOverrideMIDs.FindRef(Inline.LevelHash()) == InlineMID);
    TestTrue(TEXT("the kept binding reads the current picture"), Reads(BindingMID) == NewPicture);
    TestTrue(TEXT("the kept inline instance reads the current picture"), Reads(InlineMID) == NewPicture);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthLogLineAtEveryChangeTest,
    "RealisticSensors.Thermal.TrueDepth.LogLineAtEveryChange", TestFlags)

bool FRSThermalTrueDepthLogLineAtEveryChangeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope Switch(1);
    FFloatCVarScope Abs(TEXT("rs.Thermal.TrueDepth.AbsTolCm"));
    FFloatCVarScope Rel(TEXT("rs.Thermal.TrueDepth.RelTol"));
    if (!TestNotNull(TEXT("precondition: the abs tolerance variable"), Abs.Var)
        || !TestNotNull(TEXT("precondition: the rel tolerance variable"), Rel.Var))
    {
        return false;
    }
    Abs.Set(0.5f);
    Rel.Set(0.0005f);
    RealisticSensorsTests::FControllerFixture Fx;
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthLogLine"));
    if (!Start(*this, S))
    {
        return false;
    }
    FLineCounter On(TEXT("true-depth check on"));
    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    TestEqual(TEXT("the first capture says it"), On.Num(), 1);
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestEqual(TEXT("nothing changed: no second line"), On.Num(), 1);
    Abs.Set(0.5001f);   // printed with three decimals this read "0.500", the same text
    TestTrue(TEXT("capture 2 ran"), CaptureOnce(S, 2, PreviousNs));
    TestEqual(TEXT("an abs change below the old printed digits: a line"), On.Num(), 2);
    Rel.Set(0.000500001f);
    TestTrue(TEXT("capture 3 ran"), CaptureOnce(S, 3, PreviousNs));
    TestEqual(TEXT("a rel change below the old printed digits: a line"), On.Num(), 3);
    if (On.Lines.Num() == 3)
    {
        TestTrue(TEXT("and the line shows the new values"), On.Lines[1] != On.Lines[0] && On.Lines[2] != On.Lines[1]);
        const FString Who = FString::Printf(TEXT("ThermalSensor[%s.%s]"), *Fx.HostActor->GetName(), *S->GetName());
        TestTrue(FString::Printf(TEXT("the line names the sensor by owner and component: %s"), *Who),
            On.Lines[0].Contains(Who, ESearchCase::CaseSensitive));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthDepthShiftTwinWritesTest,
    "RealisticSensors.Thermal.TrueDepth.DepthShiftTwinTakesLaterWrites", TestFlags)

bool FRSThermalTrueDepthDepthShiftTwinWritesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthShiftTwinWrites"));
    if (!Start(*this, S))
    {
        return false;
    }
    UMaterialInstanceDynamic* Checked = S->GetAmbientMID();
    if (!TestNotNull(TEXT("precondition: the ambient pass instance"), Checked))
    {
        return false;
    }
    S->WriteScalar(Checked, TEXT("BaseT_C"), 11.5f);
    UMaterialInstanceDynamic* Shift = S->MakeDepthShiftTwin(Checked);
    UMaterialInstanceDynamic* Unchecked = S->MakeTwin(Checked);
    if (!TestNotNull(TEXT("the depth-shift twin was made"), Shift) || !TestNotNull(TEXT("and the unchecked one"), Unchecked))
    {
        return false;
    }
    TestTrue(TEXT("three instances: checked, unchecked and depth-shifting never share one"),
        Shift != Checked && Shift != Unchecked && Unchecked != Checked);
    TestTrue(TEXT("asked again, the same depth-shift twin"), S->MakeDepthShiftTwin(Checked) == Shift);
    TestEqual(TEXT("the depth-shift twin is marked"), ScalarOf(Shift, TEXT("bTrueDepthShift")), 1.0f);
    TestTrue(TEXT("its check is not off"), ScalarOf(Shift, TEXT("bTrueDepthCheck")) != 0.0f);
    TestTrue(TEXT("the checked instance is not marked"), ScalarOf(Checked, TEXT("bTrueDepthShift")) != 1.0f);
    TestTrue(TEXT("nor the unchecked twin"), ScalarOf(Unchecked, TEXT("bTrueDepthShift")) != 1.0f);
    TestEqual(TEXT("the depth-shift twin starts with the instance's values"), ScalarOf(Shift, TEXT("BaseT_C")), 11.5f);
    UTexture* ShiftDepth = nullptr;
    TestTrue(TEXT("the depth-shift twin reads the sensor's distance picture"),
        Shift->GetTextureParameterValue(FName(TEXT("TrueDepthTex")), ShiftDepth) && ShiftDepth == S->GetTrueDepthRT());

    // The decisive part: values written to the instance after the twins were made reach both.
    S->WriteScalar(Checked, TEXT("BaseT_C"), 37.25f);
    S->WriteScalar(Checked, TEXT("bEmitMaterialId"), 1.0f);
    TestEqual(TEXT("a later BaseT_C reaches the depth-shift twin"), ScalarOf(Shift, TEXT("BaseT_C")), 37.25f);
    TestEqual(TEXT("a later bEmitMaterialId reaches the depth-shift twin"), ScalarOf(Shift, TEXT("bEmitMaterialId")), 1.0f);
    TestEqual(TEXT("and the unchecked twin"), ScalarOf(Unchecked, TEXT("BaseT_C")), 37.25f);
    TestEqual(TEXT("and the depth-shift twin stays marked"), ScalarOf(Shift, TEXT("bTrueDepthShift")), 1.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthDepthShiftingSlotsTest,
    "RealisticSensors.Thermal.TrueDepth.DepthShiftingSlots", TestFlags)

bool FRSThermalTrueDepthDepthShiftingSlotsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope Switch(1);
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterialInterface* Translucent = LoadObject<UMaterialInterface>(nullptr, TranslucentMaterialPath);
    UMaterial* Shifting = MakeDepthShiftingMaterial(5.0f);
    if (!TestNotNull(TEXT("precondition: the engine's translucent material"), Translucent)
        || !TestTrue(TEXT("precondition: the test material's graph has a Pixel Depth Offset"),
            Shifting->GetCachedExpressionData().IsPropertyConnected(MP_PixelDepthOffset))
        || !TestTrue(TEXT("precondition: the test material is opaque"), Shifting->GetBlendMode() == BLEND_Opaque))
    {
        return false;
    }
    UStaticMeshComponent* Opaque = SpawnCube(Fx.World);
    UStaticMeshComponent* SeeThrough = SpawnCube(Fx.World, Translucent);
    UStaticMeshComponent* Shifted = SpawnCube(Fx.World, Shifting);
    if (!TestNotNull(TEXT("the opaque cube"), Opaque) || !TestNotNull(TEXT("the see-through cube"), SeeThrough)
        || !TestNotNull(TEXT("the depth-shifting cube"), Shifted))
    {
        return false;
    }
    TestFalse(TEXT("precondition: the engine's own material has no Pixel Depth Offset"),
        Opaque->GetMaterial(0)->GetCachedExpressionData().IsPropertyConnected(MP_PixelDepthOffset));
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthShiftSlots"));
    S->WatchedMeshes = { Opaque, SeeThrough, Shifted };
    if (!Start(*this, S))
    {
        return false;
    }
    UMaterialInstanceDynamic* Shared = S->GetAmbientMID();   // every untagged cube resolves to it

    FLineCounter Line(TEXT("depth-shifting slot(s)"));
    int64 PreviousNs = INDEX_NONE;
    TestTrue(TEXT("capture 0 ran"), CaptureOnce(S, 0, PreviousNs));
    if (!TestEqual(TEXT("two renders: the distance picture, then the thermal pass"), S->Renders.Num(), 2))
    {
        return false;
    }
    const FTrueDepthRenderSeen& Depth = S->Renders[0];
    const FTrueDepthRenderSeen& Pass = S->Renders[1];
    TestTrue(TEXT("the distance picture draws the depth-shifting cube in its own material"),
        Depth.WatchedMaterials[2] == Shifting);
    UMaterialInstanceDynamic* Unchecked = S->FindTwin(Shared);
    UMaterialInstanceDynamic* Shift = S->FindDepthShiftTwin(Shared);
    TestNotNull(TEXT("the depth-shifting slot made a depth-shift twin of the shared instance"), Shift);
    TestEqual(TEXT("one depth-shift twin"), S->NumDepthShiftTwins(), 1);
    TestTrue(TEXT("the opaque cube draws through the shared (checked) instance"), Pass.WatchedMaterials[0] == Shared);
    TestTrue(TEXT("the see-through cube draws through its unchecked twin"),
        Unchecked && Pass.WatchedMaterials[1] == Unchecked);
    TestTrue(TEXT("the depth-shifting cube draws through its depth-shift twin"), Shift && Pass.WatchedMaterials[2] == Shift);
    TestTrue(TEXT("three kinds, three instances"), Shift != Unchecked && Shift != Shared);
    TestEqual(TEXT("the depth-shift twin is marked"), ScalarOf(Shift, TEXT("bTrueDepthShift")), 1.0f);
    TestTrue(TEXT("after the capture the depth-shifting cube has its own material back"),
        Shifted->GetMaterial(0) == Shifting);
    if (TestEqual(TEXT("the first capture says how many slots are depth-shifting"), Line.Num(), 1))
    {
        const FString Who = FString::Printf(TEXT("ThermalSensor[%s.%s]: 1 depth-shifting slot(s)"),
            *Fx.HostActor->GetName(), *S->GetName());
        TestTrue(FString::Printf(TEXT("one, named by owner and component: %s"), *Who),
            Line.Lines[0].Contains(Who, ESearchCase::CaseSensitive));
    }

    S->Renders.Reset();
    TestTrue(TEXT("capture 1 ran"), CaptureOnce(S, 1, PreviousNs));
    TestTrue(TEXT("a depth-shift twin in use is kept: the same one the next capture"), S->FindDepthShiftTwin(Shared) == Shift);
    TestEqual(TEXT("nothing changed: no second line"), Line.Num(), 1);

    Shifted->SetMaterial(0, nullptr);   // nothing depth-shifting any more
    S->Renders.Reset();
    TestTrue(TEXT("capture 2 ran"), CaptureOnce(S, 2, PreviousNs));
    TestEqual(TEXT("a depth-shift twin the walk did not use is dropped"), S->NumDepthShiftTwins(), 0);
    if (TestEqual(TEXT("a change of the number: a line"), Line.Num(), 2))
    {
        TestTrue(TEXT("and it says 0"), Line.Lines[1].Contains(TEXT("]: 0 depth-shifting slot(s)")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalTrueDepthAllowanceTest,
    "RealisticSensors.Thermal.TrueDepth.AllowanceInTheCollection", TestFlags)

bool FRSThermalTrueDepthAllowanceTest::RunTest(const FString& Parameters)
{
    // The allowance reaches the material as TrueDepth_Params.w, beside the tolerances. At its default 0 the collection
    // holds what it held before the allowance existed (w was 0), and the material then checks a depth-shifting slot
    // as every other slot (the testbed's S15_TrueDepth shows the pixels).
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    FTrueDepthSwitchScope Switch(1);
    FFloatCVarScope Abs(TEXT("rs.Thermal.TrueDepth.AbsTolCm"));
    FFloatCVarScope Rel(TEXT("rs.Thermal.TrueDepth.RelTol"));
    FFloatCVarScope Allowance(TEXT("rs.Thermal.TrueDepth.DepthShiftAllowanceCm"));
    if (!TestNotNull(TEXT("precondition: the allowance variable"), Allowance.Var))
    {
        return false;
    }
    TestEqual(TEXT("its default is 0 (no allowance)"), FCString::Atof(*Allowance.Var->GetDefaultValue()), 0.0f);
    Abs.Set(0.5f);
    Rel.Set(0.0005f);
    Allowance.Set(0.0f);
    RealisticSensorsTests::FControllerFixture Fx;
    UTestTrueDepthThermalSensor* S = AddSensor(Fx, TEXT("TrueDepthAllowance"));
    if (!Start(*this, S))
    {
        return false;
    }
    FLineCounter On(TEXT("true-depth check on"));
    int64 PreviousNs = INDEX_NONE;
    int64 Frame = 0;
    const auto PassParams = [&]() -> FLinearColor
    {
        S->Renders.Reset();
        TestTrue(FString::Printf(TEXT("capture %lld ran"), Frame), CaptureOnce(S, Frame, PreviousNs));
        ++Frame;
        return S->Renders.Num() > 0 ? S->Renders.Last().TrueDepthParams : FLinearColor(-1.0f, -1.0f, -1.0f, -1.0f);
    };
    const FLinearColor Today = PassParams();
    TestTrue(FString::Printf(TEXT("allowance 0: the thermal pass is sent (1, 0.5, 0.0005, 0), as before the allowance: %s"),
        *Today.ToString()), Today == FLinearColor(1.0f, 0.5f, 0.0005f, 0.0f));
    if (TestEqual(TEXT("the first capture says it"), On.Num(), 1))
    {
        TestTrue(TEXT("and names the allowance"), On.Lines[0].Contains(TEXT("depth-shift allowance 0 cm")));
    }
    Allowance.Set(25.0f);
    TestEqual(TEXT("allowance 25: w is 25"), PassParams().A, 25.0f);
    if (TestEqual(TEXT("a change of the allowance: a line"), On.Num(), 2))
    {
        TestTrue(TEXT("naming the new value"), On.Lines[1].Contains(TEXT("depth-shift allowance 25 cm")));
    }
    Allowance.Set(-3.0f);
    TestEqual(TEXT("allowance -3: below 0 counts as 0"), PassParams().A, 0.0f);
    Allowance.Set(std::numeric_limits<float>::quiet_NaN());
    TestEqual(TEXT("allowance NaN: as 0"), PassParams().A, 0.0f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
