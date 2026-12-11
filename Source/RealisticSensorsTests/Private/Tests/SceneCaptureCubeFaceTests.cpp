// SceneCaptureCubeFaceTests.cpp — each cube face looks along the axis it is named for (RS ADR-0046).
//
// PURPOSE
// A face is a USceneCaptureComponent2D attached at FaceRotations[i], and a scene capture looks
// along its own +X. RS 264a0685 (2026-02-16) negated the whole table, which turned the four
// horizontal faces round: PosX looked along -X, PosY along -Y (measured on rsforge's fixture: the
// planar camera at the cube's pose correlated 0.94 with NegX, 0.05 with PosX).
//
//   CubeSensor.Faces.LookAlongTheirNames
//       The table: FaceRotations[i].Vector() is face i's named axis, and each face's up vector
//       (the image's top) is the one it had before the fix, so roll did not change. Any RHI.
//   CubeSensor.Faces.RenderTheirNamedAxis
//       A real render: a cube at identity, a red unlit marker at +X and a green one at +Y. After
//       one capture PosX's centre pixel is red and PosY's green, and NegX's and NegY's centres
//       are the empty background. Needs a REAL RHI: under -nullrhi nothing renders, so it says
//       "NOT RUN" in a warning and returns true (the full lane's cpp-gpu step fails a NOT RUN).
//
// Both seen red on RS d3748e54's table (+X yaw 180, -X yaw 0, +Y yaw -90, -Y yaw 90).
//
// HOW TO RUN — the table under -nullrhi with the suite; the render with a real RHI, as the full lane's
// cpp-gpu step runs it. From WSL, against the testbed:
//   "/mnt/c/Program Files/Epic Games/UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" \
//     '<testbed>\RealisticSensorsTestbed.uproject' \
//     -unattended -RenderOffScreen -NoLiveCoding -NoTextureStreaming \
//     '-ExecCmds=Automation RunTests RealisticSensors.CubeSensor.Faces;Quit' '-ReportExportPath=<scratch>\cube_faces'

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/RotationMatrix.h"
#include "Misc/App.h"
#include "TextureResource.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Face order of USceneCaptureCubeSensor::FaceNames. */
    const TCHAR* const FaceName[6] = { TEXT("PosX"), TEXT("NegX"), TEXT("PosY"), TEXT("NegY"), TEXT("PosZ"), TEXT("NegZ") };
    const FVector NamedAxis[6] = {
        FVector(1, 0, 0), FVector(-1, 0, 0), FVector(0, 1, 0), FVector(0, -1, 0), FVector(0, 0, 1), FVector(0, 0, -1) };
    /** Each face's up vector, FRotationMatrix(FaceRotations[i]).GetUnitAxis(EAxis::Z), MEASURED on the table
     *  before the fix (RS d3748e54: yaw-only rows for the four horizontal faces, pitch +-90 for PosZ / NegZ, roll 0
     *  on every row). Written here as constants, not recomputed from the table: the fix must not change them. */
    const FVector UpBeforeTheFix[6] = {
        FVector(0, 0, 1), FVector(0, 0, 1), FVector(0, 0, 1), FVector(0, 0, 1), FVector(-1, 0, 0), FVector(1, 0, 0) };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCubeFacesLookAlongTheirNamesTest,
    "RealisticSensors.CubeSensor.Faces.LookAlongTheirNames", TestFlags)

bool FRSCubeFacesLookAlongTheirNamesTest::RunTest(const FString& Parameters)
{
    static_assert(USceneCaptureCubeSensor::NumFaces == 6, "six faces");
    for (int32 Face = 0; Face < 6; ++Face)
    {
        TestEqual(TEXT("FaceNames order"), FString(USceneCaptureCubeSensor::FaceNames[Face]), FString(FaceName[Face]));
        const FRotator& R = USceneCaptureCubeSensor::FaceRotations[Face];
        const FVector Look = R.Vector();
        TestTrue(FString::Printf(TEXT("%s looks along its named axis %s (FaceRotations %s looks along %s)"),
                     FaceName[Face], *NamedAxis[Face].ToString(), *R.ToString(), *Look.ToString()),
                 Look.Equals(NamedAxis[Face], 1e-6));
        const FVector Up = FRotationMatrix(R).GetUnitAxis(EAxis::Z);
        TestTrue(FString::Printf(TEXT("%s keeps its up vector %s (now %s): roll unchanged"),
                     FaceName[Face], *UpBeforeTheFix[Face].ToString(), *Up.ToString()),
                 Up.Equals(UpBeforeTheFix[Face], 1e-6));
    }
    return true;
}

namespace
{
    /** An unlit material whose emissive is the vector parameter "Color": a marker that renders without a light. */
    UMaterial* MakeUnlitColorMaterial()
    {
        UMaterial* M = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
        M->SetShadingModel(MSM_Unlit);
        UMaterialExpressionVectorParameter* Color = NewObject<UMaterialExpressionVectorParameter>(M);
        Color->Material = M;
        Color->ParameterName = TEXT("Color");
        Color->DefaultValue = FLinearColor::White;
        M->GetExpressionCollection().AddExpression(Color);
        M->GetEditorOnlyData()->EmissiveColor.Connect(0, Color);
        M->PostEditChange();
        return M;
    }

    /** A 2 m cube at Location whose one slot is Material. Mobility MUST be Movable BEFORE SetStaticMesh: a spawned
     *  AStaticMeshActor's component is Static and refuses a mesh change. */
    AStaticMeshActor* SpawnMarker(UWorld* World, const FVector& Location, UMaterialInterface* Material)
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
        SMC->SetMaterial(0, Material);
        Actor->SetActorLocation(Location);
        Actor->SetActorScale3D(FVector(2.0));
        return Actor;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCubeFacesRenderTheirNamedAxisTest,
    "RealisticSensors.CubeSensor.Faces.RenderTheirNamedAxis", TestFlags)

bool FRSCubeFacesRenderTheirNamedAxisTest::RunTest(const FString& Parameters)
{
    // FApp::CanEverRender is false under -nullrhi (it parses the flag), and needs no RHI module link.
    if (!FApp::CanEverRender())
    {
        // NOTE: under -nullrhi no render target has a resource and nothing renders, so there is no pixel to
        // read. Said out loud rather than passed silently; "NOT RUN" is what tools/lanes/cpp_verdict.py
        // (SELF_NOT_RUN_MARK) lists, and the full lane's cpp-gpu step fails it on a real RHI.
        AddWarning(TEXT("NOT RUN: under NullRHI nothing renders, so this test checked nothing and its pass says "
                        "nothing about which way the cube faces look. It runs with a real RHI only: -RenderOffScreen "
                        "(command at the top of SceneCaptureCubeFaceTests.cpp)"));
        return true;
    }

    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Unlit = MakeUnlitColorMaterial();
    UMaterialInstanceDynamic* Red = UMaterialInstanceDynamic::Create(Unlit, Fx.World);
    UMaterialInstanceDynamic* Green = UMaterialInstanceDynamic::Create(Unlit, Fx.World);
    Red->SetVectorParameterValue(TEXT("Color"), FLinearColor(1, 0, 0));
    Green->SetVectorParameterValue(TEXT("Color"), FLinearColor(0, 1, 0));
    // A draw before the shader map is complete renders the engine's fallback material instead (the editor compiles
    // on demand): complete it first. A MID shares its parent's map.
    Unlit->EnsureIsComplete();

    // The host is at the origin with no rotation, so the sensor's frame is the world's. 5 m out, 2 m wide: the
    // centre of the face looking at a marker is on it, and no other face sees it (|x| < y for +Y's frustum).
    const bool bSpawned = SpawnMarker(Fx.World, FVector(500, 0, 0), Red) && SpawnMarker(Fx.World, FVector(0, 500, 0), Green);
    if (!TestTrue(TEXT("the two markers spawned"), bSpawned))
    {
        return false;
    }

    constexpr int32 Res = 64;
    USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor, FName(TEXT("CubeFaces")));
    Cube->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Cube->GetCommonSettings().bExportConfigMetadata = false;
    Cube->GetCommonSettings().bExportFrameMetadata = false;
    Cube->Outputs.bEnabled = false;   // the pixels are read from the faces' render targets; no file is written
    Cube->FaceResolution = Res;
    Cube->bUsingLumen = false;
    Fx.HostActor->AddInstanceComponent(Cube);
    Cube->RegisterComponent();
    Cube->InitializeSensor();
    if (!TestTrue(TEXT("the cube initialized"), Cube->IsInitialized()))
    {
        return false;
    }

    int64 PreviousNs = INDEX_NONE;
    // A session's first capture drains the render thread (USceneCaptureCubeSensor::ProcessCapture), and ReadPixels
    // below waits for the GPU: the faces hold this capture when they are read.
    Cube->PerformCapture(FSensorTimingInfo::AtCapture(0, 1.0, PreviousNs));

    FColor Centre[6];
    bool bRead = true;
    for (int32 Face = 0; Face < 6; ++Face)
    {
        UTextureRenderTarget2D* RT = Cube->FaceRenderTargets.IsValidIndex(Face) ? Cube->FaceRenderTargets[Face].Get() : nullptr;
        FTextureRenderTargetResource* Resource = RT ? RT->GameThread_GetRenderTargetResource() : nullptr;
        TArray<FColor> Pixels;
        if (!Resource || !Resource->ReadPixels(Pixels) || Pixels.Num() != Res * Res)
        {
            AddError(FString::Printf(TEXT("%s: the face's render target could not be read"), FaceName[Face]));
            bRead = false;
            continue;
        }
        Centre[Face] = Pixels[(Res / 2) * Res + Res / 2];
    }
    static_cast<ISensorInterface*>(Cube)->ShutdownSensor();
    if (!bRead)
    {
        return false;
    }

    auto Says = [](const FColor& C) { return FString::Printf(TEXT("R %d G %d B %d"), C.R, C.G, C.B); };
    // The marker colours are pure: whatever the exposure does to their level, the other channels stay near 0.
    auto IsRed = [](const FColor& C) { return C.R >= 64 && C.G < 32 && C.B < 32; };
    auto IsGreen = [](const FColor& C) { return C.G >= 64 && C.R < 32 && C.B < 32; };
    auto IsEmpty = [](const FColor& C) { return C.R < 32 && C.G < 32 && C.B < 32; };
    TestTrue(FString::Printf(TEXT("PosX's centre shows the red marker at +X (%s)"), *Says(Centre[0])), IsRed(Centre[0]));
    TestTrue(FString::Printf(TEXT("NegX's centre shows nothing: -X is empty (%s)"), *Says(Centre[1])), IsEmpty(Centre[1]));
    TestTrue(FString::Printf(TEXT("PosY's centre shows the green marker at +Y (%s)"), *Says(Centre[2])), IsGreen(Centre[2]));
    TestTrue(FString::Printf(TEXT("NegY's centre shows nothing: -Y is empty (%s)"), *Says(Centre[3])), IsEmpty(Centre[3]));
    TestTrue(FString::Printf(TEXT("PosZ's centre shows nothing (%s)"), *Says(Centre[4])), IsEmpty(Centre[4]));
    TestTrue(FString::Printf(TEXT("NegZ's centre shows nothing (%s)"), *Says(Centre[5])), IsEmpty(Centre[5]));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
