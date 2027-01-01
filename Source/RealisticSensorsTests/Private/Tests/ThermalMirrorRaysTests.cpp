// ThermalMirrorRaysTests.cpp — a smooth surface mirrors the true shape of what stands around it, found by rays (FThermalConfig::bMirrorRays).
//
//   .HandedOver — what a mirroring pixel hands over to the rays comes back: its roughness, above and below 0 C, its temperature, how
//     much it reflects and how much of that it mirrors, head-on and at a flat angle; a pixel that mirrors nothing hands over none.
//   .Reach — how cold and how hot the pixels of a value set can be: in the sun and in shade, with a texture, a colour, a film of
//     water, noise, and next to a heat source, which warms nothing above itself; and what the film sends.
//   .Table — each mesh is found by its component's number with the column of its material, also when there are many of them; what is
//     not gathered is not found, a material changed is there after the next gathering, and of a mesh given two materials the first
//     stands for the whole where its sections are not known.
//   .Fallback — where rays cannot be traced, whatever switch has them off, the picture is that of a sensor with boxes, byte for byte,
//     sensor_config.json says so, and the log says it once.
//   .World — a floor that mirrors perfectly, on a graphics card. A cube, an instance of an instanced mesh and an animated mesh are each
//     mirrored where the mirror image of their corners says, in the first picture after they moved. What is hidden, from the thermal
//     camera or in the game, is not mirrored; a new object, one with another material or tag and a destroyed one are right in the next
//     picture; the same frame gives the same bytes.
//   .Surfaces — on a graphics card. Each half of a mesh with two materials is mirrored with its own; a mesh bent along a spline, whose
//     level of detail is not known, is mirrored with its first. A rough floor below 0 C mirrors as much of a disc above it as the law
//     of its facets says. Animated meshes that the engine leaves out of what rays meet are told of, once.
//   .Filter — on a graphics card. On a floor as smooth as a wet road the filter takes out most of the grain of one ray a pixel and keeps
//     the mean of many rays, place by place; a perfect mirror it leaves as it is, from afar in a parallel view too. sensor_config.json
//     says when the grain was left in.
//   .Edges — on a graphics card. The filter brings nothing over an edge: from a rougher floor beside a smooth one, from the floor behind a
//     step, from the floor before a ramp.
//   .Sky — on a graphics card. A floor as smooth as a wet road with nothing around it, level and leaning to one side: the picture without
//     rays shows the mean of sky and ground that many rays bring back, from a flat view to a steep one.
//   .ShaderNumbers — the numbers and terms the shader and the C++ share are the same.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.MirrorRays; Quit"
// With -nullrhi .World, .Surfaces, .Filter, .Edges and .Sky warn that they checked nothing.

#include "Misc/AutomationTest.h"
#include "CameraSensors/Segmentation/Thermal/ThermalMirrorRays.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/PoseableMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSourceData.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ShaderCompiler.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshDescription.h"
#include "../TestNullRhiReadback.h"
#include "../TestSinkFakes.h"
#include "../TestSwitchedMaterial.h"
#include "../TestWorldHelpers.h"
#include "Thermal/ThermalBranchPins.h"
#include "Thermal/MaterialThermalLibrary.h"
#include "Thermal/ThermalMirror.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace RsMirrorRaysTest
{
    using namespace RS::Thermal;
    using namespace RS::Thermal::Mirror;
    using namespace RealisticSensorsTests;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    UStaticMesh* Cube() { return LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")); }

    FString ConfigText(const UThermalSensor& Sensor)
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase&>(Sensor).PopulateConfigMetadata(Builder);
        return Builder.ToJSON();
    }

    /** A material as the scene tool prepares it, both calls wired, of this roughness and with this column of the table. */
    UMaterial* MakePreparedMaterial(const TCHAR* Name, const float Roughness, const float OwnColumn = 0.0f)
    {
        UMaterial* const Mat = MakeSwitchedMaterial(Name);
        auto Add = [Mat](auto* Node) { Mat->GetExpressionCollection().AddExpression(Node); return Node; };
        auto* const Side = Add(NewObject<UMaterialExpressionMaterialFunctionCall>(Mat));
        Side->SetMaterialFunction(LoadObject<UMaterialFunction>(nullptr, TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalSide.MF_ThermalSide")));
        auto* const Rough = Add(NewObject<UMaterialExpressionConstant>(Mat));
        Rough->R = Roughness;
        auto* const Zero = Add(NewObject<UMaterialExpressionConstant>(Mat));
        auto* const One = Add(NewObject<UMaterialExpressionConstant>(Mat));
        One->R = 1.0f;
        auto* const Grey = Add(NewObject<UMaterialExpressionConstant3Vector>(Mat));
        Grey->Constant = FLinearColor(0.5f, 0.5f, 0.5f);
        auto Wire = [](UMaterialExpressionMaterialFunctionCall& Call, const TCHAR* Input, UMaterialExpression* From, const TCHAR* Output = TEXT(""))
        {
            for (int32 i = 0; i < Call.FunctionInputs.Num(); ++i)
            {
                if (Call.GetInputNameWithType(i, false) == FName(Input)) { Call.GetInput(i)->Connect(OutputIndexNamed(*From, Output), From); }
            }
        };
        for (UMaterialExpression* const E : Mat->GetExpressions())
        {
            auto* const Column = Cast<UMaterialExpressionScalarParameter>(E);
            if (!Column || Column->ParameterName != Branch::ColumnParameterName()) { continue; }
            Column->DefaultValue = OwnColumn;
            Wire(*Side, TEXT("Column"), E);
        }
        Wire(*Side, TEXT("OwnRoughness"), Rough);
        for (UMaterialExpression* const E : Mat->GetExpressions())
        {
            if (!Branch::IsSwitchCall(E)) { continue; }
            UMaterialExpressionMaterialFunctionCall& Switch = *CastChecked<UMaterialExpressionMaterialFunctionCall>(E);
            Wire(Switch, TEXT("Flag"), Side, TEXT("Flag"));
            Wire(Switch, TEXT("SensorEmissive"), Side, TEXT("Emissive"));
            Wire(Switch, TEXT("OwnBaseColor"), Grey);
            Wire(Switch, TEXT("OwnEmissive"), Grey);
            Wire(Switch, TEXT("OwnMetallic"), Zero);
            Wire(Switch, TEXT("OwnSpecular"), Zero);
            Wire(Switch, TEXT("OwnRoughness"), Rough);
            Wire(Switch, TEXT("OwnOpacity"), One);
        }
        Mat->SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, true);
        Mat->SetUsageByFlag(MATUSAGE_SkeletalMesh, true);
        Mat->SetUsageByFlag(MATUSAGE_SplineMesh, true);
        Mat->PreEditChange(nullptr);
        Mat->PostEditChange();
        return Mat;
    }

    /** The engine's cube, 1 m, with a material slot for its upper half and one for its lower, and this many levels of detail, all alike. */
    UStaticMesh* MakeHalves(const int32 NumLods)
    {
        UStaticMesh* const Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
        Mesh->GetStaticMaterials().Add(FStaticMaterial(nullptr, TEXT("Upper"), TEXT("Upper")));
        Mesh->GetStaticMaterials().Add(FStaticMaterial(nullptr, TEXT("Lower"), TEXT("Lower")));
        Mesh->SetNumSourceModels(NumLods);
        TArray<UStaticMeshDescription*> Lods;
        for (int32 Lod = 0; Lod < NumLods; ++Lod)
        {
            Mesh->GetSourceModel(Lod).BuildSettings.bRecomputeNormals = false;
            Mesh->GetSourceModel(Lod).BuildSettings.bRecomputeTangents = false;
            UStaticMeshDescription* const Desc = Lods.Add_GetRef(UStaticMesh::CreateStaticMeshDescription(Mesh));
            FStaticMeshAttributes Attributes(Desc->GetMeshDescription());
            for (const bool bUpper : { true, false })
            {
                const FPolygonGroupID Group = Desc->CreatePolygonGroup();
                Desc->SetPolygonGroupMaterialSlotName(Group, bUpper ? TEXT("Upper") : TEXT("Lower"));
                const FVector3f Centre(0.0f, 0.0f, bUpper ? 25.0f : -25.0f), Half(50.0f, 50.0f, 25.0f);
                for (int32 Side = 0; Side < 6; ++Side)
                {
                    const int32 Axis = Side / 2;
                    FVector3f N(0.0f), U(0.0f), V(0.0f);
                    N[Axis] = Side % 2 ? -1.0f : 1.0f;
                    U[(Axis + 1) % 3] = N[Axis];
                    V[(Axis + 2) % 3] = 1.0f;
                    TArray<FVertexInstanceID> Corners;
                    for (const FVector3f& At : { N - U - V, N - U + V, N + U + V, N + U - V })
                    {
                        const FVertexID Vertex = Desc->CreateVertex();
                        Attributes.GetVertexPositions()[Vertex] = Centre + At * Half;
                        const FVertexInstanceID Corner = Corners.Add_GetRef(Desc->CreateVertexInstance(Vertex));
                        Attributes.GetVertexInstanceNormals()[Corner] = N;
                        Attributes.GetVertexInstanceTangents()[Corner] = U;
                        Attributes.GetVertexInstanceBinormalSigns()[Corner] = 1.0f;
                    }
                    TArray<FEdgeID> Edges;
                    Desc->CreatePolygon(Group, Corners, Edges);
                }
            }
        }
        Mesh->BuildFromStaticMeshDescriptions(Lods, /*bBuildSimpleCollision*/ false, /*bFastBuild*/ false);
        return Mesh;
    }

    constexpr int32 Width = 256, Height = 192;
    constexpr float Fov_deg = 60.0f, Pitch_deg = -12.0f;
    const FVector Eye(0.0, 0.0, 200.0);

    /** The switch that leaves the grain in. */
    constexpr const TCHAR* FilterSwitch = TEXT("rs.Debug.MirrorFilter");

    /** Where the camera sees a place, pixels. */
    FVector2D PixelOf(const FVector& At)
    {
        const double Focal = 0.5 * Width / FMath::Tan(FMath::DegreesToRadians(0.5 * Fov_deg));
        const FVector P = FTransform(FRotator(Pitch_deg, 0.0, 0.0), Eye).InverseTransformPosition(At);
        return FVector2D(0.5 * Width + Focal * P.Y / P.X, 0.5 * Height - Focal * P.Z / P.X);
    }

    /** What a picture shows of the box at these corners: 1 inside its outline, 0 outside, -1 within two pixels of it. */
    TArray<int8> Outline(const TArray<FVector>& Corners)
    {
        TArray<FVector2D> At;
        for (const FVector& Corner : Corners) { At.Add(PixelOf(Corner)); }
        // Inside is behind every line through two corners that has all the others on one side.
        TArray<int8> Out;
        Out.SetNumUninitialized(Width * Height);
        for (int32 i = 0; i < Out.Num(); ++i)
        {
            const FVector2D Pixel(i % Width + 0.5, i / Width + 0.5);
            double Inside = MAX_dbl;
            for (int32 a = 0; a < At.Num(); ++a)
            {
                for (int32 b = 0; b < At.Num(); ++b)
                {
                    const FVector2D Along = (At[b] - At[a]).GetSafeNormal(), Normal(-Along.Y, Along.X);
                    if (Along.IsZero() || At.ContainsByPredicate([&](const FVector2D& P) { return ((P - At[a]) | Normal) < -1.0e-6; })) { continue; }
                    Inside = FMath::Min(Inside, (Pixel - At[a]) | Normal);
                }
            }
            Out[i] = Inside > 2.0 ? 1 : Inside < -2.0 ? 0 : -1;
        }
        return Out;
    }

    TArray<FVector> CornersOf(const FBox& Box, const FTransform& Place = FTransform::Identity)
    {
        TArray<FVector> Out;
        for (int32 k = 0; k < 8; ++k)
        {
            Out.Add(Place.TransformPosition(FVector(k & 1 ? Box.Max.X : Box.Min.X, k & 2 ? Box.Max.Y : Box.Min.Y, k & 4 ? Box.Max.Z : Box.Min.Z)));
        }
        return Out;
    }

    /** Each pixel's mean over some pictures, and how far they scatter round it, C. */
    struct FSeen { TArray<double> Mean, Spread; };

    /** A mirror as the floor, perfect unless it is told otherwise, its top at height 0, under a cold sky; a thermal camera over it that
     *  looks along +X; and warm things. */
    struct FMirrorWorld
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake{ TEXT("rs_test_thermal_mirror_rays") };
        UThermalSensor* Sensor = nullptr;
        UStaticMeshComponent* Floor = nullptr;
        UMaterial* Matt = nullptr;
        /** A material that the camera's library knows as bare metal: it sends little of its own, so it reads as cold as the sky. */
        UMaterial* Bare = nullptr;
        int64 Next = 1;
        int64 PreviousNs = INDEX_NONE;

        explicit FMirrorWorld(const float Roughness = 0.0f, const float T_C = 10.0f, const float Eps = 0.1f)
        {
            UThermalClimateProfile* const Climate = NewObject<UThermalClimateProfile>(Fx.World);
            Climate->AirTemperatureMean_C = 10.0f;
            Climate->AirTemperatureRange_C = 0.0f;
            Climate->CloudCover_frac = 0.0f;
            Fx.World->GetSubsystem<UThermalWorldSubsystem>()->DefaultClimateProfile = Climate;
            Matt = MakePreparedMaterial(TEXT("RsMirrorRaysTestMatt"), 1.0f);
            Floor = Add<UStaticMeshComponent>(FVector(2000.0, 0.0, -50.0), T_C, Eps, MakePreparedMaterial(TEXT("RsMirrorRaysTestMirror"), Roughness), Cube());
            Floor->SetWorldScale3D(FVector(40.0, 40.0, 1.0));
        }

        ~FMirrorWorld()
        {
            if (Sensor && Sensor->IsInitialized()) { static_cast<ISensorInterface*>(Sensor)->ShutdownSensor(); }
        }

        /** Start the camera, with the shaders of all there is drawn ready. */
        void Start(const bool bRays)
        {
            Sensor = NewObject<UThermalSensor>(Fx.HostActor, TEXT("MirrorRaysThermal"));
            FSensorCommonSettings& Common = Sensor->GetCommonSettings();
            Common.ControlMode = ESensorControlMode::Manual;
            Common.Sinks = { Fake.Name };
            Common.OutputPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests/MirrorRays"));
            Common.bExportConfigMetadata = false;
            Common.bExportFrameMetadata = false;
            Sensor->Config.SourceMode = EThermalSourceMode::Material;
            Sensor->Config.SpectralMode = EThermalSpectralMode::RGrey;
            Sensor->Config.bMirrorRays = bRays;
            Bare = MakePreparedMaterial(TEXT("RsMirrorRaysTestBare"), 1.0f, 1.0f);   // a column of its own: an object can wear both
            UMaterialThermalLibrary* const Library = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
            Library->Types.AddDefaulted_GetRef().TypeName = TEXT("BareMetal");
            Library->Types[0].Thermal.Emissivity = 0.05f;
            FMaterialBinding& Binding = Library->MaterialBindings.AddDefaulted_GetRef();
            Binding.Material = Bare;
            Binding.TypeName = TEXT("BareMetal");
            Sensor->Config.MaterialLibrary = Library;
            Sensor->Config.AbsorptionDetailStrength = 0.0f;
            Sensor->Config.NETD_C = 0.0f;
            Sensor->Config.bEnableMTF = Sensor->Config.bEnableFPN = Sensor->Config.bEnableDeadPixels = false;
            Sensor->Outputs = { FThermalOutputConfig(true, TEXT("raw"), EThermalOutputType::TemperatureRawEXR) };
            Sensor->ImageWidth = Width;
            Sensor->ImageHeight = Height;
            Sensor->FOVAngle = Fov_deg;
            Sensor->SetWorldLocationAndRotation(Eye, FRotator(Pitch_deg, 0.0, 0.0));
            Fx.HostActor->AddInstanceComponent(Sensor);
            Sensor->RegisterComponent();
            static_cast<ISensorInterface*>(Sensor)->InitializeSensor();
            if (GShaderCompilingManager) { GShaderCompilingManager->FinishAllCompilation(); }
            Look();
        }

        static FName TagOf(const float T_C, const float Eps) { return *FString::Printf(TEXT("RS_Thermal=%.0f,%.1f"), T_C, Eps); }

        void Retag(const UMeshComponent& Mesh, const float T_C, const float Eps)
        {
            Mesh.GetOwner()->Tags = { TagOf(T_C, Eps) };
            static_cast<ISensorInterface*>(Sensor)->RescanActor(Mesh.GetOwner());
        }

        template <typename T>
        T* Add(const FVector& At, const float T_C, const float Eps, UMaterialInterface* Material, UStaticMesh* Shape = nullptr)
        {
            AActor* const Actor = Fx.World->SpawnActor<AActor>();
            T* const Mesh = NewObject<T>(Actor);
            Actor->SetRootComponent(Mesh);
            Actor->AddInstanceComponent(Mesh);
            Mesh->SetMobility(EComponentMobility::Movable);
            Mesh->SetWorldLocation(At);
            Actor->Tags = { TagOf(T_C, Eps) };
            if constexpr (std::is_base_of_v<UStaticMeshComponent, T>) { Mesh->SetStaticMesh(Shape); }
            Mesh->SetMaterial(0, Material);
            Mesh->RegisterComponent();
            if (Sensor) { static_cast<ISensorInterface*>(Sensor)->RescanActor(Actor); }   // its tag came after it was spawned
            return Mesh;
        }

        UStaticMeshComponent* AddCube(const FVector& At, const float T_C = 60.0f)
        {
            return Add<UStaticMeshComponent>(At, T_C, 1.0f, Matt, Cube());
        }

        /** The next picture, °C. */
        TArray<float> Look() { return LookAt(Next++); }

        TArray<float> LookAt(const int64 Frame)
        {
            Fx.World->RealTimeSeconds += 0.1;   // as in a game: at 0 the engine takes every picture for a view's first and keeps nothing from the last
            FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
            PreviousNs = Timing.CaptureEndNs;
            Timing.bSynchronous = true;
            Fake->Records.Reset();
            Sensor->PerformCapture(Timing);
            Sensor->GetFramePipelineForTest().FlushFrameWorker();
            TArray<float> Out;
            const TArray<const FSensorOutputRecord*> Frames = Fake->Frames(TEXT("raw"));
            if (Frames.Num() == 1) { for (const FLinearColor& Pixel : Frames[0]->Payload->GetHdr()) { Out.Add(Pixel.R); } }
            return Out;
        }

        /** What this many pictures with this many rays a pixel show, from the same first frame each time. */
        FSeen Watch(const int32 Rays, const int32 Pictures)
        {
            Sensor->Config.MirrorRaysPerPixel = Rays;
            FSeen Out;
            Out.Mean.SetNumZeroed(Width * Height);
            Out.Spread.SetNumZeroed(Width * Height);
            TArray<double> Squares = Out.Mean;
            for (int32 k = 0; k < Pictures; ++k)
            {
                const TArray<float> Picture = LookAt(1000 + k);
                for (int32 i = 0; i < Picture.Num(); ++i) { Out.Mean[i] += Picture[i] / Pictures; Squares[i] += FMath::Square<double>(Picture[i]) / Pictures; }
            }
            for (int32 i = 0; i < Width * Height; ++i) { Out.Spread[i] = FMath::Sqrt(FMath::Max(Squares[i] - FMath::Square(Out.Mean[i]), 0.0)); }
            return Out;
        }
    };

    /** Whether the floor shows warm what the mirror images of these boxes cover, and nothing warm elsewhere; the cold one covers some of them. */
    void ExpectMirrored(FAutomationTestBase& Test, const TCHAR* What, const TArray<float>& Picture, const TArray<TArray<FVector>>& Boxes,
                        const TArray<FVector>& ColdBox = {})
    {
        if (!Test.TestEqual(*FString::Printf(TEXT("%s: the picture was delivered"), What), Picture.Num(), Width * Height)) { return; }
        TArray<int8> Direct, Mirrored;
        Direct.SetNumZeroed(Picture.Num());
        Mirrored.SetNumZeroed(Picture.Num());
        for (TArray<FVector> Box : Boxes)
        {
            const TArray<int8> Seen = Outline(Box);
            for (FVector& Corner : Box) { Corner.Z = -Corner.Z; }
            const TArray<int8> Image = Outline(Box);
            for (int32 i = 0; i < Picture.Num(); ++i)
            {
                if (Seen[i] != 0) { Direct[i] = 1; }
                if (Image[i] != 0 && Mirrored[i] != 1) { Mirrored[i] = Image[i]; }
            }
        }
        if (ColdBox.Num() > 0)
        {
            TArray<FVector> Image = ColdBox;
            for (FVector& Corner : Image) { Corner.Z = -Corner.Z; }
            const TArray<int8> Seen = Outline(ColdBox), Below = Outline(Image);
            for (int32 i = 0; i < Picture.Num(); ++i)
            {
                if (Seen[i] != 0) { Direct[i] = 1; }
                if (Below[i] != 0) { Mirrored[i] = Below[i] == 1 ? 0 : -1; }
            }
        }
        // The floor sends 0.1 of its 10 C and 0.9 of what it mirrors: 60 C, or a clear sky far below 0.
        int32 Warm = 0, NotWarm = 0, Cold = 0, NotCold = 0;
        for (int32 i = Width * Height / 2; i < Picture.Num(); ++i)   // the lower half, all floor
        {
            if (Direct[i] || Mirrored[i] < 0) { continue; }
            if (Mirrored[i] == 1) { ++(Picture[i] > 50.0f && Picture[i] < 60.0f ? Warm : NotWarm); }
            else { ++(Picture[i] < 10.0f ? Cold : NotCold); }
        }
        Test.AddInfo(FString::Printf(TEXT("%s: of the mirror images %d pixels warm, %d not; elsewhere %d cold, %d not"), What, Warm, NotWarm, Cold, NotCold));
        Test.TestTrue(*FString::Printf(TEXT("%s: the mirror images are there (%d warm, %d not)"), What, Warm, NotWarm), Boxes.Num() == 0 || (Warm > 300 && NotWarm <= Warm / 200));
        Test.TestTrue(*FString::Printf(TEXT("%s: nothing warm is mirrored elsewhere (%d cold, %d not)"), What, Cold, NotCold), Cold > 5000 && NotCold <= Cold / 1000);
    }

    /** Set a console variable for the scope. */
    struct FScopedVariable
    {
        IConsoleVariable* const Variable;
        const int32 Was;
        FScopedVariable(const TCHAR* Name, const int32 Value) : Variable(IConsoleManager::Get().FindConsoleVariable(Name)), Was(Variable->GetInt())
        {
            Variable->SetWithCurrentPriority(Value);
        }
        ~FScopedVariable() { Variable->SetWithCurrentPriority(Was); }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysHandedOverTest, "RealisticSensors.Thermal.MirrorRays.HandedOver", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysHandedOverTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    // A wet road at 5 C, roughness 0.25, emissivity 0.95 head-on: B is 4 + 4 * 0.25. Gloss (1 - 0.25)^2 = 0.5625.
    const FHandedOver HeadOn = ReadHandedOver(FVector3f(0.95f, 5.0f, 5.0f), 1.0f, 1.0f);
    TestEqual(TEXT("its roughness"), HeadOn.Roughness, 0.25f);
    TestEqual(TEXT("its temperature"), HeadOn.T_C, 5.0f);
    TestEqual(TEXT("what it reflects"), HeadOn.Reflected, 0.05f, 1.0e-6f);
    TestEqual(TEXT("head-on it mirrors the gloss of that"), HeadOn.Mirrored, 0.5625f, 1.0e-5f);
    // Its emissivity in force at 0.1 to the grazing cosine: the rise is 0.5625 * 0.9^5 = 0.332151; Rho = 0.05 + 0.332151 * 0.95 = 0.365543.
    // It mirrors 0.5625 * 0.05 + 0.332151 * 0.95 = 0.343668 of it: 0.940158.
    const FHandedOver Flat = ReadHandedOver(FVector3f(1.0f - 0.365543f, 5.0f, 5.0f), 1.0f, 0.1f);
    TestEqual(TEXT("at a flat angle it mirrors nearly all it reflects"), Flat.Mirrored, 0.940158f, 1.0e-4f);
    const FHandedOver Cold = ReadHandedOver(FVector3f(0.9f, 12.0f, 10.0f), 1.0f, 1.0f);
    TestEqual(TEXT("below 0 C: the roughness"), Cold.Roughness, 0.25f);
    TestEqual(TEXT("and the temperature"), Cold.T_C, -12.0f);
    TestEqual(TEXT("a surface with a sky view hands over none"), ReadHandedOver(FVector3f(0.9f, 12.0f, 1.0f), 1.0f, 1.0f).Roughness, -1.0f);
    const FHandedOver ColdMatt = ReadHandedOver(FVector3f(0.9f, 12.0f, 2.5f), 1.0f, 1.0f);
    TestTrue(TEXT("nor one below 0 C, whose temperature is read all the same"), ColdMatt.Roughness == -1.0f && ColdMatt.T_C == -12.0f && ColdMatt.Mirrored == 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysReachTest, "RealisticSensors.Thermal.MirrorRays.Reach", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysReachTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    auto Expect = [this](const TCHAR* What, const Branch::FLine& Line, const float Coldest_C, const float Hottest_C)
    {
        const FReach Reach = ReachOf(Line, 1.0f);
        TestEqual(*FString::Printf(TEXT("%s: the coldest"), What), Reach.Coldest_C, Coldest_C, 0.01f);
        TestEqual(*FString::Printf(TEXT("%s: the hottest"), What), Reach.Hottest_C, Hottest_C, 0.01f);
    };
    // A level of 20 C and black, that takes up 0.5 of the sun: 30 C of it for all of the sun, and the level is right where a surface has 0.4.
    Branch::FLine Plain;
    FMemory::Memzero(Plain.V, sizeof(Plain.V));
    Plain.V[0] = 1.0f;
    Plain.V[4] = 20.0f;
    Expect(TEXT("without a sun"), Plain, 20.0f, 20.0f);
    Branch::FLine Sunny = Plain;
    Sunny.V[1] = 60.0f;
    Sunny.V[5] = 0.5f;
    Sunny.V[7] = 0.4f;
    Expect(TEXT("in the sun and in shade"), Sunny, 8.0f, 38.0f);
    Branch::FLine Noisy = Sunny;
    Noisy.V[9] = 1.0f;
    Noisy.V[10] = 1.5f;
    Expect(TEXT("with noise"), Noisy, 6.5f, 39.5f);
    Branch::FLine Fixed = Sunny;
    Fixed.V[2] = 90.0f;
    Fixed.V[3] = 1.0f;
    Expect(TEXT("at a fixed temperature"), Fixed, 90.0f, 90.0f);
    Branch::FLine Picture = Plain;
    Picture.V[12] = 1.0f;
    Picture.V[13] = -5.0f;
    Picture.V[14] = 300.0f;
    Expect(TEXT("with a temperature picture"), Picture, -5.0f, 300.0f);
    Branch::FLine Wet = Sunny;
    Wet.V[Branch::LineWetFloat] = 1.0f;
    Wet.V[Branch::WetTexel * 4 + 1] = -10.0f;
    Wet.V[Branch::WetTexel * 4 + 2] = 0.5f;
    Expect(TEXT("under water 10 C colder, which halves the sun's pattern"), Wet, 4.0f, 38.0f);
    Wet.V[0] = 0.5f;
    Wet.V[Branch::LineWetFloat] = 1.25f;   // a quarter of it is under the film, whose emissivity is 0.98
    TestEqual(TEXT("and what it sends then: 0.5 and a quarter of the way to 0.98"), WetEmissivityOf(Wet), 0.62f, 1.0e-5f);
    TestEqual(TEXT("a surface that cannot get wet sends what it does dry"), WetEmissivityOf(Plain), 1.0f);
    // A source of 500 K, 226.85 C, so strong that it would warm the surface by thousands.
    Branch::FLine Heated = Plain;
    Heated.V[11] = 1.0f;
    Heated.V[16] = 1.0f;
    Heated.V[17] = 1.0f;
    Heated.V[18] = 0.01f;
    Heated.V[Branch::ScalarTexels * 4 + 3] = 500.0f;
    Heated.V[(Branch::ScalarTexels + Branch::HeatSourceSlots) * 4] = 1.0f;
    Expect(TEXT("beside a heat source: as hot as that at most"), Heated, 20.0f, 226.85f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysTableTest, "RealisticSensors.Thermal.MirrorRays.Table", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysTableTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    FControllerFixture Fx;
    FMirrorRays Rays;
    TArray<FMirrorRays::FSource> Sources;
    TArray<UStaticMeshComponent*> Cubes;
    for (int32 i = 0; i < 500; ++i)
    {
        UStaticMeshComponent* const Mesh = NewObject<UStaticMeshComponent>(Fx.HostActor);
        Mesh->SetStaticMesh(Cube());
        Mesh->RegisterComponentWithWorld(Fx.World);
        Cubes.Add(Mesh);
        FMirrorRays::FSource& Source = Sources.AddDefaulted_GetRef();
        Source.Mesh = Mesh;
        Source.SlotLines.Emplace(0, Branch::FCell{ i + 1, 1 });
    }
    auto ColumnOf = [&Rays](const UStaticMeshComponent& Mesh)
    {
        const FRayTable::FObject* const Object = Rays.GetTable().Find(Mesh.GetPrimitiveSceneId().PrimIDValue);
        return Object ? Object->FirstColumn : -2.0f;
    };
    TestEqual(TEXT("before anything is gathered nothing is found"), ColumnOf(*Cubes[0]), -2.0f);
    Rays.Gather(MakeArrayView(Sources).Left(499));
    int32 Wrong = 0;
    for (int32 i = 0; i < 499; ++i) { Wrong += ColumnOf(*Cubes[i]) != static_cast<float>(i + 1); }
    TestEqual(TEXT("each of 499 is found with its own column (wrong ones)"), Wrong, 0);
    TestEqual(TEXT("the one that was left out is not"), ColumnOf(*Cubes[499]), -2.0f);
    Sources[7].SlotLines[0].Value.Column = 1234;
    Sources[8].SlotLines.Emplace(1, Branch::FCell{ 77, 1 });
    Rays.Gather(Sources);
    TestEqual(TEXT("a changed material is there after the next gathering"), ColumnOf(*Cubes[7]), 1234.0f);
    TestEqual(TEXT("so is what came in"), ColumnOf(*Cubes[499]), 500.0f);
    TestEqual(TEXT("of two materials the first stands for the whole"), ColumnOf(*Cubes[8]), 9.0f);
    const FRayTable& Table = Rays.GetTable();
    const FRayTable::FObject& Two = *Table.Find(Cubes[8]->GetPrimitiveSceneId().PrimIDValue);
    TestTrue(TEXT("each slot has its own"), Two.NumSlots == 2 && Table.Columns[Two.FirstSlot] == 9.0f && Table.Columns[Two.FirstSlot + 1] == 77.0f);
    Rays.Gather({});
    TestEqual(TEXT("and what went is gone"), ColumnOf(*Cubes[7]), -2.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysFallbackTest, "RealisticSensors.Thermal.MirrorRays.Fallback", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysFallbackTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    FMirrorWorld W;
    W.AddCube(FVector(900.0, 0.0, 50.0));
    const TCHAR* const Says = TEXT("rays cannot be traced here");
    AddExpectedMessagePlain(Says, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FTextCapture Said(Says);
    ExpectNullRhiThermalTableRefusal(*this, 1);
    W.Start(false);
    const TArray<float> Boxes = W.LookAt(1000);
    W.Sensor->Config.bMirrorRays = true;
    // Each alone keeps the engine from making what the rays of a capture are traced in, or has it made of other triangles.
    const TPair<const TCHAR*, int32> Switches[] = { { TEXT("r.RayTracing.Enable"), 0 }, { TEXT("r.RayTracing.SceneCaptures"), 0 },
        { TEXT("r.RayTracing.AllowPipeline"), 0 }, { TEXT("r.RayTracing.ForceAllRayTracingEffects"), 0 }, { TEXT("r.RayTracing.Nanite.Mode"), 1 } };
    for (const TPair<const TCHAR*, int32>& Switch : Switches)
    {
        const FScopedVariable Set(Switch.Key, Switch.Value);
        TestFalse(*FString::Printf(TEXT("%s=%d: rays cannot be traced"), Switch.Key, Switch.Value), CanTraceRays());
        TestTrue(*FString::Printf(TEXT("%s=%d: and sensor_config.json says so"), Switch.Key, Switch.Value),
            ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"boxes_no_ray_tracing\"")));
        if (FApp::CanEverRender())
        {
            const TArray<float> Picture = W.LookAt(1000);
            TestTrue(*FString::Printf(TEXT("%s=%d: the picture is the boxes', byte for byte"), Switch.Key, Switch.Value), Boxes.Num() == Width * Height
                && Picture.Num() == Boxes.Num() && FMemory::Memcmp(Picture.GetData(), Boxes.GetData(), Boxes.Num() * sizeof(float)) == 0);
        }
        else { TestFalse(TEXT("without a graphics card too"), W.Sensor->ReadyMirrorRays()); }
    }
    TestEqual(TEXT("over all these pictures the log says it once"), Said.Num(), 1);
    TestTrue(TEXT("sensor_config.json says what was asked for"), ConfigText(*W.Sensor).Contains(TEXT("\"mirror_rays\": true")));
    W.Sensor->Config.bMirrorRays = false;
    TestTrue(TEXT("not asked for: boxes"), ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"boxes\"")));
    W.Sensor->Config.bMirrorNeighbours = false;
    TestTrue(TEXT("no neighbours: sky and ground"), ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"sky_and_ground\"")));
    W.Sensor->Config.ShineStrength = 0.0f;
    TestTrue(TEXT("no shine: nothing, for nothing mirrors"), ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"nothing\"")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysWorldTest, "RealisticSensors.Thermal.MirrorRays.World", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysWorldTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("Not run: a ray needs a graphics card (-nullrhi)."));
        return true;
    }
    if (!CanTraceRays())
    {
        AddWarning(TEXT("Not run: this graphics card or project traces no rays."));
        return true;
    }
    const FBox Unit(FVector(-50.0), FVector(50.0));
    FMirrorWorld W;
    UStaticMeshComponent* const One = W.AddCube(FVector(1100.0, -250.0, 50.0));
    UInstancedStaticMeshComponent* const Many = W.Add<UInstancedStaticMeshComponent>(FVector::ZeroVector, 60.0f, 1.0f, W.Matt, Cube());
    Many->AddInstance(FTransform(FVector(1100.0, 0.0, 50.0)));
    Many->AddInstance(FTransform(FVector(1500.0, 150.0, 50.0)));
    USkeletalMesh* const Bones = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
    if (!TestNotNull(TEXT("precondition: the engine's skeletal cube"), Bones)) { return false; }
    UPoseableMeshComponent* const Animated = W.Add<UPoseableMeshComponent>(FVector(1100.0, 300.0, 0.0), 60.0f, 1.0f, W.Matt);
    Animated->SetSkinnedAssetAndUpdate(Bones);
    Animated->SetMaterial(0, W.Matt);
    Animated->SetWorldScale3D(FVector(4.0));
    const FName Bone = Animated->GetBoneName(Animated->GetNumBones() - 1);
    auto BoneNow = [&]() { return Animated->GetBoneTransformByName(Bone, EBoneSpaces::WorldSpace); };
    const FTransform BoneWas = BoneNow();
    const FBox SkinWas = Bones->GetImportedBounds().GetBox();

    // The corners of all of it now. The skeletal cube's lower end hangs on its first bone, its upper end on this one.
    auto Where = [&]()
    {
        TArray<TArray<FVector>> Out;
        if (IsValid(One) && One->IsVisible()) { Out.Add(CornersOf(Unit, One->GetComponentTransform())); }
        for (int32 i = 0; i < Many->GetInstanceCount(); ++i)
        {
            FTransform Place;
            Many->GetInstanceTransform(i, Place, true);
            Out.Add(CornersOf(Unit, Place));
        }
        const FTransform Moved = BoneWas.Inverse() * BoneNow();
        TArray<FVector>& Skin = Out.Add_GetRef(CornersOf(SkinWas, Animated->GetComponentTransform()));
        for (int32 k = 4; k < 8; ++k) { Skin[k] = Moved.TransformPosition(Skin[k]); }
        return Out;
    };

    W.Start(true);
    ExpectMirrored(*this, TEXT("at rest"), W.Look(), Where());
    One->SetWorldLocation(FVector(1000.0, -120.0, 50.0));
    ExpectMirrored(*this, TEXT("a cube moved"), W.Look(), Where());
    Many->UpdateInstanceTransform(1, FTransform(FVector(1250.0, 180.0, 50.0)), true, true);
    ExpectMirrored(*this, TEXT("an instance moved"), W.Look(), Where());
    Animated->SetBoneLocationByName(Bone, BoneWas.GetLocation() + FVector(-150.0, 40.0, 30.0), EBoneSpaces::WorldSpace);
    Animated->RefreshBoneTransforms();   // as its tick does
    Animated->MarkRenderDynamicDataDirty();
    ExpectMirrored(*this, TEXT("a bone moved"), W.Look(), Where());
    TestTrue(TEXT("precondition: the bone did move"), BoneNow().GetLocation().Equals(BoneWas.GetLocation() + FVector(-150.0, 40.0, 30.0), 0.1));

    One->SetVisibility(false);
    ExpectMirrored(*this, TEXT("a cube hidden in the game"), W.Look(), Where());
    One->SetVisibility(true);
    W.Look();
    W.Sensor->HiddenComponents.Add(One);
    {
        const FVector Corner = One->GetComponentLocation();
        TArray<TArray<FVector>> Others = Where();
        Others.RemoveAt(0);
        ExpectMirrored(*this, TEXT("one hidden from this camera"), W.Look(), Others);
        TestTrue(TEXT("precondition: it is there for others"), One->IsVisible() && One->GetComponentLocation() == Corner);
    }
    W.Sensor->HiddenComponents.Reset();
    ExpectMirrored(*this, TEXT("and shown again"), W.Look(), Where());

    // A new object, warm; then a material of its own that a camera sees cold in place of it; then it goes.
    UStaticMeshComponent* const New = W.AddCube(FVector(800.0, 60.0, 50.0));
    TArray<TArray<FVector>> With = Where();
    With.Add(CornersOf(Unit, New->GetComponentTransform()));
    ExpectMirrored(*this, TEXT("a new object"), W.Look(), With);
    New->SetMaterial(0, W.Bare);
    ExpectMirrored(*this, TEXT("bare metal now"), W.Look(), Where(), CornersOf(Unit, New->GetComponentTransform()));
    New->SetMaterial(0, W.Matt);
    ExpectMirrored(*this, TEXT("its first material again"), W.Look(), With);
    W.Retag(*New, -40.0f, 1.0f);
    ExpectMirrored(*this, TEXT("cold now"), W.Look(), Where(), CornersOf(Unit, New->GetComponentTransform()));
    New->GetOwner()->Destroy();
    ExpectMirrored(*this, TEXT("a destroyed one"), W.Look(), Where());

    const TArray<float> First = W.LookAt(1000), Second = W.LookAt(1000);
    TestTrue(TEXT("the same frame again: the same bytes"), First.Num() == Width * Height && FMemory::Memcmp(First.GetData(), Second.GetData(), First.Num() * sizeof(float)) == 0);
    TestTrue(TEXT("sensor_config.json says rays"), ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"rays\"")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysSurfacesTest, "RealisticSensors.Thermal.MirrorRays.Surfaces", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysSurfacesTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("Not run: a ray needs a graphics card (-nullrhi)."));
        return true;
    }
    if (!CanTraceRays())
    {
        AddWarning(TEXT("Not run: this graphics card or project traces no rays."));
        return true;
    }
    {
        // Warm above, and below it bare metal, which is as cold as the sky.
        FMirrorWorld W;
        W.Start(true);
        UStaticMeshComponent* const Halves = W.Add<UStaticMeshComponent>(FVector(900.0, -200.0, 80.0), 60.0f, 1.0f, W.Matt, MakeHalves(1));
        Halves->SetWorldScale3D(FVector(1.6));
        Halves->SetMaterial(1, W.Bare);
        const FBox Upper(FVector(-50.0, -50.0, 0.0), FVector(50.0)), Lower(FVector(-50.0), FVector(50.0, 50.0, 0.0));
        W.Look();
        if (GShaderCompilingManager) { GShaderCompilingManager->FinishAllCompilation(); }
        ExpectMirrored(*this, TEXT("a mesh of two materials"), W.Look(), { CornersOf(Upper, Halves->GetComponentTransform()) },
            CornersOf(Lower, Halves->GetComponentTransform()));
        Halves->GetOwner()->Destroy();

        // Twice as long as it was made: no level of detail has its corners. Its first material stands for all of it.
        USplineMeshComponent* const Bent = W.Add<USplineMeshComponent>(FVector(1000.0, 150.0, 50.0), 60.0f, 1.0f, W.Matt, MakeHalves(2));
        Bent->SetMaterial(1, W.Bare);
        Bent->SetStartAndEnd(FVector(-100.0, 0.0, 0.0), FVector(200.0, 0.0, 0.0), FVector(100.0, 0.0, 0.0), FVector(200.0, 0.0, 0.0));
        W.Look();
        if (GShaderCompilingManager) { GShaderCompilingManager->FinishAllCompilation(); }
        ExpectMirrored(*this, TEXT("a bent mesh of two materials and two levels of detail"), W.Look(),
            { CornersOf(FBox(FVector(-100.0, -50.0, -50.0), FVector(100.0, 50.0, 50.0)), Bent->GetComponentTransform()) });

        const TCHAR* const Says = TEXT("r.RayTracing.Geometry.SkeletalMeshes is 0");
        AddExpectedMessagePlain(Says, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        FTextCapture Said(Says);
        const FScopedVariable NoAnimated(TEXT("r.RayTracing.Geometry.SkeletalMeshes"), 0);
        W.Look();
        W.Look();
        TestEqual(TEXT("animated meshes left out by the engine: told of once in two pictures"), Said.Num(), 1);
    }

    // A floor of roughness 0.3 and emissivity 0.5 below 0 C, looked at from straight above, and over it a disc, its lower side 4 m up.
    // Of the floor's radiance, in units of T^4:
    //   its own         0.5 T^4, head-on, where nothing rises toward a grazing view
    //   it mirrors      (1 - 0.3)^2 = 0.49 of the other 0.5: 0.245 of what the rays meet; the rest is scattered sky and ground
    // A facet's slope is beyond t for a^2 / (a^2 + t^2) of the rays (GGX, head-on), with a = 0.3^2 = 0.09. A ray from a facet of slope t
    // leaves at twice that angle, and meets a disc of radius r while the tangent of it is below r / 4 m.
    //   r = 72.59 cm    t = 0.09: half of the rays
    //   r = 4000 cm     t = 0.9049: 0.9902 of them
    FMirrorWorld W(0.3f, -20.0f, 0.5f);
    UStaticMeshComponent* const Disc = W.Add<UStaticMeshComponent>(FVector(2000.0, 0.0, 450.0), -35.0f, 1.0f, W.Matt,
        LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder")));
    W.Start(true);
    W.Sensor->Config.MirrorRaysPerPixel = 64;
    W.Sensor->SetWorldLocationAndRotation(FVector(2000.0, 0.0, 200.0), FRotator(-90.0, 0.0, 0.0));
    auto T4 = [](const double T_C) { return FMath::Pow(T_C + 273.15, 4.0); };
    auto Sent = [&]()   // by the floor right below the camera, the mean of 64 pixels
    {
        const TArray<float> Picture = W.Look();
        double Sum = 0.0;
        for (int32 y = 0; y < 8 && Picture.Num() == Width * Height; ++y)
        {
            for (int32 x = 0; x < 8; ++x) { Sum += T4(Picture[(Height / 2 - 4 + y) * Width + Width / 2 - 4 + x]) / 64.0; }
        }
        return Sum;
    };
    for (const auto& [Radius, Share] : { TPair<double, double>(72.59, 0.5), TPair<double, double>(4000.0, 0.9902) })
    {
        Disc->SetWorldScale3D(FVector(Radius / 50.0, Radius / 50.0, 1.0));
        W.Retag(*Disc, -35.0f, 1.0f);
        const double Colder = Sent();
        W.Retag(*Disc, -5.0f, 1.0f);
        const double Mirrored = (Sent() - Colder) / (T4(-5.0) - T4(-35.0));
        AddInfo(FString::Printf(TEXT("a disc of %.0f cm: the rough floor mirrors %.4f of it, by the law %.4f"), Radius, Mirrored, 0.245 * Share));
        TestEqual(*FString::Printf(TEXT("a disc of %.0f cm, 30 C warmer: the share of it that the rough floor mirrors"), Radius), Mirrored, 0.245 * Share, 0.005);
    }
    const double Before = Sent();
    W.Retag(*W.Floor, -40.0f, 0.5f);
    const double Own = (Before - Sent()) / (T4(-20.0) - T4(-40.0));
    AddInfo(FString::Printf(TEXT("the floor sends %.4f of its own, by the law 0.5"), Own));
    TestEqual(TEXT("the floor itself 20 C colder: what it sends of its own"), Own, 0.5, 0.01);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysFilterTest, "RealisticSensors.Thermal.MirrorRays.Filter", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysFilterTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("Not run: a ray needs a graphics card (-nullrhi)."));
        return true;
    }
    if (!CanTraceRays())
    {
        AddWarning(TEXT("Not run: this graphics card or project traces no rays."));
        return true;
    }
    {
        // A floor as smooth as a wet road, and a warm cube that stands on it.
        FMirrorWorld W(0.25f);
        W.AddCube(FVector(900.0, 0.0, 50.0));
        W.Start(true);
        const FSeen Filtered = W.Watch(1, 16);
        TestTrue(TEXT("sensor_config.json says rays"), ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"rays\"")));
        const FScopedVariable NoFilter(FilterSwitch, 0);
        TestTrue(TEXT("and that the grain was left in"), ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"rays_no_filter\"")));
        const FSeen Grainy = W.Watch(1, 16), True = W.Watch(64, 16);
        // Where there was grain: the mirror image of the cube and what is round it, and the sky's all over the floor.
        double Before = 0.0, After = 0.0, Off = 0.0, OffSquare = 0.0;
        int32 Num = 0;
        for (int32 i = 0; i < Width * Height; ++i)
        {
            if (Grainy.Spread[i] < 0.5) { continue; }
            ++Num;
            Before += FMath::Square(Grainy.Spread[i]);
            After += FMath::Square(Filtered.Spread[i]);
            Off += Filtered.Mean[i] - True.Mean[i];
            OffSquare += FMath::Square(Filtered.Mean[i] - True.Mean[i]);
        }
        if (!TestTrue(TEXT("precondition: the floor is grainy without the filter"), Num > Width * Height / 4)) { return false; }
        Before = FMath::Sqrt(Before / Num);
        After = FMath::Sqrt(After / Num);
        AddInfo(FString::Printf(TEXT("grain of one ray a pixel %.3f C, filtered %.3f C; the mean off by %+.3f C, root mean square %.3f C; %d pixels"),
            Before, After, Off / Num, FMath::Sqrt(OffSquare / Num), Num));
        TestTrue(TEXT("a rough floor: the filter leaves less than a tenth of the grain"), After < Before / 10.0);
        TestEqual(TEXT("and keeps the mean"), Off / Num, 0.0, 0.1);
        TestTrue(TEXT("in each place too, the outline of the cube's image and its foot among them"), FMath::Sqrt(OffSquare / Num) < Before / 10.0);
    }
    // A perfect mirror, from 9 m; and in a parallel view from 60 m, where all of a floor looks the same way, one almost as smooth too.
    for (const TPair<float, bool>& Case : { TPair<float, bool>(0.0f, false), TPair<float, bool>(0.0f, true), TPair<float, bool>(0.02f, true) })
    {
        FMirrorWorld W(Case.Key);
        // So wide that the engine keeps it among what rays meet from 60 m too; its left end is in the middle of the picture.
        W.AddCube(FVector(900.0, 300.0, 50.0))->SetWorldScale3D(FVector(1.0, 6.0, 1.0));
        W.Start(true);
        if (Case.Value)
        {
            W.Sensor->ProjectionType = ECameraProjectionMode::Orthographic;
            W.Sensor->OrthoWidth = 300.0f;
            const FRotator Down(-20.0, 0.0, 0.0);
            W.Sensor->SetWorldLocationAndRotation(FVector(850.0, 0.0, 0.0) - 6000.0 * Down.Vector(), Down);
            W.Look();
        }
        const FSeen Filtered = W.Watch(1, 8);
        const FScopedVariable NoFilter(FilterSwitch, 0);
        const FSeen Grainy = W.Watch(1, 8);
        // The edge of the image is a step: what a pixel there took from its neighbour would show as its share of that, all along it.
        int32 Changed = 0;
        double Most = 0.0, Warmest = -1000.0, Coldest = 1000.0;
        for (int32 i = Width * Height / 2; i < Width * Height; ++i)
        {
            const double By = FMath::Abs(Filtered.Mean[i] - Grainy.Mean[i]);
            Changed += By > 0.3 ? 1 : 0;
            Most = FMath::Max(Most, By);
            Warmest = FMath::Max(Warmest, Grainy.Mean[i]);
            Coldest = FMath::Min(Coldest, Grainy.Mean[i]);
        }
        const FString What = FString::Printf(TEXT("a mirror of roughness %.2f%s"), Case.Key, Case.Value ? TEXT(" in a parallel view") : TEXT(""));
        AddInfo(FString::Printf(TEXT("%s: the filter changes %d pixels, none by more than %.3f C, over a step of %.1f C"),
            *What, Changed, Most, Warmest - Coldest));
        TestTrue(*FString::Printf(TEXT("%s: precondition: the warm thing is mirrored"), *What), Warmest - Coldest > 50.0);
        // One that is almost smooth has single rays that go astray, and where they meet the sky the filter takes that out.
        TestTrue(*FString::Printf(TEXT("%s: it stays as it is, its edges too"), *What), Changed <= (Case.Key > 0.0f ? Width * Height / 1000 : 0));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysEdgesTest, "RealisticSensors.Thermal.MirrorRays.Edges", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysEdgesTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("Not run: a ray needs a graphics card (-nullrhi)."));
        return true;
    }
    if (!CanTraceRays())
    {
        AddWarning(TEXT("Not run: this graphics card or project traces no rays."));
        return true;
    }
    // A floor as smooth as a wet road with three things on it, each with a warm cube behind it that one side of its edge mirrors and the
    // other does not, or much less.
    FMirrorWorld W(0.25f);
    UMaterial* const Smooth = MakePreparedMaterial(TEXT("RsMirrorRaysTestSmooth"), 0.25f);
    // To the left it ends and a rougher one lies beside it.
    W.Floor->SetWorldLocation(FVector(2000.0, 925.0, -50.0));
    W.Floor->SetWorldScale3D(FVector(40.0, 21.5, 1.0));
    W.Add<UStaticMeshComponent>(FVector(2000.0, -1075.0, -50.0), 10.0f, 0.1f, MakePreparedMaterial(TEXT("RsMirrorRaysTestRougher"), 0.6f), Cube())
        ->SetWorldScale3D(FVector(40.0, 18.5, 1.0));
    W.AddCube(FVector(900.0, -200.0, 50.0));
    // In the middle a step, 50 cm high: over its far edge the floor behind it is seen.
    W.Add<UStaticMeshComponent>(FVector(450.0, 0.0, 0.0), 10.0f, 0.1f, Smooth, Cube())->SetWorldScale3D(FVector(3.0, 1.6, 1.0));
    W.AddCube(FVector(950.0, 0.0, 50.0))->SetWorldScale3D(FVector(1.0, 2.0, 1.0));
    // To the right a ramp, 15 degrees steep.
    const FRotator Steep(15.0, 0.0, 0.0);
    UStaticMeshComponent* const Ramp = W.Add<UStaticMeshComponent>(
        FVector(600.0, 160.0, 0.0) + Steep.RotateVector(FVector(100.0, 0.0, -1.0)), 10.0f, 0.1f, Smooth, Cube());
    Ramp->SetWorldScale3D(FVector(2.0, 1.2, 0.02));
    Ramp->SetWorldRotation(Steep);
    W.AddCube(FVector(900.0, 225.0, 90.0))->SetWorldScale3D(FVector(1.0, 1.5, 1.0));
    W.Start(true);
    const FSeen Filtered = W.Watch(1, 32);
    const FScopedVariable NoFilter(FilterSwitch, 0);
    const FSeen True = W.Watch(64, 16);
    const struct { const TCHAR* What; FVector From, To; } Edges[] = {
        { TEXT("a smooth floor beside a rougher one"), FVector(600.0, -150.0, 0.0), FVector(800.0, -150.0, 0.0) },
        { TEXT("the edge of a step"), FVector(600.0, -50.0, 50.0), FVector(600.0, 50.0, 50.0) },
        { TEXT("the foot of a ramp"), FVector(600.0, 120.0, 0.0), FVector(600.0, 200.0, 0.0) } };
    for (const auto& Edge : Edges)
    {
        const FVector2D A = PixelOf(Edge.From), B = PixelOf(Edge.To);
        double Square = 0.0;
        int32 Num = 0;
        for (int32 i = 0; i < Width * Height; ++i)
        {
            const FVector2D Pixel(i % Width + 0.5, i / Width + 0.5);
            if (FVector2D::Distance(Pixel, FMath::ClosestPointOnSegment2D(Pixel, A, B)) > 2.0) { continue; }
            ++Num;
            Square += FMath::Square(Filtered.Mean[i] - True.Mean[i]);
        }
        AddInfo(FString::Printf(TEXT("%s: the filtered mean is off by %.2f C, root mean square, in %d pixels along it"), Edge.What, FMath::Sqrt(Square / Num), Num));
        TestTrue(*FString::Printf(TEXT("%s: nothing comes over from the other side"), Edge.What), Num > 50 && FMath::Sqrt(Square / Num) < 1.5);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysSkyTest, "RealisticSensors.Thermal.MirrorRays.Sky", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysSkyTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("Not run: a ray needs a graphics card (-nullrhi)."));
        return true;
    }
    if (!CanTraceRays())
    {
        AddWarning(TEXT("Not run: this graphics card or project traces no rays."));
        return true;
    }
    FMirrorWorld W(0.25f);
    W.Start(true);
    for (const float Roll_deg : { 0.0f, 15.0f })
    {
        W.Floor->SetWorldRotation(FRotator(0.0, 0.0, Roll_deg));
        W.Look();
        const FVector N = W.Floor->GetUpVector(), On = W.Floor->GetComponentLocation() + 50.0 * N;
        W.Sensor->Config.bMirrorRays = true;
        const FScopedVariable NoFilter(FilterSwitch, 0);
        const FSeen Rays = W.Watch(64, 16);
        W.Sensor->Config.bMirrorRays = false;
        W.Look();
        const TArray<float> Picture = W.Look();
        TestTrue(TEXT("sensor_config.json says boxes"), ConfigText(*W.Sensor).Contains(TEXT("\"mirrors_from\": \"boxes\"")));
        for (const FVector2D& Band : { FVector2D(3.0, 6.0), FVector2D(6.0, 12.0), FVector2D(12.0, 20.0), FVector2D(20.0, 30.0) })
        {
            double Square = 0.0, Sum = 0.0;
            int32 Num = 0;
            for (int32 i = 0; i < Picture.Num(); ++i)
            {
                const FVector Way = FRotator(Pitch_deg, 0.0, 0.0).RotateVector(FVector(0.5 * Width / FMath::Tan(FMath::DegreesToRadians(0.5 * Fov_deg)),
                    i % Width + 0.5 - 0.5 * Width, 0.5 * Height - (i / Width + 0.5))).GetSafeNormal();
                const double Into = -(Way | N), Flat_deg = FMath::RadiansToDegrees(FMath::Asin(Into));
                if (Flat_deg < Band.X || Flat_deg > Band.Y) { continue; }
                // On the floor, half a metre inside its edges.
                const FVector At = W.Floor->GetComponentTransform().InverseTransformPosition(Eye + Way * (((Eye - On) | N) / Into));
                if (FMath::Max(FMath::Abs(At.X), FMath::Abs(At.Y)) > 49.0) { continue; }
                ++Num;
                Sum += Picture[i] - Rays.Mean[i];
                Square += FMath::Square(Picture[i] - Rays.Mean[i]);
            }
            const FString What = FString::Printf(TEXT("a floor that leans %.0f degrees, seen at %.0f to %.0f degrees"), Roll_deg, Band.X, Band.Y);
            AddInfo(FString::Printf(TEXT("%s: off the mean of many rays by %+.3f C, root mean square %.3f C, %d pixels"), *What, Sum / Num, FMath::Sqrt(Square / Num), Num));
            TestTrue(*FString::Printf(TEXT("%s: the sky of its whole lobe is mirrored"), *What), Num > 500 && FMath::Sqrt(Square / Num) < 0.3);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorRaysShaderNumbersTest, "RealisticSensors.Thermal.MirrorRays.ShaderNumbers", RsMirrorRaysTest::TestFlags)
bool FRSThermalMirrorRaysShaderNumbersTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorRaysTest;
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    if (!TestTrue(TEXT("the plugin is there"), Plugin.IsValid())) { return false; }
    struct FShared { const TCHAR* File; TArray<FString> Wants; };
    const FShared Files[] = {
        { TEXT("ThermalSide.ush"), {
            // What a pixel hands over, and the copy of what reads it back.
            FString::Printf(TEXT("[branch] if (Around.y < %.1f)"), Branch::RaysLine + 0.5f),
            TEXT("return float4(1.0 - Rho, R, Gloss > 0.0 ? 1.0 : 0.0, 1.0);"),
            TEXT("const float Rho0 = clamp((Rho - Rise) / max(1.0 - Rise, 0.000001), 0.0, Rho);") } },
        { TEXT("ThermalMirrorRays.usf"), {
            FString::Printf(TEXT("ValuesTex.Load(int3(%d, 0, 0)).x"), Branch::ShineTexel),
            TEXT("(Component * 2654435761u) >> 7"),
            TEXT("struct FRayObject { uint Component; uint FirstSlot; uint NumSlots; uint FirstLod; uint NumLods; int Skinned; float FirstColumn; };"),
            TEXT("struct FRayLod { uint FirstSection; uint NumSections; uint NumUVs; uint NumVertices; };") } },
    };
    for (const auto& [File, Wants] : Files)
    {
        FString Shader;
        if (!TestTrue(*FString::Printf(TEXT("%s was read"), File), FFileHelper::LoadFileToString(Shader, *(Plugin->GetBaseDir() / TEXT("Shaders/Private") / File)))) { return false; }
        for (const FString& Want : Wants) { TestTrue(*FString::Printf(TEXT("%s says '%s'"), File, *Want), Shader.Contains(Want, ESearchCase::CaseSensitive)); }
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
