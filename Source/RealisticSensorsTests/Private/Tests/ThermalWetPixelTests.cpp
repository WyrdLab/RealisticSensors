// ThermalWetPixelTests.cpp — rain on what the thermal camera sees: the value lines and the pixel (RS ADR-0066).
//
//   .Line — a wet surface takes five spare channels of its line and nothing else; a line that was never written, or a value that
//     is not finite, leaves it as it was.
//   .SurfaceOf — a line says of a wet level what its twin says, and works nothing out again.
//   .Pixel — ThermalSide.ush's arithmetic: temperature, emissivity and roughness between the dry surface and the wet one; a surface
//     that has dried and is still cooler; a dry line leaves every number as it was.
//   .Reaching — how much of the rain reaches a point: walls, roofs and what is under them, the soft edge, slopes, a thing that moves,
//     and past the map.
//   .ShaderNumbers — the positions and numbers the shader names again are the C++ ones.
//   .SensorLines — a sensor's lines in a world: dry without rain, wet with it, dry again with the switch off, for a level that is
//     gone and for one that holds no water; two sensors, one with the switch off.
//   .Marks — an object that moves in the rain carries the mark on its row, and loses it with the last sensor that needs it; the mark
//     of a sensor that remembers the sun stays when the one that draws rain leaves.
//   .KeepsTheRoom — a sensor that goes from remembering suns to drawing rain in one capture does not give the table's room back.
//   .ConfigNamesIt — sensor_config.json says whether rain wets the picture.
// The numbers were worked out in Python apart from this code. What the shader itself draws needs a GPU, and no test here has one.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.WetPixel; Quit"

#include "Misc/AutomationTest.h"
#include "../TestSwitchedMaterial.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"   // GetThermalPresetProperties
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/ThermalShadowHistory.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Engine/StaticMesh.h"
#include "Interfaces/IPluginManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/FileHelper.h"
#include "Thermal/ThermalBranchSettings.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Thermal/ThermalWetPixel.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace RsWetPixelTest
{
    using namespace RS::Thermal;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The floats of a line that are not those of another. */
    TArray<int32> Changed(const Branch::FLine& A, const Branch::FLine& B)
    {
        TArray<int32> Out;
        for (int32 k = 0; k < Branch::LineFloats; ++k) { if (A.V[k] != B.V[k]) { Out.Add(k); } }
        return Out;
    }

    /** A world where it rains 5 mm/h, or not, and nothing else happens. */
    UThermalClimateProfile* BuildRain(UThermalWorldSubsystem& Subsys, const float Rain_mm_per_h)
    {
        UThermalClimateProfile* const Profile = NewObject<UThermalClimateProfile>(Subsys.GetWorld());
        Profile->PrecipitationRate_mm_per_h = Rain_mm_per_h;
        Subsys.DefaultClimateProfile = Profile;
        return Profile;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelLineTest, "RealisticSensors.Thermal.WetPixel.Line", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelLineTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    // A line with everything beside the wet channels in use: 64 sources, 12 gains, an absorption detail.
    Branch::FLine Line = Branch::PackSurfaceLine([](FName) { return 0.0f; });
    TArray<FLinearColor> Pos, Vis;
    for (int32 i = 0; i < 64; ++i) { Pos.Add(FLinearColor(i, 1.0f, 2.0f, 300.0f)); Vis.Add(FLinearColor(0.5f, 0.0f, 0.0f, 0.0f)); }
    Branch::PackHeatSources(Line, Pos, Vis);
    Branch::PackAbsorptionDetail(Line, 25.0f, 1.0f, 0.3f);
    TArray<float> Gains;
    for (int32 i = 0; i < Branch::MaxSuns; ++i) { Gains.Add(1.0f + i); }
    Branch::PackSunMemory(Line, Gains, 2.0f, 3.0f);

    const Branch::FLine Dry = Line;
    Branch::PackWetSurface(Line, { 0.4f, -8.0f, 0.7f, 20.0f, 0.5f });
    TestTrue(TEXT("five channels: texel 5's third, texel 7's fourth, texel 76's second to fourth"), Changed(Dry, Line) == TArray<int32>({ 22, 31, 305, 306, 307 }));
    TestEqual(TEXT("the colour's own gain factor"), Line.V[22], 0.5f);
    TestEqual(TEXT("1 + the wet share"), Line.V[31], 1.4f);
    TestEqual(TEXT("the temperature less the dry one's"), Line.V[305], -8.0f);
    TestEqual(TEXT("the gain factor"), Line.V[306], 0.7f);
    TestEqual(TEXT("the absorption slope"), Line.V[307], 20.0f);

    for (int32 Bad = 0; Bad < 5; ++Bad)
    {
        Branch::FWetSurface Wet{ 0.4f, -8.0f, 0.7f, 20.0f, 0.5f };
        (Bad == 0 ? Wet.Share : Bad == 1 ? Wet.LessDry_C : Bad == 2 ? Wet.GainFactor : Bad == 3 ? Wet.AbsorptionSlope_C : Wet.ColourGainFactor) = std::numeric_limits<float>::quiet_NaN();
        Branch::FLine Kept = Dry;
        Branch::PackWetSurface(Kept, Wet);
        TestEqual(*FString::Printf(TEXT("value %d is not a number: the line stays dry"), Bad), Changed(Dry, Kept).Num(), 0);
    }
    Branch::FLine Never;
    Branch::PackWetSurface(Never, { 0.4f, -8.0f, 0.7f, 20.0f });
    TestEqual(TEXT("a line that was never written stays so"), Changed(Branch::FLine(), Never).Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelSurfaceOfTest, "RealisticSensors.Thermal.WetPixel.SurfaceOf", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelSurfaceOfTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    FThermalLevel Level;
    Level.T_C = 40.0f;
    Level.LastSolvedSolarDilution = 0.8f;
    Level.Mat.SolarAbsorptivity = 0.65f;   // porous and half wet: a factor or a slope darkened here once more would show
    Level.Mat.WaterHold_mm = 0.4f;
    FThermalWetTwin Twin;
    Twin.WetShare = 0.5f;
    Twin.T_C = 31.5f;
    Twin.Sun = { 0.7f, 0.5f };
    Twin.AbsorptionSlope_C = 20.0f;
    Level.WetTwin = Twin;

    const Branch::FWetSurface Surface = Wet::SurfaceOf(Level);
    TestEqual(TEXT("the share"), Surface.Share, 0.5f);
    TestEqual(TEXT("8.5 C cooler"), Surface.LessDry_C, -8.5f, 1.0e-5f);
    TestEqual(TEXT("its gain factor"), Surface.GainFactor, 0.7f);
    TestEqual(TEXT("the colour's"), Surface.ColourGainFactor, 0.5f);
    TestEqual(TEXT("its slope, already per unit of the dry absorptivity"), Surface.AbsorptionSlope_C, 20.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelPixelTest, "RealisticSensors.Thermal.WetPixel.Pixel", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelPixelTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    // A surface of 30 C with a sun pattern of 4 C (5 per unit of absorptivity), 1.5 C of heat sources and noise, a pixel that absorbs
    // 0.1 more than the mean at a dry slope of 25: 38.5 C. Wet: 8 C cooler, 0.7 of the sun, half of it for the colour, a slope of 20:
    // 28.55 C.
    Branch::FLine Line = Branch::PackSurfaceLine([](FName Name) { return Name == FName(TEXT("BaseT_C")) ? 30.0f : 0.0f; });
    const Wet::FPixel Dry{ 38.5f, 0.92f, 0.8f };
    const Wet::FPixelParts Parts{ 4.0f, 5.0f, 1.5f, 0.1f };

    const Wet::FPixel Same = Wet::WetPixel(Line, Dry, Parts, 1.0f);
    TestTrue(TEXT("a dry line: nothing changes"), Same.T_C == Dry.T_C && Same.Eps == Dry.Eps && Same.Roughness == Dry.Roughness);

    Branch::PackWetSurface(Line, { 0.6f, -8.0f, 0.7f, 20.0f, 0.5f });
    struct FRow { float Reached, T_C, Eps, Roughness, Unsaid; };
    const FRow Rows[] = { { 1.0f, 28.55f, 0.956f, 0.47f, 0.55f }, { 0.5f, 33.525f, 0.938f, 0.635f, 0.775f }, { 0.25f, 36.0125f, 0.929f, 0.7175f, 0.8875f } };
    for (const FRow& Row : Rows)
    {
        const FString What = FString::Printf(TEXT("%.2f of the rain"), Row.Reached);
        const Wet::FPixel P = Wet::WetPixel(Line, Dry, Parts, Row.Reached);
        TestEqual(What + TEXT(": the temperature"), P.T_C, Row.T_C, 1.0e-4f);
        TestEqual(What + TEXT(": the emissivity"), P.Eps, Row.Eps, 1.0e-5f);
        TestEqual(What + TEXT(": the roughness"), P.Roughness, Row.Roughness, 1.0e-5f);
        TestEqual(What + TEXT(": of a material that never said one"), Wet::WetPixel(Line, { 38.5f, 0.92f, -1.0f }, Parts, Row.Reached).Roughness,
                  Row.Unsaid, 1.0e-5f);
    }
    TestEqual(TEXT("a film makes a polished surface no rougher"), Wet::WetPixel(Line, { 38.5f, 0.92f, 0.1f }, Parts, 1.0f).Roughness, 0.1f);
    const Wet::FPixel Roofed = Wet::WetPixel(Line, { 38.5f, 0.92f, -1.0f }, Parts, 0.0f);
    TestTrue(TEXT("under a roof it is the dry one, and its roughness stays unsaid"), Roofed.T_C == 38.5f && Roofed.Eps == 0.92f && Roofed.Roughness == -1.0f);

    // The film is gone, the cold is not.
    Branch::PackWetSurface(Line, { 0.0f, -2.0f, 1.0f, 25.0f, 1.0f });
    const Wet::FPixel Dried = Wet::WetPixel(Line, Dry, Parts, 1.0f);
    TestEqual(TEXT("dried: still 2 C cooler"), Dried.T_C, 36.5f, 1.0e-4f);
    TestTrue(TEXT("with its own emissivity and roughness again"), Dried.Eps == Dry.Eps && Dried.Roughness == Dry.Roughness);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelReachingTest, "RealisticSensors.Thermal.WetPixel.Reaching", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelReachingTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    // A map of 210 m and 1024 texels around (1000, -2000, 300), from 605 m above that. To the right in it lies +Y, up lies +X.
    constexpr int32 Tile = 1024;
    constexpr double Width_cm = 21000.0, Back_cm = 60500.0;
    const FVector Center(1000.0, -2000.0, 300.0);
    Branch::FLine Scene;
    Branch::PackRainCover(Scene, Center, FVector(0, 1, 0), FVector(1, 0, 0), FVector(0, 0, -1), Width_cm, Back_cm, Tile);

    using FHeight = TFunction<double(double X, double Y)>;   // the highest thing over a place, cm
    auto Reaching = [&Scene, &Center](const FHeight& Top, const FVector3f& At, FVector3f N = FVector3f::UpVector, bool bUnderWay = false)
    {
        // What the camera above sees at a texel's middle.
        auto Stored = [&Top, &Center](const int32 X, const int32 Y)
        {
            const double WorldY = Center.Y + (X + 0.5 - 512.0) * (21000.0 / 1024.0), WorldX = Center.X - (Y + 0.5 - 512.0) * (21000.0 / 1024.0);
            return static_cast<float>(Center.Z + 60500.0 - Top(WorldX, WorldY));
        };
        return Wet::RainReaching(Scene, At, N.GetSafeNormal(), bUnderWay, Stored, 1024);
    };
    const FHeight Open = [](double, double) { return 0.0; };
    const FHeight RoofToTheEast = [](double, double Y) { return Y > -1000.0 ? 500.0 : 0.0; };
    const FHeight RoofToTheNorth = [](double X, double) { return X > 3000.0 ? 500.0 : 0.0; };

    // Which way it faces: smoothstep(0, 0.35, N.z).
    TestEqual(TEXT("level ground"), Reaching(Open, { 1000, 0, 0 }), 1.0f);
    TestEqual(TEXT("a wall"), Reaching(Open, { 1000, 0, 0 }, { 1, 0, 0 }), 0.0f);
    TestEqual(TEXT("the underside of a slab"), Reaching(Open, { 1000, 0, 0 }, { 0, 0, -1 }), 0.0f);
    TestEqual(TEXT("80 degrees steep"), Reaching(Open, { 1000, 0, 0 }, { 0.98456842f, 0, 0.175f }), 0.5f, 1.0e-4f);

    // What stands over it, on the right side of the map, both ways.
    TestEqual(TEXT("west of the roof"), Reaching(RoofToTheEast, { 1000, -3000, 0 }), 1.0f);
    TestEqual(TEXT("under it"), Reaching(RoofToTheEast, { 1000, 0, 0 }), 0.0f);
    TestEqual(TEXT("on it"), Reaching(RoofToTheEast, { 1000, 0, 500 }), 1.0f);
    TestEqual(TEXT("under the northern one"), Reaching(RoofToTheNorth, { 4000, -2000, 0 }), 0.0f);
    TestEqual(TEXT("south of it"), Reaching(RoofToTheNorth, { 0, -2000, 0 }), 1.0f);

    // Its edge fades over three texels of 20.5 cm.
    const TPair<float, float> Edge[] = { { -1030.0f, 1.0f }, { -1000.0f, 2.0f / 3.0f }, { -980.0f, 1.0f / 3.0f }, { -960.0f, 0.0f } };
    for (const TPair<float, float>& E : Edge)
    {
        TestEqual(*FString::Printf(TEXT("at Y %.0f"), E.Key), Reaching(RoofToTheEast, { 1000, E.Key, 0 }), E.Value, 1.0e-5f);
    }

    // A slope is no roof over itself: 45 degrees along X, 60 along Y.
    for (const float X : { 900.5f, 1000.0f, 1003.0f, 1017.0f })
    {
        TestEqual(*FString::Printf(TEXT("a slope at X %.1f"), X), Reaching([](double At, double) { return At - 1000.0; }, { X, -2000, X - 1000.0f }, { -1, 0, 1 }), 1.0f);
    }
    for (const float Y : { -2000.0f, -1993.0f, -1500.5f })
    {
        TestEqual(*FString::Printf(TEXT("a steep one at Y %.1f"), Y),
                  Reaching([](double, double At) { return (At + 2000.0) * 1.7; }, { 1000, Y, (Y + 2000.0f) * 1.7f }, { 0, -1.7f, 1 }), 1.0f);
    }

    TestEqual(TEXT("a thing under way asks no map"), Reaching(RoofToTheEast, { 1000, 0, 0 }, FVector3f::UpVector, true), 1.0f);
    TestEqual(TEXT("past the map there is open sky"), Reaching([](double, double) { return 900.0; }, { 12000, -2000, 0 }), 1.0f);
    Scene = Branch::FLine();
    TestEqual(TEXT("without a map too"), Reaching(RoofToTheEast, { 1000, 0, 0 }), 1.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelShaderNumbersTest, "RealisticSensors.Thermal.WetPixel.ShaderNumbers", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelShaderNumbersTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    FString Shader;
    if (!TestTrue(TEXT("ThermalSide.ush was read"), Plugin.IsValid()
            && FFileHelper::LoadFileToString(Shader, *(Plugin->GetBaseDir() / TEXT("Shaders/Private/ThermalSide.ush")))))
    {
        return false;
    }
    const FString Wanted[] = {
        FString::Printf(TEXT("const int RainCoverTexel = %d;"), Branch::RainCoverTexel),
        FString::Printf(TEXT("const int RainCoverSlot = %d;"), URsThermalShadowHistory::CoverSlot),
        FString::Printf(TEXT("const int RainWetTexel = %d;"), Branch::WetTexel),
        FString::Printf(TEXT("const float RainFacingFull = %.2f;"), Wet::FacingFull),
        FString::Printf(TEXT("const float RainWaterEmissivity = %.2f;"), Wet::WaterEmissivity),
        FString::Printf(TEXT("const float RainWetRoughness = %.2f;"), Wet::WetRoughness),
        // The marks on an object's row: a memory is read below three sixteenths, and an eighth on top of either is "in the rain".
        TEXT("Roughness = min(Own, lerp(Own, RainWetRoughness, Film));"), TEXT("OwnColour, ColourMean, V0.y, PatternPerAlphaC * V5.z);"),
        TEXT("V6.y > 0.5 && Marks < 0.1875;"), TEXT("frac(Marks * 4.0) > 0.25)") };
    for (const FString& Want : Wanted)
    {
        TestTrue(*FString::Printf(TEXT("the shader says '%s'"), *Want), Shader.Contains(Want, ESearchCase::CaseSensitive));
    }
    TestEqual(TEXT("the lines' own fourth channel of texel 7"), Branch::LineWetFloat, 31);
    TestEqual(TEXT("and third of texel 5"), Branch::LineWetColourFloat, 22);
    for (const bool bMoved : { false, true })
    {
        for (const bool bInRain : { false, true })
        {
            const float Marks = FMath::Frac(4095.0f + (bMoved ? Branch::MovedMark : 0.0f) + (bInRain ? Branch::MovedUnderRainMark : 0.0f));
            const FString What = FString::Printf(TEXT("moved %d, in the rain %d"), bMoved, bInRain);
            TestEqual(What + TEXT(": remembers the sun"), Marks < 0.1875f, !bMoved);
            TestEqual(What + TEXT(": asks no cover"), FMath::Frac(Marks * 4.0f) > 0.25f, bInRain);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelSensorLinesTest, "RealisticSensors.Thermal.WetPixel.SensorLines", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelSensorLinesTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* const Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* const Profile = BuildRain(*Subsys, 0.0f);
    // Two roads and a wall of skin, which holds no water: three levels in one picture.
    const EThermalMaterialPreset Presets[] = { EThermalMaterialPreset::Asphalt, EThermalMaterialPreset::Skin, EThermalMaterialPreset::Concrete };
    const uint8 Classes[] = { 7, 8, 9 };
    for (int32 i = 0; i < 3; ++i) { Subsys->RegisterLevel(MakeClassKey(Classes[i]), GetThermalPresetProperties(Presets[i]), FVector::ZeroVector); }
    Subsys->ColdStartLevels();

    UThermalSensor* Sensors[2] = {};
    for (UThermalSensor*& S : Sensors)
    {
        S = NewObject<UThermalSensor>(Fx.HostActor);
        S->Config.SourceMode = EThermalSourceMode::Material;
        if (!TestNotNull(TEXT("precondition: a pass material to mint from"), S->Config.ThermalPassMaterial.Get())) { return false; }
        for (const uint8 Class : Classes)
        {
            UMaterialInstanceDynamic* const MID = UMaterialInstanceDynamic::Create(S->Config.ThermalPassMaterial, S);
            S->ClassFallbackMIDs.Add(Class, MID);
            S->BranchLineMIDs.Add(MID);
        }
    }
    TestTrue(TEXT("on by default"), Sensors[0]->Config.bWetSurfaces);
    Sensors[1]->Config.bWetSurfaces = false;

    // The scene line and three written lines, as a capture packs them, after the sensor put the rain in.
    TArray<float> Dry;
    Dry.SetNumZeroed(4 * Branch::LineFloats);
    for (int32 k = 1; k < 4; ++k) { Dry[k * Branch::LineFloats + Branch::LineWrittenFloat] = 1.0f; }
    auto LinesOf = [&Dry, &Fx](UThermalSensor* S)
    {
        S->UpdateShadowMemory(*Fx.World);
        TArray<float> Values = Dry;
        S->PackWetSurfaces(Values, 4);
        return Values;
    };
    auto At = [](const TArray<float>& Values, int32 Line, int32 Float) { return Values[Line * Branch::LineFloats + Float]; };

    TestTrue(TEXT("no rain: the lines are what they were"), LinesOf(Sensors[0]) == Dry);
    TestNull(TEXT("and no map from above is asked for"), Subsys->GetShadowHistory());

    Profile->PrecipitationRate_mm_per_h = 5.0f;
    Subsys->ColdStartLevels();
    const TArray<float> Rained = LinesOf(Sensors[0]);
    for (const int32 Line : { 1, 3 })
    {
        const FThermalLevel* const Level = Subsys->GetLevel(MakeClassKey(Classes[Line - 1]));
        if (!TestTrue(TEXT("precondition: a wet level"), Level && Level->WetTwin.IsSet())) { return false; }
        TestEqual(*FString::Printf(TEXT("line %d: wet all over"), Line), At(Rained, Line, 31), 2.0f);
        TestEqual(*FString::Printf(TEXT("line %d: as much cooler as its level"), Line), Level->T_C + At(Rained, Line, 305), Level->WetTwin->T_C, 1.0e-4f);
    }
    TestTrue(TEXT("the two roads differ"), At(Rained, 1, 305) != At(Rained, 3, 305));
    TestEqual(TEXT("the one that holds no water stays dry"), At(Rained, 2, 31), 0.0f);
    TestTrue(TEXT("the other sensor, its switch off: the lines are what they were"), LinesOf(Sensors[1]) == Dry);
    TestTrue(TEXT("and the first still has its own"), LinesOf(Sensors[0]) == Rained);

    // The map from above is in the scene line once it is drawn, for the sensor that asked for it.
    URsThermalShadowHistory* const History = Subsys->GetShadowHistory();
    if (!TestNotNull(TEXT("the map's holder"), History)) { return false; }
    History->KeepCover(*Subsys, *Sensors[0], nullptr);
    TestEqual(TEXT("there is a map"), At(LinesOf(Sensors[0]), 0, 113 * 4 + 3), 1.0f);
    TestEqual(TEXT("not for the other sensor"), At(LinesOf(Sensors[1]), 0, 113 * 4 + 3), 0.0f);

    Subsys->RemoveLevel(MakeClassKey(7));
    const TArray<float> Gone = LinesOf(Sensors[0]);
    TestTrue(TEXT("a level that streamed out wet leaves nothing in its line"), At(Gone, 1, 31) == 0.0f && At(Gone, 1, 305) == 0.0f && At(Gone, 1, 306) == 0.0f);
    TestEqual(TEXT("the other road is still wet"), At(Gone, 3, 31), 2.0f);

    Sensors[0]->Config.bWetSurfaces = false;
    TestTrue(TEXT("switched off while it rains: dry"), LinesOf(Sensors[0]) == Dry);
    TestNull(TEXT("and the room is given back"), Subsys->GetShadowHistory());
    Sensors[0]->Config.bWetSurfaces = true;
    TestEqual(TEXT("on again: wet"), At(LinesOf(Sensors[0]), 3, 31), 2.0f);
    Profile->PrecipitationRate_mm_per_h = 0.0f;
    Subsys->ColdStartLevels();
    TestTrue(TEXT("a dry start: dry"), LinesOf(Sensors[0]) == Dry);
    TestNull(TEXT("no wet level left: the room is given back"), Subsys->GetShadowHistory());
    for (UThermalSensor* const S : Sensors) { S->LeaveBranchWorld(); }
    return true;
}

#if WITH_EDITOR   // it makes a material
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelMarksTest, "RealisticSensors.Thermal.WetPixel.Marks", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelMarksTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* const Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    BuildRain(*Subsys, 5.0f);
    Subsys->RegisterLevel(MakeClassKey(7), GetThermalPresetProperties(EThermalMaterialPreset::Asphalt), FVector::ZeroVector);
    Subsys->ColdStartLevels();

    AActor* const Actor = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* const Car = NewObject<UStaticMeshComponent>(Actor);
    Car->SetMobility(EComponentMobility::Movable);
    Car->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Car->SetMaterial(0, RealisticSensorsTests::MakeSwitchedMaterial(TEXT("RsWetPixelTestSwitched")));
    Actor->SetRootComponent(Car);
    Actor->Tags.Add(TEXT("RS_Thermal=30,1"));   // a value set of its own, so a row of its own
    Car->RegisterComponent();
    UThermalSensor* const Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.ShineStrength = 0.0f;              // the test's material has no roughness wire,
    Sensor->Config.AbsorptionDetailStrength = 0.0f;   // nor one for its colour
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    TestEqual(TEXT("precondition: the car has a value set"), Sensor->ApplyMaterialModeBindingToActor(Actor), EThermalBindOutcome::Bound);
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->UpdateBranchWorldRows(*Fx.World);
    const int32 RowSlot = GetDefault<URsThermalBranchSettings>()->RowSlot;
    auto Row = [Car, RowSlot]()
    {
        const TArray<float>& Data = Car->GetCustomPrimitiveData().Data;
        return Data.IsValidIndex(RowSlot) ? Data[RowSlot] : 0.0f;
    };
    const float Own = Row();
    if (!TestTrue(TEXT("precondition: the car has a row"), Own >= 1.0f && Own == FMath::FloorToFloat(Own))) { return false; }

    Sensor->UpdateShadowMemory(*Fx.World);
    TestEqual(TEXT("parked in the rain: no mark"), Row(), Own);
    Car->SetWorldLocation(FVector(700.0, 0.0, 0.0));
    Sensor->UpdateShadowMemory(*Fx.World);
    TestEqual(TEXT("it drives: an eighth on top"), Row(), Own + 0.125f);
    Sensor->Config.bWetSurfaces = false;
    Sensor->UpdateShadowMemory(*Fx.World);
    TestEqual(TEXT("the last sensor that draws rain is gone: its row alone"), Row(), Own);

    // The sensor remembers the sun now, and a second one draws the rain.
    Sensor->Config.bShadowMemory = true;
    Sensor->bThermalUsesSunShadowDepthMap = true;
    if (!TestTrue(TEXT("precondition: it can"), Sensor->CanRememberShadows())) { return false; }
    Sensor->UpdateShadowMemory(*Fx.World);
    Subsys->GetShadowHistory()->Keep(*Subsys, *Sensor, nullptr);
    UThermalSensor* const Rain = NewObject<UThermalSensor>(Fx.HostActor);
    Rain->Config.SourceMode = EThermalSourceMode::Material;
    Rain->UpdateShadowMemory(*Fx.World);
    TestEqual(TEXT("parked again: no mark"), Row(), Own);
    Car->SetWorldLocation(FVector(1400.0, 0.0, 0.0));
    Rain->UpdateShadowMemory(*Fx.World);
    TestEqual(TEXT("it drives: both marks"), Row(), Own + 0.375f);
    Rain->Config.bWetSurfaces = false;
    Rain->UpdateShadowMemory(*Fx.World);
    TestEqual(TEXT("the rain's sensor leaves: the sun's mark stays"), Row(), Own + 0.25f);
    Sensor->LeaveBranchWorld();
    TestEqual(TEXT("both gone: no mark"), FMath::Frac(Row()), 0.0f);
    return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelKeepsTheRoomTest, "RealisticSensors.Thermal.WetPixel.KeepsTheRoom", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelKeepsTheRoomTest::RunTest(const FString& Parameters)
{
    using namespace RsWetPixelTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* const Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    BuildRain(*Subsys, 5.0f);
    Subsys->RegisterLevel(MakeClassKey(7), GetThermalPresetProperties(EThermalMaterialPreset::Asphalt), FVector::ZeroVector);
    Subsys->ColdStartLevels();
    UThermalSensor* const Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.bShadowMemory = true;
    Sensor->Config.bWetSurfaces = false;
    Sensor->bThermalUsesSunShadowDepthMap = true;
    if (!TestTrue(TEXT("precondition: it can remember the sun"), Sensor->CanRememberShadows())) { return false; }
    Sensor->UpdateShadowMemory(*Fx.World);
    URsThermalShadowHistory* const Holder = Subsys->GetShadowHistory();
    if (!TestNotNull(TEXT("suns alone: a holder"), Holder)) { return false; }
    Holder->Keep(*Subsys, *Sensor, nullptr);
    TestEqual(TEXT("with its past"), Holder->GetMaps().Num(), 11);

    Sensor->Config.bShadowMemory = false;
    Sensor->Config.bWetSurfaces = true;
    Sensor->UpdateShadowMemory(*Fx.World);
    TestTrue(TEXT("rain alone: the same holder, never let go"), Subsys->GetShadowHistory() == Holder);
    TestEqual(TEXT("without the suns"), Holder->GetMaps().Num(), 0);

    Sensor->Config.bShadowMemory = true;
    Sensor->Config.bWetSurfaces = false;
    Sensor->UpdateShadowMemory(*Fx.World);
    TestTrue(TEXT("and back"), Subsys->GetShadowHistory() == Holder);
    Sensor->LeaveBranchWorld();
    TestNull(TEXT("gone with the sensor"), Subsys->GetShadowHistory());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalWetPixelConfigTest, "RealisticSensors.Thermal.WetPixel.ConfigNamesIt", RsWetPixelTest::TestFlags)
bool FRSThermalWetPixelConfigTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* const Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    auto ConfigText = [Sensor]()
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase*>(Sensor)->PopulateConfigMetadata(Builder);
        return Builder.ToJSON();
    };
    TestTrue(TEXT("on by default, and said"), ConfigText().Contains(TEXT("\"wet_surfaces\": true")));
    Sensor->Config.bWetSurfaces = false;
    TestTrue(TEXT("off: said too"), ConfigText().Contains(TEXT("\"wet_surfaces\": false")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
