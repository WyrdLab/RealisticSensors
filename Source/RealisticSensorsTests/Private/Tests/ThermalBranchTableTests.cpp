// ThermalBranchTableTests.cpp — branch mode's table packing (RS::Thermal::Branch, Thermal/ThermalBranchTable.h).
//
// The sensor packs the table with these functions and ThermalSide.ush reads it at fixed positions, so the positions
// are what these tests pin: a scalar moved in the C++ without the shader (or the reverse) draws a wrong value with no
// error anywhere. The index tests pin the row rules: row 0 is "no number", equal objects share a row, a column an
// object never named reads its kind's line, and a row stays with the components that hold it across resolves (a
// hidden mesh that is not walked again never draws another object's row).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.BranchTable; Quit"

#include "Misc/AutomationTest.h"
#include "Thermal/ThermalBranchTable.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using namespace RS::Thermal::Branch;

    /** The float position of a named scalar in a line, or INDEX_NONE. */
    int32 PositionOf(const TCHAR* Name)
    {
        return SurfaceScalarNames().IndexOfByKey(FName(Name));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableSurfaceLineTest,
    "RealisticSensors.Thermal.BranchTable.SurfaceLine",
    TestFlags)
bool FRSThermalBranchTableSurfaceLineTest::RunTest(const FString& Parameters)
{
    // The positions ThermalSide.ush reads (texel k / 4, channel k % 4). Spot-checked one per texel and every one the
    // shader reads a second time by hand.
    TestEqual(TEXT("24 scalars"), SurfaceScalarNames().Num(), 24);
    TestEqual(TEXT("Emissivity t0.x"), PositionOf(TEXT("Emissivity")), 0);
    TestEqual(TEXT("SolarAbsorptivity t0.y"), PositionOf(TEXT("SolarAbsorptivity")), 1);
    TestEqual(TEXT("FixedTemperature_C t0.z"), PositionOf(TEXT("FixedTemperature_C")), 2);
    TestEqual(TEXT("IsFixed t0.w"), PositionOf(TEXT("IsFixed")), 3);
    TestEqual(TEXT("BaseT_C t1.x"), PositionOf(TEXT("BaseT_C")), 4);
    TestEqual(TEXT("SolarGain_C t1.y"), PositionOf(TEXT("SolarGain_C")), 5);
    TestEqual(TEXT("SkyOpenness t1.z"), PositionOf(TEXT("SkyOpenness")), 6);
    TestEqual(TEXT("PatternMean t1.w"), PositionOf(TEXT("PatternMean")), 7);
    TestEqual(TEXT("CurvatureGain t2.x"), PositionOf(TEXT("CurvatureGain")), 8);
    TestEqual(TEXT("NoiseScale t2.y"), PositionOf(TEXT("NoiseScale")), 9);
    TestEqual(TEXT("NoiseAmplitude_C t2.z"), PositionOf(TEXT("NoiseAmplitude_C")), 10);
    TestEqual(TEXT("bUseThermalTexture t3.x"), PositionOf(TEXT("bUseThermalTexture")), 12);
    TestEqual(TEXT("NumHeatSources t4.x"), PositionOf(TEXT("NumHeatSources")), 16);
    TestEqual(TEXT("HeatSrcRefContribution_C t4.w"), PositionOf(TEXT("HeatSrcRefContribution_C")), 19);
    TestEqual(TEXT("MaterialTypeId t5.x"), PositionOf(TEXT("MaterialTypeId")), 20);
    TestTrue(TEXT("the written mark is t6.x"), LineWrittenFloat == 24);

    // Each scalar lands at its position: read k + 1 for the k-th name.
    const FLine Line = PackSurfaceLine([](FName Name) { return 1.0f + PositionOf(*Name.ToString()); });
    for (int32 k = 0; k < SurfaceScalarNames().Num(); ++k)
    {
        TestEqual(*FString::Printf(TEXT("scalar %d"), k), Line.V[k], 1.0f + k);
    }
    TestEqual(TEXT("written mark"), Line.V[LineWrittenFloat], 1.0f);
    for (int32 k = LineWrittenFloat + 1; k < LineFloats; ++k)
    {
        TestEqual(*FString::Printf(TEXT("float %d is 0"), k), Line.V[k], 0.0f);
    }
    // A negative temperature passes through unchanged (the encode takes the sign, not the packing).
    const FLine Cold = PackSurfaceLine([](FName Name) { return Name == FName(TEXT("BaseT_C")) ? -12.5f : 0.0f; });
    TestEqual(TEXT("negative BaseT_C kept"), Cold.V[4], -12.5f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableSceneLineTest,
    "RealisticSensors.Thermal.BranchTable.SceneLine",
    TestFlags)
bool FRSThermalBranchTableSceneLineTest::RunTest(const FString& Parameters)
{
    FSceneValues S;
    S.SunDirectionToward = FLinearColor(0.1f, 0.2f, 0.3f, 9.0f);   // w is not used: SunVisibility takes it
    S.SunVisibility = 0.75f;
    S.SunShadowEnabled = 1.0f;
    S.EmitMaterialId = 1.0f;
    S.SunShadowCenter  = FLinearColor(1, 2, 3, 4);
    S.SunShadowRight   = FLinearColor(5, 6, 7, 8);
    S.SunShadowUp      = FLinearColor(9, 10, 11, 12);
    S.SunShadowForward = FLinearColor(13, 14, 15, 16);
    S.SunShadowParams  = FLinearColor(17, 18, 19, 20);
    S.SunShadowBias    = FLinearColor(21, 22, 23, 24);
    const FLine L = PackSceneLine(S);
    TestEqual(TEXT("sun x"), L.V[0], 0.1f);
    TestEqual(TEXT("sun z"), L.V[2], 0.3f);
    TestEqual(TEXT("sun visibility in t0.w"), L.V[3], 0.75f);
    TestEqual(TEXT("shadow enabled t1.x"), L.V[4], 1.0f);
    TestEqual(TEXT("emit t1.y"), L.V[5], 1.0f);
    TestEqual(TEXT("t1.z"), L.V[6], 0.0f);
    TestEqual(TEXT("written t1.w"), L.V[7], 1.0f);
    for (int32 k = 0; k < 24; ++k)
    {
        TestEqual(*FString::Printf(TEXT("shadow float %d"), k), L.V[8 + k], 1.0f + k);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableIndexRowsTest,
    "RealisticSensors.Thermal.BranchTable.IndexRows",
    TestFlags)
bool FRSThermalBranchTableIndexRowsTest::RunTest(const FString& Parameters)
{
    FIndexBuilder B;
    B.SetDefault(0, 1);   // untyped materials: the ambient line
    B.SetDefault(2, 2);   // type 1: its type line
    bool bConflict = false;

    // An object whose every slot reads its kind's line needs no number.
    const FCell Kind[] = { {0, 1}, {2, 2} };
    TestEqual(TEXT("all defaults -> row 0"), B.RowFor(Kind, bConflict), 0);
    TestFalse(TEXT("no conflict"), bConflict);
    TestEqual(TEXT("no cells -> row 0"), B.RowFor({}, bConflict), 0);

    // Its own value set (a bound actor, a member level) takes a row; an equal object shares it.
    const FCell Own[] = { {0, 5} };
    const int32 R1 = B.RowFor(Own, bConflict);
    TestEqual(TEXT("first own row is 1"), R1, 1);
    TestEqual(TEXT("an equal object shares it"), B.RowFor(Own, bConflict), R1);
    const FCell Other[] = { {0, 6}, {2, 2} };
    TestEqual(TEXT("a different object takes row 2"), B.RowFor(Other, bConflict), 2);
    TestEqual(TEXT("rows in use"), B.NumRows(), 3);

    // Two slots of one column with different lines: the first is kept, the conflict is reported.
    const FCell Clash[] = { {0, 7}, {0, 8} };
    const int32 R3 = B.RowFor(Clash, bConflict);
    TestTrue(TEXT("conflict reported"), bConflict);
    // Columns out of range are skipped.
    const FCell Out[] = { {-1, 9}, {IndexColumns, 9} };
    TestEqual(TEXT("out-of-range columns -> row 0"), B.RowFor(Out, bConflict), 0);

    const TArray<float> T = B.BuildTexels();
    TestEqual(TEXT("texel count"), T.Num(), IndexColumns * TableRows);
    auto At = [&T](int32 Row, int32 Column) { return T[Row * IndexColumns + Column]; };
    TestEqual(TEXT("row 0 col 0 = default"), At(0, 0), 1.0f);
    TestEqual(TEXT("row 0 col 2 = default"), At(0, 2), 2.0f);
    TestEqual(TEXT("row 0 col 1 = none"), At(0, 1), 0.0f);
    TestEqual(TEXT("row 1 col 0 = own"), At(R1, 0), 5.0f);
    // A column the object never named reads its kind's line (another material of the object's).
    TestEqual(TEXT("row 1 col 2 = default"), At(R1, 2), 2.0f);
    TestEqual(TEXT("row 2 col 2 named = its line"), At(2, 2), 2.0f);
    TestEqual(TEXT("row 3 col 0 = the first slot's"), At(R3, 0), 7.0f);
    TestEqual(TEXT("an unused row reads the defaults"), At(TableRows - 1, 0), 1.0f);

    // A row that names a column with line 0 (Hide: nothing to draw) keeps the 0, not the default.
    const FCell Hidden[] = { {0, 0} };
    const int32 RH = B.RowFor(Hidden, bConflict);
    TestTrue(TEXT("a line-0 cell differs from a default"), RH > 0);
    TestEqual(TEXT("its cell reads 0"), B.BuildTexels()[RH * IndexColumns + 0], 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableIndexFullTest,
    "RealisticSensors.Thermal.BranchTable.IndexFull",
    TestFlags)
bool FRSThermalBranchTableIndexFullTest::RunTest(const FString& Parameters)
{
    FIndexBuilder B;
    bool bConflict = false;
    int32 Last = 0;
    for (int32 i = 1; i < TableRows; ++i)
    {
        const FCell C[] = { {0, i} };
        Last = B.RowFor(C, bConflict);
    }
    TestEqual(TEXT("the last row is TableRows - 1"), Last, TableRows - 1);
    const FCell Extra[] = { {0, TableRows + 7} };
    TestEqual(TEXT("a full table refuses"), B.RowFor(Extra, bConflict), static_cast<int32>(INDEX_NONE));
    const FCell Again[] = { {0, 3} };
    TestEqual(TEXT("a known row is still found"), B.RowFor(Again, bConflict), 3);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableRowsStayTest,
    "RealisticSensors.Thermal.BranchTable.RowsStay",
    TestFlags)
bool FRSThermalBranchTableRowsStayTest::RunTest(const FString& Parameters)
{
    FIndexBuilder B;
    bool bConflict = false;
    auto Cell = [](int32 Column, int32 Line) { return FCell{ Column, Line }; };

    // Resolve 1: A and B each take a row of their own.
    B.BeginResolve();
    B.SetDefault(0, 1);
    const FCell A1[] = { Cell(0, 5) };
    const FCell B1[] = { Cell(0, 6) };
    const int32 RowA = B.RowFor(A1, bConflict);
    const int32 RowB = B.RowFor(B1, bConflict);
    B.EndResolve();
    TestEqual(TEXT("A takes row 1"), RowA, 1);
    TestEqual(TEXT("B takes row 2"), RowB, 2);

    // Resolve 2: A is hidden (not walked) and keeps its row; B's values changed, so it takes another row. Row 1 must
    // not go to B, and keeps A's cells.
    B.BeginResolve();
    B.SetDefault(0, 1);
    TestTrue(TEXT("A keeps row 1"), B.KeepRow(RowA));
    const FCell B2[] = { Cell(0, 7) };
    const int32 RowB2 = B.RowFor(B2, bConflict);
    B.EndResolve();
    TestTrue(TEXT("B does not get A's row"), RowB2 != RowA);
    TestEqual(TEXT("B takes a new row (its old one is still held during the walk)"), RowB2, 3);
    TestEqual(TEXT("rows in use: 0, A, B"), B.NumRows(), 3);
    {
        const TArray<float> T = B.BuildTexels();
        TestEqual(TEXT("row 1 still reads A's line"), T[RowA * IndexColumns + 0], 5.0f);
        TestEqual(TEXT("row 2, freed, reads the default"), T[RowB * IndexColumns + 0], 1.0f);
        const TArray<bool> Read = B.LinesRead();
        TestTrue(TEXT("A's line is read"), Read[5]);
        TestFalse(TEXT("B's old line is not read"), Read[6]);
        TestTrue(TEXT("B's line is read"), Read[7]);
        TestTrue(TEXT("the default line is read"), Read[1]);
    }
    TestFalse(TEXT("a freed row cannot be kept"), B.KeepRow(RowB));
    TestFalse(TEXT("row 0 is not a kept row"), B.KeepRow(0));
    TestFalse(TEXT("a row out of range is not a kept row"), B.KeepRow(TableRows + 3));

    // Resolve 3: A still hidden; a new object C takes the lowest free row (B's old one), never A's.
    B.BeginResolve();
    B.SetDefault(0, 1);
    TestTrue(TEXT("A keeps row 1 again"), B.KeepRow(RowA));
    TestEqual(TEXT("B is found at its row"), B.RowFor(B2, bConflict), RowB2);
    const FCell C3[] = { Cell(0, 8) };
    TestEqual(TEXT("C takes the freed row 2"), B.RowFor(C3, bConflict), 2);
    B.EndResolve();

    // Resolve 4: A is gone (nobody holds row 1): it is freed and handed out next.
    B.BeginResolve();
    B.SetDefault(0, 1);
    TestEqual(TEXT("B"), B.RowFor(B2, bConflict), RowB2);
    TestEqual(TEXT("C"), B.RowFor(C3, bConflict), 2);
    B.EndResolve();
    TestFalse(TEXT("A's row is free"), B.KeepRow(RowA));
    TestFalse(TEXT("A's line is not read"), B.LinesRead()[5]);
    B.BeginResolve();
    const FCell D[] = { Cell(0, 9) };
    TestEqual(TEXT("D takes row 1"), B.RowFor(D, bConflict), 1);
    B.EndResolve();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableViewFlagsTest,
    "RealisticSensors.Thermal.BranchTable.ViewFlags",
    TestFlags)
bool FRSThermalBranchTableViewFlagsTest::RunTest(const FString& Parameters)
{
    // A volume's weight at the view, as UWorld.cpp's DoPostProcessVolume computes it.
    TestEqual(TEXT("disabled"), VolumeWeightAt(false, true, 1.0f, 0.0f, 0.0f), 0.0f);
    TestEqual(TEXT("unbound: its weight"), VolumeWeightAt(true, true, 0.5f, 0.0f, -1.0f), 0.5f);
    TestEqual(TEXT("unbound, weight 0"), VolumeWeightAt(true, true, 0.0f, 0.0f, 0.0f), 0.0f);
    TestEqual(TEXT("weight above 1 is clamped"), VolumeWeightAt(true, true, 3.0f, 0.0f, 0.0f), 1.0f);
    TestEqual(TEXT("bound, inside"), VolumeWeightAt(true, false, 1.0f, 100.0f, 0.0f), 1.0f);
    TestEqual(TEXT("bound, inside the blend radius"), VolumeWeightAt(true, false, 1.0f, 100.0f, 25.0f), 0.75f);
    TestEqual(TEXT("bound, beyond the blend radius"), VolumeWeightAt(true, false, 1.0f, 100.0f, 100.5f), 0.0f);
    TestEqual(TEXT("bound, no blend radius, outside"), VolumeWeightAt(true, false, 1.0f, 0.0f, 10.0f), 0.0f);
    TestEqual(TEXT("bound, cannot tell"), VolumeWeightAt(true, false, 1.0f, 100.0f, -1.0f), 0.0f);

    // The branch view's flags: the bit is added to, or taken out of, what the view would have; other bits stay.
    TestEqual(TEXT("no volume, no own flags: the bit alone"), BranchViewUserFlags(0, false, 0, 1.0f, 7, true), 128);
    TestEqual(TEXT("a volume's bit 3 stays"), BranchViewUserFlags(8, false, 0, 1.0f, 7, true), 8 | 128);
    TestEqual(TEXT("the capture's own flags win over the volume's"), BranchViewUserFlags(8, true, 2, 1.0f, 7, true),
              2 | 128);
    TestEqual(TEXT("own flags at weight 0 are dropped: the volume's"), BranchViewUserFlags(8, true, 2, 0.0f, 7, true),
              8 | 128);
    TestEqual(TEXT("off takes only the bit out"), BranchViewUserFlags(8 | 128, false, 0, 1.0f, 7, false), 8);
    TestEqual(TEXT("off with own flags holding the bit"), BranchViewUserFlags(0, true, 128 | 1, 1.0f, 7, false), 1);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
