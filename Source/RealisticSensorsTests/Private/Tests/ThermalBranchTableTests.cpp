// ThermalBranchTableTests.cpp — branch mode's table packing (RS::Thermal::Branch, Thermal/ThermalBranchTable.h).
//
// The sensor packs the table with these functions and ThermalSide.ush reads it at fixed positions, so the positions
// are what these tests pin: a scalar moved in the C++ without the shader (or the reverse) draws a wrong value with no
// error anywhere. The index tests pin the row rules: row 0 is "no number", equal objects share a row, a column an
// object never named reads its kind's line, a row stays with the components that hold it across resolves (a hidden
// mesh that is not walked again never draws another object's row), and two sensors of one world share one row per
// object, each reading its own cells there.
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
    S.LandBaseT_C = 31.0f;
    S.LandSolarGain_C = 32.0f;
    S.LandSkyView = 0.5f;
    S.LandPatternMean = 0.25f;
    S.LandEnvFieldMin = FVector2f(-100.0f, -200.0f);
    S.LandEnvFieldSize = FVector2f(300.0f, 400.0f);
    S.LandEnvFieldActive = 1.0f;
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
    // The terrain's values, where MF_ThermalScene reads them: texels 8, 9 and 10.
    const float Land[] = { 31.0f, 32.0f, 0.5f, 0.25f, -100.0f, -200.0f, 300.0f, 400.0f, 1.0f, 0.0f, 0.0f, 0.0f };
    for (int32 k = 0; k < 12; ++k)
    {
        TestEqual(*FString::Printf(TEXT("terrain float %d"), k), L.V[32 + k], Land[k]);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableIndexRowsTest,
    "RealisticSensors.Thermal.BranchTable.IndexRows",
    TestFlags)
bool FRSThermalBranchTableIndexRowsTest::RunTest(const FString& Parameters)
{
    // One sensor, its world rows: what a key is, which row it gets, and what the sensor's index picture says there.
    FSensorCells B;
    TWorldRows<int32, int32> Rows;
    B.BeginResolve();
    B.SetDefault(0, 1);   // untyped materials: the ambient line
    B.SetDefault(2, 2);   // type 1: its type line
    bool bConflict = false;

    // An object whose every slot reads its kind's line needs no number.
    const FCell Kind[] = { {0, 1}, {2, 2} };
    TestTrue(TEXT("all defaults -> no key"), B.KeyFor(Kind, bConflict).IsEmpty());
    TestFalse(TEXT("no conflict"), bConflict);
    TestTrue(TEXT("no cells -> no key"), B.KeyFor({}, bConflict).IsEmpty());

    // Its own value set (a bound actor, a member level) gets a key; an equal object the same key.
    const FCell Own[] = { {0, 5} };
    const FCell Other[] = { {0, 6}, {2, 2} };
    const FCell Clash[] = { {0, 7}, {0, 8} };   // two slots of one column, different lines: the first is kept
    const FCell Out[] = { {-1, 9}, {IndexColumns, 9} };
    const FCell Hidden[] = { {0, 0} };          // Hide: line 0 differs from a default
    TMap<int32, FString> KeyOf;
    KeyOf.Add(10, B.KeyFor(Own, bConflict));
    KeyOf.Add(11, B.KeyFor(Own, bConflict));
    KeyOf.Add(12, B.KeyFor(Other, bConflict));
    KeyOf.Add(13, B.KeyFor(Clash, bConflict));
    TestTrue(TEXT("conflict reported"), bConflict);
    TestTrue(TEXT("out-of-range columns -> no key"), B.KeyFor(Out, bConflict).IsEmpty());
    KeyOf.Add(14, B.KeyFor(Hidden, bConflict));
    TestEqual(TEXT("an equal object shares the key"), KeyOf[10], KeyOf[11]);
    B.EndResolve();
    TestEqual(TEXT("keys held"), B.NumKeys(), 4);

    Rows.SetSensor(1, MoveTemp(KeyOf));
    TArray<TPair<int32, int32>> Changed;
    TestEqual(TEXT("nothing full"), Rows.Recompute(Changed), 0);
    TestEqual(TEXT("rows: 0 and four keys"), Rows.NumRows(), 5);
    TestEqual(TEXT("five objects numbered"), Changed.Num(), 5);
    TestEqual(TEXT("first own row is 1"), Rows.RowOfObject(10), 1);
    TestEqual(TEXT("an equal object shares it"), Rows.RowOfObject(11), 1);
    TestEqual(TEXT("a different object takes row 2"), Rows.RowOfObject(12), 2);
    TestEqual(TEXT("an object with no key has row 0"), Rows.RowOfObject(99), 0);

    const TArray<float> T = B.BuildTexels([&Rows](int32 Row) { return Rows.SensorKeyOfRow(Row, 1); });
    TestEqual(TEXT("texel count"), T.Num(), IndexColumns * TableRows);
    auto At = [&T](int32 Row, int32 Column) { return T[Row * IndexColumns + Column]; };
    TestEqual(TEXT("row 0 col 0 = default"), At(0, 0), 1.0f);
    TestEqual(TEXT("row 0 col 2 = default"), At(0, 2), 2.0f);
    TestEqual(TEXT("row 0 col 1 = none"), At(0, 1), 0.0f);
    TestEqual(TEXT("row 1 col 0 = own"), At(1, 0), 5.0f);
    // A column the object never named reads its kind's line (another material of the object's).
    TestEqual(TEXT("row 1 col 2 = default"), At(1, 2), 2.0f);
    TestEqual(TEXT("row 2 col 2 named = its line"), At(2, 2), 2.0f);
    TestEqual(TEXT("the clash row reads the first slot's"), At(Rows.RowOfObject(13), 0), 7.0f);
    TestEqual(TEXT("a line-0 cell keeps the 0"), At(Rows.RowOfObject(14), 0), 0.0f);
    TestEqual(TEXT("an unused row reads the defaults"), At(TableRows - 1, 0), 1.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableIndexFullTest,
    "RealisticSensors.Thermal.BranchTable.IndexFull",
    TestFlags)
bool FRSThermalBranchTableIndexFullTest::RunTest(const FString& Parameters)
{
    FSensorCells B;
    TWorldRows<int32, int32> Rows;
    B.BeginResolve();
    bool bConflict = false;
    TMap<int32, FString> KeyOf;
    for (int32 i = 1; i <= TableRows; ++i)   // one object more than rows 1 .. TableRows - 1
    {
        const FCell C[] = { {0, i} };
        KeyOf.Add(i, B.KeyFor(C, bConflict));
    }
    B.EndResolve();
    Rows.SetSensor(1, MoveTemp(KeyOf));
    TArray<TPair<int32, int32>> Changed;
    TestEqual(TEXT("one object finds no row"), Rows.Recompute(Changed), 1);
    TestEqual(TEXT("every row is in use"), Rows.NumRows(), TableRows);
    TestEqual(TEXT("the first object takes row 1"), Rows.RowOfObject(1), 1);
    TestEqual(TEXT("the last row is TableRows - 1"), Rows.RowOfObject(TableRows - 1), TableRows - 1);
    TestEqual(TEXT("past it: row 0"), Rows.RowOfObject(TableRows), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableRowsStayTest,
    "RealisticSensors.Thermal.BranchTable.RowsStay",
    TestFlags)
bool FRSThermalBranchTableRowsStayTest::RunTest(const FString& Parameters)
{
    FSensorCells B;
    TWorldRows<int32, int32> Rows;
    bool bConflict = false;
    TArray<TPair<int32, int32>> Changed;
    const int32 A = 1, Bo = 2, C = 3;
    auto Key = [&B, &bConflict](int32 Line)
    {
        const FCell Cell[] = { {0, Line} };
        return B.KeyFor(Cell, bConflict);
    };

    // Resolve 1: A and B each take a row of their own.
    B.BeginResolve();
    B.SetDefault(0, 1);
    {
        TMap<int32, FString> KeyOf;
        KeyOf.Add(A, Key(5));
        KeyOf.Add(Bo, Key(6));
        B.EndResolve();
        Rows.SetSensor(1, MoveTemp(KeyOf));
    }
    Rows.Recompute(Changed);
    TestEqual(TEXT("A takes row 1"), Rows.RowOfObject(A), 1);
    TestEqual(TEXT("B takes row 2"), Rows.RowOfObject(Bo), 2);

    // Resolve 2: A is hidden (not walked) and keeps its key, so its row; B's values changed. Row 1 must not go to B,
    // and keeps A's cells.
    B.BeginResolve();
    B.SetDefault(0, 1);
    {
        TMap<int32, FString> KeyOf;
        const FString* HeldA = Rows.SensorKeyOf(1, A);
        TestTrue(TEXT("A's key is known"), HeldA && B.KeepKey(*HeldA));
        KeyOf.Add(A, *HeldA);
        KeyOf.Add(Bo, Key(7));
        B.EndResolve();
        Rows.SetSensor(1, MoveTemp(KeyOf));
    }
    Changed.Reset();
    Rows.Recompute(Changed);
    TestEqual(TEXT("A keeps row 1"), Rows.RowOfObject(A), 1);
    TestEqual(TEXT("B's new key takes the row it freed"), Rows.RowOfObject(Bo), 2);
    TestEqual(TEXT("nothing moved row"), Changed.Num(), 0);
    TestEqual(TEXT("rows in use: 0, A, B"), Rows.NumRows(), 3);
    {
        const TArray<float> T = B.BuildTexels([&Rows](int32 Row) { return Rows.SensorKeyOfRow(Row, 1); });
        TestEqual(TEXT("row 1 still reads A's line"), T[1 * IndexColumns + 0], 5.0f);
        TestEqual(TEXT("row 2 reads B's new line"), T[2 * IndexColumns + 0], 7.0f);
        const TArray<bool> Read = B.LinesRead();
        TestTrue(TEXT("A's line is read"), Read[5]);
        TestFalse(TEXT("B's old line is not read"), Read[6]);
        TestTrue(TEXT("B's line is read"), Read[7]);
        TestTrue(TEXT("the default line is read"), Read[1]);
    }
    TestFalse(TEXT("an empty key is not kept"), B.KeepKey(FString()));
    TestFalse(TEXT("an unknown key is not kept"), B.KeepKey(TEXT("0:6;")));

    // Resolve 3: A is gone: its row is freed and the next new object, C, takes it.
    B.BeginResolve();
    B.SetDefault(0, 1);
    {
        TMap<int32, FString> KeyOf;
        KeyOf.Add(Bo, Key(7));
        KeyOf.Add(C, Key(8));
        B.EndResolve();
        Rows.SetSensor(1, MoveTemp(KeyOf));
    }
    Changed.Reset();
    Rows.Recompute(Changed);
    TestEqual(TEXT("B stays"), Rows.RowOfObject(Bo), 2);
    TestEqual(TEXT("C takes A's freed row"), Rows.RowOfObject(C), 1);
    TestEqual(TEXT("A has row 0"), Rows.RowOfObject(A), 0);
    TestFalse(TEXT("A's line is not read"), B.LinesRead()[5]);
    TestEqual(TEXT("A and C changed"), Changed.Num(), 2);

    // A recompute with no change moves nothing.
    Changed.Reset();
    const uint32 Before = Rows.GetGeneration();
    Rows.Recompute(Changed);
    TestEqual(TEXT("no change"), Changed.Num(), 0);
    TestTrue(TEXT("the generation moves"), Rows.GetGeneration() != Before);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableTwoSensorsTest,
    "RealisticSensors.Thermal.BranchTable.TwoSensors",
    TestFlags)
bool FRSThermalBranchTableTwoSensorsTest::RunTest(const FString& Parameters)
{
    // Two sensors of one world: an object carries one row for both, and each sensor's picture reads its own cells there.
    FSensorCells S1, S2;
    TWorldRows<int32, int32> Rows;
    bool bConflict = false;
    auto Key = [&bConflict](FSensorCells& Cells, int32 Line)
    {
        const FCell Cell[] = { {0, Line} };
        return Cells.KeyFor(Cell, bConflict);
    };
    // Objects 1 and 2 are equal to sensor 1 (line 5) and differ to sensor 2 (lines 3 and 4); object 3 has a key only in
    // sensor 2 (sensor 1 leaves it out or draws it at its kind's values).
    S1.BeginResolve();
    S1.SetDefault(0, 1);
    {
        TMap<int32, FString> KeyOf;
        KeyOf.Add(1, Key(S1, 5));
        KeyOf.Add(2, Key(S1, 5));
        S1.EndResolve();
        Rows.SetSensor(100, MoveTemp(KeyOf));
    }
    TArray<TPair<int32, int32>> Changed;
    Rows.Recompute(Changed);
    TestEqual(TEXT("one sensor: 1 and 2 share a row"), Rows.RowOfObject(1), Rows.RowOfObject(2));

    S2.BeginResolve();
    S2.SetDefault(0, 2);
    {
        TMap<int32, FString> KeyOf;
        KeyOf.Add(1, Key(S2, 3));
        KeyOf.Add(2, Key(S2, 4));
        KeyOf.Add(3, Key(S2, 6));
        S2.EndResolve();
        Rows.SetSensor(200, MoveTemp(KeyOf));
    }
    TestTrue(TEXT("a new view makes the rows dirty"), Rows.IsDirty());
    Changed.Reset();
    Rows.Recompute(Changed);
    const int32 R1 = Rows.RowOfObject(1), R2 = Rows.RowOfObject(2), R3 = Rows.RowOfObject(3);
    TestTrue(TEXT("two sensors: 1 and 2 apart"), R1 > 0 && R2 > 0 && R1 != R2);
    TestTrue(TEXT("3 numbered"), R3 > 0 && R3 != R1 && R3 != R2);

    const TArray<float> T1 = S1.BuildTexels([&Rows](int32 Row) { return Rows.SensorKeyOfRow(Row, 100); });
    const TArray<float> T2 = S2.BuildTexels([&Rows](int32 Row) { return Rows.SensorKeyOfRow(Row, 200); });
    TestEqual(TEXT("sensor 1 reads 5 on 1's row"), T1[R1 * IndexColumns], 5.0f);
    TestEqual(TEXT("sensor 1 reads 5 on 2's row"), T1[R2 * IndexColumns], 5.0f);
    TestEqual(TEXT("sensor 1 reads its default on 3's row"), T1[R3 * IndexColumns], 1.0f);
    TestEqual(TEXT("sensor 2 reads 3 on 1's row"), T2[R1 * IndexColumns], 3.0f);
    TestEqual(TEXT("sensor 2 reads 4 on 2's row"), T2[R2 * IndexColumns], 4.0f);
    TestEqual(TEXT("sensor 2 reads 6 on 3's row"), T2[R3 * IndexColumns], 6.0f);

    // Sensor 2 leaves: 1 and 2 share a row again, 3 goes back to row 0, and sensor 1's cells are unchanged.
    Rows.RemoveSensor(200);
    TestTrue(TEXT("leaving makes the rows dirty"), Rows.IsDirty());
    Changed.Reset();
    Rows.Recompute(Changed);
    TestEqual(TEXT("1 and 2 share again"), Rows.RowOfObject(1), Rows.RowOfObject(2));
    TestEqual(TEXT("3 has row 0"), Rows.RowOfObject(3), 0);
    TestEqual(TEXT("sensor 2 has no key on any row"), Rows.SensorKeyOfRow(Rows.RowOfObject(1), 200), (const FString*)nullptr);
    const TArray<float> T1b = S1.BuildTexels([&Rows](int32 Row) { return Rows.SensorKeyOfRow(Row, 100); });
    TestEqual(TEXT("sensor 1 still reads 5"), T1b[Rows.RowOfObject(1) * IndexColumns], 5.0f);
    Rows.RemoveSensor(100);
    TestTrue(TEXT("no sensor left"), Rows.IsEmpty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableHeatSourcesTest,
    "RealisticSensors.Thermal.BranchTable.HeatSources",
    TestFlags)
bool FRSThermalBranchTableHeatSourcesTest::RunTest(const FString& Parameters)
{
    // ThermalSide.ush reads source i at texel ScalarTexels + i (position cm, T K) and ScalarTexels + HeatSourceSlots + i
    // (visibility): these positions are what it reads.
    TestEqual(TEXT("scalar texels"), ScalarTexels, 8);
    TestEqual(TEXT("heat-source slots"), HeatSourceSlots, 64);
    TestEqual(TEXT("line texels"), LineTexels, 8 + 2 * 64);
    TestTrue(TEXT("the scalars fit before the sources"), LineWrittenFloat < ScalarTexels * 4);

    FLine L = PackSurfaceLine([](FName) { return 0.0f; });
    const FLinearColor Pos[] = { FLinearColor(1, 2, 3, 400), FLinearColor(5, 6, 7, 800) };
    const FLinearColor Vis[] = { FLinearColor(0.5f, 0, 0, 0), FLinearColor(0.25f, 0, 0, 0) };
    PackHeatSources(L, Pos, Vis);
    auto Texel = [&L](int32 t, int32 c) { return L.V[t * 4 + c]; };
    TestEqual(TEXT("source 0 x"), Texel(ScalarTexels + 0, 0), 1.0f);
    TestEqual(TEXT("source 0 T"), Texel(ScalarTexels + 0, 3), 400.0f);
    TestEqual(TEXT("source 1 z"), Texel(ScalarTexels + 1, 2), 7.0f);
    TestEqual(TEXT("source 1 T"), Texel(ScalarTexels + 1, 3), 800.0f);
    TestEqual(TEXT("source 0 visibility"), Texel(ScalarTexels + HeatSourceSlots + 0, 0), 0.5f);
    TestEqual(TEXT("source 1 visibility"), Texel(ScalarTexels + HeatSourceSlots + 1, 0), 0.25f);
    TestEqual(TEXT("an empty slot is 0"), Texel(ScalarTexels + 2, 3), 0.0f);
    TestEqual(TEXT("the written mark stays"), L.V[LineWrittenFloat], 1.0f);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTableCaptureListTest,
    "RealisticSensors.Thermal.BranchTable.CaptureList",
    TestFlags)
bool FRSThermalBranchTableCaptureListTest::RunTest(const FString& Parameters)
{
    // The branch capture draws everything but what the resolve kept off, so an object with no component is drawn; a
    // show-only list of the capture's own narrows the drawn list; untagged objects hidden keep the drawn list alone.
    TestTrue(TEXT("no list of its own, untagged drawn: everything but the kept-off"),
             BranchCaptureList(false, false) == ECaptureList::HideKeptOff);
    TestTrue(TEXT("no list of its own, untagged hidden: the drawn list alone"),
             BranchCaptureList(false, true) == ECaptureList::DrawnOnly);
    TestTrue(TEXT("a show-only list of its own: narrowed"), BranchCaptureList(true, false) == ECaptureList::OwnShowOnlyNarrowed);
    TestTrue(TEXT("a show-only list of its own, untagged hidden: narrowed"),
             BranchCaptureList(true, true) == ECaptureList::OwnShowOnlyNarrowed);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
