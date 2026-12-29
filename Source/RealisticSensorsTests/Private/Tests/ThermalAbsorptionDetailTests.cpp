// ThermalAbsorptionDetailTests.cpp — the sun a pixel takes up by its own colour (RS ADR-0058).
//
//   .TwinIsALevel — a level's AbsorptionSlope_C is what a second level with AbsorptionTwinStep more absorptivity reads
//     above it, over that step: at the seed and through a day and a night of advances, with and without ground under
//     it. The slope is largest by day, lags the sun, and fades after sunset, slower over ground.
//   .TwinIsAComponent — the same for a dynamic thermal component, while it warms up in the sun and settled.
//   .GivenTemperature — a pinned and a fixed level have no slope, and a released pin grows one again.
//   .Presets — vegetation, skin, water and glass carry no detail; every other preset the whole of it.
//   .OldTables — the types of a table whose recorded preset has no detail and whose saved value has: named, in a library
//     and in a palette, and said once per table in a Warning that carries the command, only while the strength is above 0.
//   .TableTexel — the detail's place in a value line (texel 7, ThermalSide.ush's V7): all 0 while the strength is 0, for
//     a fixed or textured line and for a value that is not finite; else slope, strength, limit; no other float moves.
//   .OwnColourWire — WireOwnColourToSide wires the very output the switch takes into the thermal side, once; while the
//     strength is above 0 the walk counts the materials without that wire in one Warning, once, and still draws them;
//     at strength 0 it says nothing. The strength is 1 by default, and sensor_config.json carries the two settings always.
//   .MeanOfTheVisible — a masked material's mean colour counts only the texels its cut-out leaves, at its own clip value.
//   .ColourThatDepends — what a colour or a cut-out reads of the surface it is on, by how the measuring can show it: a made
//     point carries it, or a whole component does, or it is drawn at both ends, or it is refused; through functions, layers,
//     static switches, vertex interpolators, derivatives and material attributes, of which only the colour's own counts. One that reads the surface has no mean without a surface, and an
//     editor that cannot measure says so of itself, not of the material.
//   .SpreadByArea — points are spread over pieces of surface by their area, the same way each time.
//   .MeanOnAMesh — the measured mean of a mesh of a black and a white square is the white one's share of the area, its scale
//     in the world included. On a real GPU only: under -nullrhi nothing is drawn, and the test says so.
//   .RandomNumberMoves — a colour that is an instance's random number, squared: the drawn mean moves with the number, and the
//     mean is the average over the numbers, not the colour at one of them. On a real GPU only.
//   .InlineMultiplier — two inline slot overrides that differ only in AbsorptionDetail share one level and draw each with
//     its own multiplier, through the mint, the per-capture push and an actor's own (member) sets.
// The shift itself (its sign, its limit, its night fade in a picture) is the shader's: it needs a GPU, and is read off
// the pictures of the testbed's street scene (Content/Scratch/ThermalStreet).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.AbsorptionDetail; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSwitchedMaterial.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"   // GetThermalPresetProperties
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionGetMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionPerInstanceRandom.h"
#include "Materials/MaterialExpressionSetMaterialAttributes.h"
#include "Materials/MaterialExpressionStaticSwitch.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/MaterialFunctionMaterialLayer.h"
#include "Misc/App.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshDescription.h"
#include "Thermal/ThermalBranchPins.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalColourMeasure.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RsAbsorptionDetailTest
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A clear, windy summer day: a climate, a driven sun, and the directional source it aims. */
    URsSunDriverComponent* BuildDay(UWorld* World, UThermalWorldSubsystem& Subsys)
    {
        UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(World);
        Profile->AirTemperatureMean_C            = 22.0f;
        Profile->AirTemperatureRange_C           = 12.0f;
        Profile->AirTemperaturePeakHour_h        = 15.0f;
        Profile->ClearSkyTemperature_C           = 8.0f;
        Profile->CloudCover_frac                 = 0.0f;
        Profile->SolarBulkGain_C                 = 40.0f;
        Profile->SolarSurfaceGain_C              = 40.0f;
        Profile->ConvectionCoefficient_W_per_m2K = 10.9f;
        Profile->WindVelocity_m_per_s            = FVector(200.0, 0.0, 0.0);
        Subsys.DefaultClimateProfile = Profile;
        AActor* Rig = World->SpawnActor<AActor>();
        UThermalObjectComponent* Source = NewObject<UThermalObjectComponent>(Rig);
        Source->Shape         = EThermalSourceShape::Directional;
        Source->Temperature_C = 5500.0f;
        Source->bSkipDynamics = true;
        Rig->AddInstanceComponent(Source);
        Source->RegisterComponent();
        URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>(Rig);
        Driver->bEnabled = true;
        Rig->AddInstanceComponent(Driver);
        Driver->RegisterComponent();
        return Driver;
    }

    FMaterialThermal Surface(const float Alpha, const float GroundP_tiu)
    {
        FMaterialThermal M = GetThermalPresetProperties(EThermalMaterialPreset::Concrete);
        M.SolarAbsorptivity = Alpha;
        M.GroundThermalInertia_tiu = GroundP_tiu;
        return M;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailTwinIsALevelTest,
    "RealisticSensors.Thermal.AbsorptionDetail.TwinIsALevel",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailTwinIsALevelTest::RunTest(const FString& Parameters)
{
    using namespace RsAbsorptionDetailTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    URsSunDriverComponent* Sun = BuildDay(Fx.World, *Subsys);
    auto SetHour = [Subsys, Sun](const float Hour)
    {
        Subsys->SetTimeOfDayHours(Hour);
        Sun->ApplyHour(Hour);
    };

    constexpr float Alpha = 0.6f;
    constexpr float Step = RS::Thermal::AbsorptionTwinStep;
    const float Grounds[] = { 0.0f, 1785.0f };
    const TCHAR* const Names[] = { TEXT("no ground"), TEXT("ground") };
    FThermalLevelKey Own[2], More[2];
    SetHour(13.0f);
    for (int32 g = 0; g < 2; ++g)
    {
        Own[g]  = RS::Thermal::MakeTypeKey(FName(*FString::Printf(TEXT("TwinOwn%d"), g)));
        More[g] = RS::Thermal::MakeTypeKey(FName(*FString::Printf(TEXT("TwinMore%d"), g)));
        Subsys->RegisterLevel(Own[g],  Surface(Alpha, Grounds[g]), FVector::ZeroVector);
        Subsys->RegisterLevel(More[g], Surface(Alpha + Step, Grounds[g]), FVector::ZeroVector);
    }
    Subsys->ColdStartLevels();

    // The second level is the anchor: the same registry, seed and advance, with the absorptivity itself changed.
    float Slope[2] = {};
    auto Compare = [&](const TCHAR* When)
    {
        for (int32 g = 0; g < 2; ++g)
        {
            const FThermalLevel* A = Subsys->GetLevel(Own[g]);
            const FThermalLevel* B = Subsys->GetLevel(More[g]);
            if (!TestTrue(TEXT("both levels exist"), A && B)) { return; }
            Slope[g] = A->AbsorptionSlope_C;
            const float Want = (B->T_C - A->T_C) / Step;
            AddInfo(FString::Printf(TEXT("%s, %s: level %.3f C, slope %.3f, the other level's %.3f C per unit; deep %.3f, %.3f"),
                When, Names[g], A->T_C, Slope[g], Want, A->DeepAbsorptionSlope_C, (B->T_deep_C - A->T_deep_C) / Step));
            // 0.05 C per unit = 0.0025 C between the two levels: the seeds' own tolerance (1e-3) over the step.
            TestEqual(FString::Printf(TEXT("%s, %s: the slope is the other level's"), When, Names[g]), Slope[g], Want, 0.05f);
        }
    };
    Compare(TEXT("seeded at 13:00"));
    TestTrue(TEXT("a sunlit surface that takes up more is warmer"), Slope[0] > 5.0f && Slope[1] > 2.0f);

    float At[25][2] = {};
    double Now = Subsys->GetThermalSeconds();
    for (int32 i = 1; i <= 14 * 12; ++i)   // 13:00 to 03:00, five minutes a step
    {
        const float Hour = FMath::Fmod(13.0f + i / 12.0f, 24.0f);
        SetHour(Hour);
        Now += 300.0;
        Subsys->AdvanceLevels(Now);
        if (i % 12 == 0)
        {
            Compare(*FString::Printf(TEXT("%02d:00"), FMath::RoundToInt(Hour) % 24));
            At[i / 12][0] = Slope[0];
            At[i / 12][1] = Slope[1];
        }
    }
    // Sunset is at 18:00 on this arc: hour index 5; 19:00 is 6, 03:00 is 14.
    for (int32 g = 0; g < 2; ++g)
    {
        TestTrue(FString::Printf(TEXT("%s: an hour after sunset it has shrunk from 14:00 but is not gone"), Names[g]),
                 At[6][g] < At[1][g] && At[6][g] > 0.0f);
        TestTrue(FString::Printf(TEXT("%s: by 03:00 it is smaller again"), Names[g]), At[14][g] < At[6][g]);
    }
    TestTrue(TEXT("over ground, which stored the day, more of it is left at 03:00"), At[14][1] > At[14][0]);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailTwinIsAComponentTest,
    "RealisticSensors.Thermal.AbsorptionDetail.TwinIsAComponent",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailTwinIsAComponentTest::RunTest(const FString& Parameters)
{
    using namespace RsAbsorptionDetailTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    URsSunDriverComponent* Sun = BuildDay(Fx.World, *Subsys);
    // A test world runs no BeginPlay, so the driver does not follow the spin-up's clock: the sun stands at 13:00.
    Sun->ApplyHour(13.0f);
    UThermalObjectComponent* Two[2] = {};
    for (int32 k = 0; k < 2; ++k)
    {
        // Kilometres apart, so neither warms the other.
        AActor* Owner = Fx.World->SpawnActor<AActor>();
        Two[k] = NewObject<UThermalObjectComponent>(Owner);
        Two[k]->SolarAbsorptivity = 0.6f + k * RS::Thermal::AbsorptionTwinStep;
        Two[k]->ThermalInertia = EThermalInertia::Slow;   // so a quarter of an hour in the sun does not settle it
        Owner->AddInstanceComponent(Two[k]);
        Owner->SetRootComponent(Two[k]);
        Two[k]->RegisterComponent();
        Owner->SetActorLocation(FVector(k * 1.0e6, 0.0, 0.0));
    }
    float Early = 0.0f;
    for (const float From : { 12.75f, 6.0f })   // still warming up from the air, then settled
    {
        Subsys->DiurnalSpinup(13.0f, From, 300.0f, 1000);
        const float Slope = Two[0]->AbsorptionSlope_C;
        const float Want = (Two[1]->CurrentT_bulk_C - Two[0]->CurrentT_bulk_C) / RS::Thermal::AbsorptionTwinStep;
        AddInfo(FString::Printf(TEXT("from %.2f h: component %.3f C, slope %.3f, the other component's %.3f"), From,
                                Two[0]->CurrentT_bulk_C, Slope, Want));
        TestEqual(TEXT("the slope is the other component's"), Slope, Want, 0.05f);
        TestTrue(TEXT("warmer in the sun, and more so the longer it stood in it"), Slope > Early + 0.5f);
        Early = Slope;
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailGivenTemperatureTest,
    "RealisticSensors.Thermal.AbsorptionDetail.GivenTemperature",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailGivenTemperatureTest::RunTest(const FString& Parameters)
{
    using namespace RsAbsorptionDetailTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    URsSunDriverComponent* Sun = BuildDay(Fx.World, *Subsys);
    Subsys->SetTimeOfDayHours(13.0f);
    Sun->ApplyHour(13.0f);
    const FThermalLevelKey Pinned = RS::Thermal::MakeTypeKey(FName(TEXT("DetailPinned")));
    const FThermalLevelKey Fixed = RS::Thermal::MakeTypeKey(FName(TEXT("DetailFixed")));
    FMaterialThermal Held = Surface(0.6f, 0.0f);
    Held.bFixedTemperature = true;
    Held.FixedTemperature_C = 60.0f;
    Subsys->RegisterLevel(Pinned, Surface(0.6f, 0.0f), FVector::ZeroVector);
    Subsys->RegisterLevel(Fixed, Held, FVector::ZeroVector);
    Subsys->ColdStartLevels();
    TestTrue(TEXT("before the pin it has a slope"), Subsys->GetLevel(Pinned)->AbsorptionSlope_C > 5.0f);
    Subsys->PinLevel(Pinned, 50.0f);
    TestEqual(TEXT("a pinned level has none at once"), Subsys->GetLevel(Pinned)->AbsorptionSlope_C, 0.0f);
    double Now = Subsys->GetThermalSeconds();
    Subsys->AdvanceLevels(Now += 600.0);
    TestEqual(TEXT("nor after an advance"), Subsys->GetLevel(Pinned)->AbsorptionSlope_C, 0.0f);
    TestEqual(TEXT("a fixed level has none"), Subsys->GetLevel(Fixed)->AbsorptionSlope_C, 0.0f);
    Subsys->ReleaseLevel(Pinned);
    Subsys->AdvanceLevels(Now += 600.0);
    const float Grown = Subsys->GetLevel(Pinned)->AbsorptionSlope_C;
    TestTrue(FString::Printf(TEXT("released, it grows from none (%.3f)"), Grown), Grown > 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailPresetsTest,
    "RealisticSensors.Thermal.AbsorptionDetail.Presets",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailPresetsTest::RunTest(const FString& Parameters)
{
    const TSet<EThermalMaterialPreset> None = { EThermalMaterialPreset::Vegetation, EThermalMaterialPreset::Skin,
                                                EThermalMaterialPreset::Water, EThermalMaterialPreset::Glass };
    const UEnum* Enum = StaticEnum<EThermalMaterialPreset>();
    for (int32 i = 0; i < Enum->NumEnums() - 1; ++i)
    {
        const EThermalMaterialPreset Preset = static_cast<EThermalMaterialPreset>(Enum->GetValueByIndex(i));
        TestEqual(*Enum->GetNameStringByIndex(i), GetThermalPresetProperties(Preset).AbsorptionDetail,
                  None.Contains(Preset) ? 0.0f : 1.0f);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailOldTablesTest,
    "RealisticSensors.Thermal.AbsorptionDetail.OldTables",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailOldTablesTest::RunTest(const FString& Parameters)
{
    using RS::Thermal::TypesWithMisleadingDetail;
    // Each entry as an old file reads: the preset's stamp, and the field it never saved at the struct's default.
    auto Type = [](const TCHAR* Name, const EThermalMaterialPreset Preset, const float Detail)
    {
        FMaterialTypeEntry E;
        E.TypeName = FName(Name);
        E.ThermalPreset = Preset;
        E.Thermal = GetThermalPresetProperties(Preset);
        E.Thermal.AbsorptionDetail = Detail;
        return E;
    };
    UMaterialThermalLibrary* Library = NewObject<UMaterialThermalLibrary>();
    Library->Types = { Type(TEXT("Pane"), EThermalMaterialPreset::Glass, 1.0f), Type(TEXT("Road"), EThermalMaterialPreset::Asphalt, 1.0f),
                       Type(TEXT("Leaf"), EThermalMaterialPreset::Vegetation, 0.5f), Type(TEXT("Pond"), EThermalMaterialPreset::Water, 0.0f),
                       Type(TEXT("Mine"), EThermalMaterialPreset::Custom, 1.0f), Type(TEXT("Hand"), EThermalMaterialPreset::Skin, 1.0f) };
    TestEqual(TEXT("a library's"), FString::Join(TypesWithMisleadingDetail(Library->Types), TEXT(" ")), FString(TEXT("Pane Leaf Hand")));

    FSemanticClassEntry Tree(9, TEXT("Tree"), FColor::Green), Wall(4, TEXT("Wall"), FColor::White);
    Tree.ApplyThermalPreset(EThermalMaterialPreset::Vegetation);
    Wall.ApplyThermalPreset(EThermalMaterialPreset::Brick);
    TArray<FSemanticClassEntry> Classes = { Tree, Wall };
    TestEqual(TEXT("a palette's, freshly stamped"), TypesWithMisleadingDetail(Classes).Num(), 0);
    Classes[0].Thermal.AbsorptionDetail = 1.0f;
    TestEqual(TEXT("and as an old file reads"), FString::Join(TypesWithMisleadingDetail(Classes), TEXT(" ")), FString(TEXT("Tree")));

    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.AbsorptionDetailStrength = 0.0f;
    Sensor->Config.MaterialLibrary = Library;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    const FString Said = TEXT("misleading:") + Library->GetOutermost()->GetName();
    AddExpectedMessagePlain(TEXT("--set Pane.AbsorptionDetail=0 --set Leaf.AbsorptionDetail=0 --set Hand.AbsorptionDetail=0"),
                            ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("at strength 0 nothing is said"), Sensor->BranchReported.Contains(Said));
    Sensor->Config.AbsorptionDetailStrength = 1.0f;
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("above 0 the table is named, once"), Sensor->BranchReported.Contains(Said));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailTableTexelTest,
    "RealisticSensors.Thermal.AbsorptionDetail.TableTexel",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailTableTexelTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Branch;
    auto LineWith = [](const TCHAR* SetName)
    {
        return PackSurfaceLine([SetName](FName Name) { return Name == FName(SetName) ? 1.0f : 0.0f; });
    };
    auto Same = [](const FLine& A, const FLine& B) { return FMemory::Memcmp(A.V, B.V, sizeof(A.V)) == 0; };
    const FLine Plain = LineWith(TEXT("Emissivity"));
    TestEqual(TEXT("the texel the shader reads (V7)"), AbsorptionDetailTexel, 7);

    FLine On = Plain;
    PackAbsorptionDetail(On, 12.5f, 0.8f, 0.25f);
    TestEqual(TEXT("slope t7.x"), On.V[28], 12.5f);
    TestEqual(TEXT("strength t7.y"), On.V[29], 0.8f);
    TestEqual(TEXT("limit t7.z"), On.V[30], 0.25f);
    TestEqual(TEXT("t7.w"), On.V[31], 0.0f);
    for (float& F : TArrayView<float>(&On.V[28], 4)) { F = 0.0f; }
    TestTrue(TEXT("no other float of the line moves"), Same(On, Plain));

    FLine Off = Plain;
    PackAbsorptionDetail(Off, 12.5f, 0.0f, 0.25f);
    PackAbsorptionDetail(Off, 12.5f, 0.8f, 0.0f);
    PackAbsorptionDetail(Off, NAN, 0.8f, 0.25f);
    TestTrue(TEXT("strength 0, limit 0 or a slope that is not finite: the line as it was, byte for byte"), Same(Off, Plain));
    for (const TCHAR* Given : { TEXT("IsFixed"), TEXT("bUseThermalTexture") })
    {
        FLine Line = LineWith(Given);
        PackAbsorptionDetail(Line, 12.5f, 0.8f, 0.25f);
        TestTrue(FString::Printf(TEXT("%s: its temperature is given, no detail"), Given), Same(Line, LineWith(Given)));
    }
    return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailOwnColourWireTest,
    "RealisticSensors.Thermal.AbsorptionDetail.OwnColourWire",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailOwnColourWireTest::RunTest(const FString& Parameters)
{
    using namespace RsAbsorptionDetailTest;
    using RealisticSensorsTests::MakeSwitchedMaterial;
    // A material as an earlier version of the scene tool left it: both calls, the switch taking the material's colour,
    // the thermal side not.
    UMaterial* Mat = MakeSwitchedMaterial(TEXT("RsDetailTestOwnColour"));
    UMaterialExpressionConstant3Vector* Red = NewObject<UMaterialExpressionConstant3Vector>(Mat);
    Red->Constant = FLinearColor(0.5f, 0.1f, 0.1f);
    Mat->GetExpressionCollection().AddExpression(Red);
    UMaterialExpressionMaterialFunctionCall* Side = NewObject<UMaterialExpressionMaterialFunctionCall>(Mat);
    Mat->GetExpressionCollection().AddExpression(Side);
    Side->SetMaterialFunction(LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalSide.MF_ThermalSide")));
    bool bWired = true;
    AddInfo(URsThermalBranchPinLibrary::WireOwnColourToSide(Mat, bWired));
    TestFalse(TEXT("nothing to wire while the switch takes no colour"), bWired);
    for (UMaterialExpression* E : Mat->GetExpressions())
    {
        if (!RS::Thermal::Branch::IsSwitchCall(E)) { continue; }
        UMaterialExpressionMaterialFunctionCall* Switch = CastChecked<UMaterialExpressionMaterialFunctionCall>(E);
        for (int32 i = 0; i < Switch->FunctionInputs.Num(); ++i)
        {
            if (Switch->GetInputNameWithType(i, false) == FName(TEXT("OwnBaseColor"))) { Switch->GetInput(i)->Connect(0, Red); }
        }
    }

    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    AActor* Owner = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Owner);
    Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Mesh->SetMaterial(0, Mat);
    Owner->AddInstanceComponent(Mesh);
    Mesh->RegisterComponent();

    auto Config = [Sensor]()
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase*>(Sensor)->PopulateConfigMetadata(Builder);
        return Builder.ToJSON();
    };
    // Said once per material: the key the report keeps, and one Warning through every resolve below.
    const FString Said = TEXT("owncolour:") + Mat->GetPathName();
    auto IsLeftOut = [Sensor, Mesh]()
    {
        return Sensor->BranchLeftOut.ContainsByPredicate(
            [Mesh](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == Mesh; });
    };
    AddExpectedMessagePlain(TEXT("and 1 material(s) were prepared before their thermal side took their own colour"),
                            ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestEqual(TEXT("on by default"), Sensor->Config.AbsorptionDetailStrength, 1.0f);
    TestTrue(TEXT("sensor_config.json says the strength and the limit"),
             Config().Contains(TEXT("\"absorption_detail_strength\": 1")) && Config().Contains(TEXT("\"absorption_detail_limit\": 0.25")));
    Sensor->Config.AbsorptionDetailStrength = 0.0f;
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("at strength 0 the walk says nothing"), Sensor->BranchReported.Contains(Said));
    TestFalse(TEXT("precondition: the mesh is drawn"), IsLeftOut());
    TestTrue(TEXT("and sensor_config.json says that it is off"), Config().Contains(TEXT("\"absorption_detail_strength\": 0,")));
    Sensor->Config.AbsorptionDetailStrength = 1.0f;
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("above 0 it counts the material"), Sensor->BranchReported.Contains(Said));
    TestFalse(TEXT("which is drawn all the same"), IsLeftOut());

    TestEqual(TEXT("the wire is made"), URsThermalBranchPinLibrary::WireOwnColourToSide(Mat, bWired), FString());
    TestTrue(TEXT("now"), bWired);
    TestTrue(TEXT("and found"), RS::Thermal::Branch::SideTakesOwnColour(*Mat));
    int32 ToSide = 0;
    for (int32 i = 0; FExpressionInput* In = Side->GetInput(i); ++i) { ToSide += In->Expression == Red ? 1 : 0; }
    TestEqual(TEXT("from the switch's own source, into one input"), ToSide, 1);
    TestEqual(TEXT("a second call finds nothing to do"), URsThermalBranchPinLibrary::WireOwnColourToSide(Mat, bWired), FString());
    TestFalse(TEXT("and changes nothing"), bWired);
    return true;
}
#endif

#if WITH_EDITOR
namespace RsAbsorptionDetailTest
{
    /** Wire an expression into the switch's OwnBaseColor: the material's own colour. */
    void WireOwnColour(UMaterial& Mat, UMaterialExpression* Colour)
    {
        for (UMaterialExpression* E : Mat.GetExpressions())
        {
            if (!RS::Thermal::Branch::IsSwitchCall(E)) { continue; }
            UMaterialExpressionMaterialFunctionCall* Switch = CastChecked<UMaterialExpressionMaterialFunctionCall>(E);
            for (int32 i = 0; i < Switch->FunctionInputs.Num(); ++i)
            {
                if (Switch->GetInputNameWithType(i, false) == FName(TEXT("OwnBaseColor"))) { Switch->GetInput(i)->Connect(0, Colour); }
            }
        }
    }

    /** A material whose own colour is Colour, compiled, so that it can be measured: every other input of the switch is 0, its
     *  flag too (no thermal view). */
    void CompileWithColour(UMaterial& Mat, UMaterialExpression* Colour)
    {
        WireOwnColour(Mat, Colour);
        UMaterialExpressionConstant* const Zero = NewObject<UMaterialExpressionConstant>(&Mat);
        Mat.GetExpressionCollection().AddExpression(Zero);
        for (UMaterialExpression* E : Mat.GetExpressions())
        {
            if (!RS::Thermal::Branch::IsSwitchCall(E)) { continue; }
            for (int32 i = 0; FExpressionInput* In = E->GetInput(i); ++i) { if (!In->Expression) { In->Connect(0, Zero); } }
        }
        Mat.UpdateCachedExpressionData();
        Mat.CacheShaders(EMaterialShaderPrecompileMode::None);
    }

    /** A black square that lies flat and a white one that stands, both 1 m wide, one slot. */
    UStaticMesh* MakeTwoSquares()
    {
        UStaticMesh* const Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
        Mesh->GetStaticMaterials().Add(FStaticMaterial(nullptr, TEXT("Slot"), TEXT("Slot")));
        Mesh->SetNumSourceModels(1);
        Mesh->GetSourceModel(0).BuildSettings.bRecomputeNormals = false;
        Mesh->GetSourceModel(0).BuildSettings.bRecomputeTangents = false;
        UStaticMeshDescription* const Desc = UStaticMesh::CreateStaticMeshDescription(Mesh);
        const FPolygonGroupID Group = Desc->CreatePolygonGroup();
        Desc->SetPolygonGroupMaterialSlotName(Group, TEXT("Slot"));
        FStaticMeshAttributes Attributes(Desc->GetMeshDescription());
        for (const bool bWhite : { false, true })
        {
            TArray<FVertexInstanceID> Corners;
            for (const FVector2f At : { FVector2f(0, 0), FVector2f(0, 100), FVector2f(100, 100), FVector2f(100, 0) })
            {
                const FVertexID Vertex = Desc->CreateVertex();
                Attributes.GetVertexPositions()[Vertex] = bWhite ? FVector3f(0, At.X, At.Y) : FVector3f(At.X, At.Y, 0);
                const FVertexInstanceID Corner = Corners.Add_GetRef(Desc->CreateVertexInstance(Vertex));
                Attributes.GetVertexInstanceNormals()[Corner] = bWhite ? FVector3f::XAxisVector : FVector3f::ZAxisVector;
                Attributes.GetVertexInstanceTangents()[Corner] = FVector3f::YAxisVector;
                Attributes.GetVertexInstanceBinormalSigns()[Corner] = 1.0f;
                Attributes.GetVertexInstanceColors()[Corner] = bWhite ? FVector4f(1, 1, 1, 1) : FVector4f(0, 0, 0, 1);
            }
            TArray<FEdgeID> Edges;
            Desc->CreatePolygon(Group, Corners, Edges);
        }
        Mesh->BuildFromStaticMeshDescriptions({ Desc }, /*bBuildSimpleCollision*/ false, /*bFastBuild*/ false);
        return Mesh;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailMeanOnAMeshTest,
    "RealisticSensors.Thermal.AbsorptionDetail.MeanOnAMesh",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailMeanOnAMeshTest::RunTest(const FString& Parameters)
{
    if (!FApp::CanEverRender())
    {
        AddInfo(TEXT("nothing is drawn here (-nullrhi): run it on a real GPU"));
        return true;
    }
    UMaterial* const Mat = RealisticSensorsTests::MakeSwitchedMaterial(TEXT("RsDetailTestOnAMesh"));
    UMaterialExpressionVertexColor* const Colour = NewObject<UMaterialExpressionVertexColor>(Mat);
    Mat->GetExpressionCollection().AddExpression(Colour);
    RsAbsorptionDetailTest::CompileWithColour(*Mat, Colour);

    UStaticMeshComponent* const Mesh = NewObject<UStaticMeshComponent>(GetTransientPackage());
    Mesh->SetStaticMesh(RsAbsorptionDetailTest::MakeTwoSquares());
    for (const auto& [Tall, Want] : { TPair<double, float>{ 1.0, 0.5f }, TPair<double, float>{ 3.0, 0.75f } })
    {
        Mesh->SetWorldScale3D(FVector(1.0, 1.0, Tall));   // the white square stands, so it alone grows
        float Mean = 0.0f;
        FString Assumed, Why;
        const ERsColourMeasure Answer = URsThermalBranchPinLibrary::MeanOwnColour(Mat, { Mesh }, { 0 }, Mean, Assumed, Why);
        TestTrue(FString::Printf(TEXT("measured (%s)"), *Why), Answer == ERsColourMeasure::Measured);
        TestEqual(FString::Printf(TEXT("%.0f m tall: the white one's share of the area"), Tall), Mean, Want, 0.005f);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailRandomNumberMovesTest,
    "RealisticSensors.Thermal.AbsorptionDetail.RandomNumberMoves",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailRandomNumberMovesTest::RunTest(const FString& Parameters)
{
    if (!FApp::CanEverRender())
    {
        AddInfo(TEXT("nothing is drawn here (-nullrhi): run it on a real GPU"));
        return true;
    }
    UMaterial* const Mat = RealisticSensorsTests::MakeSwitchedMaterial(TEXT("RsDetailTestRandom"));
    UMaterialExpressionPerInstanceRandom* const Number = NewObject<UMaterialExpressionPerInstanceRandom>(Mat);
    UMaterialExpressionMultiply* const Squared = NewObject<UMaterialExpressionMultiply>(Mat);
    Mat->GetExpressionCollection().AddExpression(Number);
    Mat->GetExpressionCollection().AddExpression(Squared);
    Squared->A.Connect(0, Number);
    Squared->B.Connect(0, Number);
    RsAbsorptionDetailTest::CompileWithColour(*Mat, Squared);

    UInstancedStaticMeshComponent* const Many = NewObject<UInstancedStaticMeshComponent>(GetTransientPackage());
    Many->SetStaticMesh(RsAbsorptionDetailTest::MakeTwoSquares());
    Many->AddInstance(FTransform::Identity);
    Many->AddInstance(FTransform(FVector(300, 0, 0)));
    float Mean = 0.0f;
    FString Assumed, Why;
    const ERsColourMeasure Answer = URsThermalBranchPinLibrary::MeanOwnColour(Mat, { Many }, { 0 }, Mean, Assumed, Why);
    TestTrue(FString::Printf(TEXT("measured: that the number moves the mean is no reason to refuse it (%s)"), *Why), Answer == ERsColourMeasure::Measured);
    int32 Colon = INDEX_NONE;
    const float Moved = Assumed.FindLastChar(TEXT(':'), Colon) ? FCString::Atof(*Assumed.Mid(Colon + 1)) : -1.0f;
    TestEqual(FString::Printf(TEXT("the mean moved, from 0.125 squared to 0.875 squared (%s)"), *Assumed), Moved, 0.75f, 0.01f);
    TestEqual(TEXT("the average over the numbers"), Mean, (0.125f * 0.125f + 0.375f * 0.375f + 0.625f * 0.625f + 0.875f * 0.875f) / 4.0f, 0.005f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailMeanOfTheVisibleTest,
    "RealisticSensors.Thermal.AbsorptionDetail.MeanOfTheVisible",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailMeanOfTheVisibleTest::RunTest(const FString& Parameters)
{
    using RS::Thermal::Branch::MeanVisibleLuminance;
    const FColor Black(0, 0, 0), White(255, 255, 255), Mid(128, 128, 128), Third(85, 85, 85);
    TestEqual(TEXT("no cut-out: every texel"), MeanVisibleLuminance({ White, Black, Black, Black }, false, {}, 0.3333f), 0.25f, 1.0e-4f);
    TestEqual(TEXT("the cut-away texels do not count"),
        MeanVisibleLuminance({ White, Black, Black, Black }, false, { White, White, Black, Black }, 0.3333f), 0.5f, 1.0e-4f);
    TestEqual(TEXT("at the material's own clip value"),
        MeanVisibleLuminance({ White, Black }, false, { Mid, Third }, 0.3333f), 0.5f, 1.0e-4f);
    TestEqual(TEXT("whatever it is"), MeanVisibleLuminance({ White, Black }, false, { Mid, Third }, 0.5f), 1.0f, 1.0e-4f);
    TestEqual(TEXT("nothing left"), MeanVisibleLuminance({ White, White }, false, { Black, Black }, 0.3333f), -1.0f);
    TestEqual(TEXT("a linear picture"), MeanVisibleLuminance({ Mid }, true, {}, 0.0f), 128.0f / 255.0f, 1.0e-3f);
    TestEqual(TEXT("an sRGB one"), MeanVisibleLuminance({ Mid }, false, {}, 0.0f), 0.2159f, 1.0e-3f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailColourThatDependsTest,
    "RealisticSensors.Thermal.AbsorptionDetail.ColourThatDepends",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailColourThatDependsTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Colour;
    // Each case: a switched material whose colour (or cut-out) is one expression, given by its class.
    int32 Made = 0;
    auto Add = [](UMaterial* Mat, const TCHAR* ClassName) -> UMaterialExpression*
    {
        UClass* const Class = FindObject<UClass>(nullptr, *FString::Printf(TEXT("/Script/Engine.MaterialExpression%s"), ClassName));
        UMaterialExpression* const E = Class ? NewObject<UMaterialExpression>(Mat, Class) : nullptr;
        if (E) { Mat->GetExpressionCollection().AddExpression(E); }
        return E;
    };
    auto Wire = [](UMaterial* Mat, UMaterialExpression* Colour) { RsAbsorptionDetailTest::WireOwnColour(*Mat, Colour); };
    auto New = [&Made](const EBlendMode Blend = BLEND_Opaque)
    {
        return RealisticSensorsTests::MakeSwitchedMaterial(*FString::Printf(TEXT("RsDetailTestDepends%d"), Made++), Blend);
    };
    auto Reads = [](const UMaterialInterface* Mat, const EColourRead Kind) { return ReadsOf(*Mat).Has(Kind); };
    auto ReadsNothing = [](const UMaterialInterface* Mat) { return ReadsOf(*Mat).Kinds.Num() == 0; };

    for (const auto& [Name, Kind] : { TPair<const TCHAR*, EColourRead>
        { TEXT("VertexTangentWS"), EColourRead::Point }, { TEXT("VertexNormalWS"), EColourRead::Point }, { TEXT("WorldPosition"), EColourRead::Point },
        { TEXT("ObjectLocalBounds"), EColourRead::Object }, { TEXT("ObjectOrientation"), EColourRead::Object },
        { TEXT("Fresnel"), EColourRead::Assumed }, { TEXT("PerInstanceRandom"), EColourRead::Assumed }, { TEXT("PixelDepth"), EColourRead::Assumed },
        { TEXT("ScreenPosition"), EColourRead::Screen },
        { TEXT("RuntimeVirtualTextureSample"), EColourRead::Refused }, { TEXT("RuntimeVirtualTextureSampleParameter"), EColourRead::Refused },
        { TEXT("SceneTexture"), EColourRead::Refused }, { TEXT("MeshPaintTextureObject"), EColourRead::Refused },
        { TEXT("MeshPaintTextureCoordinateIndex"), EColourRead::Refused }, { TEXT("LocalPosition"), EColourRead::Object },
        { TEXT("DBufferTexture"), EColourRead::Point } })
    {
        UMaterial* Mat = New();
        UMaterialExpression* E = Add(Mat, Name);
        if (!TestNotNull(FString::Printf(TEXT("precondition: the engine has %s"), Name), E)) { continue; }
        Wire(Mat, E);
        const FColourReads Got = ReadsOf(*Mat);
        TestTrue(FString::Printf(TEXT("%s: of its kind, and nothing else"), Name), Got.Kinds.Num() == 1 && Got.Names(Kind) == Name);
    }
    // The place in the world is a point's own in a pixel shader only: the baking has another in its vertex shader. A made
    // point has a slope, so a derivative of the place is its own as well.
    for (const TCHAR* Through : { TEXT("VertexInterpolator"), TEXT("DDX") })
    {
        const bool bRefused = FCString::Strcmp(Through, TEXT("DDX")) != 0;
        UMaterial* Mat = New();
        UMaterialExpression* E = Add(Mat, Through);
        E->GetInput(0)->Connect(0, Add(Mat, TEXT("WorldPosition")));
        Wire(Mat, E);
        TestEqual(FString::Printf(TEXT("the world position through %s: refused"), Through), Reads(Mat, EColourRead::Refused), bRefused);
        E->GetInput(0)->Connect(0, Add(Mat, TEXT("VertexNormalWS")));
        TestTrue(FString::Printf(TEXT("the normal through %s: not"), Through), Reads(Mat, EColourRead::Point) && !Reads(Mat, EColourRead::Refused));
    }

    // A parameter reads nothing; the same one taken from each object's own data does.
    {
        UMaterial* Mat = New();
        UMaterialExpressionVectorParameter* Tint = CastChecked<UMaterialExpressionVectorParameter>(Add(Mat, TEXT("VectorParameter")));
        Wire(Mat, Tint);
        TestTrue(TEXT("a colour parameter"), ReadsNothing(Mat));
        Tint->bUseCustomPrimitiveData = true;
        TestTrue(TEXT("of custom primitive data"), Reads(Mat, EColourRead::Object));
        Mat = New();
        UMaterialExpressionScalarParameter* Shade = CastChecked<UMaterialExpressionScalarParameter>(Add(Mat, TEXT("ScalarParameter")));
        Shade->bUseCustomPrimitiveData = true;
        Wire(Mat, Shade);
        TestTrue(TEXT("a scalar of custom primitive data"), Reads(Mat, EColourRead::Object));
    }
    // Vertex colour is said by itself: a flat square has it as white.
    {
        UMaterial* Mat = New();
        UMaterialExpressionVertexColor* Vertex = CastChecked<UMaterialExpressionVertexColor>(Add(Mat, TEXT("VertexColor")));
        Wire(Mat, Vertex);
        TestTrue(TEXT("vertex colour"), ReadsNothing(Mat) && ReadsOf(*Mat).bVertexColour);
        Wire(Mat, Add(Mat, TEXT("Constant3Vector")));
        TestFalse(TEXT("only where it is part of the colour"), ReadsOf(*Mat).bVertexColour);
    }
    // A cut-out counts of a masked material only.
    for (const EBlendMode Blend : { BLEND_Masked, BLEND_Opaque })
    {
        UMaterial* Mat = New(Blend);
        Wire(Mat, Add(Mat, TEXT("Constant3Vector")));
        Mat->GetEditorOnlyData()->OpacityMask.Connect(0, Add(Mat, TEXT("PixelDepth")));
        TestTrue(TEXT("a cut-out by depth counts where it cuts"), Reads(Mat, EColourRead::Assumed) == (Blend == BLEND_Masked));
        Mat->GetEditorOnlyData()->OpacityMask.Connect(0, Add(Mat, TEXT("SceneTexture")));
        TestTrue(TEXT("and is named as the cut-out"), ReadsOf(*Mat).bOfCutOut == (Blend == BLEND_Masked));
    }
    // The side of a static switch that is drawn, of the material asked about.
    {
        UMaterial* Mat = New();
        UMaterialExpressionStaticSwitchParameter* Switch =
            CastChecked<UMaterialExpressionStaticSwitchParameter>(Add(Mat, TEXT("StaticSwitchParameter")));
        Switch->ParameterName = TEXT("ByPlace");
        Switch->A.Connect(0, Add(Mat, TEXT("WorldPosition")));
        Switch->B.Connect(0, Add(Mat, TEXT("Constant3Vector")));
        Wire(Mat, Switch);
        Mat->UpdateCachedExpressionData();
        TestTrue(TEXT("a switch that is off: its other side does not count"), ReadsNothing(Mat));
        Switch->DefaultValue = true;
        Mat->UpdateCachedExpressionData();
        TestTrue(TEXT("on: it does"), Reads(Mat, EColourRead::Point));
    }
    // The same of a switch with a fixed tick.
    {
        UMaterial* Mat = New();
        UMaterialExpressionStaticSwitch* Switch = CastChecked<UMaterialExpressionStaticSwitch>(Add(Mat, TEXT("StaticSwitch")));
        Switch->A.Connect(0, Add(Mat, TEXT("WorldPosition")));
        Switch->B.Connect(0, Add(Mat, TEXT("Constant3Vector")));
        Wire(Mat, Switch);
        Switch->DefaultValue = false;
        TestTrue(TEXT("a fixed switch that is off"), ReadsNothing(Mat));
        Switch->DefaultValue = true;
        TestTrue(TEXT("on"), Reads(Mat, EColourRead::Point));
    }
    // Of material attributes the colour's own, not what lies beside it.
    {
        UMaterial* Mat = New();
        UMaterialExpressionSetMaterialAttributes* Set = CastChecked<UMaterialExpressionSetMaterialAttributes>(Add(Mat, TEXT("SetMaterialAttributes")));
        UMaterialExpression* Get = Add(Mat, TEXT("GetMaterialAttributes"));
        CastChecked<UMaterialExpressionGetMaterialAttributes>(Get)->MaterialAttributes.Connect(0, Set);
        const int32 Output = CastChecked<UMaterialExpressionGetMaterialAttributes>(Get)->CreateOrGetOutputAttribute(MP_BaseColor);
        UMaterialExpression* Pass = Add(Mat, TEXT("Reroute"));
        Pass->GetInput(0)->Connect(Output, Get);
        Wire(Mat, Pass);
        Set->ConnectInputAttribute(MP_BaseColor, Add(Mat, TEXT("Constant3Vector")));
        Set->ConnectInputAttribute(MP_Normal, Add(Mat, TEXT("WorldPosition")));
        TestTrue(TEXT("a normal by the place beside a plain colour"), ReadsNothing(Mat));
        Set->ConnectInputAttribute(MP_BaseColor, Add(Mat, TEXT("WorldPosition")));
        TestTrue(TEXT("a colour by the place"), Reads(Mat, EColourRead::Point));
    }
    // Of a called function, what feeds the output in use, and the inputs that reads.
    {
        UMaterialFunction* Fn = NewObject<UMaterialFunction>(GetTransientPackage());
        auto Inner = [Fn]<typename T>(T* E) { Fn->GetExpressionCollection().AddExpression(E); return E; };
        UMaterialExpressionFunctionInput* In[2];
        UMaterialExpressionFunctionOutput* Out[2];
        for (int32 i = 0; i < 2; ++i)
        {
            In[i] = Inner(NewObject<UMaterialExpressionFunctionInput>(Fn));
            In[i]->InputName = FName(TEXT("In"), i + 1);
            In[i]->Id = FGuid::NewGuid();
            In[i]->SortPriority = i;
            Out[i] = Inner(NewObject<UMaterialExpressionFunctionOutput>(Fn));
            Out[i]->OutputName = FName(TEXT("Out"), i + 1);
            Out[i]->Id = FGuid::NewGuid();
            Out[i]->SortPriority = i;
            Out[i]->A.Connect(0, In[i]);
        }
        UMaterial* Mat = New();
        UMaterialExpressionMaterialFunctionCall* Call =
            CastChecked<UMaterialExpressionMaterialFunctionCall>(Add(Mat, TEXT("MaterialFunctionCall")));
        Call->SetMaterialFunction(Fn);
        if (!TestEqual(TEXT("precondition: a call of two inputs"), Call->FunctionInputs.Num(), 2)) { return false; }
        UMaterialExpression* Plain = Add(Mat, TEXT("Constant3Vector"));
        UMaterialExpression* Place = Add(Mat, TEXT("WorldPosition"));
        Wire(Mat, Call);   // its first output
        Call->GetInput(0)->Connect(0, Plain);
        Call->GetInput(1)->Connect(0, Place);
        TestTrue(TEXT("an input the output in use does not read"), ReadsNothing(Mat));
        Call->GetInput(0)->Connect(0, Place);
        Call->GetInput(1)->Connect(0, Plain);
        TestTrue(TEXT("the input it reads"), Reads(Mat, EColourRead::Point));
    }
    // A material layer's own graph.
    {
        UMaterialFunctionMaterialLayer* Layer = NewObject<UMaterialFunctionMaterialLayer>(GetTransientPackage());
        UMaterialExpressionFunctionOutput* Out = NewObject<UMaterialExpressionFunctionOutput>(Layer);
        UMaterialExpression* Position = NewObject<UMaterialExpressionWorldPosition>(Layer);
        Layer->GetExpressionCollection().AddExpression(Out);
        Layer->GetExpressionCollection().AddExpression(Position);
        UMaterial* Mat = New();
        UMaterialExpressionMaterialAttributeLayers* Stack =
            CastChecked<UMaterialExpressionMaterialAttributeLayers>(Add(Mat, TEXT("MaterialAttributeLayers")));
        Stack->DefaultLayers.Layers = { Layer };
        Wire(Mat, Stack);
        TestTrue(TEXT("a layer that reads nothing of the surface"), ReadsNothing(Mat));
        Out->A.Connect(0, Position);
        TestTrue(TEXT("a layer that reads the world position"), Reads(Mat, EColourRead::Point));
    }
    // Without a surface to draw it on, a colour that reads one has no mean; one that reads none is asked of the engine, which
    // answers Failed here: under -nullrhi the editor draws nothing, and on a GPU none of these materials was ever compiled.
    auto Ask = [this](UMaterialInterface* Mat)
    {
        float Mean = 0.0f;
        FString Assumed, Why;
        const ERsColourMeasure Answer = URsThermalBranchPinLibrary::MeanOwnColour(Mat, {}, {}, Mean, Assumed, Why);
        TestEqual(TEXT("no mean unless measured"), Mean, -1.0f);
        TestFalse(TEXT("and why"), Why.IsEmpty());
        return Answer;
    };
    UMaterial* Mat = New();
    Wire(Mat, Add(Mat, TEXT("Constant3Vector")));
    TestTrue(TEXT("a colour of its own: the asking failed, not the material"), Ask(Mat) == ERsColourMeasure::Failed);
    Wire(Mat, Add(Mat, TEXT("VertexNormalWS")));
    TestTrue(TEXT("by its normal, on nothing: not measurable"), Ask(Mat) == ERsColourMeasure::NotMeasurable);
    TestTrue(TEXT("no material: the asking failed"), Ask(nullptr) == ERsColourMeasure::Failed);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailSpreadByAreaTest,
    "RealisticSensors.Thermal.AbsorptionDetail.SpreadByArea",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailSpreadByAreaTest::RunTest(const FString& Parameters)
{
    using RS::Thermal::Colour::SpreadByArea;
    const TArray<double> Areas = { 1.0, 0.0, 6.0, -2.0, 3.0 };
    TArray<int32> First;
    for (const int32 Seed : { 1, 2, 3 })
    {
        FRandomStream Random(Seed), Again(Seed);
        const TArray<int32> Got = SpreadByArea(Areas, 1000, Random);
        int32 Count[5] = {};
        for (const int32 Piece : Got) { ++Count[Piece]; }
        TestEqual(TEXT("as many as asked"), Got.Num(), 1000);
        TestTrue(TEXT("each its share, to a point"), FMath::Abs(Count[0] - 100) <= 1 && FMath::Abs(Count[2] - 600) <= 1 && FMath::Abs(Count[4] - 300) <= 1);
        TestTrue(TEXT("none without an area"), Count[1] == 0 && Count[3] == 0);
        TestTrue(TEXT("the same again"), Got == SpreadByArea(Areas, 1000, Again));
    }
    // Fewer points than pieces: a piece gets one as often as its area says.
    int32 Taken = 0;
    FRandomStream Random(7);
    for (int32 i = 0; i < 1000; ++i) { Taken += SpreadByArea({ 1.0, 9.0 }, 1, Random)[0] == 0 ? 1 : 0; }
    TestTrue(FString::Printf(TEXT("a tenth of the area: chosen about a tenth of the time (%d of 1000)"), Taken), Taken > 70 && Taken < 130);
    TestEqual(TEXT("nothing to spread over"), SpreadByArea({ 0.0 }, 10, Random).Num(), 0);
    return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalAbsorptionDetailInlineMultiplierTest,
    "RealisticSensors.Thermal.AbsorptionDetail.InlineMultiplier",
    RsAbsorptionDetailTest::TestFlags)
bool FRSThermalAbsorptionDetailInlineMultiplierTest::RunTest(const FString& Parameters)
{
    using namespace RsAbsorptionDetailTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    URsSunDriverComponent* Sun = BuildDay(Fx.World, *Subsys);
    Subsys->SetTimeOfDayHours(13.0f);
    Sun->ApplyHour(13.0f);
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.AbsorptionDetailStrength = 1.0f;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!TestNotNull(TEXT("precondition: the pass material"), Sensor->Config.ThermalPassMaterial.Get())) { return false; }

    // The one without detail first: the level keeps the first material registered under its key.
    FMaterialThermal None = Surface(0.6f, 0.0f), Whole = None;
    None.AbsorptionDetail = 0.0f;
    Whole.AbsorptionDetail = 1.0f;
    TestEqual(TEXT("precondition: one level serves both"), None.LevelHash(), Whole.LevelHash());
    UMaterialInstanceDynamic* const NoneSet = Sensor->GetOrCreateInlineMID(None);
    UMaterialInstanceDynamic* const WholeSet = Sensor->GetOrCreateInlineMID(Whole);
    if (!TestTrue(TEXT("both sets are made"), NoneSet && WholeSet)) { return false; }
    TestTrue(TEXT("two multipliers are two value sets"), NoneSet != WholeSet);
    TestTrue(TEXT("the same values again are the same set"), Sensor->GetOrCreateInlineMID(Whole) == WholeSet);

    auto Read = [](UMaterialInstanceDynamic* Set, const TCHAR* Name) { return Set->K2_GetScalarParameterValue(FName(Name)); };
    auto Compare = [&](const TCHAR* When)
    {
        TestEqual(FString::Printf(TEXT("%s: the first set has its own multiplier"), When), Read(NoneSet, TEXT("AbsorptionDetail")), 0.0f);
        TestEqual(FString::Printf(TEXT("%s: and the second its own"), When), Read(WholeSet, TEXT("AbsorptionDetail")), 1.0f);
        TestTrue(FString::Printf(TEXT("%s: one slope, the level's"), When), Read(WholeSet, TEXT("AbsorptionSlope_C")) > 5.0f
            && Read(WholeSet, TEXT("AbsorptionSlope_C")) == Read(NoneSet, TEXT("AbsorptionSlope_C")));
        TestEqual(FString::Printf(TEXT("%s: one temperature"), When), Read(NoneSet, TEXT("BaseT_C")), Read(WholeSet, TEXT("BaseT_C")));
    };
    Compare(TEXT("made"));
    Sensor->PushPerActorEnvironmentToMIDs();
    Compare(TEXT("pushed"));

    // An actor with a slot of each: one member level of its own, and again two sets.
    AActor* Owner = Fx.World->SpawnActor<AActor>();
    auto Member = [&](const FMaterialThermal& Mat, UMaterialInstanceDynamic* Pooled)
    {
        FThermalPooledSlot Slot;
        Slot.Key = RS::Thermal::MakeInlineKey(Mat.LevelHash());
        Slot.Mat = Mat;
        Slot.bPooled = true;
        return Sensor->EnsureMemberMID(Slot, Owner, Pooled, FVector::UpVector, false);
    };
    UMaterialInstanceDynamic* const NoneMember = Member(None, NoneSet);
    UMaterialInstanceDynamic* const WholeMember = Member(Whole, WholeSet);
    if (!TestTrue(TEXT("both member sets are made"), NoneMember && WholeMember && NoneMember != WholeMember)) { return false; }
    TestTrue(TEXT("and found again"), Member(None, NoneSet) == NoneMember && Member(Whole, WholeSet) == WholeMember);
    TestEqual(TEXT("as one member"), Sensor->MemberMIDs.Num(), 1);
    auto CompareMembers = [&](const TCHAR* When)
    {
        TestEqual(FString::Printf(TEXT("%s: the first member set has its own multiplier"), When), Read(NoneMember, TEXT("AbsorptionDetail")), 0.0f);
        TestEqual(FString::Printf(TEXT("%s: and the second its own"), When), Read(WholeMember, TEXT("AbsorptionDetail")), 1.0f);
        for (const TCHAR* Name : { TEXT("BaseT_C"), TEXT("AbsorptionSlope_C"), TEXT("PatternMean"), TEXT("SolarGain_C"), TEXT("SkyOpenness"), TEXT("Emissivity") })
        {
            TestEqual(FString::Printf(TEXT("%s: one %s"), When, Name), Read(WholeMember, Name), Read(NoneMember, Name));
        }
    };
    CompareMembers(TEXT("made"));
    Subsys->SetTimeOfDayHours(16.0f);
    Sun->ApplyHour(16.0f);
    const float GainBefore = Read(WholeMember, TEXT("SolarGain_C"));
    Sensor->PushPerActorEnvironmentToMIDs();
    CompareMembers(TEXT("pushed"));
    TestTrue(TEXT("the push reached the second member set"), Read(WholeMember, TEXT("SolarGain_C")) != GainBefore);

    // One level: a pin on it reaches both sets. And it is a temperature given for the whole surface: no detail.
    Subsys->PinLevel(RS::Thermal::MakeInlineKey(Whole.LevelHash()), 30.0f);
    Sensor->PushPerActorEnvironmentToMIDs();
    TestEqual(TEXT("pinned: the first set reads the pin"), Read(NoneSet, TEXT("BaseT_C")), 30.0f);
    TestEqual(TEXT("pinned: and the second"), Read(WholeSet, TEXT("BaseT_C")), 30.0f);
    TestEqual(TEXT("pinned: no slope"), Read(WholeSet, TEXT("AbsorptionSlope_C")), 0.0f);
    return true;
}

#endif  // WITH_DEV_AUTOMATION_TESTS
