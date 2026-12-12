// ColourEncodingTests.cpp — the 8-bit colour pictures are sRGB: screen-encoded once (RS ADR-0056).
//
// PURPOSE
// Until 2026-12-12 the colour camera's picture was never encoded (too dark) and a cube face twice (washed
// out): UTextureRenderTarget2D decides the encoding in two places, its display gamma (the tonemapper's) and its
// sRGB texture flag (the hardware's), and exactly one of them must do it.
//
//   ColourEncoding.OneEncodingPerTarget
//       The settings, on any RHI: display gamma 2.2 on a texture that is not sRGB, for the colour camera and all
//       six faces; the colour camera's HDR target and a depth target stay linear; the display is told to decode.
//   ColourEncoding.KnownGreysReadAsSrgb
//       A real render: an unlit surface of a known linear grey, at exposure 1 with local exposure, bloom and the tone curve off, reads
//       its sRGB value (IEC 61966-2-1, computed here) in both cameras, and in a film of the in-world display
//       showing the colour camera, live and from a snapshot. Needs a REAL RHI: under -nullrhi it
//       says "NOT RUN" in a warning (the full lane's cpp-gpu step fails a NOT RUN).

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/DepthSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "CameraSensors/SceneCaptureSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/App.h"
#include "TextureResource.h"
#include "UObject/Package.h"
#include "Visualization/SensorDisplay.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RSColourEncodingTests
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A sensor on the fixture's host that writes no file, not yet initialized. */
    template <typename SensorType>
    SensorType* AddSensor(AActor* Host, const TCHAR* Name)
    {
        SensorType* Sensor = NewObject<SensorType>(Host, FName(Name));
        Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Sensor->GetCommonSettings().bExportConfigMetadata = false;
        Sensor->GetCommonSettings().bExportFrameMetadata = false;
        Sensor->bUsingLumen = false;
        Host->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        return Sensor;
    }

    /** The six face captures: the host's scene captures that draw into one of the cube's targets. */
    TArray<USceneCaptureComponent2D*> FaceCaptures(AActor* Host, const USceneCaptureCubeSensor* Cube)
    {
        TArray<USceneCaptureComponent2D*> All, Faces;
        Host->GetComponents(All);
        for (USceneCaptureComponent2D* Capture : All)
        {
            if (Capture->TextureTarget && Capture->TextureTarget->GetOuter() == Cube)
            {
                Faces.Add(Capture);
            }
        }
        return Faces;
    }

    /** Exposure 1, no local exposure (a project's 0.8 contrast squeezes every value towards middle grey), no bloom (a
     *  wall that fills the view gains 8 %) and no tone curve: an unlit surface then leaves the tonemapper at its own linear colour. */
    void ShowLinearColour(FPostProcessSettings& S)
    {
        S.bOverride_AutoExposureMethod = true;
        S.AutoExposureMethod = EAutoExposureMethod::AEM_Manual;
        S.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
        S.AutoExposureApplyPhysicalCameraExposure = false;
        S.bOverride_AutoExposureBias = true;
        S.AutoExposureBias = 0.0f;
        S.bOverride_LocalExposureHighlightContrastScale = true;
        S.LocalExposureHighlightContrastScale = 1.0f;
        S.bOverride_LocalExposureShadowContrastScale = true;
        S.LocalExposureShadowContrastScale = 1.0f;
        S.bOverride_BloomIntensity = true;
        S.BloomIntensity = 0.0f;
        S.bOverride_ToneCurveAmount = true;
        S.ToneCurveAmount = 0.0f;
        S.bOverride_ExpandGamut = true;
        S.ExpandGamut = 0.0f;
        S.bOverride_BlueCorrection = true;
        S.BlueCorrection = 0.0f;
    }

    /** The sRGB encoding of a linear value, 0..255 (IEC 61966-2-1). */
    double Srgb255(double Linear)
    {
        return 255.0 * (Linear <= 0.0031308 ? 12.92 * Linear : 1.055 * FMath::Pow(Linear, 1.0 / 2.4) - 0.055);
    }

    void CheckEncodedOnce(FAutomationTestBase& Test, const FString& What, const UTextureRenderTarget2D* Target)
    {
        if (!Test.TestNotNull(*FString::Printf(TEXT("%s has a target"), *What), Target))
        {
            return;
        }
        Test.TestEqual(FString::Printf(TEXT("%s: the tonemapper encodes (display gamma)"), *What), Target->GetDisplayGamma(), 2.2f);
        Test.TestFalse(FString::Printf(TEXT("%s: the texture does not encode a second time"), *What), Target->IsSRGB());
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSColourEncodingOneEncodingPerTargetTest,
    "RealisticSensors.ColourEncoding.OneEncodingPerTarget", RSColourEncodingTests::TestFlags)

bool FRSColourEncodingOneEncodingPerTargetTest::RunTest(const FString& Parameters)
{
    using namespace RSColourEncodingTests;
    RealisticSensorsTests::FControllerFixture Fx;

    USceneCaptureSensor* Colour = AddSensor<USceneCaptureSensor>(Fx.HostActor, TEXT("Colour"));
    Colour->bEnableVisualizationRT = true;
    Colour->InitializeSensor();
    CheckEncodedOnce(*this, TEXT("the colour camera"), Colour->GetRenderTarget());
    CheckEncodedOnce(*this, TEXT("the colour camera's live view"), Colour->GetVisualizationRenderTarget());

    // The in-world display samples the target as light, so it must be told which pictures to decode.
    ASensorDisplay* Display = Fx.World->SpawnActor<ASensorDisplay>();
    auto DisplayDecodes = [this, Display](UCameraSensorBase* Sensor)
    {
        Display->SetTargetSensor(Sensor);
        UStaticMeshComponent* Mesh = Display->FindComponentByClass<UStaticMeshComponent>();
        const UMaterialInstanceDynamic* Material = Mesh ? Cast<UMaterialInstanceDynamic>(Mesh->GetMaterial(0)) : nullptr;
        // Asked of the PARENT: a dynamic instance keeps any name it is given, whether the material has it or not.
        float Value = -1.0f;
        TestTrue(TEXT("the display's material asset has the IsEncodedSource input"),
            Material && Material->Parent && Material->Parent->GetScalarParameterValue(FName(TEXT("IsEncodedSource")), Value));
        Value = -1.0f;
        if (Material)
        {
            Material->GetScalarParameterValue(FName(TEXT("IsEncodedSource")), Value);
        }
        return Value;
    };
    TestEqual(TEXT("the display decodes the colour camera"), DisplayDecodes(Colour), 1.0f);

    // The same sensor made again with an HDR source: a float target holds light, whatever the first one held.
    static_cast<ISensorInterface*>(Colour)->ShutdownSensor();
    Colour->CaptureSource = SCS_FinalColorHDR;
    Colour->InitializeSensor();
    TestEqual(TEXT("the colour camera's HDR target is linear"), Colour->GetRenderTarget()->GetDisplayGamma(), 1.0f);

    CheckEncodedOnce(*this, TEXT("its live view, the encoded tonemap"), Colour->GetVisualizationRenderTarget());

    // An 8-bit target the engine never encodes: the surface's own colour, not the finished picture.
    static_cast<ISensorInterface*>(Colour)->ShutdownSensor();
    Colour->CaptureSource = SCS_BaseColor;
    Colour->InitializeSensor();
    TestEqual(TEXT("an 8-bit base-colour target is not marked encoded"), Colour->GetRenderTarget()->GetDisplayGamma(), 1.0f);
    TestEqual(TEXT("nor is its live view"), Colour->GetVisualizationRenderTarget()->GetDisplayGamma(), 1.0f);

    UDepthSensor* Depth = AddSensor<UDepthSensor>(Fx.HostActor, TEXT("Depth"));
    Depth->InitializeSensor();
    TestEqual(TEXT("a depth target is linear"), Depth->GetRenderTarget()->GetDisplayGamma(), 1.0f);
    TestEqual(TEXT("the display does not decode depth"), DisplayDecodes(Depth), 0.0f);

    USceneCaptureCubeSensor* Cube = AddSensor<USceneCaptureCubeSensor>(Fx.HostActor, TEXT("Cube"));
    Cube->FaceResolution = 64;
    static_cast<ISensorInterface*>(Cube)->InitializeSensor();
    const TArray<USceneCaptureComponent2D*> Faces = FaceCaptures(Fx.HostActor, Cube);
    TestEqual(TEXT("six faces"), Faces.Num(), 6);
    for (const USceneCaptureComponent2D* Face : Faces)
    {
        CheckEncodedOnce(*this, TEXT("a cube face"), Face->TextureTarget);
    }

    static_cast<ISensorInterface*>(Cube)->ShutdownSensor();
    static_cast<ISensorInterface*>(Depth)->ShutdownSensor();
    static_cast<ISensorInterface*>(Colour)->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSColourEncodingKnownGreysReadAsSrgbTest,
    "RealisticSensors.ColourEncoding.KnownGreysReadAsSrgb", RSColourEncodingTests::TestFlags)

bool FRSColourEncodingKnownGreysReadAsSrgbTest::RunTest(const FString& Parameters)
{
    using namespace RSColourEncodingTests;
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("NOT RUN: under NullRHI nothing renders, so this test checked nothing and its pass says "
                        "nothing about the colour pictures' encoding. It runs with a real RHI only: -RenderOffScreen"));
        return true;
    }

    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Unlit = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
    Unlit->SetShadingModel(MSM_Unlit);
    UMaterialExpressionVectorParameter* Parameter = NewObject<UMaterialExpressionVectorParameter>(Unlit);
    Parameter->Material = Unlit;
    Parameter->ParameterName = TEXT("Color");
    Unlit->GetExpressionCollection().AddExpression(Parameter);
    Unlit->GetEditorOnlyData()->EmissiveColor.Connect(0, Parameter);
    Unlit->PostEditChange();
    Unlit->EnsureIsComplete();
    UMaterialInstanceDynamic* Grey = UMaterialInstanceDynamic::Create(Unlit, Fx.World);

    // A wall that fills the view of +X. Movable BEFORE SetStaticMesh: a spawned component is Static and refuses it.
    AStaticMeshActor* Wall = Fx.World->SpawnActor<AStaticMeshActor>();
    UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (!TestTrue(TEXT("the wall spawned"), Wall && Mesh))
    {
        return false;
    }
    Wall->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    Wall->GetStaticMeshComponent()->SetStaticMesh(Mesh);
    Wall->GetStaticMeshComponent()->SetMaterial(0, Grey);
    Wall->SetActorLocation(FVector(500, 0, 0));
    Wall->SetActorScale3D(FVector(1.0, 20.0, 20.0));

    USceneCaptureSensor* Colour = AddSensor<USceneCaptureSensor>(Fx.HostActor, TEXT("Colour"));
    Colour->Outputs.bEnabled = false;
    Colour->ImageWidth = Colour->ImageHeight = 64;
    ShowLinearColour(Colour->PostProcessSettings);
    Colour->InitializeSensor();
    USceneCaptureCubeSensor* Cube = AddSensor<USceneCaptureCubeSensor>(Fx.HostActor, TEXT("Cube"));
    Cube->Outputs.bEnabled = false;
    Cube->FaceResolution = 64;
    static_cast<ISensorInterface*>(Cube)->InitializeSensor();
    UTextureRenderTarget2D* PosX = nullptr;
    for (USceneCaptureComponent2D* Face : FaceCaptures(Fx.HostActor, Cube))
    {
        ShowLinearColour(Face->PostProcessSettings);
        if (Face->GetRelativeRotation().Vector().Equals(FVector::ForwardVector, 1e-6))
        {
            PosX = Face->TextureTarget;
        }
    }
    if (!TestNotNull(TEXT("the cube's +X face"), PosX))
    {
        return false;
    }

    // The in-world display shows the colour camera, 20 m up, and a second camera films the display: a display that
    // did not decode would film too bright. Live first, then (the last two greys) from its snapshot.
    const FVector Above(0, 0, 2000);
    ASensorDisplay* Display = Fx.World->SpawnActor<ASensorDisplay>(Above, FRotator::ZeroRotator);
    Display->SetDisplayWidth(1000.0f);
    Display->SetTargetSensor(Colour);
    AActor* FilmHost = Fx.World->SpawnActor<AActor>();
    USceneCaptureSensor* Film = AddSensor<USceneCaptureSensor>(FilmHost, TEXT("Film"));
    Film->SetWorldLocationAndRotation(Above + FVector(0, 0, 100), FRotator(-90, 0, 0));
    Film->Outputs.bEnabled = false;
    Film->ImageWidth = Film->ImageHeight = 64;
    ShowLinearColour(Film->PostProcessSettings);
    Film->InitializeSensor();

    int64 ColourNs = INDEX_NONE, CubeNs = INDEX_NONE, FilmNs = INDEX_NONE;
    int32 Frame = 0;
    for (const double Linear : { 0.02, 0.06, 0.2, 0.6 })
    {
        Grey->SetVectorParameterValue(TEXT("Color"), FLinearColor(Linear, Linear, Linear));
        Colour->PerformCapture(FSensorTimingInfo::AtCapture(Frame, 1.0 + Frame, ColourNs));
        Cube->PerformCapture(FSensorTimingInfo::AtCapture(Frame, 1.0 + Frame, CubeNs));
        if (Linear == 0.2)
        {
            Display->SetUpdateMode(ESensorDisplayUpdateMode::Manual);
        }
        if (Linear >= 0.2)
        {
            Display->CaptureSnapshot();
        }
        Film->PerformCapture(FSensorTimingInfo::AtCapture(Frame, 1.0 + Frame, FilmNs));
        ++Frame;
        const TPair<const TCHAR*, UTextureRenderTarget2D*> Targets[] = {
            { TEXT("colour camera"), Colour->GetRenderTarget() }, { TEXT("cube face"), PosX },
            { TEXT("display, filmed"), Film->GetRenderTarget() } };
        for (const TPair<const TCHAR*, UTextureRenderTarget2D*>& Target : Targets)
        {
            TArray<FColor> Pixels;
            FTextureRenderTargetResource* Resource = Target.Value->GameThread_GetRenderTargetResource();
            if (!Resource || !Resource->ReadPixels(Pixels) || Pixels.Num() != 64 * 64)
            {
                AddError(FString::Printf(TEXT("%s: the target could not be read"), Target.Key));
                continue;
            }
            const FColor Centre = Pixels[32 * 64 + 32];
            for (const uint8 Channel : { Centre.R, Centre.G, Centre.B })
            {
                // 2 of 255: the engine's colour table is 32 steps wide and its last step dithers.
                TestTrue(FString::Printf(TEXT("%s: linear %.2f reads sRGB %.1f (read %d)"), Target.Key, Linear, Srgb255(Linear), Channel),
                    FMath::Abs(Channel - Srgb255(Linear)) <= 2.0);
            }
        }
    }
    static_cast<ISensorInterface*>(Film)->ShutdownSensor();
    static_cast<ISensorInterface*>(Cube)->ShutdownSensor();
    static_cast<ISensorInterface*>(Colour)->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
